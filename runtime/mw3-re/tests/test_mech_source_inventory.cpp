#include "check.h"
#include "named_resource_fixture.h"
#include "gamez/zclass/cls_zbd.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zclass/list.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zutil/zutl_zip.h"
#include "gamez/zutil/zutl_zar.h"
#include "gamez/zeffect/zeff_anim_json.h"
#include "upgrades/mods/mech_donor_export.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
#include "upgrades/mods/content_io.h"
#include <cstdlib>
#include <cstring>
#include <nlohmann-json/json.hpp>

using namespace named_resource_fixture;
namespace {
using Json = nlohmann::json;
fs::path authored_payload() {
    return fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
           "tests/fixtures/complete-mech/payload";
}
Json effect(const std::string &name, const std::string &node = "share_box") {
    auto doc = Json::parse(read(authored_payload() / "mod/zbd/anim/bastion_eject.json"));
    doc["name"] = node;
    doc["anim_name"] = name;
    doc["anim_root_name"] = node;
    doc["nodes"][0]["name"] = node;
    doc["sequences"][0]["events"][0]["data"]["ObjectActiveState"]["node"] = node;
    return doc;
}
struct Fixture {
    PackTest test;
    const fs::path stock = test.root / "stock", source = test.root / "inventory";
    const fs::path mod = source / "payload/mod", runtime = test.root / "authored-runtime.bin";
    Json input = {{"version", 1}, {"roster", "forge"}, {"model", "forge"},
                  {"omissions", Json::array({"narc_visual", "chassis_voice"})}};
    std::string definition =
        "\"version\" (2) \"chicken\" (true) \"skins\" (\"Own\" ()) "
        "\"firepoints\" (\"gun\" (\"part\" (\"lhand\"))) "
        "\"animations\" (\"canned\" (\"eject\" (\"StockEject\"))) "
        "\"configurations\" (\"First\" (\"engine\" (\"rating\" (200)) "
        "\"weapons\" ((\"MGUN\" \"gun\"))))";
    Fixture() {
        mech3::mech_rows_clear();
        put(runtime, "authored runtime identity; never executed");
        put(mod / "mod.txt", "name=Forge\nmech=forge tech=clan mass=50 class=medium model=forge\n");
        publish();
        put(stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ())");
        weapons("\"MGUN\" (\"MASS\" (\"clan\" (1.0 1.0) \"sphere\" (1.0 1.0)) "
                "\"FLYOUT\" (\"MODEL\" (\"Tracer\") \"MODEL_ANIMATION\" (\"Turn\")))");
        std::string image(24, '\0'); image[4] = 1;
        put(stock / "zbd/rimage.zbd", image);
        world("t1");
    }
    void publish() {
        put(source / "inventory-input.json", input.dump());
        put(mod / "zbd/dfn_forge.zrd", definition);
    }
    void weapons(const std::string &entries) {
        put(stock / "zbd/weapons.zrd", "\"VERSION\" (2) \"BALLISTICS\" (" + entries + ")");
    }
    void world(const std::string &world_name, const std::string &animation = "",
               const std::string &animation_node = "share_box", bool with_fog = false) {
        const std::vector<std::string> names = {"StockEject", "mech_splash", "nuke_splash",
                                               "cpit_effects_explosion", "soilDefault"};
        auto all = names;
        if (!animation.empty()) all.push_back(animation);
        Json metadata = {{"mission", "MwT1V12De"}, {"gravity", -9.8}, {"anim_def_names", all},
                         {"script_names", Json::array()}, {"anim_list", Json::array()}};
        std::vector<uint8_t> bytes;
        std::string why;
        EXPECT(zeff::anim_from_json([&](const std::string &file) {
            if (file == "metadata.json") return metadata.dump();
            for (const auto &name : all)
                if (file == name + ".json") return effect(name, name == animation ? animation_node : "share_box").dump();
            return std::string();
        }, &bytes, nullptr, &why));
        put(stock / ("zbd/" + world_name + "/anim.zbd"), std::string(bytes.begin(), bytes.end()));
        auto saved_mounts = zutl::mounts();
        zutl::mounts() = {};
        zutl::set_write_dir(stock.generic_string());
        zcls::classes_reset(); zmod::models() = {}; zmod::materials_free(); zimg::textures() = {};
        for (const char *name : {"share_box", "Tracer", "lleg_stub01.flt", "rleg_stub01.flt",
                                 "larm_stub01.flt", "rarm_stub01.flt"}) {
            auto *node = zcls::object3d_create();
            zcls::node_set_name(node, name);
        }
        if (with_fog) {
            auto *world = zcls::world_create();
            zcls::node_set_name(world, "AuthoredWorld");
            zcls::world_set_fog_color(world, 0.2f, 0.4f, 0.6f);
            zcls::world_set_fog_range(world, 20.0f, 400.0f);
        }
        EXPECT(zcls::write_zbd(("zbd/" + world_name + "/gamez.zbd").c_str()) == 0);
        zcls::classes_reset(); zmod::reset_pool();
        zutl::mounts() = saved_mounts;
    }
    Json collect() {
        const auto result = Json::parse(mech3::inventory_mech_source(source, {stock.generic_string()}, runtime));
        // The Python contract test consumes real native fixture output, never a
        // hand-maintained approximation of the inventory writer's JSON.
        if (const auto *folder = std::getenv("MW3_DONOR_TEST_CONTRACT_DIR")) {
            static size_t index = 0;
            put(fs::u8path(folder) / ("inventory-" + std::to_string(index++) + ".json"), result.dump());
        }
        return result;
    }
    std::string refusal() {
        try { collect(); } catch (const std::exception &error) { return error.what(); }
        return {};
    }
    void own_effect(const std::string &name, const Json &doc) {
        put(mod / ("zbd/anim/" + name + ".json"), doc.dump());
        auto node = read(authored_payload() / "mod/zbd/anim/bastion_print.flt.json");
        for (size_t at = 0; (at = node.find("bastion", at)) != std::string::npos; at += 5)
            node.replace(at, 7, "forge");
        put(mod / "zbd/anim/forge_print.flt.json", node);
    }
};
} // namespace

