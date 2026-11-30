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

ContentProblem fault(const char *code, const char *message, const std::string &file) {
    return {code, "error", message, file};
}
bool exact_fields(const Json &value, const std::set<std::string> &names) {
    if (!value.is_object() || value.size() != names.size())
        return false;
    for (auto it = value.begin(); it != value.end(); ++it)
        if (!names.count(it.key()))
            return false;
    return true;
}
// Inspect every component, including the pack root. Lexical policy is checked
// first; canonical containment is additional protection against redirected paths.
void refuse_links(const fs::path &root, const std::string &relative, content_io::Budget *budget) {
    fs::path at = root;
    if (content_io::is_link(at))
        throw std::runtime_error("link");
    for (const auto &part : fs::u8path(relative)) {
        if (budget)
            budget->metadata();
        at /= part;
        if (content_io::is_link(at))
            throw std::runtime_error("link");
    }
    const auto canonical_root = fs::weakly_canonical(root);
    const auto canonical_file = fs::weakly_canonical(at);
    auto root_part = canonical_root.begin();
    auto file_part = canonical_file.begin();
    for (; root_part != canonical_root.end(); ++root_part, ++file_part)
        if (file_part == canonical_file.end() || *root_part != *file_part)
            throw std::runtime_error("containment");
}
std::uint32_t word(const unsigned char *bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}
float real(const unsigned char *bytes) {
    const auto bits = word(bytes);
    float value;
    static_assert(sizeof value == sizeof bits);
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
std::optional<std::uint64_t> image_bytes(const fs::path &root, const PackManifest &manifest,
                                        const std::string &image, content_io::Budget *budget) {
    // The schema allows dots in directory names, but requires a nonempty file stem.
    const auto path = fs::u8path(image);
    if (!pack_relative_path_valid(image) || path.extension() != ".rgba" ||
        path.filename() == ".rgba" || !manifest.file_bytes.count(image))
        throw std::runtime_error("image path");
    refuse_links(root, image, budget);
    const auto file = root / path;
    std::error_code error;
    const auto status = fs::status(file, error);
    if (status.type() == fs::file_type::not_found || error == std::errc::no_such_file_or_directory)
        return {}; // Contract 1's file-missing already excludes this pack.
    if (error || !fs::is_regular_file(status))
        throw std::runtime_error("regular image");
    const auto format = manifest.file_formats.find(image);
    if (format == manifest.file_formats.end() || format->second != "MW3H-v1")
        throw std::runtime_error("image format");
    const auto size = fs::file_size(file);
    std::array<unsigned char, 28> header{};
    std::ifstream stream(file, std::ios::binary);
    stream.read(reinterpret_cast<char *>(header.data()), header.size());
    if (stream.gcount() != static_cast<std::streamsize>(header.size()) ||
        std::memcmp(header.data(), "MW3H", 4) != 0)
        throw std::runtime_error("image header");
    const auto width = word(header.data() + 4), height = word(header.data() + 8);
    if (width < 1 || width > 8192 || height < 1 || height > 8192)
        throw std::runtime_error("image dimensions");
    const float u0 = real(header.data() + 12), v0 = real(header.data() + 16);
    const float u1 = real(header.data() + 20), v1 = real(header.data() + 24);
    if (!std::isfinite(u0) || !std::isfinite(v0) || !std::isfinite(u1) || !std::isfinite(v1) ||
        !(0 <= u0 && u0 < u1 && u1 <= 1 && 0 <= v0 && v0 < v1 && v1 <= 1))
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

bool is_named_hud_binding(const PackVisual &visual) {
    const auto *profile = visual.options.get("hud_profile");
    return visual.kind == "ui" && visual.target == "game:mw3" && profile &&
           profile->kind == zutl_json::Value::String && profile->text == "modular-hud-v1";
}

HudRegistry read_hud_registry(const std::string &folder, const PackManifest &manifest,
                              size_t index, const HudReadOptions &options) {
    HudRegistry result;
    result.binding_index = index;
    if (!manifest.usable() || index >= manifest.visuals.size() || !is_named_hud_binding(manifest.visuals[index]))
        return result;
    const auto binding = manifest.visuals[index].files.find("registry");
    if (binding == manifest.visuals[index].files.end())
        return result;
    const auto &registry = binding->second;
    const fs::path root = fs::u8path(folder), path = root / fs::u8path(registry);
    const auto fail = [&](const char *code, const char *message) {
        result.problems.push_back(fault(code, message, registry));
        return result;
    };
    if (!manifest.file_bytes.count(registry) || !pack_relative_path_valid(registry))
        return result; // Manifest admission owns these diagnostics.
    Json document;
    try {
        refuse_links(root, registry, options.budget);
        std::error_code error;
        if (!fs::is_regular_file(path, error))
            return result; // File-table check already reports the missing registry.
        const auto limit = std::min(options.registry_limit, kHudRegistryLimit);
        if (fs::file_size(path) > limit)
            return fail("hud-limit-exceeded", "The HUD registry exceeds its byte limit.");
        std::string text, why;
        if (!content_io::read_text(path, limit, &text, &why, options.budget)) {
            if (why.find("exceeds") != std::string::npos)
                return fail("hud-limit-exceeded", "The HUD registry exceeds its byte limit.");
            return fail("hud-registry-invalid", "The HUD registry cannot be read.");
        }
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0)
            return fail("hud-registry-invalid", "The HUD registry must be UTF-8 JSON without a BOM.");
        bool duplicate = false;
        std::vector<std::set<std::string>> keys;
        document = Json::parse(text, [&](int depth, Json::parse_event_t event, Json &value) {
            if (depth > 64)
                throw std::runtime_error("depth");
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            if (event == Json::parse_event_t::key && !keys.back().insert(value.get<std::string>()).second)
                duplicate = true;
            if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            return true;
        });
        if (duplicate)
            return fail("hud-registry-invalid", "The HUD registry repeats an object key.");
    } catch (const content_io::Limit &) {
        throw;
    } catch (const std::exception &) {
        return fail("hud-registry-invalid", "The HUD registry is not bounded, valid JSON in regular in-pack files.");
    }
    if (document.is_object() &&
        ((document.contains("schema_version") &&
          (!document["schema_version"].is_number_integer() || document["schema_version"] != 1)) ||
         (document.contains("profile") && document["profile"] != "modular-hud-v1")))
        return fail("hud-registry-unsupported", "The HUD registry version or profile is unsupported.");
    if (!exact_fields(document, {"schema_version", "profile", "artwork"}) ||
        !document["artwork"].is_array() || document["artwork"].empty() || document["artwork"].size() > 98)
        return fail("hud-registry-invalid", "The HUD registry fields or record count are invalid.");
    for (const auto &record : document["artwork"])
        if (!exact_fields(record, {"name", "image"}) || !record["name"].is_string() || !record["image"].is_string())
            return fail("hud-registry-invalid", "A HUD artwork record has invalid fields or types.");
    std::set<std::string> names;
    bool duplicate_name = false;
    for (const auto &record : document["artwork"]) {
        result.records.push_back({record["name"].get<std::string>(), record["image"].get<std::string>()});
        duplicate_name = !names.insert(result.records.back().name).second || duplicate_name;
    }
    std::sort(result.records.begin(), result.records.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
    if (duplicate_name)
        return fail("hud-artwork-duplicate", "The HUD registry repeats an artwork name.");
    result.valid = true;
    for (auto &record : result.records) {
        if (!std::binary_search(hud_artwork_catalogue().begin(), hud_artwork_catalogue().end(), record.name)) {
            result.problems.push_back(fault("hud-name-unknown", "The HUD artwork name is not in the catalogue.", registry));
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
            result.problems.push_back(fault("hud-resource-invalid", "The HUD image path, declaration, header or size is invalid.", registry));
        }
    }
    return result;
}
} // namespace mech3
