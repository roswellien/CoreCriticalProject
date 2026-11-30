#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>

#include <nlohmann-json/json.hpp>

#include "platform/sha256.hpp"
#include "upgrades/hud/hud_records.h"
#include "upgrades/mods/content_io.h"

#if defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#endif

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace mech3;
const fs::path examples = fs::path(MW3_SOURCE_DIR).parent_path().parent_path() / "tests/fixtures/packs";
std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void put(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::vector<std::string> codes(const std::vector<ContentProblem> &problems) {
    std::vector<std::string> found;
    for (const auto &problem : problems) {
        found.push_back(problem.code);
        EXPECT(problem.severity == (problem.code == "hud-shadowed" || problem.code == "hud-mode-original" ? "warning" : "error"));
    }
    return found;
}
std::string image(unsigned width = 2, unsigned height = 2,
                  std::array<float, 4> uv = {0, 0, 1, 1}) {
    std::string bytes = "MW3H";
    const auto word = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<char>(value >> shift));
    };
    word(width);
    word(height);
    for (float value : uv) {
        std::uint32_t bits;
        std::memcpy(&bits, &value, 4);
        word(bits);
    }
    // Malformed large dimensions need only a small test file.
    if (width <= 8192 && height <= 8192 && static_cast<uint64_t>(width) * height <= 16)
        bytes.append(width * height * 4, '\0');
    return bytes;
}
struct HudFixture {
    const fs::path root = fs::path(MW3_TEST_TMP) / "hud-records";
    const fs::path pack = root / "example-named-hud";
    Json manifest, registry;
    HudFixture() {
        fs::remove_all(root);
        fs::create_directories(root);
        fs::copy(examples / "valid/hud-named-artwork", pack, fs::copy_options::recursive);
        manifest = Json::parse(read(pack / "pack.json"));
        // Fixture's id is authoritative; source directory labels are not ids.
        if (manifest["id"] != pack.filename().generic_string()) {
            manifest["id"] = pack.filename().generic_string();
        }
        registry = Json::parse(read(pack / "ui/hud.json"));
    }
    void save(const std::optional<std::string> &raw = {}) {
        put(pack / "ui/hud.json", raw ? *raw : registry.dump());
        Json table = Json::object();
        for (const auto &entry : fs::recursive_directory_iterator(pack)) {
            if (!entry.is_regular_file() || entry.path().filename() == "pack.json")
                continue;
            const auto relative = entry.path().lexically_relative(pack).generic_string();
            const auto text = read(entry.path());
            platform::integrity::Sha256 hash;
            hash.update(text.data(), text.size());
            table[relative] = {{"bytes", text.size()}, {"sha256", hash.hex()}};
            if (entry.path().extension() == ".rgba")
                table[relative]["format"] = "MW3H-v1";
        }
        manifest["files"] = table;
        put(pack / "pack.json", manifest.dump());
    }
    HudPack load(size_t registry_limit = kHudRegistryLimit) const {
        HudPack result;
        result.manifest = read_pack_manifest(pack.generic_string());
        if (result.manifest.usable())
            for (size_t i = 0; i < result.manifest.visuals.size(); ++i)
                if (is_named_hud_binding(result.manifest.visuals[i]))
                    result.registries.push_back(read_hud_registry(pack.generic_string(), result.manifest, i, {registry_limit}));
        return result;
    }
    std::vector<std::string> check(size_t registry_limit = kHudRegistryLimit) const {
        const auto result = load(registry_limit);
        auto found = codes(result.manifest.problems);
        for (const auto &registry : result.registries) {
            auto extra = codes(registry.problems);
            found.insert(found.end(), extra.begin(), extra.end());
        }
        return found;
    }
};
const HudArtworkResolution &row(const HudResolution &result, const std::string &name) {
    const auto found = std::find_if(result.artwork.begin(), result.artwork.end(), [&](const auto &item) { return item.name == name; });
    if (found == result.artwork.end())
        throw std::runtime_error("missing catalogue row");
    return *found;
}
HudPack named_pack(const std::string &id, std::vector<HudRecord> records) {
    HudPack pack;
    pack.manifest.id = id;
    pack.manifest.visuals.resize(1);
    pack.manifest.visuals[0].kind = "ui";
    pack.manifest.visuals[0].target = "game:mw3";
    zutl_json::parse("{\"hud_profile\":\"modular-hud-v1\"}", &pack.manifest.visuals[0].options, &pack.manifest.name);
    pack.registries.push_back({0, true, std::move(records), {}});
    return pack;
}
PackVisualsSelection select(std::vector<std::string> ids) {
    PackVisualsSelection selection;
    selection.present = true;
    selection.ids = std::move(ids);
    return selection;
}
std::string signature(const HudResolution &result) {
    Json value;
    value["bytes"] = result.decoded_bytes;
    for (const auto &entry : result.artwork) {
        Json item = {{"name", entry.name}};
        for (const auto &candidate : entry.candidates)
            item["candidates"].push_back({candidate.pack_id, candidate.binding_index, candidate.valid, candidate.selected, candidate.reason});
        if (entry.named_winner)
            item["winner"] = {entry.named_winner->pack_id, entry.named_winner->binding_index};
        value["artwork"].push_back(item);
    }
    for (const auto &problem : result.problems)
        value["problems"].push_back({problem.code, problem.severity, problem.message, problem.file});
    return value.dump();
}
} // namespace

