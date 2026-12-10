#include "upgrades/mods/mech_stock_shares.h"

#include <algorithm>
#include <fstream>
#include <nlohmann-json/json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "gamez/zclass/cls_mechlib.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zsound/zsnd.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_names.h"
#include "mech3/mods.h"
#include "upgrades/mods/anim_defs.h"
#include "upgrades/mods/content_io.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
std::vector<std::string> g_stock_roots;
std::map<std::string, std::vector<StockShare>> g_shares;
void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}
bool identifier(const std::string &name, size_t limit) {
    return !name.empty() && name.size() <= limit &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}
void shape(const Json &object, std::initializer_list<const char *> fields) {
    require(object.is_object() && object.size() == fields.size(),
            "unknown or missing registry field");
    for (const char *field : fields)
        require(object.contains(field), std::string("missing ") + field);
}
bool slot_valid(const std::string &kind, const std::string &slot) {
    if (kind == "voice")
        return slot == "model";
    if (kind == "cockpit")
        return slot == "hud";
    if (kind == "icon")
        return slot == "red" || slot == "green" || slot == "yellow" || slot == "grey";
    if (kind == "motion")
        return slot == "fallf" || slot == "fallb" || slot == "landf" || slot == "landb" ||
               slot == "getupf" || slot == "getupb" || slot == "collapser";
    if (kind != "effect")
        return false;
    if (slot == "landing_effects" || slot == "disable" || slot == "destroy" ||
        slot == "fwd_disable" || slot == "back_disable" || slot == "mdisable" ||
        slot == "mdestroy" || slot == "fwd_mdisable" || slot == "back_mdisable")
        return true;
    for (const char *part : {"lthigh", "rthigh", "larm", "rarm"})
        for (const char *use : {"destroy", "detach", "stub", "mdestroy", "mdetach", "mstub"})
            if (slot == std::string(part) + "_" + use)
                return true;
    return false;
}
std::vector<std::string> stock_roots() {
    if (zutl::mounts().stock_only)
        return zutl::mounts().read;
    // General read mounts can contain authored assets or merged mod entries.
    // Only the caller's admitted patch/install roots establish stock provenance.
    return g_stock_roots;
}
} // namespace

StockReadScope::StockReadScope() : StockReadScope(stock_roots()) {}
StockReadScope::StockReadScope(const std::vector<std::string> &roots) : saved_(zutl::mounts()) {
    zutl::mounts() = {};
    for (const auto &root : roots)
        if (!root.empty())
            zutl::mounts().read.push_back(root);
    zutl::mounts().stock_only = true;
}
StockReadScope::~StockReadScope() { zutl::mounts() = std::move(saved_); }
std::string stock_file(const char *logical) {
    StockReadScope scope;
    const auto relative = zutl::host(logical);
    const auto path = fs::u8path(relative);
    if (path.has_root_path() || relative.find(':') != std::string::npos)
        return {};
    for (const auto &part : path)
        if (part == ".." || part == ".")
            return {};
    return zutl::find(relative.c_str());
}

