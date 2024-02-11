#include <gtest/gtest.h>

#include "fleetsim/hex.hpp"

using namespace fleetsim;

TEST(Hex, RoundTrips) {
  const auto bytes = parseHex("78780D01ff00");
  ASSERT_TRUE(bytes);
  EXPECT_EQ(*bytes, (std::vector<std::uint8_t>{0x78, 0x78, 0x0D, 0x01, 0xFF, 0x00}));
  EXPECT_EQ(toHex(*bytes), "78780d01ff00");
}

TEST(Hex, RejectsMalformedInput) {
  EXPECT_FALSE(parseHex("787"));   // odd length
  EXPECT_FALSE(parseHex("78zz"));  // non-hex
  EXPECT_FALSE(parseHex("78 8"));
  ASSERT_TRUE(parseHex(""));
  EXPECT_TRUE(parseHex("")->empty());
}
