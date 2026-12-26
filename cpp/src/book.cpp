#include "obr/book.hpp"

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

void Book::clear() {
  for (Side* s : {&bid_, &ask_}) {
    for (int i = next_up(*s, 0); i >= 0; i = next_up(*s, i + 1)) {
      s->size[i] = 0;
      s->clear(i);
    }
    s->best = -1;
  }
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
