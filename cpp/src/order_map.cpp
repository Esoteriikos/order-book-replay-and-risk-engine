#include "obr/order_map.hpp"

#include <algorithm>
#include <bit>

namespace obr {

OrderMap::OrderMap(size_t expected) {
  const size_t cap = std::bit_ceil(expected < 8 ? size_t{16} : expected * 2);
  slots_.assign(cap, Order{});
  mask_ = cap - 1;
  shift_ = 64 - std::countr_zero(cap);
}

bool OrderMap::insert(const Order& o) {
  if ((count_ + 1) * 4 > slots_.size() * 3) grow();
  size_t i = home(o.id);
  while (slots_[i].size != 0) {
    if (slots_[i].id == o.id) return false;
    i = (i + 1) & mask_;
  }
  slots_[i] = o;
  ++count_;
  return true;
}

Order* OrderMap::find(uint64_t id) {
  size_t i = home(id);
  while (slots_[i].size != 0) {
    if (slots_[i].id == id) return &slots_[i];
    i = (i + 1) & mask_;
  }
  return nullptr;
}

void OrderMap::erase(Order* o) {
  size_t hole = static_cast<size_t>(o - slots_.data());
  size_t i = hole;
  while (true) {
    i = (i + 1) & mask_;
    if (slots_[i].size == 0) break;
    // Move an entry back only if the hole lies between its home and its slot.
    if (((i - home(slots_[i].id)) & mask_) >= ((i - hole) & mask_)) {
      slots_[hole] = slots_[i];
      hole = i;
    }
  }
  slots_[hole].size = 0;
  --count_;
}

void OrderMap::clear() {
  std::fill(slots_.begin(), slots_.end(), Order{});
  count_ = 0;
}

void OrderMap::grow() {
  std::vector<Order> old = std::move(slots_);
  slots_.assign(old.size() * 2, Order{});
  mask_ = slots_.size() - 1;
  --shift_;
  count_ = 0;
  for (const Order& o : old)
    if (o.size != 0) insert(o);
}

}  // namespace obr
