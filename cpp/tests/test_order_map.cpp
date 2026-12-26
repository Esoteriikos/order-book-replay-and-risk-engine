#include <catch2/catch_test_macros.hpp>
#include <random>
#include <unordered_map>
#include <vector>

#include "obr/order_map.hpp"

using namespace obr;

TEST_CASE("random inserts, lookups and erases agree with std::unordered_map") {
  std::mt19937_64 rng(11);
  OrderMap m(8);  // small, so it grows several times
  std::unordered_map<uint64_t, int32_t> ref;
  std::vector<uint64_t> ids;
  for (int step = 0; step < 200'000; ++step) {
    if (rng() % 100 < 52 || ids.empty()) {
      const uint64_t id = rng() % 4 ? rng() % 50'000 : rng();
      const int32_t size = 1 + static_cast<int32_t>(rng() % 1000);
      const bool fresh = ref.emplace(id, size).second;
      REQUIRE(m.insert({id, 100, size, 1}) == fresh);
      if (fresh) ids.push_back(id);
    } else {
      const size_t k = rng() % ids.size();
      Order* o = m.find(ids[k]);
      REQUIRE(o != nullptr);
      REQUIRE(o->size == ref[ids[k]]);
      m.erase(o);
      ref.erase(ids[k]);
      ids[k] = ids.back();
      ids.pop_back();
    }
    REQUIRE(m.size() == ref.size());
  }
  for (const auto& [id, size] : ref) {
    Order* o = m.find(id);
    REQUIRE(o != nullptr);
    REQUIRE(o->size == size);
  }
  for (int i = 0; i < 10'000; ++i) {
    const uint64_t id = rng();
    REQUIRE((m.find(id) != nullptr) == ref.contains(id));
  }
}

TEST_CASE("id zero is an ordinary id and duplicates are refused") {
  OrderMap m;
  CHECK(m.find(0) == nullptr);
  CHECK(m.insert({0, 100, 5, 1}));
  CHECK_FALSE(m.insert({0, 200, 9, -1}));
  REQUIRE(m.find(0) != nullptr);
  CHECK(m.find(0)->price == 100);
}

TEST_CASE("constant churn does not grow the table") {
  OrderMap m(64);
  const size_t cap = m.capacity();
  for (uint64_t id = 0; id < 1'000'000; ++id) {
    m.insert({id, 100, 1, 1});
    if (id >= 64) m.erase(m.find(id - 64));
  }
  CHECK(m.capacity() == cap);
  CHECK(m.size() == 64);
}
