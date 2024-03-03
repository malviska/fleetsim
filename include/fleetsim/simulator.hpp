#pragma once

#include <atomic>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

#include "fleetsim/config.hpp"
#include "fleetsim/metrics.hpp"
#include "fleetsim/replay.hpp"
#include "fleetsim/worker.hpp"

namespace fleetsim {

/// Aggregated result of a run, across all workers.
struct SimSummary {
  double elapsedSeconds = 0;
  std::size_t devices = 0;
  unsigned threads = 0;
  std::int64_t online = 0;
  std::int64_t connecting = 0;
  std::int64_t peakOnline = 0;
  std::uint64_t connects = 0;
  std::uint64_t reconnects = 0;
  std::uint64_t connectFailures = 0;
  std::uint64_t connectTimeouts = 0;
  std::uint64_t disconnects = 0;
  std::uint64_t framesSent = 0;
  std::uint64_t bytesSent = 0;
  std::uint64_t framesReceived = 0;
  std::uint64_t bytesReceived = 0;
  std::uint64_t acks = 0;
  std::uint64_t backpressureDrops = 0;
  std::uint64_t devicesFinished = 0;
  LatencyHistogram::Snapshot ackLatency;
  LatencyHistogram::Snapshot scheduleLag;
  LatencyHistogram::Snapshot connectTime;
};

/// Owns the device list and the worker threads, and reports live statistics.
class Simulator {
 public:
  explicit Simulator(SimConfig config);
  ~Simulator();
  Simulator(const Simulator&) = delete;
  Simulator& operator=(const Simulator&) = delete;

  /// Resolves addresses, loads replay data and builds the device list.
  bool prepare(std::string& error);

  /// Runs until the duration elapses, `stop` becomes true, or every replay has finished.
  /// Prints a banner and live stats to `out` unless it is null or the config is quiet.
  SimSummary run(std::atomic<bool>& stop, std::ostream* out);

  const SimConfig& config() const noexcept { return cfg_; }

 private:
  SimSummary collect() const;

  SimConfig cfg_;
  SimShared shared_;
  ReplayData replay_;
  std::vector<DeviceSpec> specs_;
  std::vector<std::unique_ptr<SimMetrics>> metrics_;
  unsigned threads_ = 1;
};

void printSummary(const SimSummary& summary, std::ostream& out);
std::string summaryJson(const SimSummary& summary, const SimConfig& config);

}  // namespace fleetsim
