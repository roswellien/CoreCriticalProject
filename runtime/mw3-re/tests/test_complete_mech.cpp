#include "check.h"
#include "named_resource_fixture.h"
#include "platform/prepared_visuals.h"
#include "upgrades/mods/mech_source.h"
#include "upgrades/mods/mp_mods.h"

#include <fstream>

using namespace named_resource_fixture;
namespace {
fs::path source() {
    return fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
           "tests/fixtures/complete-mech/payload";
}
} // namespace

TEST(complete_mech_authored_prepared_rig_uses_the_native_solver_contract) {
    for (const char *lod : {"close", "distant"}) {
        std::ifstream file(source() / (std::string("visuals/") + lod + ".bwmesh"),
                           std::ios::binary);
        auto mesh = platform::prepared::read_mesh(file);
        std::ifstream texture(source() / "visuals/colour.bwtex", std::ios::binary);
        const auto textures = platform::prepared::read_textures(texture);
        EXPECT(mesh.version == 4 && mesh.batches.size() == 13);
        platform::prepared::validate_bindings(mesh, textures);
        platform::prepared::validate_mech_rig(mesh);
        mesh.rig.bones[0].name = "wrong";
        bool refused = false;
        try {
            platform::prepared::validate_mech_rig(mesh);
        } catch (const std::runtime_error &error) {
            refused = std::string(error.what()).find("Pelvis") != std::string::npos;
        }
        EXPECT(refused);
    }
}

TEST(complete_mech_multiplayer_fixture_matches_and_refuses_absent_or_changed_gameplay) {
    PackTest test;
    const auto saved_library = mech3::mods_pack_library();
    mech3::mods_pack_library().clear();
    const auto mod = fs::u8path(test.write) / "mods/bastion-fixture";
    fs::create_directories(mod);
    fs::copy(source() / "mod", mod, fs::copy_options::recursive);
    const auto hash = [&]() { return mech3::mods_gameplay_hash(test.write, {"bastion-fixture"}); };
    const auto first = hash();
    const auto absent = mech3::mods_gameplay_hash(test.write, {});
    EXPECT(first != 0 && absent == 0 && first != absent); // the lobby's aggregate mismatch gate
    const mech3::MpMods host{{"Bastion authored complete mech"}, {first}};
    EXPECT(mech3::mp_mods_difference(host, host).empty());
    EXPECT(!mech3::mp_mods_difference(host, {}).empty());
    const auto registry = mod / "zbd/mech-stock-shares.json";
    const auto original = read(registry);
    put(registry, " \n" + original + "\n");
    EXPECT(hash() == first);
    auto different = original;
    const auto at = different.find("thor_fallf");
    EXPECT(at != std::string::npos);
    different.replace(at, std::string("thor_fallf").size(), "orion_fallf");
    put(registry, different);
    const auto changed = hash();
    EXPECT(changed != first);
    EXPECT(
        !mech3::mp_mods_difference(host, {{"Bastion authored complete mech"}, {changed}}).empty());
    put(registry, original);
    auto samples = read(mod / "audio/voice.wav");
    samples.back() ^= 1;
    put(mod / "audio/voice.wav", samples);
    auto pixels = read(mod / "icons/green.zimg");
    pixels[16] ^= 1;
    put(mod / "icons/green.zimg", pixels);
    EXPECT(hash() == first);
    std::printf("complete fixture native lobby identity: both=%llu absent=%llu changed=%llu; "
                "cosmetic unchanged\n",
                static_cast<unsigned long long>(first), static_cast<unsigned long long>(absent),
                static_cast<unsigned long long>(changed));
    mech3::mods_pack_library() = saved_library;
}

