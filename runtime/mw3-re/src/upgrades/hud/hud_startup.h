#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "upgrades/hud/hud_records.h"
#include "upgrades/mods/pack_manifest.h"
#include "upgrades/mods/pack_visuals_selection.h"

namespace mech3 {

struct PackEligibilityInput {
    std::string id;
    std::string version;
    bool usable = false;
    bool has_gameplay = false;
    // visuals.txt lists this pack (or true in plain inventory without visuals.txt).
    bool selected = false;
    // Mounted in a run; in the content report, ticked for or owning an entry.
    bool gameplay_on = false;
    std::vector<PackDependency> dependencies;
};

struct PackEligibilityResult {
    bool usable = false;
    std::vector<ContentProblem> problems;
};

// Shared player-mod id clash check and required-dependency fixpoint (contract 2).
// Both content_report and HUD startup call this so admission rules never diverge.
std::vector<PackEligibilityResult>
resolve_pack_eligibility(const std::vector<PackEligibilityInput> &packs,
                         const std::set<std::string> &player_mod_ids_lower = {});

struct HudLegacySprite {
    std::uint64_t identity = 0;
    std::string image_path; // pack-relative path
    std::string open_path;  // filesystem path used to open the image
};

struct HudLegacyBinding {
    size_t binding_index = 0;
    std::string ui_profile; // "prepared-ui-v1" or "unknown"
    std::string ui_kind;    // "hud", "menu", or "unknown"
    bool valid = false;     // true only for validated prepared-ui-v1 hud bindings
    std::vector<HudLegacySprite> sprites;
};

struct HudUiBindingInfo {
    size_t binding_index = 0;
    std::string ui_profile; // "modular-hud-v1", "prepared-ui-v1", or "unknown"
    std::string ui_kind;    // "hud", "menu", or "unknown"
};

struct HudInstalledPackRef {
    std::string folder;
    std::string installed_folder;
    const PackManifest *manifest = nullptr;
    // Usable as inventory (any entry): feeds the resolver's `valid`.
    bool eligible = true;
    // Admitted for this launch context's entry (dependencies on payloads mounted for that
    // entry). A pack that is eligible but not context-eligible stays out of pack_order, so
    // its candidates read `selected: false` / `not-selected`, not `invalid` (contract 3).
    bool context_eligible = true;
    bool gameplay_mounted = false;
    content_io::Budget *budget = nullptr;
};

struct HudPackRecords {
    std::string folder;
    std::string installed_folder;
    std::string pack_id;
    bool eligible = false;
    std::string limit_error;
    std::vector<HudUiBindingInfo> ui_bindings;
    std::vector<HudRegistry> named_registries;
    // Validated prepared-ui-v1 hud bindings in ascending visual index order; menu excluded.
    std::vector<HudLegacyBinding> legacy_hud;
};

struct HudStartupInput {
    std::string pack_library;
    std::string write_dir;
    PackVisualsSelection selection;
    HudMode mode = HudMode::original;
    std::vector<std::string> mounted_mod_roots;
    std::string entry = "mw3";
    std::string game_mode = "single";
    std::vector<std::string> standalone_legacy_inputs;
    std::uint64_t decoded_limit = kHudDecodedLimit;
};

struct HudStartupResult {
    bool has_context = false;
    HudMode mode = HudMode::original;
    // Usable listed pack manifest ids in visuals.txt order (at most 512 unique ids).
    std::vector<std::string> pack_order;
    std::string entry;
    std::string game_mode;
    std::vector<std::string> standalone_legacy_inputs;
    std::uint64_t decoded_limit = kHudDecodedLimit;
    std::vector<HudPackRecords> packs;
    HudResolution resolution;
    std::vector<std::string> log_lines;
};

// Formats a HUD/visual problem using startup's existing "code: Pack visuals: message (file:line)".
std::string format_hud_startup_problem(const ContentProblem &problem);

// Shared HUD evaluation over already-read manifests (used by content_report and
// prepare_hud_startup). Calls resolve_hud_records exactly once per evaluation.
HudStartupResult evaluate_hud_packs(const std::vector<HudInstalledPackRef> &installed_packs,
                                    const PackVisualsSelection &selection, bool library_complete,
                                    HudMode mode, const std::string &entry,
                                    const std::string &game_mode,
                                    const std::vector<std::string> &standalone_legacy_inputs = {},
                                    bool inspect_legacy_sprites = false,
                                    bool check_image_headers = true,
                                    std::uint64_t decoded_limit = kHudDecodedLimit);

// Native startup entry point: discovers the pack library once with bounded checks,
// applies shared clash/dependency eligibility, and evaluates HUD packs. Returns an
// empty selection without reading manifests when pack_library is empty or visuals.txt
// is absent. Never reads or decodes image pixels in original mode.
HudStartupResult prepare_hud_startup(const HudStartupInput &input);

} // namespace mech3
