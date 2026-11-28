#include "upgrades/mods/content_report.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

#include <nlohmann-json/json.hpp>

#include "gamez/zutil/zutl_path.h"
#include "mech3/mech_names.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/found_worlds.h"
#include "upgrades/mods/mod_needs.h"
#include "upgrades/mods/pack_manifest.h"
#include "upgrades/update/update.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

// Mod text has no schema length limits. Keep its report representable even when
// a player authored a very long name; cut only at a UTF-8 character boundary.
std::string bounded(std::string text, size_t characters) {
    size_t count = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80 && count++ == characters) {
            text.resize(i);
            break;
        }
    }
    return Json::parse(Json(text).dump(-1, ' ', false, Json::error_handler_t::replace))
        .get<std::string>();
}

std::string safe_message(const std::string &message) {
    // Existing mod warnings may quote arbitrary authored text, including another
    // machine's paths. Do not just strip this invocation's three folder prefixes.
    if (message.find('/') != std::string::npos || message.find('\\') != std::string::npos ||
        message.find(':') != std::string::npos)
        return "A mod entry could not be used; check its names, files and requirements.";
    return bounded(message.empty() ? "A mod entry could not be used." : message, 400);
}

Json issue(const std::string &code, const std::string &severity, const std::string &message,
           const std::string &file = "") {
    Json value = {{"code", code}, {"severity", severity}, {"message", safe_message(message)}};
    if (!file.empty())
        value["file"] = file;
    return value;
}

struct Source {
    Json value;
    PackManifest pack;
    std::optional<ModInfo> mod;
    std::set<std::string> models, worlds, missions;
};

Json source_value(const std::string &id, const std::string &origin, const std::string &location) {
    return {{"id", bounded(id, 128)},
            {"name", ""},
            {"version", ""},
            {"origin", origin},
            {"location", location},
            {"used", true},
            {"counts_for_multiplayer", false},
            {"adds", Json::object()},
            {"ticked_for", Json::array()},
            {"problems", Json::array()}};
}

void add_item(Source &source, const char *category, const std::string &name,
              const std::string &title, bool used = true) {
    auto &items = source.value["adds"][category];
    if (items.is_null())
        items = Json::array();
    Json item = {{"name", bounded(name.empty() ? "invalid-entry" : name, 80)}, {"used", used}};
    if (!title.empty())
        item["title"] = bounded(title, 80);
    items.push_back(std::move(item));
}

void mod_problem(Source &source, const char *code, const std::string &message, bool error = false) {
    source.value["problems"].push_back(
        issue(code, error ? "error" : "warning", message, "mod.txt"));
}

bool on(const Source &source) {
    if (!source.value["used"].get<bool>())
        return false;
    return source.value["origin"] == "pack" && source.pack.gameplay_root.empty()
               ? true
               : !source.value["ticked_for"].empty();
}

