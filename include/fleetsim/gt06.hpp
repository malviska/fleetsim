#pragma once

// Concox GT06 binary protocol: the de-facto standard spoken by millions of
// low-cost GPS trackers. Frame layout (short form):
//
//   0x78 0x78 | len | protocol | content ... | serial(2) | crc(2) | 0x0D 0x0A
//
// `len` counts protocol + content + serial + crc. The CRC-ITU covers len..serial.
// A long form (0x79 0x79, 2-byte length) is used for larger payloads.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace fleetsim::gt06 {

namespace proto {
constexpr std::uint8_t kLogin = 0x01;
constexpr std::uint8_t kLocation = 0x12;   ///< GPS + LBS
constexpr std::uint8_t kHeartbeat = 0x13;  ///< status information
constexpr std::uint8_t kAlarm = 0x16;      ///< GPS + LBS + status
constexpr std::uint8_t kLocation2 = 0x22;  ///< GPS + LBS (GT06N and newer)
}  // namespace proto

/// CRC-ITU (CRC-16/X-25): reflected polynomial 0x8408, init 0xFFFF, xorout 0xFFFF.
std::uint16_t crcItu(const std::uint8_t* data, std::size_t len) noexcept;

/// Fixed-capacity frame, so building a message never touches the heap.
struct Frame {
  std::array<std::uint8_t, 48> bytes{};
  std::size_t size = 0;
  const std::uint8_t* data() const noexcept { return bytes.data(); }
};

/// Terminal ID: the IMEI as 8 bytes of BCD.
using TerminalId = std::array<std::uint8_t, 8>;

/// Encodes an IMEI (1..16 decimal digits) as BCD, left-padded with zeros.
std::optional<TerminalId> encodeTerminalId(std::string_view imei) noexcept;

struct GpsFix {
  std::int64_t unixTime = 0;  ///< seconds since epoch, UTC
  double latitude = 0;        ///< degrees, negative = south
  double longitude = 0;       ///< degrees, negative = west
  double speedKmh = 0;
  double courseDeg = 0;  ///< 0..360, clockwise from north
  std::uint8_t satellites = 9;
  bool positioned = true;
};

struct CellInfo {
  std::uint16_t mcc = 724;  ///< mobile country code
  std::uint8_t mnc = 5;
  std::uint16_t lac = 0x2a3b;
  std::uint32_t cellId = 0x00c1d2;  ///< 24 bits on the wire
};

struct TerminalStatus {
  std::uint8_t terminalInfo = 0x46;  ///< GPS tracking on, charging, ACC on
  std::uint8_t voltageLevel = 6;     ///< 0 (none) .. 6 (very high)
  std::uint8_t gsmSignal = 4;        ///< 0 (none) .. 4 (strong)
};

Frame buildLogin(const TerminalId& id, std::uint16_t serial) noexcept;
Frame buildLocation(const GpsFix& fix, const CellInfo& cell, std::uint16_t serial) noexcept;
Frame buildHeartbeat(const TerminalStatus& status, std::uint16_t serial) noexcept;
/// Server-to-terminal acknowledgement, echoing the protocol number and serial.
Frame buildAck(std::uint8_t protocol, std::uint16_t serial) noexcept;

/// Terminal messages that a GT06 server answers with an acknowledgement.
constexpr bool expectsAck(std::uint8_t protocol) noexcept {
  return protocol == proto::kLogin || protocol == proto::kHeartbeat || protocol == proto::kAlarm;
}

/// A parsed frame. `content` points into the caller's buffer.
struct FrameView {
  std::uint8_t protocol = 0;
  std::uint16_t serial = 0;
  const std::uint8_t* content = nullptr;
  std::size_t contentLen = 0;
  std::size_t frameLen = 0;  ///< start bits through stop bits
};

enum class ParseStatus { kOk, kNeedMore, kInvalid };

/// Parses one frame at the start of `data`.
/// kNeedMore: `data` is a valid prefix of a frame. kInvalid: not a frame at this offset.
ParseStatus parseFrame(const std::uint8_t* data, std::size_t len, FrameView& out,
                       bool verifyCrc = true) noexcept;

/// Decodes the GPS block of a location (0x12 / 0x16 / 0x22) frame.
std::optional<GpsFix> decodeLocation(const FrameView& frame) noexcept;

/// Incremental decoder for a TCP byte stream. Complete frames are delivered
/// straight from the caller's buffer; only a trailing partial frame is copied.
/// Garbage is skipped byte by byte until the next valid frame.
class StreamDecoder {
 public:
  /// Calls `onFrame(const FrameView&)` for every complete frame.
  /// Returns the number of garbage bytes discarded while resynchronising.
  template <typename OnFrame>
  std::size_t feed(const std::uint8_t* data, std::size_t len, OnFrame&& onFrame) {
    if (pending_.empty()) {
      const auto [consumed, skipped] = drain(data, len, onFrame);
      pending_.assign(data + consumed, data + len);
      return skipped;
    }
    pending_.insert(pending_.end(), data, data + len);
    const auto [consumed, skipped] = drain(pending_.data(), pending_.size(), onFrame);
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    return skipped;
  }

  void reset() noexcept {
    pending_.clear();
    pending_.shrink_to_fit();
  }

  std::size_t buffered() const noexcept { return pending_.size(); }

 private:
  template <typename OnFrame>
  static std::pair<std::size_t, std::size_t> drain(const std::uint8_t* data, std::size_t len,
                                                   OnFrame& onFrame) {
    std::size_t pos = 0;
    std::size_t skipped = 0;
    while (pos < len) {
      FrameView view;
      const ParseStatus status = parseFrame(data + pos, len - pos, view);
      if (status == ParseStatus::kNeedMore) break;
      if (status == ParseStatus::kInvalid) {
        ++pos;
        ++skipped;
        continue;
      }
      onFrame(static_cast<const FrameView&>(view));
      pos += view.frameLen;
    }
    return {pos, skipped};
  }

  std::vector<std::uint8_t> pending_;
};

}  // namespace fleetsim::gt06
