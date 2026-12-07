#include "upgrades/hud/hud_startup.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

#include <nlohmann-json/json.hpp>

#include "upgrades/mods/content_io.h"
#include "upgrades/mods/mod_declaration.h"
#include "upgrades/update/update.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

fs::path normalized_folder_entry(const fs::path &folder) {
    fs::path entry = folder.lexically_normal();
    while (entry.filename().empty()) {
        if (!entry.has_relative_path())
            break;
        entry = entry.parent_path();
    }
    return entry;
}

bool refuse_links_under(const fs::path &root, const std::string &relative,
                        content_io::Budget *budget) {
    fs::path at = normalized_folder_entry(root);
    if (content_io::is_link(at))
        return false;
    std::error_code error;
    const auto canonical_root = fs::weakly_canonical(at, error);
    if (error)
        return false;
    for (const auto &part : fs::u8path(relative)) {
        if (budget)
            budget->metadata();
        at /= part;
        if (content_io::is_link(at))
            return false;
    }
    const auto canonical_file = fs::weakly_canonical(at, error);
    if (error)
        return false;
    auto root_part = canonical_root.begin();
    auto file_part = canonical_file.begin();
    for (; root_part != canonical_root.end(); ++root_part, ++file_part) {
        const bool outside_root = file_part == canonical_file.end() || *root_part != *file_part;
        if (outside_root)
            return false;
    }
    return true;
}

