#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <system_error>

namespace sdlfe {

struct SunTestValues {
  float strength;
  float ambient;
  float disc_degrees;
};

inline constexpr char sun_test_usage[] =
    "--cc-sun-test requires STRENGTH AMBIENT DISC_DEGREES "
    "(strength 0..4, ambient 0..1, disc 0 or 0.01..10)";

inline std::optional<SunTestValues> parse_sun_test_values(
    std::initializer_list<std::string_view> arguments) {
  constexpr std::array<float, 3> maximums{4.f, 1.f, 10.f};
  constexpr float minimum_disc_degrees = 0.01f;
  if (arguments.size() != maximums.size()) return std::nullopt;

  std::array<float, 3> values{};
  for (std::size_t i = 0; i < values.size(); ++i) {
    auto text = arguments.begin()[i];
    // Preserve a leading plus, which the decimal from_chars grammar excludes.
    if (!text.empty() && text.front() == '+') {
      text.remove_prefix(1);
      if (!text.empty() && text.front() == '-') return std::nullopt;
    }
    if (text.empty()) return std::nullopt;

    float value = 0.f;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value, std::chars_format::general);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value) ||
        std::fpclassify(value) == FP_SUBNORMAL || value < 0.f || value > maximums[i]) {
      return std::nullopt;
    }
    values[i] = value == 0.f ? 0.f : value;
  }

  const auto [strength, ambient, disc_degrees] = values;
  if (disc_degrees > 0.f && disc_degrees < minimum_disc_degrees) return std::nullopt;
  return SunTestValues{strength, ambient, disc_degrees};
}

}  // namespace sdlfe
