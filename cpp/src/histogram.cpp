#include "obr/histogram.hpp"

#include <bit>
#include <cmath>

namespace obr {

Histogram::Histogram() : counts_(kBuckets, 0) {}

int Histogram::bucket_index(uint64_t v) {
  if (v < 16) return static_cast<int>(v);
  int e = 63 - std::countl_zero(v);  // floor(log2 v) >= 4
  int sub = static_cast<int>((v >> (e - 4)) & 15);
  return kSubBuckets * (e - 3) + sub;
}

uint64_t Histogram::bucket_low(int idx) {
  if (idx < 16) return static_cast<uint64_t>(idx);
  int e = idx / kSubBuckets + 3;
  uint64_t sub = static_cast<uint64_t>(idx % kSubBuckets);
  return (16ULL + sub) << (e - 4);
}

uint64_t Histogram::bucket_high(int idx) {
  if (idx < 16) return static_cast<uint64_t>(idx);
  int e = idx / kSubBuckets + 3;
  return bucket_low(idx) + (1ULL << (e - 4)) - 1;
}

void Histogram::record(uint64_t v) {
  ++counts_[bucket_index(v)];
  ++count_;
  sum_ += v;
  if (v < min_) min_ = v;
  if (v > max_) max_ = v;
}

void Histogram::merge(const Histogram& o) {
  for (int i = 0; i < kBuckets; ++i) counts_[i] += o.counts_[i];
  count_ += o.count_;
  sum_ += o.sum_;
  if (o.count_ && o.min_ < min_) min_ = o.min_;
  if (o.max_ > max_) max_ = o.max_;
}

uint64_t Histogram::percentile(double p) const {
  if (count_ == 0) return 0;
  double want = std::ceil(p / 100.0 * static_cast<double>(count_));
  if (want < 1) want = 1;
  uint64_t acc = 0;
  for (int i = 0; i < kBuckets; ++i) {
    acc += counts_[i];
    if (static_cast<double>(acc) >= want) {
      uint64_t hi = bucket_high(i);
      return hi < max_ ? hi : max_;
    }
  }
  return max_;
}

std::string Histogram::buckets_json() const {
  std::string s = "[";
  bool first = true;
  for (int i = 0; i < kBuckets; ++i) {
    if (!counts_[i]) continue;
    if (!first) s += ",";
    first = false;
    s += "[" + std::to_string(bucket_low(i)) + "," + std::to_string(bucket_high(i)) + "," + std::to_string(counts_[i]) +
         "]";
  }
  s += "]";
  return s;
}

}  // namespace obr
