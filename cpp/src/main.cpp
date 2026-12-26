// obr-replay: replay LOBSTER-format message files through the book and risk
// engine, one partition per instrument, and report per-message latency.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "obr/memory.hpp"
#include "obr/replay.hpp"

using namespace obr;

namespace {

void usage() {
  std::cerr << "usage: obr-replay --input FILE [--input FILE ...] [options]\n"
               "  --input FILE          LOBSTER message file (*_message_N.csv). Sibling\n"
               "                        *_orderbook_N.csv seeds the book, *_fills_N.csv drives position.\n"
               "  --out DIR             write <name>.risk.bin, checkpoints.csv, summary.json\n"
               "  --threads N           worker threads (default: hardware concurrency)\n"
               "  --checkpoint-every K  hash the book every K messages (default 10000)\n"
               "  --window W            VaR return window in messages (default 1000)\n"
               "  --z Z                 VaR quantile (default 2.326)\n"
               "  --tick T              price tick in 1e-4 dollars (default 100)\n"
               "  --top N               depth levels for verify and snapshot (default 10)\n"
               "  --stream              read the files in batches; memory does not grow with them\n"
               "  --skip-bad-lines      count and skip lines that cannot be read instead of stopping\n"
               "  --reorder N           messages to hold while waiting for a missing one (default 1024)\n"
               "  --resync              after a gap, reload the book from the orderbook file\n"
               "  --track-orders        keep every order by id; on by itself for feeds whose\n"
               "                        cancels and executions give only the id\n"
               "  --verify              compare top-N with the orderbook file after each message\n"
               "  --no-timing           skip per-message rdtsc; report throughput only\n"
               "  --snapshot-at SEQ     write the book after message SEQ to snapshots.csv (repeatable)\n"
               "  --quiet               print only the summary line\n";
}

std::string json_str(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (c == '\n') {
      o += "\\n";
      continue;
    }
    o += c;
  }
  return o + "\"";
}

