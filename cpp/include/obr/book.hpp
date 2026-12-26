#pragma once
#include <cstdint>
#include <vector>

#include "obr/message.hpp"

namespace obr {

struct Level {
  int32_t price;
  int32_t size;
};

// Price-level book for one instrument. Each side is a flat array of sizes
// indexed by price tick, plus a two-level bitmap so the next non-empty level
// after the touch empties is found with bit scans: one bit per level, and one
// summary bit per 64 levels so a search over an empty side stays short.
class Book {
 public:
  static constexpr int kLevels = 1 << 17;

  // base_price: price of index 0. tick: price step per index.
  Book(int32_t base_price, int32_t tick);

  // Build a book centred on mid with the given tick.
  static Book centred(int32_t mid_price, int32_t tick);

  // Set a level's size directly: seeding, and levels entering or leaving the
  // feed's visible depth. Size 0 removes the level.
  void set(int8_t side, int32_t price, int32_t size);

  // Apply a feed message. Returns false if the message did not touch the
  // book (hidden execution, cross, halt, own fill, out of range).
  bool apply(const Message& m);

  bool has_bid() const { return bid_.best >= 0; }
  bool has_ask() const { return ask_.best >= 0; }
  int32_t best_bid() const { return price_at(bid_.best); }
  int32_t best_ask() const { return price_at(ask_.best); }
  int32_t best_bid_size() const { return bid_.size[bid_.best]; }
  int32_t best_ask_size() const { return ask_.size[ask_.best]; }

  int32_t size_at(int8_t side, int32_t price) const;

  // Top n levels from the touch outward. Bids descending, asks ascending.
  void top(int8_t side, int n, std::vector<Level>& out) const;

  // FNV-1a 64 over every non-empty level (price, size) bids ascending then
  // asks ascending, then position and seq.
  uint64_t hash(int64_t position, uint64_t seq) const;

  uint64_t clamps() const { return clamps_; }
  uint64_t out_of_range() const { return out_of_range_; }
  int32_t tick() const { return tick_; }
  int32_t base_price() const { return base_; }

 private:
  struct Side {
    std::vector<int32_t> size;
    std::vector<uint64_t> bits;     // bit i: level i is non-empty
    std::vector<uint64_t> summary;  // bit w: bits[w] is non-zero
    void mark(int idx) {
      bits[idx >> 6] |= 1ULL << (idx & 63);
      summary[idx >> 12] |= 1ULL << ((idx >> 6) & 63);
    }
    void clear(int idx) {
      if ((bits[idx >> 6] &= ~(1ULL << (idx & 63))) == 0) summary[idx >> 12] &= ~(1ULL << ((idx >> 6) & 63));
    }
    int best = -1;
  };

  int32_t price_at(int idx) const { return base_ + idx * tick_; }
  int index_of(int32_t price) const;
  Side& side_for(int8_t side) { return side > 0 ? bid_ : ask_; }
  const Side& side_for(int8_t side) const { return side > 0 ? bid_ : ask_; }
  static int next_up(const Side& s, int from);    // first set bit >= from
  static int next_down(const Side& s, int from);  // last set bit <= from
  void add(Side& s, bool is_bid, int idx, int32_t q);
  void remove(Side& s, bool is_bid, int idx, int32_t q);

  int32_t base_;
  int32_t tick_;
  Side bid_;
  Side ask_;
  uint64_t clamps_ = 0;
  uint64_t out_of_range_ = 0;
};

}  // namespace obr
