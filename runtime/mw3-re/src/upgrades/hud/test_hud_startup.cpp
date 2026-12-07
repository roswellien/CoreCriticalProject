#include "check.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann-json/json.hpp>

#include "platform/sha256.hpp"
#include "upgrades/hud/hud_startup.h"
#include "upgrades/mods/content_report.h"
#include "upgrades/mods/mod_declaration.h"
#include "upgrades/mods/pack_visuals_selection.h"

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace mech3;

void write_bytes(const fs::path &path, const std::string &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

std::string make_mw3h(unsigned width = 2, unsigned height = 2,
                      std::array<unsigned char, 4> pixel = {0x10, 0x20, 0x30, 0xff}) {
    std::string bytes = "MW3H";
    const auto append_u32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<char>(value >> shift));
    };
    const auto append_f32 = [&](float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, 4);
        append_u32(bits);
    };
    append_u32(width);
    append_u32(height);
    append_f32(0.0f);
    append_f32(0.0f);
    append_f32(1.0f);
    append_f32(1.0f);
    for (unsigned i = 0; i < width * height; ++i)
        for (unsigned char c : pixel)
            bytes.push_back(static_cast<char>(c));
    return bytes;
}

struct HudStartupFixture {
    const fs::path root = fs::path(MW3_TEST_TMP) / "hud-startup";
    const fs::path library = root / "library";
    const fs::path install = root / "install";
    const fs::path write_dir = root / "write";

    HudStartupFixture() {
        fs::remove_all(root);
        fs::create_directories(library);
        fs::create_directories(install);
        fs::create_directories(write_dir);
    }

    void add_pack(const std::string &folder_name, Json manifest,
                  const std::map<std::string, std::string> &files) {
        manifest["schema_version"] = 3;
        manifest["game_id"] = "mw3";
        if (!manifest.contains("id"))
            manifest["id"] = folder_name;
        manifest["name"] = "Pack " + folder_name;
        manifest["version"] = manifest.value("version", "1.0.0");
        Json file_table = Json::object();
        for (const auto &[relative, content] : files) {
            write_bytes(library / folder_name / relative, content);
            platform::integrity::Sha256 hash;
            hash.update(content.data(), content.size());
            Json entry = {{"sha256", hash.hex()}, {"bytes", content.size()}};
            if (fs::path(relative).extension() == ".rgba")
                entry["format"] = "MW3H-v1";
            file_table[relative] = std::move(entry);
        }
        manifest["files"] = std::move(file_table);
        write_bytes(library / folder_name / "pack.json", manifest.dump());
    }

    // gameplay_mod_txt, when not empty, gives the pack a gameplay root `mod` holding that
    // mod.txt without making the binding need it.
    void add_named_pack(const std::string &id, const std::map<std::string, std::string> &artwork,
                        bool needs_gameplay = false, const std::string &gameplay_mod_txt = "") {
        Json records = Json::array();
        std::map<std::string, std::string> files;
        for (const auto &[key, rel_image] : artwork) {
            records.push_back({{"name", key}, {"image", rel_image}});
            files[rel_image] = make_mw3h();
        }
        Json registry = {{"schema_version", 1}, {"profile", "modular-hud-v1"}, {"artwork", records}};
        files["ui/hud.json"] = registry.dump();
        Json visual = {{"target", "game:mw3"},
                       {"kind", "ui"},
                       {"files", {{"registry", "ui/hud.json"}}},
                       {"options", {{"hud_profile", "modular-hud-v1"}}}};
        Json manifest = Json::object();
        if (needs_gameplay) {
            visual["needs_gameplay"] = true;
            manifest["gameplay"] = {{"root", "mod"}};
            files["mod/mod.txt"] = "name=" + id + "\n";
        }
        if (!gameplay_mod_txt.empty()) {
            manifest["gameplay"] = {{"root", "mod"}};
            files["mod/mod.txt"] = gameplay_mod_txt;
        }
        manifest["visuals"] = Json::array({visual});
        add_pack(id, manifest, files);
    }
};
} // namespace

