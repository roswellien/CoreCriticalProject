#include "hud_records.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>

#include <nlohmann-json/json.hpp>

#include "upgrades/mods/content_io.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

HudProblem registry_problem(const HudSource &source, const char *code, const char *message,
                            const std::string &file) {
    return {source, {code, "error", message, file}};
}
bool exact_fields(const Json &value, const std::set<std::string> &names) {
    const bool shape_matches = value.is_object() && value.size() == names.size();
    if (!shape_matches)
        return false;
    for (auto it = value.begin(); it != value.end(); ++it)
        if (!names.count(it.key()))
            return false;
    return true;
}
// The pack folder as its own directory entry. A spelling that ends in a separator or
// in "/." names the same folder, but a link query on it is answered for the link's
// target, so a junction used as the pack folder would look like a plain folder.
// Drive and filesystem roots are left as they are.
fs::path pack_folder_entry(const fs::path &folder) {
    fs::path entry = folder.lexically_normal();
    while (entry.filename().empty()) {
        if (!entry.has_relative_path())
            break;
        entry = entry.parent_path();
    }
    return entry;
}
// Inspect every component, including the pack root. Lexical policy is checked
// first; canonical containment is additional protection against redirected paths.
void refuse_links(const fs::path &root, const std::string &relative, content_io::Budget *budget) {
    fs::path at = pack_folder_entry(root);
    if (content_io::is_link(at))
        throw std::runtime_error("link");
    const auto canonical_root = fs::weakly_canonical(at);
    for (const auto &part : fs::u8path(relative)) {
        if (budget)
            budget->metadata();
        at /= part;
        if (content_io::is_link(at))
            throw std::runtime_error("link");
    }
    const auto canonical_file = fs::weakly_canonical(at);
    auto root_part = canonical_root.begin();
    auto file_part = canonical_file.begin();
    for (; root_part != canonical_root.end(); ++root_part, ++file_part) {
        const bool outside_root = file_part == canonical_file.end() || *root_part != *file_part;
        if (outside_root)
            throw std::runtime_error("containment");
    }
}
std::uint32_t read_little_endian_uint32(const unsigned char *bytes) {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}
float read_little_endian_float(const unsigned char *bytes) {
    const auto bits = read_little_endian_uint32(bytes);
    float value;
    static_assert(sizeof value == sizeof bits);
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
std::optional<std::uint64_t> image_bytes(const fs::path &root, const PackManifest &manifest,
                                         const std::string &image, content_io::Budget *budget) {
    // The schema allows dots in directory names, but requires a nonempty file stem.
    const auto path = fs::u8path(image);
    const bool image_path_is_valid = pack_relative_path_valid(image) &&
                                     path.extension() == ".rgba" && path.filename() != ".rgba" &&
                                     manifest.file_bytes.count(image);
    if (!image_path_is_valid)
        throw std::runtime_error("image path");
    refuse_links(root, image, budget);
    const auto file = root / path;
    std::error_code error;
    const auto status = fs::status(file, error);
    const bool missing_image =
        status.type() == fs::file_type::not_found || error == std::errc::no_such_file_or_directory;
    if (missing_image)
        return {}; // Contract 1's file-missing already excludes this pack.
    const bool regular_image = !error && fs::is_regular_file(status);
    if (!regular_image)
        throw std::runtime_error("regular image");
    const auto format = manifest.file_formats.find(image);
    const bool format_is_valid =
        format != manifest.file_formats.end() && format->second == "MW3H-v1";
    if (!format_is_valid)
        throw std::runtime_error("image format");
    const auto size = fs::file_size(file);
    std::array<unsigned char, 28> header{};
    std::ifstream stream(file, std::ios::binary);
    stream.read(reinterpret_cast<char *>(header.data()), header.size());
    const bool header_is_valid = stream.gcount() == static_cast<std::streamsize>(header.size()) &&
                                 std::memcmp(header.data(), "MW3H", 4) == 0;
    if (!header_is_valid)
        throw std::runtime_error("image header");
    const auto width = read_little_endian_uint32(header.data() + 4);
    const auto height = read_little_endian_uint32(header.data() + 8);
    const bool dimensions_are_valid = width >= 1 && width <= 8192 && height >= 1 && height <= 8192;
    if (!dimensions_are_valid)
        throw std::runtime_error("image dimensions");
    const float u0 = read_little_endian_float(header.data() + 12);
    const float v0 = read_little_endian_float(header.data() + 16);
    const float u1 = read_little_endian_float(header.data() + 20);
    const float v1 = read_little_endian_float(header.data() + 24);
    const bool coordinates_are_finite =
        std::isfinite(u0) && std::isfinite(v0) && std::isfinite(u1) && std::isfinite(v1);
    const bool crop_is_valid = 0 <= u0 && u0 < u1 && u1 <= 1 && 0 <= v0 && v0 < v1 && v1 <= 1;
    const bool coordinates_are_valid = coordinates_are_finite && crop_is_valid;
    if (!coordinates_are_valid)
        throw std::runtime_error("image UVs");
    const std::uint64_t decoded = static_cast<std::uint64_t>(width) * height * 4;
    if (size != decoded + header.size())
        throw std::runtime_error("image size");
    return decoded;
}
} // namespace