TEST(mech_source_inventory_final_inputs_soils_case_worlds_and_state) {
    Fixture fixture;
    const auto before = snapshot(fixture.source), stock_before = snapshot(fixture.stock);
    const auto mounts = zutl::mounts();
    const auto result = fixture.collect();
    EXPECT(result.at("version") == 1 && result.at("worlds") == Json::array({"t1"}));
    EXPECT(result.at("soils").size() == 22 && result.at("failures").empty());
    const auto &services = result.at("stock_services");
    EXPECT(services.at("model-animation.turn").at("source") == "absent");
    EXPECT(services.at("node.tracer").at("evidence")[0].at("lookup_name") == "Tracer");
    EXPECT(services.at("effect.stockeject").at("evidence")[0].at("lookup_name") == "StockEject");
    EXPECT(services.at("sound.mech_engine").at("source") == "absent");
    EXPECT(services.at("weapon.mgun").at("evidence").size() == 1);
    EXPECT(services.at("weapon.mgun").at("evidence")[0].at("lookup_name") == "MGUN");
    EXPECT(snapshot(fixture.source) == before && snapshot(fixture.stock) == stock_before);
    EXPECT(mech3::mech_count() == mech3::kBuiltinMechs && zcls::node_live() == 0);
    EXPECT(zutl::mounts().write == mounts.write && zutl::mounts().read == mounts.read);
    EXPECT(fixture.collect() == result);
    fixture.definition += " "; fixture.publish();
    EXPECT(fixture.collect().at("definition").at("sha256") != result.at("definition").at("sha256"));
    std::string typed;
    {
        zutl_zip::ScratchFile text(fixture.definition.data(), fixture.definition.size());
        std::unique_ptr<zrdr::Node, decltype(&zrdr::free_node)> tree(zrdr::parse_text(text.file), zrdr::free_node);
        EXPECT(tree && zrdr::to_json(*tree, &typed));
    }
    fs::remove(fixture.mod / "zbd/dfn_forge.zrd");
    put(fixture.mod / "zbd/reader/dfn_forge.zrd.json", typed);
    const auto typed_result = fixture.collect();
    EXPECT(typed_result.at("stock_services") == result.at("stock_services"));
    EXPECT(typed_result.at("soils") == result.at("soils"));
    fixture.world("t1", "thor_destroy");
    put(fixture.mod / "zbd/mech-stock-shares.json",
        "{\"version\":1,\"shares\":[{\"mech\":\"forge\",\"kind\":\"effect\",\"slot\":\"destroy\",\"stock\":\"thor_destroy\"}]}");
    EXPECT(fixture.collect().at("stock_services").at("effect.thor_destroy").at("source") == "stock");
    fixture.world("t1", "thor_destroy", "missing_node");
    EXPECT(fixture.refusal().find("effect/thor_destroy") != std::string::npos);
}