TEST(hud_records_catalogue_matches_schema) {
    const auto schema = Json::parse(read(examples.parent_path().parent_path().parent_path() / "docs/packs/schemas/hud-artwork-v1.schema.json"));
    auto expected = schema["$defs"]["artwork_name"]["enum"].get<std::vector<std::string>>();
    std::sort(expected.begin(), expected.end());
    EXPECT(expected.size() == 98);
    EXPECT(expected == hud_artwork_catalogue());
}

TEST(hud_records_shared_fixtures_match_expected_codes) {
    const auto expected = Json::parse(read(examples / "expected.json"));
    const fs::path root = fs::path(MW3_TEST_TMP) / "hud-fixtures";
    fs::remove_all(root);
    fs::create_directories(root);
    for (const auto &category : {"valid", "broken"}) {
        for (const auto &entry : fs::directory_iterator(examples / category)) {
            const auto label = entry.path().filename().generic_string();
            if (label.find("hud") == std::string::npos && label != "visuals-only")
                continue;
            const auto manifest = Json::parse(read(entry.path() / "pack.json"));
            const auto folder = root / manifest["id"].get<std::string>();
            fs::remove_all(folder);
            fs::copy(entry.path(), folder, fs::copy_options::recursive);
            const auto pack = read_pack_manifest(folder.generic_string(), {true});
            auto actual = codes(pack.problems);
            if (pack.usable())
                for (size_t i = 0; i < pack.visuals.size(); ++i) {
                    const auto registry = read_hud_registry(folder.generic_string(), pack, i);
                    const auto extra = codes(registry.problems);
                    actual.insert(actual.end(), extra.begin(), extra.end());
                }
            std::vector<std::string> want;
            if (std::string(category) == "broken")
                want.push_back(expected["broken"][label]["code"].get<std::string>());
            if (actual != want)
                std::printf("HUD fixture %s actual=%s expected=%s\n", label.c_str(), Json(actual).dump().c_str(), Json(want).dump().c_str());
            EXPECT(actual == want);
        }
    }
}

TEST(hud_records_typed_binding_order_and_closed_shape) {
    HudFixture fixture;
    const auto original = fixture.manifest["visuals"][1];
    for (const auto &profile : std::vector<Json>{"future", nullptr, false, 1, Json::array(), Json::object()}) {
        fixture.manifest["visuals"][1] = {{"options", {{"hud_profile", profile}, {"extra", true}}}, {"target", 3}, {"lod", 99}};
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-profile-unsupported"});
    }
    for (const auto &change : std::vector<Json>{ {{"kind", "music"}}, {{"lod", 0}}, {{"name", "x"}}, {{"files", Json::object()}}, {{"target", "world:c1"}}, {{"needs_gameplay", "yes"}}, {{"extra", true}}, {{"options", {{"hud_profile", "modular-hud-v1"}, {"extra", true}}}} }) {
        fixture.manifest["visuals"][1] = original;
        fixture.manifest["visuals"][1].update(change);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-binding-invalid"});
    }
    for (const auto &missing : {"kind", "target", "files"}) {
        fixture.manifest["visuals"][1] = original;
        fixture.manifest["visuals"][1].erase(missing);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-binding-invalid"});
    }
    fixture.manifest["visuals"][1] = original;
    fixture.manifest["visuals"].push_back(original);
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"visual-duplicate-binding"});
}

