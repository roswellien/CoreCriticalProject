#include "upgrades/mods/content_report.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <tuple>

#include <nlohmann-json/json.hpp>

#include "gamez/zutil/zutl_path.h"
#include "mech3/mech_names.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods.h"
#include "mech3/mission.h"
#include "upgrades/hud/hud_startup.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/content_io.h"
#include "upgrades/mods/found_worlds.h"
#include "upgrades/mods/mod_declaration.h"
#include "upgrades/mods/mod_needs.h"
#include "upgrades/mods/pack_manifest.h"
#include "upgrades/mods/pack_visuals_selection.h"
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

bool display_safe_text(const std::string &text);

std::string safe_message(const std::string &message) {
    // Existing mod warnings may quote arbitrary authored text, including another
    // machine's paths. Do not just strip this invocation's three folder prefixes.
    // Bound first: display_safe_text needs the valid UTF-8 that bounded returns.
    const std::string shown =
        bounded(message.empty() ? "A mod entry could not be used." : message, 400);
    if (message.find('/') != std::string::npos || message.find('\\') != std::string::npos ||
        message.find(':') != std::string::npos || !display_safe_text(shown))
        return "A mod entry could not be used; check its names, files and requirements.";
    return shown;
}

bool display_safe_text(const std::string &name) {
    // Keep in step with ContentReport.cs CheckDisplaySafety (Windows path rules
    // even on other hosts). Resolution still uses the unchanged authored text.
    const auto ascii_letter = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    if (!name.empty() && (name[0] == '/' || name[0] == '\\' ||
        (name.size() >= 2 && ascii_letter(name[0]) && name[1] == ':')))
        return false;
    static const std::regex paths(R"([a-zA-Z]:[\\/]|\\\\|file:[\\/]+)",
                                  std::regex::icase);
    if (std::regex_search(name, paths))
        return false;
    // Decode UTF-8 so Char.IsControl and the regex's Unicode \S agree with .NET.
    // The caller must pass valid UTF-8. Manifest strings have passed JSON's validation, and
    // mission_name_reportable checks first.
    for (size_t i = 0; i < name.size();) {
        const size_t start = i;
        const auto lead = static_cast<unsigned char>(name[i++]);
        unsigned int codepoint = lead;
        if (lead >= 0xc0) {
            const int count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            codepoint = lead & (0x7f >> (count + 1));
            for (int j = 0; j < count; ++j)
                codepoint = (codepoint << 6) | (static_cast<unsigned char>(name[i++]) & 0x3f);
        }
        if (codepoint <= 0x1f || (codepoint >= 0x7f && codepoint <= 0x9f))
            return false;
        if (start == 0 || name[start - 1] != '/')
            continue;
        const auto before_slash = start >= 2 ? static_cast<unsigned char>(name[start - 2]) : 0;
        const bool allowed_prefix = start >= 2 &&
            (ascii_letter(before_slash) || (before_slash >= '0' && before_slash <= '9') ||
             before_slash == '_' || before_slash == ':' || before_slash == '/' ||
             before_slash == '\\' || before_slash == '-');
        const bool whitespace = codepoint == ' ' || codepoint == 0xa0 || codepoint == 0x1680 ||
            (codepoint >= 0x2000 && codepoint <= 0x200a) || codepoint == 0x2028 ||
            codepoint == 0x2029 || codepoint == 0x202f || codepoint == 0x205f || codepoint == 0x3000;
        if (!allowed_prefix && !whitespace)
            return false;
    }
    return true;
}

Json issue(const std::string &code, const std::string &severity, const std::string &message,
           const std::string &file = "", int line = 0) {
    Json value = {{"code", code}, {"severity", severity}, {"message", safe_message(message)}};
    if (!file.empty())
        value["file"] = file;
    if (line > 0)
        value["line"] = line;
    return value;
}

struct Source {
    Json value;
    PackManifest pack;
    std::optional<ModInfo> mod;
    std::vector<CampaignEntry> entries;
    bool owns_entry = false;
    bool limited = false;
    // False when a pack's gameplay mod.txt would not load (read_mod_declaration). The HUD
    // selection uses this, not `used`, so it matches native startup (contract 3).
    bool gameplay_declaration_loads = true;
    content_io::Budget budget;
    std::map<std::string, ModCampaign> campaign_cache;
    size_t mission_rows = 0;
    using ItemKey = std::tuple<std::string, std::string, std::string, std::string, int>;
    std::map<std::string, std::map<ItemKey, size_t>> item_index;
    // Contract 2's visuals.txt selection and contract 4's first-wins bookkeeping.
    bool selected = true;   // file present: the pack is listed (inventory default: yes)
    std::string folder_id;  // the pack folder's own spelling, compared exactly with ids
    struct VisualRecord {
        std::string category;
        ItemKey item;        // identity of the (possibly merged) report item
        std::string binding; // first-wins key; empty for ui, which combines per image
        bool used;
        std::string textures;
    };
    std::vector<VisualRecord> visual_records;
    std::set<std::string> models, worlds, missions;
    // Missions whose names the report cannot show (contract 3). Only their count is reported.
    std::set<std::string> omitted_missions;
};

void reject_source_limit(Source &source, const std::string &message) {
    source.limited = true;
    source.value["used"] = false;
    source.value["adds"] = Json::object();
    source.value["problems"] = Json::array({issue("mod-report-limit", "error", message)});
    source.owns_entry = false;
    source.campaign_cache.clear();
    source.budget.metadata_results.clear();
    source.item_index.clear();
    source.visual_records.clear();
    source.models.clear();
    source.worlds.clear();
    source.missions.clear();
    source.omitted_missions.clear();
    if (source.mod)
        source.mod->error = message;
}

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

Json &add_item(Source &source, const char *category, const std::string &name,
               const std::string &title, bool used = true, const std::string &kind = "",
               const std::string &target = "", int lod = -1) {
    auto &items = source.value["adds"][category];
    if (items.is_null())
        items = Json::array();
    const Source::ItemKey key{name, title, kind, target, lod};
    auto &index = source.item_index[category];
    if (const auto found = index.find(key); found != index.end()) {
        auto &item = items[found->second];
        item["used"] = item["used"].get<bool>() || used;
        return item;
    }
    if (items.size() == kContentItemsPerKind)
        throw content_io::Limit("The source exceeds the 4096 items per kind limit.");
    Json item = {{"name", bounded(name.empty() ? "invalid-entry" : name, 80)}, {"used", used}};
    if (!title.empty())
        item["title"] = bounded(title, 80);
    if (!kind.empty())
        item["kind"] = bounded(kind, 40);
    if (!target.empty())
        item["target"] = bounded(target, 80);
    if (lod >= 0)
        item["lod"] = lod;
    index.emplace(key, items.size());
    items.push_back(std::move(item));
    return items.back();
}

bool valid_utf8(const std::string &text) {
    try {
        // The library's default is to refuse text that is not UTF-8.
        static_cast<void>(Json(text).dump());
        return true;
    } catch (const Json::type_error &) {
        return false;
    }
}

// Contract 3: a mission's whole "<world>/<n>" is shown as written or not at all.
bool mission_name_reportable(const std::string &name) {
    constexpr size_t kLongestItemName = 80; // characters, as the schema counts them
    size_t characters = 0;
    for (const char c : name)
        if ((static_cast<unsigned char>(c) & 0xc0) != 0x80)
            ++characters;
    // The display check decodes UTF-8 without checking it, so that comes first. The launcher
    // applies the same display rules to every name, not only a skin's.
    return characters <= kLongestItemName && valid_utf8(name) && display_safe_text(name);
}

// add_item cuts long names, and two missions could then share one, so a name that does not
// fit never reaches it. What the mission provides to visual targets does not change.
void list_mission(Source &source, const std::string &name, bool used) {
    if (used)
        source.missions.insert(name);
    if (mission_name_reportable(name))
        add_item(source, "missions", name, "", used);
    else
        source.omitted_missions.insert(name);
}

void mod_problem(Source &source, const char *code, const std::string &message, bool error = false) {
    if (source.limited)
        return;
    source.value["problems"].push_back(
        issue(code, error ? "error" : "warning", message, "mod.txt"));
}

