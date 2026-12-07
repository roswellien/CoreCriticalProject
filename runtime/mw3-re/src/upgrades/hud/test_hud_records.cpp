#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
#endif

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace mech3;
const fs::path examples =
    fs::path(MW3_SOURCE_DIR).parent_path().parent_path() / "tests/fixtures/packs";
std::string read_file_text(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void write_file_text(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::vector<std::string> problem_codes(const std::vector<ContentProblem> &problems) {
    std::vector<std::string> found;
    for (const auto &problem : problems) {
        found.push_back(problem.code);
        const bool warning_is_expected =
            problem.code == "hud-shadowed" || problem.code == "hud-mode-original";
        EXPECT(problem.severity == (warning_is_expected ? "warning" : "error"));
        EXPECT(problem.message.find(MW3_TEST_TMP) == std::string::npos);
        EXPECT(problem.message.find("C:/private") == std::string::npos);
    }
    return found;
}
std::vector<std::string> problem_codes(const std::vector<HudProblem> &problems) {
    std::vector<ContentProblem> content_problems;
    for (const auto &problem : problems)
        content_problems.push_back(problem.problem);
    return problem_codes(content_problems);
}
std::string make_image_bytes(unsigned width = 2, unsigned height = 2,
                             std::array<float, 4> uv = {0, 0, 1, 1}) {
    std::string bytes = "MW3H";
    const auto append_little_endian_uint32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<char>(value >> shift));
    };
    append_little_endian_uint32(width);
    append_little_endian_uint32(height);
    for (float value : uv) {
        std::uint32_t bits;
        std::memcpy(&bits, &value, 4);
        append_little_endian_uint32(bits);
    }
    // Malformed large dimensions need only a small test file.
    const bool small_fixture =
        width <= 8192 && height <= 8192 && static_cast<std::uint64_t>(width) * height <= 16;
    if (small_fixture)
        bytes.append(width * height * 4, '\0');
    return bytes;
}
struct HudFixture {
    const fs::path root = fs::path(MW3_TEST_TMP) / "hud-records";
    const fs::path pack = root / "example-named-hud";
    Json manifest;
    Json registry;
    HudFixture() {
        fs::remove_all(root);
        fs::create_directories(root);
        fs::copy(examples / "valid/hud-named-artwork", pack, fs::copy_options::recursive);
        manifest = Json::parse(read_file_text(pack / "pack.json"));
        // Fixture's id is authoritative; source directory labels are not ids.
        if (manifest["id"] != pack.filename().generic_string()) {
            manifest["id"] = pack.filename().generic_string();
        }
        registry = Json::parse(read_file_text(pack / "ui/hud.json"));
    }
    void save(const std::optional<std::string> &raw = {}) {
        write_file_text(pack / "ui/hud.json", raw ? *raw : registry.dump());
        Json table = Json::object();
        for (const auto &entry : fs::recursive_directory_iterator(pack)) {
            const bool include_in_file_table =
                entry.is_regular_file() && entry.path().filename() != "pack.json";
            if (!include_in_file_table)
                continue;
            const auto relative = entry.path().lexically_relative(pack).generic_string();
            const auto text = read_file_text(entry.path());
            platform::integrity::Sha256 hash;
            hash.update(text.data(), text.size());
            table[relative] = {{"bytes", text.size()}, {"sha256", hash.hex()}};
            if (entry.path().extension() == ".rgba")
                table[relative]["format"] = "MW3H-v1";
        }
        manifest["files"] = table;
        write_file_text(pack / "pack.json", manifest.dump());
    }
    HudPack load(size_t registry_limit = kHudRegistryLimit) const {
        HudPack result;
        result.installed_folder = pack.filename().generic_string();
        result.manifest = read_pack_manifest(pack.generic_string());
        if (result.manifest.usable())
            for (size_t i = 0; i < result.manifest.visuals.size(); ++i)
                if (is_named_hud_binding(result.manifest.visuals[i]))
                    result.registries.push_back(read_hud_registry(
                        pack.generic_string(), result.manifest, i, {registry_limit}));
        return result;
    }
    std::vector<std::string> check(size_t registry_limit = kHudRegistryLimit) const {
        const auto result = load(registry_limit);
        auto found = problem_codes(result.manifest.problems);
        for (const auto &loaded_registry : result.registries) {
            auto extra = problem_codes(loaded_registry.problems);
            found.insert(found.end(), extra.begin(), extra.end());
        }
        return found;
    }
};
const HudArtworkResolution &artwork_row(const HudResolution &result, const std::string &name) {
    const auto found = std::find_if(result.artwork.begin(), result.artwork.end(),
                                    [&](const auto &item) { return item.name == name; });
    if (found == result.artwork.end())
        throw std::runtime_error("missing catalogue row");
    return *found;
}
HudPack named_pack(const std::string &id, std::vector<HudRecord> records) {
    HudPack pack;
    pack.manifest.id = id;
    pack.installed_folder = id;
    pack.manifest.visuals.resize(1);
    pack.manifest.visuals[0].kind = "ui";
    pack.manifest.visuals[0].target = "game:mw3";
    std::string parse_error;
    const bool options_parsed = zutl_json::parse("{\"hud_profile\":\"modular-hud-v1\"}",
                                                 &pack.manifest.visuals[0].options, &parse_error);
    EXPECT(options_parsed);
    pack.registries.push_back({0, true, std::move(records), {}});
    return pack;
}
HudContext selection_context(std::vector<std::string> ids, HudMode mode = HudMode::core_critical) {
    HudContext context;
    context.mode = mode;
    context.pack_order = std::move(ids);
    return context;
}
std::string signature(const HudResolution &result) {
    Json value;
    value["bytes"] = result.decoded_bytes;
    for (const auto &entry : result.artwork) {
        Json item = {{"name", entry.name}};
        for (const auto &candidate : entry.candidates)
            item["candidates"].push_back(
                {candidate.pack_id, candidate.binding_index, candidate.valid,
                 candidate.selected ? Json(*candidate.selected) : Json(nullptr), candidate.reason,
                 candidate.installed_folder});
        if (entry.named_winner)
            item["winner"] = {entry.named_winner->pack_id, entry.named_winner->binding_index,
                              entry.named_winner->image, entry.named_winner->installed_folder};
        value["artwork"].push_back(item);
    }
    for (const auto &item : result.problems) {
        const auto &problem = item.problem;
        value["problems"].push_back(
            {problem.code, problem.severity, problem.message, problem.file, item.source.pack_id,
             item.source.installed_folder,
             item.source.input_index ? Json(*item.source.input_index) : Json(nullptr)});
    }
    for (const auto &charge : result.charged_images) {
        value["charges"].push_back(
            {charge.source.pack_id, charge.source.installed_folder,
             charge.source.input_index ? Json(*charge.source.input_index) : Json(nullptr),
             charge.image});
    }
    return value.dump();
}
} // namespace