bool parse_hex16_identity(const std::string &key, std::uint64_t *out) {
    if (key.size() != 16 || key.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    try {
        *out = std::stoull(key, nullptr, 16);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

// Inspects an untyped (non-modular-hud-v1) UI binding's registry for its
// prepared-ui-v1 profile/kind metadata and, when requested for startup, its
// declared legacy HUD sprite paths. Never decodes pixels.
HudLegacyBinding inspect_legacy_ui_binding(const std::string &folder, const PackManifest &manifest,
                                           size_t binding_index, bool inspect_sprites,
                                           content_io::Budget *budget) {
    HudLegacyBinding result;
    result.binding_index = binding_index;
    result.ui_profile = "unknown";
    result.ui_kind = "unknown";
    if (binding_index >= manifest.visuals.size())
        return result;
    const auto registry_it = manifest.visuals[binding_index].files.find("registry");
    if (registry_it == manifest.visuals[binding_index].files.end())
        return result;
    const std::string &registry = registry_it->second;
    if (!pack_relative_path_valid(registry))
        return result;
    const fs::path root = fs::u8path(folder);
    const fs::path path = root / fs::u8path(registry);
    Json document;
    try {
        if (!refuse_links_under(root, registry, budget))
            return result;
        std::string text;
        std::string read_error;
        if (!content_io::read_text(path, kHudRegistryLimit, &text, &read_error, budget))
            return result;
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0)
            return result;
        bool duplicate_key = false;
        std::vector<std::set<std::string>> keys;
        document = Json::parse(text, [&](int depth, Json::parse_event_t event, Json &value) {
            if (depth > 64)
                throw std::runtime_error("depth");
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            if (event == Json::parse_event_t::key) {
                if (!keys.back().insert(value.get<std::string>()).second)
                    duplicate_key = true;
            }
            if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            return true;
        });
        if (duplicate_key || !document.is_object())
            return result;
    } catch (const content_io::Limit &) {
        throw;
    } catch (const std::exception &) {
        return result;
    }
    const bool version_is_two =
        document.contains("schema_version") && document["schema_version"].is_number_integer() &&
        document["schema_version"].get<std::int64_t>() == 2;
    const bool profile_is_legacy = document.contains("payload_profile") &&
                                   document["payload_profile"].is_string() &&
                                   document["payload_profile"].get<std::string>() == "prepared-ui-v1";
    if (!version_is_two || !profile_is_legacy)
        return result;
    result.ui_profile = "prepared-ui-v1";
    if (document.contains("kind") && document["kind"].is_string()) {
        const std::string kind = document["kind"].get<std::string>();
        if (kind == "hud" || kind == "menu")
            result.ui_kind = kind;
    }
    if (!inspect_sprites || result.ui_kind != "hud")
        return result;
    if (!document.contains("sprites") || !document["sprites"].is_object() ||
        document["sprites"].size() > 256)
        return result;
    for (auto it = document["sprites"].begin(); it != document["sprites"].end(); ++it) {
        std::uint64_t identity = 0;
        if (!parse_hex16_identity(it.key(), &identity) || !it.value().is_string())
            continue;
        const std::string image_path = it.value().get<std::string>();
        const fs::path relative_path = fs::u8path(image_path);
        // Contract 1 makes a file's `format` optional and old hash packs omit it (the pack
        // builder writes none), so only a declared format other than MW3H-v1 is refused here.
        // GpuHud's MW3H-v1 header check still rejects a bad file at decode.
        const auto format = manifest.file_formats.find(image_path);
        const bool format_acceptable =
            format == manifest.file_formats.end() || format->second == "MW3H-v1";
        const bool declared = pack_relative_path_valid(image_path) &&
                              relative_path.extension() == ".rgba" &&
                              relative_path.filename() != ".rgba" &&
                              manifest.file_bytes.count(image_path) != 0 && format_acceptable;
        if (!declared || !refuse_links_under(root, image_path, budget))
            continue;
        const fs::path full_path = fs::absolute(root / relative_path);
        std::error_code error;
        if (!fs::is_regular_file(full_path, error) || error)
            continue;
        std::string open_path;
        if (!content_io::utf8(full_path, &open_path))
            continue;
        result.sprites.push_back({identity, image_path, std::move(open_path)});
    }
    std::sort(result.sprites.begin(), result.sprites.end(),
              [](const HudLegacySprite &left, const HudLegacySprite &right) {
                  return left.identity < right.identity;
              });
    result.valid = !result.sprites.empty();
    return result;
}

std::vector<fs::path> bounded_subfolders(const fs::path &root, bool *complete) {
    *complete = true;
    std::vector<fs::path> folders;
    std::error_code error;
    const fs::path normalized_root = normalized_folder_entry(root);
    if (content_io::is_link(normalized_root)) {
        *complete = false;
        return folders;
    }
    size_t count = 0;
    for (fs::directory_iterator it(normalized_root, error), end; !error && it != end;
         it.increment(error)) {
        if (++count > content_io::kDirectoryLimit) {
            *complete = false;
            folders.clear();
            return folders;
        }
        if (content_io::is_link(it->path()) || it->is_directory(error))
            folders.push_back(it->path());
    }
    if (error) {
        *complete = false;
        folders.clear();
        return folders;
    }
    std::sort(folders.begin(), folders.end());
    return folders;
}

std::set<std::string> discover_player_mod_ids_lower(const std::string &write_dir) {
    std::set<std::string> ids;
    if (write_dir.empty())
        return ids;
    const fs::path mods_root = fs::u8path(write_dir) / "mods";
    std::error_code error;
    if (!fs::exists(mods_root, error) || error)
        return ids;
    bool complete = false;
    for (const auto &folder : bounded_subfolders(mods_root, &complete)) {
        std::string name;
        if (content_io::utf8(folder.filename(), &name))
            ids.insert(content_io::lower(name));
    }
    return ids;
}
} // namespace

std::vector<PackEligibilityResult>
resolve_pack_eligibility(const std::vector<PackEligibilityInput> &packs,
                         const std::set<std::string> &player_mod_ids_lower) {
    std::vector<PackEligibilityResult> results(packs.size());
    for (size_t i = 0; i < packs.size(); ++i) {
        results[i].usable = packs[i].usable;
        if (!results[i].usable)
            continue;
        if (!packs[i].id.empty() && player_mod_ids_lower.count(packs[i].id) != 0) {
            results[i].usable = false;
            results[i].problems.push_back(
                {"pack-id-clash", "error",
                 "The pack id is also a player mod folder; the player mod takes precedence.",
                 "pack.json", 0});
        }
    }
    const auto pack_is_on = [&](size_t index) {
        if (!results[index].usable)
            return false;
        return packs[index].has_gameplay ? packs[index].gameplay_on : packs[index].selected;
    };
    // Dependencies may themselves become unusable, so propagate until a fixpoint.
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0; i < packs.size(); ++i) {
            if (!results[i].usable)
                continue;
            for (const auto &need : packs[i].dependencies) {
                if (need.optional)
                    continue;
                size_t found = packs.size();
                for (size_t j = 0; j < packs.size(); ++j) {
                    if (!packs[j].id.empty() && packs[j].id == need.id) {
                        found = j;
                        break;
                    }
                }
                const bool missing_or_too_old =
                    found == packs.size() || !pack_is_on(found) ||
                    (!need.min_version.empty() &&
                     upgrades::update::compare_versions(packs[found].version, need.min_version) <
                         0);
                if (missing_or_too_old) {
                    results[i].usable = false;
                    results[i].problems.push_back(
                        {"pack-dependency-missing", "error",
                         "A required pack is absent, off, unusable or older than the required "
                         "version.",
                         "pack.json", 0});
                    changed = true;
                    break;
                }
            }
        }
    }
    return results;
}

