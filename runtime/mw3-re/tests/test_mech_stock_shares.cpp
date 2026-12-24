#include "gamez/zclass/cls_mechlib.h"
#include "gamez/zclass/cls_mechlib_json.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zeffect/zeff_anim_json.h"
#include "gamez/zsiscript/si_script_json.h"
#include "gamez/zutil/zutl_zar.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_data.h"
#include "mech3/mech_lib.h"
#include "mech3/mech_names.h"
#include "named_resource_fixture.h"
#include "upgrades/mods/mech_stock_shares.h"
using namespace named_resource_fixture;
// Stock-share fixtures use only authored banks, motions, PCM and pixels.
namespace {
std::string share_registry(const std::string &mech, const std::string &motion = "thor_fallf",
                           const std::string &voice = "mech_thor",
                           const std::string &icon = "icon_thor_green",
                           const std::string &effect = "thor_destroy") {
    return "{\"version\":1,\"shares\":[" + std::string("{\"mech\":\"") + mech +
           "\",\"kind\":\"motion\",\"slot\":\"fallf\",\"stock\":\"" + motion + "\"}," +
           "{\"mech\":\"" + mech + "\",\"kind\":\"voice\",\"slot\":\"model\",\"stock\":\"" + voice +
           "\"}," + "{\"mech\":\"" + mech + "\",\"kind\":\"icon\",\"slot\":\"green\",\"stock\":\"" +
           icon + "\"}," + "{\"mech\":\"" + mech +
           "\",\"kind\":\"effect\",\"slot\":\"destroy\",\"stock\":\"" + effect + "\"}]}";
}
std::string share_effect_json(const std::string &name) {
    return "{\"name\":\"share_box\",\"anim_name\":\"" + name +
           "\",\"anim_root_name\":\"share_box\","
           "\"has_callbacks\":false,\"auto_reset_node_states\":false,\"local_nodes_only\":false,"
           "\"proximity_damage\":false,\"active\":true,\"low_priority\":false,\"activation\":"
           "\"OnCall\","
           "\"execution\":\"None\",\"network_log\":null,\"save_log\":null,\"reset_time\":null,"
           "\"health\":0.0,"
           "\"activ_prereq_min_to_satisfy\":0,\"objects\":null,\"nodes\":[{\"name\":\"share_box\","
           "\"ptr\":1}],"
           "\"lights\":null,\"puffers\":null,\"dynamic_sounds\":null,\"static_sounds\":null,"
           "\"effects\":null,"
           "\"activ_prereqs\":null,\"anim_refs\":null,\"reset_state\":null,\"ptrs\":null,"
           "\"sequences\":[{"
           "\"name\":\"activate\",\"seq_state\":\"Initial\",\"reset_state\":\"Initial\","
           "\"pointer\":1,\"events\":[{"
           "\"start\":null,\"data\":{\"ObjectActiveState\":{\"node\":\"share_box\",\"state\":true}}"
           "}]}]}";
}
struct StockShareTest {
    OverlayTest test;
    const zeff::AnimState effects_before = zeff::anim();
    struct DataHooks : mech3::MechDataHooks {
        mech3::Handle anim_find(const char *name) override { return zeff::anim_find(name); }
        uint32_t game_multiplayer() override { return 0; }
        uint32_t game_instant_action() override { return 0; }
    } hooks;
    mech3::MechDataHooks *previous_hooks = &mech3::mech_data_hooks();
    zcls::Node *box = nullptr;
    std::string motion_json;
    StockShareTest(const std::string &references = "") {
        mech3::set_mech_data_hooks(&hooks);
        mech3::mech_rows_clear();
        mech3::clear_stock_shares({test.stock.generic_string()});
        for (const auto &[path, name] : std::vector<std::pair<fs::path, std::string>>{
                 {test.alpha, "alpha"}, {test.beta, "beta"}}) {
            fs::remove(path / mech3::kNamedOverlayFile);
            put(path / "mod.txt", "name=" + name + "\nmech=" + name +
                                      " tech=clan mass=70 class=heavy model=" + name + "\n");
            put(path / mech3::kStockShareFile,
                name == "alpha" ? share_registry(name)
                                : share_registry(name, "orion_fallb", "mech_orion",
                                                 "icon_orion_green", "orion_destroy"));
            put(path / ("zbd/dfn_" + name + ".zrd"), "()");
            put(path / ("zbd/mechlib/mech_" + name + ".flt.json"), "{}");
        }
        put(test.stock / "zbd/sounds.zrd", "\"SYNTAX\" (2) \"SOUND_PATH\" (\"zbd\") \"SETS\" "
                                           "(\"mech\" ((\"mech_thor\" \"stock.wav\" \"VOICE\" 1) "
                                           "(\"mech_orion\" \"orion.wav\" \"VOICE\" 1)))");
        put(test.stock / "zbd/orion.wav", overlay_wave(93));
        std::string bank(24, '\0');
        bank[4] = 1;
        bank[12] = 2;
        for (const auto &entry : std::vector<std::pair<std::string, int>>{
                 {"icon_thor_green", 104}, {"icon_orion_green", 124}}) {
            bank += entry.first + std::string(32 - entry.first.size(), '\0');
            overlay_word(bank, entry.second);
            overlay_word(bank, 0xffffffff);
        }
        bank += overlay_image(0x1f, true);
        bank += overlay_image(0x7e0, true);
        put(test.stock / "zbd/rimage.zbd", bank);
        std::string motion = "{\"loop_time\":1.0,\"frame_count\":2,\"parts\":[";
        for (const char *name :
             {"hip", "torso", "lfoot", "rfoot", "lcalf", "rcalf", "lthigh", "rthigh"}) {
            if (motion.back() != '[')
                motion += ',';
            motion += std::string("{\"name\":\"") + name + "\",\"frames\":[";
            const std::string frame = "{\"translation\":{\"x\":0,\"y\":1.5,\"z\":0},\"rotation\":{"
                                      "\"x\":0,\"y\":0,\"z\":0,\"w\":1}}";
            motion += frame + "," + frame + "]}";
        }
        motion += "]}";
        motion_json = motion;
        std::vector<uint8_t> bytes;
        std::string why;
        EXPECT(zsis::motion_from_json(motion, &bytes, &why));
        {
            mech3::StockReadScope scope;
            zutl_zar::Archive archive;
            zutl_zar::init(archive);
            EXPECT(zutl_zar::create(archive, (test.stock / "zbd/motion.zbd").string().c_str()));
            for (const char *name : {"thor_fallf", "orion_fallb"})
                zutl_zar::add(archive, name, bytes.data(), uint32_t(bytes.size()));
            zutl_zar::destroy(archive);
        }
        // Native effect writer supplies real event data, not a dummy handle.
        const std::string metadata =
            "{\"mission\":\"MwT1V12De\",\"gravity\":-9.8,\"anim_def_names\":[\"thor\",\"orion\"],"
            "\"script_names\":[],\"anim_list\":[]}";
        auto thor_effect = share_effect_json("thor_destroy");
        if (!references.empty()) {
            const auto field = references.substr(0, references.find(':') + 1) + "null";
            thor_effect.replace(thor_effect.find(field), field.size(), references);
        }
        EXPECT(zeff::anim_from_json(
            [&](const std::string &file) {
                return file == "metadata.json" ? metadata
                       : file == "thor.json"   ? thor_effect
                       : file == "orion.json"  ? share_effect_json("orion_destroy")
                                               : std::string();
            },
            &bytes, nullptr, &why));
        if (!why.empty())
            std::printf("authored effect: %s\n", why.c_str());
        put(test.stock / "zbd/t1/anim.zbd", std::string(bytes.begin(), bytes.end()));
        put(test.stock / "zbd/t1/gamez.zbd", "authored scene identity");
        zeff::anim() = {};
        box = zcls::object3d_create();
        zcls::node_set_name(box, "share_box");
    }
    void mount() {
        zutl::mounts() = {};
        zutl::set_write_dir(test.pack.write);
        const auto log =
            mech3::mods_mount(test.pack.write, {"alpha", "beta"}, {test.stock.generic_string()});
        for (const auto &line : log)
            std::printf("%s\n", line.c_str());
        EXPECT(!contains(log, "refused") && !contains(log, "left out"));
        zutl::mount(test.stock.generic_string());
        zutl::mounts().confined = true;
        EXPECT(mech3::mech_count() == mech3::kFirstModMech + 2);
    }
    ~StockShareTest() {
        mech3::close_motions();
        zeff::anim_free_all();
        zeff::anim() = effects_before;
        zcls::node_destroy(box);
        mech3::set_mech_data_hooks(previous_hooks);
        mech3::mech_rows_clear();
        mech3::clear_stock_shares({});
    }
};
} // namespace