TEST(hud_records_registry_order_json_shape_and_limits) {
    HudFixture fixture;
    const auto original = fixture.registry;
    for (const auto &raw : {"{\"schema_version\":2,\"pieces\":[]}", "{\"profile\":\"future\",\"artwork\":[]}", "{\"schema_version\":true}", "{\"schema_version\":1.0}"}) {
        fixture.save(raw);
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-unsupported"});
    }
    std::vector<std::string> invalid = {"[]", "{}", "{", "{\"profile\":\"modular-hud-v1\",\"profile\":\"modular-hud-v1\"}", "{\"a\":NaN}", "{\"a\":Infinity}", "{\"a\":-Infinity}", std::string(1, static_cast<char>(255)), std::string(100, '[') + std::string(100, ']')};
    for (const auto &raw : invalid) {
        fixture.save(raw);
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    }
    for (const auto &change : std::vector<Json>{ {{"pieces", Json::array()}}, {{"elements", Json::array()}}, {{"artwork", Json::array()}}, {{"artwork", {{{"name", 3}, {"image", "a.rgba"}}}}}, {{"artwork", {{{"name", "unknown"}, {"image", "x"}, {"extra", 1}}}}} }) {
        fixture.registry = original;
        fixture.registry.update(change);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    }
    fixture.registry = original;
    fixture.registry["artwork"] = {{{"name", "unknown"}, {"image", "missing"}}, {{"name", "unknown"}, {"image", "missing"}}};
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"hud-artwork-duplicate"});
    fixture.registry = original;
    fixture.save();
    const auto bytes = read(fixture.pack / "ui/hud.json").size();
    EXPECT(fixture.check(bytes).empty());
    EXPECT(fixture.check(bytes - 1) == std::vector<std::string>{"hud-limit-exceeded"});
    fixture.save(std::string(101, '!'));
    EXPECT(fixture.check(100) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_records_image_header_faults_and_dotted_directory) {
    HudFixture fixture;
    std::vector<std::string> faults = {"short", "XXXX" + image().substr(4), image(0, 2), image(2, 0), image(8193, 2), image(2, 8193), image().substr(0, 43), image() + "x"};
    for (size_t component = 0; component < 4; ++component)
        for (const float value : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
            std::array<float, 4> uv = {0, 0, 1, 1};
            uv[component] = value;
            faults.push_back(image(2, 2, uv));
        }
    for (const auto &uv : std::vector<std::array<float, 4>>{{-.1f, 0, 1, 1}, {0, -.1f, 1, 1}, {0, 0, 1.1f, 1}, {0, 0, 1, 1.1f}, {.5f, 0, .5f, 1}, {0, .5f, 1, .5f}, {.7f, 0, .3f, 1}, {0, .7f, 1, .3f}})
        faults.push_back(image(2, 2, uv));
    for (const auto &bytes : faults) {
        put(fixture.pack / "ui/compass-frame.rgba", bytes);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    }
    put(fixture.pack / "ui/compass-frame.rgba", image(1, 1, {.25f, .25f, .75f, .75f}));
    put(fixture.pack / "ui/v1.2/heat.rgba", image());
    fixture.registry["artwork"][1]["image"] = "ui/v1.2/heat.rgba";
    fixture.save();
    EXPECT(fixture.check().empty());
    fs::remove(fixture.pack / "ui/compass-frame.rgba");
    auto manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(codes(manifest.problems) == std::vector<std::string>{"file-missing"});
    EXPECT(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems.empty());
}

