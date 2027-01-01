#include "check.h"
#include "mech3/cheats.h"
#include "mech3/hud.h"
#include "mech3/mech.h"
#include "mech3/mech_skin.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmath/zmth_vector.h"
#include <cmath>
#include <memory>

TEST(prepared_skin_index_follows_instance_clone_and_both_lods) {
  const auto old_damage = mech3::skin_globals().damage_mode;
  mech3::skin_globals().damage_mode = 0;
  struct RestoreDamage {
    uint8_t value;
    ~RestoreDamage() { mech3::skin_globals().damage_mode = value; }
  } restore{old_damage};
  for (bool textureless : {false, true}) {
    mech3::SkinSet skins(2);
    for (const char* name : {"primary", "alternate"}) {
      auto* skin = new mech3::Skin(name, textureless ? 0 : 1);
      if (!textureless) skin->add_entry("authored", nullptr);
      EXPECT(skins.add(skin));
    }
    const int32_t alternate_index = textureless ? -2 : 1;
    if (textureless) {
      skins.skins[0]->selection_id = "native:authored:0:primary";
      skins.skins[1]->selection_id = mech3::prepared_skin_selection_id("authored", "alternate");
      skins.skins[1]->prepared_skin_index = alternate_index;
    }
    zcls::Node close{}, distance{}, untouched{}, child{};
    zcls::Node* children[]{&child};
    close.children = children;
    close.put<int32_t>(0x5c, 1);
    void* active = skins.mech_skin(0, &close);
    EXPECT(active != nullptr);
    if (!active) continue;
    if (textureless)
      EXPECT(static_cast<mech3::Skin*>(active)->selection_id == "native:authored:0:primary");
    EXPECT(skins.set_mech_skin(&active, &close, &distance, skins.skins[1]));
    EXPECT(close.prepared_skin_index == alternate_index && child.prepared_skin_index == alternate_index);
    EXPECT(distance.prepared_skin_index == alternate_index && untouched.prepared_skin_index == 0);
    EXPECT(static_cast<mech3::Skin*>(active)->prepared_skin_index == alternate_index);
    if (textureless)
      EXPECT(static_cast<mech3::Skin*>(active)->selection_id ==
             mech3::prepared_skin_selection_id("authored", "alternate"));
    // The Lab uses the same apply path on a cloned tree without a mission actor.
    static_cast<mech3::Skin*>(active)->apply(&close, skins.skins[0]);
    EXPECT(close.prepared_skin_index == 0 && child.prepared_skin_index == 0);
    delete static_cast<mech3::Skin*>(active);
  }
  // An unregistered empty native skin retains the original clone refusal.
  mech3::Skin unregistered("empty", 0);
  EXPECT(unregistered.clone(nullptr) == nullptr);
  std::unique_ptr<zcls::Node, int (*)(zcls::Node*)> source(zcls::object3d_create(), zcls::tree_destroy);
  std::unique_ptr<zcls::Node, int (*)(zcls::Node*)> copy(zcls::object3d_create(), zcls::tree_destroy);
  EXPECT(source && copy);
  source->prepared_skin_index = 7;
  EXPECT(zcls::copy_node_base(source.get(), copy.get()) == 0);
  EXPECT(copy->prepared_skin_index == 7);
}

