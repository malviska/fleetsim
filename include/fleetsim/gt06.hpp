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

}  // namespace fleetsim::gt06