TEST(hud_records_catalogue_matches_schema) {
    const auto schema =
        Json::parse(read_file_text(examples.parent_path().parent_path().parent_path() /
                                   "docs/packs/schemas/hud-artwork-v1.schema.json"));
    auto expected = schema["$defs"]["artwork_name"]["enum"].get<std::vector<std::string>>();
    std::sort(expected.begin(), expected.end());
    EXPECT(expected.size() == 98);
    EXPECT(expected == hud_artwork_catalogue());
}

TEST(hud_records_duplicate_json_keys_at_top_and_record_depth) {
    HudFixture fixture;
    const std::string prefix = "{\"schema_version\":1,\"profile\":\"modular-hud-v1\",\"artwork\":[";
    const std::string record = "{\"name\":\"heat/bar\",\"image\":\"ui/heat-meter.rgba\"}";
    fixture.save(prefix + record + "]}");
    EXPECT(fixture.check().empty());
    fixture.save("{\"schema_version\":1," + prefix.substr(1) + record + "]}");
    EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    fixture.save(prefix + "{\"name\":\"heat/bar\",\"name\":\"heat/bar\","
                          "\"image\":\"ui/heat-meter.rgba\"}]}");
    EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
}

TEST(hud_resolver_repeated_selection_keeps_first_place) {
    const auto first = named_pack("first", {{"heat/bar", "first.rgba", true, 4}});
    const auto second = named_pack("second", {{"heat/bar", "second.rgba", true, 4}});
    const auto expected =
        resolve_hud_records({first, second}, selection_context({"second", "first"}));
    const auto repeated = resolve_hud_records(
        {first, second}, selection_context({"second", "first", "second", "first"}));
    EXPECT(signature(expected) == signature(repeated));
    EXPECT(artwork_row(repeated, "heat/bar").named_winner->pack_id == "second");
}

TEST(hud_records_shared_fixtures_match_expected_codes) {
    const auto expected = Json::parse(read_file_text(examples / "expected.json"));
    const fs::path root = fs::path(MW3_TEST_TMP) / "hud-fixtures";
    fs::remove_all(root);
    fs::create_directories(root);
    for (const auto &category : {"valid", "broken"}) {
        for (const auto &entry : fs::directory_iterator(examples / category)) {
            const auto label = entry.path().filename().generic_string();
            const bool hud_or_legacy_fixture =
                label.find("hud") != std::string::npos || label == "visuals-only";
            if (!hud_or_legacy_fixture)
                continue;
            const auto manifest = Json::parse(read_file_text(entry.path() / "pack.json"));
            const auto folder = root / manifest["id"].get<std::string>();
            fs::remove_all(folder);
            fs::copy(entry.path(), folder, fs::copy_options::recursive);
            const auto pack = read_pack_manifest(folder.generic_string(), {true});
            auto actual = problem_codes(pack.problems);
            if (pack.usable())
                for (size_t i = 0; i < pack.visuals.size(); ++i) {
                    const auto registry = read_hud_registry(folder.generic_string(), pack, i);
                    const auto extra = problem_codes(registry.problems);
                    actual.insert(actual.end(), extra.begin(), extra.end());
                }
            std::vector<std::string> want;
            if (std::string(category) == "broken")
                want.push_back(expected["broken"][label]["code"].get<std::string>());
            if (actual != want)
                std::printf("HUD fixture %s actual=%s expected=%s\n", label.c_str(),
                            Json(actual).dump().c_str(), Json(want).dump().c_str());
            EXPECT(actual == want);
        }
    }
}

