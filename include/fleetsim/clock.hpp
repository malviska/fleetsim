#pragma once

#include <chrono>
#include <cstdint>

namespace fleetsim {

/// Monotonic nanoseconds. All scheduling and latency measurement uses this clock.
using Nanos = std::int64_t;

constexpr Nanos kMicrosecond = 1'000;
constexpr Nanos kMillisecond = 1'000'000;
constexpr Nanos kSecond = 1'000'000'000;

inline Nanos monotonicNow() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

constexpr double toSeconds(Nanos ns) noexcept { return static_cast<double>(ns) / 1e9; }

}  // namespace fleetsim