std::string format_hud_startup_problem(const ContentProblem &problem) {
    std::string where = problem.file;
    if (problem.line > 0)
        where += ":" + std::to_string(problem.line);
    return problem.code + ": Pack visuals: " + problem.message +
           (where.empty() ? std::string() : " (" + where + ")");
}

HudStartupResult evaluate_hud_packs(const std::vector<HudInstalledPackRef> &installed_packs,
                                    const PackVisualsSelection &selection, bool library_complete,
                                    HudMode mode, const std::string &entry,
                                    const std::string &game_mode,
                                    const std::vector<std::string> &standalone_legacy_inputs,
                                    bool inspect_legacy_sprites, bool check_image_headers,
                                    std::uint64_t decoded_limit) {
    HudStartupResult result;
    result.has_context = library_complete && selection.present;
    result.mode = mode;
    result.entry = entry;
    result.game_mode = game_mode;
    result.standalone_legacy_inputs = standalone_legacy_inputs;
    result.decoded_limit = decoded_limit;

    std::map<std::string, const HudInstalledPackRef *> by_folder;
    for (const auto &pack : installed_packs) {
        if (!pack.installed_folder.empty())
            by_folder.emplace(pack.installed_folder, &pack);
    }

    std::vector<HudPack> resolver_packs;
    resolver_packs.reserve(installed_packs.size());
    result.packs.reserve(installed_packs.size());
    for (const auto &pack : installed_packs) {
        if (!pack.manifest)
            continue;
        const auto &manifest = *pack.manifest;
        HudPack resolver_pack;
        resolver_pack.manifest = manifest;
        resolver_pack.eligible = pack.eligible;
        resolver_pack.installed_folder = pack.installed_folder;

        HudPackRecords records;
        records.folder = pack.folder;
        records.installed_folder = pack.installed_folder;
        records.pack_id = manifest.id;
        records.eligible = manifest.usable() && pack.eligible;

        try {
            for (size_t i = 0; i < manifest.visuals.size(); ++i) {
                const auto &visual = manifest.visuals[i];
                if (visual.kind != "ui")
                    continue;
                if (is_named_hud_binding(visual)) {
                    records.ui_bindings.push_back({i, "modular-hud-v1", "hud"});
                    HudReadOptions read_options;
                    read_options.registry_limit = kHudRegistryLimit;
                    read_options.budget = pack.budget;
                    read_options.check_image_headers = check_image_headers;
                    auto registry = read_hud_registry(pack.folder, manifest, i, read_options);
                    resolver_pack.registries.push_back(registry);
                    records.named_registries.push_back(std::move(registry));
                } else if (visual.options.get("hud_profile") != nullptr) {
                    records.ui_bindings.push_back({i, "unknown", "unknown"});
                } else {
                    const bool want_sprites = inspect_legacy_sprites && records.eligible &&
                                              pack.context_eligible &&
                                              (!visual.needs_gameplay || pack.gameplay_mounted);
                    auto legacy = inspect_legacy_ui_binding(pack.folder, manifest, i, want_sprites,
                                                            pack.budget);
                    records.ui_bindings.push_back({i, legacy.ui_profile, legacy.ui_kind});
                    if (want_sprites && legacy.valid && legacy.ui_kind == "hud")
                        records.legacy_hud.push_back(std::move(legacy));
                }
            }
        } catch (const content_io::Limit &error) {
            records.limit_error = error.what();
            records.eligible = false;
            records.ui_bindings.clear();
            records.named_registries.clear();
            records.legacy_hud.clear();
            resolver_pack.eligible = false;
            resolver_pack.registries.clear();
        }
        resolver_packs.push_back(std::move(resolver_pack));
        result.packs.push_back(std::move(records));
    }

    // pack_order holds the usable listed packs (contract 3). Build it only after the registry
    // reads, so a pack rejected there for a read limit is not listed as selected.
    if (result.has_context) {
        std::set<std::string> usable_after_reads;
        for (const auto &records : result.packs)
            if (records.eligible)
                usable_after_reads.insert(records.installed_folder);
        std::set<std::string> seen_ids;
        for (const auto &listed_folder : selection.ids) {
            const auto found = by_folder.find(listed_folder);
            if (found == by_folder.end() || !found->second->manifest)
                continue;
            const auto &pack = *found->second;
            const auto &manifest = *pack.manifest;
            const bool admitted = manifest.usable() && pack.eligible && pack.context_eligible &&
                                  usable_after_reads.count(listed_folder) != 0;
            if (!admitted || manifest.id.empty())
                continue;
            if (seen_ids.insert(manifest.id).second && result.pack_order.size() < 512)
                result.pack_order.push_back(manifest.id);
        }
    }

    std::optional<HudContext> context;
    if (result.has_context) {
        HudContext hud_context;
        hud_context.mode = mode;
        hud_context.pack_order = result.pack_order;
        for (const auto &pack : installed_packs) {
            if (pack.manifest && pack.manifest->usable() && pack.eligible &&
                pack.gameplay_mounted && !pack.manifest->id.empty()) {
                hud_context.gameplay_mounted.insert(pack.manifest->id);
            }
        }
        context = std::move(hud_context);
    }

    result.resolution = resolve_hud_records(resolver_packs, context, {}, decoded_limit);
    for (const auto &item : result.resolution.problems)
        result.log_lines.push_back(format_hud_startup_problem(item.problem));
    return result;
}

