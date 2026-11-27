#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "fleetsim/clock.hpp"
#include "fleetsim/config.hpp"
#include "fleetsim/gt06.hpp"
#include "fleetsim/metrics.hpp"
#include "fleetsim/net.hpp"
#include "fleetsim/poller.hpp"
#include "fleetsim/replay.hpp"
#include "fleetsim/rng.hpp"
#include "fleetsim/timer_queue.hpp"

namespace fleetsim {

/// Identity of one simulated device.
struct DeviceSpec {
  std::uint32_t globalIndex = 0;
  gt06::TerminalId terminalId{};
  std::int32_t replayTrack = -1;  ///< index into ReplayData::tracks; -1 = synthetic GPS
};

/// Read-only state shared by every worker.
struct SimShared {
  const SimConfig* config = nullptr;
  net::Endpoint remote;
  std::vector<net::Endpoint> localAddresses;
  std::uint16_t sourcePortLo = 0;  ///< 0 = kernel-assigned source ports
  std::uint16_t sourcePortHi = 0;
  const ReplayData* replay = nullptr;
  Nanos startTime = 0;         ///< monotonic time of t=0
  std::int64_t startWall = 0;  ///< wall-clock seconds at t=0, for GPS timestamps
  const std::atomic<bool>* stop = nullptr;
};

/// One event-loop thread that owns a shard of devices end to end: sockets, timers,
/// protocol state and metrics. Nothing is shared with other workers, so the hot path
/// takes no locks.
class Worker {
 public:
  Worker(const SimShared& shared, std::vector<DeviceSpec> specs, std::uint64_t seed,
         SimMetrics& metrics);

  /// Runs until stop is requested or every device has finished its replay.
  void run();

  bool finished() const noexcept { return finished_.load(std::memory_order_acquire); }

 private:
  enum class State : std::uint8_t {
    kIdle,        ///< waiting for its ramp-up slot
    kConnecting,  ///< non-blocking connect in flight
    kOnline,      ///< logged in, reporting on schedule
    kClosing,     ///< replay finished; FIN sent, draining until the server closes
    kBackoff,     ///< waiting to reconnect
    kDone,
  };

  struct PendingAck {
    Nanos sentAt = 0;
    std::uint16_t serial = 0;
    std::uint8_t protocol = 0;
  };

  struct Device {
    DeviceSpec spec;
    int fd = -1;
    std::uint32_t generation = 0;  ///< bumped per socket; filters stale poll events
    std::uint32_t timerToken = 0;  ///< bumped per schedule; filters superseded timers
    State state = State::kIdle;
    bool wantWrite = false;
    bool everConnected = false;
    std::uint16_t serial = 1;
    std::uint32_t failures = 0;  ///< consecutive; drives exponential backoff
    Nanos due = 0;               ///< deadline of the live timer
    Nanos connectStarted = 0;
    Nanos nextReport = 0;
    Nanos nextHeartbeat = 0;
    Nanos lastMove = 0;
    double lat = 0;
    double lon = 0;
    double speedKmh = 0;
    double courseDeg = 0;
    std::size_t cursor = 0;  ///< next replay message
    net::OutboundBuffer outbound;
    gt06::StreamDecoder decoder;
    std::array<PendingAck, 8> pending{};  ///< ring of frames awaiting an ACK
    std::uint8_t pendingHead = 0;
    std::uint8_t pendingCount = 0;
  };

  // event loop
  int pollTimeoutMs(Nanos now) const;
  void runDueTimers(Nanos now);
  void handleEvent(const net::PollEvent& event, Nanos now);
  void onTimer(Device& d, Nanos now);
  void closeAll();

  // connection lifecycle
  void connect(Device& d, Nanos now);
  void finishConnect(Device& d, Nanos now);
  void scheduleRetry(Device& d, Nanos now);
  void beginClose(Device& d, Nanos now);
  void closeSocket(Device& d);
  void setState(Device& d, State next);

  // traffic
  void onTick(Device& d, Nanos now);
  bool sendReport(Device& d, Nanos now);
  bool sendReplay(Device& d, Nanos now);
  bool sendHeartbeat(Device& d, Nanos now);
  bool transmit(Device& d, const std::uint8_t* data, std::size_t len, Nanos now);
  void flush(Device& d, Nanos now);
  bool onReadable(Device& d, Nanos now);
  void onServerFrame(Device& d, const gt06::FrameView& frame, Nanos now);
  void trackAck(Device& d, std::uint8_t protocol, std::uint16_t serial, Nanos now);
  void moveDevice(Device& d, Nanos now);

  // helpers
  void schedule(Device& d, Nanos when);
  void scheduleNextTick(Device& d);
  void setWriteInterest(Device& d, bool want);
  Nanos jittered(Nanos period);
  std::uint32_t indexOf(const Device& d) const;
  std::uint64_t keyOf(const Device& d) const;
  bool stopRequested() const noexcept;

  const SimShared& shared_;
  const SimConfig& cfg_;
  SimMetrics& metrics_;
  Rng rng_;
  net::Poller poller_;
  TimerQueue timers_;
  std::vector<Device> devices_;
  std::vector<net::PollEvent> events_;
  std::vector<std::uint8_t> scratch_;  ///< shared receive buffer
  std::size_t active_ = 0;             ///< devices not yet kDone
  std::atomic<bool> finished_{false};
};

}  // namespace fleetsim
