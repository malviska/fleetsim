#include "fleetsim/metrics.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>

namespace fleetsim {

std::size_t LatencyHistogram::bucketIndex(std::uint64_t value) noexcept {
  if (value < kSubBuckets) return static_cast<std::size_t>(value);
  const int exponent = std::bit_width(value) - 1;
  if (exponent > kMaxExponent) return kBuckets - 1;
  const int shift = exponent - kSubBucketBits;
  const auto sub = static_cast<std::size_t>(value >> shift) - kSubBuckets;
  return static_cast<std::size_t>(shift + 1) * kSubBuckets + sub;
}

std::uint64_t LatencyHistogram::bucketLow(std::size_t index) noexcept {
  if (index < kSubBuckets) return index;
  const std::size_t block = index / kSubBuckets;
  const std::size_t sub = index % kSubBuckets;
  return static_cast<std::uint64_t>(kSubBuckets + sub) << (block - 1);
}

std::uint64_t LatencyHistogram::bucketHigh(std::size_t index) noexcept {
  if (index < kSubBuckets) return index + 1;
  return bucketLow(index) + (std::uint64_t{1} << (index / kSubBuckets - 1));
}

void LatencyHistogram::record(Nanos value) noexcept {
  const auto v = static_cast<std::uint64_t>(std::max<Nanos>(value, 0));
  counts_[bucketIndex(v)].add();
  if (value > max_.load(std::memory_order_relaxed)) max_.store(value, std::memory_order_relaxed);
}

LatencyHistogram::Snapshot LatencyHistogram::snapshot() const noexcept {
  Snapshot s;
  for (std::size_t i = 0; i < kBuckets; ++i) {
    s.counts[i] = counts_[i].get();
    s.total += s.counts[i];
  }
  s.max = max_.load(std::memory_order_relaxed);
  return s;
}

void LatencyHistogram::Snapshot::merge(const Snapshot& other) noexcept {
  for (std::size_t i = 0; i < kBuckets; ++i) counts[i] += other.counts[i];
  total += other.total;
  max = std::max(max, other.max);
}

LatencyHistogram::Snapshot LatencyHistogram::Snapshot::since(
    const Snapshot& earlier) const noexcept {
  Snapshot delta;
  for (std::size_t i = 0; i < kBuckets; ++i) {
    delta.counts[i] = counts[i] - earlier.counts[i];
    delta.total += delta.counts[i];
  }
  delta.max = max;
  return delta;
}

Nanos LatencyHistogram::Snapshot::percentile(double p) const noexcept {
  if (total == 0) return 0;
  const double clamped = std::clamp(p, 0.0, 100.0);
  const auto rank = std::max<std::uint64_t>(
      1, static_cast<std::uint64_t>(std::ceil(clamped / 100.0 * static_cast<double>(total))));
  std::uint64_t seen = 0;
  for (std::size_t i = 0; i < kBuckets; ++i) {
    seen += counts[i];
    if (seen >= rank) {
      const std::uint64_t mid = bucketLow(i) + (bucketHigh(i) - bucketLow(i)) / 2;
      const auto value = static_cast<Nanos>(mid);
      return max > 0 ? std::min(value, max) : value;
    }
  }
  return max;
}

std::string formatDuration(Nanos ns) {
  char buf[32];
  const double v = static_cast<double>(ns);
  if (ns < kMicrosecond) {
    std::snprintf(buf, sizeof(buf), "%lldns", static_cast<long long>(ns));
  } else if (ns < kMillisecond) {
    std::snprintf(buf, sizeof(buf), "%.0fus", v / 1e3);
  } else if (ns < kSecond) {
    std::snprintf(buf, sizeof(buf), "%.2fms", v / 1e6);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2fs", v / 1e9);
  }
  return buf;
}

std::string formatCount(double value) {
  char buf[32];
  if (value < 1e3) {
    std::snprintf(buf, sizeof(buf), "%.0f", value);
  } else if (value < 1e6) {
    std::snprintf(buf, sizeof(buf), "%.1fk", value / 1e3);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2fM", value / 1e6);
  }
  return buf;
}

std::string formatBytes(double bytes) {
  char buf[32];
  if (bytes < 1024) {
    std::snprintf(buf, sizeof(buf), "%.0f B", bytes);
  } else if (bytes < 1024.0 * 1024) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024);
  } else if (bytes < 1024.0 * 1024 * 1024) {
    std::snprintf(buf, sizeof(buf), "%.2f MB", bytes / (1024.0 * 1024));
  } else {
    std::snprintf(buf, sizeof(buf), "%.2f GB", bytes / (1024.0 * 1024 * 1024));
  }
  return buf;
}

std::string withThousands(std::uint64_t value) {
  char digits[24];
  const int len = std::snprintf(digits, sizeof(digits), "%llu",
                                static_cast<unsigned long long>(value));
  std::string out;
  out.reserve(static_cast<std::size_t>(len + len / 3));
  for (int i = 0; i < len; ++i) {
    if (i > 0 && (len - i) % 3 == 0) out.push_back(',');
    out.push_back(digits[i]);
  }
  return out;
}

}  // namespace fleetsim