const std::vector<std::string> &hud_artwork_catalogue() {
    static const std::vector<std::string> names = {
        "compass/frame",
        "compass/tape",
        "coolant/frame",
        "damage/background/blue",
        "damage/background/green",
        "damage/background/red",
        "damage/ctorso/black",
        "damage/ctorso/blue",
        "damage/ctorso/green",
        "damage/ctorso/red",
        "damage/ctorso/yellow",
        "damage/head/black",
        "damage/head/blue",
        "damage/head/green",
        "damage/head/red",
        "damage/head/yellow",
        "damage/larm/black",
        "damage/larm/blue",
        "damage/larm/green",
        "damage/larm/red",
        "damage/larm/yellow",
        "damage/lleg/black",
        "damage/lleg/blue",
        "damage/lleg/green",
        "damage/lleg/red",
        "damage/lleg/yellow",
        "damage/ltorso/black",
        "damage/ltorso/blue",
        "damage/ltorso/green",
        "damage/ltorso/red",
        "damage/ltorso/yellow",
        "damage/rarm/black",
        "damage/rarm/blue",
        "damage/rarm/green",
        "damage/rarm/red",
        "damage/rarm/yellow",
        "damage/rleg/black",
        "damage/rleg/blue",
        "damage/rleg/green",
        "damage/rleg/red",
        "damage/rleg/yellow",
        "damage/rtorso/black",
        "damage/rtorso/blue",
        "damage/rtorso/green",
        "damage/rtorso/red",
        "damage/rtorso/yellow",
        "heat/arrow",
        "heat/bar",
        "heat/meter",
        "jump-fuel/frame",
        "radar/blip/mech/ally",
        "radar/blip/mech/enemy",
        "radar/blip/mech/other",
        "radar/blip/target/ally",
        "radar/blip/target/enemy",
        "radar/blip/target/other",
        "radar/blip/turret/ally",
        "radar/blip/turret/enemy",
        "radar/blip/turret/other",
        "radar/blip/vehicle/ally",
        "radar/blip/vehicle/enemy",
        "radar/blip/vehicle/other",
        "reticle/cant",
        "reticle/off",
        "reticle/on",
        "reticle/over",
        "speed/frame",
        "status/light/green",
        "status/light/red",
        "status/light/yellow",
        "target/arrow/ally/down",
        "target/arrow/ally/left",
        "target/arrow/ally/right",
        "target/arrow/ally/up",
        "target/arrow/enemy/down",
        "target/arrow/enemy/left",
        "target/arrow/enemy/right",
        "target/arrow/enemy/up",
        "target/arrow/other/down",
        "target/arrow/other/left",
        "target/arrow/other/right",
        "target/arrow/other/up",
        "waypoint/arrow/down",
        "waypoint/arrow/left",
        "waypoint/arrow/right",
        "waypoint/arrow/up",
        "waypoint/dock-arrow/down",
        "waypoint/dock-arrow/left",
        "waypoint/dock-arrow/right",
        "waypoint/dock-arrow/up",
        "waypoint/dock-icon",
        "waypoint/icon",
        "weapons/chain",
        "weapons/select",
        "zoom/cant",
        "zoom/off",
        "zoom/on",
        "zoom/over",
    };
    return names;
}

