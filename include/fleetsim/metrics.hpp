#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "fleetsim/clock.hpp"

namespace fleetsim {

/// Counter written by exactly one thread and read by any. A relaxed load+store
/// replaces a locked read-modify-write, keeping the hot path free of atomic RMWs.
class Counter {
 public:
  void add(std::uint64_t n = 1) noexcept {
    value_.store(value_.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
  }
  std::uint64_t get() const noexcept { return value_.load(std::memory_order_relaxed); }

 private:
  std::atomic<std::uint64_t> value_{0};
};

/// Single-writer gauge (e.g. currently connected sockets).
class Gauge {
 public:
  void add(std::int64_t delta) noexcept {
    value_.store(value_.load(std::memory_order_relaxed) + delta, std::memory_order_relaxed);
  }
  std::int64_t get() const noexcept { return value_.load(std::memory_order_relaxed); }

 private:
  std::atomic<std::int64_t> value_{0};
};

/// Log-linear latency histogram (HdrHistogram-style): 16 linear sub-buckets per power
/// of two, so every recorded value is within ~6% of its bucket. Fixed memory, O(1) record,
/// single writer; snapshots can be taken from any thread and merged across workers.
class LatencyHistogram {
 public:
  static constexpr int kSubBucketBits = 4;
  static constexpr std::size_t kSubBuckets = std::size_t{1} << kSubBucketBits;
  static constexpr int kMaxExponent = 40;  // 2^40 ns ~= 18 minutes
  static constexpr std::size_t kBuckets =
      static_cast<std::size_t>(kMaxExponent - kSubBucketBits + 2) * kSubBuckets;

  struct Snapshot {
    std::array<std::uint64_t, kBuckets> counts{};
    std::uint64_t total = 0;
    Nanos max = 0;

    void merge(const Snapshot& other) noexcept;
    /// Counts recorded since `earlier` (max is not interval-accurate and is kept as-is).
    Snapshot since(const Snapshot& earlier) const noexcept;
    /// Value at percentile `p` (0..100); 0 if empty.
    Nanos percentile(double p) const noexcept;
  };

  void record(Nanos value) noexcept;
  Snapshot snapshot() const noexcept;

  static std::size_t bucketIndex(std::uint64_t value) noexcept;
  static std::uint64_t bucketLow(std::size_t index) noexcept;   ///< inclusive
  static std::uint64_t bucketHigh(std::size_t index) noexcept;  ///< exclusive

 private:
  std::array<Counter, kBuckets> counts_{};
  std::atomic<Nanos> max_{0};
};

/// Per-worker simulator metrics. Cache-line aligned so workers never false-share.
struct alignas(64) SimMetrics {
  Gauge online;
  Gauge connecting;
  Counter connects;
  Counter reconnects;
  Counter connectFailures;
  Counter connectTimeouts;
  Counter disconnects;
  Counter framesSent;
  Counter bytesSent;
  Counter framesReceived;
  Counter bytesReceived;
  Counter acks;
  Counter backpressureDrops;
  Counter devicesFinished;
  LatencyHistogram ackLatency;   ///< send -> matching server ACK
  LatencyHistogram scheduleLag;  ///< how late each send fired vs. its schedule
  LatencyHistogram connectTime;  ///< connect() start -> handshake complete
};

/// Human-friendly formatting helpers used by reports.
std::string formatDuration(Nanos ns);   // "850us", "1.23ms", "2.50s"
std::string formatCount(double value);  // "950", "12.3k", "1.05M"
std::string formatBytes(double bytes);  // "512 B", "12.3 KB", "4.56 MB"
std::string withThousands(std::uint64_t value);  // "1,234,567"

}  // namespace fleetsim
