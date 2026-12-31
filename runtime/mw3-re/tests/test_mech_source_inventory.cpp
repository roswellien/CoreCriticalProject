#include "check.h"
#include "named_resource_fixture.h"
#include "gamez/zclass/cls_zbd.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zclass/list.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zutil/zutl_zip.h"
#include "gamez/zeffect/zeff_anim_json.h"
#include "upgrades/mods/mech_donor_export.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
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
               const std::string &animation_node = "share_box") {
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
        EXPECT(zcls::write_zbd(("zbd/" + world_name + "/gamez.zbd").c_str()) == 0);
        zcls::classes_reset(); zmod::reset_pool();
        zutl::mounts() = saved_mounts;
    }
    Json collect() {
        return Json::parse(mech3::inventory_mech_source(source, {stock.generic_string()}, runtime));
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
    const auto own_error = fixture.refusal();
    if (!own_error.empty()) std::printf("own effect inventory: %s\n", own_error.c_str());
    EXPECT(own_error.empty());
    if (!own_error.empty()) return;
    EXPECT(fixture.collect().at("stock_services").at("sound.optionalsound").at("source") == "absent");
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
    for (const char *file : {"soil_step.wav", "soil_step_2s.wav"}) {
        put(fixture.stock / "zbd/sounds.zrd",
            std::string("\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ((\"CaseSound\" \"") +
            file + "\"))) \"SOUND_GROUPS\" ((\"CaseGroup\" (\"CaseSound\")))");
        put(fixture.stock / (std::string("zbd/") + file), overlay_wave(7));
        const auto result = fixture.collect();
        EXPECT(result.at("stock_services").at("sound.casegroup").at("source") == "stock");
        fs::remove(fixture.stock / (std::string("zbd/") + file));
        EXPECT(fixture.collect().at("stock_services").at("sound.casegroup").at("source") == "absent");
        put(fixture.stock / (std::string("zbd/") + file), "corrupt WAV");
        EXPECT(fixture.refusal().find("corrupt stock WAV") != std::string::npos);
        fs::remove(fixture.stock / (std::string("zbd/") + file));
    }
    put(fixture.stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SETS\" (\"mech\" () \"common\" ()) "
                                         "\"SOUND_GROUPS\" ((\"CaseGroup\" (\"CaseGroup\")))");
    EXPECT(fixture.refusal().find("cyclic") != std::string::npos);
}