TEST(mech_source_inventory_omissions_ambiguity_foreign_files_and_namespace) {
    Fixture fixture;
    const auto original = fixture.input;
    for (const auto &bad : {Json(nullptr), Json::array({"narc_visual", "narc_visual"}), Json::array({"other"})}) {
        fixture.input["omissions"] = bad; fixture.publish();
        EXPECT(!fixture.refusal().empty());
        EXPECT(mech3::mech_count() == mech3::kBuiltinMechs && zcls::node_live() == 0);
    }
    fixture.input = original; fixture.input.erase("omissions"); fixture.publish();
    EXPECT(!fixture.refusal().empty());
    fixture.input = original; fixture.publish();
    put(fixture.mod / "zbd/reader/dfn_forge.zrd.json", "[]");
    EXPECT(fixture.refusal().find("exactly one") != std::string::npos);
    fs::remove(fixture.mod / "zbd/reader/dfn_forge.zrd.json");
    put(fixture.source / "unexpected.txt", "cannot hide unrelated files");
    EXPECT(fixture.refusal().find("unexpected") != std::string::npos);
    fs::remove(fixture.source / "unexpected.txt");
    put(fixture.mod / "hidden.bin", "not traversed");
    EXPECT(fixture.refusal().find("untraversed") != std::string::npos);
    fs::remove(fixture.mod / "hidden.bin");
    fixture.input["model"] = "orion"; fixture.publish();
    EXPECT(!fixture.refusal().empty());
}

TEST(mech_source_inventory_present_animation_requires_every_world_node) {
    Fixture fixture;
    fixture.world("t1", "Turn", "missing_node");
    EXPECT(fixture.refusal().find("effect/turn") != std::string::npos);
    fixture.world("t1", "Turn");
    auto result = fixture.collect();
    EXPECT(result.at("stock_services").at("effect.turn").at("source") == "stock");
    fixture.world("t2");
    EXPECT(fixture.refusal().find("effect/turn") != std::string::npos);
    put(fixture.stock / "zbd/t2/anim.zbd", "corrupt");
    EXPECT(fixture.refusal().find("invalid native animation") != std::string::npos);
}

TEST(mech_source_inventory_all_configurations_burst_airstrike_and_cycles) {
    Fixture fixture;
    fixture.weapons("\"MGUN\" (\"MASS\" (\"clan\" (1.0 1.0)) \"BURST\" (\"wep\" (\"Pellet\")) "
                    "\"U_DESIGNATE_AIRSTRIKE\" (\"Strike\")) \"Pellet\" () "
                    "\"Strike\" (\"MASS\" (\"clan\" (1.0 1.0))) \"TAG\" (\"MASS\" (\"clan\" (1.0 1.0)))");
    const auto at = fixture.definition.rfind(')');
    fixture.definition.insert(at, " \"Other\" (\"engine\" (\"rating\" (200)) \"weapons\" ((\"TAG\" \"gun\")) "
                                 "\"equipment\" ((\"jjets\" \"torso\")))");
    // An equipped second configuration must require the canned jet effect.
    fixture.publish();
    EXPECT(fixture.refusal().find("jumpjets") != std::string::npos);
    const auto canned = fixture.definition.find("\"eject\" (\"StockEject\")");
    fixture.definition.insert(canned, "\"jumpjets\" (\"StockEject\") "); fixture.publish();
    const auto services = fixture.collect().at("stock_services");
    for (const char *key : {"weapon.mgun", "weapon.pellet", "weapon.strike", "weapon.tag"})
        EXPECT(services.contains(key));
    fixture.weapons("\"MGUN\" (\"MASS\" (\"clan\" (1.0 1.0)) \"BURST\" (\"wep\" (\"MGUN\")))");
    EXPECT(fixture.refusal().find("cyclic") != std::string::npos);
}