std::string fmt(double v, int prec = 3) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", prec, v);
  return buf;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> inputs;
  ReplayConfig cfg;
  FeedOptions feed;
  bool stream = false;
  bool quiet = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << name << " needs a value\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--input")
      inputs.push_back(need("--input"));
    else if (a == "--out")
      cfg.out_dir = need("--out");
    else if (a == "--threads")
      cfg.threads = std::stoi(need("--threads"));
    else if (a == "--checkpoint-every")
      cfg.checkpoint_every = std::stoull(need("--checkpoint-every"));
    else if (a == "--window")
      cfg.risk.window = std::stoi(need("--window"));
    else if (a == "--z")
      cfg.risk.z = std::stod(need("--z"));
    else if (a == "--tick")
      feed.tick = std::stoi(need("--tick"));
    else if (a == "--top")
      cfg.top_n = std::stoi(need("--top"));
    else if (a == "--verify")
      cfg.verify = true;
    else if (a == "--stream")
      stream = true;
    else if (a == "--skip-bad-lines")
      feed.skip_bad_lines = true;
    else if (a == "--resync")
      feed.resync = true;
    else if (a == "--reorder")
      feed.reorder = static_cast<uint32_t>(std::stoul(need("--reorder")));
    else if (a == "--track-orders")
      cfg.track_orders = true;
    else if (a == "--no-timing")
      cfg.timing = false;
    else if (a == "--snapshot-at")
      cfg.snapshot_at.push_back(std::stoull(need("--snapshot-at")));
    else if (a == "--quiet")
      quiet = true;
    else if (a == "--help" || a == "-h") {
      usage();
      return 0;
    } else {
      std::cerr << "unknown argument " << a << "\n";
      usage();
      return 2;
    }
  }
  if (inputs.empty()) {
    usage();
    return 2;
  }

  std::sort(cfg.snapshot_at.begin(), cfg.snapshot_at.end());
  cfg.snapshot_at.erase(std::unique(cfg.snapshot_at.begin(), cfg.snapshot_at.end()), cfg.snapshot_at.end());

  try {
    auto t0 = std::chrono::steady_clock::now();
    std::vector<InstrumentInput> ins;
    if (!stream)
      for (const auto& p : inputs) ins.push_back(load_instrument(p, feed));
    double parse_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    const double ns_per_tick = cfg.timing ? calibrate_tsc() : 0.0;
    const uint64_t overhead = cfg.timing ? timer_overhead_ns(ns_per_tick) : 0;
    auto t1 = std::chrono::steady_clock::now();
    auto results = stream ? run_streaming(inputs, feed, cfg, ns_per_tick) : run_all(ins, cfg, ns_per_tick);
    double replay_wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();

    Histogram all;
    uint64_t total = 0, clamps = 0, oor = 0, vrows = 0, vmis = 0;
    for (const auto& r : results) {
      all.merge(r.hist);
      total += r.messages;
      clamps += r.clamps;
      oor += r.out_of_range;
      vrows += r.verify_rows;
      vmis += r.verify_mismatches;
    }
    double msgs_per_s = replay_wall_s > 0 ? static_cast<double>(total) / replay_wall_s : 0.0;

    unsigned hw = std::thread::hardware_concurrency();
    unsigned threads = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads) : (hw ? hw : 1);
    if (threads > inputs.size()) threads = static_cast<unsigned>(inputs.size());

    if (!cfg.out_dir.empty()) {
      std::filesystem::create_directories(cfg.out_dir);
      std::ofstream cp(std::filesystem::path(cfg.out_dir) / "checkpoints.csv");
      cp << "instrument,seq,hash\n";
      for (const auto& r : results)
        for (const auto& c : r.checkpoints) cp << r.name << "," << c.seq << "," << hash_hex(c.hash) << "\n";

      if (!cfg.snapshot_at.empty()) {
        std::ofstream sn(std::filesystem::path(cfg.out_dir) / "snapshots.csv");
        sn << "instrument,seq,ts_ns,position,hash,side,level,price,size\n";
        for (const auto& r : results)
          for (const auto& s : r.snapshots)
            for (int side : {1, -1}) {
              const auto& lv = side > 0 ? s.bids : s.asks;
              for (size_t k = 0; k < lv.size(); ++k)
                sn << r.name << "," << s.seq << "," << s.ts_ns << "," << s.position << "," << hash_hex(s.hash) << ","
                   << side << "," << k + 1 << "," << lv[k].price << "," << lv[k].size << "\n";
            }
      }

      std::ofstream js(std::filesystem::path(cfg.out_dir) / "summary.json");
      js << "{\n";
      js << "  \"messages\": " << total << ",\n";
      js << "  \"instruments\": " << results.size() << ",\n";
      js << "  \"threads\": " << threads << ",\n";
      js << "  \"timing\": " << (cfg.timing ? "true" : "false") << ",\n";
      js << "  \"parse_s\": " << fmt(parse_s, 6) << ",\n";
      js << "  \"replay_wall_s\": " << fmt(replay_wall_s, 6) << ",\n";
      js << "  \"messages_per_s\": " << fmt(msgs_per_s, 1) << ",\n";
      js << "  \"peak_memory_mb\": " << fmt(peak_memory_mb(), 1) << ",\n";
      js << "  \"timer_overhead_ns\": " << overhead << ",\n";
      js << "  \"stream\": " << (stream ? "true" : "false") << ",\n";
      js << "  \"clamps\": " << clamps << ",\n";
      js << "  \"out_of_range\": " << oor << ",\n";
      js << "  \"verify_rows\": " << vrows << ",\n";
      js << "  \"verify_mismatches\": " << vmis << ",\n";
      js << "  \"latency_ns\": {\"count\": " << all.count() << ", \"min\": " << all.min()
         << ", \"mean\": " << fmt(all.mean(), 1) << ", \"p50\": " << all.percentile(50)
         << ", \"p90\": " << all.percentile(90) << ", \"p99\": " << all.percentile(99)
         << ", \"p999\": " << all.percentile(99.9) << ", \"max\": " << all.max() << "},\n";
      js << "  \"histogram\": " << all.buckets_json() << ",\n";
      js << "  \"partitions\": [\n";
      for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        js << "    {\"name\": " << json_str(r.name) << ", \"messages\": " << r.messages << ", \"feed\": " << r.feed
           << ", \"fills\": " << r.fills << ", \"window_updates\": " << r.window_updates
           << ", \"read_s\": " << fmt(r.read_s, 6) << ", \"bad_lines\": " << r.stats.bad_lines
           << ", \"first_error\": " << json_str(r.stats.first_error) << ", \"reordered\": " << r.stats.reordered
           << ", \"repeated\": " << r.stats.repeated << ", \"strays\": " << r.stats.strays
           << ", \"gaps\": " << r.stats.gaps << ", \"lost\": " << r.stats.lost << ", \"resyncs\": " << r.stats.resyncs
           << ", \"time_regressions\": " << r.stats.time_regressions << ", \"elapsed_s\": " << fmt(r.elapsed_s, 6)
           << ", \"flush_s\": " << fmt(r.flush_s, 6) << ", \"clamps\": " << r.clamps
           << ", \"out_of_range\": " << r.out_of_range << ", \"tracked\": " << (r.tracked ? "true" : "false")
           << ", \"unknown_ids\": " << r.unknown_ids << ", \"duplicate_ids\": " << r.duplicate_ids
           << ", \"id_mismatches\": " << r.id_mismatches << ", \"resting_orders\": " << r.resting_orders
           << ", \"verify_rows\": " << r.verify_rows << ", \"verify_mismatches\": " << r.verify_mismatches
           << ", \"final_position\": " << r.final_position << ", \"final_var\": " << fmt(r.final_var, 6)
           << ", \"final_hash\": \"" << hash_hex(r.checkpoints.back().hash) << "\""
           << ", \"p50\": " << r.hist.percentile(50) << ", \"p99\": " << r.hist.percentile(99)
           << ", \"max\": " << r.hist.max() << ", \"log\": " << json_str(r.log_path) << "}"
           << (i + 1 < results.size() ? ",\n" : "\n");
      }
      js << "  ]\n}\n";
    }

    if (!quiet) {
      std::printf("%-10s %10s %10s %8s %8s %8s %8s  %s\n", "instrument", "messages", "msg/s", "p50ns", "p99ns", "maxns",
                  "clamps", "final hash");
      for (const auto& r : results) {
        double rate = r.elapsed_s > 0 ? static_cast<double>(r.messages) / r.elapsed_s : 0.0;
        std::printf(
            "%-10s %10llu %10.0f %8llu %8llu %8llu %8llu  %s\n", r.name.c_str(),
            static_cast<unsigned long long>(r.messages), rate, static_cast<unsigned long long>(r.hist.percentile(50)),
            static_cast<unsigned long long>(r.hist.percentile(99)), static_cast<unsigned long long>(r.hist.max()),
            static_cast<unsigned long long>(r.clamps), hash_hex(r.checkpoints.back().hash).c_str());
      }
      for (const auto& r : results)
        if (r.stats.bad_lines || r.stats.reordered || r.stats.repeated || r.stats.strays || r.stats.gaps)
          std::printf(
              "%s: %llu bad lines, %llu reordered, %llu repeated, %llu strays, %llu lost in %llu gaps, %llu resyncs\n",
              r.name.c_str(), static_cast<unsigned long long>(r.stats.bad_lines),
              static_cast<unsigned long long>(r.stats.reordered), static_cast<unsigned long long>(r.stats.repeated),
              static_cast<unsigned long long>(r.stats.strays), static_cast<unsigned long long>(r.stats.lost),
              static_cast<unsigned long long>(r.stats.gaps), static_cast<unsigned long long>(r.stats.resyncs));
      if (vrows)
        std::printf("verify: %llu rows, %llu mismatches\n", static_cast<unsigned long long>(vrows),
                    static_cast<unsigned long long>(vmis));
    }
    std::printf("total %llu messages, %zu instruments, %u threads: parse %.3f s, replay %.3f s, %.0f msg/s",
                static_cast<unsigned long long>(total), results.size(), threads, parse_s, replay_wall_s, msgs_per_s);
    if (cfg.timing)
      std::printf(", latency p50 %llu ns, p99 %llu ns, p99.9 %llu ns, max %llu ns",
                  static_cast<unsigned long long>(all.percentile(50)),
                  static_cast<unsigned long long>(all.percentile(99)),
                  static_cast<unsigned long long>(all.percentile(99.9)), static_cast<unsigned long long>(all.max()));
    std::printf("\n");
    return vmis ? 3 : 0;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
}
