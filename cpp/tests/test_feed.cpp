#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <sstream>

#include "obr/replay.hpp"

using namespace obr;
namespace fs = std::filesystem;

namespace {

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& n) : path(fs::temp_directory_path() / ("obr_feed_" + n)) {
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }

Message at(uint32_t row) {
  Message m{};
  m.type = kAdd;
  m.row = row;
  return m;
}

std::vector<Message> sequence(const std::vector<uint32_t>& rows, uint32_t capacity, FeedStats& stats) {
  Sequencer s(capacity, stats);
  std::vector<Message> out;
  for (uint32_t r : rows) s.push(at(r), out);
  s.finish(out);
  return out;
}

// A small two-level market: random adds and removals, with the top 3 levels
// of the true book after every message.
struct Market {
  std::vector<std::string> messages, rows;
  explicit Market(int n, unsigned seed = 1) {
    std::mt19937 rng(seed);
    Book book = Book::centred(1'000'000, 100);
    std::vector<Level> top;
    for (int i = 0; i < n; ++i) {
      Message m{};
      m.side = i < 2 ? (i ? 1 : -1) : (rng() % 2 ? 1 : -1);
      m.price = 1'000'000 - m.side * 100 * static_cast<int32_t>(1 + rng() % 3);
      const int32_t have = book.size_at(m.side, m.price);
      m.type = have > 0 && rng() % 2 ? kCancel : kAdd;
      m.size = m.type == kAdd ? 1 + static_cast<int32_t>(rng() % 50) : 1 + static_cast<int32_t>(rng()) % have;
      if (m.size <= 0) m.size = 1;
      book.apply(m);
      std::ostringstream line, row;
      line << 34200 + i << ".5," << int(m.type) << "," << i + 1 << "," << m.size << "," << m.price << ","
           << int(m.side);
      messages.push_back(line.str());
      for (int k = 0; k < 3; ++k) {
        for (int8_t side : {int8_t{-1}, int8_t{1}}) {
          book.top(side, 3, top);
          const bool real = k < static_cast<int>(top.size());
          row << (k || side > 0 ? "," : "") << (real ? top[k].price : 0) << "," << (real ? top[k].size : 0);
        }
      }
      rows.push_back(row.str());
    }
  }
  std::string rows_text() const {
    std::string s;
    for (const auto& r : rows) s += r + "\n";
    return s;
  }
  std::string text(bool numbered) const {
    std::string s;
    for (size_t i = 0; i < messages.size(); ++i) s += messages[i] + (numbered ? "," + std::to_string(i) : "") + "\n";
    return s;
  }
};

PartitionResult replay(const std::string& path, const FeedOptions& opt, size_t batch = 0) {
  ReplayConfig cfg;
  cfg.timing = false;
  cfg.verify = true;
  cfg.top_n = 3;
  if (batch) return run_streaming({path}, opt, cfg, 0.0, batch)[0];
  return run_all({load_instrument(path, opt)}, cfg, 0.0)[0];
}

}  // namespace

TEST_CASE("any order within reach comes out sorted, with every loss reported once") {
  std::mt19937 rng(8);
  for (int round = 0; round < 200; ++round) {
    const uint32_t capacity = 1U << (3 + rng() % 5);
    std::vector<std::pair<uint32_t, uint32_t>> keyed;  // arrival key, row
    std::set<uint32_t> kept;
    for (uint32_t r = 0; r < 2'000; ++r) {
      if (rng() % 50 == 0) continue;
      kept.insert(r);
      const uint32_t late = static_cast<uint32_t>(rng() % (capacity / 2));
      keyed.push_back({r + late, r});
      if (rng() % 40 == 0) keyed.push_back({r + late + 1, r});  // sent twice
    }
    std::stable_sort(keyed.begin(), keyed.end(), [](auto a, auto b) { return a.first < b.first; });
    std::vector<uint32_t> rows;
    for (auto [k, r] : keyed) rows.push_back(r);
    FeedStats stats;
    const auto out = sequence(rows, capacity, stats);
    uint32_t expect = 0;
    uint64_t lost = 0;
    std::set<uint32_t> got;
    for (const Message& m : out) {
      if (m.type == kGap) {
        REQUIRE(m.row >= expect);
        for (uint32_t r = expect; r <= m.row; ++r) REQUIRE_FALSE(kept.contains(r));
        lost += m.row - expect + 1;
      } else {
        REQUIRE(m.row == expect);
        got.insert(m.row);
      }
      expect = m.row + 1;
    }
    REQUIRE(got == kept);
    REQUIRE(lost == stats.lost);
    REQUIRE(stats.repeated == keyed.size() - kept.size());
    REQUIRE(stats.strays == 0);
  }
}