TEST(mech_source_inventory_own_effect_dependencies_cycles_and_omission_conflicts) {
    Fixture fixture;
    auto doc = effect("forge_eject", "forge_print.flt");
    doc["static_sounds"] = Json::array({{{"name", "OptionalSound"}, {"pad", nullptr}}});
    fixture.own_effect("forge_eject", doc);
    fixture.definition.replace(fixture.definition.find("StockEject"), 10, "forge_eject"); fixture.publish();
    const auto canned_at = fixture.definition.find("\"forge_eject\"");
    fixture.definition.insert(canned_at + std::string("\"forge_eject\"").size(),
                              " \"node\" (\"forge_print.flt\")");
    fixture.publish();
    const auto own_node_path = fixture.mod / "zbd/anim/forge_print.flt.json";
    auto own_node = Json::parse(read(own_node_path));
    own_node["nodes"][0]["name"] = "forge_different_json_root";
    put(own_node_path, own_node.dump());
    const auto own_error = fixture.refusal();
    if (!own_error.empty()) std::printf("own effect inventory: %s\n", own_error.c_str());
    EXPECT(own_error.empty());
    if (!own_error.empty()) return;
    EXPECT(fixture.collect().at("stock_services").at("sound.optionalsound").at("source") == "absent");
    const auto own_services = fixture.collect().at("stock_services");
    EXPECT(own_services.contains("node.forge_print.flt"));
    if (own_services.contains("node.forge_print.flt")) {
        EXPECT(own_services.at("node.forge_print.flt").at("source") == "own");
        EXPECT(own_services.at("node.forge_print.flt").at("evidence")[0].at("lookup_name") == "forge_print.flt");
    }
    EXPECT(!own_services.contains("node.forge_different_json_root"));
    doc["puffers"] = Json::array({Json::object()}); fixture.own_effect("forge_eject", doc);
    EXPECT(fixture.refusal().find("puffers") != std::string::npos);
    doc["puffers"] = nullptr;
    doc["anim_refs"] = Json::array({{{"CallAnimation", {{"name", "forge_eject"}, {"name_pad", nullptr}}}}});
    fixture.own_effect("forge_eject", doc);
    EXPECT(fixture.refusal().find("cyclic") != std::string::npos);
    doc["anim_refs"] = nullptr;
    doc["activ_prereqs"] = Json::array({{{"Animation", {{"name", "forge_eject"}, {"required", true}}}}});
    fixture.own_effect("forge_eject", doc);
    EXPECT(fixture.refusal().find("cyclic") != std::string::npos);
    doc["activ_prereqs"] = nullptr; fixture.own_effect("forge_eject", doc);
    fixture.own_effect("forge_default", effect("forgeDefault", "forge_print.flt"));
    bool own_soil = false;
    const auto own_soils = fixture.collect().at("soils");
    for (const auto &soil : own_soils)
        own_soil |= soil.at("kind") == "effect" && soil.at("slot") == "default" && soil.at("source") == "own";
    EXPECT(own_soil);
    const auto canned = fixture.definition.find("\"eject\"");
    fixture.definition.insert(canned, "\"narc\" (\"StockEject\") "); fixture.publish();
    EXPECT(fixture.refusal().find("NARC") != std::string::npos);
    fixture.definition.erase(canned, std::string("\"narc\" (\"StockEject\") ").size()); fixture.publish();
    put(fixture.mod / "audio/voice.wav", overlay_wave(7));
    put(fixture.mod / "zbd/named-overlays.json",
        "{\"version\":1,\"images\":[],\"sounds\":[{\"name\":\"mech_forge\",\"set\":\"mech\",\"file\":\"audio/voice.wav\"}]}");
    EXPECT(fixture.refusal().find("chassis_voice") != std::string::npos);
    fixture.input["omissions"] = Json::array({"narc_visual"}); fixture.publish();
    put(fixture.stock / "zbd/stock.wav", overlay_wave(11));
    put(fixture.stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SETS\" (\"mech\" ((\"mech_thor\" \"stock.wav\")) \"common\" ())");
    put(fixture.mod / "zbd/mech-stock-shares.json",
        "{\"version\":1,\"shares\":[{\"mech\":\"forge\",\"kind\":\"voice\",\"slot\":\"model\",\"stock\":\"mech_thor\"}]}");
    EXPECT(fixture.refusal().find("both own and shared") != std::string::npos);
}

