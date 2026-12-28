// How far the start's texture pack check has got, for the launcher's status line.
// The first start with new packs reads tens of gigabytes before the game has a
// window; with nothing moving on screen it looked frozen, and players closed it (#1242).
#pragma once

#include "platform/loading.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

namespace platform::loading {

// "Checking texture packs: 12 of 29 GB (41%)". Under 10 GB in all, tenths are shown.
inline std::string pack_check_text(std::uint64_t checked_bytes, std::uint64_t total_bytes) {
  constexpr double kGigabyte = 1e9;
  constexpr std::uint64_t kShowTenthsBelow = 10'000'000'000;
  if (total_bytes == 0) return "Checking texture packs";
  if (checked_bytes > total_bytes) checked_bytes = total_bytes;
  const double checked = static_cast<double>(checked_bytes);
  const double total = static_cast<double>(total_bytes);
  const int decimals = total_bytes < kShowTenthsBelow ? 1 : 0;
  const int percent = static_cast<int>(100.0 * checked / total);
  char text[96];
  std::snprintf(text, sizeof text, "Checking texture packs: %.*f of %.*f GB (%d%%)", decimals,
                checked / kGigabyte, decimals, total / kGigabyte, percent);
  return text;
}

// Shows the check while it lives, then puts back the text the load had before.
class PackCheckProgress {
 public:
  explicit PackCheckProgress(std::uint64_t total_bytes)
      : total_bytes_(total_bytes), text_before_(progress.text), percent_before_(progress.percent) {
    show();
  }
  ~PackCheckProgress() {
    progress.text = text_before_;
    progress.percent = percent_before_;
    checkpoint(true);  // At once: the next step may be long and say nothing itself.
  }
  PackCheckProgress(const PackCheckProgress&) = delete;
  PackCheckProgress& operator=(const PackCheckProgress&) = delete;

  void checked(std::uint64_t bytes) {
    checked_bytes_ += bytes;
    show();
  }

 private:
  void show() { report(pack_check_text(checked_bytes_, total_bytes_).c_str()); }

  std::uint64_t total_bytes_;
  std::uint64_t checked_bytes_ = 0;
  std::string text_before_;
  int percent_before_;
};

}  // namespace platform::loading
