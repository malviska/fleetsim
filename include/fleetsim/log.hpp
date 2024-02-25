#pragma once

namespace fleetsim::log {

/// Prints "what: <strerror> (hint)" to stderr the first time each errno value is seen,
/// process-wide. Keeps a 100k-connection failure storm down to one line per cause.
void errnoOnce(const char* what, int err);

}  // namespace fleetsim::log
