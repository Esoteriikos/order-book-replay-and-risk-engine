#pragma once
#include <cstdint>
#include <vector>

namespace obr {

struct Order {
  uint64_t id;
  int32_t price;
  int32_t size;  // 0 marks an empty slot; a resting order always has shares
  int8_t side;
};

// Resting orders by id, for feeds whose cancels and executions carry only the
// id. Open addressing with linear probing in one flat array, so a lookup
// touches one or two cache lines. Erasing shifts the rest of the run back
// instead of leaving tombstones: a feed deletes nearly every order it adds,
// and tombstones would make every probe longer as the day goes on.
class OrderMap {
 public:
  explicit OrderMap(size_t expected = 1 << 12);

  // Returns false and changes nothing if the id is already resting.
  bool insert(const Order& o);
  Order* find(uint64_t id);
  void erase(Order* o);
  void clear();

  size_t size() const { return count_; }
  size_t capacity() const { return slots_.size(); }

 private:
  size_t home(uint64_t id) const { return static_cast<size_t>((id * 0x9E3779B97F4A7C15ULL) >> shift_); }
  void grow();

  std::vector<Order> slots_;
  size_t mask_ = 0;
  int shift_ = 0;
  size_t count_ = 0;
};

}  // namespace obr