HudStartupResult prepare_hud_startup(const HudStartupInput &input) {
    HudStartupResult empty;
    empty.mode = input.mode;
    empty.entry = input.entry;
    empty.game_mode = input.game_mode;
    empty.standalone_legacy_inputs = input.standalone_legacy_inputs;
    empty.decoded_limit = input.decoded_limit;
    if (input.pack_library.empty() || !input.selection.present)
        return empty;

    bool library_complete = false;
    const auto folders = bounded_subfolders(fs::u8path(input.pack_library), &library_complete);
    if (!library_complete) {
        empty.log_lines.push_back(
            "mod-unreadable: Pack visuals: the pack library cannot be inspected; no pack visuals "
            "selected");
        return empty;
    }

    struct LoadedPack {
        std::string folder;
        std::string installed_folder;
        PackManifest manifest;
        // Set when the gameplay mod.txt would not load; the pack is then left out.
        PackGameplayFault gameplay_fault;
        bool gameplay_mounted = false;
    };
    std::vector<LoadedPack> loaded;
    loaded.reserve(folders.size());
    for (const auto &folder : folders) {
        LoadedPack item;
        item.installed_folder = content_io::utf8(folder.filename());
        std::string location;
        const bool representable = content_io::utf8(folder, &location);
        item.folder = location;
        if (!representable) {
            item.manifest.problems.push_back(
                {"path-unsafe", "error", "A pack path cannot be represented as UTF-8.",
                 "pack.json", 0});
        } else {
            try {
                PackManifestReadOptions options;
                options.verify_payload_hashes = false;
                item.manifest = read_pack_manifest(location, options);
            } catch (const std::exception &) {
                item.manifest.problems.push_back(
                    {"manifest-invalid", "error", "A pack manifest could not be read safely.",
                     "pack.json", 0});
            }
        }
        // Recognized legacy schema 1/2 assets are outside schema 3 HUD selection.
        if (!item.manifest.installed && item.manifest.problems.empty())
            continue;
        // The content report reads the same mod.txt with the same reader
        // (read_report_mod), so a pack whose gameplay payload would not load is left out
        // of both the report's pack_order and this launch selection (contract 3).
        if (item.manifest.usable()) {
            try {
                item.gameplay_fault = pack_gameplay_fault(folder, item.manifest.gameplay_root);
            } catch (const std::exception &) {
                // As for the manifest read above: an unexpected fault leaves this pack
                // out and names it, and never stops the selection of the others.
                item.gameplay_fault = {"mod-unreadable",
                                       "The gameplay payload could not be inspected safely."};
            }
        }
        if (item.manifest.usable() && item.gameplay_fault.code.empty() &&
            !item.manifest.gameplay_root.empty()) {
            const fs::path gameplay = folder / fs::u8path(item.manifest.gameplay_root);
            item.gameplay_mounted = std::any_of(
                input.mounted_mod_roots.begin(), input.mounted_mod_roots.end(),
                [&](const std::string &root) {
                    std::error_code error;
                    return fs::equivalent(fs::u8path(root), gameplay, error) && !error;
                });
        }
        loaded.push_back(std::move(item));
    }

    const std::set<std::string> listed(input.selection.ids.begin(), input.selection.ids.end());
    std::vector<PackEligibilityInput> eligibility_inputs;
    eligibility_inputs.reserve(loaded.size());
    for (const auto &item : loaded) {
        PackEligibilityInput entry;
        entry.id = item.manifest.id;
        entry.version = item.manifest.version;
        entry.usable = item.manifest.usable() && item.gameplay_fault.code.empty();
        entry.has_gameplay = !item.manifest.gameplay_root.empty();
        entry.selected = listed.count(item.installed_folder) != 0;
        entry.gameplay_on = item.gameplay_mounted;
        entry.dependencies = item.manifest.dependencies;
        eligibility_inputs.push_back(std::move(entry));
    }
    const auto player_mods = discover_player_mod_ids_lower(input.write_dir);
    const auto eligibility = resolve_pack_eligibility(eligibility_inputs, player_mods);

    std::vector<HudInstalledPackRef> refs;
    refs.reserve(loaded.size());
    std::vector<std::string> eligibility_logs;
    for (const auto &item : loaded)
        // Name a listed pack this rule leaves out; an unlisted one draws nothing anyway.
        if (!item.gameplay_fault.code.empty() && listed.count(item.installed_folder))
            eligibility_logs.push_back(format_hud_startup_problem(
                {item.gameplay_fault.code, "error",
                 item.manifest.id + " skipped; its gameplay payload would not load: " +
                     item.gameplay_fault.message,
                 item.manifest.gameplay_root + "/mod.txt", 0}));
    for (size_t i = 0; i < loaded.size(); ++i) {
        HudInstalledPackRef ref;
        ref.folder = loaded[i].folder;
        ref.installed_folder = loaded[i].installed_folder;
        ref.manifest = &loaded[i].manifest;
        ref.eligible = eligibility[i].usable;
        ref.gameplay_mounted = loaded[i].gameplay_mounted;
        refs.push_back(std::move(ref));
        for (const auto &problem : eligibility[i].problems)
            eligibility_logs.push_back(format_hud_startup_problem(problem));
    }

    const bool core_critical = input.mode == HudMode::core_critical;
    auto result = evaluate_hud_packs(refs, input.selection, true, input.mode, input.entry,
                                     input.game_mode, input.standalone_legacy_inputs,
                                     /*inspect_legacy_sprites=*/core_critical,
                                     /*check_image_headers=*/core_critical, input.decoded_limit);
    result.log_lines.insert(result.log_lines.begin(), eligibility_logs.begin(),
                            eligibility_logs.end());
    return result;
}

} // namespace mech3
