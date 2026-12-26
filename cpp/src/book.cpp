#include "obr/book.hpp"

#include <bit>
#include <cstring>

namespace obr {

namespace {
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

inline void fnv_bytes(uint64_t& h, const void* p, size_t n) {
  const auto* b = static_cast<const unsigned char*>(p);
  for (size_t i = 0; i < n; ++i) {
    h ^= b[i];
    h *= kFnvPrime;
  }
}
template <class T>
inline void fnv(uint64_t& h, T v) {
  unsigned char buf[sizeof(T)];
  std::memcpy(buf, &v, sizeof(T));  // little-endian hosts only
  fnv_bytes(h, buf, sizeof(T));
}
}  // namespace

Book::Book(int32_t base_price, int32_t tick) : base_(base_price), tick_(tick) {
  for (Side* s : {&bid_, &ask_}) {
    s->size.assign(kLevels, 0);
    s->bits.assign(kLevels / 64, 0);
    s->summary.assign(kLevels / 4096, 0);
    s->best = -1;
  }
}

Book Book::centred(int32_t mid_price, int32_t tick) {
  int64_t half = static_cast<int64_t>(kLevels / 2) * tick;
  int64_t base = static_cast<int64_t>(mid_price) - half;
  if (base < 0) base = 0;
  base -= base % tick;
  return Book(static_cast<int32_t>(base), tick);
}

int Book::index_of(int32_t price) const {
  int64_t d = static_cast<int64_t>(price) - base_;
  if (d < 0 || d % tick_ != 0) return -1;
  int64_t idx = d / tick_;
  if (idx >= kLevels) return -1;
  return static_cast<int>(idx);
}

namespace {
// First set bit >= from in a bitmap, or -1.
int scan_up(const std::vector<uint64_t>& v, int from) {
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
int scan_down(const std::vector<uint64_t>& v, int from) {
  if (from < 0) return -1;
  int w = from >> 6;
  uint64_t word = v[w] & (~0ULL >> (63 - (from & 63)));
  while (word == 0) {
    if (--w < 0) return -1;
    word = v[w];
  }
  return (w << 6) + 63 - std::countl_zero(word);
}
}  // namespace

int Book::next_up(const Side& s, int from) {
  if (from >= kLevels) return -1;
  const int w = from >> 6;
  if (uint64_t word = s.bits[w] & (~0ULL << (from & 63))) return (w << 6) + std::countr_zero(word);
  const int nw = scan_up(s.summary, w + 1);
  return nw < 0 ? -1 : (nw << 6) + std::countr_zero(s.bits[nw]);
}

int Book::next_down(const Side& s, int from) {
  if (from < 0) return -1;
  const int w = from >> 6;
  if (uint64_t word = s.bits[w] & (~0ULL >> (63 - (from & 63)))) return (w << 6) + 63 - std::countl_zero(word);
  const int nw = scan_down(s.summary, w - 1);
  return nw < 0 ? -1 : (nw << 6) + 63 - std::countl_zero(s.bits[nw]);
}

void Book::add(Side& s, bool is_bid, int idx, int32_t q) {
  int32_t before = s.size[idx];
  s.size[idx] = before + q;
  if (before == 0 && q > 0) {
    s.mark(idx);
    if (s.best < 0 || (is_bid ? idx > s.best : idx < s.best)) s.best = idx;
  }
}

void Book::remove(Side& s, bool is_bid, int idx, int32_t q) {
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

void Book::set(int8_t side, int32_t price, int32_t size) {
  int idx = index_of(price);
  if (idx < 0 || size < 0) {
    ++out_of_range_;
    return;
  }
  Side& s = side_for(side);
  if (s.size[idx] != 0) remove(s, side > 0, idx, s.size[idx]);
  if (size > 0) add(s, side > 0, idx, size);
}

bool Book::apply(const Message& m) {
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

int32_t Book::size_at(int8_t side, int32_t price) const {
  int idx = index_of(price);
  return idx < 0 ? 0 : side_for(side).size[idx];
}

void Book::top(int8_t side, int n, std::vector<Level>& out) const {
  out.clear();
  const Side& s = side_for(side);
  int idx = s.best;
  while (idx >= 0 && static_cast<int>(out.size()) < n) {
    out.push_back({price_at(idx), s.size[idx]});
    idx = side > 0 ? next_down(s, idx - 1) : next_up(s, idx + 1);
  }
}

uint64_t Book::hash(int64_t position, uint64_t seq) const {
  uint64_t h = kFnvOffset;
  for (const Side* s : {&bid_, &ask_}) {
    for (int idx = next_up(*s, 0); idx >= 0; idx = next_up(*s, idx + 1)) {
      fnv(h, price_at(idx));
      fnv(h, s->size[idx]);
    }
  }
  fnv(h, position);
  fnv(h, seq);
  return h;
}

}  // namespace obr
