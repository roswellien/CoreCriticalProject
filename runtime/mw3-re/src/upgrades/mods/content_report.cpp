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
#include "upgrades/mods/content_io.h"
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
    std::vector<CampaignEntry> entries;
    bool owns_entry = false;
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

std::vector<fs::path> report_folders(const fs::path &root, bool required, Json &problems) {
    std::vector<fs::path> folders;
    std::error_code error;
    if (!required && !fs::exists(root, error) && !error)
        return folders;
    if (content_io::is_link(root)) {
        problems.push_back(issue("mod-unreadable", "error", "A content directory is a link."));
        return folders;
    }
    size_t count = 0;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        if (++count > content_io::kDirectoryLimit) {
            problems.push_back(
                issue("mod-unreadable", "error", "A content directory exceeds 65536 entries."));
            break;
        }
        if (content_io::is_link(it->path()) || it->is_directory(error))
            folders.push_back(it->path());
    }
    if (error) {
        if (required)
            throw std::runtime_error("the content report pack library is missing or unreadable");
        problems.push_back(issue("mod-unreadable", "error", "A content directory cannot be read."));
    }
    std::sort(folders.begin(), folders.end());
    return folders;
}

void read_report_mod(Source &source, const fs::path &folder, bool from_pack) {
    ModInfo mod;
    mod.folder = from_pack ? source.pack.id : content_io::utf8(folder.filename());
    mod.from_pack = from_pack;
    if (content_io::is_link(folder)) {
        mod.error = "The mod folder is a link or junction.";
        mod_problem(source, "mod-unreadable", mod.error, true);
    } else if (!content_io::utf8(folder, &mod.path) ||
               !content_io::runtime_path_supported(folder)) {
        mod.error = "The runtime cannot represent this content path.";
        mod_problem(source, "mod-path-unrepresentable", mod.error, true);
    } else {
        std::string text;
        if (!content_io::read_text(folder / "mod.txt", content_io::kTextLimit, &text, &mod.error))
            mod_problem(source, "mod-text-unreadable", mod.error, true);
        else {
            // Match discovery: only pack mod.txt has a BOM-aware reader. Tick
            // and campaign parsing must receive the same bytes as normal startup.
            if (from_pack && text.compare(0, 3, "\xef\xbb\xbf") == 0)
                text.erase(0, 3);
            mod_parse(text, &mod);
        }
    }
    if (!mod.error.empty())
        source.value["used"] = false;
    source.mod = std::move(mod);
}

void inspect_player_files(Source &source, const fs::path &folder) {
    size_t count = 0;
    std::error_code error;
    const auto fail = [&](const char *code, const char *message) {
        source.value["used"] = false;
        mod_problem(source, code, message, true);
        if (source.mod)
            source.mod->error = message;
    };
    if (content_io::is_link(folder)) {
        fail("mod-unreadable", "The player mod folder is a link.");
        return;
    }
    for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end;
         it.increment(error)) {
        if (++count > content_io::kDirectoryLimit) {
            fail("mod-unreadable", "The player mod exceeds the 65536 directory entry limit.");
            return;
        }
        if (content_io::is_link(it->path())) {
            it.disable_recursion_pending();
            fail("mod-unreadable", "The player mod contains a link or junction.");
            return;
        }
        std::string relative;
        if (!content_io::utf8(it->path().lexically_relative(folder), &relative) ||
            !content_io::runtime_path_supported(it->path())) {
            fail("mod-path-unrepresentable", "The runtime cannot represent a player mod filename.");
            return;
        }
        if (it->is_regular_file(error) && mod_file_is_gameplay(relative))
            source.value["counts_for_multiplayer"] = true;
    }
    if (error)
        fail("mod-unreadable", "The player mod cannot be read completely.");
}

bool report_world_available(const std::string &root, const std::string &world) {
    for (const char *suffix : {"/gamez.zbd", "/gamez/metadata.json", "/gamez.zip"})
        if (content_io::metadata_file(fs::u8path(root), "zbd/" + world + suffix))
            return true;
    return false;
}

