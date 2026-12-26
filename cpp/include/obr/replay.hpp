#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "obr/book.hpp"
#include "obr/histogram.hpp"
#include "obr/lobster.hpp"
#include "obr/order_map.hpp"
#include "obr/risk.hpp"

namespace obr {

struct ReplayConfig {
  RiskConfig risk;
  uint64_t checkpoint_every = 10000;  // 0 = only at the end
  bool timing = true;                 // measure per-message latency with rdtsc
  int threads = 0;                    // 0 = hardware concurrency
  int top_n = 10;
  std::string out_dir;                // "" = no binary log
  bool track_orders = false;          // keep every order by id; always on for id-only feeds
  bool verify = false;                // compare top-N with the orderbook file after every message
  std::vector<uint64_t> snapshot_at;  // sequence numbers to snapshot, ascending
};

struct Checkpoint {
  uint64_t seq;
  uint64_t hash;
};

// Book and position after message `seq` was applied.
struct Snapshot {
  uint64_t seq;
  int64_t ts_ns;
  uint64_t hash;
  int64_t position;
  std::vector<Level> bids, asks;
};

struct PartitionResult {
  std::string name;
  uint16_t instrument = 0;
  uint64_t messages = 0;  // feed + fills replayed
  uint64_t feed = 0;      // feed messages read
  uint64_t fills = 0;
  uint64_t window_updates = 0;  // levels that entered or left the visible depth
  FeedStats stats;
  double read_s = 0.0;     // reading and parsing input, when streaming
  double elapsed_s = 0.0;  // replay loop wall time, excluding reading and file flush
  double flush_s = 0.0;    // time writing the binary log
  Histogram hist;
  std::vector<Checkpoint> checkpoints;
  std::vector<Snapshot> snapshots;
  uint64_t clamps = 0;
  uint64_t out_of_range = 0;
  bool tracked = false;
  uint64_t unknown_ids = 0;     // cancels and executions of orders never added
  uint64_t duplicate_ids = 0;   // adds that reuse a resting id
  uint64_t id_mismatches = 0;   // message disagrees with the tracked order
  uint64_t resting_orders = 0;  // at the end
  uint64_t verify_rows = 0;
  uint64_t verify_mismatches = 0;
  std::vector<Level> final_bids, final_asks;
  int64_t final_position = 0;
  double final_var = 0.0;
  std::string log_path;
};

// Nanoseconds per TSC tick, measured against steady_clock. 0 if rdtsc is unavailable.
double calibrate_tsc(int ms = 50);

// Median cost of an empty timed region, in ns: the floor of every latency reading.
uint64_t timer_overhead_ns(double ns_per_tick);

PartitionResult run_partition(const InstrumentInput& in, uint16_t instrument, const ReplayConfig& cfg,
                              double ns_per_tick);

// Runs every instrument on its own thread (bounded by cfg.threads) and returns
// results in input order, so the output does not depend on scheduling.
std::vector<PartitionResult> run_all(const std::vector<InstrumentInput>& inputs, const ReplayConfig& cfg,
                                     double ns_per_tick);

// Like run_all, but opens each file on its worker and reads it in batches of
// `batch` events, so memory depends on the number of threads and not on the
// number or length of the feeds.
std::vector<PartitionResult> run_streaming(const std::vector<std::string>& paths, const FeedOptions& opt,
                                           const ReplayConfig& cfg, double ns_per_tick, size_t batch = 1 << 15);

std::string hash_hex(uint64_t h);

}  // namespace obr
