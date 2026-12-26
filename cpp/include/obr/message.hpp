#pragma once
#include <cstdint>

namespace obr {

// One feed event. LOBSTER types 1..7, plus 8 for an own fill (our extension,
// read from a separate fills file). Price is in units of 1e-4 dollars.
enum MsgType : uint8_t {
  kAdd = 1,
  kCancel = 2,         // partial cancel
  kDelete = 3,         // full cancel
  kExecute = 4,        // visible execution
  kExecuteHidden = 5,  // hidden execution: not in the book
  kCross = 6,
  kHalt = 7,
  kOwnFill = 8,
  kGap = 9,      // messages are missing here (made by the feed reader)
  kResync = 10,  // as kGap, and the book is reloaded from a snapshot
};

struct Message {
  int64_t ts_ns;  // nanoseconds after midnight
  uint64_t order_id;
  int32_t price;  // 1e-4 dollars
  int32_t size;
  uint8_t type;       // MsgType
  int8_t side;        // +1 buy, -1 sell, 0 if the feed gives only the order id
  uint16_t window_n;  // window updates to apply right after this message
  uint32_t row;       // sequence number in the feed
};
static_assert(sizeof(Message) == 32, "Message must stay 32 bytes");

// A level that entered or left the feed's visible depth. A level-N LOBSTER
// feed sends no message for it, so the size comes from the orderbook file
// (see python/obr/window.py). Size 0 means the level left.
struct WindowUpdate {
  int32_t price;
  int32_t size;
  int8_t side;
};

}  // namespace obr
