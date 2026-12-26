#pragma once
#include <bit>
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

  // Empty both sides, keeping the price window.
  void clear();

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

// The per-message path is defined here so callers can inline it.

namespace detail {
// First set bit >= from in a bitmap, or -1.
inline int scan_up(const std::vector<uint64_t>& v, int from) {
  int w = from >> 6;
  if (w >= static_cast<int>(v.size())) return -1;
  uint64_t word = v[w] & (~0ULL << (from & 63));
  while (word == 0) {
    if (++w >= static_cast<int>(v.size())) return -1;
    word = v[w];
  }
  return (w << 6) + std::countr_zero(word);
}

// Last set bit <= from in a bitmap, or -1.
inline int scan_down(const std::vector<uint64_t>& v, int from) {
  if (from < 0) return -1;
  int w = from >> 6;
  uint64_t word = v[w] & (~0ULL >> (63 - (from & 63)));
  while (word == 0) {
    if (--w < 0) return -1;
    word = v[w];
  }
  return (w << 6) + 63 - std::countl_zero(word);
}
}  // namespace detail

inline int Book::index_of(int32_t price) const {
  int64_t d = static_cast<int64_t>(price) - base_;
  if (d < 0 || d % tick_ != 0) return -1;
  int64_t idx = d / tick_;
  if (idx >= kLevels) return -1;
  return static_cast<int>(idx);
}

inline int Book::next_up(const Side& s, int from) {
  if (from >= kLevels) return -1;
  const int w = from >> 6;
  if (uint64_t word = s.bits[w] & (~0ULL << (from & 63))) return (w << 6) + std::countr_zero(word);
  const int nw = detail::scan_up(s.summary, w + 1);
  return nw < 0 ? -1 : (nw << 6) + std::countr_zero(s.bits[nw]);
}

inline int Book::next_down(const Side& s, int from) {
  if (from < 0) return -1;
  const int w = from >> 6;
  if (uint64_t word = s.bits[w] & (~0ULL >> (63 - (from & 63)))) return (w << 6) + 63 - std::countl_zero(word);
  const int nw = detail::scan_down(s.summary, w - 1);
  return nw < 0 ? -1 : (nw << 6) + 63 - std::countl_zero(s.bits[nw]);
}

inline void Book::add(Side& s, bool is_bid, int idx, int32_t q) {
  const int32_t before = s.size[idx];
  int64_t after = static_cast<int64_t>(before) + q;
  if (after > INT32_MAX) {
    ++clamps_;
    after = INT32_MAX;
  }
  s.size[idx] = static_cast<int32_t>(after);
  if (before == 0 && q > 0) {
    s.mark(idx);
    if (s.best < 0 || (is_bid ? idx > s.best : idx < s.best)) s.best = idx;
  }
}

inline void Book::remove(Side& s, bool is_bid, int idx, int32_t q) {
  int32_t after = s.size[idx] - q;
  if (after < 0) {
    ++clamps_;
    after = 0;
  }
  s.size[idx] = after;
  if (after == 0) {
    s.clear(idx);
    if (idx == s.best) s.best = is_bid ? next_down(s, idx - 1) : next_up(s, idx + 1);
  }
}

inline void Book::set(int8_t side, int32_t price, int32_t size) {
  int idx = index_of(price);
  if (idx < 0 || size < 0) {
    ++out_of_range_;
    return;
  }
  Side& s = side_for(side);
  if (s.size[idx] != 0) remove(s, side > 0, idx, s.size[idx]);
  if (size > 0) add(s, side > 0, idx, size);
}

inline bool Book::apply(const Message& m) {
  switch (m.type) {
    case kAdd:
    case kCancel:
    case kDelete:
    case kExecute:
      break;
    default:
      return false;
  }
  int idx = index_of(m.price);
  if (idx < 0) {
    ++out_of_range_;
    return false;
  }
  Side& s = side_for(m.side);
  if (m.type == kAdd)
    add(s, m.side > 0, idx, m.size);
  else
    remove(s, m.side > 0, idx, m.size);
  return true;
}

}  // namespace obr
