#include "fleetsim/replay.hpp"

#include <fstream>
#include <istream>
#include <string_view>
#include <unordered_map>

#include "fleetsim/gt06.hpp"
#include "fleetsim/hex.hpp"

namespace fleetsim {

namespace {

std::string_view trim(std::string_view s) noexcept {
  const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
  return s;
}

}  // namespace

ReplayData parseReplay(std::istream& in, ReplayLoadStats& stats) {
  ReplayData data;
  std::unordered_map<std::string, std::size_t> trackIndex;
  std::string line;

  while (std::getline(in, line)) {  // line-oriented: no chunk-boundary corruption
    ++stats.lines;
    const std::string_view text = trim(line);
    if (text.empty() || text.front() == '#') continue;

    const std::size_t split = text.find_first_of(" \t");
    if (split == std::string_view::npos) {
      ++stats.skippedLines;
      continue;
    }
    const std::string_view imei = text.substr(0, split);
    const auto frame = parseHex(trim(text.substr(split + 1)));
    if (!frame || frame->empty() || !gt06::encodeTerminalId(imei)) {
      ++stats.skippedLines;
      continue;
    }

    ReplayData::Message message;
    gt06::FrameView view;
    if (gt06::parseFrame(frame->data(), frame->size(), view, false) == gt06::ParseStatus::kOk) {
      if (view.protocol == gt06::proto::kLogin) {
        ++stats.loginFrames;
        continue;
      }
      message.protocol = view.protocol;
      message.serial = view.serial;
      message.expectsAck = gt06::expectsAck(view.protocol);
    }

    auto [it, inserted] = trackIndex.try_emplace(std::string(imei), data.tracks.size());
    if (inserted) data.tracks.push_back({std::string(imei), {}});

    message.offset = data.blob.size();
    message.length = static_cast<std::uint32_t>(frame->size());
    data.blob.insert(data.blob.end(), frame->begin(), frame->end());
    data.tracks[it->second].messages.push_back(message);
    ++stats.messages;
  }
  return data;
}

std::optional<ReplayData> loadReplayFile(const std::string& path, ReplayLoadStats& stats,
                                         std::string& error) {
  std::ifstream file(path);
  if (!file) {
    error = "cannot open replay file '" + path + "'";
    return std::nullopt;
  }
  ReplayData data = parseReplay(file, stats);
  if (data.tracks.empty()) {
    error = "replay file '" + path + "' contains no usable frames";
    return std::nullopt;
  }
  return data;
}

}  // namespace fleetsim