TEST(stock_shares_two_mechs_use_distinct_native_slots_and_stock_is_unchanged) {
    StockShareTest fixture;
    fixture.mount();
    fixture.test.start();
    zsnd::load_set("mech");
    EXPECT(zsnd::find_stock("mech_thor") && zsnd::find_stock("mech_orion"));
    EXPECT(fixture.test.sample_object(zsnd::find_stock("mech_thor")) == 127);
    EXPECT(fixture.test.sample_object(zsnd::find_stock("mech_orion")) == 93);
    mech3::MechData alpha{}, beta{}, stock{};
    alpha.roster = mech3::mech_index("alpha");
    alpha.name = "alpha";
    alpha.x20 = 1;
    beta.roster = mech3::mech_index("beta");
    beta.name = "beta";
    beta.x20 = 1;
    stock.roster = mech3::mech_index("thor");
    stock.name = "thor";
    stock.x20 = 1;
    EXPECT(mech3::open_motions("zbd/motion.zbd"));
    EXPECT(mech3::load_action_motion(alpha, 1) && alpha.actions[1] &&
           std::string(alpha.actions[1]->name) == "thor_fallf");
    EXPECT(mech3::load_action_motion(beta, 1) && beta.actions[1] &&
           std::string(beta.actions[1]->name) == "orion_fallb");
    EXPECT(mech3::load_action_motion(stock, 1) && stock.actions[1] &&
           std::string(stock.actions[1]->name) == "thor_fallf");
    mech3::load_sounds(alpha);
    mech3::load_sounds(beta);
    mech3::load_sounds(stock);
    EXPECT(alpha.sounds[24] == zsnd::find_stock("mech_thor"));
    EXPECT(beta.sounds[24] == zsnd::find_stock("mech_orion"));
    EXPECT(stock.sounds[24] == zsnd::find("mech_thor") && stock.sounds[24] != alpha.sounds[24]);
    EXPECT(fixture.test.image("ICON_ALPHA_GREEN") == 0x1f);
    EXPECT(fixture.test.image("icon_beta_green") == 0x7e0);
    EXPECT(fixture.test.image("icon_thor_green") == 0x1f);
    zeff::anim_set_zbd_path("zbd/t1/anim.zbd");
    zeff::anim_allow_loading(1);
    EXPECT(zeff::anim_read_zbd() == 0);
    mech3::load_effects(alpha);
    mech3::load_effects(beta);
    mech3::load_effects(stock);
    EXPECT(alpha.death_effects[1] &&
           alpha.death_effects[1] == zeff::anim_find_stock("thor_destroy"));
    EXPECT(beta.death_effects[1] &&
           beta.death_effects[1] == zeff::anim_find_stock("orion_destroy"));
    EXPECT(stock.death_effects[1] == zeff::anim_find("thor_destroy") &&
           stock.death_effects[1] != alpha.death_effects[1]);
    // A borrowed bank-global palette must outlive the temporary stock bank.
    const auto image_bank = fixture.test.stock / "zbd/rimage.zbd";
    const auto original_images = read(image_bank);
    std::string paletted(24, '\0');
    paletted[4] = 1;
    paletted[8] = 1;
    paletted[12] = 1;
    paletted += "icon_thor_green" + std::string(17, '\0');
    overlay_word(paletted, 576);
    overlay_word(paletted, 0);
    overlay_word(paletted, 0xf800, 2);
    paletted += std::string(510, '\0');
    overlay_word(paletted, 17);
    overlay_word(paletted, 1, 2);
    overlay_word(paletted, 1, 2);
    overlay_word(paletted, 0);
    overlay_word(paletted, 256, 2);
    overlay_word(paletted, 0, 2);
    paletted += '\0';
    put(image_bank, paletted);
    auto *retained = zimg::load_stock_image("icon_thor_green");
    put(image_bank, original_images);
    EXPECT(retained && retained->palette && (retained->flags & zimg::kPaletteOwned) &&
           !(retained->flags & zimg::kGlobalPalette));
    zimg::free_all(1);
    if (retained && (retained->flags & zimg::kPaletteOwned))
        EXPECT(retained->palette[0] == 0xf800);
    zimg::free_texture(retained);
    for (auto *mech : {&alpha, &beta, &stock})
        delete mech->actions[1];
}

