#include "fleetsim/sink.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ostream>

#include "fleetsim/gt06.hpp"
#include "fleetsim/log.hpp"
#include "fleetsim/net.hpp"
#include "fleetsim/poller.hpp"

namespace fleetsim {

namespace {
constexpr std::uint64_t kListenKey = ~std::uint64_t{0};
constexpr int kMaxAcceptsPerWakeup = 64;  // share new connections between loops
constexpr int kMaxReadsPerEvent = 8;
}  // namespace

/// One event-loop thread. All loops watch the shared listening socket; whichever wakes
/// first accepts, and the connection then lives on that loop for its whole lifetime.
class Sink::Loop {
 public:
  Loop(int listenFd, const SinkConfig& cfg, SinkMetrics& metrics, const std::atomic<bool>& stop)
      : listenFd_(listenFd), cfg_(cfg), metrics_(metrics), stop_(stop), scratch_(64 * 1024) {}

  void run() {
    if (!poller_.valid() || !poller_.add(listenFd_, kListenKey, true, false)) {
      std::fprintf(stderr, "error: sink event loop could not start\n");
      return;
    }
    while (!stop_.load(std::memory_order_relaxed)) {
      const int n = poller_.wait(events_, 100);
      for (int i = 0; i < n; ++i) {
        const net::PollEvent& ev = events_[static_cast<std::size_t>(i)];
        if (ev.key == kListenKey) {
          acceptSome();
        } else {
          handle(ev);
        }
      }
    }
    for (Conn& c : conns_) {
      if (c.fd >= 0) close(c);
    }
  }

 private:
  struct Conn {
    int fd = -1;
    std::uint32_t generation = 0;
    bool wantWrite = false;
    gt06::StreamDecoder decoder;
    net::OutboundBuffer outbound{256 * 1024};
  };

  static std::uint64_t keyOf(std::uint32_t slot, const Conn& c) {
    return (std::uint64_t{c.generation} << 32) | slot;
  }

  void acceptSome() {
    for (int i = 0; i < kMaxAcceptsPerWakeup; ++i) {
      const int fd = net::acceptConnection(listenFd_);
      if (fd < 0) {
        if (!net::wouldBlock(-fd) && -fd != EINTR && -fd != ECONNABORTED) {
          log::errnoOnce("accept", -fd);
        }
        return;
      }
      std::uint32_t slot;
      if (!free_.empty()) {
        slot = free_.back();
        free_.pop_back();
      } else {
        slot = static_cast<std::uint32_t>(conns_.size());
        conns_.emplace_back();
      }
      Conn& c = conns_[slot];
      c.fd = fd;
      ++c.generation;
      c.wantWrite = false;
      if (!poller_.add(fd, keyOf(slot, c), true, false)) {
        log::errnoOnce("sink poller add", errno);
        net::closeFd(fd);
        c.fd = -1;
        free_.push_back(slot);
        continue;
      }
      metrics_.accepted.add();
      metrics_.connections.add(1);
    }
  }

  void handle(const net::PollEvent& ev) {
    const auto slot = static_cast<std::uint32_t>(ev.key);
    if (slot >= conns_.size()) return;
    Conn& c = conns_[slot];
    if (c.fd < 0 || c.generation != static_cast<std::uint32_t>(ev.key >> 32)) return;

    if (ev.readable && !read(slot, c)) return;
    if (ev.writable && c.wantWrite) {
      std::size_t sent = 0;
      const auto status = c.outbound.flush(c.fd, sent);
      if (status == net::OutboundBuffer::Status::kError) {
        close(c);
        free_.push_back(slot);
      } else if (status == net::OutboundBuffer::Status::kSent) {
        setWriteInterest(slot, c, false);
      }
    }
  }

  bool read(std::uint32_t slot, Conn& c) {
    for (int i = 0; i < kMaxReadsPerEvent; ++i) {
      const ssize_t n = net::recvSome(c.fd, scratch_.data(), scratch_.size());
      if (n > 0) {
        metrics_.bytes.add(static_cast<std::uint64_t>(n));
        bool ok = true;
        const std::size_t garbage =
            c.decoder.feed(scratch_.data(), static_cast<std::size_t>(n),
                           [&](const gt06::FrameView& f) { ok = onFrame(slot, c, f) && ok; });
        if (garbage > 0) metrics_.invalidBytes.add(garbage);
        if (!ok) {
          close(c);
          free_.push_back(slot);
          return false;
        }
        if (static_cast<std::size_t>(n) < scratch_.size()) return true;
        continue;
      }
      if (n < 0 && (n == -EINTR)) continue;
      if (n < 0 && net::wouldBlock(static_cast<int>(-n))) return true;
      close(c);  // peer closed (n == 0) or error
      free_.push_back(slot);
      return false;
    }
    return true;
  }

  bool onFrame(std::uint32_t slot, Conn& c, const gt06::FrameView& f) {
    metrics_.frames.add();
    switch (f.protocol) {
      case gt06::proto::kLogin:
        metrics_.logins.add();
        break;
      case gt06::proto::kLocation:
      case gt06::proto::kLocation2:
        metrics_.locations.add();
        break;
      case gt06::proto::kHeartbeat:
        metrics_.heartbeats.add();
        break;
      default:
        metrics_.otherFrames.add();
        break;
    }
    if (!cfg_.ack || !gt06::expectsAck(f.protocol)) return true;

    const gt06::Frame ack = gt06::buildAck(f.protocol, f.serial);
    std::size_t sent = 0;
    switch (c.outbound.write(c.fd, ack.data(), ack.size, sent)) {
      case net::OutboundBuffer::Status::kSent:
        metrics_.acksSent.add();
        return true;
      case net::OutboundBuffer::Status::kQueued:
        metrics_.acksSent.add();
        setWriteInterest(slot, c, true);
        return true;
      case net::OutboundBuffer::Status::kDropped:
        return true;
      case net::OutboundBuffer::Status::kError:
        return false;
    }
    return true;
  }