TEST(hud_startup_combines_two_packs_and_matches_report_order) {
    HudStartupFixture fixture;
    fixture.add_named_pack("compass-pack", {{"compass/frame", "ui/compass.rgba"}});
    fixture.add_named_pack("heat-pack", {{"heat/meter", "ui/heat.rgba"}});
    write_bytes(fixture.library / "visuals.txt", "pack=heat-pack\npack=compass-pack\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;
    input.entry = "ia";
    input.game_mode = "single";

    const auto startup = prepare_hud_startup(input);
    EXPECT(startup.has_context);
    EXPECT(startup.pack_order == std::vector<std::string>({"heat-pack", "compass-pack"}));
    EXPECT(startup.resolution.artwork.size() == 2);
    EXPECT(startup.resolution.artwork[0].name == "compass/frame");
    EXPECT(startup.resolution.artwork[0].named_winner.has_value());
    EXPECT(startup.resolution.artwork[0].named_winner->pack_id == "compass-pack");
    EXPECT(startup.resolution.artwork[1].name == "heat/meter");
    EXPECT(startup.resolution.artwork[1].named_winner.has_value());
    EXPECT(startup.resolution.artwork[1].named_winner->pack_id == "heat-pack");

    ContentReportOptions report_options;
    report_options.hud_mode = "core-critical";
    report_options.entry = "ia";
    report_options.game_mode = "single";
    const auto report = Json::parse(content_report(
        fixture.install.generic_string(), fixture.write_dir.generic_string(),
        fixture.library.generic_string(), "test-1.0", report_options));
    EXPECT(report["hud"]["resolution"] == "pending-draw");
    EXPECT(report["hud"]["context"]["pack_order"] ==
           Json::array({"heat-pack", "compass-pack"}));
    EXPECT(report["hud"]["artwork"].size() == 2);
    EXPECT(report["hud"]["artwork"][0]["named_winner"]["pack_id"] == "compass-pack");
    EXPECT(report["hud"]["artwork"][1]["named_winner"]["pack_id"] == "heat-pack");
}

TEST(hud_startup_absent_visuals_returns_empty_selection) {
    HudStartupFixture fixture;
    fixture.add_named_pack("compass-pack", {{"compass/frame", "ui/compass.rgba"}});

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;

    const auto startup = prepare_hud_startup(input);
    EXPECT(!startup.has_context);
    EXPECT(startup.pack_order.empty());
    EXPECT(startup.packs.empty());
    EXPECT(startup.resolution.artwork.empty());
}

TEST(hud_startup_original_mode_skips_image_reads_and_charges_nothing) {
    HudStartupFixture fixture;
    fixture.add_named_pack("compass-pack", {{"compass/frame", "ui/compass.rgba"}});
    write_bytes(fixture.library / "visuals.txt", "pack=compass-pack\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::original;

    const auto startup = prepare_hud_startup(input);
    EXPECT(startup.has_context);
    EXPECT(startup.resolution.decoded_bytes == 0);
    EXPECT(startup.resolution.charged_images.empty());
    EXPECT(startup.resolution.artwork.size() == 1);
    EXPECT(!startup.resolution.artwork[0].named_winner.has_value());
    EXPECT(startup.resolution.artwork[0].candidates[0].reason == "original");
}

TEST(hud_startup_broken_pack_logs_and_falls_back_to_next_pack) {
    HudStartupFixture fixture;
    fixture.add_named_pack("broken-hud", {{"compass/frame", "ui/compass.rgba"}});
    // Corrupt the MW3H header while preserving the declared file size.
    write_bytes(fixture.library / "broken-hud/ui/compass.rgba",
                std::string("BAD!") + std::string(40, '\0'));
    fixture.add_named_pack("good-hud", {{"compass/frame", "ui/compass.rgba"}});
    write_bytes(fixture.library / "visuals.txt", "pack=broken-hud\npack=good-hud\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;

    const auto startup = prepare_hud_startup(input);
    EXPECT(startup.has_context);
    EXPECT(startup.resolution.artwork.size() == 1);
    EXPECT(startup.resolution.artwork[0].named_winner.has_value());
    EXPECT(startup.resolution.artwork[0].named_winner->pack_id == "good-hud");
    EXPECT(startup.resolution.artwork[0].candidates.size() == 2);
    EXPECT(startup.resolution.artwork[0].candidates[0].pack_id == "broken-hud");
    EXPECT(startup.resolution.artwork[0].candidates[0].reason == "invalid");
    EXPECT(startup.resolution.artwork[0].candidates[1].pack_id == "good-hud");
    EXPECT(startup.resolution.artwork[0].candidates[1].reason == "available");
    const bool logged_resource_invalid =
        std::any_of(startup.log_lines.begin(), startup.log_lines.end(), [](const std::string &line) {
            return line.find("hud-resource-invalid: Pack visuals:") == 0;
        });
    EXPECT(logged_resource_invalid);
}

TEST(hud_startup_legacy_hud_included_and_menu_excluded_without_invented_keys) {
    HudStartupFixture fixture;
    const Json menu_reg = {{"schema_version", 2},
                           {"payload_profile", "prepared-ui-v1"},
                           {"kind", "menu"},
                           {"sprites", {{"0000000000000001", "ui/sprites/0000000000000001.rgba"}}},
                           {"background", nullptr}};
    const Json hud_reg = {{"schema_version", 2},
                          {"payload_profile", "prepared-ui-v1"},
                          {"kind", "hud"},
                          {"sprites", {{"0000000000000002", "ui/sprites/0000000000000002.rgba"}}},
                          {"background", nullptr}};
    fixture.add_pack(
        "legacy-mix",
        {{"visuals", Json::array({{{"target", "game:mw3"},
                                   {"kind", "ui"},
                                   {"files", {{"registry", "ui/menu.json"}}}},
                                  {{"target", "game:mw3"},
                                   {"kind", "ui"},
                                   {"files", {{"registry", "ui/hud.json"}}}}})}},
        {{"ui/menu.json", menu_reg.dump()},
         {"ui/hud.json", hud_reg.dump()},
         {"ui/sprites/0000000000000001.rgba", make_mw3h()},
         {"ui/sprites/0000000000000002.rgba", make_mw3h()}});
    write_bytes(fixture.library / "visuals.txt", "pack=legacy-mix\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;

    const auto startup = prepare_hud_startup(input);
    EXPECT(startup.has_context);
    EXPECT(startup.resolution.artwork.empty());
    EXPECT(startup.packs.size() == 1);
    EXPECT(startup.packs[0].legacy_hud.size() == 1);
    EXPECT(startup.packs[0].legacy_hud[0].binding_index == 1);
    EXPECT(startup.packs[0].legacy_hud[0].ui_kind == "hud");
    EXPECT(startup.packs[0].legacy_hud[0].sprites.size() == 1);
    EXPECT(startup.packs[0].legacy_hud[0].sprites[0].identity == 2);
}

TEST(hud_startup_respects_clash_dependency_and_needs_gameplay) {
    HudStartupFixture fixture;
    fixture.add_named_pack("clashed", {{"compass/frame", "ui/compass.rgba"}});
    write_bytes(fixture.write_dir / "mods/clashed/mod.txt", "name=Player Clashed\n");
    fixture.add_named_pack("gated", {{"heat/meter", "ui/heat.rgba"}}, /*needs_gameplay=*/true);
    write_bytes(fixture.library / "visuals.txt", "pack=clashed\npack=gated\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;

    auto startup = prepare_hud_startup(input);
    EXPECT(startup.pack_order == std::vector<std::string>({"gated"}));
    EXPECT(startup.resolution.artwork.size() == 2);
    EXPECT(!startup.resolution.artwork[0].named_winner.has_value());
    EXPECT(!startup.resolution.artwork[1].named_winner.has_value());
    EXPECT(startup.resolution.artwork[1].candidates[0].reason == "not-selected");

    input.mounted_mod_roots = {(fixture.library / "gated/mod").generic_string()};
    startup = prepare_hud_startup(input);
    EXPECT(startup.resolution.artwork[1].named_winner.has_value());
    EXPECT(startup.resolution.artwork[1].named_winner->pack_id == "gated");
}

TEST(hud_startup_report_dependencies_use_the_requested_entry) {
    HudStartupFixture fixture;
    fixture.add_pack("provider", {{"gameplay", {{"root", "mod"}}}},
                     {{"mod/mod.txt", "name=Provider\n"}});
    fixture.add_named_pack("dependent", {{"compass/frame", "ui/compass.rgba"}});
    const auto manifest_path = fixture.library / "dependent/pack.json";
    Json manifest;
    std::ifstream(manifest_path) >> manifest;
    manifest["dependencies"] = Json::array({{{"id", "provider"}}});
    write_bytes(manifest_path, manifest.dump());
    write_bytes(fixture.library / "visuals.txt", "pack=dependent\n");
    write_bytes(fixture.write_dir / "campaigns/ia/mods.txt", "mod=provider\n");
    for (const std::string entry : {"mw3", "ia"}) {
        HudStartupInput input;
        input.pack_library = fixture.library.generic_string();
        input.write_dir = fixture.write_dir.generic_string();
        input.selection = read_pack_visuals_selection(input.pack_library);
        input.mode = HudMode::core_critical;
        input.entry = entry;
        if (entry == "ia")
            input.mounted_mod_roots = {(fixture.library / "provider/mod").generic_string()};
        const auto startup = prepare_hud_startup(input);
        ContentReportOptions options;
        options.hud_mode = "core-critical";
        options.entry = entry;
        const auto report = Json::parse(content_report(
            fixture.install.generic_string(), fixture.write_dir.generic_string(),
            fixture.library.generic_string(), "test-1.0", options));
        EXPECT(report["hud"]["context"]["pack_order"] == Json(startup.pack_order));
        EXPECT(report["hud"]["artwork"][0].contains("named_winner") == (entry == "ia"));
        EXPECT(startup.resolution.artwork[0].named_winner.has_value() == (entry == "ia"));
        // Contract 3: an unmet dependency for this entry makes the candidate unselected,
        // not invalid, and adds no problem to the source row, which answers for any entry.
        const auto &candidate = report["hud"]["artwork"][0]["candidates"][0];
        EXPECT(candidate["valid"] == true);
        EXPECT(candidate["selected"] == (entry == "ia"));
        EXPECT(candidate["reason"] == (entry == "ia" ? "available" : "not-selected"));
        for (const auto &source : report["sources"])
            if (source["id"] == "dependent")
                EXPECT(source["problems"].empty());
    }
}

// Old hash packs from the pack builder declare no `format` for their sprites; contract 1
// makes it optional, so their legacy HUD binding must still reach the selection.
TEST(hud_startup_legacy_sprite_without_declared_format_is_kept) {
    HudStartupFixture fixture;
    const Json hud_reg = {{"schema_version", 2},
                          {"payload_profile", "prepared-ui-v1"},
                          {"kind", "hud"},
                          {"sprites", {{"0000000000000002", "ui/sprites/0000000000000002.rgba"}}},
                          {"background", nullptr}};
    fixture.add_pack("legacy",
                     {{"visuals", Json::array({{{"target", "game:mw3"},
                                                {"kind", "ui"},
                                                {"files", {{"registry", "ui/hud.json"}}}}})}},
                     {{"ui/hud.json", hud_reg.dump()},
                      {"ui/sprites/0000000000000002.rgba", make_mw3h()}});
    const auto manifest_path = fixture.library / "legacy/pack.json";
    Json manifest;
    std::ifstream(manifest_path) >> manifest;
    manifest["files"]["ui/sprites/0000000000000002.rgba"].erase("format");
    write_bytes(manifest_path, manifest.dump());
    write_bytes(fixture.library / "visuals.txt", "pack=legacy\n");

    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;
    const auto startup = prepare_hud_startup(input);
    EXPECT(startup.packs.size() == 1);
    EXPECT(startup.packs[0].legacy_hud.size() == 1);
    EXPECT(!startup.packs[0].legacy_hud.empty() &&
           startup.packs[0].legacy_hud[0].sprites.size() == 1);
}

// Contract 3: original mode never hides an error. A bad MW3H header is reported as
// hud-resource-invalid in both modes, and the record is invalid in both.
TEST(hud_startup_report_original_mode_still_reports_bad_image_header) {
    HudStartupFixture fixture;
    fixture.add_named_pack("broken", {{"compass/frame", "ui/compass.rgba"}});
    std::string corrupt = make_mw3h();
    corrupt.replace(0, 4, "BAD!");
    write_bytes(fixture.library / "broken/ui/compass.rgba", corrupt);
    // Keep the declared hash and size in step so only the header is wrong.
    const auto manifest_path = fixture.library / "broken/pack.json";
    Json manifest;
    std::ifstream(manifest_path) >> manifest;
    platform::integrity::Sha256 hash;
    hash.update(corrupt.data(), corrupt.size());
    manifest["files"]["ui/compass.rgba"]["sha256"] = hash.hex();
    write_bytes(manifest_path, manifest.dump());
    write_bytes(fixture.library / "visuals.txt", "pack=broken\n");
    for (const std::string mode : {"original", "core-critical"}) {
        ContentReportOptions options;
        options.hud_mode = mode;
        const auto report = Json::parse(content_report(
            fixture.install.generic_string(), fixture.write_dir.generic_string(),
            fixture.library.generic_string(), "test-1.0", options));
        bool reported = false;
        for (const auto &source : report["sources"])
            if (source["id"] == "broken")
                for (const auto &problem : source["problems"])
                    reported = reported || problem["code"] == "hud-resource-invalid";
        EXPECT(reported);
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["valid"] == false);
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["reason"] == "invalid");
    }
}

namespace {
// Runs launch selection and the content report over one fixture with the same inputs.
struct ParityRun {
    HudStartupResult startup;
    Json report;
};

ParityRun run_parity(const HudStartupFixture &fixture, const std::string &entry = "mw3",
                     const std::vector<std::string> &mounted_mod_roots = {}) {
    ParityRun run;
    HudStartupInput input;
    input.pack_library = fixture.library.generic_string();
    input.write_dir = fixture.write_dir.generic_string();
    input.selection = read_pack_visuals_selection(input.pack_library);
    input.mode = HudMode::core_critical;
    input.entry = entry;
    input.mounted_mod_roots = mounted_mod_roots;
    run.startup = prepare_hud_startup(input);
    ContentReportOptions options;
    options.hud_mode = "core-critical";
    options.entry = entry;
    run.report = Json::parse(content_report(fixture.install.generic_string(),
                                            fixture.write_dir.generic_string(),
                                            fixture.library.generic_string(), "test-1.0", options));
    return run;
}

bool log_has(const std::vector<std::string> &lines, const std::string &text) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string &line) {
        return line.find(text) != std::string::npos;
    });
}

// The report's problem codes for the source with this id; empty if it is not listed.
std::vector<std::string> report_problem_codes(const Json &report, const std::string &id) {
    std::vector<std::string> codes;
    for (const auto &source : report["sources"])
        if (source["id"] == id)
            for (const auto &problem : source["problems"])
                codes.push_back(problem["code"].get<std::string>());
    return codes;
}

bool contains(const std::vector<std::string> &values, const std::string &value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}
} // namespace

