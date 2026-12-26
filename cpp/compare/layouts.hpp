#pragma once
// Alternative structures for one side of the book and for the order table,
// each with the same small interface, so they can replay the same messages.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "obr/book.hpp"
#include "obr/order_map.hpp"

namespace obr::compare {

struct Touch {
  int32_t bid, bid_sz, ask, ask_sz;
};

// The engine's own book.
class FlatTwoLevel {
 public:
  explicit FlatTwoLevel(int32_t mid) : b_(Book::centred(mid, 100)) {}
  void set(int8_t side, int32_t px, int32_t q) { b_.set(side, px, q); }
  void apply(const Message& m) { b_.apply(m); }
  Touch touch() const {
    return {b_.has_bid() ? b_.best_bid() : 0, b_.has_bid() ? b_.best_bid_size() : 0, b_.has_ask() ? b_.best_ask() : 0,
            b_.has_ask() ? b_.best_ask_size() : 0};
  }
  int32_t size_at(int8_t side, int32_t px) const { return b_.size_at(side, px); }
  size_t bytes() const { return 2 * (Book::kLevels * 4 + Book::kLevels / 8 + Book::kLevels / 512); }

 private:
  Book b_;
};

// The same flat array, finding the next level by reading sizes one by one.
struct ScanSide {
  std::vector<int32_t> size = std::vector<int32_t>(Book::kLevels, 0);
  int next(int from, int step) const {
    for (int i = from; i >= 0 && i < Book::kLevels; i += step)
      if (size[static_cast<size_t>(i)] != 0) return i;
    return -1;
  }
  void changed(int) {}
  static size_t bytes() { return Book::kLevels * 4; }
};

// The same flat array with one bit per level.
struct BitmapSide {
  std::vector<int32_t> size = std::vector<int32_t>(Book::kLevels, 0);
  std::vector<uint64_t> bits = std::vector<uint64_t>(Book::kLevels / 64, 0);
  int next(int from, int step) const {
    if (from < 0 || from >= Book::kLevels) return -1;
    int w = from >> 6;
    uint64_t word = bits[static_cast<size_t>(w)] & (step > 0 ? ~0ULL << (from & 63) : ~0ULL >> (63 - (from & 63)));
    while (word == 0) {
      w += step;
      if (w < 0 || w >= static_cast<int>(bits.size())) return -1;
      word = bits[static_cast<size_t>(w)];
    }
    return (w << 6) + (step > 0 ? std::countr_zero(word) : 63 - std::countl_zero(word));
  }
  void changed(int i) {
    const uint64_t bit = 1ULL << (i & 63);
    uint64_t& w = bits[static_cast<size_t>(i >> 6)];
    w = size[static_cast<size_t>(i)] != 0 ? w | bit : w & ~bit;
  }
  static size_t bytes() { return Book::kLevels * 4 + Book::kLevels / 8; }
};

template <class SideT>
class Flat {
 public:
  explicit Flat(int32_t mid) : base_(std::max(0, mid - Book::kLevels / 2 * 100) / 100 * 100) {}
  void set(int8_t side, int32_t px, int32_t q) {
    change(side, px, [q](int32_t) { return q; });
  }
  void apply(const Message& m) {
    if (m.type < kAdd || m.type > kExecute) return;
    const int32_t d = m.type == kAdd ? m.size : -m.size;
    change(m.side, m.price, [d](int32_t have) { return std::max(0, have + d); });
  }
  Touch touch() const { return {price(best_[0]), at(0, best_[0]), price(best_[1]), at(1, best_[1])}; }
  int32_t size_at(int8_t side, int32_t px) const { return at(side > 0 ? 0 : 1, index(px)); }
  size_t bytes() const { return 2 * SideT::bytes(); }