TEST(hud_records_typed_binding_order_and_closed_shape) {
    HudFixture fixture;
    const auto original = fixture.manifest["visuals"][1];
    for (const auto &profile :
         std::vector<Json>{"future", nullptr, false, 1, Json::array(), Json::object()}) {
        fixture.manifest["visuals"][1] = {
            {"options", {{"hud_profile", profile}, {"extra", true}}}, {"target", 3}, {"lod", 99}};
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-profile-unsupported"});
    }
    for (const auto &change :
         std::vector<Json>{{{"kind", "music"}},
                           {{"lod", 0}},
                           {{"name", "x"}},
                           {{"files", Json::object()}},
                           {{"target", "world:c1"}},
                           {{"needs_gameplay", "yes"}},
                           {{"extra", true}},
                           {{"options", {{"hud_profile", "modular-hud-v1"}, {"extra", true}}}}}) {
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
    for (const auto &raw :
         {"{\"schema_version\":2,\"pieces\":[]}", "{\"profile\":\"future\",\"artwork\":[]}",
          "{\"schema_version\":true}", "{\"schema_version\":1.0}"}) {
        fixture.save(raw);
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-unsupported"});
    }
    std::vector<std::string> invalid = {
        "[]",
        "{}",
        "{",
        "{\"profile\":\"modular-hud-v1\",\"profile\":\"modular-hud-v1\"}",
        "{\"a\":NaN}",
        "{\"a\":Infinity}",
        "{\"a\":-Infinity}",
        std::string(1, static_cast<char>(255)),
        std::string(100, '[') + std::string(100, ']')};
    for (const auto &raw : invalid) {
        fixture.save(raw);
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    }
    for (const auto &change :
         std::vector<Json>{{{"pieces", Json::array()}},
                           {{"elements", Json::array()}},
                           {{"artwork", Json::array()}},
                           {{"artwork", {{{"name", 3}, {"image", "a.rgba"}}}}},
                           {{"artwork", {{{"name", "unknown"}, {"image", "x"}, {"extra", 1}}}}}}) {
        fixture.registry = original;
        fixture.registry.update(change);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    }
    fixture.registry = original;
    fixture.registry["artwork"] = {{{"name", "unknown"}, {"image", "missing"}},
                                   {{"name", "unknown"}, {"image", "missing"}}};
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"hud-artwork-duplicate"});
    fixture.registry = original;
    fixture.save();
    const auto bytes = read_file_text(fixture.pack / "ui/hud.json").size();
    EXPECT(fixture.check(bytes).empty());
    EXPECT(fixture.check(bytes - 1) == std::vector<std::string>{"hud-limit-exceeded"});
    fixture.save(std::string(101, '!'));
    EXPECT(fixture.check(100) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_records_image_header_faults_and_dotted_directory) {
    HudFixture fixture;
    std::vector<std::string> faults = {"short",
                                       "XXXX" + make_image_bytes().substr(4),
                                       make_image_bytes(0, 2),
                                       make_image_bytes(2, 0),
                                       make_image_bytes(8193, 2),
                                       make_image_bytes(2, 8193),
                                       make_image_bytes().substr(0, 43),
                                       make_image_bytes() + "x"};
    for (size_t component = 0; component < 4; ++component)
        for (const float value :
             {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
              -std::numeric_limits<float>::infinity()}) {
            std::array<float, 4> uv = {0, 0, 1, 1};
            uv[component] = value;
            faults.push_back(make_image_bytes(2, 2, uv));
        }
    for (const auto &uv : std::vector<std::array<float, 4>>{{-.1f, 0, 1, 1},
                                                            {0, -.1f, 1, 1},
                                                            {0, 0, 1.1f, 1},
                                                            {0, 0, 1, 1.1f},
                                                            {.5f, 0, .5f, 1},
                                                            {0, .5f, 1, .5f},
                                                            {.7f, 0, .3f, 1},
                                                            {0, .7f, 1, .3f}})
        faults.push_back(make_image_bytes(2, 2, uv));
    for (const auto &bytes : faults) {
        write_file_text(fixture.pack / "ui/compass-frame.rgba", bytes);
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    }
    write_file_text(fixture.pack / "ui/compass-frame.rgba",
                    make_image_bytes(1, 1, {.25f, .25f, .75f, .75f}));
    write_file_text(fixture.pack / "ui/v1.2/heat.rgba", make_image_bytes());
    fixture.registry["artwork"][1]["image"] = "ui/v1.2/heat.rgba";
    fixture.save();
    EXPECT(fixture.check().empty());
    fs::remove(fixture.pack / "ui/compass-frame.rgba");
    auto manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(problem_codes(manifest.problems) == std::vector<std::string>{"file-missing"});
    EXPECT(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems.empty());
}