void inventory_mod(Source &source, const std::vector<std::string> &roots) {
    const ModInfo &mod = *source.mod;
    if (!mod.error.empty()) {
        source.value["used"] = false;
        mod_problem(source, "mod-invalid", mod.error, true);
        return;
    }
    std::set<std::string> names;
    for (const auto &text : mod.mechs) {
        ModMech row;
        std::string why;
        bool used = mech_row_parse(text, &row, &why);
        if (used && (mech_index(row.name.c_str()) >= 0 || !names.insert(row.name).second)) {
            used = false;
            why = "There is already a mech with this name.";
        }
        // Inventory declarations without opening definition or model archives.
        // Install checks payload integrity; asset availability is checked at load.
        add_item(source, "mechs", row.name.empty() ? text.substr(0, text.find(' ')) : row.name,
                 row.title, used);
        if (used)
            source.models.insert(row.model);
        else
            mod_problem(source, "mod-mech-invalid", why, true);
    }
    names.clear();
    for (const auto &text : mod.weapons) {
        ModWeapon row;
        std::string why;
        bool used = weapon_row_parse(text, &row, &why);
        if (used && (weapon_row_taken(row.name) || !names.insert(row.name).second)) {
            used = false;
            why = "There is already a weapon with this name.";
        }
        add_item(source, "weapons", row.name.empty() ? text.substr(0, text.find(' ')) : row.name,
                 row.title, used);
        if (!used)
            mod_problem(source, "mod-weapon-invalid", why, true);
    }
    for (const auto &world : mod.worlds) {
        const bool used = world_name_ok(world) && !game_world_name(world) &&
                          mod_content_world_available(mod.path, world);
        if (used)
            source.worlds.insert(world);
        else
            mod_problem(source, "mod-world-invalid",
                        "A world row has an invalid name or no usable world file.", true);
        add_item(source, "maps", world, "", used);
        source.value["adds"]["maps"].back()["kind"] = "world";
    }
    for (const auto &[world, title] : mod.ia_worlds) {
        const bool used = game_world_name(world) || source.worlds.count(world);
        add_item(source, "maps", world, title.empty() ? world : title, used);
        source.value["adds"]["maps"].back()["kind"] = "instant-action";
        if (!used)
            mod_problem(source, "mod-map-invalid",
                        "An Instant Action row names an unavailable world.", true);
    }
    // Use the entry builder itself: its id is the tick folder, while its name is
    // the displayed title. It also supplies unticked whole-mod and broken entries.
    const auto entries = campaign_entries_for_mod(mod);
    for (const auto &entry : entries) {
        add_item(source, "campaigns", entry.id, entry.name, entry.error.empty());
        if (!entry.error.empty())
            mod_problem(source, "mod-campaign-invalid", entry.error, true);
    }
    names.clear();
    for (size_t campaign_index = 0; campaign_index < mod.campaigns.size(); ++campaign_index) {
        const auto &file = mod.campaigns[campaign_index];
        ModCampaign campaign;
        bool used = campaign_load(mod.path, mod.folder, file, &campaign);
        if (used && !names.insert(campaign.id).second) {
            used = false;
            campaign.error = "There is already a campaign with this id.";
        }
        if (used && campaign_missing_world(campaign, [&](const std::string &world) {
                return std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                    return world_name_ok(world) && mod_content_world_available(root, world);
                });
            })) {
            used = false;
            campaign.error =
                "A campaign mission names a world no enabled source or the game provides.";
        }
        if (!used) {
            mod_problem(source, "mod-campaign-invalid", campaign.error, true);
            // The runtime builder returns one entry per campaign= row in that
            // same order; retain its id even when loading this file failed.
            if (campaign_index < entries.size())
                source.value["adds"]["campaigns"][campaign_index]["used"] = false;
        }
        for (const auto &mission : campaign.missions) {
            // Mission names are world/number from campaign rows, not entry ids.
            // Several campaign entries can refer to the same mission; the source
            // inventory deduplicates matching items rather than prefixing an entry.
            const std::string name = mission.world + "/" + std::to_string(mission.number);
            add_item(source, "missions", name, "", used);
            if (used)
                source.missions.insert(name);
        }
    }
}

void sort_unique(Json &values) {
    std::sort(values.begin(), values.end(),
              [](const Json &a, const Json &b) { return a.dump() < b.dump(); });
    values.erase(std::unique(values.begin(), values.end()), values.end());
}

} // namespace