TEST(stock_shares_own_resources_win_and_other_packs_cannot_replace_stock_targets) {
    StockShareTest fixture;
    fixture.mount();
    put(fixture.test.alpha / mech3::kNamedOverlayFile, overlay_registry("alpha"));
    // These ordinary overrides must not supply a stock share's target.
    put(fixture.test.beta / mech3::kNamedOverlayFile, overlay_registry("orion", "mech_thor"));
    fixture.test.start();
    zsnd::load_set("mech");
    mech3::MechData alpha{};
    alpha.roster = mech3::mech_index("alpha");
    alpha.name = "alpha";
    alpha.x20 = 1;
    mech3::load_sounds(alpha);
    EXPECT(alpha.sounds[24] == zsnd::find("mech_alpha") &&
           alpha.sounds[24] != zsnd::find_stock("mech_thor"));
    EXPECT(fixture.test.sample("mech_thor") == 63);
    EXPECT(fixture.test.sample_object(zsnd::find_stock("mech_thor")) == 127);
    EXPECT(fixture.test.image("icon_alpha_green") == 0xf800);
    EXPECT(fixture.test.image("icon_beta_green") == 0x7e0);
    mech3::MechData beta{};
    beta.roster = mech3::mech_index("beta");
    beta.name = "beta";
    beta.x20 = 1;
    mech3::load_sounds(beta);
    EXPECT(beta.sounds[24] == zsnd::find_stock("mech_orion"));
    // A different pack's motion/effect with the target name cannot become stock.
    auto motion = fixture.motion_json;
    motion.replace(motion.find("1.5"), 3, "9.5");
    put(fixture.test.beta / "zbd/motion/thor_fallf.json", motion);
    EXPECT(mech3::open_motions("zbd/motion.zbd"));
    EXPECT(mech3::load_action_motion(alpha, 1) && alpha.actions[1]);
    if (alpha.actions[1])
        EXPECT(alpha.actions[1]->hip_part->key(0, nullptr)[1] == 1.5f);
    delete alpha.actions[1];
    alpha.actions[1] = nullptr;
    auto replacement = share_effect_json("thor_destroy");
    replacement.replace(replacement.find("0.0"), 3, "42.0");
    put(fixture.test.beta / "zbd/anim/target.json", replacement);
    put(fixture.test.beta / "zbd/anim/collision.json", share_effect_json("__stock_share_0"));
    zeff::anim_set_zbd_path("zbd/t1/anim.zbd");
    zeff::anim_allow_loading(1);
    EXPECT(zeff::anim_read_zbd() == 0);
    EXPECT(zeff::anim_find("thor_destroy") &&
           zeff::anim_find("thor_destroy")->get<float>(0xac) == 42.0f);
    EXPECT(zeff::anim_find_stock("thor_destroy") &&
           zeff::anim_find_stock("thor_destroy")->get<float>(0xac) == 0.0f);
    mech3::load_effects(alpha);
    EXPECT(alpha.death_effects[1] == zeff::anim_find_stock("thor_destroy"));
    put(fixture.test.alpha / "zbd/anim/own.json", share_effect_json("alpha_destroy"));
    zeff::anim_free_all();
    EXPECT(zeff::anim_read_zbd() == 0);
    mech3::load_effects(alpha);
    EXPECT(alpha.death_effects[1] == zeff::anim_find("alpha_destroy"));
    zsnd::unload_set("mech");
    EXPECT(!zsnd::find_stock("mech_thor"));
    zsnd::load_set("mech");
    EXPECT(zsnd::find_stock("mech_thor"));
}