const std::map<std::string, std::string> &hud_artwork_native_names() {
    // Contract 4's catalogue table, transcribed literally: public name to the
    // native image name the game's HUD constructors request. The spelling
    // quirks (dmg_*_grn/yel/blk, hud_othererrow_*, the radar _sm suffix) are
    // the archive's own and stay here, not in the public names.
    static const std::map<std::string, std::string> names = {
        {"compass/tape", "hud_compass"},
        {"compass/frame", "hud_compass_frame"},
        {"speed/frame", "hud_speed_frame"},
        {"coolant/frame", "hud_coolant_frame"},
        {"jump-fuel/frame", "hud_fuel_frame"},
        {"heat/bar", "hud_heat_bar"},
        {"heat/meter", "hud_heat_meter"},
        {"heat/arrow", "lab_toggler_green"},
        {"reticle/on", "ret_on"},
        {"reticle/off", "ret_off"},
        {"reticle/over", "ret_over"},
        {"reticle/cant", "ret_cant"},
        {"zoom/off", "hud_zoomoff"},
        {"zoom/on", "hud_zoomon"},
        {"zoom/over", "hud_zoomover"},
        {"zoom/cant", "hud_zoomcant"},
        {"status/light/green", "hud_light_green"},
        {"status/light/yellow", "hud_light_yellow"},
        {"status/light/red", "hud_light_red"},
        {"weapons/select", "hud_weapon_select"},
        {"weapons/chain", "hud_weapon_chain"},
        {"damage/background/blue", "dmg_bg_blue"},
        {"damage/background/red", "dmg_bg_red"},
        {"damage/background/green", "dmg_bg_grn"},
        {"damage/head/blue", "dmg_head_blue"},
        {"damage/head/green", "dmg_head_grn"},
        {"damage/head/yellow", "dmg_head_yel"},
        {"damage/head/red", "dmg_head_red"},
        {"damage/head/black", "dmg_head_blk"},
        {"damage/ltorso/blue", "dmg_ltorso_blue"},
        {"damage/ltorso/green", "dmg_ltorso_grn"},
        {"damage/ltorso/yellow", "dmg_ltorso_yel"},
        {"damage/ltorso/red", "dmg_ltorso_red"},
        {"damage/ltorso/black", "dmg_ltorso_blk"},
        {"damage/rtorso/blue", "dmg_rtorso_blue"},
        {"damage/rtorso/green", "dmg_rtorso_grn"},
        {"damage/rtorso/yellow", "dmg_rtorso_yel"},
        {"damage/rtorso/red", "dmg_rtorso_red"},
        {"damage/rtorso/black", "dmg_rtorso_blk"},
        {"damage/ctorso/blue", "dmg_ctorso_blue"},
        {"damage/ctorso/green", "dmg_ctorso_grn"},
        {"damage/ctorso/yellow", "dmg_ctorso_yel"},
        {"damage/ctorso/red", "dmg_ctorso_red"},
        {"damage/ctorso/black", "dmg_ctorso_blk"},
        {"damage/larm/blue", "dmg_larm_blue"},
        {"damage/larm/green", "dmg_larm_grn"},
        {"damage/larm/yellow", "dmg_larm_yel"},
        {"damage/larm/red", "dmg_larm_red"},
        {"damage/larm/black", "dmg_larm_blk"},
        {"damage/rarm/blue", "dmg_rarm_blue"},
        {"damage/rarm/green", "dmg_rarm_grn"},
        {"damage/rarm/yellow", "dmg_rarm_yel"},
        {"damage/rarm/red", "dmg_rarm_red"},
        {"damage/rarm/black", "dmg_rarm_blk"},
        {"damage/lleg/blue", "dmg_lleg_blue"},
        {"damage/lleg/green", "dmg_lleg_grn"},
        {"damage/lleg/yellow", "dmg_lleg_yel"},
        {"damage/lleg/red", "dmg_lleg_red"},
        {"damage/lleg/black", "dmg_lleg_blk"},
        {"damage/rleg/blue", "dmg_rleg_blue"},
        {"damage/rleg/green", "dmg_rleg_grn"},
        {"damage/rleg/yellow", "dmg_rleg_yel"},
        {"damage/rleg/red", "dmg_rleg_red"},
        {"damage/rleg/black", "dmg_rleg_blk"},
        {"target/arrow/ally/left", "hud_allyarrow_left"},
        {"target/arrow/ally/right", "hud_allyarrow_right"},
        {"target/arrow/ally/up", "hud_allyarrow_up"},
        {"target/arrow/ally/down", "hud_allyarrow_down"},
        {"target/arrow/enemy/left", "hud_enarrow_left"},
        {"target/arrow/enemy/right", "hud_enarrow_right"},
        {"target/arrow/enemy/up", "hud_enarrow_up"},
        {"target/arrow/enemy/down", "hud_enarrow_down"},
        {"target/arrow/other/left", "hud_othererrow_left"},
        {"target/arrow/other/right", "hud_othererrow_right"},
        {"target/arrow/other/up", "hud_othererrow_up"},
        {"target/arrow/other/down", "hud_othererrow_down"},
        {"radar/blip/mech/ally", "hud_mech_ally_sm"},
        {"radar/blip/mech/enemy", "hud_mech_enemy_sm"},
        {"radar/blip/mech/other", "hud_mech_other_sm"},
        {"radar/blip/vehicle/ally", "hud_veh_ally_sm"},
        {"radar/blip/vehicle/enemy", "hud_veh_enemy_sm"},
        {"radar/blip/vehicle/other", "hud_veh_other_sm"},
        {"radar/blip/turret/ally", "hud_turret_ally_sm"},
        {"radar/blip/turret/enemy", "hud_turret_enemy_sm"},
        {"radar/blip/turret/other", "hud_turret_other_sm"},
        {"radar/blip/target/ally", "hud_target_ally_sm"},
        {"radar/blip/target/enemy", "hud_target_enemy_sm"},
        {"radar/blip/target/other", "hud_target_other_sm"},
        {"waypoint/icon", "hud_waypoint_icon"},
        {"waypoint/dock-icon", "hud_mfbwaypoint_icon"},
        {"waypoint/arrow/left", "hud_navarrow_left"},
        {"waypoint/arrow/right", "hud_navarrow_right"},
        {"waypoint/arrow/up", "hud_navarrow_up"},
        {"waypoint/arrow/down", "hud_navarrow_down"},
        {"waypoint/dock-arrow/left", "hud_mfbarrow_left"},
        {"waypoint/dock-arrow/right", "hud_mfbarrow_right"},
        {"waypoint/dock-arrow/up", "hud_mfbarrow_up"},
        {"waypoint/dock-arrow/down", "hud_mfbarrow_down"},
    };
    return names;
}

