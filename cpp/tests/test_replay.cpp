#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "obr/replay.hpp"

using namespace obr;
namespace fs = std::filesystem;

namespace {

InstrumentInput random_input(const std::string& name, unsigned seed, int n) {
  std::mt19937 rng(seed);
  InstrumentInput in;
  in.name = name;
  in.seed_mid = 1'000'000;
  int64_t ts = 34'200'000'000'000;
  for (int i = 0; i < n; ++i) {
    Message m{};
    ts += rng() % 100'000;
    m.ts_ns = ts;
    m.side = rng() % 2 ? 1 : -1;
    m.price = 1'000'000 - m.side * 100 * static_cast<int32_t>(1 + rng() % 20);
    m.size = 1 + static_cast<int32_t>(rng() % 100);
    const unsigned u = rng() % 100;
    m.type = u < 60 ? kAdd : u < 95 ? kCancel : kOwnFill;
    in.messages.push_back(m);
  }
  return in;
}

std::vector<Record> read_log(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  std::vector<Record> r(static_cast<size_t>(f.tellg()) / sizeof(Record));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(r.data()), static_cast<std::streamsize>(r.size() * sizeof(Record)));
  return r;
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& n) : path(fs::temp_directory_path() / ("obr_test_" + n)) {
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }

}  // namespace