TEST(stock_shares_preserve_collapse_fallback_refuse_lost_targets_and_retire_on_remount) {
    StockShareTest fixture;
    const auto registry = fixture.test.alpha / mech3::kStockShareFile;
    auto declarations = read(registry);
    declarations.insert(
        declarations.size() - 2,
        ",{\"mech\":\"alpha\",\"kind\":\"motion\",\"slot\":\"fallb\",\"stock\":\"orion_fallb\"}");
    put(registry, declarations);
    fixture.mount();
    EXPECT(mech3::open_motions("zbd/motion.zbd"));
    mech3::MechData alpha{};
    alpha.roster = mech3::mech_index("alpha");
    alpha.name = "alpha";
    alpha.x20 = 1;
    EXPECT(mech3::load_action_motion(alpha, 7) && alpha.actions[7] &&
           std::string(alpha.actions[7]->name) == "orion_fallb");
    EXPECT(mech3::load_action_motion(alpha, 8) && alpha.actions[8] &&
           std::string(alpha.actions[8]->name) == "orion_fallb");
    for (int i : {7, 8}) {
        delete alpha.actions[i];
        alpha.actions[i] = nullptr;
    }
    mech3::close_motions();
    fs::remove(fixture.test.stock / "zbd/motion.zbd");
    EXPECT(!mech3::load_action_motion(alpha, 1) && !alpha.actions[1] && alpha.motion_refused);
    // Mech indices move after a remount; mappings follow the owning row, not its old index.
    put(fixture.test.beta / mech3::kStockShareFile,
        "{\"version\":1,\"shares\":[{\"mech\":\"beta\",\"kind\":\"voice\",\"slot\":\"model\","
        "\"stock\":\"mech_orion\"}]}");
    zutl::mounts() = {};
    mech3::mods_mount(fixture.test.pack.write, {"beta"}, {fixture.test.stock.generic_string()});
    EXPECT(mech3::mech_index("alpha") == -1 && mech3::mech_index("beta") == mech3::kFirstModMech);
    EXPECT(mech3::stock_share_target(mech3::kFirstModMech, "voice", "model") == "mech_orion");
    EXPECT(mech3::stock_share_target(mech3::kFirstModMech, "motion", "fallf").empty());
}

