#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fleetsim {

/// Parses an even-length hex string ("78780d01...") into bytes.
/// Returns std::nullopt on odd length or any non-hex character.
std::optional<std::vector<std::uint8_t>> parseHex(std::string_view hex);

/// Lower-case hex encoding.
std::string toHex(const std::uint8_t* data, std::size_t len);

inline std::string toHex(const std::vector<std::uint8_t>& bytes) {
  return toHex(bytes.data(), bytes.size());
}

}  // namespace fleetsim