TEST(hud_resolver_selection_fallback_original_and_determinism) {
    auto a = named_pack("a", {{"heat/bar", "a.rgba", true, 16}});
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    auto c = named_pack("c", {{"heat/bar", "c.rgba", true, 4}});
    auto result = resolve_hud_records({c, a, b}, selection_context({"a", "b", "c"}));
    EXPECT(result.decoded_bytes == 24);
    EXPECT(artwork_row(result, "heat/bar").named_winner->pack_id == "a");
    EXPECT(artwork_row(result, "heat/bar").candidates[1].reason == "shadowed");
    EXPECT(artwork_row(result, "heat/bar").candidates[2].reason == "shadowed");
    EXPECT(problem_codes(result.problems) ==
           std::vector<std::string>({"hud-shadowed", "hud-shadowed"}));
    EXPECT(signature(result) ==
           signature(resolve_hud_records({b, c, a}, selection_context({"a", "b", "c"}))));
    a.registries[0].records[0].valid = false;
    result = resolve_hud_records({a, b}, selection_context({"a", "b"}));
    EXPECT(artwork_row(result, "heat/bar").named_winner->pack_id == "b");
    EXPECT(artwork_row(result, "heat/bar").candidates[0].reason == "invalid");
    EXPECT(result.decoded_bytes == 4);
    a.registries[0].records[0].valid = true;
    a.manifest.visuals[0].needs_gameplay = true;
    result = resolve_hud_records({a, b, c}, selection_context({"a", "b"}));
    EXPECT(result.decoded_bytes == 4);
    EXPECT(artwork_row(result, "heat/bar").candidates[0].pack_id == "b");
    EXPECT(artwork_row(result, "heat/bar").candidates[1].reason == "not-selected");
    EXPECT(artwork_row(result, "heat/bar").candidates[2].reason == "not-selected");
    result = resolve_hud_records({a, b, c}, selection_context({"a", "b"}, HudMode::original),
                                 {{{0, "standalone", 20}}, {}});
    EXPECT(result.decoded_bytes == 0);
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(artwork_row(result, "heat/bar").candidates[0].reason == "original");
    EXPECT(artwork_row(result, "heat/bar").candidates[1].reason == "not-selected");
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"hud-mode-original"});
    a.registries[0].records[0].valid = false;
    result = resolve_hud_records({a, b}, selection_context({"a", "b"}, HudMode::original));
    EXPECT(artwork_row(result, "heat/bar").candidates[0].reason == "original");
    EXPECT(artwork_row(result, "heat/bar").candidates[1].reason == "invalid");
    result = resolve_hud_records({a, b}, HudContext{});
    EXPECT(result.decoded_bytes == 0);
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(artwork_row(result, "heat/bar").candidates[1].reason == "not-selected");
}

