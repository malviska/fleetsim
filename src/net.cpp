#include "fleetsim/net.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

// Defer ephemeral-port selection from bind() to connect(), so binding to a source
// address does not exhaust ports per source IP instead of per 4-tuple (Linux >= 4.2).
#ifndef IP_BIND_ADDRESS_NO_PORT
#define IP_BIND_ADDRESS_NO_PORT 24
#endif

namespace fleetsim::net {

namespace {

void configureStream(int fd) noexcept {
  const int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

int openStreamSocket(int family) noexcept {
  const int fd = ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  return fd < 0 ? -errno : fd;
}

}  // namespace

std::uint16_t Endpoint::port() const noexcept {
  if (family() == AF_INET) return ntohs(reinterpret_cast<const sockaddr_in*>(&storage)->sin_port);
  if (family() == AF_INET6) {
    return ntohs(reinterpret_cast<const sockaddr_in6*>(&storage)->sin6_port);
  }
  return 0;
}

std::string Endpoint::toString() const {
  char host[INET6_ADDRSTRLEN] = "?";
  char out[INET6_ADDRSTRLEN + 16];
  if (family() == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(&storage)->sin_addr, host,
              sizeof(host));
    std::snprintf(out, sizeof(out), "%s:%u", host, port());
  } else if (family() == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(&storage)->sin6_addr, host,
              sizeof(host));
    std::snprintf(out, sizeof(out), "[%s]:%u", host, port());
  } else {
    std::snprintf(out, sizeof(out), "%s", host);
  }
  return out;
}

std::optional<Endpoint> resolve(const std::string& host, std::uint16_t port, std::string& error,
                                int family) {
  addrinfo hints{};
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICSERV;
  addrinfo* results = nullptr;
  const std::string service = std::to_string(port);
  const int rc = getaddrinfo(host.c_str(), service.c_str(), &hints, &results);
  if (rc != 0) {
    error = "cannot resolve '" + host + "': " + gai_strerror(rc);
    return std::nullopt;
  }
  const addrinfo* chosen = results;
  for (const addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
    if (ai->ai_family == AF_INET) {  // prefer IPv4 when both are available
      chosen = ai;
      break;
    }
  }
  Endpoint ep;
  std::memcpy(&ep.storage, chosen->ai_addr, chosen->ai_addrlen);
  ep.length = static_cast<socklen_t>(chosen->ai_addrlen);
  freeaddrinfo(results);
  return ep;
}

int startConnect(const Endpoint& remote, const Endpoint* local) noexcept {
  const int fd = openStreamSocket(remote.family());
  if (fd < 0) return fd;
  configureStream(fd);

  if (local != nullptr) {
    const int one = 1;
    setsockopt(fd, IPPROTO_IP, IP_BIND_ADDRESS_NO_PORT, &one, sizeof(one));
    if (::bind(fd, local->addr(), local->length) < 0) {
      const int err = errno;
      ::close(fd);
      return -err;
    }
  }

  if (::connect(fd, remote.addr(), remote.length) < 0 && errno != EINPROGRESS) {
    const int err = errno;
    ::close(fd);
    return -err;
  }
  return fd;
}

int pendingError(int fd) noexcept {
  int err = 0;
  socklen_t len = sizeof(err);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) return errno;
  return err;
}

int listenTcp(const Endpoint& local, int backlog) noexcept {
  const int fd = openStreamSocket(local.family());
  if (fd < 0) return fd;
  const int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  if (::bind(fd, local.addr(), local.length) < 0 || ::listen(fd, backlog) < 0) {
    const int err = errno;
    ::close(fd);
    return -err;
  }
  return fd;
}

int acceptConnection(int listenFd) noexcept {
  const int fd = ::accept4(listenFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
  if (fd < 0) return -errno;
  configureStream(fd);
  return fd;
}

ssize_t sendSome(int fd, const std::uint8_t* data, std::size_t len) noexcept {
  const ssize_t n = ::send(fd, data, len, MSG_NOSIGNAL);
  return n < 0 ? -errno : n;
}

ssize_t recvSome(int fd, std::uint8_t* data, std::size_t len) noexcept {
  const ssize_t n = ::recv(fd, data, len, 0);
  return n < 0 ? -errno : n;
}

std::uint16_t localPort(int fd) noexcept {
  sockaddr_storage ss{};
  socklen_t len = sizeof(ss);
  if (getsockname(fd, reinterpret_cast<sockaddr*>(&ss), &len) < 0) return 0;
  Endpoint ep;
  ep.storage = ss;
  ep.length = len;
  return ep.port();
}

void closeFd(int fd) noexcept {
  if (fd >= 0) ::close(fd);
}

std::size_t raiseFdLimit(std::size_t wanted) noexcept {
  rlimit rl{};
  if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return 0;
  if (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < wanted) {
    rlim_t target = static_cast<rlim_t>(wanted);
    if (rl.rlim_max != RLIM_INFINITY && target > rl.rlim_max) target = rl.rlim_max;
    rl.rlim_cur = target;
    setrlimit(RLIMIT_NOFILE, &rl);
    getrlimit(RLIMIT_NOFILE, &rl);
  }
  return rl.rlim_cur == RLIM_INFINITY ? wanted : static_cast<std::size_t>(rl.rlim_cur);
}

OutboundBuffer::Status OutboundBuffer::write(int fd, const std::uint8_t* data, std::size_t len,
                                             std::size_t& bytesSent) {
  if (!empty()) {  // already backed up: queue behind existing bytes to keep ordering
    if (queued() + len > limit_) return Status::kDropped;
    queue_.insert(queue_.end(), data, data + len);
    return Status::kQueued;
  }
  std::size_t offset = 0;
  while (offset < len) {
    const ssize_t n = sendSome(fd, data + offset, len - offset);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n == -EINTR) continue;
    if (n < 0 && wouldBlock(static_cast<int>(-n))) break;
    error_ = n < 0 ? static_cast<int>(-n) : EPIPE;
    bytesSent += offset;
    return Status::kError;
  }
  bytesSent += offset;
  if (offset == len) return Status::kSent;
  queue_.assign(data + offset, data + len);
  pos_ = 0;
  return Status::kQueued;
}

OutboundBuffer::Status OutboundBuffer::flush(int fd, std::size_t& bytesSent) {
  while (pos_ < queue_.size()) {
    const ssize_t n = sendSome(fd, queue_.data() + pos_, queue_.size() - pos_);
    if (n > 0) {
      pos_ += static_cast<std::size_t>(n);
      bytesSent += static_cast<std::size_t>(n);
      continue;
    }
    if (n == -EINTR) continue;
    if (n < 0 && wouldBlock(static_cast<int>(-n))) return Status::kQueued;
    error_ = n < 0 ? static_cast<int>(-n) : EPIPE;
    return Status::kError;
  }
  clear();
  return Status::kSent;
}

void OutboundBuffer::clear() noexcept {
  queue_.clear();
  if (queue_.capacity() > 4096) queue_.shrink_to_fit();  // don't pin memory after a backlog
  pos_ = 0;
}

}  // namespace fleetsim::net