TEST(mech_source_inventory_native_sound_groups_10_12_shapes_and_corrupt_wav) {
    Fixture fixture;
    fixture.weapons("\"MGUN\" (\"MASS\" (\"clan\" (1.0 1.0)) \"FIRE\" (\"SOUND\" (\"CaseGroup\")))");
    // Authored versions of the file naming used by the two stock definitions.
    // These tests do not impersonate the recognized original reader-bank hash.
    for (const char *file : {"soil_step.wav", "soil_step_2s.wav", "nested\\SoilStep.WAV"}) {
        put(fixture.stock / "zbd/sounds.zrd",
            std::string("\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ((\"CaseSound\" \"") +
            file + "\"))) \"SOUND_GROUPS\" ((\"CaseGroup\" (\"CaseSound\")))");
        const auto wave_path = fixture.stock / zutl::host((std::string("zbd/") + file).c_str());
        put(wave_path, overlay_wave(7));
        const auto result = fixture.collect();
        EXPECT(result.at("stock_services").at("sound.casegroup").at("source") == "stock");
        const auto &evidence = result.at("stock_services").at("sound.casegroup").at("evidence");
        EXPECT(evidence[0].at("lookup_name") == "CaseGroup");
        bool member = false;
        for (const auto &row : evidence) {
            EXPECT(row.at("path").get<std::string>().find('\\') == std::string::npos);
            member |= row.at("lookup_name") == "CaseSound";
        }
        EXPECT(member);
        fs::remove(wave_path);
        EXPECT(fixture.collect().at("stock_services").at("sound.casegroup").at("source") == "absent");
        put(wave_path, "corrupt WAV");
        EXPECT(fixture.refusal().find("corrupt stock WAV") != std::string::npos);
        fs::remove(wave_path);
        // Exercise container/member evidence as well as the loose-file fallback.
        auto bank = overlay_wave(7);
        zutl_zar::Entry entry{};
        entry.length = static_cast<uint32_t>(bank.size());
        std::memcpy(entry.name, file, std::strlen(file) + 1);
        bank.append(reinterpret_cast<const char *>(&entry), sizeof entry);
        overlay_word(bank, 1);
        overlay_word(bank, 1);
        put(fixture.stock / "zbd/soundsH.zbd", bank);
        const auto archived = fixture.collect();
        bool archived_wave = false;
        for (const auto &row : archived.at("stock_services").at("sound.casegroup").at("evidence")) {
            if (!row.contains("container")) continue;
            EXPECT(row.at("container") == "zbd/soundsH.zbd");
            EXPECT(row.at("path") == zutl::host(file) && row.at("member") == zutl::host(file));
            archived_wave = true;
        }
        EXPECT(archived_wave);
        fs::remove(fixture.stock / "zbd/soundsH.zbd");
    }
    put(fixture.stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ()) "
                                         "\"SOUND_GROUPS\" ((\"CaseGroup\" (\"CaseGroup\")))");
    EXPECT(fixture.refusal().find("cyclic") != std::string::npos);
}

// MW3's own soundsH.zbd and soundsL.zbd list some sounds more than once.
TEST(mech_source_inventory_accepts_repeated_sounds_only_when_identical) {
    Fixture fixture;
    const auto bank_with = [&](const std::string &first, const std::string &second) {
        zutl_zar::Entry entries[2]{};
        entries[0].length = static_cast<uint32_t>(first.size());
        std::strcpy(entries[0].name, "button.wav");
        entries[1].start = entries[0].length;
        entries[1].length = static_cast<uint32_t>(second.size());
        std::strcpy(entries[1].name, "Button.WAV");
        auto bank = first + second;
        bank.append(reinterpret_cast<const char *>(entries), sizeof entries);
        overlay_word(bank, 1);
        overlay_word(bank, 2);
        put(fixture.stock / "zbd/soundsH.zbd", bank);
    };
    const auto sound = overlay_wave(7);
    bank_with(sound, sound);
    EXPECT(fixture.refusal().empty());
    auto same_length = sound;
    same_length.back() ^= 1;
    for (const auto &other : {same_length, overlay_wave(9), sound + "x"}) {
        bank_with(sound, other);
        EXPECT(fixture.refusal().find("ambiguous stock member name: Button.WAV") != std::string::npos);
    }
}