 private:
  int index(int32_t px) const {
    const int32_t d = px - base_;
    return d < 0 || d % 100 != 0 || d / 100 >= Book::kLevels ? -1 : d / 100;
  }
  int32_t price(int i) const { return i < 0 ? 0 : base_ + i * 100; }
  int32_t at(int s, int i) const { return i < 0 ? 0 : side_[s].size[static_cast<size_t>(i)]; }
  template <class F>
  void change(int8_t side, int32_t px, F f) {
    const int i = index(px);
    if (i < 0) return;
    const int s = side > 0 ? 0 : 1;
    const int in = side > 0 ? -1 : 1;  // direction away from the touch
    int32_t& q = side_[s].size[static_cast<size_t>(i)];
    q = f(q);
    side_[s].changed(i);
    if (q != 0) {
      if (best_[s] < 0 || (i - best_[s]) * in < 0) best_[s] = i;
    } else if (i == best_[s]) {
      best_[s] = side_[s].next(i, in);
    }
  }
  int32_t base_;
  SideT side_[2];
  int best_[2] = {-1, -1};
};

using FlatScan = Flat<ScanSide>;
using FlatBitmap = Flat<BitmapSide>;

// One tree node per occupied level.
class TreeMap {
 public:
  explicit TreeMap(int32_t) {}
  void set(int8_t side, int32_t px, int32_t q) {
    auto& m = side > 0 ? bids_ : asks_;
    if (q > 0)
      m[px] = q;
    else
      m.erase(px);
  }
  void apply(const Message& m) {
    if (m.type < kAdd || m.type > kExecute) return;
    auto& s = m.side > 0 ? bids_ : asks_;
    if (m.type == kAdd) {
      s[m.price] += m.size;
      return;
    }
    auto it = s.find(m.price);
    if (it != s.end() && (it->second -= m.size) <= 0) s.erase(it);
  }
  Touch touch() const {
    Touch t{};
    if (!bids_.empty()) t.bid = bids_.rbegin()->first, t.bid_sz = bids_.rbegin()->second;
    if (!asks_.empty()) t.ask = asks_.begin()->first, t.ask_sz = asks_.begin()->second;
    return t;
  }
  int32_t size_at(int8_t side, int32_t px) const {
    const auto& m = side > 0 ? bids_ : asks_;
    auto it = m.find(px);
    return it == m.end() ? 0 : it->second;
  }
  size_t bytes() const { return (bids_.size() + asks_.size()) * 48; }  // node with header and malloc rounding

 private:
  std::map<int32_t, int32_t> bids_, asks_;
};

// Occupied levels only, sorted with the touch at the back, so most changes
// move few elements.
class SortedVector {
 public:
  explicit SortedVector(int32_t) {}
  void set(int8_t side, int32_t px, int32_t q) {
    change(side, px, [q](int32_t) { return q; });
  }
  void apply(const Message& m) {
    if (m.type < kAdd || m.type > kExecute) return;
    const int32_t d = m.type == kAdd ? m.size : -m.size;
    change(m.side, m.price, [d](int32_t have) { return std::max(0, have + d); });
  }
  Touch touch() const {
    Touch t{};
    if (!v_[0].empty()) t.bid = v_[0].back().price, t.bid_sz = v_[0].back().size;
    if (!v_[1].empty()) t.ask = v_[1].back().price, t.ask_sz = v_[1].back().size;
    return t;
  }
  int32_t size_at(int8_t side, int32_t px) const {
    for (const Level& l : v_[side > 0 ? 0 : 1])
      if (l.price == px) return l.size;
    return 0;
  }
  size_t bytes() const { return (v_[0].capacity() + v_[1].capacity()) * sizeof(Level); }

 private:
  template <class F>
  void change(int8_t side, int32_t px, F f) {
    auto& v = v_[side > 0 ? 0 : 1];
    size_t i = v.size();  // first element at or before px, walking from the touch
    while (i > 0 && (v[i - 1].price - px) * side > 0) --i;
    if (i > 0 && v[i - 1].price == px) {
      if ((v[i - 1].size = f(v[i - 1].size)) == 0) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i - 1));
    } else if (const int32_t q = f(0); q > 0) {
      v.insert(v.begin() + static_cast<std::ptrdiff_t>(i), {px, q});
    }
  }
  std::vector<Level> v_[2];
};

// The engine's order table and the standard one, behind one interface.
class FlatOrders {
 public:
  void add(const Message& m) { map_.insert({m.order_id, m.price, m.size, m.side}); }
  int32_t reduce(uint64_t id, int32_t q, bool all) {
    Order* o = map_.find(id);
    if (!o) return 0;
    const int32_t px = o->price;
    if (all || q >= o->size)
      map_.erase(o);
    else
      o->size -= q;
    return px;
  }
  size_t size() const { return map_.size(); }

 private:
  OrderMap map_{1 << 16};
};

class StdOrders {
 public:
  StdOrders() { map_.reserve(1 << 16); }
  void add(const Message& m) { map_.emplace(m.order_id, Order{m.order_id, m.price, m.size, m.side}); }
  int32_t reduce(uint64_t id, int32_t q, bool all) {
    auto it = map_.find(id);
    if (it == map_.end()) return 0;
    const int32_t px = it->second.price;
    if (all || q >= it->second.size)
      map_.erase(it);
    else
      it->second.size -= q;
    return px;
  }
  size_t size() const { return map_.size(); }

 private:
  std::unordered_map<uint64_t, Order> map_;
};

}  // namespace obr::compare