// Contract 3: the report's HUD context matches the launch selection. A listed pack with a
// valid manifest whose gameplay mod.txt would not load is left out of both, and named with
// the same code; the next listed pack wins. Its binding does not need gameplay, so only
// this rule removes it.
TEST(hud_startup_and_report_leave_out_a_pack_whose_gameplay_mod_does_not_load) {
    struct Case {
        std::string mod_txt;
        std::string code; // empty when the mod.txt loads
    };
    const std::vector<Case> cases = {
        {"name=Broken\n", ""},
        // A pack mod.txt may start with a UTF-8 BOM; startup's pack reader strips it.
        {"\xef\xbb\xbfname=Good\n", ""},
        // Past content_io::kTextLimit: valid in the file table, unreadable as mod.txt.
        {"name=Broken\n" + std::string(1024 * 1024, '#'), "mod-text-unreadable"},
        // Read, but mod_parse refuses it.
        {"version=1.0\n", "mod-invalid"},
    };
    for (const auto &test_case : cases) {
        HudStartupFixture fixture;
        fixture.add_named_pack("broken", {{"compass/frame", "ui/compass.rgba"}},
                               /*needs_gameplay=*/false, test_case.mod_txt);
        fixture.add_named_pack("fallback", {{"compass/frame", "ui/compass.rgba"}});
        write_bytes(fixture.library / "visuals.txt", "pack=broken\npack=fallback\n");
        const auto run = run_parity(fixture);

        const bool loads = test_case.code.empty();
        const std::vector<std::string> expected_order =
            loads ? std::vector<std::string>{"broken", "fallback"}
                  : std::vector<std::string>{"fallback"};
        const std::string expected_winner = loads ? "broken" : "fallback";
        EXPECT(run.startup.pack_order == expected_order);
        EXPECT(run.report["hud"]["context"]["pack_order"] == Json(run.startup.pack_order));
        EXPECT(run.startup.resolution.artwork.size() == 1);
        EXPECT(run.startup.resolution.artwork[0].named_winner.has_value());
        EXPECT(run.startup.resolution.artwork[0].named_winner->pack_id == expected_winner);
        EXPECT(run.report["hud"]["artwork"][0]["named_winner"]["pack_id"] == expected_winner);

        const auto codes = report_problem_codes(run.report, "broken");
        bool report_listed_it = false;
        for (const auto &source : run.report["sources"])
            if (source["id"] == "broken") {
                report_listed_it = true;
                EXPECT(source["used"] == loads);
            }
        EXPECT(report_listed_it);
        if (loads) {
            EXPECT(codes.empty());
            EXPECT(!log_has(run.startup.log_lines, "broken skipped"));
        } else {
            EXPECT(contains(codes, test_case.code));
            EXPECT(log_has(run.startup.log_lines,
                           test_case.code +
                               ": Pack visuals: broken skipped; its gameplay payload would not "
                               "load"));
        }
    }
}