template <class T> void unique_rows(std::vector<T> &rows) {
    std::set<T> seen;
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const T &row) { return !seen.insert(row).second; }),
               rows.end());
}

std::string campaign_key(const std::string &file) {
    const auto path = fs::u8path(file);
    // Match campaign_load's rejection before normalizing aliases. An invalid
    // traversal row must never cache a failure under a valid file's identity.
    if (file.find("..") != std::string::npos || path.is_absolute() || path.has_root_name())
        return "invalid:" + file;
    auto key = content_io::utf8(path.lexically_normal());
#if defined(_WIN32)
    key = content_io::lower(key);
#endif
    return key;
}

void prepare_rows(ModInfo &mod) {
    for (const auto &[kind, count] :
         std::vector<std::pair<std::string, size_t>>{{"campaign", mod.campaigns.size()},
                                                     {"world", mod.worlds.size()},
                                                     {"world_base", mod.world_bases.size() +
                                                                        mod.world_base_warnings.size()},
                                                     {"ia_world", mod.ia_worlds.size()},
                                                     {"mech", mod.mechs.size()},
                                                     {"weapon", mod.weapons.size()},
                                                     {"needs", mod.needs.size()},
                                                     {"conflicts", mod.conflicts.size()}})
        if (count > kContentRowsPerKind)
            throw content_io::Limit("The source exceeds the 1024 " + kind + " rows limit.");
    std::set<std::string> files;
    mod.campaigns.erase(std::remove_if(mod.campaigns.begin(), mod.campaigns.end(),
                                       [&](const std::string &file) {
                                           return !files.insert(campaign_key(file)).second;
                                       }),
                        mod.campaigns.end());
    unique_rows(mod.worlds);
    unique_rows(mod.ia_worlds);
    unique_rows(mod.mechs);
    unique_rows(mod.weapons);
    unique_rows(mod.needs);
    unique_rows(mod.conflicts);
}

const ModCampaign &report_campaign(Source &source, const std::string &file) {
    const auto key = campaign_key(file);
    const auto found = source.campaign_cache.find(key);
    if (found != source.campaign_cache.end())
        return found->second;
    ModCampaign campaign;
    const auto &mod = *source.mod;
    try {
        campaign_load(mod.path, mod.folder, file, &campaign, content_io::kTextLimit,
                      &source.budget);
    } catch (const content_io::Limit &) {
        throw;
    } catch (const std::system_error &) {
        campaign.error = "A campaign path cannot be represented by the runtime.";
    }
    if (campaign.missions.size() > 16384 - source.mission_rows)
        throw content_io::Limit("The source exceeds the 16384 total campaign mission rows limit.");
    source.mission_rows += campaign.missions.size();
    return source.campaign_cache.emplace(key, std::move(campaign)).first->second;
}

std::vector<fs::path> report_folders(const fs::path &root, bool required, Json &problems,
                                  bool *complete = nullptr) {
    if (complete)
        *complete = true;
    std::vector<fs::path> folders;
    std::error_code error;
    if (!required && !fs::exists(root, error) && !error)
        return folders;
    fs::path normalized_root = root.lexically_normal();
    while (normalized_root.has_relative_path() && normalized_root.filename().empty())
        normalized_root = normalized_root.parent_path();
    if (content_io::is_link(normalized_root)) {
        if (complete)
            *complete = false;
        problems.push_back(issue(
            "mod-unreadable", "error",
            complete ? "the pack library cannot be inspected; no pack visuals selected"
                     : "A content directory is a link."));
        return folders;
    }
    size_t count = 0;
    for (fs::directory_iterator it(normalized_root, error), end; !error && it != end;
         it.increment(error)) {
        if (++count > content_io::kDirectoryLimit) {
            if (complete)
                *complete = false;
            problems.push_back(
                issue("mod-unreadable", "error", "A content directory exceeds 65536 entries."));
            // Only the pack library walk asks whether it was complete. A game
            // start selects no pack visuals from an over-full library, so the
            // report drops the partial pack list to match. The player's mods
            // and entries walks keep what they found, as before.
            if (complete)
                folders.clear();
            break;
        }
        if (content_io::is_link(it->path()) || it->is_directory(error))
            folders.push_back(it->path());
    }
    if (error) {
        if (complete)
            *complete = false;
        if (required)
            throw std::runtime_error("the content report pack library is missing or unreadable");
        problems.push_back(issue("mod-unreadable", "error", "A content directory cannot be read."));
    }
    std::sort(folders.begin(), folders.end());
    return folders;
}

// Reads a mod's declaration. For a pack, `folder` is the pack folder and gameplay_root
// names the payload; for a player mod, gameplay_root is null and `folder` is the mod.
void read_report_mod(Source &source, const fs::path &folder,
                     const std::string *gameplay_root = nullptr) {
    const bool from_pack = gameplay_root != nullptr;
    ModInfo mod;
    try {
        // The same reader as native startup's HUD selection (mod_declaration.h), so both
        // agree on which pack gameplay payloads would not load.
        auto declaration =
            from_pack ? read_pack_gameplay_declaration(folder, *gameplay_root, &source.budget)
                      : read_mod_declaration(folder, false, &source.budget);
        // Record the shared answer before the report's own row caps, so a later
        // report-only limit cannot change what HUD selection sees.
        if (from_pack)
            source.gameplay_declaration_loads = declaration.mod.error.empty();
        mod = std::move(declaration.mod);
        if (!declaration.problem_code.empty())
            mod_problem(source, declaration.problem_code.c_str(), mod.error, true);
        else
            prepare_rows(mod);
    } catch (const content_io::Limit &error) {
        mod.error = error.what();
        reject_source_limit(source, error.what());
    } catch (const std::system_error &) {
        mod.error = "The runtime cannot represent a declaration path.";
        mod_problem(source, "mod-path-unrepresentable", mod.error, true);
    }
    mod.folder = from_pack ? source.pack.id : content_io::utf8(folder.filename());
    mod.from_pack = from_pack;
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
        source.budget.metadata();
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

bool report_world_available(const std::string &root, const std::string &world,
                            content_io::Budget *budget) {
    for (const char *suffix : {"/gamez.zbd", "/gamez/metadata.json", "/gamez.zip"})
        if (content_io::metadata_file(fs::u8path(root), "zbd/" + world + suffix, budget))
            return true;
    return false;
}

// Match mods.cpp has_mission's accepted regular files.
bool report_mission_available(const std::string &root, const std::string &world,
                              const std::string &number, content_io::Budget *budget) {
    const std::string file = "zbd/" + world + "/readerm" + number;
    for (const char *form : {".zbd", ".zbd.entries", ".zip"})
        if (content_io::metadata_file(fs::u8path(root), file + form, budget))
            return true;
    return false;
}

// A world= row the mount would take: a new world with its world file in the same mod.
bool world_row_valid(Source &source, const std::string &world) {
    return world_name_ok(world) && !game_world_name(world) &&
           report_world_available(source.mod->path, world, &source.budget);
}

// The folders a start of one campaign reads, in the order they win. Follows entry_mount_list
// (campaign_entries.cpp), which reads mod and tick files without the report's limits, so this
// uses what the report has already read. Keep the two in step.
class StartOrder {
  public:
    // `later` holds the folders behind every mod: the 1.2 patch, then the game. Which sources
    // are usable is settled here, so a source that fails afterwards changes no other campaign.
    StartOrder(const std::vector<Source> &sources,
               const std::map<std::string, std::vector<std::string>> &ticks_by_entry,
               const std::vector<std::string> &later)
        : sources_(sources), ticks_by_entry_(ticks_by_entry), later_(later) {
        std::vector<size_t> usable;
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto &source = sources[i];
            if (source.mod && !source.limited && source.mod->error.empty() &&
                source.value["used"].get<bool>())
                usable.push_back(i);
        }
        // mods_found lists mods by folder name, and the first match for a name wins.
        std::sort(usable.begin(), usable.end(), [&](size_t a, size_t b) {
            return sources[a].mod->folder < sources[b].mod->folder;
        });
        for (const size_t i : usable) {
            const auto &source = sources[i];
            by_folder_.emplace(content_io::lower(source.mod->folder), i);
            if (!source.mod->name.empty())
                by_name_.emplace(content_io::lower(source.mod->name), i);
            for (const auto &entry : source.entries)
                entries_.emplace(entry.id, EntryPlace{i, &entry});
        }
    }

    std::vector<std::string> roots(const Source &owner, size_t campaign_index) const {
        // A kind=assets mod can have campaign rows but no entry, so no bases or ticks.
        const CampaignEntry *entry =
            campaign_index < owner.entries.size() ? &owner.entries[campaign_index] : nullptr;
        std::vector<size_t> order;
        std::set<size_t> taken;
        const auto add = [&](size_t index) {
            const bool is_new = taken.insert(index).second;
            if (is_new)
                order.push_back(index);
            return is_new;
        };
        // Its own mod, then what it was copied from. A repeated mod ends a loop of bases.
        add(static_cast<size_t>(&owner - sources_.data()));
        std::string base = entry ? entry->base : "";
        while (!base.empty()) {
            const auto place = entries_.find(base);
            if (place == entries_.end() || !add(place->second.source_index))
                break;
            base = place->second.entry->base;
        }
        // Then what those need, and what that needs in turn: `order` grows as it is read.
        for (size_t i = 0; i < order.size(); ++i)
            for (const auto &need : sources_[order[i]].mod->needs)
                if (const auto needed = named(need.first))
                    add(*needed);
        // Then its own ticks, which must spell the folder exactly.
        const auto ticks = entry ? ticks_by_entry_.find(entry->id) : ticks_by_entry_.end();
        if (ticks != ticks_by_entry_.end())
            for (const auto &tick : ticks->second) {
                const auto ticked = by_folder_.find(content_io::lower(tick));
                if (ticked != by_folder_.end() && sources_[ticked->second].mod->folder == tick)
                    add(ticked->second);
            }
        std::vector<std::string> paths;
        for (const size_t index : order)
            paths.push_back(sources_[index].mod->path);
        paths.insert(paths.end(), later_.begin(), later_.end());
        return paths;
    }

  private:
    struct EntryPlace {
        size_t source_index;
        const CampaignEntry *entry;
    };

    std::optional<size_t> named(const std::string &name) const {
        const std::string key = content_io::lower(name);
        if (const auto found = by_folder_.find(key); found != by_folder_.end())
            return found->second;
        if (const auto found = by_name_.find(key); found != by_name_.end())
            return found->second;
        return std::nullopt;
    }

    const std::vector<Source> &sources_;
    const std::map<std::string, std::vector<std::string>> &ticks_by_entry_;
    std::vector<std::string> later_;
    std::map<std::string, size_t> by_folder_, by_name_; // lower case
    std::map<std::string, EntryPlace> entries_;
};

