#include "fleetsim/simulator.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <ostream>
#include <random>
#include <sstream>
#include <thread>

#include "fleetsim/imei.hpp"
#include "fleetsim/poller.hpp"

namespace fleetsim {

namespace {

std::string line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

std::string line(const char* fmt, ...) {
  char buf[512];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  return buf;
}

}  // namespace

Simulator::Simulator(SimConfig config) : cfg_(std::move(config)) {}

Simulator::~Simulator() = default;

bool Simulator::prepare(std::string& error) {
  auto remote = net::resolve(cfg_.host, cfg_.port, error);
  if (!remote) return false;
  shared_.remote = *remote;

  for (const std::string& address : cfg_.bindAddresses) {
    auto local = net::resolve(address, 0, error, remote->family());
    if (!local) return false;
    shared_.localAddresses.push_back(*local);
  }
  if (!shared_.localAddresses.empty() && !cfg_.kernelPorts) {
    const auto [lo, hi] = cfg_.sourcePortLo != 0
                              ? std::pair{cfg_.sourcePortLo, cfg_.sourcePortHi}
                              : net::ephemeralPortRange();
    shared_.sourcePortLo = lo;
    shared_.sourcePortHi = hi;
    const std::size_t capacity =
        (static_cast<std::size_t>(hi) - lo + 1) * shared_.localAddresses.size();
    if (cfg_.devices > capacity) {
      std::fprintf(stderr,
                   "warning: %zu devices exceed %zu source (ip, port) pairs; add --bind "
                   "addresses or widen --source-ports\n",
                   cfg_.devices, capacity);
    }
  }

  if (!cfg_.replayFile.empty()) {
    ReplayLoadStats stats;
    auto data = loadReplayFile(cfg_.replayFile, stats, error);
    if (!data) return false;
    replay_ = std::move(*data);
    if (!cfg_.devicesSet) cfg_.devices = replay_.tracks.size();
    if (!cfg_.heartbeatSet) cfg_.heartbeat = 0;  // recorded traffic carries its own heartbeats
    if (!cfg_.quiet) {
      std::fprintf(stderr,
                   "replay: %zu frames from %zu devices (%zu lines, %zu skipped, %zu login frames "
                   "dropped)\n",
                   stats.messages, replay_.tracks.size(), stats.lines, stats.skippedLines,
                   stats.loginFrames);
    }
  }

  const std::size_t tracks = replay_.tracks.size();
  specs_.clear();
  specs_.reserve(cfg_.devices);
  for (std::size_t i = 0; i < cfg_.devices; ++i) {
    DeviceSpec spec;
    spec.globalIndex = static_cast<std::uint32_t>(i);
    std::string imei;
    if (tracks > 0) {
      // Reuse recorded tracks under fresh IMEIs to amplify a small capture.
      spec.replayTrack = static_cast<std::int32_t>(i % tracks);
      imei = i < tracks ? replay_.tracks[i].imei : makeImei(cfg_.imeiBase, i);
    } else {
      imei = makeImei(cfg_.imeiBase, i);
    }
    spec.terminalId = *gt06::encodeTerminalId(imei);
    specs_.push_back(spec);
  }

  threads_ = std::min<unsigned>(resolveThreads(cfg_.threads),
                                static_cast<unsigned>(std::max<std::size_t>(1, cfg_.devices)));

  const std::size_t wanted = cfg_.devices + 64;
  const std::size_t limit = net::raiseFdLimit(wanted);
  if (limit < wanted) {
    std::fprintf(stderr,
                 "warning: file descriptor limit is %zu but %zu devices need ~%zu; raise it "
                 "with `ulimit -n`\n",
                 limit, cfg_.devices, wanted);
  }
  return true;
}

SimSummary Simulator::run(std::atomic<bool>& stop, std::ostream* out) {
  const bool live = out != nullptr && !cfg_.quiet;

  metrics_.clear();
  std::vector<std::vector<DeviceSpec>> shards(threads_);
  for (std::size_t i = 0; i < specs_.size(); ++i) shards[i % threads_].push_back(specs_[i]);

  shared_.config = &cfg_;
  shared_.replay = replay_.tracks.empty() ? nullptr : &replay_;
  shared_.stop = &stop;
  shared_.startTime = monotonicNow();
  shared_.startWall = static_cast<std::int64_t>(std::time(nullptr));

  const std::uint64_t seed = cfg_.seedSet ? cfg_.seed : std::random_device{}();
  std::vector<std::unique_ptr<Worker>> workers;
  for (unsigned t = 0; t < threads_; ++t) {
    metrics_.push_back(std::make_unique<SimMetrics>());
    workers.push_back(std::make_unique<Worker>(shared_, std::move(shards[t]),
                                               seed + 0x9E3779B97F4A7C15ULL * (t + 1),
                                               *metrics_.back()));
  }

  if (live) {
    const std::string mode =
        shared_.replay ? "replay of " + std::to_string(replay_.tracks.size()) + " tracks"
                       : "synthetic GPS";
    *out << "fleetsim " FLEETSIM_VERSION " | " << cfg_.devices << " devices -> "
         << shared_.remote.toString() << " | " << threads_ << " threads (" << net::Poller::backend()
         << ") | " << mode << " every " << formatDuration(cfg_.interval) << ", heartbeat "
         << (cfg_.heartbeat > 0 ? formatDuration(cfg_.heartbeat) : "off") << ", ramp-up "
         << (cfg_.rampUp > 0 ? formatCount(cfg_.rampUp) + "/s" : "unlimited");
    if (!shared_.localAddresses.empty()) {
      *out << "\n         sources: " << shared_.localAddresses.size() << " addresses, ports "
           << (shared_.sourcePortLo ? std::to_string(shared_.sourcePortLo) + "-" +
                                          std::to_string(shared_.sourcePortHi) + " per device"
                                    : std::string("chosen by kernel"));
    }
    *out << "\n\n"
         << line("%8s %8s %8s %9s %10s %8s %9s %9s %9s %7s\n", "time", "online", "connect",
                 "msg/s", "out/s", "ack/s", "ack p50", "ack p99", "lag p99", "errors");
    out->flush();
  }

  std::vector<std::thread> threads;
  threads.reserve(workers.size());
  for (auto& worker : workers) threads.emplace_back([w = worker.get()] { w->run(); });

  const Nanos start = shared_.startTime;
  const Nanos deadline = cfg_.duration > 0 ? start + cfg_.duration : INT64_MAX;
  Nanos nextStats = start + cfg_.statsInterval;
  Nanos lastStats = start;
  SimSummary previous = collect();
  std::int64_t peakOnline = 0;

  for (;;) {
    const Nanos now = monotonicNow();
    std::int64_t online = 0;
    for (const auto& m : metrics_) online += m->online.get();
    peakOnline = std::max(peakOnline, online);
    const bool allFinished = std::all_of(workers.begin(), workers.end(),
                                         [](const auto& w) { return w->finished(); });
    if (now >= deadline) stop.store(true);
    const bool ending = stop.load() || allFinished;

    if (now >= nextStats || ending) {
      const SimSummary current = collect();
      peakOnline = std::max(peakOnline, current.online);
      if (live && now >= nextStats) {
        const double dt = toSeconds(now - lastStats);
        const auto acks = current.ackLatency.since(previous.ackLatency);
        const auto lag = current.scheduleLag.since(previous.scheduleLag);
        const std::uint64_t errors =
            current.connectFailures + current.connectTimeouts + current.disconnects;
        *out << line("%7.1fs %8lld %8lld %9s %10s %8s %9s %9s %9s %7s\n", toSeconds(now - start),
                     static_cast<long long>(current.online),
                     static_cast<long long>(current.connecting),
                     formatCount(static_cast<double>(current.framesSent - previous.framesSent) / dt)
                         .c_str(),
                     (formatBytes(static_cast<double>(current.bytesSent - previous.bytesSent) / dt))
                         .c_str(),
                     formatCount(static_cast<double>(current.acks - previous.acks) / dt).c_str(),
                     acks.total ? formatDuration(acks.percentile(50)).c_str() : "-",
                     acks.total ? formatDuration(acks.percentile(99)).c_str() : "-",
                     lag.total ? formatDuration(lag.percentile(99)).c_str() : "-",
                     withThousands(errors).c_str());
        out->flush();
        previous = current;
        lastStats = now;
        while (nextStats <= now) nextStats += cfg_.statsInterval;
      }
      if (ending) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  stop.store(true);
  for (auto& t : threads) t.join();

  SimSummary summary = collect();
  summary.elapsedSeconds = toSeconds(monotonicNow() - start);
  summary.peakOnline = std::max(peakOnline, summary.peakOnline);
  return summary;
}

SimSummary Simulator::collect() const {
  SimSummary s;
  s.devices = cfg_.devices;
  s.threads = threads_;
  for (const auto& m : metrics_) {
    s.online += m->online.get();
    s.connecting += m->connecting.get();
    s.connects += m->connects.get();
    s.reconnects += m->reconnects.get();
    s.connectFailures += m->connectFailures.get();
    s.connectTimeouts += m->connectTimeouts.get();
    s.disconnects += m->disconnects.get();
    s.framesSent += m->framesSent.get();
    s.bytesSent += m->bytesSent.get();
    s.framesReceived += m->framesReceived.get();
    s.bytesReceived += m->bytesReceived.get();
    s.acks += m->acks.get();
    s.backpressureDrops += m->backpressureDrops.get();
    s.devicesFinished += m->devicesFinished.get();
    s.ackLatency.merge(m->ackLatency.snapshot());
    s.scheduleLag.merge(m->scheduleLag.snapshot());
    s.connectTime.merge(m->connectTime.snapshot());
  }
  s.peakOnline = s.online;
  return s;
}

void printSummary(const SimSummary& s, std::ostream& out) {
  const double secs = std::max(s.elapsedSeconds, 1e-9);
  const auto pct = [](const LatencyHistogram::Snapshot& h, double p) {
    return h.total ? formatDuration(h.percentile(p)) : std::string("-");
  };
  out << "\n--- fleetsim summary " << std::string(40, '-') << "\n"
      << line("  duration          %.1f s on %u threads\n", s.elapsedSeconds, s.threads)
      << line("  devices           %s (peak online %s)\n", withThousands(s.devices).c_str(),
              withThousands(static_cast<std::uint64_t>(s.peakOnline)).c_str())
      << line("  connections       %s ok, %s reconnects, %s failed, %s timed out, %s dropped\n",
              withThousands(s.connects).c_str(), withThousands(s.reconnects).c_str(),
              withThousands(s.connectFailures).c_str(), withThousands(s.connectTimeouts).c_str(),
              withThousands(s.disconnects).c_str())
      << line("  frames sent       %s (%s msg/s avg)\n", withThousands(s.framesSent).c_str(),
              formatCount(static_cast<double>(s.framesSent) / secs).c_str())
      << line("  bytes out / in    %s / %s\n", formatBytes(static_cast<double>(s.bytesSent)).c_str(),
              formatBytes(static_cast<double>(s.bytesReceived)).c_str())
      << line("  connect time      p50 %s  p99 %s  max %s\n", pct(s.connectTime, 50).c_str(),
              pct(s.connectTime, 99).c_str(),
              s.connectTime.total ? formatDuration(s.connectTime.max).c_str() : "-")
      << line("  acks received     %s\n", withThousands(s.acks).c_str())
      << line("  ack latency       p50 %s  p90 %s  p99 %s  p99.9 %s  max %s\n",
              pct(s.ackLatency, 50).c_str(), pct(s.ackLatency, 90).c_str(),
              pct(s.ackLatency, 99).c_str(), pct(s.ackLatency, 99.9).c_str(),
              s.ackLatency.total ? formatDuration(s.ackLatency.max).c_str() : "-")
      << line("  schedule lag      p50 %s  p99 %s  max %s  (how late sends fired)\n",
              pct(s.scheduleLag, 50).c_str(), pct(s.scheduleLag, 99).c_str(),
              s.scheduleLag.total ? formatDuration(s.scheduleLag.max).c_str() : "-");
  if (s.backpressureDrops > 0) {
    out << line("  backpressure      %s frames dropped (server not reading fast enough)\n",
                withThousands(s.backpressureDrops).c_str());
  }
  if (s.devicesFinished > 0) {
    out << line("  replays finished  %s devices\n", withThousands(s.devicesFinished).c_str());
  }
  out.flush();
}

std::string summaryJson(const SimSummary& s, const SimConfig& c) {
  const auto ms = [](Nanos ns) { return static_cast<double>(ns) / 1e6; };
  const auto latency = [&](const LatencyHistogram::Snapshot& h) {
    return line(R"({"count": %llu, "p50_ms": %.3f, "p90_ms": %.3f, "p99_ms": %.3f, "p999_ms": %.3f, "max_ms": %.3f})",
                static_cast<unsigned long long>(h.total), ms(h.percentile(50)),
                ms(h.percentile(90)), ms(h.percentile(99)), ms(h.percentile(99.9)), ms(h.max));
  };
  std::ostringstream json;
  json << "{\n"
       << line("  \"version\": \"%s\",\n", FLEETSIM_VERSION)
       << line("  \"devices\": %zu,\n  \"threads\": %u,\n", s.devices, s.threads)
       << line("  \"interval_ms\": %.3f,\n  \"heartbeat_ms\": %.3f,\n", ms(c.interval),
               ms(c.heartbeat))
       << line("  \"elapsed_s\": %.3f,\n  \"peak_online\": %lld,\n", s.elapsedSeconds,
               static_cast<long long>(s.peakOnline))
       << line("  \"connects\": %llu,\n  \"reconnects\": %llu,\n  \"connect_failures\": %llu,\n",
               static_cast<unsigned long long>(s.connects),
               static_cast<unsigned long long>(s.reconnects),
               static_cast<unsigned long long>(s.connectFailures))
       << line("  \"connect_timeouts\": %llu,\n  \"disconnects\": %llu,\n",
               static_cast<unsigned long long>(s.connectTimeouts),
               static_cast<unsigned long long>(s.disconnects))
       << line("  \"frames_sent\": %llu,\n  \"bytes_sent\": %llu,\n",
               static_cast<unsigned long long>(s.framesSent),
               static_cast<unsigned long long>(s.bytesSent))
       << line("  \"frames_received\": %llu,\n  \"bytes_received\": %llu,\n",
               static_cast<unsigned long long>(s.framesReceived),
               static_cast<unsigned long long>(s.bytesReceived))
       << line("  \"acks\": %llu,\n  \"backpressure_drops\": %llu,\n",
               static_cast<unsigned long long>(s.acks),
               static_cast<unsigned long long>(s.backpressureDrops))
       << line("  \"msg_per_sec\": %.1f,\n",
               static_cast<double>(s.framesSent) / std::max(s.elapsedSeconds, 1e-9))
       << "  \"ack_latency\": " << latency(s.ackLatency) << ",\n"
       << "  \"schedule_lag\": " << latency(s.scheduleLag) << ",\n"
       << "  \"connect_time\": " << latency(s.connectTime) << "\n"
       << "}\n";
  return json.str();
}

}  // namespace fleetsim