TEST(stock_shares_refuse_malformed_unresolved_and_foreign_declarations) {
    StockShareTest fixture;
    const auto path = fixture.test.alpha / mech3::kStockShareFile;
    const auto good = read(path);
    std::vector<std::string> bad = {"{}",
                                    "{\"version\":1,\"version\":1,\"shares\":[]}",
                                    "{\"version\":2,\"shares\":[]}",
                                    "{\"version\":true,\"shares\":[]}",
                                    "{\"version\":1,\"shares\":[]}",
                                    std::string(128 * 1024 + 1, ' ')};
    for (const auto &replacement :
         std::vector<std::pair<std::string, std::string>>{{"alpha", "thor"},
                                                          {"alpha", "beta"},
                                                          {"fallf", "collapsel"},
                                                          {"motion", "unknown"},
                                                          {"thor_fallf", "../thor_fallf"},
                                                          {"thor_fallf", std::string(32, 'x')},
                                                          {"thor_fallf", "missing"},
                                                          {"mech_thor", "missing"},
                                                          {"icon_thor_green", "missing"},
                                                          {"thor_destroy", "missing"}}) {
        auto text = good;
        const auto at = text.find(replacement.first);
        EXPECT(at != std::string::npos);
        text.replace(at, replacement.first.size(), replacement.second);
        bad.push_back(text);
    }
    auto duplicate = good;
    duplicate.insert(duplicate.size() - 2,
                     "," + good.substr(good.find('{', good.find('[')),
                                       good.find('}') - good.find('{', good.find('[')) + 1));
    bad.push_back(duplicate);
    for (const auto &text : bad) {
        put(path, text);
        const auto why =
            mech3::check_stock_shares(fixture.test.alpha, {fixture.test.stock.generic_string()});
        EXPECT(!why.empty());
    }
    put(path, good);
    EXPECT(mech3::check_stock_shares(fixture.test.alpha, {fixture.test.stock.generic_string()})
               .empty());
    const auto effects_path = fixture.test.stock / "zbd/t1/anim.zbd";
    const auto effects = read(effects_path);
    auto startup_trigger = effects;
    const auto effect_record = startup_trigger.find("thor_destroy");
    EXPECT(effect_record != std::string::npos);
    startup_trigger[effect_record + 0x99] = 4; // startup trigger, not a per-mech call
    put(effects_path, startup_trigger);
    EXPECT(!mech3::check_stock_shares(fixture.test.alpha, {fixture.test.stock.generic_string()})
                .empty());
    put(effects_path, effects);
    put(path, share_registry("alpha", "missing"));
    zutl::mounts() = {};
    const auto log = mech3::mods_mount(fixture.test.pack.write, {"alpha", "beta"},
                                       {fixture.test.stock.generic_string()});
    EXPECT(contains(log, "alpha motion.fallf -> missing: unresolved stock target"));
    EXPECT(mech3::mech_index("alpha") == -1 && mech3::mech_index("beta") >= mech3::kBuiltinMechs);
}

TEST(stock_shares_hash_is_canonical_and_changes_for_each_mapping_or_missing_pack) {
    StockShareTest fixture;
    const auto path = fixture.test.alpha / mech3::kStockShareFile;
    const auto good = read(path);
    const auto hash = [&] { return mech3::mods_gameplay_hash(fixture.test.pack.write, {"alpha"}); };
    const auto mounted = [&] {
        const auto root = fixture.test.stock.generic_string();
        return mech3::mods_gameplay_hash(fixture.test.pack.write, {"alpha"}, &root);
    };
    const auto before = hash(), live = mounted();
    EXPECT(before && live && mech3::mods_gameplay_hash(fixture.test.pack.write, {}) == 0);
    put(path, " \n" + good + "\n");
    EXPECT(hash() == before && mounted() == live);
    for (const auto &replacement :
         std::vector<std::pair<std::string, std::string>>{{"thor_fallf", "orion_fallb"},
                                                          {"mech_thor", "mech_orion"},
                                                          {"icon_thor_green", "icon_orion_green"},
                                                          {"thor_destroy", "orion_destroy"}}) {
        auto text = good;
        text.replace(text.find(replacement.first), replacement.first.size(), replacement.second);
        put(path, text);
        EXPECT(hash() != before && mounted() != live);
    }
    put(path, good);
    put(fixture.test.alpha / "icons/own.zimg", overlay_image(0));
    put(fixture.test.alpha / "audio/voice.wav", overlay_wave(8));
    EXPECT(hash() == before && mounted() == live);
}

TEST(stock_shares_global_palette_without_table_palette_is_refused) {
    StockShareTest fixture;
    auto bank = read(fixture.test.stock / "zbd/rimage.zbd");
    bank[104] |= zimg::kGlobalPalette;
    put(fixture.test.stock / "zbd/rimage.zbd", bank);
    auto *texture = zimg::load_stock_image("icon_thor_green");
    EXPECT(!texture);
    zimg::free_texture(texture);
}