// Judges one source's campaigns as a start does: every mission needs its world, that world's
// build script and its own file. Each world and mission is looked up once for the source.
// Loose files may come from any enabled source (contract 3); only the script archive depends
// on the campaign, because a start reads just the first one it mounts.
class CampaignCheck {
  public:
    // `registered` holds the worlds of every source that is on, in lower case.
    CampaignCheck(Source &source, const std::vector<std::string> &roots,
                  const std::set<std::string> &registered, const StartOrder &starts)
        : source_(source), roots_(roots), registered_(registered), starts_(starts) {
        for (const auto &world : source.worlds)
            registered_.insert(content_io::lower(world));
    }

    // "" for a complete campaign, else a message about its first faulty mission.
    std::string fault(const ModCampaign &campaign, size_t campaign_index) {
        const std::set<std::string> *archived_scripts = nullptr;
        for (const auto &mission : campaign.missions) {
            const std::string number = std::to_string(mission.number);
            const WorldState world = world_state(mission.world);
            std::string why;
            if (world == WorldState::missing) {
                why = "needs a world that neither the game nor an enabled source provides.";
            } else if (world == WorldState::needs_archived_script) {
                if (!archived_scripts)
                    archived_scripts = &first_archive(starts_.roots(source_, campaign_index));
                if (!archived_scripts->count(content_io::lower(mission.world) + ".gs"))
                    why = "has no build script.";
            }
            if (why.empty() && !has_mission(mission.world, number))
                why = "has no mission file.";
            if (why.empty())
                continue;
            // A message with any of these characters is replaced as a whole (safe_message).
            const bool show_world = mission_name_reportable(mission.world + "/" + number) &&
                                    mission.world.find_first_of(":/\\") == std::string::npos;
            const std::string place = show_world ? "world " + mission.world : "a campaign";
            return "Mission " + number + " of " + place + " " + why;
        }
        return "";
    }

  private:
    enum class WorldState { missing, needs_archived_script, ready };

    WorldState world_state(const std::string &world) {
        const std::string key = content_io::lower(world);
        const auto known = world_states_.find(key);
        if (known != world_states_.end())
            return known->second;
        WorldState state = WorldState::needs_archived_script;
        if (!has_world(world, key))
            state = WorldState::missing;
        else if (game_world_name(world) || has_loose_script(world))
            state = WorldState::ready;
        world_states_.emplace(key, state);
        return state;
    }

    bool has_world(const std::string &world, const std::string &key) {
        // Before any lookup: an unregistered name may not even be a possible path.
        if (!game_world_name(world) && !registered_.count(key))
            return false;
        return std::any_of(roots_.begin(), roots_.end(), [&](const std::string &root) {
            return report_world_available(root, world, &source_.budget);
        });
    }

    // Looked for before any archive: it is cheaper to find, and either is enough for a start.
    bool has_loose_script(const std::string &world) {
        return std::any_of(roots_.begin(), roots_.end(), [&](const std::string &root) {
            return content_io::metadata_file(fs::u8path(root), world + ".gs", &source_.budget);
        });
    }

    // The script names in the first of these folders with an interp.zbd, in lower case. Even
    // an archive that names no scripts hides the ones behind it. Empty when none has one.
    const std::set<std::string> &first_archive(const std::vector<std::string> &start_roots) {
        for (const auto &root : start_roots)
            if (const auto &scripts = archive_in(root))
                return *scripts;
        return no_scripts_;
    }

    // Nothing when the folder has no interp.zbd. Each folder is read once for the source.
    const std::optional<std::set<std::string>> &archive_in(const std::string &root) {
        const auto known = archives_.find(root);
        if (known != archives_.end())
            return known->second;
        std::optional<std::set<std::string>> scripts;
        fs::path archive;
        std::error_code error;
        if (content_io::metadata_path(fs::u8path(root), "zbd/interp.zbd", &source_.budget,
                                      &archive) &&
            fs::is_regular_file(archive, error)) {
            scripts.emplace();
            for (const auto &name : interp_archive_names_bounded(archive, source_.budget))
                scripts->insert(content_io::lower(name));
        }
        return archives_.emplace(root, std::move(scripts)).first->second;
    }

    bool has_mission(const std::string &world, const std::string &number) {
        const std::string key = content_io::lower(world) + "/" + number;
        const auto known = missions_.find(key);
        if (known != missions_.end())
            return known->second;
        const bool found =
            std::any_of(roots_.begin(), roots_.end(), [&](const std::string &root) {
                return report_mission_available(root, world, number, &source_.budget);
            });
        missions_.emplace(key, found);
        return found;
    }

    Source &source_;
    const std::vector<std::string> &roots_;
    std::set<std::string> registered_;
    const StartOrder &starts_;
    std::map<std::string, WorldState> world_states_; // by lower-case world
    std::map<std::string, bool> missions_;
    std::map<std::string, std::optional<std::set<std::string>>> archives_; // by folder
    const std::set<std::string> no_scripts_;
};

