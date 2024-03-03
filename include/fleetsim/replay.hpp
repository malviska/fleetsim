#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace fleetsim {

/// Recorded device traffic, loaded once and shared read-only by all workers.
/// All frames live in one contiguous blob to keep millions of messages cheap.
struct ReplayData {
  struct Message {
    std::size_t offset = 0;
    std::uint32_t length = 0;
    std::uint16_t serial = 0;
    std::uint8_t protocol = 0;
    bool expectsAck = false;
  };
  struct Track {
    std::string imei;
    std::vector<Message> messages;
  };

  std::vector<std::uint8_t> blob;
  std::vector<Track> tracks;

  const std::uint8_t* bytes(const Message& m) const noexcept { return blob.data() + m.offset; }
};

struct ReplayLoadStats {
  std::size_t lines = 0;
  std::size_t messages = 0;
  std::size_t skippedLines = 0;  ///< malformed: bad hex, bad device id, missing frame
  std::size_t loginFrames = 0;   ///< dropped: the simulator logs in on every (re)connect
};

/// Parses replay data with one frame per line: "<imei> <hex-frame>".
/// Blank lines and lines starting with '#' are ignored. Tracks keep first-seen order.
ReplayData parseReplay(std::istream& in, ReplayLoadStats& stats);

std::optional<ReplayData> loadReplayFile(const std::string& path, ReplayLoadStats& stats,
                                         std::string& error);

}  // namespace fleetsim