std::vector<StockShare> read_stock_shares(const fs::path &root) {
    if (!fs::exists(root / kStockShareFile) && !content_io::is_link(root / kStockShareFile))
        return {};
    require(content_io::metadata_file(root, kStockShareFile), "stock share registry missing");
    std::string bytes, why;
    require(content_io::read_text(root / kStockShareFile, 128 * 1024, &bytes, &why), why);
    std::vector<std::set<std::string>> keys;
    const Json doc = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json &value) {
        require(depth <= 6, "stock share nesting exceeds 6");
        if (event == Json::parse_event_t::object_start)
            keys.emplace_back();
        if (event == Json::parse_event_t::key)
            require(keys.back().insert(value.get<std::string>()).second, "duplicate JSON key");
        if (event == Json::parse_event_t::object_end)
            keys.pop_back();
        return true;
    });
    shape(doc, {"version", "shares"});
    require(doc["version"].is_number_integer() && doc["version"] == 1,
            "unsupported stock share version");
    require(doc["shares"].is_array() && !doc["shares"].empty() && doc["shares"].size() <= 1024,
            "stock shares must contain 1..1024 records");
    // The declaring root owns the row; another pack cannot attach aliases to it.
    std::string mod;
    require(content_io::metadata_file(root, "mod.txt") &&
                content_io::read_text(root / "mod.txt", 1024 * 1024, &mod, &why),
            "cannot read declaring mod.txt");
    std::map<std::string, ModMech> rows;
    ModInfo info;
    require(mod_parse(mod, &info), "invalid declaring mod.txt: " + info.error);
    for (const auto &line : info.mechs) {
        ModMech row;
        require(mech_row_parse(line, &row, &why), "invalid mech row: " + why);
        require(rows.emplace(content_io::lower(row.name), row).second, "duplicate mech row");
    }
    std::set<std::string> seen;
    std::vector<StockShare> result;
    for (const auto &value : doc["shares"]) {
        shape(value, {"mech", "kind", "slot", "stock"});
        for (const char *field : {"mech", "kind", "slot", "stock"})
            require(value[field].is_string(), "stock share fields must be strings");
        StockShare item{value["mech"], value["kind"], value["slot"], value["stock"]};
        const std::string label =
            item.mech + " " + item.kind + "." + item.slot + " -> " + item.stock + ": ";
        require(identifier(item.mech, 40) && identifier(item.stock, 31),
                label + "invalid identifier (target limit 31 bytes)");
        require(rows.count(item.mech) != 0, label + "not a mech declared by this root");
        for (int i = 0; i < kBuiltinMechs; ++i)
            require(item.mech != mech_name(i), label + "stock roster cannot declare shares");
        require(slot_valid(item.kind, item.slot), label + "unknown kind or slot");
        const auto &row = rows.at(item.mech);
        // The native names each kind would load without a share. The cockpit's
        // is the mechlib tree mech_<model>_hud (hud_model adds ".flt").
        const auto own = item.kind == "icon"      ? "icon_" + row.name + "_" + item.slot
                         : item.kind == "voice"   ? "mech_" + row.model
                         : item.kind == "cockpit" ? "mech_" + row.model + "_hud"
                                                  : row.model + "_" + item.slot;
        require(own.size() <= (item.kind == "voice" ? 63 : 31),
                label + "expanded own name exceeds native limit");
        require(seen.insert(item.mech + "/" + item.kind + "/" + item.slot).second,
                label + "duplicate slot");
        result.push_back(std::move(item));
    }
    return result;
}

void clear_stock_shares(const std::vector<std::string> &roots) {
    g_shares.clear();
    g_stock_roots = roots;
}
void take_stock_shares(const std::vector<StockShare> &shares, const std::string &mech) {
    auto &records = g_shares[content_io::lower(mech)];
    for (const auto &share : shares)
        if (share.mech == content_io::lower(mech))
            records.push_back(share);
}
std::string stock_share_target(int roster, const std::string &kind, const std::string &slot) {
    if (roster < kFirstModMech || roster >= mech_count())
        return {};
    const auto found = g_shares.find(content_io::lower(mech_name(roster)));
    if (found != g_shares.end())
        for (const auto &share : found->second)
            if (share.kind == kind && share.slot == slot)
                return share.stock;
    return {};
}
std::vector<std::string> stock_share_targets(const std::string &kind) {
    std::set<std::string> targets;
    for (const auto &[mech, shares] : g_shares)
        for (const auto &share : shares)
            if (share.kind == kind)
                targets.insert(share.stock);
    return {targets.begin(), targets.end()};
}
std::string stock_share_gameplay_part(const fs::path &root) {
    try {
        Json records = Json::array();
        auto shares = read_stock_shares(root);
        std::sort(shares.begin(), shares.end(), [](const auto &a, const auto &b) {
            return std::tie(a.mech, a.kind, a.slot) < std::tie(b.mech, b.kind, b.slot);
        });
        for (const auto &item : shares)
            records.push_back({{"mech", item.mech},
                               {"kind", item.kind},
                               {"slot", item.slot},
                               {"stock", item.stock}});
        return records.empty() ? std::string() : records.dump();
    } catch (const std::exception &) {
        // Invalid required declarations still change peer identity.
        std::string bytes, why;
        content_io::read_text(root / kStockShareFile, 128 * 1024, &bytes, &why);
        return "invalid:" + bytes;
    }
}