TEST(hud_resolver_selection_fallback_original_and_determinism) {
    auto a = named_pack("a", {{"heat/bar", "a.rgba", true, 16}});
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    auto c = named_pack("c", {{"heat/bar", "c.rgba", true, 4}});
    auto result = resolve_hud_records({c, a, b}, select({"a", "b", "c"}), HudMode::core_critical);
    EXPECT(result.decoded_bytes == 24);
    EXPECT(row(result, "heat/bar").named_winner->pack_id == "a");
    EXPECT(row(result, "heat/bar").candidates[1].reason == "shadowed");
    EXPECT(row(result, "heat/bar").candidates[2].reason == "shadowed");
    EXPECT(codes(result.problems) == std::vector<std::string>({"hud-shadowed", "hud-shadowed"}));
    EXPECT(signature(result) == signature(resolve_hud_records({b, c, a}, select({"a", "b", "c"}), HudMode::core_critical)));
    a.registries[0].records[0].valid = false;
    result = resolve_hud_records({a, b}, select({"a", "b"}), HudMode::core_critical);
    EXPECT(row(result, "heat/bar").named_winner->pack_id == "b");
    EXPECT(row(result, "heat/bar").candidates[0].reason == "invalid");
    EXPECT(result.decoded_bytes == 4);
    a.registries[0].records[0].valid = true;
    a.manifest.visuals[0].needs_gameplay = true;
    result = resolve_hud_records({a, b, c}, select({"a", "b"}), HudMode::core_critical);
    EXPECT(result.decoded_bytes == 4);
    EXPECT(row(result, "heat/bar").candidates[0].pack_id == "b");
    EXPECT(row(result, "heat/bar").candidates[1].reason == "not-selected");
    EXPECT(row(result, "heat/bar").candidates[2].reason == "not-selected");
    result = resolve_hud_records({a, b, c}, select({"a", "b"}), HudMode::original, {20});
    EXPECT(result.decoded_bytes == 0);
    EXPECT(!row(result, "heat/bar").named_winner);
    EXPECT(row(result, "heat/bar").candidates[0].reason == "original");
    EXPECT(row(result, "heat/bar").candidates[1].reason == "not-selected");
    EXPECT(codes(result.problems) == std::vector<std::string>{"hud-mode-original"});
    a.registries[0].records[0].valid = false;
    result = resolve_hud_records({a, b}, select({"a", "b"}), HudMode::original);
    EXPECT(row(result, "heat/bar").candidates[0].reason == "original");
    EXPECT(row(result, "heat/bar").candidates[1].reason == "invalid");
    result = resolve_hud_records({a, b}, {}, HudMode::core_critical);
    EXPECT(result.decoded_bytes == 0);
    EXPECT(!row(result, "heat/bar").named_winner);
    EXPECT(row(result, "heat/bar").candidates[1].reason == "not-selected");
}