// The player-mod clash check applies to HUD selection in the report as at launch.
TEST(hud_startup_and_report_agree_on_a_pack_id_clash) {
    HudStartupFixture fixture;
    fixture.add_named_pack("clashed", {{"compass/frame", "ui/compass.rgba"}});
    fixture.add_named_pack("fallback", {{"compass/frame", "ui/compass.rgba"}});
    write_bytes(fixture.write_dir / "mods/clashed/mod.txt", "name=Player Clashed\n");
    write_bytes(fixture.library / "visuals.txt", "pack=clashed\npack=fallback\n");
    const auto run = run_parity(fixture);
    EXPECT(run.startup.pack_order == std::vector<std::string>({"fallback"}));
    EXPECT(run.report["hud"]["context"]["pack_order"] == Json(run.startup.pack_order));
    EXPECT(run.report["hud"]["artwork"][0]["named_winner"]["pack_id"] == "fallback");
}

// A listed HUD pack that requires an unlisted pack whose gameplay mod.txt would not load:
// the provider's payload is not mounted on either path, so the dependent is left out of
// both. The control case with a good mod.txt admits it on both.
TEST(hud_startup_and_report_agree_on_a_dependency_with_a_broken_gameplay_mod) {
    for (const bool provider_loads : {true, false}) {
        HudStartupFixture fixture;
        fixture.add_pack("provider", {{"gameplay", {{"root", "mod"}}}},
                         {{"mod/mod.txt", provider_loads ? "name=Provider\n" : "version=1\n"}});
        fixture.add_named_pack("dependent", {{"compass/frame", "ui/compass.rgba"}});
        const auto manifest_path = fixture.library / "dependent/pack.json";
        Json manifest;
        std::ifstream(manifest_path) >> manifest;
        manifest["dependencies"] = Json::array({{{"id", "provider"}}});
        write_bytes(manifest_path, manifest.dump());
        write_bytes(fixture.library / "visuals.txt", "pack=dependent\n");
        write_bytes(fixture.write_dir / "campaigns/ia/mods.txt", "mod=provider\n");
        // Give launch the provider's root as mounted even when broken: the rule, not the
        // mount list, must decide.
        const auto run =
            run_parity(fixture, "ia", {(fixture.library / "provider/mod").generic_string()});
        const auto expected =
            provider_loads ? std::vector<std::string>{"dependent"} : std::vector<std::string>{};
        EXPECT(run.startup.pack_order == expected);
        EXPECT(run.report["hud"]["context"]["pack_order"] == Json(run.startup.pack_order));
    }
}

