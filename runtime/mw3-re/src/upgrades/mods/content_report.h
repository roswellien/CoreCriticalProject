#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace mech3 {
constexpr size_t kContentRowsPerKind = 1024;
constexpr size_t kContentItemsPerKind = 4096;
constexpr size_t kContentReportLegacyHudInputsLimit = 64;

struct ContentReportOptions {
    std::string hud_mode = "original"; // "original" or "core-critical"
    std::string entry = "mw3";
    std::string game_mode = "single";  // "single" or "network"
    // Effective standalone legacy HUD artwork inputs, in order (at most 64).
    std::vector<std::string> hud_artwork;
};

// Contract 3, version 1.4: one deterministic JSON document, with a trailing newline.
// Reads only; never initializes SDL, mounts content, migrates ticks or writes.
// Invalid/unreadable library, install or context arguments throw a plain exception.
std::string content_report(const std::string &install, const std::string &write_dir,
                           const std::string &library, const std::string &runtime_version,
                           const ContentReportOptions &options = {});

// Returns -1 when this is not a report invocation. Otherwise handles only the
// report's arguments (--install, --write-dir, --pack-library and optional
// --cc-hud, --entry, --game-mode, repeated --cc-hud-artwork up to 64) and
// returns its process status, before normal startup.
int content_report_command(int argc, char **argv, const std::string &runtime_version);

} // namespace mech3