TEST_CASE("one garbled sequence number does not discard the feed") {
  FeedStats stats;
  const auto out = sequence({0, 1, 4'000'000'000U, 3, 4, 5}, 8, stats);
  std::vector<uint32_t> rows;
  for (const Message& m : out)
    if (m.type != kGap) rows.push_back(m.row);
  CHECK(rows == std::vector<uint32_t>{0, 1, 3, 4, 5});
  CHECK(stats.strays == 1);
  CHECK(stats.lost == 1);
}

TEST_CASE("a real outage longer than the buffer is one gap") {
  FeedStats stats;
  const auto out = sequence({0, 1, 5'000, 5'001, 5'002}, 8, stats);
  REQUIRE(out.size() == 6);
  CHECK(out[2].type == kGap);
  CHECK(out[2].row == 4'999);
  CHECK(stats.gaps == 1);
  CHECK(stats.lost == 4'998);
}

TEST_CASE("lines are the same however they fall across the buffer") {
  TempDir dir("lines");
  std::mt19937 rng(2);
  std::string text;
  std::vector<std::string> want;
  while (text.size() < 3 * LineReader::kBuffer) {
    std::string line(rng() % 100 == 0 ? rng() % LineReader::kMaxLine : rng() % 60, 'a');
    for (char& c : line) c = static_cast<char>('a' + rng() % 26);
    text += line + (rng() % 2 ? "\r\n" : "\n");
    if (!line.empty()) want.push_back(line);
  }
  text += "last";
  want.push_back("last");
  const auto p = (dir.path / "x").string();
  write(p, text);
  LineReader in(p);
  const char *b, *e;
  for (const auto& w : want) {
    REQUIRE(in.next(b, e));
    REQUIRE(std::string(b, e) == w);
    REQUIRE_FALSE(in.too_long());
  }
  CHECK_FALSE(in.next(b, e));

  write(p, "one\n" + std::string(2 * LineReader::kBuffer, 'x') + "\ntwo\n");
  LineReader longer(p);
  REQUIRE(longer.next(b, e));
  REQUIRE(longer.next(b, e));
  CHECK(longer.too_long());
  REQUIRE(longer.next(b, e));
  CHECK_FALSE(longer.too_long());
  CHECK(std::string(b, e) == "two");
}

TEST_CASE("a shuffled feed with repeats replays exactly like the clean one") {
  TempDir dir("shuffled");
  const Market market(5'000);
  write(dir.path / "A_message_3.csv", market.text(false));
  write(dir.path / "A_orderbook_3.csv", market.rows_text());
  write(dir.path / "B_orderbook_3.csv", market.rows_text());
  std::mt19937 rng(3);
  std::vector<std::pair<size_t, std::string>> lines;
  for (size_t i = 0; i < market.messages.size(); ++i) {
    const std::string line = market.messages[i] + "," + std::to_string(i) + "\n";
    lines.push_back({i + rng() % 100, line});
    if (rng() % 20 == 0) lines.push_back({i + rng() % 100, line});
  }
  std::stable_sort(lines.begin(), lines.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::string text;
  for (const auto& l : lines) text += l.second;
  write(dir.path / "B_message_3.csv", text);

  const auto clean = replay((dir.path / "A_message_3.csv").string(), {});
  const auto mixed = replay((dir.path / "B_message_3.csv").string(), {});
  CHECK(clean.verify_rows == 4'999);
  CHECK(clean.verify_mismatches == 0);
  CHECK(mixed.verify_mismatches == 0);
  CHECK(mixed.stats.reordered > 0);
  CHECK(mixed.stats.repeated > 0);
  CHECK(mixed.stats.lost == 0);
  CHECK(mixed.checkpoints.back().hash == clean.checkpoints.back().hash);
}

TEST_CASE("after a gap the book is wrong until it is reloaded") {
  TempDir dir("gap");
  const Market market(5'000);
  write(dir.path / "A_orderbook_3.csv", market.rows_text());
  std::string text;
  for (size_t i = 0; i < market.messages.size(); ++i)
    if (i < 2'000 || i >= 2'050) text += market.messages[i] + "," + std::to_string(i) + "\n";
  const auto p = (dir.path / "A_message_3.csv").string();
  write(p, text);

  const auto left = replay(p, {});
  CHECK(left.stats.gaps == 1);
  CHECK(left.stats.lost == 50);
  CHECK(left.stats.resyncs == 0);
  CHECK(left.verify_mismatches > 0);

  FeedOptions opt;
  opt.resync = true;
  const auto fixed = replay(p, opt);
  CHECK(fixed.stats.resyncs == 1);
  CHECK(fixed.verify_mismatches == 0);
  CHECK(fixed.verify_rows == 4'950);  // the reload itself is compared too
}

TEST_CASE("bad lines stop the replay, or are counted and treated as lost") {
  TempDir dir("bad_lines");
  const Market market(3'000);
  write(dir.path / "A_orderbook_3.csv", market.rows_text());
  std::string text;
  for (size_t i = 0; i < market.messages.size(); ++i)
    text += i % 500 == 250 ? std::string("\x01garbage,,\n") : market.messages[i] + "\n";
  const auto p = (dir.path / "A_message_3.csv").string();
  write(p, text);
  CHECK_THROWS(replay(p, {}));
  FeedOptions opt;
  opt.skip_bad_lines = true;
  opt.resync = true;
  const auto r = replay(p, opt);
  CHECK(r.stats.bad_lines == 6);
  CHECK(r.stats.first_error.find("line 251") != std::string::npos);
  CHECK(r.stats.lost == 6);
  CHECK(r.verify_mismatches == 0);
}

TEST_CASE("streaming in small batches gives the same result as reading everything") {
  TempDir dir("stream");
  const Market market(4'000);
  write(dir.path / "A_message_3.csv", market.text(false));
  write(dir.path / "A_orderbook_3.csv", market.rows_text());
  write(dir.path / "A_fills_3.csv", "34205.0,10,1000000,1\n35000.5,5,1000000,-1\n99999.0,1,1000000,1\n");
  const auto p = (dir.path / "A_message_3.csv").string();
  const auto whole = replay(p, {});
  CHECK(whole.fills == 3);
  for (size_t batch : {1, 7, 1000, 100'000}) {
    const auto r = replay(p, {}, batch);
    CHECK(r.messages == whole.messages);
    CHECK(r.verify_mismatches == 0);
    CHECK(r.final_position == whole.final_position);
    CHECK(r.checkpoints.back().hash == whole.checkpoints.back().hash);
  }
}

TEST_CASE("random damage never crashes the reader or breaks the book") {
  TempDir dir("fuzz");
  const Market market(400);
  write(dir.path / "A_orderbook_3.csv", market.rows_text());
  const auto p = (dir.path / "A_message_3.csv").string();
  std::mt19937 rng(99);
  for (int round = 0; round < 300; ++round) {
    std::string text = market.text(round % 2 == 0);
    const int edits = 1 + static_cast<int>(rng() % 30);
    for (int k = 0; k < edits; ++k) {
      const size_t i = rng() % text.size();
      switch (rng() % 4) {
        case 0:
          text[i] = static_cast<char>(rng());
          break;
        case 1:
          text.erase(i, 1 + rng() % 40);
          break;
        case 2:
          text.insert(i, std::string(1 + rng() % 5, "0123456789,.-\n"[rng() % 14]));
          break;
        default:
          text.insert(i, text.substr(rng() % text.size(), rng() % 80));
      }
    }
    write(p, text);
    FeedOptions opt;
    opt.skip_bad_lines = true;
    opt.resync = rng() % 2 == 0;
    opt.reorder = 1U << (rng() % 8);
    ReplayConfig cfg;
    cfg.timing = false;
    cfg.track_orders = rng() % 2 == 0;
    const auto r = run_streaming({p}, opt, cfg, 0.0, 1 + rng() % 200)[0];
    for (const auto* side : {&r.final_bids, &r.final_asks})
      for (const Level& l : *side) REQUIRE(l.size > 0);
    REQUIRE(std::is_sorted(r.final_bids.begin(), r.final_bids.end(),
                           [](const Level& a, const Level& b) { return a.price > b.price; }));
    REQUIRE(std::is_sorted(r.final_asks.begin(), r.final_asks.end(),
                           [](const Level& a, const Level& b) { return a.price < b.price; }));
  }
}