TEST(stock_shares_table_palette_without_global_flag_is_owned) {
    StockShareTest fixture;
    std::string bank(24, '\0');
    bank[4] = bank[8] = bank[12] = 1;
    bank += "icon_thor_green" + std::string(17, '\0');
    overlay_word(bank, 576);
    overlay_word(bank, 0);
    overlay_word(bank, 0xf800, 2);
    bank += std::string(510, '\0');
    // The inline palette deliberately disagrees with the bank table's palette.
    bank += overlay_image(0x1f, true);
    put(fixture.test.stock / "zbd/rimage.zbd", bank);
    auto *texture = zimg::load_stock_image("icon_thor_green");
    EXPECT(texture && texture->palette && texture->palette_count == 256 &&
           (texture->flags & zimg::kPaletteOwned) && !(texture->flags & zimg::kGlobalPalette));
    if (texture && texture->palette_count == 256) {
        EXPECT(texture->palette[0] == 0xf800);
    } else if (texture) {
        // Keep the failing test from freeing the old implementation's dangling bank pointer.
        texture->palette = nullptr;
    }
    zimg::free_texture(texture);
}

TEST(stock_shares_mixed_case_roster_resolves_icons) {
    StockShareTest fixture;
    put(fixture.test.alpha / "mod.txt",
        "name=alpha\nmech=AlPhA tech=clan mass=70 class=heavy model=alpha\n");
    fixture.mount();
    fixture.test.start();
    EXPECT(fixture.test.image("ICON_ALPHA_GREEN") == 0x1f);
}

TEST(stock_shares_mixed_case_roster_rejects_ambiguous_loose_definition) {
    StockShareTest fixture;
    const fs::path lower_dfn = fixture.test.alpha / "zbd/dfn_alpha.zrd";
    const fs::path upper_dfn = fixture.test.alpha / "zbd/dfn_ALPHA.zrd";
    put(upper_dfn, "()");
    std::error_code ec;
    const bool case_insensitive = fs::equivalent(lower_dfn, upper_dfn, ec);
    if (!ec && case_insensitive)
        return;

    put(fixture.test.alpha / "mod.txt",
        "name=alpha\nmech=AlPhA tech=clan mass=70 class=heavy model=alpha\n");
    zutl::mounts() = {};
    zutl::set_write_dir(fixture.test.pack.write);
    const auto log = mech3::mods_mount(fixture.test.pack.write, {"alpha", "beta"},
                                       {fixture.test.stock.generic_string()});
    EXPECT(contains(log, "no dfn_AlPhA.zrd in the reader archive"));
    EXPECT(contains(log, "left out"));
    EXPECT(mech3::mech_index("AlPhA") == -1);
    EXPECT(mech3::mech_index("beta") == mech3::kFirstModMech);
    EXPECT(mech3::mech_count() == mech3::kFirstModMech + 1);

    // An exact regular loose file wins over other case variants in the same directory.
    put(fixture.test.alpha / "zbd/dfn_AlPhA.zrd", "()");
    zutl::mounts() = {};
    zutl::set_write_dir(fixture.test.pack.write);
    const auto exact_log = mech3::mods_mount(fixture.test.pack.write, {"alpha", "beta"},
                                             {fixture.test.stock.generic_string()});
    EXPECT(!contains(exact_log, "refused") && !contains(exact_log, "left out"));
    EXPECT(mech3::mech_index("AlPhA") == mech3::kFirstModMech);
    EXPECT(std::string(mech3::mech_name(mech3::kFirstModMech)) == "AlPhA");
    EXPECT(mech3::mech_index("beta") == mech3::kFirstModMech + 1);
    EXPECT(mech3::mech_count() == mech3::kFirstModMech + 2);
}

TEST(stock_shares_lost_icon_target_returns_null_without_refusal_output) {
    StockShareTest fixture;
    fixture.mount();
    fixture.test.start();
    EXPECT(fixture.test.image("icon_alpha_green") == 0x1f);
    // Release ordinary bank handles before removing the stock file on Windows.
    zimg::close_all(1);
    EXPECT(fs::remove(fixture.test.stock / "zbd/rimage.zbd"));
    EXPECT(zimg::find_in_list(1, "icon_alpha_green") == nullptr);
}