TEST(hud_resolver_budget_name_order_shared_image_and_pack_legacy_order) {
    auto a = named_pack("a", {{"heat/meter", "small.rgba", true, 4},
                              {"heat/bar", "other.rgba", true, 4},
                              {"coolant/frame", "big.rgba", true, 16},
                              {"compass/frame", "small.rgba", true, 4}});
    auto result = resolve_hud_records({a}, selection_context({"a"}), {}, 8);
    EXPECT(result.decoded_bytes == 8);
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
    EXPECT(!artwork_row(result, "coolant/frame").named_winner);
    EXPECT(artwork_row(result, "heat/bar").named_winner.has_value());
    EXPECT(artwork_row(result, "heat/meter").named_winner.has_value());
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    a = named_pack("a", {{"compass/frame", "a.rgba", true, 4}});
    HudLegacyBudget legacy{{{0, "standalone", 4}}, {{"a", {{"a.rgba", 4}, {"legacy.rgba", 4}}}}};
    result = resolve_hud_records({b, a}, selection_context({"a", "b"}), legacy, 12);
    EXPECT(result.decoded_bytes == 12);
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_records_paths_and_links_are_refused_before_image_read) {
    HudFixture fixture;
    const auto original = fixture.registry;
    for (const auto &path :
         {"../outside.rgba", "C:/outside.rgba", "ui/CON.rgba", "ui/.rgba", "ui/x.RGBA",
          "ui//x.rgba", "ui/./x.rgba", "ui/../x.rgba", "ui/no.rgba"}) {
        fixture.registry = original;
        fixture.registry["artwork"][0]["image"] = path;
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    }
    fixture.registry = original;
    write_file_text(fixture.pack / "ui/alias/frame.rgba", make_image_bytes());
    fixture.registry["artwork"][0]["image"] = "ui/alias/frame.rgba";
    fixture.save();
    const auto manifest = fixture.load().manifest;
    const auto alias = fixture.pack / "ui/alias";
    const auto target = fixture.root / "target";
    fs::rename(alias, target);
#if defined(_WIN32)
    const auto command = "mklink /J \"" + alias.string() + "\" \"" + target.string() + "\" >nul";
    const int link_exit_code = std::system(command.c_str());
    const bool linked = link_exit_code == 0;
#else
    std::error_code error;
    fs::create_directory_symlink(target, alias, error);
    const bool linked = !error;
#endif
    if (!linked) {
        std::printf(
            "SKIP HUD directory link: this environment cannot create a junction/symlink.\n");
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
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-resource-invalid"});
    const auto declared = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(!declared.usable());
    EXPECT(read_file_text(target / "frame.rgba") == make_image_bytes());
}

TEST(hud_records_linked_registry_and_image_leaf) {
    HudFixture fixture;
    fixture.save();
    const auto manifest = fixture.load().manifest;
    const auto registry = fixture.pack / "ui/hud.json";
    const auto original = read_file_text(registry);
    write_file_text(fixture.root / "other.json", original);
    fs::remove(registry);
    std::error_code error;
    fs::create_symlink(fixture.root / "other.json", registry, error);
    if (error) {
        std::printf("SKIP HUD file symbolic links: %s\n", error.message().c_str());
        write_file_text(registry, original);
        return;
    }
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
    fs::remove(registry);
    write_file_text(registry, original);
    const auto leaf = fixture.pack / "ui/compass-frame.rgba";
    fs::remove(leaf);
    fs::create_symlink(fixture.pack / "ui/heat-meter.rgba", leaf, error);
    if (error) {
        std::printf("SKIP HUD image symbolic link: %s\n", error.message().c_str());
        return;
    }
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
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
    EXPECT(problem_codes(a.registries[0].problems) ==
           std::vector<std::string>({"hud-resource-invalid", "hud-name-unknown"}));
    auto b = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    auto result = resolve_hud_records({b, a}, selection_context({a.manifest.id, "b"}));
    EXPECT(artwork_row(result, "heat/bar").named_winner->pack_id == "b");
    EXPECT(artwork_row(result, "compass/frame").named_winner->pack_id == a.manifest.id);
    EXPECT(result.decoded_bytes == 20);
    fixture.manifest["visuals"][1]["options"]["hud_profile"] = "future";
    fixture.save();
    const auto invalid_manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(!invalid_manifest.usable());
    EXPECT(read_hud_registry(fixture.pack.generic_string(), invalid_manifest, 1).records.empty());
}

TEST(hud_resolver_inventory_and_empty_launch_context_are_distinct) {
    const auto pack = named_pack("a", {{"heat/bar", "ui/heat.rgba", true, 4}});
    const HudLegacyBudget legacy{{{0, "standalone", 4}}, {}};
    const auto inventory = resolve_hud_records({pack}, std::nullopt, legacy);
    EXPECT(inventory.artwork.size() == 1);
    EXPECT(!artwork_row(inventory, "heat/bar").candidates[0].selected.has_value());
    EXPECT(artwork_row(inventory, "heat/bar").candidates[0].reason == "available");
    EXPECT(!artwork_row(inventory, "heat/bar").named_winner);
    EXPECT(inventory.decoded_bytes == 0);
    EXPECT(inventory.charged_images.empty());
    const auto launch = resolve_hud_records({pack}, HudContext{});
    EXPECT(artwork_row(launch, "heat/bar").candidates[0].selected == false);
    EXPECT(artwork_row(launch, "heat/bar").candidates[0].reason == "not-selected");
    EXPECT(!artwork_row(launch, "heat/bar").named_winner);
    EXPECT(launch.decoded_bytes == 0);
    EXPECT(resolve_hud_records({}).artwork.empty());
    auto invalid = pack;
    invalid.registries[0].records[0].valid = false;
    EXPECT(artwork_row(resolve_hud_records({invalid}), "heat/bar").candidates[0].reason ==
           "invalid");
}

TEST(hud_resolver_standalone_records_keep_earlier_fitting_charges) {
    constexpr std::uint64_t mebibyte = 1024 * 1024;
    const auto pack = named_pack("a", {{"heat/bar", "pack.rgba", true, 200 * mebibyte}});
    // Deliberately reverse inputs: source index and identity determine the visit order.
    HudLegacyBudget legacy{{{1, "second", 200 * mebibyte}, {0, "first", 400 * mebibyte}}, {}};
    auto result = resolve_hud_records({pack}, selection_context({"a"}), legacy);
    EXPECT(result.decoded_bytes == 400 * mebibyte);
    EXPECT(result.charged_images.size() == 1);
    if (result.charged_images.size() != 1)
        return;
    EXPECT(result.charged_images[0].source.input_index == 0);
    EXPECT(result.charged_images[0].image == "first");
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(problem_codes(result.problems) ==
           std::vector<std::string>({"hud-limit-exceeded", "hud-limit-exceeded"}));
    EXPECT(result.problems.size() == 2);
    if (result.problems.size() != 2)
        return;
    EXPECT(result.problems[0].source.input_index == 1);
    EXPECT(result.problems[1].source.pack_id == "a");
    legacy.standalone.push_back({1, "third", 100 * mebibyte});
    result = resolve_hud_records({pack}, selection_context({"a"}), legacy);
    EXPECT(result.decoded_bytes == 500 * mebibyte);
    EXPECT(result.charged_images[1].source.input_index == 1);
    EXPECT(result.charged_images[1].image == "third");
    const auto original =
        resolve_hud_records({pack}, selection_context({"a"}, HudMode::original), legacy);
    EXPECT(original.decoded_bytes == 0);
    EXPECT(original.charged_images.empty());
}

TEST(hud_resolver_standalone_identity_order_and_deduplication) {
    const HudLegacyBudget legacy{{{0, "z", 7}, {0, "a", 4}, {0, "a", 4}, {1, "a", 4}}, {}};
    const auto result = resolve_hud_records({}, HudContext{}, legacy, 8);
    EXPECT(result.decoded_bytes == 8);
    EXPECT(result.charged_images.size() == 2);
    EXPECT(result.charged_images[0].image == "a");
    EXPECT(result.charged_images[0].source.input_index == 0);
    EXPECT(result.charged_images[1].source.input_index == 1);
    EXPECT(result.problems[0].source.input_index == 0);
    EXPECT(result.problems[0].problem.file == "z");
}

TEST(hud_resolver_same_label_in_a_standalone_input_and_a_pack_is_two_charges) {
    const auto pack = named_pack("a", {{"heat/bar", "ui/heat.rgba", true, 4}});
    const HudLegacyBudget legacy{{{0, "ui/heat.rgba", 4}}, {}};
    const auto result = resolve_hud_records({pack}, selection_context({"a"}), legacy);
    EXPECT(result.decoded_bytes == 8);
    EXPECT(result.charged_images.size() == 2);
    EXPECT(result.problems.empty());
}

TEST(hud_resolver_charge_after_a_fitting_one_does_not_wrap) {
    // With a non-zero running total, "total + bytes > limit" would wrap for a huge
    // record and accept it. The huge record must be refused and the total kept.
    const std::uint64_t huge = std::numeric_limits<std::uint64_t>::max();
    const HudLegacyBudget legacy{{{0, "a-small", 4}, {0, "b-huge", huge}}, {}};
    const auto result = resolve_hud_records({}, HudContext{}, legacy);
    EXPECT(result.decoded_bytes == 4);
    EXPECT(result.charged_images.size() == 1);
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_resolver_packs_sharing_an_id_visit_legacy_charges_once) {
    auto first = named_pack("same", {{"heat/bar", "a.rgba", true, 4}});
    auto second = named_pack("same", {{"heat/meter", "b.rgba", true, 4}});
    first.installed_folder = "alpha";
    second.installed_folder = "beta";
    const HudLegacyBudget legacy{{}, {{"same", {{"too-big.rgba", kHudDecodedLimit}}}}};
    const auto result =
        resolve_hud_records({second, first}, selection_context({"same"}), legacy);
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"hud-limit-exceeded"});
}

