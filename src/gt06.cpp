#include "fleetsim/gt06.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

namespace fleetsim::gt06 {

namespace {

constexpr std::array<std::uint16_t, 256> makeCrcTable() {
  std::array<std::uint16_t, 256> table{};
  for (unsigned i = 0; i < 256; ++i) {
    auto crc = static_cast<std::uint16_t>(i);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1U) ? static_cast<std::uint16_t>((crc >> 1) ^ 0x8408U)
                       : static_cast<std::uint16_t>(crc >> 1);
    }
    table[i] = crc;
  }
  return table;
}

constexpr auto kCrcTable = makeCrcTable();
static_assert(kCrcTable[1] == 0x1189, "CRC table must match the GT06 specification");

constexpr std::uint8_t kStopCr = 0x0D;
constexpr std::uint8_t kStopLf = 0x0A;
constexpr double kCoordScale = 1'800'000.0;  // degrees * 60 minutes * 30000

std::uint16_t readU16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint32_t readU32(const std::uint8_t* p) noexcept {
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) |
         std::uint32_t{p[3]};
}

std::uint8_t* writeU16(std::uint8_t* p, std::uint16_t v) noexcept {
  *p++ = static_cast<std::uint8_t>(v >> 8);
  *p++ = static_cast<std::uint8_t>(v);
  return p;
}

std::uint8_t* writeU32(std::uint8_t* p, std::uint32_t v) noexcept {
  p = writeU16(p, static_cast<std::uint16_t>(v >> 16));
  return writeU16(p, static_cast<std::uint16_t>(v));
}

// Civil-date conversions (Howard Hinnant's algorithms): no time zones, no libc.
constexpr std::int64_t daysFromCivil(std::int64_t y, unsigned m, unsigned d) noexcept {
  y -= m <= 2 ? 1 : 0;
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

struct Civil {
  std::int64_t year;
  unsigned month;
  unsigned day;
};

constexpr Civil civilFromDays(std::int64_t z) noexcept {
  z += 719468;
  const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  return {y + (m <= 2 ? 1 : 0), m, d};
}

static_assert(daysFromCivil(1970, 1, 1) == 0);
static_assert(civilFromDays(daysFromCivil(2024, 2, 29)).day == 29);

/// Assembles a short-form frame around `content`.
Frame makeFrame(std::uint8_t protocol, const std::uint8_t* content, std::size_t contentLen,
                std::uint16_t serial) noexcept {
  Frame frame;
  assert(contentLen + 10 <= frame.bytes.size());
  std::uint8_t* const begin = frame.bytes.data();
  std::uint8_t* p = begin;
  *p++ = 0x78;
  *p++ = 0x78;
  *p++ = static_cast<std::uint8_t>(1 + contentLen + 2 + 2);  // protocol + content + serial + crc
  *p++ = protocol;
  if (contentLen > 0) {
    std::memcpy(p, content, contentLen);
    p += contentLen;
  }
  p = writeU16(p, serial);
  p = writeU16(p, crcItu(begin + 2, static_cast<std::size_t>(p - (begin + 2))));
  *p++ = kStopCr;
  *p++ = kStopLf;
  frame.size = static_cast<std::size_t>(p - begin);
  return frame;
}

}  // namespace

std::uint16_t crcItu(const std::uint8_t* data, std::size_t len) noexcept {
  std::uint16_t crc = 0xFFFF;
  for (std::size_t i = 0; i < len; ++i) {
    crc = static_cast<std::uint16_t>((crc >> 8) ^ kCrcTable[(crc ^ data[i]) & 0xFFU]);
  }
  return static_cast<std::uint16_t>(crc ^ 0xFFFF);
}

std::optional<TerminalId> encodeTerminalId(std::string_view imei) noexcept {
  constexpr std::size_t kDigits = 16;
  if (imei.empty() || imei.size() > kDigits) return std::nullopt;
  TerminalId id{};
  const std::size_t pad = kDigits - imei.size();
  for (std::size_t i = 0; i < kDigits; ++i) {
    unsigned digit = 0;
    if (i >= pad) {
      const char c = imei[i - pad];
      if (c < '0' || c > '9') return std::nullopt;
      digit = static_cast<unsigned>(c - '0');
    }
    if (i % 2 == 0) {
      id[i / 2] = static_cast<std::uint8_t>(digit << 4);
    } else {
      id[i / 2] = static_cast<std::uint8_t>(id[i / 2] | digit);
    }
  }
  return id;
}

Frame buildLogin(const TerminalId& id, std::uint16_t serial) noexcept {
  return makeFrame(proto::kLogin, id.data(), id.size(), serial);
}

