#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "fleetsim/clock.hpp"

namespace fleetsim {

struct TimerEntry {
  Nanos deadline;
  std::uint32_t id;     ///< owner (device index)
  std::uint32_t token;  ///< owner's token when scheduled; a mismatch means "cancelled"
};

/// Binary min-heap of deadlines with lazy cancellation: rescheduling bumps the owner's
/// token instead of searching the heap, and stale entries are skipped when popped.
/// O(log n) push/pop for any number of devices; no allocation once warmed up.
class TimerQueue {
 public:
  void push(Nanos deadline, std::uint32_t id, std::uint32_t token) {
    heap_.push_back({deadline, id, token});
    std::push_heap(heap_.begin(), heap_.end(), Later{});
  }

  void pop() {
    std::pop_heap(heap_.begin(), heap_.end(), Later{});
    heap_.pop_back();
  }

  const TimerEntry& top() const noexcept { return heap_.front(); }
  bool empty() const noexcept { return heap_.empty(); }
  std::size_t size() const noexcept { return heap_.size(); }
  void reserve(std::size_t n) { heap_.reserve(n); }

 private:
  struct Later {
    bool operator()(const TimerEntry& a, const TimerEntry& b) const noexcept {
      return a.deadline > b.deadline;
    }
  };
  std::vector<TimerEntry> heap_;
};

}  // namespace fleetsim