// A limb that flies off keeps its own (already painted) node; the stump that
// replaces it is a fresh copy of the pilot's unpainted stub model, which takes the
// mech's index from the part (FlyCalls.rename in app_mech.cpp uses this helper).
TEST(prepared_skin_index_survives_limb_loss) {
  const auto old_damage = mech3::skin_globals().damage_mode;
  mech3::skin_globals().damage_mode = 0;
  struct RestoreDamage {
    uint8_t value;
    ~RestoreDamage() { mech3::skin_globals().damage_mode = value; }
  } restore{old_damage};
  using Tree = std::unique_ptr<zcls::Node, int (*)(zcls::Node*)>;
  Tree mech(zcls::object3d_create(), zcls::tree_destroy);
  zcls::Node* arm = zcls::object3d_create();
  zcls::Node* hand = zcls::object3d_create();
  EXPECT(mech && arm && hand);
  zcls::node_add_child(arm, hand);
  zcls::node_add_child(mech.get(), arm);
  mech3::Skin desert("desert", 1);
  desert.add_entry("authored", nullptr);
  desert.prepared_skin_index = 3;
  EXPECT(desert.apply_first(mech.get()));
  EXPECT(arm->prepared_skin_index == 3 && hand->prepared_skin_index == 3);
  zcls::node_remove_child(mech.get(), arm);
  Tree flying(arm, zcls::tree_destroy);
  EXPECT(flying->prepared_skin_index == 3 && hand->prepared_skin_index == 3);
  Tree stub_model(zcls::object3d_create(), zcls::tree_destroy);
  zcls::node_add_child(stub_model.get(), zcls::object3d_create());
  Tree stump(zcls::tree_copy(stub_model.get(), 0, 0), zcls::tree_destroy);
  EXPECT(stump && stump->prepared_skin_index == 0);
  zcls::tree_set_prepared_skin_index(stump.get(), flying->prepared_skin_index);
  EXPECT(stump->prepared_skin_index == 3 && stump->children[0]->prepared_skin_index == 3);
}

// Retail B-H skins are derived from the primary; SkinSet::add numbers each by its
// list position, so a derived skin never inherits the primary's 0.
TEST(prepared_skin_index_numbers_derived_retail_skins) {
  mech3::SkinSet skins(3);
  auto* primary = new mech3::Skin("primary", 1);
  primary->add_entry("authored", nullptr);
  EXPECT(skins.add(primary));
  EXPECT(skins.add(primary->derive("sunfire", "_b")));
  EXPECT(skins.add(primary->derive("desert", "_c")));
  EXPECT(skins.skins.size() == 3 && skins.skins[0]->prepared_skin_index == 0);
  EXPECT(skins.skins[1]->prepared_skin_index == 1 && skins.skins[2]->prepared_skin_index == 2);
}

TEST(heat_sinks_rate_and_loss) {
  mech3::HeatSinks s{3, 10, false};  // tech, count, doubles
  EXPECT(s.rate() == 1.25f);
  s.doubles = true;
  EXPECT(s.rate() == 2.5f);
  EXPECT(!s.lose(3));
  EXPECT(s.count == 7);
  EXPECT(!s.lose(20));
  EXPECT(s.count == 0);
}

TEST(mech_add_heat_accumulates) {
  mech3::Mech m{};
  m.add_heat(0.25f);
  m.add_heat(0.5f);
  EXPECT(m.heat_added == 0.75f);
}

// The cheat codes (ours, docs/cheats.md): what the box takes as a code, and
// none taken in a network game; typed again, a toggle goes off.
TEST(cheat_codes_parse_and_refuse_in_a_network_game) {
  using mech3::CheatCode;
  EXPECT(mech3::cheat_code("black sheep wall") == CheatCode::kRadarAll);
  EXPECT(mech3::cheat_code("  Power   OVERWHELMING ") == CheatCode::kInvincible);
  EXPECT(mech3::cheat_code("There Is No Cow Level") == CheatCode::kWin);
  EXPECT(mech3::cheat_code("game\tover man") == CheatCode::kLose);
  EXPECT(mech3::cheat_code("FOOD FOR THOUGHT") == CheatCode::kMaxSalvage);
  EXPECT(mech3::cheat_code("operation cwal") == CheatCode::kFast);
  EXPECT(mech3::cheat_code("operationcwal") == CheatCode::kNone);
  EXPECT(mech3::cheat_code("black sheep") == CheatCode::kNone);
  EXPECT(mech3::cheat_code("") == CheatCode::kNone);
  mech3::cheats_clear();
  mech3::CheatCalls kept = mech3::cheat_calls();
  static bool network = true, invincible = false;
  mech3::cheat_calls() = mech3::CheatCalls{};
  mech3::cheat_calls().network = [] { return network; };
  mech3::cheat_calls().set_invincible = [](mech3::Mech&, bool on) { invincible = on; };
  mech3::Mech m{};
  EXPECT(!mech3::cheat_open(m) && m.chat == nullptr);
  EXPECT(!mech3::cheat_enter(m, "power overwhelming") && !mech3::cheats().invincible && !invincible);
  network = false;
  EXPECT(mech3::cheat_enter(m, "power overwhelming") && mech3::cheats().invincible && invincible);
  EXPECT(mech3::cheat_enter(m, "operation cwal") && mech3::cheat_rate(true) == 10.0f && mech3::cheat_rate(false) == 1.0f);
  EXPECT(mech3::cheat_enter(m, "power overwhelming") && !mech3::cheats().invincible && !invincible);
  EXPECT(!mech3::cheat_enter(m, "power"));
  mech3::cheats_clear();
  EXPECT(mech3::cheat_rate(true) == 1.0f);
  mech3::cheat_calls() = kept;
}