std::string content_report(const std::string &install, const std::string &write_dir,
                           const std::string &library, const std::string &runtime_version) {
    if (install.empty() || write_dir.empty() || library.empty())
        throw std::runtime_error(
            "--content-report requires --install, --write-dir and --pack-library folders");
    std::error_code ec;
    if (!fs::is_directory(fs::u8path(install), ec) || ec)
        throw std::runtime_error("the content report install folder is missing or unreadable");
    std::vector<fs::path> folders;
    for (fs::directory_iterator it(fs::u8path(library), ec), end; !ec && it != end;
         it.increment(ec))
        if (it->is_directory(ec))
            folders.push_back(it->path());
    if (ec)
        throw std::runtime_error("the content report pack library is missing or unreadable");
    std::sort(folders.begin(), folders.end());
    // Discovery and campaign entries use this setting, but a report must leave the
    // caller's state intact (including when a filesystem read throws).
    struct Restore {
        std::string library = mods_pack_library();
        std::string version = mods_program_version();
        ~Restore() {
            mods_pack_library() = library;
            mods_program_version() = version;
        }
    } restore;
    mods_pack_library() = library;
    mods_program_version() = runtime_version;
    std::vector<std::string> discovery_log;
    const auto mods = mods_found(write_dir, &discovery_log);
    std::vector<Source> sources;
    for (const auto &folder : folders) {
        Source source;
        // The launcher verifies hashes before installation. Rehashing gigabytes
        // every time its packs screen opens would turn this inventory into an audit.
        PackManifestReadOptions manifest_options;
        manifest_options.verify_payload_hashes = false;
        source.pack = read_pack_manifest(folder.generic_string(), manifest_options);
        source.value =
            source_value(source.pack.id.empty() ? folder.filename().string() : source.pack.id,
                         "pack", folder.generic_string());
        source.value["name"] = source.pack.name;
        source.value["version"] = source.pack.version;
        source.value["used"] = source.pack.usable();
        source.value["counts_for_multiplayer"] = !source.pack.gameplay_root.empty();
        for (const auto &problem : source.pack.problems)
            source.value["problems"].push_back(
                issue(problem.code, problem.severity, problem.message, problem.file));
        for (const auto &mod : mods) {
            if (mod.from_pack && mod.folder == source.pack.id &&
                fs::path(mod.path) == folder / fs::path(source.pack.gameplay_root))
                source.mod = mod;
            if (!mod.from_pack) {
                std::string lower_id = mod.folder;
                std::transform(lower_id.begin(), lower_id.end(), lower_id.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower_id == source.pack.id) {
                    source.value["used"] = false;
                    source.value["problems"].push_back(issue(
                        "pack-id-clash", "error",
                        "The pack id is also a player mod folder; the player mod takes precedence.",
                        "pack.json"));
                }
            }
        }
        // Even a clashing pack still deserves an inventory. Use the same bounded
        // text reader and mod parser as discovery, never another gameplay parser.
        if (!source.mod && source.pack.usable() && !source.pack.gameplay_root.empty()) {
            ModInfo mod;
            mod.folder = source.pack.id;
            mod.path = (folder / source.pack.gameplay_root).generic_string();
            mod.from_pack = true;
            std::string text;
            if (mod_read_pack_text((fs::path(mod.path) / "mod.txt").generic_string(), &text,
                                   &mod.error))
                mod_parse(text, &mod);
            source.mod = std::move(mod);
        }
        if (source.mod && !source.mod->error.empty())
            source.value["used"] = false;
        sources.push_back(std::move(source));
    }
    for (const auto &mod : mods) {
        if (mod.from_pack)
            continue;
        Source source;
        source.value = source_value(mod.folder, "player-mod", mod.path);
        source.value["name"] = bounded(mod.name, 80);
        source.value["version"] = bounded(mod.version, 40);
        source.mod = mod;
        if (!mod.error.empty())
            source.value["used"] = false;
        // Match the lobby's own gameplay classification, including data-only mods.
        bool gameplay = !mod.mechs.empty() || !mod.weapons.empty();
        for (fs::recursive_directory_iterator it(mod.path, ec), end; !ec && it != end;
             it.increment(ec))
            if (it->is_regular_file(ec) &&
                mod_file_is_gameplay(it->path().lexically_relative(mod.path).generic_string()))
                gameplay = true;
        if (ec) {
            mod_problem(source, "mod-unreadable",
                        "The player mod folder cannot be read completely.", true);
            source.value["used"] = false;
            ec.clear();
        }
        source.value["counts_for_multiplayer"] = gameplay;
        sources.push_back(std::move(source));
    }
    Json global_problems = Json::array();
    const fs::path player_mods = fs::u8path(write_dir) / "mods";
    if (fs::exists(player_mods, ec)) {
        for (fs::directory_iterator it(player_mods, ec), end; !ec && it != end; it.increment(ec)) {
        }
        if (ec)
            global_problems.push_back(issue("mod-unreadable", "error",
                                            "The player mods folder cannot be read completely."));
    }
    ec.clear();
    const auto entries = campaign_entries(write_dir);
    std::set<std::string> enabled;
    for (const auto &entry : entries) {
        const fs::path tick_path = fs::u8path(entry_dir(write_dir, entry.id)) / kEntryTicksFile;
        if (fs::exists(tick_path, ec)) {
            std::ifstream ticks(tick_path, std::ios::binary);
            if (!ticks || !fs::is_regular_file(tick_path, ec))
                global_problems.push_back(
                    issue("mod-ticks-unreadable", "error", "An entry tick file cannot be read."));
        }
        ec.clear();
        for (const auto &tick : entry_ticks(write_dir, entry.id)) {
            enabled.insert(tick);
            for (auto &source : sources)
                if (source.value["id"] == tick &&
                    (source.mod || !source.pack.gameplay_root.empty()))
                    source.value["ticked_for"].push_back(bounded(entry.id, 80));
        }
    }
    // Dependencies may themselves become unusable, so propagate that fact until
    // no source changes. This also makes the answer independent of folder order.
    bool changed = true;
    while (changed) {
        changed = false;
        for (auto &source : sources) {
            if (!source.value["used"].get<bool>())
                continue;
            for (const auto &need : source.pack.dependencies) {
                if (need.optional)
                    continue;
                const auto found =
                    std::find_if(sources.begin(), sources.end(), [&](const Source &other) {
                        return other.value["origin"] == "pack" && other.pack.id == need.id;
                    });
                if (found == sources.end() || !on(*found) ||
                    (!need.min_version.empty() && upgrades::update::compare_versions(
                                                      found->pack.version, need.min_version) < 0)) {
                    source.value["used"] = false;
                    source.value["problems"].push_back(
                        issue("pack-dependency-missing", "error",
                              "A required pack is absent, off, unusable or older than the required "
                              "version.",
                              "pack.json"));
                    changed = true;
                    break;
                }
            }
        }
    }
    std::vector<std::string> roots;
    for (const auto &source : sources)
        if (source.mod && on(source))
            roots.push_back(source.mod->path);
    roots.push_back(install);
    for (auto &source : sources) {
        if (!source.mod)
            continue;
        auto own_roots = roots;
        if (!on(source))
            own_roots.insert(own_roots.begin(), source.mod->path);
        inventory_mod(source, own_roots);
        for (const auto &warning :
             mod_needs_warnings(*source.mod, mods, {enabled.begin(), enabled.end()}))
            mod_problem(source, "mod-needs-warning", warning);
    }
    std::set<std::string> models, worlds, missions;
    for (int i = 0; i < kBuiltinMechs; ++i)
        models.insert(mech_model_name(i));
    // The stock roster comes from the runtime, never a second list in the report.
    for (const auto &source : sources) {
        if (!on(source))
            continue;
        models.insert(source.models.begin(), source.models.end());
        worlds.insert(source.worlds.begin(), source.worlds.end());
        missions.insert(source.missions.begin(), source.missions.end());
    }
    for (auto &source : sources) {
        for (const auto &visual : source.pack.visuals) {
            const size_t colon = visual.target.find(':');
            const std::string kind = visual.target.substr(0, colon);
            const std::string target =
                colon == std::string::npos ? "" : visual.target.substr(colon + 1);
            bool known = kind == "game" && target == "mw3";
            if (kind == "mech-model")
                known = models.count(target);
            if (source.pack.usable() && kind == "world")
                known = worlds.count(target) ||
                        std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                            return mod_content_world_available(root, target);
                        });
            if (source.pack.usable() && kind == "mission") {
                const size_t slash = target.find('/');
                if (slash != std::string::npos) {
                    const std::string world = target.substr(0, slash),
                                      number = target.substr(slash + 1);
                    const std::string file = "zbd/" + world + "/readerm" + number + ".zbd";
                    known =
                        missions.count(target) ||
                        std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                            return fs::is_regular_file(fs::u8path(zutl::any_case(root, file)), ec);
                        });
                }
            }
            bool used = source.value["used"].get<bool>() && known;
            if (visual.needs_gameplay && source.value["ticked_for"].empty())
                used = false;
            const std::string name =
                visual.kind == "skin"
                    ? visual.name
                    : visual.target + "/" + visual.kind +
                          (visual.kind == "model" ? "/" + std::to_string(visual.lod) : "");
            const char *category = visual.kind == "skin" ? "skins" : "visuals";
            add_item(source, category, name, "", used);
            auto &item = source.value["adds"][category].back();
            item["target"] = bounded(visual.target, 80);
            item["kind"] = bounded(visual.kind, 40);
            if (source.value["used"].get<bool>() && !known)
                source.value["problems"].push_back(issue(
                    "visual-target-unknown", "error",
                    "No enabled content or the game provides this visual target.", "pack.json"));
        }
        sort_unique(source.value["ticked_for"]);
        sort_unique(source.value["problems"]);
        for (auto &items : source.value["adds"]) {
            std::sort(items.begin(), items.end(), [](const Json &a, const Json &b) {
                if (a["name"] != b["name"])
                    return a["name"] < b["name"];
                return a.dump() < b.dump();
            });
            items.erase(std::unique(items.begin(), items.end()), items.end());
            if (!source.value["used"].get<bool>())
                for (auto &item : items)
                    item["used"] = false;
        }
    }
    std::sort(sources.begin(), sources.end(), [](const Source &a, const Source &b) {
        return std::make_pair(a.value["origin"], a.value["id"]) <
               std::make_pair(b.value["origin"], b.value["id"]);
    });
    Json document = {
        {"report_version", "1.0"},
        {"game_id", "mw3"},
        {"runtime_version", bounded(runtime_version.empty() ? "unknown" : runtime_version, 40)},
        {"sources", Json::array()},
        {"problems", global_problems}};
    for (const auto &source : sources)
        document["sources"].push_back(source.value);
    return document.dump(2, ' ', true, Json::error_handler_t::replace) + "\n";
}

int content_report_command(int argc, char **argv, const std::string &runtime_version) {
    bool requested = false;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--content-report")
            requested = true;
    if (!requested)
        return -1;
    try {
        std::map<std::string, std::string> folders;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--content-report")
                continue;
            if (argument != "--install" && argument != "--write-dir" &&
                argument != "--pack-library")
                throw std::runtime_error(
                    "--content-report accepts only --install, --write-dir and --pack-library");
            if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0 ||
                folders.count(argument))
                throw std::runtime_error(
                    "each content report folder argument needs one value and may appear only once");
            folders[argument] = argv[++i];
        }
        const std::string document = content_report(folders["--install"], folders["--write-dir"],
                                                    folders["--pack-library"], runtime_version);
        if (std::fwrite(document.data(), 1, document.size(), stdout) != document.size() ||
            std::fflush(stdout))
            return 1;
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "mw3: content report: %s\n", safe_message(error.what()).c_str());
        return 2;
    }
}
} // namespace mech3