// Every folder of a multi-segment gameplay root is checked for a link, not only the last.
// A full pack cannot hold a link (its manifest is then unusable), so this calls the shared
// reader directly, as if `nested` became a junction after the manifest was read.
TEST(pack_gameplay_fault_refuses_a_link_on_any_gameplay_root_folder) {
    HudStartupFixture fixture;
    const auto pack = fixture.library / "linked";
    const auto target = fixture.root / "outside-nested";
    write_bytes(target / "mod/mod.txt", "name=Outside\n");
    fs::create_directories(pack);
    const auto alias = pack / "nested";
#if defined(_WIN32)
    const auto command = "mklink /J \"" + alias.string() + "\" \"" + target.string() + "\" >nul";
    const bool linked = std::system(command.c_str()) == 0;
#else
    std::error_code error;
    fs::create_directory_symlink(target, alias, error);
    const bool linked = !error;
#endif
    if (!linked) {
        std::printf("SKIP gameplay root link: cannot create a junction/symlink.\n");
        return;
    }
    const auto fault = pack_gameplay_fault(pack, "nested/mod");
    EXPECT(fault.code == "mod-unreadable");
    // The same folder reached without the link loads, so the link alone is refused.
    EXPECT(pack_gameplay_fault(fixture.root, "outside-nested/mod").code.empty());
    fs::remove(alias);
}
