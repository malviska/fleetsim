#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fleetsim/clock.hpp"
#include "fleetsim/imei.hpp"

#ifndef FLEETSIM_VERSION
#define FLEETSIM_VERSION "1.0.0"
#endif

namespace fleetsim {

constexpr std::uint16_t kDefaultPort = 5023;  // conventional GT06 port (e.g. Traccar)

struct SimConfig {
  std::string host = "127.0.0.1";
  std::uint16_t port = kDefaultPort;
  std::size_t devices = 1000;
  bool devicesSet = false;
  unsigned threads = 0;                   ///< 0 = one per hardware thread
  Nanos interval = 10 * kSecond;          ///< location report period per device
  Nanos heartbeat = 60 * kSecond;         ///< 0 disables heartbeats
  bool heartbeatSet = false;              ///< replay mode defaults to no synthetic heartbeats
  double jitter = 0.1;                    ///< +/- fraction applied to each report period
  double rampUp = 1000;                   ///< new connections per second; 0 = all at once
  Nanos duration = 0;                     ///< 0 = until interrupted
  std::string replayFile;
  bool replayLoop = false;
  std::vector<std::string> bindAddresses;  ///< source IPs; devices are spread round-robin
  std::uint16_t sourcePortLo = 0;  ///< explicit source ports with --bind; 0 = OS ephemeral range
  std::uint16_t sourcePortHi = 0;
  bool kernelPorts = false;        ///< let the kernel pick source ports even with --bind
  std::uint64_t imeiBase = kDefaultImeiBase;
  double centerLat = -23.5505;  ///< default fleet area: São Paulo
  double centerLon = -46.6333;
  double radiusKm = 25;
  Nanos connectTimeout = 5 * kSecond;
  Nanos backoffMin = 500 * kMillisecond;
  Nanos backoffMax = 30 * kSecond;
  Nanos statsInterval = kSecond;
  std::string jsonPath;
  std::uint64_t seed = 0;
  bool seedSet = false;
  bool quiet = false;
};

struct SinkConfig {
  std::string bind = "0.0.0.0";
  std::uint16_t port = kDefaultPort;
  unsigned threads = 0;  ///< 0 = one per hardware thread
  bool ack = true;
  Nanos statsInterval = kSecond;
  bool quiet = false;
};

/// Outcome of parsing argv: a config, or an exit request (help/version/error) with a message.
template <typename Config>
struct ParseResult {
  std::optional<Config> config;
  int exitCode = 0;
  std::string message;
};

ParseResult<SimConfig> parseSimArgs(int argc, const char* const* argv);
ParseResult<SinkConfig> parseSinkArgs(int argc, const char* const* argv);

std::string simUsage();
std::string sinkUsage();

/// "250ms", "10s", "1.5m", "2h", "500us"; a bare number means seconds.
std::optional<Nanos> parseDuration(std::string_view text);
/// "1500", "10k", "2.5M".
std::optional<std::uint64_t> parseCount(std::string_view text);
std::optional<double> parseNumber(std::string_view text);

/// Resolved worker thread count for a requested value (0 = hardware concurrency).
unsigned resolveThreads(unsigned requested);

}  // namespace fleetsim