// Ours (#1347): a map's start and objects keep the yaw of their project. This pins which way
// that yaw faces, with the steps Mech::set_place takes and with a scenery node's rotation.
TEST(map_yaw_faces_the_same_way_for_mechs_and_scenery) {
  struct Facing {
    float degrees;
    float x, z;  // where an object straight ahead stands, seen from the start
    // What the compass shows, clockwise from north: on a map whose north is +z (c1, c2, t1;
    // the map's mpp is above 0) and on one whose north is -z (c3, c4, c4b).
    int32_t north_plus_z, north_minus_z;
  };
  const Facing facings[] = {
      {0, 0, -1, 180, 0}, {90, -1, 0, 90, 270}, {180, 0, 1, 0, 180}, {270, 1, 0, 270, 90}};
  struct CompassHooks : mech3::HudHooks {
    float metres_per_pixel = 0.0f;
    uint32_t mission_entry() override { return 1; }
    float entry_flip(uint32_t) override { return metres_per_pixel; }
  } hooks;
  struct RestoreHooks {
    ~RestoreHooks() { mech3::set_hud_hooks(nullptr); }
  } restore;
  mech3::set_hud_hooks(&hooks);
  mech3::HudCompass compass;
  const auto shown_degrees = [&](const mech3::Mech& mech, float metres_per_pixel) {
    hooks.metres_per_pixel = metres_per_pixel;
    // The heading Hud::data_update gives the compass.
    compass.set_heading(std::atan2(mech.forward.x, -mech.forward.z));
    const int32_t tape_pixels = compass.src.left + compass.half - compass.centre;
    const float degrees = static_cast<float>(tape_pixels) / compass.scale * 57.29578f;
    return static_cast<int32_t>(std::lround(degrees)) % 360;
  };
  for (const Facing& facing : facings) {
    const float yaw = facing.degrees * 0.017453292f;
    std::unique_ptr<zcls::Node, int (*)(zcls::Node*)> world(zcls::object3d_create(),
                                                            zcls::tree_destroy);
    // The mech's node must have a parent, or entity_moved leaves it alone. The tree frees both.
    zcls::Node* mech_node = zcls::object3d_create();
    zcls::Node* scenery = zcls::object3d_create();
    EXPECT(world && mech_node && scenery);
    if (!world || !mech_node || !scenery) return;
    zcls::object3d_add_child(world.get(), mech_node);
    zcls::object3d_add_child(world.get(), scenery);

    mech3::Mech mech{};
    float transform[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    mech.node = mech_node;
    mech.transform = transform;
    zmth::Quat turn;
    zmth::quat_yaw(yaw, turn);
    const float orientation[4] = {turn.w, turn.x, turn.y, turn.z};
    zmth::quat_matrix(orientation, mech.transform);
    mech.entity_moved();
    EXPECT(std::fabs(mech.forward.x - facing.x) < 1e-4f);
    EXPECT(std::fabs(mech.forward.z - facing.z) < 1e-4f);
    EXPECT(shown_degrees(mech, 4.0f) == facing.north_plus_z);
    EXPECT(shown_degrees(mech, 0.0f) == facing.north_minus_z);

    // A model's front is its own -z, the third row of its matrix turned round.
    zcls::object3d_set_rotation(scenery, 0.0f, yaw, 0.0f);
    zcls::node_update(scenery);  // builds the matrix from the rotation, as each frame does
    const float* matrix = zcls::object3d_matrix(scenery);
    EXPECT(matrix != nullptr);
    if (!matrix) return;
    EXPECT(std::fabs(-matrix[6] - facing.x) < 1e-4f);
    EXPECT(std::fabs(-matrix[8] - facing.z) < 1e-4f);
  }
}
