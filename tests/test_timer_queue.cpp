#include <gtest/gtest.h>

#include <vector>

#include "fleetsim/rng.hpp"
#include "fleetsim/timer_queue.hpp"

using namespace fleetsim;

TEST(TimerQueue, PopsInDeadlineOrder) {
  TimerQueue q;
  Rng rng(42);
  for (std::uint32_t i = 0; i < 1000; ++i) {
    q.push(static_cast<Nanos>(rng.next() % 1'000'000), i, 0);
  }
  Nanos last = -1;
  std::size_t popped = 0;
  while (!q.empty()) {
    EXPECT_GE(q.top().deadline, last);
    last = q.top().deadline;
    q.pop();
    ++popped;
  }
  EXPECT_EQ(popped, 1000U);
}

TEST(TimerQueue, StaleTokensIdentifyCancelledEntries) {
  // The worker cancels by bumping a per-device token; old entries stay in the heap.
  TimerQueue q;
  std::uint32_t token = 0;
  q.push(100, 7, ++token);
  q.push(50, 7, ++token);  // reschedule earlier: supersedes the first entry
  std::vector<Nanos> fired;
  while (!q.empty()) {
    if (q.top().token == token) fired.push_back(q.top().deadline);
    q.pop();
  }
  EXPECT_EQ(fired, std::vector<Nanos>{50});
}

TEST(Rng, UniformStaysInRangeAndIsReproducible) {
  Rng a(7);
  Rng b(7);
  double sum = 0;
  for (int i = 0; i < 100'000; ++i) {
    const double u = a.uniform();
    ASSERT_GE(u, 0.0);
    ASSERT_LT(u, 1.0);
    ASSERT_EQ(u, b.uniform());
    sum += u;
  }
  EXPECT_NEAR(sum / 100'000, 0.5, 0.01);
}
