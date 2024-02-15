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