bool on(const Source &source) {
    if (!source.value["used"].get<bool>())
        return false;
    return source.value["origin"] == "pack" && source.pack.gameplay_root.empty()
               ? true
               : source.owns_entry || !source.value["ticked_for"].empty();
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
                          report_world_available(mod.path, world);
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
    const auto &entries = source.entries;
    for (const auto &entry : entries) {
        add_item(source, "campaigns", entry.id, entry.name, entry.error.empty());
        if (!entry.error.empty())
            mod_problem(source, "mod-campaign-invalid", entry.error, true);
    }
    names.clear();
    for (size_t campaign_index = 0; campaign_index < mod.campaigns.size(); ++campaign_index) {
        const auto &file = mod.campaigns[campaign_index];
        ModCampaign campaign;
        bool used = false;
        try {
            used = campaign_load(mod.path, mod.folder, file, &campaign, content_io::kTextLimit);
        } catch (const std::system_error &) {
            campaign.error = "A campaign path cannot be represented by the runtime.";
        }
        if (used && !names.insert(campaign.id).second) {
            used = false;
            campaign.error = "There is already a campaign with this id.";
        }
        if (used && campaign_missing_world(campaign, [&](const std::string &world) {
                return std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                    return world_name_ok(world) && report_world_available(root, world);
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
    Json global_problems = Json::array();
    const auto folders = report_folders(fs::u8path(library), true, global_problems);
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
    std::vector<Source> sources;
    // Discovery here uses native paths and bounded text. The actual mod grammar
    // remains mod_parse's; legacy mods_found is unchanged for ordinary startup.
    for (const auto &folder :
         report_folders(fs::u8path(write_dir) / "mods", false, global_problems)) {
        Source source;
        source.value = source_value(content_io::utf8(folder.filename()), "player-mod",
                                    content_io::utf8(folder));
        read_report_mod(source, folder, false);
        inspect_player_files(source, folder);
        source.value["name"] = bounded(source.mod->name, 80);
        source.value["version"] = bounded(source.mod->version, 40);
        if (!source.mod->mechs.empty() || !source.mod->weapons.empty())
            source.value["counts_for_multiplayer"] = true;
        sources.push_back(std::move(source));
    }
    for (const auto &folder : folders) {
        Source source;
        std::string location;
        const bool representable = content_io::utf8(folder, &location);
        source.value = source_value(content_io::utf8(folder.filename()), "pack", location);
        try {
            if (!representable) {
                source.pack.problems.push_back({"path-unsafe", "error",
                                                "A pack path cannot be represented as UTF-8.",
                                                "pack.json"});
            } else {
                // Hashes are verified at install; this frequent inventory only
                // checks metadata, even for multi-gigabyte prepared payloads.
                PackManifestReadOptions options;
                options.verify_payload_hashes = false;
                source.pack = read_pack_manifest(location, options);
            }
        } catch (const std::system_error &) {
            source.pack.problems.push_back({"path-unsafe", "error",
                                            "A pack path cannot be represented by the runtime.",
                                            "pack.json"});
        }
        if (!source.pack.id.empty())
            source.value["id"] = source.pack.id;
        source.value["name"] = source.pack.name;
        source.value["version"] = source.pack.version;
        source.value["used"] = source.pack.usable();
        source.value["counts_for_multiplayer"] = !source.pack.gameplay_root.empty();
        for (const auto &problem : source.pack.problems)
            source.value["problems"].push_back(
                issue(problem.code, problem.severity, problem.message, problem.file));
        if (source.pack.usable() && !source.pack.gameplay_root.empty())
            read_report_mod(source, folder / fs::u8path(source.pack.gameplay_root), true);
        for (const auto &player : sources) {
            if (player.value["origin"] != "player-mod")
                continue;
            if (content_io::lower(player.value["id"].get<std::string>()) == source.pack.id) {
                source.value["used"] = false;
                source.value["problems"].push_back(issue(
                    "pack-id-clash", "error",
                    "The pack id is also a player mod folder; the player mod takes precedence.",
                    "pack.json"));
                break;
            }
        }
        sources.push_back(std::move(source));
    }
    std::vector<ModInfo> mods;
    std::set<std::string> entry_ids = {"mw3", "ia", "mp"};
    for (auto &source : sources) {
        if (!source.mod)
            continue;
        mods.push_back(*source.mod);
        try {
            source.entries = campaign_entries_for_mod(*source.mod, content_io::kTextLimit);
            for (const auto &entry : source.entries) {
                entry_ids.insert(entry.id);
                if (entry.error.empty())
                    source.owns_entry = true;
            }
        } catch (const std::exception &) {
            source.value["used"] = false;
            source.mod->error = "The runtime cannot represent a campaign path.";
            mod_problem(source, "mod-path-unrepresentable", source.mod->error, true);
        }
    }
    // Marked orphan/copy entry folders still contribute literal ticks. Their
    // ids come from the folder, without opening the marker or following links.
    for (const auto &folder :
         report_folders(fs::u8path(write_dir) / kEntriesFolder, false, global_problems)) {
        std::string id;
        if (!content_io::utf8(folder.filename(), &id) || content_io::is_link(folder)) {
            global_problems.push_back(issue("mod-path-unrepresentable", "error",
                                            "An entry folder is linked or cannot be represented."));
            continue;
        }
        if (fs::is_regular_file(folder / kCampaignMarker, ec) &&
            !content_io::is_link(folder / kCampaignMarker))
            entry_ids.insert(id);
    }
    std::set<std::string> enabled;
    for (const auto &id : entry_ids) {
        const fs::path entry_folder = fs::u8path(write_dir) / kEntriesFolder / fs::u8path(id);
        const fs::path tick_path = entry_folder / kEntryTicksFile;
        std::string text, why;
        ec.clear();
        const bool linked = content_io::is_link(fs::u8path(write_dir) / kEntriesFolder) ||
                            content_io::is_link(entry_folder);
        if (!linked && !fs::exists(tick_path, ec) && !ec)
            continue;
        if (linked || !content_io::read_text(tick_path, content_io::kTextLimit, &text, &why)) {
            bool owned = false;
            for (auto &source : sources) {
                if (!find_entry(source.entries, id))
                    continue;
                owned = true;
                source.value["used"] = false;
                source.value["problems"].push_back(
                    issue("mod-ticks-unreadable", "error",
                          "An owned entry tick file is linked, unreadable or exceeds one MiB.",
                          "mods.txt"));
            }
            if (!owned)
                global_problems.push_back(
                    issue("mod-ticks-unreadable", "error",
                          "An entry tick file is linked, unreadable or exceeds one MiB."));
            continue;
        }
        for (const auto &tick : entry_ticks_parse(text)) {
            enabled.insert(tick);
            for (auto &source : sources)
                if (source.value["id"] == tick &&
                    (source.mod || !source.pack.gameplay_root.empty()))
                    source.value["ticked_for"].push_back(bounded(id, 80));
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
        try {
            inventory_mod(source, own_roots);
        } catch (const std::system_error &) {
            source.value["used"] = false;
            mod_problem(source, "mod-path-unrepresentable",
                        "The runtime cannot represent a content path.", true);
        } catch (const std::runtime_error &) {
            source.value["used"] = false;
            mod_problem(source, "mod-unreadable",
                        "A content lookup is linked, unreadable or exceeds its directory limit.",
                        true);
        }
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
            try {
                if (kind == "mech-model")
                    known = models.count(target);
                if (source.pack.usable() && kind == "world")
                    known = worlds.count(target) ||
                            std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                                return report_world_available(root, target);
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
                                return content_io::metadata_file(fs::u8path(root), file);
                            });
                    }
                }
            } catch (const std::exception &) {
                source.value["used"] = false;
                mod_problem(source, "mod-unreadable",
                            "A visual target lookup is unreadable or exceeds its directory limit.",
                            true);
            }
            bool used = source.value["used"].get<bool>() && known;
            if (visual.needs_gameplay && !on(source))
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
