// obr-layouts: replay the same messages through each book layout and each
// order table. Every layout must report the same touch after every message;
// a checksum over the touches enforces it. Only the structure differs, so
// risk and logging are left out.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "layouts.hpp"
#include "obr/lobster.hpp"
#include "obr/replay.hpp"
#include "obr/ticks.hpp"

using namespace obr;
using namespace obr::compare;

namespace {

struct Pass {
  double ns_per_message = 0;
  uint64_t checksum = 0;
  Histogram hist;
  size_t bytes = 0;
};

uint64_t mix(uint64_t h, const Touch& t) {
  h = (h ^ static_cast<uint32_t>(t.bid)) * 1099511628211ULL;
  h = (h ^ static_cast<uint32_t>(t.bid_sz)) * 1099511628211ULL;
  h = (h ^ static_cast<uint32_t>(t.ask)) * 1099511628211ULL;
  return (h ^ static_cast<uint32_t>(t.ask_sz)) * 1099511628211ULL;
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// ns_per_tick > 0 times each message; otherwise only the whole pass is timed.
template <class B>
Pass book_pass(const std::vector<InstrumentInput>& ins, double ns_per_tick) {
  Pass p;
  p.checksum = 14695981039346656037ULL;
  uint64_t n = 0;
  double secs = 0;
  for (const auto& in : ins) {
    B book(in.seed_mid);
    for (const auto& s : in.seed) book.set(s.side, s.price, s.size);
    const WindowUpdate* w = in.window.data();
    auto step = [&](const Message& m) {
      book.apply(m);
      for (uint16_t k = 0; k < m.window_n; ++k, ++w) book.set(w->side, w->price, w->size);
      p.checksum = mix(p.checksum, book.touch());
    };
    const auto t0 = std::chrono::steady_clock::now();
    if (ns_per_tick > 0) {
      for (const Message& m : in.messages) {
        const uint64_t a = ticks_begin();
        step(m);
        p.hist.record(static_cast<uint64_t>(static_cast<double>(ticks_end() - a) * ns_per_tick));
      }
    } else {
      for (const Message& m : in.messages) step(m);
    }
    secs += seconds_since(t0);
    n += in.messages.size();
    p.bytes = std::max(p.bytes, book.bytes());
  }
  p.ns_per_message = secs * 1e9 / static_cast<double>(n);
  return p;
}

template <class O>
Pass order_pass(const std::vector<InstrumentInput>& ins, double ns_per_tick) {
  Pass p;
  uint64_t n = 0;
  double secs = 0;
  for (const auto& in : ins) {
    O orders;
    auto step = [&](const Message& m) {
      if (m.type == kAdd)
        orders.add(m);
      else if (m.type >= kCancel && m.type <= kExecute)
        p.checksum = p.checksum * 31 + static_cast<uint32_t>(orders.reduce(m.order_id, m.size, m.type == kDelete));
    };
    const auto t0 = std::chrono::steady_clock::now();
    if (ns_per_tick > 0) {
      for (const Message& m : in.messages) {
        const uint64_t a = ticks_begin();
        step(m);
        p.hist.record(static_cast<uint64_t>(static_cast<double>(ticks_end() - a) * ns_per_tick));
      }
    } else {
      for (const Message& m : in.messages) step(m);
    }
    secs += seconds_since(t0);
    n += in.messages.size();
    p.checksum = p.checksum * 31 + orders.size();
  }
  p.ns_per_message = secs * 1e9 / static_cast<double>(n);
  return p;
}

// A thin book, like a rarely traded stock's: zero to four levels a side, up to
// 20,000 ticks apart. The next level is often far away, and a side often runs
// empty.
InstrumentInput thin_book(int n) {
  std::mt19937 rng(5);
  InstrumentInput in;
  in.name = "THIN";
  in.seed_mid = 10'000'000;
  std::vector<Message> live[2];
  uint64_t id = 1;
  for (int i = 0; i < n; ++i) {
    const size_t s = rng() % 2;
    Message m{};
    m.ts_ns = i;
    if (live[s].empty() || (live[s].size() < 4 && rng() % 2)) {
      m.type = kAdd;
      m.side = s == 0 ? 1 : -1;
      m.price = in.seed_mid - m.side * 100 * static_cast<int32_t>(1 + rng() % 20'000);
      m.size = 100;
      m.order_id = id++;
      live[s].push_back(m);
    } else {
      const size_t k = rng() % live[s].size();
      m = live[s][k];
      m.ts_ns = i;
      m.type = kDelete;
      live[s][k] = live[s].back();
      live[s].pop_back();
    }
    in.messages.push_back(m);
  }
  return in;
}

struct Candidate {
  std::string name;
  std::function<Pass(const std::vector<InstrumentInput>&, double)> run;
};

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> paths;
  std::string only, what = "book";
  int repeats = 21, thin = 0;
  bool per_message = true;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (++i >= argc) {
        std::cerr << a << " needs a value\n";
        std::exit(2);
      }
      return argv[i];
    };
    if (a == "--input")
      paths.push_back(next());
    else if (a == "--what")
      what = next();
    else if (a == "--only")
      only = next();
    else if (a == "--repeats")
      repeats = std::stoi(next());
    else if (a == "--thin")
      thin = std::stoi(next());
    else if (a == "--no-timing")
      per_message = false;
    else {
      std::cerr << "usage: obr-layouts (--input FILE ... | --thin N) [--what book|orders]\n"
                   "                   [--only NAME] [--repeats R] [--no-timing]\n"
                   "Prints one JSON object: ns per message (median and range over R passes),\n"
                   "p50 and p99 from separate timed passes, and bytes for the largest book.\n";
      return 2;
    }
  }
  try {
    std::vector<InstrumentInput> ins;
    if (thin > 0) ins.push_back(thin_book(thin));
    for (const auto& p : paths) ins.push_back(load_instrument(p, FeedOptions{}));
    uint64_t messages = 0;
    for (const auto& in : ins) {
      messages += in.messages.size();
      if (in.id_only) throw std::runtime_error("the comparison needs price and side on every message");
    }
    if (messages == 0) throw std::runtime_error("no messages: pass --input or --thin");

    std::vector<Candidate> cands;
    if (what == "orders") {
      cands = {{"flat table", order_pass<FlatOrders>}, {"std::unordered_map", order_pass<StdOrders>}};
    } else {
      cands = {{"flat, two-level bitmap", book_pass<FlatTwoLevel>},
               {"flat, one-level bitmap", book_pass<FlatBitmap>},
               {"flat, scan", book_pass<FlatScan>},
               {"sorted vector", book_pass<SortedVector>},
               {"std::map", book_pass<TreeMap>}};
    }
    if (!only.empty()) std::erase_if(cands, [&](const Candidate& c) { return c.name != only; });
    if (cands.empty()) throw std::runtime_error("no layout called " + only);

    const double ns_per_tick = per_message ? calibrate_tsc() : 0;
    std::vector<std::vector<double>> whole(cands.size());
    std::vector<Histogram> hist(cands.size());
    std::vector<size_t> bytes(cands.size());
    uint64_t want = 0;
    // The layouts take turns, so a change in machine load hits all of them.
    // The first round only warms up.
    for (int r = -1; r < repeats; ++r) {
      for (size_t c = 0; c < cands.size(); ++c) {
        const Pass p = cands[c].run(ins, 0);
        if (want == 0) want = p.checksum;
        if (p.checksum != want) throw std::runtime_error(cands[c].name + " disagrees with " + cands[0].name);
        bytes[c] = p.bytes;
        if (r >= 0) whole[c].push_back(p.ns_per_message);
        if (r >= 0 && per_message) hist[c].merge(cands[c].run(ins, ns_per_tick).hist);
      }
    }
    std::printf("{\"what\": \"%s\", \"messages\": %llu, \"repeats\": %d, \"timer_overhead_ns\": %llu, \"layouts\": [",
                what.c_str(), static_cast<unsigned long long>(messages), repeats,
                static_cast<unsigned long long>(per_message ? timer_overhead_ns(ns_per_tick) : 0));
    for (size_t c = 0; c < cands.size(); ++c) {
      std::sort(whole[c].begin(), whole[c].end());
      std::printf("%s\n  {\"name\": \"%s\", \"ns_per_message\": %.2f, \"range\": [%.2f, %.2f]", c ? "," : "",
                  cands[c].name.c_str(), whole[c][whole[c].size() / 2], whole[c].front(), whole[c].back());
      if (per_message)
        std::printf(", \"p50_ns\": %llu, \"p99_ns\": %llu", static_cast<unsigned long long>(hist[c].percentile(50)),
                    static_cast<unsigned long long>(hist[c].percentile(99)));
      if (bytes[c]) std::printf(", \"bytes\": %zu", bytes[c]);
      std::printf("}");
    }
    std::printf("\n]}\n");
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
