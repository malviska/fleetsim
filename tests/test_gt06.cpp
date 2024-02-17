#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "fleetsim/gt06.hpp"
#include "fleetsim/hex.hpp"

using namespace fleetsim;
using namespace fleetsim::gt06;

namespace {

std::vector<std::uint8_t> bytes(const Frame& f) { return {f.data(), f.data() + f.size}; }

}  // namespace

TEST(Gt06Crc, MatchesCrc16X25CheckValue) {
  const char* check = "123456789";
  EXPECT_EQ(crcItu(reinterpret_cast<const std::uint8_t*>(check), 9), 0x906E);
}

TEST(Gt06Login, MatchesSpecificationExample) {
  // Example login packet from the GT06 protocol document.
  const auto id = encodeTerminalId("0123456789012345");
  ASSERT_TRUE(id);
  EXPECT_EQ(toHex(bytes(buildLogin(*id, 1))), "78780d01012345678901234500018cdd0d0a");
}

TEST(Gt06Login, PadsFifteenDigitImei) {
  // Real IMEIs have 15 digits: the terminal ID left-pads them to 16 BCD digits.
  const auto id = encodeTerminalId("350000000000003");
  ASSERT_TRUE(id);
  EXPECT_EQ(toHex(bytes(buildLogin(*id, 1))), "78780d01035000000000000300012cf30d0a");
}

TEST(Gt06TerminalId, RejectsBadInput) {
  EXPECT_FALSE(encodeTerminalId(""));
  EXPECT_FALSE(encodeTerminalId("12345678901234567"));  // 17 digits
  EXPECT_FALSE(encodeTerminalId("35000000000000A"));
  const auto id = encodeTerminalId("1");
  ASSERT_TRUE(id);
  EXPECT_EQ((*id)[7], 0x01);
  EXPECT_EQ((*id)[0], 0x00);
}

TEST(Gt06Ack, HasExpectedLayout) {
  EXPECT_EQ(toHex(bytes(buildAck(proto::kLogin, 1))), "787805010001d9dc0d0a");
}

struct LocationCase {
  double lat;
  double lon;
};

class Gt06LocationRoundTrip : public ::testing::TestWithParam<LocationCase> {};

TEST_P(Gt06LocationRoundTrip, PreservesFixInEveryHemisphere) {
  GpsFix fix;
  fix.unixTime = 1'706'745'600 + 3661;  // 2024-02-01 01:01:01 UTC
  fix.latitude = GetParam().lat;
  fix.longitude = GetParam().lon;
  fix.speedKmh = 87;
  fix.courseDeg = 271;
  fix.satellites = 11;

  const Frame frame = buildLocation(fix, CellInfo{}, 0x1234);
  FrameView view;
  ASSERT_EQ(parseFrame(frame.data(), frame.size, view), ParseStatus::kOk);
  EXPECT_EQ(view.protocol, proto::kLocation);
  EXPECT_EQ(view.serial, 0x1234);
  EXPECT_EQ(view.frameLen, 36U);

  const auto decoded = decodeLocation(view);
  ASSERT_TRUE(decoded);
  EXPECT_NEAR(decoded->latitude, fix.latitude, 1e-6);
  EXPECT_NEAR(decoded->longitude, fix.longitude, 1e-6);
  EXPECT_EQ(decoded->unixTime, fix.unixTime);
  EXPECT_EQ(decoded->speedKmh, 87);
  EXPECT_EQ(decoded->courseDeg, 271);
  EXPECT_EQ(decoded->satellites, 11);
  EXPECT_TRUE(decoded->positioned);
}

INSTANTIATE_TEST_SUITE_P(Hemispheres, Gt06LocationRoundTrip,
                         ::testing::Values(LocationCase{-23.5505, -46.6333},  // S / W
                                           LocationCase{40.7128, -74.0060},   // N / W
                                           LocationCase{-33.8688, 151.2093},  // S / E
                                           LocationCase{35.6762, 139.6503}));  // N / E

TEST(Gt06Parse, ReportsNeedMoreForEveryPrefix) {
  const Frame frame = buildHeartbeat(TerminalStatus{}, 7);
  FrameView view;
  for (std::size_t len = 0; len < frame.size; ++len) {
    EXPECT_EQ(parseFrame(frame.data(), len, view), ParseStatus::kNeedMore) << "prefix " << len;
  }
  EXPECT_EQ(parseFrame(frame.data(), frame.size, view), ParseStatus::kOk);
}

