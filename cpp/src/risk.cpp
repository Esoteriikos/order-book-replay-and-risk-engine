#include "obr/risk.hpp"

#include <cmath>
#include <cstdlib>

namespace obr {

Risk::Risk(const RiskConfig& cfg) : cfg_(cfg), ring_(static_cast<size_t>(cfg.window), 0.0) {}

void Risk::update(const Book& book, Record& r) {
  const bool hb = book.has_bid();
  const bool ha = book.has_ask();
  r.bid = hb ? book.best_bid() : 0;
  r.ask = ha ? book.best_ask() : 0;
  r.bid_sz = hb ? book.best_bid_size() : 0;
  r.ask_sz = ha ? book.best_ask_size() : 0;
  r.position = position_;

  if (hb && ha) {
    double new_mid = (static_cast<double>(r.bid) + static_cast<double>(r.ask)) / 2.0 / 10000.0;
    spread_ = (static_cast<double>(r.ask) - static_cast<double>(r.bid)) / 10000.0;
    double tot = static_cast<double>(r.bid_sz) + static_cast<double>(r.ask_sz);
    imbalance_ = tot > 0.0 ? (static_cast<double>(r.bid_sz) - static_cast<double>(r.ask_sz)) / tot : 0.0;
    if (mid_ > 0.0) {
      double ret = (new_mid - mid_) / mid_;
      if (n_ == cfg_.window) {
        double old = ring_[static_cast<size_t>(head_)];
        sum_ -= old;
        sumsq_ -= old * old;
      } else {
        ++n_;
      }
      ring_[static_cast<size_t>(head_)] = ret;
      head_ = head_ + 1 == cfg_.window ? 0 : head_ + 1;
      sum_ += ret;
      sumsq_ += ret * ret;
    }
    mid_ = new_mid;
  } else {
    r.flags |= kFlagOneSided;
  }

  double stdev = 0.0;
  if (n_ >= 2) {
    double nn = static_cast<double>(n_);
    double var = (sumsq_ - sum_ * sum_ / nn) / (nn - 1.0);
    if (var < 0.0) var = 0.0;
    stdev = std::sqrt(var);
  }
  double abs_pos = static_cast<double>(position_ < 0 ? -position_ : position_);
  r.exposure = static_cast<double>(position_) * mid_;
  var_ = abs_pos * mid_ * cfg_.z * stdev;
  r.var = var_;
}

}  // namespace obr
