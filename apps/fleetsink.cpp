// fleetsink: a minimal multi-threaded GT06 server to point fleetsim at.

#include <csignal>
#include <cstdlib>
#include <iostream>

#include "fleetsim/config.hpp"
#include "fleetsim/poller.hpp"
#include "fleetsim/sink.hpp"

namespace {

std::atomic<bool> gStop{false};

extern "C" void onSignal(int) {
  if (gStop.exchange(true)) std::_Exit(130);
}

void installSignalHandlers() {
  struct sigaction sa {};
  sa.sa_handler = onSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
  std::signal(SIGPIPE, SIG_IGN);
}

}  // namespace

int main(int argc, char** argv) {
  auto parsed = fleetsim::parseSinkArgs(argc, argv);
  if (!parsed.config) {
    (parsed.exitCode == 0 ? std::cout : std::cerr) << parsed.message << "\n";
    return parsed.exitCode;
  }
  const fleetsim::SinkConfig cfg = *parsed.config;

  installSignalHandlers();
  fleetsim::Sink sink(cfg);
  std::string error;
  if (!sink.start(error)) {
    std::cerr << "fleetsink: " << error << "\n";
    return 1;
  }
  std::cout << "fleetsink " FLEETSIM_VERSION " | listening on " << cfg.bind << ":" << sink.port()
            << " | " << fleetsim::resolveThreads(cfg.threads) << " threads ("
            << fleetsim::net::Poller::backend() << ") | acks " << (cfg.ack ? "on" : "off")
            << "\n\n";
  std::cout.flush();

  const fleetsim::Nanos start = fleetsim::monotonicNow();
  sink.report(gStop, std::cout);
  sink.stop();
  fleetsim::printSinkSummary(sink.totals(), fleetsim::toSeconds(fleetsim::monotonicNow() - start),
                             std::cout);
  return 0;
}