// Made-up archives can't show what MW3's own files hold, so this one reads a real install.
// It only reads. MW3_DONOR_TEST_INSTALL names an install other than the build's MW3_GAME_DIR.
TEST(mech_source_inventory_reads_a_real_install) {
    const char *chosen = std::getenv("MW3_DONOR_TEST_INSTALL");
    const auto install = fs::absolute(fs::u8path(chosen ? chosen : MW3_GAME_DIR)).lexically_normal();
    const auto sound_bank = install / "zbd/soundsH.zbd";
    if (!fs::is_regular_file(sound_bank)) {
        std::printf("  skipped: no MechWarrior 3 install at %s (set MW3_DONOR_TEST_INSTALL)\n",
                    install.u8string().c_str());
        EXPECT(chosen == nullptr);
        return;
    }
    Fixture fixture;
    // The made-up "StockEject" isn't in MW3, so this mech brings its own eject effect.
    fixture.own_effect("forge_eject", effect("forge_eject", "forge_print.flt"));
    const std::string made_up = "\"StockEject\"";
    fixture.definition.replace(fixture.definition.find(made_up), made_up.size(),
                               "\"forge_eject\" \"node\" (\"forge_print.flt\")");
    fixture.publish();
    const auto size_before = fs::file_size(sound_bank);
    const auto written_before = fs::last_write_time(sound_bank);
    Json result;
    try {
        result = Json::parse(
            mech3::inventory_mech_source(fixture.source, {install.generic_u8string()}, fixture.runtime));
    } catch (const std::exception &error) {
        std::printf("  the real install was refused: %s\n", error.what());
        EXPECT(false);
        return;
    }
    EXPECT(result.at("failures").empty());
    EXPECT(result.at("worlds").size() > 1);
    bool sound_bank_recorded = false;
    for (const auto &input : result.at("stock_inputs"))
        sound_bank_recorded |= mech3::content_io::lower(input.at("path").get<std::string>()) == "zbd/soundsh.zbd";
    EXPECT(sound_bank_recorded);
    EXPECT(fs::file_size(sound_bank) == size_before && fs::last_write_time(sound_bank) == written_before);
}