bool is_named_hud_binding(const PackVisual &visual) {
    const auto *profile = visual.options.get("hud_profile");
    const bool supported_profile =
        profile && profile->kind == zutl_json::Value::String && profile->text == "modular-hud-v1";
    return visual.kind == "ui" && visual.target == "game:mw3" && supported_profile;
}

HudRegistry read_hud_registry(const std::string &folder, const PackManifest &manifest, size_t index,
                              const HudReadOptions &options) {
    HudRegistry result;
    result.binding_index = index;
    const bool binding_is_readable = manifest.usable() && index < manifest.visuals.size() &&
                                     is_named_hud_binding(manifest.visuals[index]);
    if (!binding_is_readable)
        return result;
    const auto binding = manifest.visuals[index].files.find("registry");
    if (binding == manifest.visuals[index].files.end())
        return result;
    const auto &registry = binding->second;
    const fs::path root = fs::u8path(folder);
    const fs::path path = root / fs::u8path(registry);
    const std::string installed_folder = content_io::utf8(pack_folder_entry(root).filename());
    const HudSource source{manifest.id, std::nullopt, installed_folder};
    const auto reject_registry = [&](const char *code, const char *message) {
        result.problems.push_back(registry_problem(source, code, message, registry));
        return result;
    };
    const bool registry_is_declared =
        manifest.file_bytes.count(registry) && pack_relative_path_valid(registry);
    if (!registry_is_declared)
        return result; // Manifest admission owns these diagnostics.
    Json document;
    try {
        refuse_links(root, registry, options.budget);
        std::error_code error;
        const bool regular_file = fs::is_regular_file(path, error);
        const bool readable_file_type = !error && regular_file;
        if (!readable_file_type)
            return reject_registry("hud-registry-invalid",
                                   "The HUD registry is not a readable file.");
        const auto limit = std::min(options.registry_limit, kHudRegistryLimit);
        const auto admitted_bytes = fs::file_size(path, error);
        if (error)
            return reject_registry("hud-registry-invalid", "The HUD registry size cannot be read.");
        if (admitted_bytes > limit)
            return reject_registry("hud-limit-exceeded",
                                   "The HUD registry exceeds its byte limit.");
        if (admitted_bytes != manifest.file_bytes.at(registry))
            return reject_registry("hud-registry-invalid",
                                   "The HUD registry changed after admission.");
        std::string text;
        std::string read_error;
        const bool read_succeeded =
            content_io::read_text(path, limit, &text, &read_error, options.budget);
        const auto final_bytes = fs::file_size(path, error);
        const bool exceeds_limit = !error && final_bytes > limit;
        if (exceeds_limit)
            return reject_registry("hud-limit-exceeded",
                                   "The HUD registry exceeds its byte limit.");
        const bool stable_read = read_succeeded && !error && final_bytes == admitted_bytes &&
                                 text.size() == admitted_bytes;
        if (!stable_read)
            return reject_registry("hud-registry-invalid",
                                   "The HUD registry cannot be read unchanged.");
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0)
            return reject_registry("hud-registry-invalid",
                                   "The HUD registry must be UTF-8 JSON without a BOM.");
        bool duplicate = false;
        std::vector<std::set<std::string>> keys;
        document = Json::parse(text, [&](int depth, Json::parse_event_t event, Json &value) {
            if (depth > 64)
                throw std::runtime_error("depth");
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            if (event == Json::parse_event_t::key) {
                const bool first_occurrence = keys.back().insert(value.get<std::string>()).second;
                if (!first_occurrence)
                    duplicate = true;
            }
            if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            return true;
        });
        if (duplicate)
            return reject_registry("hud-registry-invalid",
                                   "The HUD registry repeats an object key.");
    } catch (const content_io::Limit &) {
        throw;
    } catch (const std::exception &) {
        return reject_registry(
            "hud-registry-invalid",
            "The HUD registry is not bounded, valid JSON in regular in-pack files.");
    }
    // Version/profile faults take precedence over shape faults for future registries.
    if (document.is_object()) {
        const bool version_supported =
            !document.contains("schema_version") ||
            (document["schema_version"].is_number_integer() && document["schema_version"] == 1);
        const bool profile_supported =
            !document.contains("profile") || document["profile"] == "modular-hud-v1";
        const bool registry_supported = version_supported && profile_supported;
        if (!registry_supported)
            return reject_registry("hud-registry-unsupported",
                                   "The HUD registry version or profile is unsupported.");
    }
    const bool registry_shape_is_valid =
        exact_fields(document, {"schema_version", "profile", "artwork"}) &&
        document["artwork"].is_array() && !document["artwork"].empty() &&
        document["artwork"].size() <= hud_artwork_catalogue().size();
    if (!registry_shape_is_valid)
        return reject_registry("hud-registry-invalid",
                               "The HUD registry fields or record count are invalid.");
    for (const auto &record : document["artwork"]) {
        const bool record_shape_is_valid = exact_fields(record, {"name", "image"}) &&
                                           record["name"].is_string() &&
                                           record["image"].is_string();
        if (!record_shape_is_valid)
            return reject_registry("hud-registry-invalid",
                                   "A HUD artwork record has invalid fields or types.");
    }
    std::set<std::string> names;
    bool duplicate_name = false;
    for (const auto &record : document["artwork"]) {
        result.records.push_back(
            {record["name"].get<std::string>(), record["image"].get<std::string>()});
        const bool first_name = names.insert(result.records.back().name).second;
        if (!first_name)
            duplicate_name = true;
    }
    std::sort(result.records.begin(), result.records.end(),
              [](const auto &left, const auto &right) { return left.name < right.name; });
    if (duplicate_name) {
        // The contract excludes the binding, so none of its records enter inventory.
        result.records.clear();
        return reject_registry("hud-artwork-duplicate",
                               "The HUD registry repeats an artwork name.");
    }
    result.valid = true;
    for (auto &record : result.records) {
        if (!std::binary_search(hud_artwork_catalogue().begin(), hud_artwork_catalogue().end(),
                                record.name)) {
            result.problems.push_back(
                registry_problem(source, "hud-name-unknown",
                                 "The HUD artwork name is not in the catalogue.", registry));
            continue;
        }
        if (!options.check_image_headers) {
            const auto path = fs::u8path(record.image);
            const auto format = manifest.file_formats.find(record.image);
            const bool metadata_valid = pack_relative_path_valid(record.image) &&
                                        path.extension() == ".rgba" &&
                                        path.filename() != ".rgba" &&
                                        manifest.file_bytes.count(record.image) != 0 &&
                                        format != manifest.file_formats.end() &&
                                        format->second == "MW3H-v1";
            if (metadata_valid) {
                record.valid = true;
                record.decoded_bytes = 0;
            } else {
                result.problems.push_back(registry_problem(
                    source, "hud-resource-invalid",
                    "The HUD image path, declaration, header or size is invalid.", registry));
            }
            continue;
        }
        try {
            const auto bytes = image_bytes(root, manifest, record.image, options.budget);
            if (bytes) {
                record.valid = true;
                record.decoded_bytes = *bytes;
            }
        } catch (const content_io::Limit &) {
            throw;
        } catch (const std::exception &) {
            result.problems.push_back(registry_problem(
                source, "hud-resource-invalid",
                "The HUD image path, declaration, header or size is invalid.", registry));
        }
    }
    return result;
}
} // namespace mech3
