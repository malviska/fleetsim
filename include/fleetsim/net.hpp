#pragma once

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fleetsim::net {

/// A resolved socket address (IPv4 or IPv6).
struct Endpoint {
  sockaddr_storage storage{};
  socklen_t length = 0;

  int family() const noexcept { return storage.ss_family; }
  const sockaddr* addr() const noexcept { return reinterpret_cast<const sockaddr*>(&storage); }
  std::uint16_t port() const noexcept;
  std::string toString() const;
};

/// Resolves a numeric address or DNS name. `family` may be AF_UNSPEC (IPv4 preferred).
std::optional<Endpoint> resolve(const std::string& host, std::uint16_t port, std::string& error,
                                int family = AF_UNSPEC);

/// Opens a non-blocking TCP socket (TCP_NODELAY, no SIGPIPE), optionally binds it to `local`,
/// and starts connecting. Returns the fd (connected or in progress), or -errno.
///
/// With `localPort` == 0 the kernel picks the source port at connect() time. That search is
/// O(ports in use) once a source IP's range is half full (Linux scans the even half first),
/// so callers opening tens of thousands of sockets per IP should pass an explicit port.
int startConnect(const Endpoint& remote, const Endpoint* local,
                 std::uint16_t localPort = 0) noexcept;

/// The OS ephemeral port range (falls back to the IANA range 49152-65535).
std::pair<std::uint16_t, std::uint16_t> ephemeralPortRange() noexcept;

/// The socket's pending error (SO_ERROR). 0 means a non-blocking connect succeeded.
int pendingError(int fd) noexcept;

/// Non-blocking listening socket with SO_REUSEADDR. Returns the fd or -errno.
int listenTcp(const Endpoint& local, int backlog) noexcept;

/// Accepts one connection as a non-blocking, TCP_NODELAY socket. Returns the fd or -errno.
int acceptConnection(int listenFd) noexcept;

/// send()/recv() wrappers that never raise SIGPIPE. Return byte count or -errno.
ssize_t sendSome(int fd, const std::uint8_t* data, std::size_t len) noexcept;
ssize_t recvSome(int fd, std::uint8_t* data, std::size_t len) noexcept;

/// Port a socket is bound to (useful after binding port 0).
std::uint16_t localPort(int fd) noexcept;

void closeFd(int fd) noexcept;

inline bool wouldBlock(int err) noexcept { return err == EAGAIN || err == EWOULDBLOCK; }

/// Raises the RLIMIT_NOFILE soft limit towards `wanted`; returns the resulting limit.
std::size_t raiseFdLimit(std::size_t wanted) noexcept;

/// Bytes accepted from the application but not yet by the kernel. Preserves ordering:
/// once anything is queued, new writes queue behind it until the socket drains.
class OutboundBuffer {
 public:
  enum class Status {
    kSent,     ///< everything is in the kernel
    kQueued,   ///< some bytes are waiting: watch the socket for writability
    kDropped,  ///< queue limit reached; this write was discarded (peer is not reading)
    kError,    ///< socket error; see `error()`
  };

  explicit OutboundBuffer(std::size_t limit = 64 * 1024) : limit_(limit) {}

  /// Sends `data`, queuing whatever the kernel does not take. Adds to `bytesSent`.
  Status write(int fd, const std::uint8_t* data, std::size_t len, std::size_t& bytesSent);
  /// Sends queued bytes. Returns kSent once empty, kQueued if still backed up, or kError.
  Status flush(int fd, std::size_t& bytesSent);

  bool empty() const noexcept { return pos_ >= queue_.size(); }
  std::size_t queued() const noexcept { return queue_.size() - pos_; }
  int error() const noexcept { return error_; }
  void clear() noexcept;

 private:
  std::vector<std::uint8_t> queue_;
  std::size_t pos_ = 0;
  std::size_t limit_;
  int error_ = 0;
};

}  // namespace fleetsim::net