TEST(mech_source_inventory_sorted_nested_wavs_and_case_resolved_root) {
    Fixture fixture;
    for (const char *name : {"nested/Root.WAV", "zbd/nested/Other.WAV", "zbd/Upper.WAV"})
        put(fixture.stock / name, overlay_wave(9));
    const auto result = fixture.collect();
    std::vector<std::string> paths;
    const auto &inputs = result.at("stock_inputs");
    for (size_t i = 0; i < inputs.size(); ++i)
        paths.push_back(inputs.at("root0.input" + std::to_string(i)).at("path"));
    EXPECT(std::is_sorted(paths.begin(), paths.end()));
    for (const char *name : {"nested/Root.WAV", "zbd/nested/Other.WAV", "zbd/Upper.WAV"})
        EXPECT(std::find(paths.begin(), paths.end(), name) != paths.end());
    const auto mixed_root = fixture.test.root / "StOcK";
    EXPECT(Json::parse(mech3::inventory_mech_source(fixture.source, {mixed_root.generic_string()}, fixture.runtime)) == result);
    // The fallback outside zbd must be in the initial snapshot too.
    fixture.weapons("\"MGUN\" (\"MASS\" (\"clan\" (1.0 1.0)) \"FIRE\" (\"SOUND\" (\"RootSound\")))");
    put(fixture.stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ((\"RootSound\" \"nested/Root.WAV\")))");
    EXPECT(fixture.collect().at("stock_services").at("sound.rootsound").at("source") == "stock");
    fs::resize_file(fixture.stock / "zbd/Upper.WAV", 64ull * 1024 * 1024 + 1);
    EXPECT(fixture.refusal().find("oversized loose stock WAV") != std::string::npos);
}

TEST(mech_source_inventory_rejects_unsafe_paths_before_traversal) {
    Fixture fixture;
    for (const auto &bad : {fixture.source / "child/../", fixture.source / "unused:stream",
                            fs::u8path("//server/share"), fs::u8path("\\\\?\\C:\\device"),
                            fixture.source / std::string("control\x01")}) {
        std::string error;
        try { mech3::inventory_mech_source(bad, {fixture.stock.generic_string()}, fixture.runtime); }
        catch (const std::exception &failure) { error = failure.what(); }
        EXPECT(error.find("inventory path") != std::string::npos);
    }
    const auto stock_before = snapshot(fixture.stock);
    try {
        mech3::inventory_mech_source(fixture.source, {(fixture.stock / "../stock").generic_string()}, fixture.runtime);
        EXPECT(false);
    } catch (const std::exception &error) { EXPECT(std::string(error.what()).find("'..'") != std::string::npos); }
    EXPECT(snapshot(fixture.stock) == stock_before);
}

TEST(mech_source_inventory_restores_notes_hooks_and_fog_on_success_and_failure) {
    Fixture fixture;
    fixture.world("t1", "", "share_box", true);
    const auto notes_before = zrdr::swap_load_notes({{"prior", "prior", "prior", "prior", ""}});
    const auto model_before = zmod::fog();
    const auto renderer_before = zrndr::fog_color();
    const auto device_before = zrndr::device_fog();
    const auto hook_before = zcls::open_hook();
    static int hook_calls = 0;
    hook_calls = 0;
    zcls::set_open_hook([](const char *, FILE *file) { ++hook_calls; return file; });
    zmod::fog().near_range = 123.0f;
    zrndr::fog_color().rgb[0] = 0.73f;
    zrndr::device_fog().color[0] = 98.0f;
    const auto expected_model = zmod::fog();
    const auto expected_renderer = zrndr::fog_color();
    const auto expected_device = zrndr::device_fog();
    const auto expected_hook = zcls::open_hook();
    const auto valid_sounds = read(fixture.stock / "zbd/sounds.zrd");
    const auto valid_weapons = read(fixture.stock / "zbd/weapons.zrd");
    const auto valid_definition = fixture.definition;
    for (const std::string corruption : {"", "sounds", "weapons", "definition"}) {
        put(fixture.stock / "zbd/sounds.zrd", valid_sounds);
        put(fixture.stock / "zbd/weapons.zrd", valid_weapons);
        fixture.definition = valid_definition;
        if (corruption == "sounds" || corruption == "weapons")
            put(fixture.stock / ("zbd/" + corruption + ".zrd"), "\"unterminated");
        // A source-definition refusal happens after the world has changed fog.
        if (corruption == "definition") fixture.definition = "\"unterminated";
        fixture.publish();
        const auto error = fixture.refusal();
        if (corruption.empty()) EXPECT(error.empty());
        else if (corruption == "definition")
            EXPECT(error.find("definition failed native text read") != std::string::npos);
        else EXPECT(error.find("corrupt loose native reader") != std::string::npos);
        EXPECT(zrdr::load_notes().size() == 1 && zrdr::load_notes()[0].wrong == "prior");
        EXPECT(zcls::open_hook() == expected_hook && hook_calls == 0);
        EXPECT(std::memcmp(&zmod::fog(), &expected_model, sizeof expected_model) == 0);
        EXPECT(std::memcmp(&zrndr::fog_color(), &expected_renderer, sizeof expected_renderer) == 0);
        EXPECT(std::memcmp(&zrndr::device_fog(), &expected_device, sizeof expected_device) == 0);
    }
    zrdr::swap_load_notes(notes_before);
    zcls::set_open_hook(hook_before);
    zmod::fog() = model_before;
    zrndr::fog_color() = renderer_before;
    zrndr::device_fog() = device_before;
}
