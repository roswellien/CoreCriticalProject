#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace cc_mw3_re::thor_socket {

inline constexpr std::size_t kSha256HexLength = 64;
inline constexpr double kMaxOffsetNorm = 10.0;

inline constexpr std::size_t kForearmBatchIndex = 4;
inline constexpr std::array<std::size_t, 2> kCloseWeaponBatchIndices{15, 16};
inline constexpr std::array<std::size_t, 2> kFarWeaponBatchIndices{5, 6};
inline constexpr std::array<std::size_t, 2> kWeaponBatchVertexCounts{234, 2817};

inline constexpr char kOptionUsage[] =
    "--cc-thor-socket requires SHA256_LOD0 SHA256_LOD1 X Y Z "
    "(distinct lowercase 64-hex SHA-256 digests and finite model-unit offset with norm in (0, 10])";

struct Config {
    std::string sha256_lod0;
    std::string sha256_lod1;
    std::array<float, 3> local_offset{};
};

inline bool is_canonical_sha256(std::string_view text) noexcept {
    if (text.size() != kSha256HexLength)
        return false;
    for (const char c : text) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower_hex = c >= 'a' && c <= 'f';
        if (!digit && !lower_hex)
            return false;
    }
    return true;
}

inline std::optional<float> parse_finite_coordinate(std::string_view text) noexcept {
    if (text.empty())
        return std::nullopt;
    // Allow a single leading '+', which std::from_chars does not accept.
    if (text.front() == '+') {
        text.remove_prefix(1);
        if (text.empty() || text.front() == '-' || text.front() == '+')
            return std::nullopt;
    }
    float value = 0.f;
    const auto *end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value, std::chars_format::general);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value))
        return std::nullopt;
    return value == 0.f ? 0.f : value;
}

inline bool valid_offset(const std::array<float, 3> &offset) noexcept {
    for (const float component : offset) {
        if (!std::isfinite(component))
            return false;
    }
    const double dx = static_cast<double>(offset[0]);
    const double dy = static_cast<double>(offset[1]);
    const double dz = static_cast<double>(offset[2]);
    const double norm = std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::isfinite(norm) && norm > 0.0 && norm <= kMaxOffsetNorm;
}

inline bool is_valid(const Config &config) noexcept {
    return is_canonical_sha256(config.sha256_lod0) &&
           is_canonical_sha256(config.sha256_lod1) &&
           config.sha256_lod0 != config.sha256_lod1 &&
           valid_offset(config.local_offset);
}

inline std::optional<Config> parse_option_values(std::string_view sha256_lod0,
                                                 std::string_view sha256_lod1,
                                                 std::string_view x_text,
                                                 std::string_view y_text,
                                                 std::string_view z_text) {
    if (!is_canonical_sha256(sha256_lod0) || !is_canonical_sha256(sha256_lod1) ||
        sha256_lod0 == sha256_lod1)
        return std::nullopt;
    const auto x = parse_finite_coordinate(x_text);
    const auto y = parse_finite_coordinate(y_text);
    const auto z = parse_finite_coordinate(z_text);
    if (!x || !y || !z)
        return std::nullopt;
    Config config{std::string(sha256_lod0), std::string(sha256_lod1), {*x, *y, *z}};
    if (!valid_offset(config.local_offset))
        return std::nullopt;
    return config;
}

// Parses one --cc-thor-socket option at argv[*index], rejecting duplicates and
// malformed values even when Core Critical visuals are disabled.
inline bool parse_cli_option(int argc, const char *const *argv, int *index,
                             std::optional<Config> &target,
                             std::string *error = nullptr) {
    if (!index || *index < 0 || *index >= argc || !argv || !argv[*index] ||
        std::string_view(argv[*index]) != "--cc-thor-socket")
        return false;
    if (target.has_value()) {
        if (error)
            *error = "--cc-thor-socket may only be specified once";
        return false;
    }
    if (*index + 5 >= argc) {
        if (error)
            *error = kOptionUsage;
        return false;
    }
    for (int offset = 1; offset <= 5; ++offset) {
        if (!argv[*index + offset]) {
            if (error)
                *error = kOptionUsage;
            return false;
        }
    }
    auto parsed = parse_option_values(argv[*index + 1], argv[*index + 2], argv[*index + 3],
                                      argv[*index + 4], argv[*index + 5]);
    if (!parsed) {
        if (error)
            *error = kOptionUsage;
        return false;
    }
    target = std::move(*parsed);
    *index += 5;
    return true;
}

} // namespace cc_mw3_re::thor_socket
