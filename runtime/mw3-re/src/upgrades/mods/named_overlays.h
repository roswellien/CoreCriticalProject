#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mech3 {
// Immutable metadata belongs to the mounted gameplay root, never to a search
// path. Sound objects retain it until their set retires; images copy their data.
struct NamedResource {
    std::filesystem::path root;
    std::string name, file;
    uint64_t bytes = 0;
};
struct NamedSound : NamedResource {
    std::string set;
    bool voice = false, looped = false;
    float volume = 1;
};
struct NamedOverlays {
    std::vector<std::shared_ptr<const NamedSound>> sounds;
    std::vector<NamedResource> images;
};

constexpr const char* kNamedOverlayFile = "zbd/named-overlays.json";
constexpr uint64_t kNamedMediaLimit = 64 * 1024 * 1024;
// Snapshot in enabled-mod order. Invalid registries are logged and excluded as
// a unit. No sample/pixel buffers are read until a consumer requests them.
NamedOverlays load_named_overlays();
// Revalidate ownership, limits and media headers at lazy load; throws on faults.
std::string read_named_resource(const NamedResource& resource, bool sound);
// Used by both saved and mounted multiplayer hashes. Only sound definitions
// participate; icons and WAV sample bytes are cosmetic. Empty means no sounds.
std::string named_overlay_gameplay_part(const std::filesystem::path& root);
// Conflict reporting shares by sound/image name. Invalid registries retain the
// whole-file key because their records cannot participate in additive lookup.
std::vector<std::string> named_overlay_file_keys(const std::filesystem::path& root);
} // namespace mech3