TEST(hud_resolver_large_byte_totals_do_not_wrap) {
    constexpr std::uint64_t four_gibibytes = std::uint64_t{1} << 32;
    const auto pack = named_pack("a", {{"heat/bar", "huge.rgba", true, four_gibibytes},
                                       {"heat/meter", "small.rgba", true, 4}});
    const HudLegacyBudget legacy{{{0, "huge", std::numeric_limits<std::uint64_t>::max()}},
                                 {{"a", {{"also-huge.rgba", four_gibibytes}, {"legacy.rgba", 4}}}}};
    const auto result =
        resolve_hud_records({pack}, selection_context({"a"}), legacy, four_gibibytes);
    EXPECT(result.decoded_bytes == 8);
    EXPECT(problem_codes(result.problems) == std::vector<std::string>(3, "hud-limit-exceeded"));
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(artwork_row(result, "heat/meter").named_winner->image == "small.rgba");
    EXPECT(result.charged_images[1].source.pack_id == "a");
    EXPECT(result.charged_images[1].image == "legacy.rgba");
}

TEST(hud_resolver_duplicate_ids_and_empty_ids_use_installed_folder_order) {
    auto first = named_pack("same", {{"heat/bar", "bad.rgba", false, 4}});
    auto second = named_pack("same", {{"heat/bar", "good.rgba", true, 4}});
    first.installed_folder = "alpha";
    second.installed_folder = "beta";
    const auto expected = resolve_hud_records({first, second}, selection_context({"same"}));
    EXPECT(signature(expected) ==
           signature(resolve_hud_records({second, first}, selection_context({"same"}))));
    EXPECT(artwork_row(expected, "heat/bar").candidates[0].installed_folder == "alpha");
    EXPECT(artwork_row(expected, "heat/bar").named_winner->image == "good.rgba");
    EXPECT(artwork_row(expected, "heat/bar").named_winner->installed_folder == "beta");
    first.manifest.id.clear();
    second.manifest.id.clear();
    first.manifest.problems.push_back(
        {"manifest-invalid", "error", "Invalid manifest.", "pack.json"});
    second.manifest.problems.push_back({"path-unsafe", "error", "Unsafe path.", "pack.json"});
    const auto broken = resolve_hud_records({first, second});
    EXPECT(signature(broken) == signature(resolve_hud_records({second, first})));
    EXPECT(broken.problems[0].source.installed_folder == "alpha");
    EXPECT(broken.problems[1].source.installed_folder == "beta");
}

TEST(hud_resolver_unselected_order_gameplay_and_unusable_packs) {
    auto first = named_pack("a", {{"heat/bar", "a.rgba", true, 4}});
    auto second = named_pack("b", {{"heat/bar", "b.rgba", true, 4}});
    const auto third = named_pack("c", {{"heat/bar", "c.rgba", true, 4}});
    auto result = resolve_hud_records({third, second, first}, selection_context({"c"}));
    EXPECT(artwork_row(result, "heat/bar").candidates[0].pack_id == "c");
    EXPECT(artwork_row(result, "heat/bar").candidates[1].pack_id == "a");
    EXPECT(artwork_row(result, "heat/bar").candidates[2].pack_id == "b");
    const auto inventory = resolve_hud_records({third, second, first});
    EXPECT(artwork_row(inventory, "heat/bar").candidates[0].pack_id == "a");
    EXPECT(artwork_row(inventory, "heat/bar").candidates[2].pack_id == "c");
    first.manifest.visuals[0].needs_gameplay = true;
    auto context = selection_context({"a"});
    context.gameplay_mounted.insert("a");
    result = resolve_hud_records({first}, context);
    EXPECT(artwork_row(result, "heat/bar").candidates[0].selected == true);
    EXPECT(artwork_row(result, "heat/bar").named_winner->image == "a.rgba");
    EXPECT(result.decoded_bytes == 4);
    first.manifest.problems.push_back(
        {"manifest-invalid", "error", "Invalid manifest.", "pack.json"});
    second.eligible = false;
    result = resolve_hud_records({first, second}, selection_context({"absent", "a", "b"}));
    EXPECT(result.decoded_bytes == 0);
    EXPECT(!artwork_row(result, "heat/bar").named_winner);
    EXPECT(artwork_row(result, "heat/bar").candidates[0].selected == true);
    EXPECT(artwork_row(result, "heat/bar").candidates[0].reason == "invalid");
    EXPECT(problem_codes(result.problems) == std::vector<std::string>{"manifest-invalid"});
    EXPECT(result.problems[0].source.pack_id == "a");
    EXPECT(resolve_hud_records({}, selection_context({"absent"})).artwork.empty());
}