TEST(stock_shares_registries_do_not_shadow_but_duplicate_rows_conflict) {
    StockShareTest fixture;
    fs::rename(fixture.test.beta / "audio/voice.wav", fixture.test.beta / "audio/beta.wav");
    fs::rename(fixture.test.beta / "icons/own.zimg", fixture.test.beta / "icons/beta.zimg");
    const auto listed = [&] {
        return mech3::mods_list(fixture.test.pack.write, {"alpha", "beta"});
    };
    auto packs = listed();
    EXPECT(packs.size() == 2);
    if (packs.size() != 2)
        return;
    for (const auto &pack : packs)
        EXPECT(pack.shadowed.empty() && pack.conflicts_with.empty());
    put(fixture.test.beta / "mod.txt",
        "name=beta\nmech=alpha tech=clan mass=70 class=heavy model=beta\n");
    packs = listed();
    EXPECT(packs.size() == 2 && contains(packs[1].rows_taken, "mech alpha") &&
           contains(packs[1].conflicts_with, "alpha"));
}

TEST(stock_shares_reads_ignore_bank_overrides_and_absolute_paths) {
    StockShareTest fixture;
    const auto replacement = fixture.test.beta / "zbd/rimage.zbd";
    put(replacement, "replacement bank");
    auto overrides = std::make_shared<zutl::BankOverrides>();
    (*overrides)["zbd/rimage.zbd"] = replacement.generic_string();
    const auto previous = zutl::set_bank_overrides(overrides);
    EXPECT(zutl::find("zbd/rimage.zbd") == replacement.generic_string());
    EXPECT(zutl::find("./zbd/rimage.zbd") == replacement.generic_string());
    {
        mech3::StockReadScope scope;
        const auto stock = (fixture.test.stock / "zbd/rimage.zbd").generic_string();
        EXPECT(zutl::find("zbd/rimage.zbd") == stock);
        EXPECT(mech3::stock_file("zbd/rimage.zbd") == stock);
        // This alias misses the direct map and reaches the normalized bank index.
        EXPECT(fs::equivalent(zutl::find("./zbd/rimage.zbd"), stock));
        zutl::mounts().read = {(fixture.test.stock / "zbd").generic_string()};
        EXPECT(zutl::find("rimage.zbd") == stock);
        EXPECT(zutl::find(replacement.generic_string().c_str()).empty());
    }
    EXPECT(zutl::find("zbd/rimage.zbd") == replacement.generic_string());
    zutl::set_bank_overrides(previous);
}

TEST(stock_shares_reads_require_explicitly_admitted_roots) {
    StockShareTest fixture;
    mech3::clear_stock_shares({});
    // A non-mod read mount is not evidence of an admitted stock installation.
    EXPECT(mech3::stock_file("zbd/rimage.zbd").empty());
    auto *image = zimg::load_stock_image("icon_thor_green");
    EXPECT(!image);
    zimg::free_texture(image);
    {
        mech3::StockReadScope admitted({fixture.test.stock.generic_string()});
        EXPECT(!mech3::stock_file("zbd/rimage.zbd").empty());
    }
    EXPECT(mech3::stock_file("zbd/rimage.zbd").empty());
}

TEST(stock_shares_effects_refuse_replaced_world_nodes) {
    StockShareTest fixture;
    fixture.mount();
    zeff::anim_set_zbd_path("zbd/t1/anim.zbd");
    zeff::anim_allow_loading(1);
    EXPECT(zeff::anim_read_zbd() == 0);
    EXPECT(zeff::anim_find_stock("thor_destroy"));
    for (const char *file :
         {"zbd/t1/gamez.zbd", "zbd/t1/gamez.zip", "zbd/t1/gamez/metadata.json"}) {
        put(fixture.test.beta / file, "replacement scene identity");
        zeff::anim_free_all();
        EXPECT(zeff::anim_read_zbd() == 0);
        EXPECT(zeff::anim_find("thor_destroy") && !zeff::anim_find_stock("thor_destroy"));
        fs::remove(fixture.test.beta / file);
    }
    zeff::anim_free_all();
    EXPECT(zeff::anim_read_zbd() == 0);
    auto *effect = zeff::anim_find_stock("thor_destroy");
    EXPECT(effect);
    if (effect) {
        effect->raw[0x98] = 5;
        EXPECT(!zeff::anim_find_stock("thor_destroy"));
        effect->raw[0x98] = 4;
        EXPECT(!zeff::anim_find_stock("thor_destroy"));
        effect->raw[0x98] = 1;
        EXPECT(zeff::anim_find_stock("thor_destroy") == effect);
    }
}

