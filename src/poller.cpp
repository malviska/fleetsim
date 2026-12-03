#include "fleetsim/poller.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>

namespace fleetsim::net {

#if FLEETSIM_EPOLL

namespace {
std::uint32_t interest(bool read, bool write) noexcept {
  return (read ? static_cast<std::uint32_t>(EPOLLIN) : 0U) |
         (write ? static_cast<std::uint32_t>(EPOLLOUT) : 0U);
}
}  // namespace

Poller::Poller(std::size_t maxEvents) : fd_(epoll_create1(EPOLL_CLOEXEC)), events_(maxEvents) {}

Poller::~Poller() {
  if (fd_ >= 0) ::close(fd_);
}

bool Poller::add(int fd, std::uint64_t key, bool read, bool write) noexcept {
  epoll_event ev{};
  ev.events = interest(read, write);
  ev.data.u64 = key;
  return epoll_ctl(fd_, EPOLL_CTL_ADD, fd, &ev) == 0;
}

bool Poller::modify(int fd, std::uint64_t key, bool read, bool write) noexcept {
  epoll_event ev{};
  ev.events = interest(read, write);
  ev.data.u64 = key;
  return epoll_ctl(fd_, EPOLL_CTL_MOD, fd, &ev) == 0;
}

int Poller::wait(std::vector<PollEvent>& out, int timeoutMs) noexcept {
  out.clear();
  const int n = epoll_wait(fd_, events_.data(), static_cast<int>(events_.size()), timeoutMs);
  if (n < 0) return errno == EINTR ? 0 : -1;
  for (int i = 0; i < n; ++i) {
    const std::uint32_t e = events_[static_cast<std::size_t>(i)].events;
    const bool failed = (e & (EPOLLERR | EPOLLHUP)) != 0;
    out.push_back({events_[static_cast<std::size_t>(i)].data.u64,
                   failed || (e & EPOLLIN) != 0, failed || (e & EPOLLOUT) != 0});
  }
  return n;
}

const char* Poller::backend() noexcept { return "epoll"; }

#else  // kqueue

static_assert(sizeof(void*) >= sizeof(std::uint64_t), "kqueue udata must hold a 64-bit key");

Poller::Poller(std::size_t maxEvents) : fd_(kqueue()), events_(maxEvents) {
  if (fd_ >= 0) fcntl(fd_, F_SETFD, FD_CLOEXEC);
}

Poller::~Poller() {
  if (fd_ >= 0) ::close(fd_);
}

bool Poller::add(int fd, std::uint64_t key, bool read, bool write) noexcept {
  return modify(fd, key, read, write);
}

bool Poller::modify(int fd, std::uint64_t key, bool read, bool write) noexcept {
  // EV_ADD on an existing filter updates it, so add and modify are the same operation.
  void* udata = reinterpret_cast<void*>(static_cast<std::uintptr_t>(key));
  struct kevent changes[2];
  EV_SET(&changes[0], fd, EVFILT_READ, EV_ADD | (read ? EV_ENABLE : EV_DISABLE), 0, 0, udata);
  EV_SET(&changes[1], fd, EVFILT_WRITE, EV_ADD | (write ? EV_ENABLE : EV_DISABLE), 0, 0, udata);
  return kevent(fd_, changes, 2, nullptr, 0, nullptr) == 0;
}

int Poller::wait(std::vector<PollEvent>& out, int timeoutMs) noexcept {
  out.clear();
  timespec ts{timeoutMs / 1000, static_cast<long>(timeoutMs % 1000) * 1'000'000L};
  const int n = kevent(fd_, nullptr, 0, events_.data(), static_cast<int>(events_.size()),
                       timeoutMs < 0 ? nullptr : &ts);
  if (n < 0) return errno == EINTR ? 0 : -1;
  for (int i = 0; i < n; ++i) {
    const struct kevent& kev = events_[static_cast<std::size_t>(i)];
    const auto key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(kev.udata));
    const bool failed = (kev.flags & EV_ERROR) != 0;
    out.push_back({key, failed || kev.filter == EVFILT_READ, failed || kev.filter == EVFILT_WRITE});
  }
  return n;
}

const char* Poller::backend() noexcept { return "kqueue"; }

#endif

}  // namespace fleetsim::net
