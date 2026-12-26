#include "obr/replay.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <thread>

#include "obr/ticks.hpp"

#if defined(__linux__)
#include <fcntl.h>
#endif

namespace obr {

namespace {

struct LogWriter {
  std::FILE* f = nullptr;
  std::vector<Record> buf;
  double flush_s = 0.0;
  bool bounded;
  int64_t written = 0;

  // bounded: keep at most two buffers' worth of the file waiting for the disk.
  // Unwritten pages count against a container's memory limit, and the engine
  // produces records faster than most disks take them.
  LogWriter(const std::string& path, bool bounded_) : bounded(bounded_) {
    if (!path.empty()) {
      f = std::fopen(path.c_str(), "wb");
      if (!f) throw std::runtime_error("cannot write " + path);
      std::setvbuf(f, nullptr, _IONBF, 0);
    }
    buf.resize(1 << 16);  // touch the pages now, not inside the timed loop
    buf.clear();
  }
  LogWriter(const LogWriter&) = delete;
  LogWriter& operator=(const LogWriter&) = delete;
  ~LogWriter() {
    if (f) std::fclose(f);
  }
  void flush() {
    if (f && !buf.empty()) {
      auto t0 = std::chrono::steady_clock::now();
      if (std::fwrite(buf.data(), sizeof(Record), buf.size(), f) != buf.size())
        throw std::runtime_error("cannot write the risk log; is the disk full?");
      const int64_t bytes = static_cast<int64_t>(buf.size() * sizeof(Record));
      if (bounded) release(bytes);
      written += bytes;
      flush_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    buf.clear();
  }
  // Start writing the newest chunk, wait for everything before it, and let the
  // system drop those pages.
  void release([[maybe_unused]] int64_t bytes) {
#if defined(__linux__)
    const int fd = fileno(f);
    sync_file_range(fd, written, bytes, SYNC_FILE_RANGE_WRITE);
    if (written > 0) {
      sync_file_range(fd, 0, written, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
      posix_fadvise(fd, 0, written, POSIX_FADV_DONTNEED);
    }
#endif
  }
};

bool row_matches(const Book& book, const BookRow& row, int top_n, std::vector<Level>& tmp) {
  book.top(-1, top_n, tmp);
  for (int i = 0; i < top_n; ++i) {
    int32_t px = i < static_cast<int>(tmp.size()) ? tmp[static_cast<size_t>(i)].price : 0;
    int32_t sz = i < static_cast<int>(tmp.size()) ? tmp[static_cast<size_t>(i)].size : 0;
    if (px != row.ask_px[static_cast<size_t>(i)] || sz != row.ask_sz[static_cast<size_t>(i)]) return false;
  }
  book.top(1, top_n, tmp);
  for (int i = 0; i < top_n; ++i) {
    int32_t px = i < static_cast<int>(tmp.size()) ? tmp[static_cast<size_t>(i)].price : 0;
    int32_t sz = i < static_cast<int>(tmp.size()) ? tmp[static_cast<size_t>(i)].size : 0;
    if (px != row.bid_px[static_cast<size_t>(i)] || sz != row.bid_sz[static_cast<size_t>(i)]) return false;
  }
  return true;
}

// Follows each order by id. For an id-only message it fills in price and side;
// otherwise the message is trusted and compared with the tracked order.
// Returns false if the message cannot be applied.
bool track(OrderMap& orders, Message& m, PartitionResult& res) {
  if (m.type == kAdd) {
    if (m.size > 0 && !orders.insert({m.order_id, m.price, m.size, m.side})) {
      ++res.duplicate_ids;
      return false;
    }
    return true;
  }
  if (m.type < kCancel || m.type > kExecute) return true;
  Order* o = orders.find(m.order_id);
  if (!o) {
    ++res.unknown_ids;
    return m.side != 0;
  }
  if (m.side == 0) {
    m.price = o->price;
    m.side = o->side;
    if (m.type == kDelete || m.size > o->size) m.size = o->size;
  } else if (m.price != o->price || m.side != o->side) {
    ++res.id_mismatches;
  }
  if (m.type == kDelete || m.size >= o->size)
    orders.erase(o);
  else
    o->size -= m.size;
  return true;
}

}  // namespace

double calibrate_tsc(int ms) {
#if OBR_HAVE_RDTSC
  using clock = std::chrono::steady_clock;
  auto t0 = clock::now();
  uint64_t c0 = __rdtsc();
  while (std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count() < ms) {
  }
  uint64_t c1 = __rdtsc();
  auto t1 = clock::now();
  double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
  return ns / static_cast<double>(c1 - c0);
#else
  (void)ms;
  return 1.0;
#endif
}

uint64_t timer_overhead_ns(double ns_per_tick) {
  Histogram h;
  for (int i = 0; i < 10000; ++i) {
    const uint64_t t0 = ticks_begin();
    h.record(static_cast<uint64_t>(static_cast<double>(ticks_end() - t0) * ns_per_tick));
  }
  return h.percentile(50);
}

std::string hash_hex(uint64_t h) {
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

PartitionResult run_partition(const InstrumentInput& in, uint16_t instrument, const ReplayConfig& cfg,
                              double ns_per_tick) {
  PartitionResult res;
  res.name = in.name;
  res.instrument = instrument;

  Book book = Book::centred(in.seed_mid, in.tick);
  for (const auto& s : in.seed) book.set(s.side, s.price, s.size);
  Risk risk(cfg.risk);
  res.tracked = cfg.track_orders || in.id_only;
  OrderMap orders(res.tracked ? 1 << 16 : 8);
  if (res.tracked && in.first_seq == 1 && in.seed_message.type == kAdd) {
    Message m0 = in.seed_message;
    track(orders, m0, res);
  }

  std::unique_ptr<RowReader> rows;
  if (cfg.verify && !in.orderbook_path.empty()) rows = std::make_unique<RowReader>(in.orderbook_path, cfg.top_n);

  std::string log_path;
  if (!cfg.out_dir.empty()) {
    std::filesystem::create_directories(cfg.out_dir);
    log_path = (std::filesystem::path(cfg.out_dir) / (in.name + ".risk.bin")).string();
  }
  LogWriter log(log_path, in.source != nullptr);
  res.log_path = log_path;

  std::vector<Level> tmp;
  const bool timing = cfg.timing;
  uint64_t seq = in.first_seq;
  bool stale = false;
  uint64_t clamps_before = 0, oor_before = 0;
  size_t next_snap = 0;
  const auto& snaps = cfg.snapshot_at;
  while (next_snap < snaps.size() && snaps[next_snap] < in.first_seq) ++next_snap;

  auto t_start = std::chrono::steady_clock::now();
  const std::vector<Message>* messages = &in.messages;
  const WindowUpdate* window = in.window.data();
  res.window_updates = in.window.size();
  Batch batch;
  while (true) {
    for (const Message& m : *messages) {
      const uint64_t t0 = timing ? ticks_begin() : 0;

      Record& r = log.buf.emplace_back();
      r.seq = seq;
      r.ts_ns = m.ts_ns;
      r.instrument = instrument;
      r.type = m.type;
      if (m.type == kOwnFill) {
        risk.on_fill(m.side, m.size);
        r.flags |= kFlagOwnFill;
        ++res.fills;
      } else {
        if (m.type >= kGap) {
          r.flags |= kFlagGap;
          stale = m.type == kGap;
          if (!stale) {
            book.clear();
            orders.clear();
          }
        } else {
          ++res.feed;
        }
        if (!res.tracked) {
          if (m.side != 0)
            book.apply(m);
          else if (m.type <= kExecute)
            ++res.unknown_ids;  // a damaged line: without ids to look up, it names nothing
        } else {
          Message whole = m;
          if (track(orders, whole, res)) book.apply(whole);
        }
        for (uint16_t k = 0; k < m.window_n; ++k, ++window) book.set(window->side, window->price, window->size);
      }
      if (stale) r.flags |= kFlagStale;
      risk.update(book, r);
      if (book.clamps() != clamps_before) {
        clamps_before = book.clamps();
        r.flags |= kFlagClamp;
      }
      if (book.out_of_range() != oor_before) {
        oor_before = book.out_of_range();
        r.flags |= kFlagOutOfRange;
      }
      if (timing) {
        const uint64_t dt = ticks_end() - t0;
        const uint64_t ns = static_cast<uint64_t>(static_cast<double>(dt) * ns_per_tick);
        r.latency_ns = ns > 0xFFFFFFFFULL ? 0xFFFFFFFFU : static_cast<uint32_t>(ns);
        res.hist.record(ns);
      }

      // Everything below is outside the timed region.
      if (log.buf.size() == log.buf.capacity()) log.flush();
      if (cfg.checkpoint_every && (seq + 1) % cfg.checkpoint_every == 0)
        res.checkpoints.push_back({seq, book.hash(risk.position(), seq)});
      if (next_snap < snaps.size() && snaps[next_snap] == seq) {
        Snapshot s{seq, m.ts_ns, book.hash(risk.position(), seq), risk.position(), {}, {}};
        book.top(1, cfg.top_n, s.bids);
        book.top(-1, cfg.top_n, s.asks);
        res.snapshots.push_back(std::move(s));
        ++next_snap;
      }
      if (rows && m.type != kOwnFill) {
        if (const BookRow* row = rows->at(m.row)) {
          ++res.verify_rows;
          if (!row_matches(book, *row, cfg.top_n, tmp)) ++res.verify_mismatches;
        }
      }
      ++seq;
    }
    if (!in.source) break;
    const auto t_read = std::chrono::steady_clock::now();
    const bool more = in.source->next(batch, in.messages.size());
    res.read_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t_read).count();
    if (!more) break;
    for (const Message& m : batch.messages)
      if (in.source->strict() && !res.tracked && m.side == 0 && m.type <= kExecute)
        throw std::runtime_error(in.name + ": this feed names orders by id only from row " + std::to_string(m.row) +
                                 "; replay it with --track-orders");
    messages = &batch.messages;
    window = batch.window.data();
    res.window_updates += batch.window.size();
  }
  res.elapsed_s =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count() - log.flush_s - res.read_s;
  log.flush();
  res.flush_s = log.flush_s;

  res.stats = in.source ? in.source->stats() : in.feed;
  res.messages = seq - in.first_seq;
  const uint64_t last = seq - (res.messages ? 1 : 0);
  if (res.checkpoints.empty() || res.checkpoints.back().seq != last)
    res.checkpoints.push_back({last, book.hash(risk.position(), last)});
  res.clamps = book.clamps();
  res.out_of_range = book.out_of_range();
  res.resting_orders = orders.size();
  book.top(1, cfg.top_n, res.final_bids);
  book.top(-1, cfg.top_n, res.final_asks);
  res.final_position = risk.position();
  res.final_var = risk.var();
  return res;
}

namespace {
// Calls job(i) for every i below n. Job i runs on worker i % want, so the
// assignment does not depend on timing.
template <class F>
void on_workers(size_t n, int threads, F job) {
  const unsigned hw = std::max(1U, std::thread::hardware_concurrency());
  const size_t want = std::min<size_t>(threads > 0 ? static_cast<size_t>(threads) : hw, std::max<size_t>(n, 1));
  std::vector<std::thread> pool;
  std::vector<std::exception_ptr> errors(n);
  for (size_t w = 0; w < want; ++w) {
    pool.emplace_back([&, w] {
      for (size_t i = w; i < n; i += want) {
        try {
          job(i);
        } catch (...) {
          errors[i] = std::current_exception();
        }
      }
    });
  }
  for (auto& t : pool) t.join();
  for (auto& e : errors)
    if (e) std::rethrow_exception(e);
}
}  // namespace

std::vector<PartitionResult> run_all(const std::vector<InstrumentInput>& inputs, const ReplayConfig& cfg,
                                     double ns_per_tick) {
  std::vector<PartitionResult> results(inputs.size());
  on_workers(inputs.size(), cfg.threads,
             [&](size_t i) { results[i] = run_partition(inputs[i], static_cast<uint16_t>(i), cfg, ns_per_tick); });
  return results;
}

std::vector<PartitionResult> run_streaming(const std::vector<std::string>& paths, const FeedOptions& opt,
                                           const ReplayConfig& cfg, double ns_per_tick, size_t batch) {
  std::vector<PartitionResult> results(paths.size());
  on_workers(paths.size(), cfg.threads, [&](size_t i) {
    const auto t0 = std::chrono::steady_clock::now();
    const InstrumentInput in = load_instrument(paths[i], opt, batch);
    const double open_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    results[i] = run_partition(in, static_cast<uint16_t>(i), cfg, ns_per_tick);
    results[i].read_s += open_s;
  });
  return results;
}

}  // namespace obr