// The missions in the source's own worlds, for a source with no complete campaign. Stricter
// than a start: the script must be loose and the mission a .zbd file (contract 3).
void list_world_missions(Source &source) {
    const fs::path root = fs::u8path(source.mod->path);
    std::set<std::string> done; // two rows can spell one world with different case
    for (const auto &world : source.mod->worlds) {
        if (!source.worlds.count(world) || !done.insert(content_io::lower(world)).second)
            continue;
        fs::path folder;
        if (!content_io::metadata_file(root, world + ".gs", &source.budget) ||
            !content_io::metadata_path(root, "zbd/" + world, &source.budget, &folder))
            continue;
        std::set<int> numbers;
        size_t count = 0;
        std::error_code error;
        for (fs::directory_iterator it(folder, error), end; !error && it != end;
             it.increment(error)) {
            source.budget.metadata();
            if (++count > content_io::kDirectoryLimit)
                throw std::runtime_error("A content directory exceeds the entry limit.");
            const auto number = mission_file_number(content_io::utf8(it->path().filename()));
            if (!number)
                continue;
            if (content_io::is_link(it->path()))
                throw std::runtime_error("A content path is a link.");
            std::error_code entry_error;
            if (it->is_regular_file(entry_error))
                numbers.insert(*number);
        }
        if (error)
            throw std::runtime_error("A content directory cannot be read.");
        for (const int number : numbers)
            list_mission(source, world + "/" + std::to_string(number), true);
    }
}

bool on(const Source &source) {
    if (!source.value["used"].get<bool>())
        return false;
    // A usable visual-only pack counts as on only when visuals.txt lists it
    // (contract 2); gameplay packs stay on by ticks/owning an entry, whatever
    // the selection says.
    return source.value["origin"] == "pack" && source.pack.gameplay_root.empty()
               ? source.selected
               : source.owns_entry || !source.value["ticked_for"].empty();
}

void inventory_mod(Source &source, const std::vector<std::string> &roots,
                   const std::set<std::string> &registered_worlds, const StartOrder &starts) {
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
        const bool used = world_row_valid(source, world);
        if (used)
            source.worlds.insert(world);
        else
            mod_problem(source, "mod-world-invalid",
                        "A world row has an invalid name or no usable world file.", true);
        add_item(source, "maps", world, "", used, "world");
        // Ours (#1345): record inherited resources without opening texture or sound archives.
        const auto base = mod.world_bases.find(content_io::lower(world));
        if (used && base != mod.world_bases.end())
            mod_problem(source, "mod-world-base",
                        "The world " + world + " uses " + mission_dir(base->second) +
                            "'s textures, sounds and lighting.");
    }
    for (const auto &warning : mod.world_base_warnings)
        mod_problem(source, "mod-world-base-invalid", warning);
    for (const auto &[world, title] : mod.ia_worlds) {
        const bool used = game_world_name(world) || source.worlds.count(world);
        add_item(source, "maps", world, title.empty() ? world : title, used, "instant-action");
        if (!used)
            mod_problem(source, "mod-map-invalid",
                        "An Instant Action row names an unavailable world.", true);
    }
    // Use the entry builder itself: its id is the tick folder, while its name is
    // the displayed title. It also supplies unticked whole-mod and broken entries.
    const auto &entries = source.entries;
    for (const auto &entry : entries) {
        add_item(source, "campaigns", entry.id, entry.name,
                 mod.campaigns.empty() && entry.error.empty());
        if (!entry.error.empty())
            mod_problem(source, "mod-campaign-invalid", entry.error, true);
    }
    names.clear();
    CampaignCheck check(source, roots, registered_worlds, starts);
    bool complete_campaign = false;
    for (size_t campaign_index = 0; campaign_index < mod.campaigns.size(); ++campaign_index) {
        const auto &file = mod.campaigns[campaign_index];
        const auto &campaign = report_campaign(source, file);
        std::string campaign_error = campaign.error;
        // As in the mount, a file that loads holds its id even if a mission fails below.
        if (campaign_error.empty() && !names.insert(content_io::lower(campaign.id)).second)
            campaign_error = "There is already a campaign with this id.";
        if (campaign_error.empty())
            campaign_error = check.fault(campaign, campaign_index);
        const bool used = campaign_error.empty();
        if (used)
            complete_campaign = true;
        else
            mod_problem(source, "mod-campaign-invalid", campaign_error, true);
        if (campaign_index < entries.size())
            add_item(source, "campaigns", entries[campaign_index].id, entries[campaign_index].name,
                     used);
        for (const auto &mission : campaign.missions) {
            // Mission names are world/number from campaign rows, not entry ids.
            // Several campaign entries can refer to the same mission; the source
            // inventory deduplicates matching items rather than prefixing an entry.
            list_mission(source, mission.world + "/" + std::to_string(mission.number), used);
        }
    }
    if (!complete_campaign)
        list_world_missions(source);
    if (!source.omitted_missions.empty())
        source.value["problems"].push_back(
            issue("mod-mission-name-omitted", "warning",
                  "Missions not listed because their names cannot be shown, " +
                      std::to_string(source.omitted_missions.size()) + " in total."));
}

void sort_unique(Json &values) {
    std::sort(values.begin(), values.end(),
              [](const Json &a, const Json &b) { return a.dump() < b.dump(); });
    values.erase(std::unique(values.begin(), values.end()), values.end());
}

// The launcher refuses the whole report, for every source, when any text in it could be an
// absolute path or holds a control character. Mod and pack authors write most of this text,
// and only skin names have a replacement label (contract 3), so everything else that fails
// is left out here, once the rows are final. Nothing may look rows up by index after this.
void leave_out_unsafe_text(Source &source) {
    const auto unsafe = [](const Json &object, const char *field) {
        return object.contains(field) && !display_safe_text(object[field].get<std::string>());
    };
    auto &value = source.value;
    size_t texts = 0;
    size_t rows = 0;
    for (const char *field : {"name", "version"}) {
        if (unsafe(value, field)) {
            value[field] = "";  // a reader shows the source's id instead of an empty name
            ++texts;
        }
    }
    for (auto &items : value["adds"]) {
        Json kept = Json::array();
        for (auto &item : items) {
            // An item's name identifies it, so a changed name could stand for another item.
            if (unsafe(item, "name")) {
                ++rows;
                continue;
            }
            for (const char *field : {"title", "target", "kind"}) {
                if (unsafe(item, field)) {
                    item.erase(field);
                    ++texts;
                }
            }
            kept.push_back(std::move(item));
        }
        items = std::move(kept);
    }
    Json shown_ticks = Json::array();
    for (const auto &entry : value["ticked_for"]) {
        if (display_safe_text(entry.get<std::string>()))
            shown_ticks.push_back(entry);
        else
            ++rows;
    }
    value["ticked_for"] = std::move(shown_ticks);
    if (texts + rows == 0)
        return;
    value["problems"].push_back(issue(
        "report-text-omitted", "warning",
        "Some text cannot be shown and was left out. Names or details, " + std::to_string(texts) +
            " in total. Whole entries, " + std::to_string(rows) + " in total."));
}

} // namespace

