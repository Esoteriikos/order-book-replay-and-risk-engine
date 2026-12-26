#include "obr/replay.hpp"

#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <thread>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#define OBR_HAVE_RDTSC 1
#else
#define OBR_HAVE_RDTSC 0
#endif

namespace obr {

namespace {

// The fences keep the timed work from drifting outside the two reads.
inline uint64_t ticks_begin() {
#if OBR_HAVE_RDTSC
  _mm_lfence();
  uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
#else
  return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

inline uint64_t ticks_end() {
#if OBR_HAVE_RDTSC
  unsigned aux;
  uint64_t t = __rdtscp(&aux);
  _mm_lfence();
  return t;
#else
  return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

struct LogWriter {
  std::FILE* f = nullptr;
  std::vector<Record> buf;
  double flush_s = 0.0;
  explicit LogWriter(const std::string& path) {
    if (!path.empty()) {
      f = std::fopen(path.c_str(), "wb");
      if (!f) throw std::runtime_error("cannot write " + path);
    }
    buf.resize(1 << 16);  // touch the pages now, not inside the timed loop
    buf.clear();
  }
  ~LogWriter() {
    flush();
    if (f) std::fclose(f);
  }
  void flush() {
    if (f && !buf.empty()) {
      auto t0 = std::chrono::steady_clock::now();
      std::fwrite(buf.data(), sizeof(Record), buf.size(), f);
      flush_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    buf.clear();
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
  res.feed = in.feed_count;
  res.fills = in.fill_count;
  res.window_updates = in.window.size();

  Book book = Book::centred(in.seed_mid, in.tick);
  for (const auto& s : in.seed) book.set(s.side, s.price, s.size);
  Risk risk(cfg.risk);
  res.tracked = cfg.track_orders || in.id_only;
  OrderMap orders(res.tracked ? 1 << 16 : 8);
  if (res.tracked && in.first_seq == 1 && in.seed_message.type == kAdd) {
    Message m0 = in.seed_message;
    track(orders, m0, res);
  }

  std::vector<BookRow> rows;
  if (cfg.verify && !in.orderbook_path.empty()) rows = load_orderbook(in.orderbook_path, cfg.top_n);

  std::string log_path;
  if (!cfg.out_dir.empty()) {
    std::filesystem::create_directories(cfg.out_dir);
    log_path = (std::filesystem::path(cfg.out_dir) / (in.name + ".risk.bin")).string();
  }
  LogWriter log(log_path);
  res.log_path = log_path;

  std::vector<Level> tmp;
  const bool timing = cfg.timing;
  const size_t n = in.messages.size();
  uint64_t feed_row = in.first_seq;  // orderbook row for the next feed message
  uint64_t clamps_before = 0, oor_before = 0;
  const WindowUpdate* window = in.window.data();
  size_t next_snap = 0;
  const auto& snaps = cfg.snapshot_at;
  while (next_snap < snaps.size() && snaps[next_snap] < in.first_seq) ++next_snap;

  auto t_start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < n; ++i) {
    const Message& m = in.messages[i];
    const uint64_t seq = in.first_seq + i;
    const uint64_t t0 = timing ? ticks_begin() : 0;

    Record& r = log.buf.emplace_back();
    r.seq = seq;
    r.ts_ns = m.ts_ns;
    r.instrument = instrument;
    r.type = m.type;
    if (m.type == kOwnFill) {
      risk.on_fill(m.side, m.size);
      r.flags |= kFlagOwnFill;
    } else {
      if (!res.tracked) {
        book.apply(m);
      } else {
        Message whole = m;
        if (track(orders, whole, res)) book.apply(whole);
      }
      for (uint16_t k = 0; k < m.window_n; ++k, ++window) book.set(window->side, window->price, window->size);
    }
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
    if (!rows.empty() && m.type != kOwnFill) {
      if (feed_row < rows.size()) {
        ++res.verify_rows;
        if (!row_matches(book, rows[feed_row], cfg.top_n, tmp)) ++res.verify_mismatches;
      }
      ++feed_row;
    }
  }
  res.elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count() - log.flush_s;
  log.flush();
  res.flush_s = log.flush_s;

  res.messages = n;
  const uint64_t last = in.first_seq + n - (n ? 1 : 0);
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

std::vector<PartitionResult> run_all(const std::vector<InstrumentInput>& inputs, const ReplayConfig& cfg,
                                     double ns_per_tick) {
  std::vector<PartitionResult> results(inputs.size());
  unsigned hw = std::thread::hardware_concurrency();
  unsigned want = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads) : (hw ? hw : 1);
  if (want > inputs.size()) want = static_cast<unsigned>(inputs.size());
  if (want == 0) want = 1;

  std::vector<std::thread> pool;
  std::vector<std::exception_ptr> errors(inputs.size());
  // Static round-robin assignment: instrument i runs on worker i % want.
  for (unsigned w = 0; w < want; ++w) {
    pool.emplace_back([&, w] {
      for (size_t i = w; i < inputs.size(); i += want) {
        try {
          results[i] = run_partition(inputs[i], static_cast<uint16_t>(i), cfg, ns_per_tick);
        } catch (...) {
          errors[i] = std::current_exception();
        }
      }
    });
  }
  for (auto& t : pool) t.join();
  for (auto& e : errors)
    if (e) std::rethrow_exception(e);
  return results;
}

}  // namespace obr
