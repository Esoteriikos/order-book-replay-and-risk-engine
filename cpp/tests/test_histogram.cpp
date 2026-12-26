#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <random>
#include <vector>

#include "obr/histogram.hpp"

using obr::Histogram;

TEST_CASE("buckets tile the range without gaps") {
  for (int i = 0; i + 1 < Histogram::kBuckets; ++i) {
    REQUIRE(Histogram::bucket_high(i) + 1 == Histogram::bucket_low(i + 1));
    REQUIRE(Histogram::bucket_index(Histogram::bucket_low(i)) == i);
    REQUIRE(Histogram::bucket_index(Histogram::bucket_high(i)) == i);
  }
  CHECK(Histogram::bucket_index(~0ULL) == Histogram::kBuckets - 1);
}

TEST_CASE("percentiles stay within one bucket of the sorted sample") {
  std::mt19937_64 rng(3);
  std::lognormal_distribution<double> d(5.0, 1.5);
  Histogram h;
  std::vector<uint64_t> v;
  for (int i = 0; i < 100'000; ++i) {
    v.push_back(static_cast<uint64_t>(d(rng)));
    h.record(v.back());
  }
  std::sort(v.begin(), v.end());
  for (double p : {50.0, 90.0, 99.0, 99.9}) {
    const uint64_t exact = v[static_cast<size_t>(std::ceil(p / 100.0 * 100'000)) - 1];
    CHECK(Histogram::bucket_index(h.percentile(p)) == Histogram::bucket_index(exact));
  }
  CHECK(h.percentile(100) == v.back());
}

TEST_CASE("merging equals recording everything in one histogram") {
  Histogram a, b, all;
  for (uint64_t v = 0; v < 5000; v += 7) {
    (v % 2 ? a : b).record(v * v);
    all.record(v * v);
  }
  a.merge(b);
  CHECK(a.count() == all.count());
  CHECK(a.min() == all.min());
  CHECK(a.max() == all.max());
  CHECK(a.buckets_json() == all.buckets_json());
}

TEST_CASE("an empty histogram reports zeros") {
  Histogram h;
  CHECK(h.percentile(99) == 0);
  CHECK(h.min() == 0);
}