TEST(stock_shares_reference_effects_refuse_replaced_named_dependencies) {
    for (const std::string references :
         {"\"activ_prereqs\":[{\"Animation\":{\"name\":\"orion_destroy\",\"required\":true}}]",
          "\"anim_refs\":[{\"CallAnimation\":{\"name\":\"orion_destroy\",\"name_pad\":\"\"}}]"}) {
        StockShareTest fixture(references);
        fixture.mount();
        zeff::anim_set_zbd_path("zbd/t1/anim.zbd");
        zeff::anim_allow_loading(1);
        EXPECT(zeff::anim_read_zbd() == 0);
        auto *effect = zeff::anim_find_stock("thor_destroy");
        EXPECT(effect && (effect->prereqs || effect->anim_refs));
        auto replacement = share_effect_json("orion_destroy");
        replacement.replace(replacement.find("0.0"), 3, "42.0");
        put(fixture.test.beta / "zbd/anim/dependency.json", replacement);
        zeff::anim_free_all();
        EXPECT(zeff::anim_read_zbd() == 0);
        auto *dependency = zeff::anim_find("orion_destroy");
        EXPECT(dependency && dependency->get<float>(0xac) == 42.0f);
        EXPECT(!zeff::anim_find_stock("thor_destroy"));
        // Reference-free shares still get their private original definition.
        EXPECT(zeff::anim_find_stock("orion_destroy"));
    }
}

namespace {
// A stock mechlib.zbd holding one cockpit tree, built from the Bastion fixture's
// authored cockpit (the cockpit converter's base, root bastion_cage) and its materials.
void write_stock_cockpit_library(const fs::path &stock, const std::string &tree_name) {
    const fs::path mechlib =
        fs::path(MW3_SOURCE_DIR).parent_path().parent_path() /
        "tests/fixtures/complete-mech/payload/mod/zbd/mechlib";
    std::vector<uint8_t> materials, tree;
    std::string why;
    EXPECT(zcls::mechlib_materials_from_json(read(mechlib / "materials.json"), &materials, &why));
    EXPECT(zcls::mechlib_model_from_json(read(mechlib / "mech_bastion_hud.flt.json"), &tree, &why));
    // mechlib_open requires this exact version and format.
    const uint32_t version = 27, format = 1;
    mech3::StockReadScope scope;
    zutl_zar::Archive archive;
    zutl_zar::init(archive);
    EXPECT(zutl_zar::create(archive, (stock / "zbd/mechlib.zbd").string().c_str()));
    zutl_zar::add(archive, "version", &version, 4);
    zutl_zar::add(archive, "format", &format, 4);
    zutl_zar::add(archive, "materials", materials.data(), uint32_t(materials.size()));
    zutl_zar::add(archive, tree_name.c_str(), tree.data(), uint32_t(tree.size()));
    zutl_zar::destroy(archive);
}
std::string with_cockpit_share(const std::string &registry, const std::string &stock) {
    auto text = registry;
    text.insert(text.size() - 2,
                ",{\"mech\":\"alpha\",\"kind\":\"cockpit\",\"slot\":\"hud\",\"stock\":\"" +
                    stock + "\"}");
    return text;
}
} // namespace

TEST(stock_shares_cockpit_borrows_only_the_stock_tree) {
    StockShareTest fixture;
    write_stock_cockpit_library(fixture.test.stock, "mech_orion_hud.flt");
    const auto path = fixture.test.alpha / mech3::kStockShareFile;
    const auto good = read(path);
    const auto stock_root = fixture.test.stock.generic_string();
    // A declared target the stock library does not hold is refused.
    put(path, with_cockpit_share(good, "mech_missing_hud"));
    EXPECT(mech3::check_stock_shares(fixture.test.alpha, {stock_root}).find(
               "alpha cockpit.hud -> mech_missing_hud: unresolved stock target") !=
           std::string::npos);
    // Only the hud slot exists for the cockpit kind.
    auto wrong_slot = with_cockpit_share(good, "mech_orion_hud");
    wrong_slot.replace(wrong_slot.find("\"hud\""), 5, "\"lod\"");
    put(path, wrong_slot);
    EXPECT(mech3::check_stock_shares(fixture.test.alpha, {stock_root}).find(
               "unknown kind or slot") != std::string::npos);
    put(path, with_cockpit_share(good, "mech_orion_hud"));
    EXPECT(mech3::check_stock_shares(fixture.test.alpha, {stock_root}).empty());
    fixture.mount();
    fixture.test.start();
    const int alpha = mech3::mech_index("alpha");
    EXPECT(mech3::stock_share_target(alpha, "cockpit", "hud") == "mech_orion_hud");
    // alpha has no cockpit of its own and no library is open, so the tree can
    // only come from the stock library through the share.
    zcls::Node *cockpit = mech3::hud_model(alpha);
    EXPECT(cockpit && std::string(cockpit->name()) == "bastion_cage");
    if (cockpit)
        zcls::tree_destroy(cockpit);
    // A stock roster never consults a share: with no library open it gets nothing.
    EXPECT(mech3::hud_model(mech3::mech_index("thor")) == nullptr);
}