TEST(hud_resolver_budget_name_order_shared_image_and_pack_legacy_order) {
    auto a = named_pack("a", {{"heat/meter", "small.rgba", true, 4}, {"heat/bar", "other.rgba", true, 4}, {"coolant/frame", "big.rgba", true, 16}, {"compass/frame", "small.rgba", true, 4}});
    auto result = resolve_hud_records({a}, select({"a"}), HudMode::core_critical, {}, 8);
    EXPECT(result.decoded_bytes == 8);
    EXPECT(codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
    EXPECT(!row(result, "coolant/frame").named_winner);
    EXPECT(row(result, "heat/bar").named_winner.has_value());
    EXPECT(row(result, "heat/meter").named_winner.has_value());
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    a = named_pack("a", {{"compass/frame", "a.rgba", true, 4}});
    HudLegacyBudget legacy{4, {{"a", {{"a.rgba", 4}, {"legacy.rgba", 4}}}}};
    result = resolve_hud_records({b, a}, select({"a", "b"}), HudMode::core_critical, legacy, 12);
    EXPECT(result.decoded_bytes == 12);
    EXPECT(!row(result, "heat/bar").named_winner);
    EXPECT(codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_records_paths_and_links_are_refused_before_image_read) {
    HudFixture fixture;
    const auto original = fixture.registry;
    for (const auto &path : {"../outside.rgba", "C:/outside.rgba", "ui/CON.rgba", "ui/.rgba", "ui/x.RGBA", "ui//x.rgba", "ui/./x.rgba", "ui/../x.rgba", "ui/no.rgba"}) {
        fixture.registry = original;
        fixture.registry["artwork"][0]["image"] = path;
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    }
    fixture.registry = original;
    put(fixture.pack / "ui/alias/frame.rgba", image());
    fixture.registry["artwork"][0]["image"] = "ui/alias/frame.rgba";
    fixture.save();
    const auto manifest = fixture.load().manifest;
    const auto alias = fixture.pack / "ui/alias";
    const auto target = fixture.root / "target";
    fs::rename(alias, target);
#if defined(_WIN32)
    const auto command = "mklink /J \"" + alias.string() + "\" \"" + target.string() + "\" >nul";
    const bool linked = std::system(command.c_str()) == 0;
#else
    std::error_code error;
    fs::create_directory_symlink(target, alias, error);
    const bool linked = !error;
#endif
    if (!linked) {
        std::printf("SKIP HUD directory link: this environment cannot create a junction/symlink.\n");
        return;
    }
    struct Unlink {
        fs::path path;
        ~Unlink() {
#if defined(_WIN32)
            RemoveDirectoryW(path.c_str());
#else
            std::error_code error;
            fs::remove(path, error);
#endif
        }
    } unlink{alias};
    EXPECT(codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-resource-invalid"});
    const auto declared = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(!declared.usable());
    EXPECT(read(target / "frame.rgba") == image());
}

TEST(hud_records_linked_registry_and_image_leaf) {
    HudFixture fixture;
    fixture.save();
    const auto manifest = fixture.load().manifest;
    const auto registry = fixture.pack / "ui/hud.json";
    const auto original = read(registry);
    put(fixture.root / "other.json", original);
    fs::remove(registry);
    std::error_code error;
    fs::create_symlink(fixture.root / "other.json", registry, error);
    if (error) {
        std::printf("SKIP HUD file symbolic links: %s\n", error.message().c_str());
        put(registry, original);
        return;
    }
    EXPECT(codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
    fs::remove(registry);
    put(registry, original);
    const auto leaf = fixture.pack / "ui/compass-frame.rgba";
    fs::remove(leaf);
    fs::create_symlink(fixture.pack / "ui/heat-meter.rgba", leaf, error);
    if (error) {
        std::printf("SKIP HUD image symbolic link: %s\n", error.message().c_str());
        return;
    }
    EXPECT(codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-resource-invalid"});
    fs::remove(leaf);
}

TEST(hud_records_reader_errors_fall_through_and_binding_faults_do_not_escape) {
    HudFixture fixture;
    fixture.registry["artwork"] = {{{"name", "heat/bar"}, {"image", "ui/no.rgba"}},
                                     {{"name", "compass/frame"}, {"image", "ui/compass-frame.rgba"}},
                                     {{"name", "unknown"}, {"image", "ui/no.rgba"}}};
    fixture.save();
    auto a = fixture.load();
    EXPECT(a.manifest.usable());
    EXPECT(a.registries[0].valid);
    EXPECT(codes(a.registries[0].problems) == std::vector<std::string>({"hud-resource-invalid", "hud-name-unknown"}));
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    auto result = resolve_hud_records({b, a}, select({a.manifest.id, "b"}), HudMode::core_critical);
    EXPECT(row(result, "heat/bar").named_winner->pack_id == "b");
    EXPECT(row(result, "compass/frame").named_winner->pack_id == a.manifest.id);
    EXPECT(result.decoded_bytes == 20);
    fixture.manifest["visuals"][1]["options"]["hud_profile"] = "future";
    fixture.save();
    const auto invalid_manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(!invalid_manifest.usable());
    EXPECT(read_hud_registry(fixture.pack.generic_string(), invalid_manifest, 1).records.empty());
}