std::string check_stock_shares(const fs::path &root, const std::vector<std::string> &roots,
                               std::vector<StockShare> *validated) {
    if (validated)
        validated->clear();
    try {
        const auto shares = read_stock_shares(root);
        require(shares.empty() || std::any_of(roots.begin(), roots.end(),
                                              [](const auto &root) { return !root.empty(); }),
                "stock shares need an admitted stock root");
        StockReadScope scope(roots);
        std::map<std::string, std::set<std::string>> world_effects;
        for (const auto &item : shares) {
            bool found = false;
            if (item.kind == "motion") {
                bool refused = false;
                auto *action = resolve_stock_share(
                    item.stock, item.mech + " motion." + item.slot, "",
                    [](const char *) -> MechAction * { return nullptr; },
                    [](const char *target) { return load_stock_action(target, 20); }, &refused);
                found = action != nullptr;
                delete action;
            } else if (item.kind == "icon") {
                bool refused = false;
                auto *image = resolve_stock_share(
                    item.stock, item.mech + " icon." + item.slot, "",
                    [](const char *) -> zimg::Texture * { return nullptr; }, zimg::load_stock_image,
                    &refused);
                found = image != nullptr;
                zimg::free_texture(image);
            } else if (item.kind == "voice") {
                zsnd::Sound sound;
                found = zsnd::stock_sound_definition(item.stock.c_str(), &sound);
                zsnd::Wave wave;
                if (found)
                    found = zsnd::read_stock_wave(sound, wave);
            } else if (item.kind == "cockpit") {
                // The stock mechlib must open as a model library and hold the tree.
                // Reading the tree would add nodes and materials to the world, and
                // this check also runs at mount, so only its entry is confirmed here.
                // --check-mech-source loads the borrowed tree and checks its cage;
                // hud_model loads it from the same stock library in the game.
                zcls::MechLib library;
                zutl_zar::init(library.archive);
                const std::string tree = item.stock + ".flt";
                found = zcls::mechlib_open(library, "zbd\\mechlib.zbd") &&
                        zutl_zar::find(library.archive, tree.c_str()) >= 0;
                zcls::mechlib_close(library);
                zutl_zar::destroy(library.archive);
            } else {
                // Selected-world binding is checked again by the live loader.
                // Admission requires this exact definition in every stock world.
                size_t worlds = 0;
                found = true;
                std::set<std::string> seen;
                for (const auto &stock : roots) {
                    std::error_code error;
                    size_t entries = 0;
                    for (fs::directory_iterator it(fs::u8path(zutl::any_case(stock, "zbd")), error),
                         end;
                         !error && it != end; it.increment(error)) {
                        require(++entries <= 256, "stock world directory limit exceeded");
                        const auto world = content_io::lower(it->path().filename().string());
                        if (zutl::any_case(it->path().u8string(), "anim.zbd").empty() ||
                            !seen.insert(world).second)
                            continue;
                        ++worlds;
                        if (!world_effects.count(world)) {
                            auto &names = world_effects[world];
                            for (const auto &[name, bytes] : anim_defs::stock_share_defs(
                                     ("zbd/" + world + "/anim.zbd").c_str()))
                                names.insert(name);
                        }
                        found = found && world_effects.at(world).count(item.stock) != 0;
                    }
                }
                found = found && worlds != 0;
            }
            require(found, item.mech + " " + item.kind + "." + item.slot + " -> " + item.stock +
                               ": unresolved stock target");
        }
        if (validated)
            *validated = shares;
        return {};
    } catch (const std::exception &error) {
        return error.what();
    }
}
} // namespace mech3
