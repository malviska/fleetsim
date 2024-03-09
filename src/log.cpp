#include "fleetsim/log.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace fleetsim::log {

namespace {

const char* hintFor(int err) {
  switch (err) {
    case EADDRNOTAVAIL:
      return "out of ephemeral ports for this source address; spread connections with --bind "
             "or widen the local port range";
    case EMFILE:
    case ENFILE:
      return "file descriptor limit reached; raise it with `ulimit -n`";
    case ECONNREFUSED:
      return "nothing is listening on the target port";
    case ETIMEDOUT:
      return "server did not answer in time";
    case ENOBUFS:
      return "kernel ran out of socket buffers";
    default:
      return nullptr;
  }
}

std::array<std::atomic<bool>, 256> seen{};

}  // namespace

void errnoOnce(const char* what, int err) {
  if (err >= 0 && static_cast<std::size_t>(err) < seen.size() &&
      seen[static_cast<std::size_t>(err)].exchange(true, std::memory_order_relaxed)) {
    return;
  }
  const char* hint = hintFor(err);
  std::fprintf(stderr, "warning: %s: %s%s%s%s\n", what, std::strerror(err), hint ? " (" : "",
               hint ? hint : "", hint ? ")" : "");
}

}  // namespace fleetsim::log