Frame buildLocation(const GpsFix& fix, const CellInfo& cell, std::uint16_t serial) noexcept {
  std::uint8_t content[26];
  std::uint8_t* p = content;

  // Date and time, UTC, one binary byte per field.
  const std::int64_t days =
      fix.unixTime >= 0 ? fix.unixTime / 86400 : (fix.unixTime - 86399) / 86400;
  const std::int64_t secs = fix.unixTime - days * 86400;
  const Civil date = civilFromDays(days);
  *p++ = static_cast<std::uint8_t>(((date.year % 100) + 100) % 100);
  *p++ = static_cast<std::uint8_t>(date.month);
  *p++ = static_cast<std::uint8_t>(date.day);
  *p++ = static_cast<std::uint8_t>(secs / 3600);
  *p++ = static_cast<std::uint8_t>((secs % 3600) / 60);
  *p++ = static_cast<std::uint8_t>(secs % 60);

  // High nibble: length of the GPS block (12); low nibble: satellites in use.
  *p++ = static_cast<std::uint8_t>(0xC0 | std::min<unsigned>(fix.satellites, 15));
  p = writeU32(p, static_cast<std::uint32_t>(std::lround(std::fabs(fix.latitude) * kCoordScale)));
  p = writeU32(p, static_cast<std::uint32_t>(std::lround(std::fabs(fix.longitude) * kCoordScale)));
  *p++ = static_cast<std::uint8_t>(std::clamp(std::lround(fix.speedKmh), 0L, 255L));

  // Course (bits 0-9) plus hemisphere and fix flags.
  auto flags = static_cast<std::uint16_t>(static_cast<unsigned>(std::lround(fix.courseDeg)) % 360U);
  if (fix.latitude >= 0) flags |= 1U << 10;  // north
  if (fix.longitude < 0) flags |= 1U << 11;  // west
  if (fix.positioned) flags |= 1U << 12;
  p = writeU16(p, flags);

  // Serving cell (LBS).
  p = writeU16(p, cell.mcc);
  *p++ = cell.mnc;
  p = writeU16(p, cell.lac);
  *p++ = static_cast<std::uint8_t>(cell.cellId >> 16);
  *p++ = static_cast<std::uint8_t>(cell.cellId >> 8);
  *p++ = static_cast<std::uint8_t>(cell.cellId);

  assert(p == content + sizeof(content));
  return makeFrame(proto::kLocation, content, sizeof(content), serial);
}

Frame buildHeartbeat(const TerminalStatus& status, std::uint16_t serial) noexcept {
  const std::uint8_t content[5] = {status.terminalInfo, status.voltageLevel, status.gsmSignal,
                                   0x00,   // alarm: none
                                   0x02};  // language: English
  return makeFrame(proto::kHeartbeat, content, sizeof(content), serial);
}

Frame buildAck(std::uint8_t protocol, std::uint16_t serial) noexcept {
  return makeFrame(protocol, nullptr, 0, serial);
}

ParseStatus parseFrame(const std::uint8_t* data, std::size_t len, FrameView& out,
                       bool verifyCrc) noexcept {
  if (len == 0) return ParseStatus::kNeedMore;
  if (data[0] != 0x78 && data[0] != 0x79) return ParseStatus::kInvalid;
  if (len < 2) return ParseStatus::kNeedMore;
  if (data[1] != data[0]) return ParseStatus::kInvalid;

  const bool longForm = data[0] == 0x79;
  const std::size_t header = longForm ? 4 : 3;  // start bits + length field
  if (len < header) return ParseStatus::kNeedMore;

  const std::size_t bodyLen = longForm ? readU16(data + 2) : data[2];
  if (bodyLen < 5) return ParseStatus::kInvalid;  // protocol + serial + crc at minimum

  const std::size_t total = header + bodyLen + 2;
  if (len < total) return ParseStatus::kNeedMore;
  if (data[total - 2] != kStopCr || data[total - 1] != kStopLf) return ParseStatus::kInvalid;

  if (verifyCrc) {
    const std::uint16_t expected = crcItu(data + 2, total - 6);
    if (readU16(data + total - 4) != expected) return ParseStatus::kInvalid;
  }

  out.protocol = data[header];
  out.serial = readU16(data + total - 6);
  out.content = data + header + 1;
  out.contentLen = bodyLen - 5;
  out.frameLen = total;
  return ParseStatus::kOk;
}

std::optional<GpsFix> decodeLocation(const FrameView& frame) noexcept {
  const bool isLocation = frame.protocol == proto::kLocation || frame.protocol == proto::kAlarm ||
                          frame.protocol == proto::kLocation2;
  if (!isLocation || frame.contentLen < 18) return std::nullopt;

  const std::uint8_t* c = frame.content;
  GpsFix fix;
  const std::int64_t days = daysFromCivil(2000 + c[0], c[1], c[2]);
  fix.unixTime = days * 86400 + c[3] * 3600 + c[4] * 60 + c[5];
  fix.satellites = c[6] & 0x0F;
  const std::uint16_t flags = readU16(c + 16);
  fix.latitude = readU32(c + 7) / kCoordScale * ((flags & (1U << 10)) ? 1.0 : -1.0);
  fix.longitude = readU32(c + 11) / kCoordScale * ((flags & (1U << 11)) ? -1.0 : 1.0);
  fix.speedKmh = c[15];
  fix.courseDeg = flags & 0x3FFU;
  fix.positioned = (flags & (1U << 12)) != 0;
  return fix;
}

}  // namespace fleetsim::gt06
