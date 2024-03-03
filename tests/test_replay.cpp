#include <gtest/gtest.h>

#include <sstream>

#include "fleetsim/gt06.hpp"
#include "fleetsim/hex.hpp"
#include "fleetsim/replay.hpp"

using namespace fleetsim;

namespace {

std::string hexOf(const gt06::Frame& f) { return toHex(f.data(), f.size); }

}  // namespace

TEST(Replay, GroupsFramesByDeviceAndKeepsOrder) {
  const auto id = *gt06::encodeTerminalId("868000000000001");
  std::ostringstream log;
  log << "# recorded on bench\n"
      << "868000000000001 " << hexOf(gt06::buildLogin(id, 1)) << "\n"  // dropped
      << "868000000000001 " << hexOf(gt06::buildHeartbeat({}, 2)) << "\n"
      << "868000000000002\t" << hexOf(gt06::buildLocation({}, {}, 9)) << "\r\n"
      << "\n"
      << "868000000000001 " << hexOf(gt06::buildLocation({}, {}, 3)) << "\n"
      << "868000000000003 zz\n"        // bad hex
      << "not-an-imei 78780a\n"        // bad device id
      << "868000000000004\n"           // no frame
      << "868000000000002 deadbeef\n";  // not GT06, still replayed verbatim

  std::istringstream in(log.str());
  ReplayLoadStats stats;
  const ReplayData data = parseReplay(in, stats);

  EXPECT_EQ(stats.lines, 10U);
  EXPECT_EQ(stats.loginFrames, 1U);
  EXPECT_EQ(stats.skippedLines, 3U);
  EXPECT_EQ(stats.messages, 4U);

  ASSERT_EQ(data.tracks.size(), 2U);
  const auto& first = data.tracks[0];
  EXPECT_EQ(first.imei, "868000000000001");
  ASSERT_EQ(first.messages.size(), 2U);
  EXPECT_EQ(first.messages[0].protocol, gt06::proto::kHeartbeat);
  EXPECT_EQ(first.messages[0].serial, 2);
  EXPECT_TRUE(first.messages[0].expectsAck);
  EXPECT_EQ(first.messages[1].protocol, gt06::proto::kLocation);
  EXPECT_FALSE(first.messages[1].expectsAck);

  const auto& second = data.tracks[1];
  EXPECT_EQ(second.imei, "868000000000002");
  ASSERT_EQ(second.messages.size(), 2U);
  const auto& raw = second.messages[1];
  EXPECT_EQ(toHex(data.bytes(raw), raw.length), "deadbeef");
  EXPECT_FALSE(raw.expectsAck);
}

TEST(Replay, MissingFileIsAnError) {
  ReplayLoadStats stats;
  std::string error;
  EXPECT_FALSE(loadReplayFile("/nonexistent/records.log", stats, error));
  EXPECT_NE(error.find("cannot open"), std::string::npos);
}
