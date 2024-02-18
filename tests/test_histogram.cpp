#include <gtest/gtest.h>

#include <cmath>

#include "fleetsim/metrics.hpp"

using namespace fleetsim;

TEST(LatencyHistogram, BucketsAreContiguousAndCoverValues) {
  for (std::size_t i = 0; i + 1 < LatencyHistogram::kBuckets; ++i) {
    ASSERT_EQ(LatencyHistogram::bucketHigh(i), LatencyHistogram::bucketLow(i + 1)) << i;
  }
  for (std::uint64_t v : {0ULL, 1ULL, 15ULL, 16ULL, 17ULL, 1000ULL, 123456789ULL, 1ULL << 39}) {
    const std::size_t b = LatencyHistogram::bucketIndex(v);
    EXPECT_LE(LatencyHistogram::bucketLow(b), v);
    EXPECT_GT(LatencyHistogram::bucketHigh(b), v);
  }
}

TEST(LatencyHistogram, RelativeErrorIsBounded) {
  for (std::uint64_t v = 16; v < (1ULL << 36); v = v * 3 + 7) {
    const std::size_t b = LatencyHistogram::bucketIndex(v);
    const double width =
        static_cast<double>(LatencyHistogram::bucketHigh(b) - LatencyHistogram::bucketLow(b));
    EXPECT_LE(width / static_cast<double>(v), 1.0 / 16 + 1e-9) << v;
  }
}

TEST(LatencyHistogram, PercentilesOfUniformDistribution) {
  LatencyHistogram h;
  for (Nanos v = 1; v <= 100'000; ++v) h.record(v * kMicrosecond);  // 1us .. 100ms
  const auto s = h.snapshot();
  EXPECT_EQ(s.total, 100'000U);
  EXPECT_EQ(s.max, 100 * kMillisecond);
  for (double p : {50.0, 90.0, 99.0, 99.9}) {
    const double expected = p / 100.0 * 100'000 * kMicrosecond;
    EXPECT_NEAR(static_cast<double>(s.percentile(p)), expected, expected * 0.07) << "p" << p;
  }
}

TEST(LatencyHistogram, SnapshotsMergeAndSubtract) {
  LatencyHistogram a;
  LatencyHistogram b;
  for (int i = 0; i < 100; ++i) a.record(kMillisecond);
  const auto before = a.snapshot();
  for (int i = 0; i < 50; ++i) a.record(10 * kMillisecond);
  for (int i = 0; i < 25; ++i) b.record(kMicrosecond);

  const auto interval = a.snapshot().since(before);
  EXPECT_EQ(interval.total, 50U);
  EXPECT_NEAR(static_cast<double>(interval.percentile(50)), 10.0 * kMillisecond,
              0.07 * 10 * kMillisecond);

  auto merged = a.snapshot();
  merged.merge(b.snapshot());
  EXPECT_EQ(merged.total, 175U);
  EXPECT_EQ(merged.max, 10 * kMillisecond);
}

TEST(LatencyHistogram, EmptySnapshotReportsZero) {
  LatencyHistogram h;
  EXPECT_EQ(h.snapshot().percentile(99), 0);
}

TEST(Format, HumanReadable) {
  EXPECT_EQ(formatDuration(850 * kMicrosecond), "850us");
  EXPECT_EQ(formatDuration(1'230 * kMicrosecond), "1.23ms");
  EXPECT_EQ(formatDuration(2'500 * kMillisecond), "2.50s");
  EXPECT_EQ(formatCount(950), "950");
  EXPECT_EQ(formatCount(12'345), "12.3k");
  EXPECT_EQ(withThousands(1'234'567), "1,234,567");
  EXPECT_EQ(withThousands(999), "999");
}
