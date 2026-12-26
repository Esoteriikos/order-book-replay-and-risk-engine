#include <catch2/catch_test_macros.hpp>
#include <map>
#include <random>

#include "obr/book.hpp"

using namespace obr;

namespace {
Message msg(MsgType type, int side, int32_t price, int32_t size) {
  Message m{};
  m.type = type;
  m.side = static_cast<int8_t>(side);
  m.price = price;
  m.size = size;
  return m;
}
}  // namespace

TEST_CASE("add, cancel, delete and execute move the touch") {
  Book b = Book::centred(1'000'000, 100);
  CHECK_FALSE(b.has_bid());
  CHECK_FALSE(b.has_ask());
  b.apply(msg(kAdd, 1, 999'900, 300));
  b.apply(msg(kAdd, 1, 999'800, 200));
  b.apply(msg(kAdd, -1, 1'000'100, 500));
  CHECK(b.best_bid() == 999'900);
  CHECK(b.best_ask() == 1'000'100);

  b.apply(msg(kCancel, 1, 999'900, 100));
  CHECK(b.best_bid_size() == 200);
  b.apply(msg(kExecute, 1, 999'900, 200));
  CHECK(b.best_bid() == 999'800);
  b.apply(msg(kDelete, 1, 999'800, 200));
  CHECK_FALSE(b.has_bid());
  CHECK(b.clamps() == 0);
}

TEST_CASE("hidden executions, crosses, halts and own fills leave the book alone") {
  Book b = Book::centred(1'000'000, 100);
  b.apply(msg(kAdd, 1, 999'900, 300));
  const uint64_t before = b.hash(0, 0);
  for (MsgType t : {kExecuteHidden, kCross, kHalt, kOwnFill}) CHECK_FALSE(b.apply(msg(t, 1, 999'900, 100)));
  CHECK(b.hash(0, 0) == before);
}

TEST_CASE("removing more than rests clamps to zero and is counted") {
  Book b = Book::centred(1'000'000, 100);
  b.apply(msg(kAdd, 1, 999'900, 100));
  b.apply(msg(kCancel, 1, 999'900, 250));
  CHECK(b.size_at(1, 999'900) == 0);
  CHECK_FALSE(b.has_bid());
  CHECK(b.clamps() == 1);
}

TEST_CASE("prices off the grid or outside the window are rejected and counted") {
  Book b = Book::centred(100'000'000, 100);
  CHECK_FALSE(b.apply(msg(kAdd, 1, 100'000'050, 100)));
  CHECK_FALSE(b.apply(msg(kAdd, 1, 100, 100)));
  CHECK_FALSE(b.apply(msg(kAdd, -1, 200'000'000, 100)));
  CHECK(b.out_of_range() == 3);
  CHECK_FALSE(b.has_bid());
}

TEST_CASE("the first and last level of the window are usable") {
  Book b(0, 100);
  const int32_t last = (Book::kLevels - 1) * 100;
  CHECK(b.apply(msg(kAdd, 1, 0, 10)));
  CHECK(b.apply(msg(kAdd, -1, last, 20)));
  CHECK(b.best_bid() == 0);
  CHECK(b.best_ask() == last);
  b.apply(msg(kDelete, 1, 0, 10));
  b.apply(msg(kDelete, -1, last, 20));
  CHECK_FALSE(b.has_bid());
  CHECK_FALSE(b.has_ask());
}

TEST_CASE("random messages agree with a std::map book") {
  std::mt19937 rng(7);
  Book b = Book::centred(1'000'000, 100);
  std::map<int32_t, int32_t> ref[2];  // 0 bids, 1 asks
  std::vector<Level> top;
  for (int step = 0; step < 50'000; ++step) {
    const int s = static_cast<int>(rng() % 2);
    const int side = s == 0 ? 1 : -1;
    // Sparse, so the bitmap search crosses many empty words.
    const int32_t price = 1'000'000 + 100 * (static_cast<int32_t>(rng() % 20'001) - 10'000);
    if (rng() % 2 || ref[s].empty()) {
      const int32_t q = 1 + static_cast<int32_t>(rng() % 500);
      b.apply(msg(kAdd, side, price, q));
      ref[s][price] += q;
    } else {
      auto it = ref[s].lower_bound(price);
      if (it == ref[s].end()) it = std::prev(it);
      const int32_t q = 1 + static_cast<int32_t>(rng() % static_cast<uint32_t>(it->second));
      b.apply(msg(rng() % 2 ? kCancel : kExecute, side, it->first, q));
      if ((it->second -= q) == 0) ref[s].erase(it);
    }
    REQUIRE(b.has_bid() == !ref[0].empty());
    REQUIRE(b.has_ask() == !ref[1].empty());
    if (b.has_bid()) REQUIRE(b.best_bid() == ref[0].rbegin()->first);
    if (b.has_ask()) REQUIRE(b.best_ask() == ref[1].begin()->first);
    if (step % 100 != 0) continue;
    b.top(1, 1 << 20, top);
    REQUIRE(top.size() == ref[0].size());
    auto rit = ref[0].rbegin();
    for (const auto& l : top) {
      REQUIRE(l.price == rit->first);
      REQUIRE(l.size == rit->second);
      ++rit;
    }
    b.top(-1, 1 << 20, top);
    REQUIRE(top.size() == ref[1].size());
    auto it = ref[1].begin();
    for (const auto& l : top) {
      REQUIRE(l.price == it->first);
      REQUIRE(l.size == it->second);
      ++it;
    }
  }
  CHECK(b.clamps() == 0);
}

TEST_CASE("the hash depends on contents, not on the path taken") {
  Book a = Book::centred(1'000'000, 100);
  Book b = Book::centred(1'000'000, 100);
  a.apply(msg(kAdd, 1, 999'900, 100));
  a.apply(msg(kAdd, 1, 999'800, 50));
  b.apply(msg(kAdd, 1, 999'800, 80));
  b.apply(msg(kAdd, 1, 999'900, 100));
  CHECK(a.hash(0, 1) != b.hash(0, 1));
  b.apply(msg(kCancel, 1, 999'800, 30));
  CHECK(a.hash(0, 1) == b.hash(0, 1));
  CHECK(a.hash(0, 1) != a.hash(5, 1));
  CHECK(a.hash(0, 1) != a.hash(0, 2));
}