std::string content_report(const std::string &install, const std::string &write_dir,
                           const std::string &library, const std::string &runtime_version,
                           const ContentReportOptions &options) {
    if (install.empty() || write_dir.empty() || library.empty())
        throw std::runtime_error(
            "--content-report requires --install, --write-dir and --pack-library folders");
    if (options.hud_mode != "original" && options.hud_mode != "core-critical")
        throw std::runtime_error("--cc-hud supports original or core-critical");
    if (options.game_mode != "single" && options.game_mode != "network")
        throw std::runtime_error("--game-mode supports single or network");
    if (options.entry.empty() || options.entry.size() > 80)
        throw std::runtime_error("--entry requires a non-empty entry id up to 80 characters");
    // The report repeats this id, so it must be text a reader can show.
    if (!display_safe_text(bounded(options.entry, 80)))
        throw std::runtime_error("--entry requires an entry id that can be shown");
    if (options.hud_artwork.size() > kContentReportLegacyHudInputsLimit)
        throw std::runtime_error(
            "--cc-hud-artwork accepts at most 64 standalone legacy inputs");
    for (const auto &location : options.hud_artwork)
        if (location.empty())
            throw std::runtime_error("--cc-hud-artwork requires a non-empty path");
    std::error_code ec;
    if (!fs::is_directory(fs::u8path(install), ec) || ec)
        throw std::runtime_error("the content report install folder is missing or unreadable");
    Json global_problems = Json::array();
    bool library_complete = false;
    const auto folders =
        report_folders(fs::u8path(library), true, global_problems, &library_complete);
    // Contract 2's visuals.txt, read once; a start reads the same file. Its own
    // problems belong to no source, so they go to the top level with file and
    // line where they apply.
    PackVisualsSelection selection;
    // An incomplete inventory cannot classify selected ids. Do not follow a
    // refused root or turn a partial folder list into unknown-pack warnings.
    selection.present = true;
    if (library_complete)
        selection = read_pack_visuals_selection(library);
    for (const auto &problem : selection.problems)
        global_problems.push_back(
            issue(problem.code, problem.severity, problem.message, problem.file, problem.line));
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
        read_report_mod(source, folder);
        if (!source.limited) {
            try {
                inspect_player_files(source, folder);
            } catch (const content_io::Limit &error) {
                reject_source_limit(source, error.what());
            }
        }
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
        source.folder_id = content_io::utf8(folder.filename());
        source.value = source_value(source.folder_id, "pack", location);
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
                options.budget = &source.budget;
                source.pack = read_pack_manifest(location, options);
            }
        } catch (const content_io::Limit &error) {
            reject_source_limit(source, error.what());
            sources.push_back(std::move(source));
            continue;
        } catch (const std::system_error &) {
            source.pack.problems.push_back({"path-unsafe", "error",
                                            "A pack path cannot be represented by the runtime.",
                                            "pack.json"});
        }
        // Recognized legacy assets have no schema 3 diagnostics. Their metadata
        // and enable choice belong to the launcher, not this runtime inventory.
        if (!source.pack.installed && source.pack.problems.empty())
            continue;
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
            read_report_mod(source, folder, &source.pack.gameplay_root);
        if (source.limited) {
            sources.push_back(std::move(source));
            continue;
        }
        sources.push_back(std::move(source));
    }
    // Classify the selection against the library's actual folder names and each
    // folder's manifest installed flag (broken schema 3 metadata included, not
    // just a usable id): no pack.json or an explicit schema 1 or 2 manifest is
    // not an installed pack, so a listed id naming it is pack-visuals-unknown.
    std::map<std::string, bool> installed_folders;
    for (const auto &source : sources)
        if (source.value["origin"] == "pack")
            installed_folders[source.folder_id] = source.pack.installed;
    if (selection.present) {
        const std::set<std::string> listed(selection.ids.begin(), selection.ids.end());
        for (auto &source : sources)
            if (source.value["origin"] == "pack")
                source.selected = listed.count(source.folder_id) != 0;
        for (const auto &id : selection.ids) {
            const auto found = installed_folders.find(id);
            if (found == installed_folders.end() || !found->second) {
                const auto line = selection.first_lines.find(id);
                global_problems.push_back(issue(
                    "pack-visuals-unknown", "warning",
                    "The visuals selection lists " + id + " which is not an installed pack.",
                    "visuals.txt", line == selection.first_lines.end() ? 0 : line->second));
            }
        }
    }
    std::vector<ModInfo> mods;
    std::set<std::string> entry_ids = {"mw3", "ia", "mp"};
    for (auto &source : sources) {
        if (!source.mod || source.limited)
            continue;
        mods.push_back(*source.mod);
        try {
            source.entries =
                campaign_entries_for_mod(*source.mod, content_io::kTextLimit,
                                         [&](const std::string &file, ModCampaign *out) {
                                             *out = report_campaign(source, file);
                                             return out->error.empty();
                                         });
            // Check distinct mission identities before constructing report items.
            std::set<std::string> mission_names;
            for (const auto &[file, campaign] : source.campaign_cache)
                for (const auto &mission : campaign.missions) {
                    mission_names.insert(mission.world + "/" + std::to_string(mission.number));
                    if (mission_names.size() > kContentItemsPerKind)
                        throw content_io::Limit("The source exceeds the 4096 mission items limit.");
                }
            for (const auto &entry : source.entries) {
                entry_ids.insert(entry.id);
                if (entry.error.empty())
                    source.owns_entry = true;
            }
        } catch (const content_io::Limit &error) {
            reject_source_limit(source, error.what());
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
    std::map<std::string, std::vector<std::string>> ticks_by_entry; // in the order they win
    std::map<std::string, std::vector<size_t>> source_ids;
    for (size_t i = 0; i < sources.size(); ++i)
        source_ids[sources[i].value["id"].get<std::string>()].push_back(i);
    content_io::Budget unowned_text;
    for (const auto &id : entry_ids) {
        Source *owner = nullptr;
        for (auto &source : sources)
            if (find_entry(source.entries, id)) {
                owner = &source;
                break;
            }
        if (owner && owner->limited)
            continue;
        const fs::path entry_folder = fs::u8path(write_dir) / kEntriesFolder / fs::u8path(id);
        const fs::path tick_path = entry_folder / kEntryTicksFile;
        std::string text, why;
        ec.clear();
        const bool linked = content_io::is_link(fs::u8path(write_dir) / kEntriesFolder) ||
                            content_io::is_link(entry_folder);
        if (!linked && !fs::exists(tick_path, ec) && !ec)
            continue;
        bool readable = false;
        try {
            readable =
                !linked && content_io::read_text(tick_path, content_io::kTextLimit, &text, &why,
                                                 owner ? &owner->budget : &unowned_text);
        } catch (const content_io::Limit &error) {
            if (owner)
                reject_source_limit(*owner, error.what());
            else {
                global_problems.push_back(
                    issue("mod-report-limit", "error",
                          "Unowned entry ticks exceed the 16 MiB total text read limit."));
                break;
            }
            continue;
        }
        if (!readable) {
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
        const auto &ticks = ticks_by_entry[id] = entry_ticks_parse(text);
        for (const auto &tick : ticks) {
            enabled.insert(tick);
            const auto found = source_ids.find(tick);
            if (found == source_ids.end())
                continue;
            for (const auto i : found->second) {
                auto &source = sources[i];
                if (source.mod || !source.pack.gameplay_root.empty())
                    source.value["ticked_for"].push_back(bounded(id, 80));
            }
        }
    }
    // Shared player-mod clash check and required-dependency fixpoint (contract 2).
    std::set<std::string> player_mod_ids_lower;
    for (const auto &source : sources)
        if (source.value["origin"] == "player-mod")
            player_mod_ids_lower.insert(content_io::lower(source.value["id"].get<std::string>()));
    const auto resolve_dependencies = [&](bool check_clashes) {
        std::vector<size_t> pack_indices;
        std::vector<PackEligibilityInput> eligibility_inputs;
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto &source = sources[i];
            if (source.value["origin"] != "pack")
                continue;
            PackEligibilityInput input;
            input.id = source.pack.id;
            input.version = source.pack.version;
            input.usable = source.value["used"].get<bool>();
            input.has_gameplay = !source.pack.gameplay_root.empty();
            input.selected = source.selected;
            input.gameplay_on = source.owns_entry || !source.value["ticked_for"].empty();
            input.dependencies = source.pack.dependencies;
            pack_indices.push_back(i);
            eligibility_inputs.push_back(std::move(input));
        }
        const auto results = resolve_pack_eligibility(
            eligibility_inputs, check_clashes ? player_mod_ids_lower : std::set<std::string>{});
        for (size_t k = 0; k < pack_indices.size(); ++k) {
            auto &source = sources[pack_indices[k]];
            if (!results[k].usable && source.value["used"].get<bool>()) {
                source.value["used"] = false;
                for (const auto &problem : results[k].problems)
                    source.value["problems"].push_back(issue(problem.code, problem.severity,
                                                             problem.message, problem.file,
                                                             problem.line));
            }
        }
    };
    resolve_dependencies(true);
    // A campaign may use a world that a later source adds, so every world that is on is known
    // before the first campaign is judged. Names are compared without case, as the mount does.
    std::set<std::string> registered_worlds;
    for (auto &source : sources) {
        if (!source.mod || source.limited || !source.mod->error.empty() || !on(source))
            continue;
        try {
            // Kept apart until every row is read: a source that fails here adds no world.
            std::set<std::string> source_worlds;
            for (const auto &world : source.mod->worlds)
                if (world_row_valid(source, world))
                    source_worlds.insert(content_io::lower(world));
            registered_worlds.insert(source_worlds.begin(), source_worlds.end());
        } catch (const content_io::Limit &error) {
            reject_source_limit(source, error.what());
        } catch (const std::exception &) {
            // The same lookup fails again in inventory_mod below, which reports it once.
        }
    }
    std::vector<std::string> roots;
    for (const auto &source : sources)
        if (source.mod && on(source))
            roots.push_back(source.mod->path);
    roots.push_back(install);
    // As mw3_main.cpp mounts them: the imported 1.2 patch over the game's own files.
    const StartOrder starts(sources, ticks_by_entry, {write_dir + "/patch12", install});
    for (auto &source : sources) {
        if (!source.mod || source.limited)
            continue;
        auto own_roots = roots;
        if (!on(source))
            own_roots.insert(own_roots.begin(), source.mod->path);
        try {
            inventory_mod(source, own_roots, registered_worlds, starts);
        } catch (const content_io::Limit &error) {
            reject_source_limit(source, error.what());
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
        if (source.limited)
            continue;
        for (const auto &warning :
             mod_needs_warnings(*source.mod, mods, {enabled.begin(), enabled.end()}))
            mod_problem(source, "mod-needs-warning", warning);
    }
    resolve_dependencies(false);
    roots.clear();
    for (const auto &source : sources)
        if (source.mod && on(source))
            roots.push_back(source.mod->path);
    roots.push_back(install);
    // Resolve the finite target lookup plan before publishing providers. A source
    // that exhausts its metadata budget must not leave apparently usable targets
    // in another source's inventory. The replay below only reads this cache, and
    // sees a subset of these roots after dependency failures are propagated.
    for (auto &source : sources) {
        if (!source.value["used"].get<bool>() || !source.pack.usable())
            continue;
        try {
            for (const auto &visual : source.pack.visuals) {
                const auto colon = visual.target.find(':');
                const auto kind = visual.target.substr(0, colon);
                const auto target =
                    colon == std::string::npos ? "" : visual.target.substr(colon + 1);
                for (const auto &root : roots) {
                    if (kind == "world")
                        report_world_available(root, target, &source.budget);
                    if (kind == "mission") {
                        const auto slash = target.find('/');
                        if (slash == std::string::npos)
                            continue;
                        report_mission_available(root, target.substr(0, slash),
                                                 target.substr(slash + 1), &source.budget);
                    }
                }
            }
            source.budget.cached_queries_only = true;
        } catch (const content_io::Limit &error) {
            reject_source_limit(source, error.what());
        } catch (const std::exception &) {
            source.value["used"] = false;
            mod_problem(source, "mod-unreadable", "A visual target lookup is unreadable.", true);
        }
    }
    resolve_dependencies(false);
    roots.clear();
    for (const auto &source : sources)
        if (source.mod && on(source))
            roots.push_back(source.mod->path);
    roots.push_back(install);
    // Evaluate named and legacy HUD bindings once, reusing the already-read
    // manifests and source admission facts without decoding pixels.
    std::vector<HudInstalledPackRef> hud_pack_refs;
    std::vector<bool> hud_pack_on_any_entry;
    std::map<std::string, size_t> pack_source_by_folder;
    const auto pack_selected = [&](const std::string &folder) {
        const auto found = pack_source_by_folder.find(folder);
        return found != pack_source_by_folder.end() && sources[found->second].selected;
    };
    for (size_t i = 0; i < sources.size(); ++i) {
        auto &source = sources[i];
        if (source.value["origin"] != "pack")
            continue;
        if (!source.folder_id.empty())
            pack_source_by_folder[source.folder_id] = i;
        if (source.limited)
            continue;
        const auto *owned_entry = find_entry(source.entries, options.entry);
        const bool owns_context_entry = owned_entry && owned_entry->error.empty();
        const bool ticked_for_context_entry = std::any_of(
            source.value["ticked_for"].begin(), source.value["ticked_for"].end(),
            [&](const Json &value) { return value == options.entry; });
        // HUD selection admits a pack on the same facts native startup has
        // (prepare_hud_startup): a usable manifest and, with a gameplay root, a mod.txt
        // that loads. Other faults that clear the source's `used` (an unreadable tick
        // file, a content lookup, a campaign path) do not change the HUD selection on
        // either path; the source row still names them.
        const bool hud_usable = source.pack.usable() && source.gameplay_declaration_loads;
        HudInstalledPackRef ref;
        ref.folder = source.value["location"].get<std::string>();
        ref.installed_folder = source.folder_id;
        ref.manifest = &source.pack;
        ref.eligible = hud_usable;
        ref.gameplay_mounted = !source.pack.gameplay_root.empty() && hud_usable &&
                               (owns_context_entry || ticked_for_context_entry);
        ref.budget = &source.budget;
        hud_pack_refs.push_back(std::move(ref));
        hud_pack_on_any_entry.push_back(!source.value["ticked_for"].empty() || source.owns_entry);
    }
    // Inventory admission for the HUD: the shared player-mod clash check and dependency
    // fixpoint over the HUD facts above, for any entry, so `eligible` (the resolver's
    // `valid`) keeps answering for any entry as the source rows do.
    {
        std::vector<PackEligibilityInput> hud_inventory_inputs;
        for (size_t i = 0; i < hud_pack_refs.size(); ++i) {
            const auto &ref = hud_pack_refs[i];
            PackEligibilityInput input;
            input.id = ref.manifest->id;
            input.version = ref.manifest->version;
            input.usable = ref.eligible;
            input.has_gameplay = !ref.manifest->gameplay_root.empty();
            input.selected = pack_selected(ref.installed_folder);
            input.gameplay_on = hud_pack_on_any_entry[i];
            input.dependencies = ref.manifest->dependencies;
            hud_inventory_inputs.push_back(std::move(input));
        }
        const auto hud_inventory =
            resolve_pack_eligibility(hud_inventory_inputs, player_mod_ids_lower);
        for (size_t i = 0; i < hud_pack_refs.size(); ++i)
            hud_pack_refs[i].eligible = hud_inventory[i].usable;
    }
    // Inventory admission asks whether gameplay is on for any entry. HUD context
    // must instead apply the same dependency rule to this entry's mounted payloads.
    if (library_complete && selection.present) {
        const std::set<std::string> listed(selection.ids.begin(), selection.ids.end());
        std::vector<PackEligibilityInput> hud_eligibility_inputs;
        for (const auto &ref : hud_pack_refs) {
            PackEligibilityInput input;
            input.id = ref.manifest->id;
            input.version = ref.manifest->version;
            input.usable = ref.eligible;
            input.has_gameplay = !ref.manifest->gameplay_root.empty();
            input.selected = listed.count(ref.installed_folder) != 0;
            input.gameplay_on = ref.gameplay_mounted;
            input.dependencies = ref.manifest->dependencies;
            hud_eligibility_inputs.push_back(std::move(input));
        }
        // Only the HUD selection follows this entry-specific answer: contract 3 reports such a
        // pack's candidates as valid but `selected: false` / `not-selected`, so it leaves
        // `eligible` (inventory validity) alone. Its problems stay out of the source rows,
        // whose `used` and problems answer for any entry, so a pack usable for Instant Action
        // is not reported broken just because the report's entry is the campaign.
        const auto hud_eligibility = resolve_pack_eligibility(hud_eligibility_inputs);
        for (size_t i = 0; i < hud_pack_refs.size(); ++i)
            hud_pack_refs[i].context_eligible = hud_eligibility[i].usable;
    }
    const HudMode hud_mode =
        options.hud_mode == "core-critical" ? HudMode::core_critical : HudMode::original;
    // Header checks run in both modes: contract 3 says original mode never hides an error,
    // and reading the 28-byte MW3H header decodes no pixels.
    const HudStartupResult hud_result = evaluate_hud_packs(
        hud_pack_refs, selection, library_complete, hud_mode, options.entry, options.game_mode,
        options.hud_artwork, /*inspect_legacy_sprites=*/false,
        /*check_image_headers=*/true,
        kHudDecodedLimit);
    std::map<std::string, const HudPackRecords *> hud_packs_by_folder;
    for (const auto &hud_pack : hud_result.packs) {
        const auto found = pack_source_by_folder.find(hud_pack.installed_folder);
        if (found != pack_source_by_folder.end() && !hud_pack.limit_error.empty()) {
            reject_source_limit(sources[found->second], hud_pack.limit_error);
            continue;
        }
        hud_packs_by_folder[hud_pack.installed_folder] = &hud_pack;
    }
    for (const auto &item : hud_result.resolution.problems) {
        const auto found = pack_source_by_folder.find(item.source.installed_folder);
        if (found == pack_source_by_folder.end())
            continue;
        auto &owner = sources[found->second];
        if (owner.limited)
            continue;
        owner.value["problems"].push_back(issue(item.problem.code, item.problem.severity,
                                                item.problem.message, item.problem.file,
                                                item.problem.line));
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
        if (source.limited)
            continue;
        // Reserve even later authored names before allocating replacement labels.
        // Each target and source has its own counter; LOD never changes identity.
        std::map<std::string, std::set<std::string>> authored_skin_names;
        for (const auto &visual : source.pack.visuals)
            if (visual.kind == "skin")
                authored_skin_names[visual.target].insert(visual.name);
        std::map<std::string, size_t> next_skin_label;
        std::map<std::pair<std::string, std::string>, std::string> skin_labels;
        const auto hud_pack_it = hud_packs_by_folder.find(source.folder_id);
        const HudPackRecords *hud_pack =
            hud_pack_it == hud_packs_by_folder.end() ? nullptr : hud_pack_it->second;
        for (size_t visual_index = 0; visual_index < source.pack.visuals.size(); ++visual_index) {
            const auto &visual = source.pack.visuals[visual_index];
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
                                return report_world_available(root, target, &source.budget);
                            });
                if (source.pack.usable() && kind == "mission") {
                    const size_t slash = target.find('/');
                    if (slash != std::string::npos) {
                        const std::string world = target.substr(0, slash),
                                          number = target.substr(slash + 1);
                        known =
                            missions.count(target) ||
                            std::any_of(roots.begin(), roots.end(), [&](const std::string &root) {
                                return report_mission_available(root, world, number,
                                                                &source.budget);
                            });
                    }
                }
            } catch (const content_io::Limit &error) {
                reject_source_limit(source, error.what());
                break;
            } catch (const std::exception &) {
                source.value["used"] = false;
                source.visual_records.clear();
                mod_problem(source, "mod-unreadable",
                            "A visual target lookup is unreadable or exceeds its directory limit.",
                            true);
            }
            bool used = source.value["used"].get<bool>() && known;
            // visuals.txt present and this pack unlisted: its visuals are off,
            // while the source keeps its own used and its own errors are still
            // reported below.
            if (!source.selected)
                used = false;
            // needs_gameplay: listed, and ticked for or owning an entry (the
            // report's form of the gameplay payload being mounted for a run).
            if (visual.needs_gameplay &&
                !(source.selected &&
                  (source.owns_entry || !source.value["ticked_for"].empty())))
                used = false;
            // A dropped binding (today only a cockpit, contract 4 Cockpits) is
            // listed as not used, with its own problems. The pack itself stays
            // used and its other visuals are judged as usual.
            if (!visual.binding_problems.empty()) {
                used = false;
                for (const auto &fault : visual.binding_problems)
                    source.value["problems"].push_back(
                        issue(fault.code, fault.severity, fault.message, fault.file));
            }
            std::string report_name = visual.name;
            const auto texture_file = visual.files.find("textures");
            const std::string textures = texture_file != visual.files.end() &&
                pack_relative_path_valid(texture_file->second) ? texture_file->second : "";
            if (visual.kind == "skin" && !display_safe_text(visual.name)) {
                auto &label = skin_labels[{visual.target, visual.name}];
                if (label.empty()) {
                    auto &next = next_skin_label[visual.target];
                    do {
                        label = "Skin " + std::to_string(++next);
                    } while (authored_skin_names[visual.target].count(label));
                    // Broken manifests use the report's source identifier, but
                    // arbitrary folder text must never become message text.
                    const std::string pack_id = source.pack.id.empty() ?
                        source.value["id"].get<std::string>() : source.pack.id;
                    const std::string attribution = content_io::pack_id_valid(pack_id) ?
                        " from pack " + pack_id : "";
                    // Rejected targets remain in the inventory; only quote a
                    // model name that passed the skin target grammar.
                    static const std::regex model_target("mech-model:[a-z0-9][a-z0-9_-]{0,31}");
                    const bool valid_model = std::regex_match(visual.target, model_target);
                    const std::string subject = valid_model ?
                        "Model " + target + " shows a skin" : "A skin";
                    const std::string action = valid_model ? " as " : " is shown as ";
                    source.value["problems"].push_back(issue(
                        "visual-skin-name-replaced", "warning",
                        subject + attribution + action + label + ".", textures));
                }
                report_name = label;
            }
            const auto record_item = [&](const std::string &name, const std::string &binding,
                                         int lod = -1) {
                const char *category = visual.kind == "skin" ? "skins" : "visuals";
                auto &item = add_item(source, category, name, "", used, visual.kind, visual.target, lod);
                // Index by authored identity, so a replacement cannot merge with
                // another skin actually named "Skin <n>" or change priority.
                if (visual.kind == "skin")
                    item["name"] = bounded(report_name.empty() ? "invalid-entry" : report_name, 80);
                source.visual_records.push_back(
                    {category, Source::ItemKey{name, "", visual.kind, visual.target, lod},
                     binding, used, textures});
            };
            if (visual.kind == "skin") {
                for (int lod = 0; lod != 2; ++lod) {
                    if (visual.lod == -1 || visual.lod == lod) {
                        const auto binding = visual.target + "/skin/" + visual.name + "/lod/" +
                                             std::to_string(lod);
                        record_item(visual.name, binding, lod);
                    }
                }
            } else if (visual.kind == "ui") {
                const bool indexed_ui = visual.target == "game:mw3" && visual_index < 512;
                const std::string binding_name =
                    indexed_ui ? "game:mw3/ui/" + std::to_string(visual_index)
                               : visual.target + "/ui";
                std::string ui_profile = "unknown";
                std::string ui_kind = "unknown";
                if (hud_pack) {
                    for (const auto &info : hud_pack->ui_bindings) {
                        if (info.binding_index == visual_index) {
                            ui_profile = info.ui_profile;
                            ui_kind = info.ui_kind;
                            break;
                        }
                    }
                }
                // `used` means available (contract 3). A typed HUD binding whose registry was
                // rejected leaves all its records out, so the binding itself is not available.
                bool registry_rejected = false;
                if (hud_pack)
                    for (const auto &registry : hud_pack->named_registries)
                        if (registry.binding_index == visual_index && !registry.valid)
                            registry_rejected = true;
                const bool binding_used = used && !registry_rejected;
                auto &binding_item = add_item(source, "visuals", binding_name, "", binding_used,
                                              visual.kind, visual.target);
                binding_item["ui_profile"] = ui_profile;
                binding_item["ui_kind"] = ui_kind;
                source.visual_records.push_back(
                    {"visuals", Source::ItemKey{binding_name, "", visual.kind, visual.target, -1},
                     "", binding_used, textures});
                if (hud_pack && indexed_ui) {
                    for (const auto &registry : hud_pack->named_registries) {
                        if (registry.binding_index != visual_index || !registry.valid)
                            continue;
                        for (const auto &record : registry.records) {
                            if (!std::binary_search(hud_artwork_catalogue().begin(),
                                                    hud_artwork_catalogue().end(), record.name))
                                continue;
                            const std::string artwork_name = "hud/artwork/" + record.name;
                            auto &artwork_item = add_item(source, "visuals", artwork_name, "",
                                                          used && record.valid, "ui", "game:mw3");
                            artwork_item["binding"] = binding_name;
                        }
                    }
                }
            } else {
                const auto name = visual.target + "/" + visual.kind +
                                  (visual.kind == "model" ? "/" + std::to_string(visual.lod) : "");
                record_item(name, name);
            }
            if (source.value["used"].get<bool>() && !known)
                source.value["problems"].push_back(issue(
                    "visual-target-unknown", "error",
                    "No enabled content or the game provides this visual target.", "pack.json"));
        }
    }
    // Collapse repeated validation problems before adding one fallback warning
    // per target/name. Distinct skins can have identical fallback messages/files.
    for (auto &source : sources)
        if (!source.limited)
            sort_unique(source.value["problems"]);
    // First wins, in visuals.txt order, after validation and before the stable
    // sort: a listed binding loses only to an earlier listed binding of the same
    // key that is itself used; an unusable, unknown or ineligible earlier
    // binding shadows nothing. Output order stays sorted by origin/id and name,
    // not by pack priority.
    if (selection.present) {
        std::map<std::string, size_t> pack_by_folder;
        for (size_t i = 0; i < sources.size(); ++i)
            if (sources[i].value["origin"] == "pack" && !sources[i].folder_id.empty())
                pack_by_folder[sources[i].folder_id] = i;
        std::set<std::string> won;
        struct SkinWinner {
            Source *source = nullptr;
            std::string textures;
        };
        std::map<std::pair<std::string, std::string>, std::array<SkinWinner, 2>> skin_winners;
        for (const auto &id : selection.ids) {
            const auto found = pack_by_folder.find(id);
            if (found == pack_by_folder.end())
                continue;  // not installed: reported at the top level
            auto &source = sources[found->second];
            if (source.limited || !source.value["used"].get<bool>())
                continue;
            std::set<std::string> pack_won;
            for (const auto &record : source.visual_records) {
                if (record.binding.empty() || !record.used)
                    continue;
                if (won.count(record.binding)) {
                    // add_item may have merged items; item_index still maps the
                    // record's key to its (one) item before the sort below.
                    const auto index = source.item_index[record.category].find(record.item);
                    if (index != source.item_index[record.category].end())
                        source.value["adds"][record.category][index->second]["used"] = false;
                } else {
                    pack_won.insert(record.binding);
                    if (record.category == "skins") {
                        const auto &[name, title, kind, target, lod] = record.item;
                        skin_winners[{target, name}][lod] = {&source, record.textures};
                    }
                }
            }
            // A merged item may have several records in this pack. Only an
            // earlier pack can shadow it, never another record of its own.
            won.insert(pack_won.begin(), pack_won.end());
        }
        for (const auto &[key, winners] : skin_winners) {
            if (bool(winners[0].source) == bool(winners[1].source))
                continue;
            const int missing = winners[0].source ? 1 : 0;
            const auto &winner = winners[1 - missing];
            auto &owner = *winner.source;
            const auto model = key.first.substr(std::string("mech-model:").size());
            owner.value["problems"].push_back(issue(
                "visual-skin-lod-fallback", "warning",
                skin_lod_fallback_message(model, missing, owner.folder_id), winner.textures));
        }
    }
    for (auto &source : sources) {
        // A source over a limit still has its own name and version to check.
        leave_out_unsafe_text(source);
        if (source.limited)
            continue;
        sort_unique(source.value["ticked_for"]);
        auto &problems = source.value["problems"];
        std::sort(problems.begin(), problems.end(),
                  [](const Json &a, const Json &b) { return a.dump() < b.dump(); });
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
    Json hud = {{"artwork", Json::array()}};
    if (!hud_result.has_context) {
        hud["resolution"] = "unavailable";
    } else {
        hud["resolution"] = hud_result.mode == HudMode::original ? "original" : "pending-draw";
        Json context = {
            {"mode", hud_result.mode == HudMode::original ? "original" : "core-critical"},
            {"pack_order", hud_result.pack_order},
            {"entry", bounded(hud_result.entry, 80)},
            {"game_mode", hud_result.game_mode}};
        if (!hud_result.standalone_legacy_inputs.empty()) {
            Json legacy_inputs = Json::array();
            for (const auto &location : hud_result.standalone_legacy_inputs)
                legacy_inputs.push_back({{"location", location}});
            context["legacy_inputs"] = std::move(legacy_inputs);
        }
        hud["context"] = std::move(context);
    }
    const std::string row_state = !hud_result.has_context ? "inventory"
                                  : hud_result.mode == HudMode::original ? "original"
                                                                         : "pending-draw";
    for (const auto &row : hud_result.resolution.artwork) {
        Json item = {{"key", row.name},
                     {"name", "hud/artwork/" + row.name},
                     {"state", row_state},
                     {"candidates", Json::array()}};
        // The report schema allows 512 candidates per row. The resolver's order puts the
        // selected candidates first in pack order, so a capped row keeps every possible winner.
        constexpr size_t kMostCandidatesPerRow = 512;
        if (row.candidates.size() > kMostCandidatesPerRow)
            global_problems.push_back(issue(
                "mod-report-limit", "warning",
                "More than 512 packs name HUD artwork " + row.name + "; only the first 512 are "
                "listed."));
        for (const auto &candidate : row.candidates) {
            if (item["candidates"].size() == kMostCandidatesPerRow)
                break;
            Json candidate_json = {
                {"pack_id", candidate.pack_id},
                {"binding", "game:mw3/ui/" + std::to_string(candidate.binding_index)},
                {"valid", candidate.valid},
                {"reason", candidate.reason}};
            if (candidate.selected.has_value())
                candidate_json["selected"] = *candidate.selected;
            item["candidates"].push_back(std::move(candidate_json));
        }
        if (row_state == "pending-draw" && row.named_winner.has_value()) {
            item["named_winner"] = {
                {"pack_id", row.named_winner->pack_id},
                {"binding",
                 "game:mw3/ui/" + std::to_string(row.named_winner->binding_index)}};
        }
        hud["artwork"].push_back(std::move(item));
    }
    Json document = {
        {"report_version", "1.4"},
        {"game_id", "mw3"},
        {"runtime_version", bounded(runtime_version.empty() ? "unknown" : runtime_version, 40)},
        {"sources", Json::array()},
        {"hud", std::move(hud)},
        {"problems", global_problems}};
    size_t unnamed_sources = 0;
    for (const auto &source : sources) {
        // Everything else about a source refers to it by id, so it cannot be listed without.
        if (display_safe_text(source.value["id"].get<std::string>()))
            document["sources"].push_back(source.value);
        else
            ++unnamed_sources;
    }
    if (unnamed_sources != 0)
        document["problems"].push_back(issue(
            "report-text-omitted", "warning",
            "Mods or packs not listed because their folder names cannot be shown, " +
                std::to_string(unnamed_sources) + " in total."));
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
        std::map<std::string, std::string> single_values;
        ContentReportOptions options;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--content-report")
                continue;
            if (argument == "--cc-hud-artwork") {
                if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0)
                    throw std::runtime_error("--cc-hud-artwork requires a path");
                if (options.hud_artwork.size() >= kContentReportLegacyHudInputsLimit)
                    throw std::runtime_error(
                        "--cc-hud-artwork accepts at most 64 standalone legacy inputs");
                options.hud_artwork.emplace_back(argv[++i]);
                continue;
            }
            const bool known_single = argument == "--install" || argument == "--write-dir" ||
                                      argument == "--pack-library" || argument == "--cc-hud" ||
                                      argument == "--entry" || argument == "--game-mode";
            if (!known_single)
                throw std::runtime_error(
                    "--content-report accepts only --install, --write-dir, --pack-library, "
                    "--cc-hud, --entry, --game-mode and --cc-hud-artwork");
            if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0 ||
                single_values.count(argument))
                throw std::runtime_error(
                    "each content report option needs one value and may appear only once");
            single_values[argument] = argv[++i];
        }
        if (const auto it = single_values.find("--cc-hud"); it != single_values.end())
            options.hud_mode = it->second;
        if (const auto it = single_values.find("--entry"); it != single_values.end())
            options.entry = it->second;
        if (const auto it = single_values.find("--game-mode"); it != single_values.end())
            options.game_mode = it->second;
        const std::string document = content_report(
            single_values["--install"], single_values["--write-dir"],
            single_values["--pack-library"], runtime_version, options);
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
