#include "fleetsim/worker.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <numbers>

#include "fleetsim/log.hpp"

namespace fleetsim {

namespace {

constexpr std::size_t kRecvChunk = 64 * 1024;
constexpr int kMaxReadsPerEvent = 8;      // fairness between devices on one worker
constexpr int kMaxPollTimeoutMs = 100;    // re-check the stop flag at least this often
constexpr int kMaxTimersPerIteration = 512;  // bounded timer work keeps socket I/O responsive
constexpr Nanos kCloseTimeout = 2 * kSecond;
constexpr double kKmPerDegree = 111.32;
constexpr double kRadians = std::numbers::pi / 180.0;

}  // namespace

Worker::Worker(const SimShared& shared, std::vector<DeviceSpec> specs, std::uint64_t seed,
               SimMetrics& metrics)
    : shared_(shared),
      cfg_(*shared.config),
      metrics_(metrics),
      rng_(seed),
      poller_(std::clamp<std::size_t>(specs.size(), 64, 4096)),
      scratch_(kRecvChunk) {
  devices_.resize(specs.size());
  timers_.reserve(specs.size() * 2);
  for (std::size_t i = 0; i < specs.size(); ++i) {
    Device& d = devices_[i];
    d.spec = specs[i];

    // Start somewhere random inside the operating area, uniformly by area.
    const double r = cfg_.radiusKm * std::sqrt(rng_.uniform());
    const double theta = 2.0 * std::numbers::pi * rng_.uniform();
    d.lat = cfg_.centerLat + r * std::cos(theta) / kKmPerDegree;
    d.lon = cfg_.centerLon + r * std::sin(theta) / (kKmPerDegree * std::cos(d.lat * kRadians));
    d.speedKmh = rng_.uniform(0, 60);
    d.courseDeg = rng_.uniform(0, 360);

    // Ramp-up: device k connects at k / rate seconds, spreading the TCP handshake load.
    const Nanos offset =
        cfg_.rampUp > 0
            ? static_cast<Nanos>(static_cast<double>(d.spec.globalIndex) * 1e9 / cfg_.rampUp)
            : 0;
    schedule(d, shared_.startTime + offset);
  }
  active_ = devices_.size();
}

void Worker::run() {
  if (!poller_.valid()) {
    std::fprintf(stderr, "error: cannot create %s instance\n", net::Poller::backend());
    finished_.store(true, std::memory_order_release);
    return;
  }
  while (active_ > 0 && !stopRequested()) {
    const int n = poller_.wait(events_, pollTimeoutMs(monotonicNow()));
    const Nanos now = monotonicNow();
    for (int i = 0; i < n; ++i) handleEvent(events_[static_cast<std::size_t>(i)], now);
    runDueTimers(monotonicNow());
  }
  closeAll();
  finished_.store(true, std::memory_order_release);
}

int Worker::pollTimeoutMs(Nanos now) const {
  if (timers_.empty()) return kMaxPollTimeoutMs;
  const Nanos delta = timers_.top().deadline - now;
  if (delta <= 0) return 0;
  const Nanos ms = (delta + kMillisecond - 1) / kMillisecond;  // round up: never spin early
  return static_cast<int>(std::min<Nanos>(ms, kMaxPollTimeoutMs));
}

void Worker::runDueTimers(Nanos now) {
  // A budget per iteration: during a fast ramp-up thousands of connects can be due at once,
  // and draining them all before polling again would starve handshakes and ACKs (which then
  // hit their timeouts). Leftover timers run on the next pass, after a zero-timeout poll.
  for (int budget = kMaxTimersPerIteration;
       budget > 0 && !timers_.empty() && timers_.top().deadline <= now; --budget) {
    const TimerEntry entry = timers_.top();
    timers_.pop();
    Device& d = devices_[entry.id];
    if (entry.token == d.timerToken) onTimer(d, now);
  }
}

void Worker::handleEvent(const net::PollEvent& event, Nanos now) {
  const auto index = static_cast<std::uint32_t>(event.key);
  const auto generation = static_cast<std::uint32_t>(event.key >> 32);
  if (index >= devices_.size()) return;
  Device& d = devices_[index];
  if (d.fd < 0 || d.generation != generation) return;  // event for a socket we already closed

  switch (d.state) {
    case State::kConnecting:
      finishConnect(d, now);
      break;
    case State::kOnline:
    case State::kClosing:
      if (event.readable && !onReadable(d, now)) return;
      if (event.writable && d.wantWrite) flush(d, now);
      break;
    default:
      break;
  }
}

void Worker::onTimer(Device& d, Nanos now) {
  switch (d.state) {
    case State::kIdle:
    case State::kBackoff:
      connect(d, now);
      break;
    case State::kConnecting:
      metrics_.connectTimeouts.add();
      closeSocket(d);
      scheduleRetry(d, now);
      break;
    case State::kOnline:
      onTick(d, now);
      break;
    case State::kClosing:  // server never closed its side; give up waiting
      closeSocket(d);
      setState(d, State::kDone);
      break;
    case State::kDone:
      break;
  }
}

void Worker::closeAll() {
  for (Device& d : devices_) {
    closeSocket(d);
    setState(d, State::kDone);
  }
}

// ---------------------------------------------------------------------------
// Connection lifecycle

void Worker::connect(Device& d, Nanos now) {
  const auto& locals = shared_.localAddresses;
  const net::Endpoint* local =
      locals.empty() ? nullptr : &locals[d.spec.globalIndex % locals.size()];

  // With source addresses, each device owns a fixed (ip, port): device i uses IP i % N and
  // port lo + i / N. The kernel's own search becomes O(n) once half a range is in use.
  std::uint16_t port = 0;
  if (local != nullptr && shared_.sourcePortLo != 0) {
    const std::uint32_t slot = d.spec.globalIndex / static_cast<std::uint32_t>(locals.size());
    const std::uint32_t span = std::uint32_t{shared_.sourcePortHi} - shared_.sourcePortLo + 1;
    port = static_cast<std::uint16_t>(shared_.sourcePortLo + slot % span);
  }

  d.connectStarted = now;
  int fd = net::startConnect(shared_.remote, local, port);
  if (port != 0 && (fd == -EADDRINUSE || fd == -EADDRNOTAVAIL)) {
    // Port held by another process, or our previous connection is still in TIME_WAIT.
    fd = net::startConnect(shared_.remote, local, 0);
  }
  if (fd < 0) {
    metrics_.connectFailures.add();
    log::errnoOnce("connect", -fd);
    scheduleRetry(d, now);
    return;
  }
  d.fd = fd;
  ++d.generation;
  d.wantWrite = true;  // writability signals connect completion
  if (!poller_.add(fd, keyOf(d), false, true)) {
    metrics_.connectFailures.add();
    log::errnoOnce("poller add", errno);
    closeSocket(d);
    scheduleRetry(d, now);
    return;
  }
  setState(d, State::kConnecting);
  schedule(d, now + cfg_.connectTimeout);
}

void Worker::finishConnect(Device& d, Nanos now) {
  const int err = net::pendingError(d.fd);
  if (err != 0) {
    metrics_.connectFailures.add();
    log::errnoOnce("connect", err);
    closeSocket(d);
    scheduleRetry(d, now);
    return;
  }

  setState(d, State::kOnline);
  metrics_.connects.add();
  metrics_.connectTime.record(now - d.connectStarted);
  if (d.everConnected) metrics_.reconnects.add();
  d.everConnected = true;
  d.failures = 0;
  d.wantWrite = false;
  poller_.modify(d.fd, keyOf(d), true, false);

  // Every GT06 session opens with a login; the server's ACK gives us a latency sample.
  const std::uint16_t serial = d.serial++;
  const gt06::Frame login = gt06::buildLogin(d.spec.terminalId, serial);
  trackAck(d, gt06::proto::kLogin, serial, now);
  if (!transmit(d, login.data(), login.size, now)) return;

  // Random phase per device, so a fleet that connected together does not report in lockstep.
  d.nextReport = now + static_cast<Nanos>(rng_.uniform() * static_cast<double>(cfg_.interval));
  if (cfg_.heartbeat > 0) {
    d.nextHeartbeat =
        now + static_cast<Nanos>(rng_.uniform() * static_cast<double>(cfg_.heartbeat));
  }
  d.lastMove = now;
  scheduleNextTick(d);
}

void Worker::scheduleRetry(Device& d, Nanos now) {
  if (stopRequested()) {
    setState(d, State::kDone);
    return;
  }
  // Exponential backoff with "equal jitter": half of the delay is fixed, half random.
  // Spreads a reconnect storm after a server restart without starving any device.
  ++d.failures;
  const auto exponent = std::min<std::uint32_t>(d.failures - 1, 20);
  const Nanos ceiling = std::min<Nanos>(cfg_.backoffMax, cfg_.backoffMin << exponent);
  const Nanos delay =
      ceiling / 2 + static_cast<Nanos>(rng_.uniform() * static_cast<double>(ceiling / 2));
  setState(d, State::kBackoff);
  schedule(d, now + delay);
}

void Worker::beginClose(Device& d, Nanos now) {
  // Half-close instead of close(): if unread ACKs sat in our receive buffer, close()
  // would send an RST and the server could lose the last frames we sent.
  setState(d, State::kClosing);
  if (d.outbound.empty()) ::shutdown(d.fd, SHUT_WR);  // else flush() does it once drained
  schedule(d, now + kCloseTimeout);
}

void Worker::closeSocket(Device& d) {
  if (d.fd >= 0) {
    net::closeFd(d.fd);  // also removes it from epoll/kqueue
    d.fd = -1;
  }
  d.wantWrite = false;
  d.outbound.clear();
  d.decoder.reset();
  d.pendingCount = 0;
}

void Worker::setState(Device& d, State next) {
  if (d.state == next) return;
  const auto connected = [](State s) { return s == State::kOnline || s == State::kClosing; };
  if (d.state == State::kConnecting) metrics_.connecting.add(-1);
  if (next == State::kConnecting) metrics_.connecting.add(1);
  if (connected(d.state) && !connected(next)) metrics_.online.add(-1);
  if (!connected(d.state) && connected(next)) metrics_.online.add(1);
  if (next == State::kDone) {
    --active_;
    if (d.state == State::kClosing) metrics_.devicesFinished.add();  // replay completed
  }
  d.state = next;
}

// ---------------------------------------------------------------------------
// Traffic

void Worker::onTick(Device& d, Nanos now) {
  metrics_.scheduleLag.record(now - d.due);

  if (cfg_.heartbeat > 0 && now >= d.nextHeartbeat) {
    if (!sendHeartbeat(d, now)) return;
    d.nextHeartbeat += cfg_.heartbeat;
    if (d.nextHeartbeat <= now) d.nextHeartbeat = now + cfg_.heartbeat;
  }
  if (now >= d.nextReport) {
    if (!sendReport(d, now)) return;
    d.nextReport += jittered(cfg_.interval);
    if (d.nextReport <= now) d.nextReport = now + jittered(cfg_.interval);  // too far behind
  }
  scheduleNextTick(d);
}

bool Worker::sendReport(Device& d, Nanos now) {
  if (d.spec.replayTrack >= 0) return sendReplay(d, now);

  moveDevice(d, now);
  gt06::GpsFix fix;
  fix.unixTime = shared_.startWall + (now - shared_.startTime) / kSecond;
  fix.latitude = d.lat;
  fix.longitude = d.lon;
  fix.speedKmh = d.speedKmh;
  fix.courseDeg = d.courseDeg;
  fix.satellites = static_cast<std::uint8_t>(6 + rng_.next() % 7);

  gt06::CellInfo cell;
  cell.lac = static_cast<std::uint16_t>(0x1000 + d.spec.globalIndex % 0xE000);
  cell.cellId = (d.spec.globalIndex * 2654435761U) & 0xFFFFFFU;

  const gt06::Frame frame = gt06::buildLocation(fix, cell, d.serial++);
  return transmit(d, frame.data(), frame.size, now);
}

bool Worker::sendReplay(Device& d, Nanos now) {
  const ReplayData& replay = *shared_.replay;
  const ReplayData::Track& track = replay.tracks[static_cast<std::size_t>(d.spec.replayTrack)];
  if (d.cursor >= track.messages.size()) {
    if (!cfg_.replayLoop || track.messages.empty()) {
      beginClose(d, now);
      return false;
    }
    d.cursor = 0;
  }
  const ReplayData::Message& msg = track.messages[d.cursor++];
  if (msg.expectsAck) trackAck(d, msg.protocol, msg.serial, now);
  if (!transmit(d, replay.bytes(msg), msg.length, now)) return false;
  if (d.cursor >= track.messages.size() && !cfg_.replayLoop) {
    beginClose(d, now);
    return false;
  }
  return true;
}

bool Worker::sendHeartbeat(Device& d, Nanos now) {
  const std::uint16_t serial = d.serial++;
  const gt06::Frame frame = gt06::buildHeartbeat(gt06::TerminalStatus{}, serial);
  trackAck(d, gt06::proto::kHeartbeat, serial, now);
  return transmit(d, frame.data(), frame.size, now);
}

bool Worker::transmit(Device& d, const std::uint8_t* data, std::size_t len, Nanos now) {
  std::size_t sent = 0;
  const auto status = d.outbound.write(d.fd, data, len, sent);
  metrics_.bytesSent.add(sent);
  switch (status) {
    case net::OutboundBuffer::Status::kSent:
      metrics_.framesSent.add();
      return true;
    case net::OutboundBuffer::Status::kQueued:
      metrics_.framesSent.add();
      setWriteInterest(d, true);
      return true;
    case net::OutboundBuffer::Status::kDropped:  // server is not reading; shed load
      metrics_.backpressureDrops.add();
      return true;
    case net::OutboundBuffer::Status::kError:
      break;
  }
  metrics_.disconnects.add();
  log::errnoOnce("send", d.outbound.error());
  closeSocket(d);
  scheduleRetry(d, now);
  return false;
}

void Worker::flush(Device& d, Nanos now) {
  std::size_t sent = 0;
  const auto status = d.outbound.flush(d.fd, sent);
  metrics_.bytesSent.add(sent);
  if (status == net::OutboundBuffer::Status::kQueued) return;
  if (status == net::OutboundBuffer::Status::kError) {
    metrics_.disconnects.add();
    log::errnoOnce("send", d.outbound.error());
    closeSocket(d);
    scheduleRetry(d, now);
    return;
  }
  setWriteInterest(d, false);
  if (d.state == State::kClosing) ::shutdown(d.fd, SHUT_WR);
}

bool Worker::onReadable(Device& d, Nanos now) {
  for (int i = 0; i < kMaxReadsPerEvent; ++i) {
    const ssize_t n = net::recvSome(d.fd, scratch_.data(), scratch_.size());
    if (n > 0) {
      metrics_.bytesReceived.add(static_cast<std::uint64_t>(n));
      d.decoder.feed(scratch_.data(), static_cast<std::size_t>(n),
                     [&](const gt06::FrameView& frame) { onServerFrame(d, frame, now); });
      if (static_cast<std::size_t>(n) < scratch_.size()) return true;  // drained
      continue;
    }
    if (n < 0 && n == -EINTR) continue;
    if (n < 0 && net::wouldBlock(static_cast<int>(-n))) return true;

    // EOF or error. While closing this is the expected end of the session.
    closeSocket(d);
    if (d.state == State::kClosing) {
      setState(d, State::kDone);
    } else {
      metrics_.disconnects.add();
      if (n < 0) log::errnoOnce("recv", static_cast<int>(-n));
      scheduleRetry(d, now);
    }
    return false;
  }
  return true;
}

void Worker::onServerFrame(Device& d, const gt06::FrameView& frame, Nanos now) {
  metrics_.framesReceived.add();
  // ACKs come back in order, so a short scan from the oldest pending frame suffices.
  for (std::uint8_t k = 0; k < d.pendingCount; ++k) {
    const std::size_t slot = (d.pendingHead + k) % d.pending.size();
    const PendingAck& p = d.pending[slot];
    if (p.protocol == frame.protocol && p.serial == frame.serial) {
      metrics_.acks.add();
      metrics_.ackLatency.record(now - p.sentAt);
      d.pendingHead = static_cast<std::uint8_t>((slot + 1) % d.pending.size());
      d.pendingCount = static_cast<std::uint8_t>(d.pendingCount - k - 1);
      return;
    }
  }
}

void Worker::trackAck(Device& d, std::uint8_t protocol, std::uint16_t serial, Nanos now) {
  const std::size_t capacity = d.pending.size();
  const std::size_t slot = (d.pendingHead + d.pendingCount) % capacity;
  d.pending[slot] = {now, serial, protocol};
  if (d.pendingCount == capacity) {
    d.pendingHead = static_cast<std::uint8_t>((d.pendingHead + 1) % capacity);  // drop oldest
  } else {
    ++d.pendingCount;
  }
}

void Worker::moveDevice(Device& d, Nanos now) {
  const double dt = toSeconds(now - d.lastMove);
  d.lastMove = now;
  if (dt <= 0) return;

  // Random walk on speed and heading, with occasional stops (lights, deliveries).
  d.speedKmh = std::clamp(d.speedKmh + rng_.normal() * 6.0, 0.0, 110.0);
  if (rng_.uniform() < 0.03) d.speedKmh = 0;
  d.courseDeg = std::fmod(d.courseDeg + rng_.normal() * 12.0 + 360.0, 360.0);

  // Steer back towards the center when leaving the operating area.
  const double northKm = (d.lat - cfg_.centerLat) * kKmPerDegree;
  const double eastKm = (d.lon - cfg_.centerLon) * kKmPerDegree * std::cos(d.lat * kRadians);
  if (std::hypot(northKm, eastKm) > cfg_.radiusKm) {
    d.courseDeg = std::fmod(std::atan2(-eastKm, -northKm) / kRadians + 360.0, 360.0);
  }

  const double km = d.speedKmh * dt / 3600.0;
  d.lat += km * std::cos(d.courseDeg * kRadians) / kKmPerDegree;
  d.lon += km * std::sin(d.courseDeg * kRadians) / (kKmPerDegree * std::cos(d.lat * kRadians));
}

// ---------------------------------------------------------------------------
// Helpers

void Worker::schedule(Device& d, Nanos when) {
  ++d.timerToken;  // supersedes whatever timer the device had
  d.due = when;
  timers_.push(when, indexOf(d), d.timerToken);
}

void Worker::scheduleNextTick(Device& d) {
  const Nanos next =
      cfg_.heartbeat > 0 ? std::min(d.nextReport, d.nextHeartbeat) : d.nextReport;
  schedule(d, next);
}

void Worker::setWriteInterest(Device& d, bool want) {
  if (d.wantWrite == want || d.fd < 0) return;
  d.wantWrite = want;
  poller_.modify(d.fd, keyOf(d), true, want);
}

Nanos Worker::jittered(Nanos period) {
  if (cfg_.jitter <= 0) return period;
  const double factor = 1.0 + cfg_.jitter * rng_.uniform(-1.0, 1.0);
  return std::max<Nanos>(1, static_cast<Nanos>(static_cast<double>(period) * factor));
}

std::uint32_t Worker::indexOf(const Device& d) const {
  return static_cast<std::uint32_t>(&d - devices_.data());
}

std::uint64_t Worker::keyOf(const Device& d) const {
  return (std::uint64_t{d.generation} << 32) | indexOf(d);
}

bool Worker::stopRequested() const noexcept {
  return shared_.stop->load(std::memory_order_relaxed);
}

}  // namespace fleetsim
