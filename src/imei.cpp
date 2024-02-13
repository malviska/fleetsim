#include "fleetsim/imei.hpp"

#include <cstdio>

namespace fleetsim {

int luhnCheckDigit(std::string_view digits) noexcept {
  int sum = 0;
  bool doubleIt = true;  // the check digit will be appended to the right
  for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
    if (*it < '0' || *it > '9') return -1;
    int d = *it - '0';
    if (doubleIt) {
      d *= 2;
      if (d > 9) d -= 9;
    }
    sum += d;
    doubleIt = !doubleIt;
  }
  return (10 - sum % 10) % 10;
}

bool isValidImei(std::string_view imei) noexcept {
  if (imei.size() != 15) return false;
  const int check = luhnCheckDigit(imei.substr(0, 14));
  return check >= 0 && imei[14] == static_cast<char>('0' + check);
}

std::string makeImei(std::uint64_t base, std::uint64_t index) {
  char body[32];
  std::snprintf(body, sizeof(body), "%014llu",
                static_cast<unsigned long long>((base + index) % kImeiBodyLimit));
  std::string imei(body);
  imei.push_back(static_cast<char>('0' + luhnCheckDigit(imei)));
  return imei;
}

}  // namespace fleetsim
