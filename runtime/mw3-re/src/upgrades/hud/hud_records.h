#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "upgrades/mods/pack_manifest.h"
#include "upgrades/mods/pack_visuals_selection.h"

namespace mech3 {
constexpr std::uint64_t kHudDecodedLimit = 536870912;
constexpr size_t kHudRegistryLimit = 1048576;

const std::vector<std::string> &hud_artwork_catalogue();
bool is_named_hud_binding(const PackVisual &visual);

struct HudRecord {
    std::string name, image;
    bool valid = false;
    std::uint64_t decoded_bytes = 0;
};
struct HudRegistry {
    size_t binding_index = 0;
    bool valid = false;
    std::vector<HudRecord> records;
    std::vector<ContentProblem> problems;
};
struct HudReadOptions {
    size_t registry_limit = kHudRegistryLimit;
    content_io::Budget *budget = nullptr;
};
// Checks only the bounded registry, image metadata and 28-byte MW3H header.
// Does not decode/hash pixels or change manifest usability for record/binding faults.
HudRegistry read_hud_registry(const std::string &folder, const PackManifest &manifest,
                              size_t binding_index, const HudReadOptions &options = {});

struct HudPack {
    PackManifest manifest;
    std::vector<HudRegistry> registries;
    // Caller supplies the existing dependency/clash and entry mounting decisions.
    bool eligible = true;
    bool gameplay_mounted = false;
};
enum class HudMode { original, core_critical };
struct HudLegacyCharge {
    std::string image;
    std::uint64_t decoded_bytes = 0;
};
struct HudLegacyPackCharges {
    std::string pack_id;
    // Task 5 supplies validated image byte charges in visual-index/identity order after checking
    // legacy kind, gameplay eligibility and pixels. These are processed after this
    // pack's named records. No identity-to-name guesses are made here.
    std::vector<HudLegacyCharge> images;
};
struct HudLegacyBudget {
    // Task 5 charges standalone inputs first, by input index and identity, with its
    // existing validation. Only accepted bytes are supplied here; original ignores it.
    std::uint64_t standalone_bytes = 0;
    std::vector<HudLegacyPackCharges> packs;
};
struct HudCandidate {
    std::string pack_id;
    size_t binding_index = 0;
    bool valid = false, selected = false;
    std::string reason;
};
struct HudWinner {
    std::string pack_id;
    size_t binding_index = 0;
};
struct HudArtworkResolution {
    std::string name;
    std::vector<HudCandidate> candidates;
    std::optional<HudWinner> named_winner;
};
struct HudChargedImage {
    std::string pack_id, image;
};
struct HudResolution {
    std::vector<HudArtworkResolution> artwork;
    std::vector<ContentProblem> problems;
    std::uint64_t decoded_bytes = 0;
    // Draw lookup may use only accepted legacy paths; rejected ones have no charge.
    std::vector<HudChargedImage> charged_images;
};
// Pure pre-draw resolution. Invalid/ineligible records cost no bytes; shadowed
// records do. There is no draw winner until task 5 supplies native pixels/absence,
// decode results and ordered legacy identity matches. Absent selection means off.
HudResolution resolve_hud_records(const std::vector<HudPack> &packs,
                                  const PackVisualsSelection &selection, HudMode mode,
                                  const HudLegacyBudget &legacy = {},
                                  std::uint64_t decoded_limit = kHudDecodedLimit);
} // namespace mech3
