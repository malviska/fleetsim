#pragma once

#include <atomic>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fleetsim/config.hpp"
#include "fleetsim/metrics.hpp"

namespace fleetsim {

/// Per-thread server metrics. Cache-line aligned to avoid false sharing.
struct alignas(64) SinkMetrics {
  Gauge connections;
  Counter accepted;
  Counter frames;
  Counter bytes;
  Counter logins;
  Counter locations;
  Counter heartbeats;
  Counter otherFrames;
  Counter invalidBytes;
  Counter acksSent;
};

struct SinkTotals {
  std::int64_t connections = 0;
  std::uint64_t accepted = 0;
  std::uint64_t frames = 0;
  std::uint64_t bytes = 0;
  std::uint64_t logins = 0;
  std::uint64_t locations = 0;
  std::uint64_t heartbeats = 0;
  std::uint64_t otherFrames = 0;
  std::uint64_t invalidBytes = 0;
  std::uint64_t acksSent = 0;
};

/// A small multi-threaded GT06 server: validates frames, counts them, and ACKs login,
/// heartbeat and alarm frames like a production server would. Used as the default
/// load-test target and by the end-to-end tests.
class Sink {
 public:
  explicit Sink(SinkConfig config);
  ~Sink();
  Sink(const Sink&) = delete;
  Sink& operator=(const Sink&) = delete;

  /// Binds and starts the event-loop threads. With port 0 a free port is chosen.
  bool start(std::string& error);
  void stop();
  std::uint16_t port() const noexcept { return port_; }
  SinkTotals totals() const;

  /// Prints live statistics until `stop` becomes true (used by the fleetsink binary).
  void report(const std::atomic<bool>& stop, std::ostream& out) const;

 private:
  class Loop;

  SinkConfig cfg_;
  int listenFd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stopping_{false};
  std::vector<std::unique_ptr<SinkMetrics>> metrics_;
  std::vector<std::unique_ptr<Loop>> loops_;
  std::vector<std::thread> threads_;
};

void printSinkSummary(const SinkTotals& totals, double seconds, std::ostream& out);

}  // namespace fleetsim
