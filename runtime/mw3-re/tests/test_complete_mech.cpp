#include "check.h"
#include "named_resource_fixture.h"
#include "platform/prepared_visuals.h"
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