TEST(Gt06Parse, RejectsCorruption) {
  Frame frame = buildHeartbeat(TerminalStatus{}, 7);
  FrameView view;

  Frame badCrc = frame;
  badCrc.bytes[5] ^= 0xFF;
  EXPECT_EQ(parseFrame(badCrc.data(), badCrc.size, view), ParseStatus::kInvalid);
  EXPECT_EQ(parseFrame(badCrc.data(), badCrc.size, view, false), ParseStatus::kOk);

  Frame badStop = frame;
  badStop.bytes[badStop.size - 1] = 0x00;
  EXPECT_EQ(parseFrame(badStop.data(), badStop.size, view), ParseStatus::kInvalid);

  const std::uint8_t garbage[] = {0x12, 0x34};
  EXPECT_EQ(parseFrame(garbage, sizeof(garbage), view), ParseStatus::kInvalid);
}

TEST(Gt06Parse, AcceptsLongForm) {
  // 0x7979 frame with a 2-byte length: protocol 0x94, 3 content bytes, serial 0x0042.
  std::vector<std::uint8_t> f = {0x79, 0x79, 0x00, 0x08, 0x94, 0xAA, 0xBB, 0xCC, 0x00, 0x42};
  const std::uint16_t crc = crcItu(f.data() + 2, f.size() - 2);
  f.push_back(static_cast<std::uint8_t>(crc >> 8));
  f.push_back(static_cast<std::uint8_t>(crc));
  f.push_back(0x0D);
  f.push_back(0x0A);

  FrameView view;
  ASSERT_EQ(parseFrame(f.data(), f.size(), view), ParseStatus::kOk);
  EXPECT_EQ(view.protocol, 0x94);
  EXPECT_EQ(view.serial, 0x0042);
  EXPECT_EQ(view.contentLen, 3U);
  EXPECT_EQ(view.frameLen, f.size());
}

TEST(Gt06StreamDecoder, ReassemblesFramesSplitAcrossReads) {
  std::vector<std::uint8_t> stream;
  for (std::uint16_t serial = 1; serial <= 50; ++serial) {
    const Frame f = serial % 2 ? buildHeartbeat(TerminalStatus{}, serial)
                               : buildLocation(GpsFix{}, CellInfo{}, serial);
    stream.insert(stream.end(), f.data(), f.data() + f.size);
  }

  // Feed in awkward chunk sizes so frames straddle every possible boundary.
  for (std::size_t chunk : {1U, 2U, 7U, 13U, 64U}) {
    StreamDecoder decoder;
    std::vector<std::uint16_t> serials;
    for (std::size_t pos = 0; pos < stream.size(); pos += chunk) {
      const std::size_t n = std::min(chunk, stream.size() - pos);
      EXPECT_EQ(decoder.feed(stream.data() + pos, n,
                             [&](const FrameView& v) { serials.push_back(v.serial); }),
                0U);
    }
    ASSERT_EQ(serials.size(), 50U) << "chunk " << chunk;
    for (std::uint16_t i = 0; i < 50; ++i) EXPECT_EQ(serials[i], i + 1);
    EXPECT_EQ(decoder.buffered(), 0U);
  }
}

TEST(Gt06StreamDecoder, ResynchronisesAfterGarbage) {
  const Frame a = buildAck(proto::kLogin, 1);
  const Frame b = buildAck(proto::kHeartbeat, 2);
  std::vector<std::uint8_t> stream = {0x00, 0xFF, 0x78, 0x11};  // noise, including a fake start
  stream.insert(stream.end(), a.data(), a.data() + a.size);
  stream.insert(stream.end(), {0xDE, 0xAD});
  stream.insert(stream.end(), b.data(), b.data() + b.size);

  StreamDecoder decoder;
  std::vector<std::uint8_t> protocols;
  const std::size_t skipped = decoder.feed(stream.data(), stream.size(), [&](const FrameView& v) {
    protocols.push_back(v.protocol);
  });
  EXPECT_EQ(skipped, 6U);
  EXPECT_EQ(protocols, (std::vector<std::uint8_t>{proto::kLogin, proto::kHeartbeat}));
}
