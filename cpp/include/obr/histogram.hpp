#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace obr {

// HDR-style latency histogram in nanoseconds: one bucket per value below 16,
// then 16 linear sub-buckets per power of two. Relative error per bucket is
// at most 1/16. Percentiles return the bucket's highest value, as HDR does.
class Histogram {
 public:
  static constexpr int kSubBuckets = 16;
  static constexpr int kBuckets = kSubBuckets * 61;  // covers 64-bit values

  Histogram();
  void record(uint64_t v);
  void merge(const Histogram& o);

  uint64_t count() const { return count_; }
  uint64_t min() const { return count_ ? min_ : 0; }
  uint64_t max() const { return max_; }
  double mean() const { return count_ ? static_cast<double>(sum_) / static_cast<double>(count_) : 0.0; }
  uint64_t percentile(double p) const;  // p in [0, 100]

  static int bucket_index(uint64_t v);
  static uint64_t bucket_low(int idx);
  static uint64_t bucket_high(int idx);

  // JSON array of [low, high, count] for non-empty buckets.
  std::string buckets_json() const;

 private:
  std::vector<uint64_t> counts_;
  uint64_t count_ = 0;
  uint64_t sum_ = 0;
  uint64_t min_ = ~0ULL;
  uint64_t max_ = 0;
};

}  // namespace obr