  void setWriteInterest(std::uint32_t slot, Conn& c, bool want) {
    if (c.wantWrite == want) return;
    c.wantWrite = want;
    poller_.modify(c.fd, keyOf(slot, c), true, want);
  }

  void close(Conn& c) {
    net::closeFd(c.fd);
    c.fd = -1;
    c.wantWrite = false;
    c.decoder.reset();
    c.outbound.clear();
    metrics_.connections.add(-1);
  }

  int listenFd_;
  const SinkConfig& cfg_;
  SinkMetrics& metrics_;
  const std::atomic<bool>& stop_;
  net::Poller poller_{1024};
  std::vector<net::PollEvent> events_;
  std::vector<std::uint8_t> scratch_;
  std::vector<Conn> conns_;
  std::vector<std::uint32_t> free_;
};

Sink::Sink(SinkConfig config) : cfg_(std::move(config)) {}

Sink::~Sink() { stop(); }

bool Sink::start(std::string& error) {
  auto local = net::resolve(cfg_.bind, cfg_.port, error);
  if (!local) return false;
  listenFd_ = net::listenTcp(*local, 4096);
  if (listenFd_ < 0) {
    error = "cannot listen on " + local->toString() + ": " + std::strerror(-listenFd_);
    listenFd_ = -1;
    return false;
  }
  port_ = net::localPort(listenFd_);
  net::raiseFdLimit(1'000'000);

  const unsigned threads = resolveThreads(cfg_.threads);
  for (unsigned t = 0; t < threads; ++t) {
    metrics_.push_back(std::make_unique<SinkMetrics>());
    loops_.push_back(std::make_unique<Loop>(listenFd_, cfg_, *metrics_.back(), stopping_));
  }
  for (auto& loop : loops_) threads_.emplace_back([l = loop.get()] { l->run(); });
  return true;
}

void Sink::stop() {
  stopping_.store(true);
  for (auto& t : threads_) {
    if (t.joinable()) t.join();
  }
  threads_.clear();
  if (listenFd_ >= 0) {
    net::closeFd(listenFd_);
    listenFd_ = -1;
  }
}

SinkTotals Sink::totals() const {
  SinkTotals t;
  for (const auto& m : metrics_) {
    t.connections += m->connections.get();
    t.accepted += m->accepted.get();
    t.frames += m->frames.get();
    t.bytes += m->bytes.get();
    t.logins += m->logins.get();
    t.locations += m->locations.get();
    t.heartbeats += m->heartbeats.get();
    t.otherFrames += m->otherFrames.get();
    t.invalidBytes += m->invalidBytes.get();
    t.acksSent += m->acksSent.get();
  }
  return t;
}

void Sink::report(const std::atomic<bool>& stop, std::ostream& out) const {
  char buf[256];
  if (!cfg_.quiet) {
    std::snprintf(buf, sizeof(buf), "%8s %10s %10s %10s %10s %10s %9s\n", "time", "conns",
                  "frames/s", "in/s", "logins", "acks", "invalid");
    out << buf;
  }
  const Nanos start = monotonicNow();
  Nanos last = start;
  Nanos next = start + cfg_.statsInterval;
  SinkTotals prev = totals();
  while (!stop.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const Nanos now = monotonicNow();
    if (now < next || cfg_.quiet) continue;
    const SinkTotals cur = totals();
    const double dt = toSeconds(now - last);
    std::snprintf(buf, sizeof(buf), "%7.1fs %10lld %10s %10s %10s %10s %9s\n",
                  toSeconds(now - start), static_cast<long long>(cur.connections),
                  formatCount(static_cast<double>(cur.frames - prev.frames) / dt).c_str(),
                  formatBytes(static_cast<double>(cur.bytes - prev.bytes) / dt).c_str(),
                  withThousands(cur.logins).c_str(), withThousands(cur.acksSent).c_str(),
                  withThousands(cur.invalidBytes).c_str());
    out << buf;
    out.flush();
    prev = cur;
    last = now;
    while (next <= now) next += cfg_.statsInterval;
  }
}

void printSinkSummary(const SinkTotals& t, double seconds, std::ostream& out) {
  char buf[256];
  out << "\n--- fleetsink summary " << std::string(39, '-') << "\n";
  std::snprintf(buf, sizeof(buf), "  connections       %s accepted, %lld open\n",
                withThousands(t.accepted).c_str(), static_cast<long long>(t.connections));
  out << buf;
  std::snprintf(buf, sizeof(buf), "  frames            %s (%s/s avg), %s in\n",
                withThousands(t.frames).c_str(),
                formatCount(static_cast<double>(t.frames) / std::max(seconds, 1e-9)).c_str(),
                formatBytes(static_cast<double>(t.bytes)).c_str());
  out << buf;
  std::snprintf(buf, sizeof(buf), "  by type           %s login, %s location, %s heartbeat, %s other\n",
                withThousands(t.logins).c_str(), withThousands(t.locations).c_str(),
                withThousands(t.heartbeats).c_str(), withThousands(t.otherFrames).c_str());
  out << buf;
  std::snprintf(buf, sizeof(buf), "  acks sent         %s\n  invalid bytes     %s\n",
                withThousands(t.acksSent).c_str(), withThousands(t.invalidBytes).c_str());
  out << buf;
  out.flush();
}

}  // namespace fleetsim
