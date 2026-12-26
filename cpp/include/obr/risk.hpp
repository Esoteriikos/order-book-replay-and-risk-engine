#pragma once
#include <cstdint>
#include <vector>

#include "obr/book.hpp"

namespace obr {

// Binary log record, 64 bytes, little-endian. See docs/record.md.
struct Record {
  uint64_t seq;         // 0  message index within the instrument
  int64_t ts_ns;        // 8  message timestamp, ns after midnight
  int32_t bid;          // 16 best bid price (1e-4 $), 0 if none
  int32_t ask;          // 20 best ask price, 0 if none
  int32_t bid_sz;       // 24
  int32_t ask_sz;       // 28
  int64_t position;     // 32 shares, signed
  double exposure;      // 40 position * mid, dollars
  double var;           // 48 99% parametric VaR, dollars
  uint32_t latency_ns;  // 56 engine time for this message
  uint16_t instrument;  // 60
  uint8_t type;         // 62 MsgType
  uint8_t flags;  // 63 bit0 clamp, bit1 out of range, bit2 own fill, bit3 one-sided, bit4 gap, bit5 book unreliable
                  // since a gap
};
static_assert(sizeof(Record) == 64, "Record must stay 64 bytes");

enum RecordFlags : uint8_t {
  kFlagClamp = 1,
  kFlagOutOfRange = 2,
  kFlagOwnFill = 4,
  kFlagOneSided = 8,
  kFlagGap = 16,
  kFlagStale = 32,
};

struct RiskConfig {
  int window = 1000;  // messages in the rolling return window
  double z = 2.326;   // 99% one-sided normal quantile
};

// Rolling parametric VaR state. Same arithmetic order as the Python baseline
// so both produce identical doubles.
class Risk {
 public:
  explicit Risk(const RiskConfig& cfg);

  void on_fill(int8_t side, int32_t size) { position_ += side > 0 ? size : -size; }

  // Recompute after a book change. Fills in bid/ask/sizes/exposure/var of r.
  void update(const Book& book, Record& r);

  int64_t position() const { return position_; }
  double mid() const { return mid_; }
  double spread() const { return spread_; }
  double imbalance() const { return imbalance_; }
  double var() const { return var_; }

 private:
  RiskConfig cfg_;
  int64_t position_ = 0;
  double mid_ = 0.0;
  double spread_ = 0.0;
  double imbalance_ = 0.0;
  double var_ = 0.0;
  std::vector<double> ring_;
  int head_ = 0;
  int n_ = 0;
  double sum_ = 0.0;
  double sumsq_ = 0.0;
};

}  // namespace obr
