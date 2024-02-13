#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace fleetsim {

/// Default 14-digit IMEI body for synthetic devices ("00100000000000").
/// Real trackers never use a 00 prefix, so simulated devices cannot collide with
/// real ones when pointed at a shared server.
constexpr std::uint64_t kDefaultImeiBase = 100'000'000'000ULL;
constexpr std::uint64_t kImeiBodyLimit = 100'000'000'000'000ULL;  // 10^14

/// Luhn check digit for a string of decimal digits, or -1 if it contains a non-digit.
int luhnCheckDigit(std::string_view digits) noexcept;

/// True for a 15-digit string whose last digit is a valid Luhn check digit.
bool isValidImei(std::string_view imei) noexcept;

/// Deterministic, Luhn-valid 15-digit IMEI whose 14-digit body is `base + index`.
std::string makeImei(std::uint64_t base, std::uint64_t index);

}  // namespace fleetsim