TEST_CASE("replay gives the same bytes for every run and thread count") {
  TempDir dir("determinism");
  std::vector<InstrumentInput> ins;
  for (unsigned k = 0; k < 5; ++k) ins.push_back(random_input("I" + std::to_string(k), 100 + k, 20'000));

  std::vector<PartitionResult> base;
  std::vector<std::vector<Record>> base_logs;
  for (int threads : {1, 1, 2, 5}) {
    ReplayConfig cfg;
    cfg.threads = threads;
    cfg.checkpoint_every = 1000;
    cfg.timing = false;  // latency_ns is the only field allowed to differ
    cfg.out_dir = dir.path.string();
    auto res = run_all(ins, cfg, 0.0);
    std::vector<std::vector<Record>> logs;
    for (const auto& r : res) logs.push_back(read_log(r.log_path));
    if (base.empty()) {
      base = std::move(res);
      base_logs = std::move(logs);
      continue;
    }
    for (size_t k = 0; k < ins.size(); ++k) {
      REQUIRE(res[k].name == ins[k].name);
      REQUIRE(res[k].checkpoints.size() == base[k].checkpoints.size());
      for (size_t c = 0; c < res[k].checkpoints.size(); ++c)
        REQUIRE(res[k].checkpoints[c].hash == base[k].checkpoints[c].hash);
      REQUIRE(logs[k].size() == base_logs[k].size());
      REQUIRE(std::memcmp(logs[k].data(), base_logs[k].data(), logs[k].size() * sizeof(Record)) == 0);
    }
  }
}

TEST_CASE("timing does not change the replayed state") {
  std::vector<InstrumentInput> ins{random_input("A", 1, 10'000)};
  ReplayConfig cfg;
  auto off = cfg;
  off.timing = false;
  auto a = run_all(ins, cfg, calibrate_tsc(5));
  auto b = run_all(ins, off, 0.0);
  CHECK(a[0].checkpoints.back().hash == b[0].checkpoints.back().hash);
  CHECK(a[0].hist.count() == 10'000);
  CHECK(b[0].hist.count() == 0);
}

TEST_CASE("a snapshot equals the end state of a replay that stops there") {
  auto full = random_input("A", 9, 5'000);
  ReplayConfig cfg;
  cfg.timing = false;
  cfg.snapshot_at = {0, 1'234, 4'999, 9'999};
  auto r = run_all({full}, cfg, 0.0)[0];
  REQUIRE(r.snapshots.size() == 3);  // 9999 is past the end
  for (const auto& s : r.snapshots) {
    auto cut = full;
    cut.messages.resize(s.seq + 1);
    ReplayConfig c2;
    c2.timing = false;
    auto e = run_all({cut}, c2, 0.0)[0];
    CHECK(e.checkpoints.back().hash == s.hash);
    CHECK(e.final_position == s.position);
    REQUIRE(e.final_bids.size() == s.bids.size());
    for (size_t i = 0; i < s.bids.size(); ++i) CHECK(e.final_bids[i].size == s.bids[i].size);
  }
}

TEST_CASE("rolling VaR matches a direct recomputation") {
  Book b = Book::centred(1'000'000, 100);
  RiskConfig rc;
  rc.window = 50;
  Risk risk(rc);
  risk.on_fill(-1, 300);
  std::mt19937 rng(4);
  std::vector<double> mids;
  for (int i = 0; i < 400; ++i) {
    b = Book::centred(1'000'000, 100);
    const int32_t bid = 1'000'000 + 100 * static_cast<int32_t>(rng() % 11);
    b.set(1, bid, 100);
    b.set(-1, bid + 200, 300);
    Record r{};
    risk.update(b, r);
    mids.push_back((bid + 100) / 10000.0);
    CHECK(r.exposure == Catch::Approx(-300 * mids.back()));
    CHECK(risk.imbalance() == Catch::Approx(-0.5));
    CHECK(risk.spread() == Catch::Approx(0.02));
    std::vector<double> rets;
    for (size_t k = mids.size() > 51 ? mids.size() - 51 : 0; k + 1 < mids.size(); ++k)
      rets.push_back((mids[k + 1] - mids[k]) / mids[k]);
    if (rets.size() < 2) continue;
    double mean = 0, ss = 0;
    for (double x : rets) mean += x;
    mean /= static_cast<double>(rets.size());
    for (double x : rets) ss += (x - mean) * (x - mean);
    const double sd = std::sqrt(ss / static_cast<double>(rets.size() - 1));
    CHECK(r.var == Catch::Approx(300 * mids.back() * 2.326 * sd).epsilon(1e-6).margin(1e-9));
  }
}

TEST_CASE("time parsing keeps nanoseconds") {
  auto p = [](const std::string& s) { return parse_time_ns(s.data(), s.data() + s.size()); };
  CHECK(p("34200.123456789") == 34'200'123'456'789);
  CHECK(p("34200.5") == 34'200'500'000'000);
  CHECK(p("34200") == 34'200'000'000'000);
  CHECK_THROWS(p("34x.5"));
}

TEST_CASE("the loader seeds from row 0, skips message 0 and merges fills after the feed") {
  TempDir dir("loader");
  const std::string stem = "ABC_2012-06-21_34200000_57600000_";
  write(dir.path / (stem + "message_2.csv"),
        "34200.1,1,11,100,999900,1\n34200.2,1,12,50,999900,1\r\n34200.3,4,12,150,999900,1\n");
  write(dir.path / (stem + "orderbook_2.csv"),
        "1000100,200,999900,100,-9999999999,0,9999999999,0\n"
        "1000100,200,999900,150,-9999999999,0,9999999999,0\n"
        "1000100,200,-9999999999,0,9999999999,0,-9999999999,0\n");
  // The first fill is earlier than message 0; the second ties with message 1.
  write(dir.path / (stem + "fills_2.csv"), "34200.0,10,1000000,1\n34200.2,30,1000000,-1\n");
  auto in = load_instrument((dir.path / (stem + "message_2.csv")).string(), FeedOptions{});
  CHECK(in.name == "ABC");
  CHECK(in.first_seq == 1);
  CHECK(in.seed.size() == 2);
  CHECK(in.messages[1].row == 1);
  REQUIRE(in.messages.size() == 4);
  CHECK(in.messages[0].type == kOwnFill);
  CHECK(in.messages[1].type == kAdd);
  CHECK(in.messages[2].type == kOwnFill);

  ReplayConfig cfg;
  cfg.timing = false;
  cfg.verify = true;
  cfg.top_n = 2;
  auto r = run_all({in}, cfg, 0.0)[0];
  CHECK(r.verify_rows == 2);
  CHECK(r.verify_mismatches == 0);
  CHECK(r.final_position == -20);
  CHECK(r.clamps == 0);
}

TEST_CASE("window updates bring in and drop levels after their message") {
  TempDir dir("window");
  const std::string stem = "W_2012-06-21_1_2_";
  // One visible level a side. Message 1 empties the bid and a deeper one
  // appears; message 2 improves the ask and the old one leaves.
  write(dir.path / (stem + "message_1.csv"), "1.0,1,1,5,100,1\n2.0,3,1,5,100,1\n3.0,1,2,7,300,-1\n");
  write(dir.path / (stem + "orderbook_1.csv"), "400,9,100,5\n400,9,0,0\n300,7,0,0\n");
  write(dir.path / (stem + "window_1.csv"), "1,1,0,3\n2,-1,400,0\n");
  auto in = load_instrument((dir.path / (stem + "message_1.csv")).string(), FeedOptions{});
  REQUIRE(in.window.size() == 2);
  ReplayConfig cfg;
  cfg.timing = false;
  auto r = run_all({in}, cfg, 0.0)[0];
  REQUIRE(r.final_bids.size() == 1);
  CHECK(r.final_bids[0].price == 0);
  CHECK(r.final_bids[0].size == 3);
  REQUIRE(r.final_asks.size() == 1);
  CHECK(r.final_asks[0].price == 300);
  CHECK(r.clamps == 0);

  write(dir.path / (stem + "window_1.csv"), "9,1,0,3\n");
  CHECK_THROWS(load_instrument((dir.path / (stem + "message_1.csv")).string(), FeedOptions{}));
}

TEST_CASE("id-only messages take price and side from the order they name") {
  TempDir dir("ids");
  const auto p = (dir.path / "Q_message_1.csv").string();
  write(p,
        "1.0,1,7,100,999900,1\n"
        "2.0,1,8,50,999900,1\n"
        "3.0,2,7,30,,\n"         // 7 keeps 70
        "4.0,4,8,50,,\n"         // 8 is gone
        "5.0,3,8,50,,\n"         // so this names an unknown order
        "6.0,1,7,10,999800,1\n"  // reuses a resting id
        "7.0,3,7,0,,\n");        // a delete takes whatever is left
  auto in = load_instrument(p, FeedOptions{});
  CHECK(in.id_only);
  ReplayConfig cfg;
  cfg.timing = false;
  cfg.snapshot_at = {3};
  auto r = run_all({in}, cfg, 0.0)[0];
  REQUIRE(r.snapshots.size() == 1);
  REQUIRE(r.snapshots[0].bids.size() == 1);
  CHECK(r.snapshots[0].bids[0].size == 70);
  CHECK(r.unknown_ids == 1);
  CHECK(r.duplicate_ids == 1);
  CHECK(r.resting_orders == 0);
  CHECK(r.final_bids.empty());
  CHECK(r.clamps == 0);
}

TEST_CASE("malformed input is an error, not a guess") {
  TempDir dir("bad");
  const auto p = dir.path / "X_message_1.csv";
  write(p, "34200.1,1,11,100,999900\n");
  CHECK_THROWS(load_messages(p.string()));
  write(p, "time,type,id,size,price,direction\n34200.1,1,11,100,999900,1\n");
  CHECK(load_messages(p.string()).size() == 1);
  write(p, "34200.1,1,11,abc,999900,1\n");
  CHECK_THROWS(load_messages(p.string()));
  write(p, "34200.1,1,11,5,,\n");  // an add must say where it rests
  CHECK_THROWS(load_messages(p.string()));
  write(p, "34200.1,1,11,5,999900,0\n");
  CHECK_THROWS(load_messages(p.string()));
  write(p, "34200.1,1,11,-5,999900,1\n");
  CHECK_THROWS(load_messages(p.string()));
}