TEST(complete_mech_stock_burst_keeps_equipment_mass_and_projectile_closure) {
    using mech3::mech_source_detail::check_stock_weapon_closure;
    PackTest test;
    const auto stock = test.root / "stock";
    const auto weapons = stock / "zbd/weapons.zrd";
    const std::vector<std::string> roots{stock.generic_string()};
    const std::vector<std::string> services{"weapon/owner", "weapon/pellet"};
    const auto publish = [&](const std::string &pellet) {
        put(weapons, "(\"VERSION\" (2) \"BALLISTICS\" (\"OWNER\" "
                     "(\"MASS\" (\"sphere\" (5.0 2.0)) "
                     "\"BURST\" (\"wep\" (\"Pellet\") \"count\" (2))) " +
                         pellet + "))");
    };
    const auto refusal = [&](const std::vector<std::string> &declarations,
                             const std::vector<std::string> &fitted) -> std::string {
        try {
            check_stock_weapon_closure(roots, declarations, fitted);
        } catch (const std::runtime_error &error) {
            return error.what();
        }
        return {};
    };

    publish("\"Pellet\" () \"Ordinary\" (\"MASS\" (\"sphere\" (1.0 1.0)))");
    EXPECT(refusal({"weapon/ordinary"}, {"Ordinary"}).empty());
    EXPECT(refusal(services, {"Owner"}).empty());
    EXPECT(refusal(services, {"Owner", "pELLet"}) ==
           "stock weapon has no native lab mass pELLet");
    EXPECT(refusal({"weapon/owner"}, {"Owner"}) == "undeclared stock service weapon/pellet");

    publish("");
    EXPECT(refusal(services, {"Owner"}) == "unresolved stock weapon Pellet");

    publish("\"Pellet\" (\"FLYOUT\" (\"SOUND\" (\"fixture_missing\")))");
    EXPECT(refusal(services, {"Owner"}) == "undeclared stock service sound/fixture_missing");
    EXPECT(refusal({"weapon/owner", "weapon/pellet", "sound/fixture_missing"}, {"Owner"}) ==
           "stock service outcome differs from declaration sound/fixture_missing");
    publish("\"Pellet\" (\"U_DESIGNATE_AIRSTRIKE\" (\"Ordinary\")) "
            "\"Ordinary\" (\"MASS\" (\"sphere\" (1.0 1.0)))");
    EXPECT(refusal({"weapon/owner", "weapon/pellet", "weapon/ordinary"}, {"Owner"}).empty());
    publish("\"Pellet\" (\"BURST\" (\"wep\" (\"Owner\")))");
    EXPECT(refusal(services, {"Owner"}) == "cyclic stock weapon reference: Owner");
}

TEST(complete_mech_stock_flyout_model_animation_requires_explicit_proven_absence) {
    using mech3::mech_source_detail::check_stock_weapon_closure;
    using mech3::mech_source_detail::StockWeaponFixture;
    PackTest test;
    const auto stock = test.root / "stock";
    const auto weapons = stock / "zbd/weapons.zrd";
    const std::vector<std::string> roots{stock.generic_string()};
    const std::vector<std::string> services{"weapon/owner", "weapon/pellet", "node/tracer"};
    const auto publish = [&](const std::string &flyout) {
        put(weapons, "(\"VERSION\" (2) \"BALLISTICS\" (\"OWNER\" "
                     "(\"MASS\" (\"sphere\" (5.0 2.0)) "
                     "\"BURST\" (\"wep\" (\"Pellet\") \"count\" (2))) "
                     "\"Pellet\" (" + flyout + ")))");
    };
    const auto closure_result = [&](const StockWeaponFixture &fixture) -> std::string {
        try {
            check_stock_weapon_closure(roots, services, {"Owner"}, fixture);
        } catch (const std::runtime_error &error) {
            return error.what();
        }
        return {};
    };

    const StockWeaponFixture declared{{"model-animation/turn"}, {"tracer"}, {}};
    publish("\"FLYOUT\" (\"MODEL\" (\"tracer\") \"MODEL_ANIMATION\" (\"turn\"))");
    EXPECT(closure_result(declared).empty());
    EXPECT(closure_result({{}, {"tracer"}, {}}) == "undeclared stock service effect/turn");
    EXPECT(closure_result({{"model-animation/turn"}, {"tracer"}, {"turn"}}) ==
           "stock projectile model animation is present turn");
    EXPECT(closure_result({{"model-animation/turn"}, {}, {}}) ==
           "stock service outcome differs from declaration node/tracer");

    publish("\"FLYOUT\" (\"MODEL\" (\"tracer\") \"ANIMATION\" (\"turn\"))");
    EXPECT(closure_result(declared) == "undeclared stock service effect/turn");
    publish("\"FLYOUT\" (\"MODEL_ANIMATION\" (\"turn\"))");
    EXPECT(closure_result(declared) == "undeclared stock service effect/turn");

    publish("\"FLYOUT\" (\"EFFECT\" () \"MODEL\" (\"tracer\") \"MODEL_ANIMATION\" (\"turn\"))");
    EXPECT(closure_result(declared) == "undeclared stock service effect/turn");
}
