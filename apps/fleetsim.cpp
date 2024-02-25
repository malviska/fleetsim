// fleetsim: simulate thousands of GT06 GPS trackers against a TCP server.

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>

#include "fleetsim/config.hpp"
#include "fleetsim/simulator.hpp"

namespace {

std::atomic<bool> gStop{false};

extern "C" void onSignal(int) {
  if (gStop.exchange(true)) std::_Exit(130);  // second Ctrl-C: leave immediately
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
  auto parsed = fleetsim::parseSimArgs(argc, argv);
  if (!parsed.config) {
    (parsed.exitCode == 0 ? std::cout : std::cerr) << parsed.message << "\n";
    return parsed.exitCode;
  }

  installSignalHandlers();
  fleetsim::Simulator simulator(*parsed.config);
  std::string error;
  if (!simulator.prepare(error)) {
    std::cerr << "fleetsim: " << error << "\n";
    return 1;
  }

  const fleetsim::SimSummary summary = simulator.run(gStop, &std::cout);
  fleetsim::printSummary(summary, std::cout);

  const auto& cfg = simulator.config();
  if (!cfg.jsonPath.empty()) {
    std::ofstream json(cfg.jsonPath);
    json << fleetsim::summaryJson(summary, cfg);
    if (!json) {
      std::cerr << "fleetsim: cannot write " << cfg.jsonPath << "\n";
      return 1;
    }
  }
  return summary.connects > 0 ? 0 : 1;  // non-zero if no device ever connected
}
