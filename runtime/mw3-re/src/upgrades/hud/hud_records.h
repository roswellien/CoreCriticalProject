#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "upgrades/mods/pack_manifest.h"

namespace mech3 {
constexpr std::uint64_t kHudDecodedLimit = 536870912;
constexpr size_t kHudRegistryLimit = 1048576;

const std::vector<std::string> &hud_artwork_catalogue();
// The fixed public-name to native-lookup-name table (contract 4's "Named
// artwork catalogue"): all 98 literal pairs, no guessed or hash-derived names.
// The known archive-spelling exceptions (grn/yel/blk, hud_othererrow_*, the
// radar _sm suffix) stay inside the native column, not the public names.
const std::map<std::string, std::string> &hud_artwork_native_names();
bool is_named_hud_binding(const PackVisual &visual);

struct HudRecord {
    std::string name;
    std::string image;
    bool valid = false;
    std::uint64_t decoded_bytes = 0;
};
// Folder names distinguish installed sources even when a broken manifest has no id.
// Standalone sources use input_index instead of pack_id/installed_folder.
struct HudSource {
    std::string pack_id;
    std::optional<size_t> input_index;
    std::string installed_folder;
};
struct HudProblem {
    HudSource source;
    ContentProblem problem;
};
struct HudRegistry {
    size_t binding_index = 0;
    bool valid = false;
    std::vector<HudRecord> records;
    std::vector<HudProblem> problems;
};
struct HudReadOptions {
    size_t registry_limit = kHudRegistryLimit;
    content_io::Budget *budget = nullptr;
    // When false (e.g. startup in original mode), validate the registry JSON
    // and catalogue names without opening image payload files.
    bool check_image_headers = true;
};
// Checks only the bounded registry, image metadata and 28-byte MW3H header.
// Does not decode/hash pixels or change manifest usability for record/binding faults.
HudRegistry read_hud_registry(const std::string &folder, const PackManifest &manifest,
                              size_t binding_index, const HudReadOptions &options = {});

struct HudPack {
    PackManifest manifest;
    std::vector<HudRegistry> registries;
    // Caller supplies the existing dependency/clash admission decision.
    bool eligible = true;
    // Caller supplies the unique installed folder name, never a machine path.
    std::string installed_folder;
};
enum class HudMode { original, core_critical };
struct HudContext {
    HudMode mode = HudMode::core_critical;
    std::vector<std::string> pack_order;
    // Entry-specific mounting facts belong to launch context, not inventory.
    std::set<std::string> gameplay_mounted;
};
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
struct HudStandaloneCharge {
    size_t input_index = 0;
    std::string image;
    std::uint64_t decoded_bytes = 0;
};
struct HudLegacyBudget {
    // Task 5 supplies validated facts, not pre-summed bytes. Input indices preserve
    // effective input order; image labels sort identities within each input.
    std::vector<HudStandaloneCharge> standalone;
    std::vector<HudLegacyPackCharges> packs;
};
struct HudCandidate {
    std::string pack_id;
    size_t binding_index = 0;
    bool valid = false;
    std::optional<bool> selected;
    std::string reason;
    std::string installed_folder;
};
struct HudWinner {
    std::string pack_id;
    size_t binding_index = 0;
    std::string image;
    std::string installed_folder;
};
struct HudArtworkResolution {
    std::string name;
    std::vector<HudCandidate> candidates;
    std::optional<HudWinner> named_winner;
};
struct HudChargedImage {
    HudSource source;
    std::string image;
};
struct HudResolution {
    std::vector<HudArtworkResolution> artwork;
    std::vector<HudProblem> problems;
    std::uint64_t decoded_bytes = 0;
    // Draw lookup may use only accepted legacy paths; rejected ones have no charge.
    std::vector<HudChargedImage> charged_images;
};
// Pure pre-draw resolution. Invalid/ineligible records cost no bytes; shadowed
// records do. There is no draw winner until task 5 supplies native pixels/absence,
// decode results and ordered legacy identity matches. No context is plain inventory:
// selected is absent, reasons are invalid/available, no winners or charges. A game
// start without visuals.txt supplies a context with empty pack_order (not-selected).
// Equal manifest ids retain both inputs, ordered by installed_folder; charges still
// share the contract's pack-id/path identity. Installed folder names must be unique.
HudResolution resolve_hud_records(const std::vector<HudPack> &packs,
                                  const std::optional<HudContext> &context = std::nullopt,
                                  const HudLegacyBudget &legacy = {},
                                  std::uint64_t decoded_limit = kHudDecodedLimit);
} // namespace mech3
