// End-to-end tests: a real Sink and Simulator talking over loopback TCP.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "fleetsim/simulator.hpp"
#include "fleetsim/sink.hpp"

using namespace fleetsim;

namespace {

SinkConfig sinkConfig(std::uint16_t port = 0) {
  SinkConfig c;
  c.bind = "127.0.0.1";
  c.port = port;
  c.threads = 2;
  c.quiet = true;
  return c;
}

SimConfig simConfig(std::uint16_t port, std::size_t devices) {
  SimConfig c;
  c.port = port;
  c.devices = devices;
  c.threads = 2;
  c.rampUp = 0;
  c.quiet = true;
  c.seed = 1;
  c.seedSet = true;
  return c;
}

}  // namespace

TEST(EndToEnd, SyntheticFleetConnectsReportsAndGetsAcked) {
  Sink sink(sinkConfig());
  std::string error;
  ASSERT_TRUE(sink.start(error)) << error;

  SimConfig cfg = simConfig(sink.port(), 200);
  cfg.interval = 100 * kMillisecond;
  cfg.heartbeat = 250 * kMillisecond;
  cfg.duration = 1500 * kMillisecond;

  Simulator sim(cfg);
  ASSERT_TRUE(sim.prepare(error)) << error;
  std::atomic<bool> stop{false};
  const SimSummary s = sim.run(stop, nullptr);

  EXPECT_EQ(s.connects, 200U);
  EXPECT_EQ(s.peakOnline, 200);
  EXPECT_EQ(s.connectFailures + s.connectTimeouts + s.disconnects, 0U);
  EXPECT_EQ(s.backpressureDrops, 0U);
  EXPECT_GE(s.framesSent, 200U * 8);  // ~15 reports + ~6 heartbeats per device
  EXPECT_GE(s.acks, 200U * 3);        // login + heartbeats
  EXPECT_GT(s.ackLatency.total, 0U);

  // Give the sink a moment to drain what was in flight at shutdown.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const SinkTotals t = sink.totals();
  EXPECT_EQ(t.accepted, 200U);
  EXPECT_EQ(t.logins, 200U);
  EXPECT_EQ(t.invalidBytes, 0U);  // every frame passed framing + CRC checks
  EXPECT_GE(t.locations, 200U * 8);
  EXPECT_LE(t.frames, s.framesSent);
}
