#include "fleetsim/poller.hpp"

#include <unistd.h>

#include <cerrno>

namespace fleetsim::net {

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

}  // namespace fleetsim::net
