#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <random>

#include "layouts.hpp"

using namespace obr;
using namespace obr::compare;

TEMPLATE_TEST_CASE("every layout agrees with the engine's book", "", FlatBitmap, FlatScan, SortedVector, TreeMap) {
  std::mt19937 rng(21);
  FlatTwoLevel want(1'000'000);
  TestType got(1'000'000);
  for (int step = 0; step < 20'000; ++step) {
    Message m{};
    m.side = rng() % 2 ? 1 : -1;
    // Mostly near the touch, sometimes far out.
    const int32_t depth = static_cast<int32_t>(rng() % 8 ? rng() % 12 : rng() % 5'000);
    m.price = 1'000'000 - m.side * 100 * (depth + 1);
    m.size = 1 + static_cast<int32_t>(rng() % 300);
    m.type = static_cast<uint8_t>(1 + rng() % 7);
    if (rng() % 10 == 0) {
      const int32_t q = static_cast<int32_t>(rng() % 3) * 100;
      want.set(m.side, m.price, q);
      got.set(m.side, m.price, q);
    } else {
      want.apply(m);
      got.apply(m);
    }
    const Touch a = want.touch(), b = got.touch();
    REQUIRE(a.bid == b.bid);
    REQUIRE(a.bid_sz == b.bid_sz);
    REQUIRE(a.ask == b.ask);
    REQUIRE(a.ask_sz == b.ask_sz);
    REQUIRE(want.size_at(m.side, m.price) == got.size_at(m.side, m.price));
  }
}