TEST(hud_records_duplicate_artwork_excludes_binding_from_inventory) {
    HudFixture fixture;
    fixture.registry["artwork"] = {{{"name", "heat/bar"}, {"image", "ui/compass-frame.rgba"}},
                                   {{"name", "heat/bar"}, {"image", "ui/heat-meter.rgba"}}};
    fixture.save();
    const auto pack = fixture.load();
    EXPECT(!pack.registries[0].valid);
    EXPECT(pack.registries[0].records.empty());
    EXPECT(problem_codes(pack.registries[0].problems) ==
           std::vector<std::string>{"hud-artwork-duplicate"});
    EXPECT(pack.registries[0].problems[0].source.pack_id == pack.manifest.id);
    const auto result = resolve_hud_records({pack}, selection_context({pack.manifest.id}));
    EXPECT(result.artwork.empty());
    EXPECT(result.charged_images.empty());
    EXPECT(result.problems[0].source.pack_id == pack.manifest.id);
}

TEST(hud_records_typed_binding_sequences_and_registry_path_shapes) {
    HudFixture fixture;
    const auto supported = fixture.manifest["visuals"][1];
    auto unsupported = supported;
    unsupported["options"]["hud_profile"] = "future";
    fixture.manifest["visuals"] = {unsupported, supported};
    fixture.save();
    auto manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(problem_codes(manifest.problems) == std::vector<std::string>{"hud-profile-unsupported"});
    EXPECT(manifest.visuals.size() == 1);
    auto invalid = supported;
    invalid["kind"] = "music";
    fixture.manifest["visuals"] = {invalid, supported};
    fixture.save();
    manifest = read_pack_manifest(fixture.pack.generic_string());
    EXPECT(problem_codes(manifest.problems) ==
           std::vector<std::string>({"hud-binding-invalid", "visual-duplicate-binding"}));
    for (const auto &registry_path : std::vector<Json>{"", std::string(241, 'a'), 1}) {
        fixture.manifest["visuals"] = Json::array({supported});
        fixture.manifest["visuals"][0]["files"]["registry"] = registry_path;
        fixture.save();
        EXPECT(fixture.check() == std::vector<std::string>{"hud-binding-invalid"});
    }
    fixture.manifest["visuals"] = Json::array({supported});
    fixture.manifest["visuals"][0]["files"]["extra"] = "ui/hud.json";
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"hud-binding-invalid"});
    fixture.manifest["visuals"] = Json::array({supported});
    fixture.manifest["visuals"][0]["needs_gameplay"] = true;
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"visual-needs-gameplay"});
    fixture.manifest["visuals"] = Json::array({supported});
    fixture.manifest["visuals"][0]["files"]["registry"] = "ui/not-declared.json";
    fixture.save();
    EXPECT(fixture.check() == std::vector<std::string>{"visual-file-undeclared"});
}

