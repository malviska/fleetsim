// End-to-end tests: a real Sink and Simulator talking over loopback TCP.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

#include "fleetsim/gt06.hpp"
#include "fleetsim/hex.hpp"
#include "fleetsim/net.hpp"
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
  c.devicesSet = true;
  c.threads = 2;
  c.rampUp = 0;
  c.quiet = true;
  c.seed = 1;
  c.seedSet = true;
  return c;
}

/// Asks the OS for a currently free TCP port.
std::uint16_t freePort() {
  std::string error;
  const auto ep = net::resolve("127.0.0.1", 0, error);
  const int fd = net::listenTcp(*ep, 1);
  const std::uint16_t port = net::localPort(fd);
  net::closeFd(fd);
  return port;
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

TEST(EndToEnd, ReplayIsDeliveredExactlyAndAmplified) {
  // 3 recorded devices x 5 frames, replayed by 7 simulated devices.
  const std::string path = ::testing::TempDir() + "fleetsim_replay_test.log";
  {
    std::ofstream log(path);
    for (int dev = 0; dev < 3; ++dev) {
      const std::string imei = "86800000000000" + std::to_string(dev);
      for (std::uint16_t i = 0; i < 5; ++i) {
        const gt06::Frame f = i == 2 ? gt06::buildHeartbeat({}, i) : gt06::buildLocation({}, {}, i);
        log << imei << ' ' << toHex(f.data(), f.size) << '\n';
      }
    }
  }

  Sink sink(sinkConfig());
  std::string error;
  ASSERT_TRUE(sink.start(error)) << error;

  SimConfig cfg = simConfig(sink.port(), 7);
  cfg.replayFile = path;
  cfg.interval = 10 * kMillisecond;
  cfg.heartbeat = 50 * kMillisecond;  // ignored: replay mode sends only recorded heartbeats
  cfg.duration = 10 * kSecond;  // upper bound; the run ends when every replay finishes

  Simulator sim(cfg);
  ASSERT_TRUE(sim.prepare(error)) << error;
  std::atomic<bool> stop{false};
  const SimSummary s = sim.run(stop, nullptr);
  std::remove(path.c_str());

  EXPECT_LT(s.elapsedSeconds, 5.0);
  EXPECT_EQ(s.devicesFinished, 7U);
  EXPECT_EQ(s.framesSent, 7U * (1 + 5));  // login + 5 recorded frames each
  EXPECT_EQ(s.acks, 7U * 2);              // login + the recorded heartbeat

  // Devices half-close and wait for the server's FIN, so nothing is lost in flight.
  const SinkTotals t = sink.totals();
  EXPECT_EQ(t.logins, 7U);
  EXPECT_EQ(t.locations, 7U * 4);
  EXPECT_EQ(t.heartbeats, 7U);
  EXPECT_EQ(t.invalidBytes, 0U);
}

TEST(EndToEnd, DevicesReconnectWhenServerComesBack) {
  const std::uint16_t port = freePort();

  SimConfig cfg = simConfig(port, 50);
  cfg.interval = 100 * kMillisecond;
  cfg.heartbeat = 0;
  cfg.backoffMin = 20 * kMillisecond;
  cfg.backoffMax = 100 * kMillisecond;
  cfg.duration = 2 * kSecond;

  Simulator sim(cfg);
  std::string error;
  ASSERT_TRUE(sim.prepare(error)) << error;
  std::atomic<bool> stop{false};
  SimSummary s;
  std::thread runner([&] { s = sim.run(stop, nullptr); });

  // The server is down for the first 500ms, so every device has to back off and retry.
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  Sink sink(sinkConfig(port));
  ASSERT_TRUE(sink.start(error)) << error;
  runner.join();

  EXPECT_GT(s.connectFailures, 50U);
  EXPECT_EQ(s.connects, 50U);
  EXPECT_EQ(s.peakOnline, 50);
  EXPECT_EQ(sink.totals().logins, 50U);
}

TEST(EndToEnd, BindsEachDeviceToItsOwnSourcePort) {
  Sink sink(sinkConfig());
  std::string error;
  ASSERT_TRUE(sink.start(error)) << error;

  SimConfig cfg = simConfig(sink.port(), 40);
  cfg.bindAddresses = {"127.0.0.1"};
  cfg.sourcePortLo = 47000;
  cfg.sourcePortHi = 47999;
  cfg.interval = 100 * kMillisecond;
  cfg.duration = 500 * kMillisecond;

  Simulator sim(cfg);
  ASSERT_TRUE(sim.prepare(error)) << error;
  std::atomic<bool> stop{false};
  const SimSummary s = sim.run(stop, nullptr);
  EXPECT_EQ(s.connects, 40U);
  EXPECT_EQ(s.connectFailures, 0U);
  EXPECT_EQ(sink.totals().logins, 40U);
}

TEST(EndToEnd, UnreachableServerFailsCleanly) {
  SimConfig cfg = simConfig(freePort(), 10);
  cfg.duration = 300 * kMillisecond;
  cfg.backoffMin = 10 * kMillisecond;
  cfg.backoffMax = 50 * kMillisecond;

  Simulator sim(cfg);
  std::string error;
  ASSERT_TRUE(sim.prepare(error)) << error;
  std::atomic<bool> stop{false};
  const SimSummary s = sim.run(stop, nullptr);
  EXPECT_EQ(s.connects, 0U);
  EXPECT_GT(s.connectFailures, 10U);
  EXPECT_EQ(s.online, 0);
}
