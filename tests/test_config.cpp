#include <gtest/gtest.h>

#include <vector>

#include "fleetsim/config.hpp"

using namespace fleetsim;

namespace {

ParseResult<SimConfig> parse(std::vector<const char*> args) {
  args.insert(args.begin(), "fleetsim");
  return parseSimArgs(static_cast<int>(args.size()), args.data());
}

}  // namespace

TEST(Duration, ParsesUnits) {
  EXPECT_EQ(parseDuration("250ms"), 250 * kMillisecond);
  EXPECT_EQ(parseDuration("10s"), 10 * kSecond);
  EXPECT_EQ(parseDuration("1.5m"), 90 * kSecond);
  EXPECT_EQ(parseDuration("2h"), 7200 * kSecond);
  EXPECT_EQ(parseDuration("500us"), 500 * kMicrosecond);
  EXPECT_EQ(parseDuration("3"), 3 * kSecond);
  EXPECT_FALSE(parseDuration(""));
  EXPECT_FALSE(parseDuration("ms"));
  EXPECT_FALSE(parseDuration("-1s"));
  EXPECT_FALSE(parseDuration("10x"));
}

TEST(Count, ParsesSuffixes) {
  EXPECT_EQ(parseCount("1500"), 1500U);
  EXPECT_EQ(parseCount("10k"), 10'000U);
  EXPECT_EQ(parseCount("2.5M"), 2'500'000U);
  EXPECT_FALSE(parseCount("1.5"));
  EXPECT_FALSE(parseCount("abc"));
  EXPECT_FALSE(parseCount("-3"));
}

TEST(SimArgs, Defaults) {
  const auto r = parse({});
  ASSERT_TRUE(r.config);
  EXPECT_EQ(r.config->host, "127.0.0.1");
  EXPECT_EQ(r.config->port, 5023);
  EXPECT_EQ(r.config->devices, 1000U);
  EXPECT_FALSE(r.config->devicesSet);
}

TEST(SimArgs, ParsesLongShortAndInlineForms) {
  const auto r = parse({"-H", "10.0.0.5", "--port=6000", "-n", "10k", "--interval", "500ms",
                        "--heartbeat=0", "--bind", "10.0.1.1,10.0.1.2", "--center",
                        "40.71,-74.0", "--replay-loop", "-q", "-r", "2.5k"});
  ASSERT_TRUE(r.config) << r.message;
  const SimConfig& c = *r.config;
  EXPECT_EQ(c.host, "10.0.0.5");
  EXPECT_EQ(c.port, 6000);
  EXPECT_EQ(c.devices, 10'000U);
  EXPECT_TRUE(c.devicesSet);
  EXPECT_EQ(c.interval, 500 * kMillisecond);
  EXPECT_EQ(c.heartbeat, 0);
  EXPECT_EQ(c.bindAddresses, (std::vector<std::string>{"10.0.1.1", "10.0.1.2"}));
  EXPECT_DOUBLE_EQ(c.centerLat, 40.71);
  EXPECT_DOUBLE_EQ(c.centerLon, -74.0);
  EXPECT_TRUE(c.replayLoop);
  EXPECT_TRUE(c.quiet);
  EXPECT_DOUBLE_EQ(c.rampUp, 2500);
}

TEST(SimArgs, ReportsErrors) {
  EXPECT_EQ(parse({"--bogus"}).exitCode, 2);
  EXPECT_EQ(parse({"--port", "70000"}).exitCode, 2);
  EXPECT_EQ(parse({"--devices"}).exitCode, 2);
  EXPECT_EQ(parse({"--interval", "0"}).exitCode, 2);
  EXPECT_EQ(parse({"--center", "95,10"}).exitCode, 2);
  EXPECT_EQ(parse({"--quiet=yes"}).exitCode, 2);
  EXPECT_EQ(parse({"--backoff-min", "10s", "--backoff-max", "1s"}).exitCode, 2);
  EXPECT_NE(parse({"--devices", "abc"}).message.find("--devices"), std::string::npos);
}

TEST(SimArgs, SourcePorts) {
  const auto range = parse({"--source-ports", "20000-30000"});
  ASSERT_TRUE(range.config) << range.message;
  EXPECT_EQ(range.config->sourcePortLo, 20000);
  EXPECT_EQ(range.config->sourcePortHi, 30000);
  EXPECT_FALSE(range.config->kernelPorts);

  const auto kernel = parse({"--source-ports", "kernel"});
  ASSERT_TRUE(kernel.config);
  EXPECT_TRUE(kernel.config->kernelPorts);

  EXPECT_EQ(parse({"--source-ports", "30000-20000"}).exitCode, 2);
  EXPECT_EQ(parse({"--source-ports", "0-100"}).exitCode, 2);
  EXPECT_EQ(parse({"--source-ports", "1000"}).exitCode, 2);
}

TEST(SimArgs, HelpAndVersionExitCleanly) {
  const auto help = parse({"--help"});
  EXPECT_FALSE(help.config);
  EXPECT_EQ(help.exitCode, 0);
  EXPECT_NE(help.message.find("Usage"), std::string::npos);
  EXPECT_EQ(parse({"--version"}).exitCode, 0);
}

TEST(SinkArgs, Parses) {
  const char* argv[] = {"fleetsink", "-p", "0", "--no-ack", "-t", "2"};
  const auto r = parseSinkArgs(6, argv);
  ASSERT_TRUE(r.config) << r.message;
  EXPECT_EQ(r.config->port, 0);
  EXPECT_FALSE(r.config->ack);
  EXPECT_EQ(r.config->threads, 2U);
}