TEST(hud_records_version_forms_bom_and_record_count_boundaries) {
    HudFixture fixture;
    for (const auto &version : {"1e0", "\"1\""}) {
        fixture.save(std::string("{\"schema_version\":") + version + "}");
        EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-unsupported"});
    }
    fixture.save(std::string("\xef\xbb\xbf") + fixture.registry.dump());
    EXPECT(fixture.check() == std::vector<std::string>{"hud-registry-invalid"});
    fixture.registry["artwork"] = Json::array();
    for (const auto &name : hud_artwork_catalogue())
        fixture.registry["artwork"].push_back({{"name", name}, {"image", "ui/heat-meter.rgba"}});
    fixture.save();
    auto pack = fixture.load();
    EXPECT(pack.registries[0].valid);
    EXPECT(pack.registries[0].records.size() == 98);
    EXPECT(problem_codes(pack.registries[0].problems).empty());
    const auto result = resolve_hud_records({pack}, selection_context({pack.manifest.id}));
    EXPECT(result.artwork.size() == 98);
    EXPECT(result.decoded_bytes == 16);
    fixture.registry["artwork"].push_back(fixture.registry["artwork"][0]);
    fixture.save();
    pack = fixture.load();
    EXPECT(!pack.registries[0].valid);
    EXPECT(pack.registries[0].records.empty());
    EXPECT(problem_codes(pack.registries[0].problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
}

TEST(hud_records_image_format_and_nonregular_image_are_invalid) {
    HudFixture fixture;
    fixture.save();
    fixture.manifest["files"]["ui/compass-frame.rgba"].erase("format");
    write_file_text(fixture.pack / "pack.json", fixture.manifest.dump());
    EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    fixture.manifest["files"]["ui/compass-frame.rgba"]["format"] = "wrong";
    write_file_text(fixture.pack / "pack.json", fixture.manifest.dump());
    EXPECT(fixture.check() == std::vector<std::string>{"hud-resource-invalid"});
    fixture.manifest["files"]["ui/compass-frame.rgba"]["format"] = "MW3H-v1";
    write_file_text(fixture.pack / "pack.json", fixture.manifest.dump());
    const auto manifest = fixture.load().manifest;
    fs::remove(fixture.pack / "ui/compass-frame.rgba");
    fs::create_directory(fixture.pack / "ui/compass-frame.rgba");
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-resource-invalid"});
}

TEST(hud_records_registry_changed_or_nonregular_after_manifest_is_invalid) {
    HudFixture fixture;
    fixture.save();
    const auto manifest = fixture.load().manifest;
    const auto path = fixture.pack / "ui/hud.json";
    write_file_text(path, fixture.registry.dump() + " ");
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
    fs::remove(path);
    fs::create_directory(path);
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
    fs::remove(path);
    EXPECT(problem_codes(read_hud_registry(fixture.pack.generic_string(), manifest, 1).problems) ==
           std::vector<std::string>{"hud-registry-invalid"});
}

TEST(hud_records_registry_unreadable_after_manifest_is_invalid) {
    HudFixture fixture;
    fixture.save();
    const auto manifest = fixture.load().manifest;
#if defined(_WIN32)
    const auto path = fixture.pack / "ui/hud.json";
    const HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    EXPECT(lock != INVALID_HANDLE_VALUE);
    if (lock == INVALID_HANDLE_VALUE)
        return;
    const auto registry = read_hud_registry(fixture.pack.generic_string(), manifest, 1);
    CloseHandle(lock);
    EXPECT(problem_codes(registry.problems) == std::vector<std::string>{"hud-registry-invalid"});
#else
    std::printf("SKIP HUD unreadable file: exclusive Windows sharing test.\n");
#endif
}

TEST(hud_records_budget_limits_propagate_and_messages_hide_machine_paths) {
    HudFixture fixture;
    fixture.registry["artwork"][0]["image"] = "C:/private/machine/image.rgba";
    fixture.save();
    const auto pack = fixture.load();
    for (const auto &item : pack.registries[0].problems) {
        EXPECT(item.problem.message.find(fixture.root.string()) == std::string::npos);
        EXPECT(item.problem.message.find("C:/private") == std::string::npos);
        EXPECT(item.problem.file == "ui/hud.json");
        EXPECT(item.source.pack_id == pack.manifest.id);
    }
    content_io::Budget budget;
    budget.text_bytes = content_io::kSourceTextLimit;
    bool text_limit_propagated = false;
    try {
        read_hud_registry(fixture.pack.generic_string(), pack.manifest, 1,
                          {kHudRegistryLimit, &budget});
    } catch (const content_io::Limit &) {
        text_limit_propagated = true;
    }
    EXPECT(text_limit_propagated);
    budget.text_bytes = 0;
    budget.metadata_steps = content_io::kSourceMetadataLimit;
    bool metadata_limit_propagated = false;
    try {
        read_hud_registry(fixture.pack.generic_string(), pack.manifest, 1,
                          {kHudRegistryLimit, &budget});
    } catch (const content_io::Limit &) {
        metadata_limit_propagated = true;
    }
    EXPECT(metadata_limit_propagated);
}

TEST(hud_records_pack_root_junction_with_trailing_separator_is_refused) {
    HudFixture fixture;
    fixture.save();
    const auto manifest = fixture.load().manifest;
    // A rejection is meaningful only if the same spelling admits a real folder.
    // "/." and "/./" matter on Windows: a link query on such a spelling of a junction
    // is answered for the junction's target, so only normalising the path finds it.
    const std::vector<std::string> spellings = {"", "/", "//", "/.", "/./"};
    for (const auto &suffix : spellings) {
        const auto registry =
            read_hud_registry(fixture.pack.generic_string() + suffix, manifest, 1);
        EXPECT(registry.valid);
        EXPECT(registry.problems.empty());
    }
    const auto alias = fixture.root / "linked-pack";
#if defined(_WIN32)
    const auto command =
        "mklink /J \"" + alias.string() + "\" \"" + fixture.pack.string() + "\" >nul";
    const int link_exit_code = std::system(command.c_str());
    const bool linked = link_exit_code == 0;
#else
    std::error_code error;
    fs::create_directory_symlink(fixture.pack, alias, error);
    const bool linked = !error;
#endif
    if (!linked) {
        std::printf("SKIP HUD root link: cannot create a junction/symlink.\n");
        return;
    }
    for (const auto &suffix : spellings) {
        const auto registry = read_hud_registry(alias.generic_string() + suffix, manifest, 1);
        EXPECT(!registry.valid);
        EXPECT(registry.records.empty());
        EXPECT(problem_codes(registry.problems) ==
               std::vector<std::string>{"hud-registry-invalid"});
        const bool names_the_installed_folder =
            registry.problems.size() == 1 &&
            registry.problems[0].source.installed_folder == "linked-pack";
        EXPECT(names_the_installed_folder);
    }
#if defined(_WIN32)
    const bool link_removed = RemoveDirectoryW(alias.c_str()) != 0;
    EXPECT(link_removed);
#else
    fs::remove(alias);
#endif
    EXPECT(fs::is_regular_file(fixture.pack / "ui/hud.json"));
}
