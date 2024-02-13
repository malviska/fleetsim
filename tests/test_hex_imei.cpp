#include <gtest/gtest.h>

#include <set>

#include "fleetsim/hex.hpp"
#include "fleetsim/imei.hpp"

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

TEST(Imei, LuhnCheckDigitMatchesKnownImei) {
  EXPECT_EQ(luhnCheckDigit("49015420323751"), 8);  // 490154203237518
  EXPECT_TRUE(isValidImei("490154203237518"));
  EXPECT_FALSE(isValidImei("490154203237517"));
  EXPECT_FALSE(isValidImei("49015420323751"));
  EXPECT_EQ(luhnCheckDigit("12a"), -1);
}

TEST(Imei, GeneratedImeisAreValidUniqueAndDeterministic) {
  std::set<std::string> seen;
  for (std::uint64_t i = 0; i < 10'000; ++i) {
    const std::string imei = makeImei(kDefaultImeiBase, i);
    ASSERT_TRUE(isValidImei(imei)) << imei;
    ASSERT_TRUE(seen.insert(imei).second) << "duplicate " << imei;
  }
  EXPECT_EQ(makeImei(kDefaultImeiBase, 0), "001000000000009");
  EXPECT_EQ(makeImei(kDefaultImeiBase, 0), makeImei(kDefaultImeiBase, 0));
}
