#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__linux__)
#define FLEETSIM_EPOLL 1
#include <sys/epoll.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define FLEETSIM_KQUEUE 1
#include <sys/event.h>
#else
#error "fleetsim needs epoll (Linux) or kqueue (macOS/BSD)"
#endif

namespace fleetsim::net {

struct PollEvent {
  std::uint64_t key = 0;   ///< opaque value registered with the fd
  bool readable = false;   ///< also set on error/hang-up so the read path sees it
  bool writable = false;   ///< also set on error/hang-up so connect completion sees it
};

/// Level-triggered readiness notification over epoll (Linux) or kqueue (macOS/BSD).
/// One instance per thread; not thread-safe.
class Poller {
 public:
  explicit Poller(std::size_t maxEvents = 1024);
  ~Poller();
  Poller(const Poller&) = delete;
  Poller& operator=(const Poller&) = delete;

  bool valid() const noexcept { return fd_ >= 0; }

  /// Registers `fd`. `key` is returned verbatim in every PollEvent for it.
  bool add(int fd, std::uint64_t key, bool read, bool write) noexcept;
  /// Changes interest (and key) of an already registered fd.
  bool modify(int fd, std::uint64_t key, bool read, bool write) noexcept;
  /// Waits up to `timeoutMs` (-1 = forever). Fills `out`; returns the event count or -1.
  int wait(std::vector<PollEvent>& out, int timeoutMs) noexcept;

  static const char* backend() noexcept;

 private:
  int fd_ = -1;
#if FLEETSIM_EPOLL
  std::vector<epoll_event> events_;
#else
  std::vector<struct kevent> events_;
#endif
};

}  // namespace fleetsim::net
