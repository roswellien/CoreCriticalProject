// Portable tests for mech3::shot_presentation hooks, camera.cpp scoped world
// offset, zwep_shot projectile lifecycle, and zeff ev_object_translate
// observation (#1231, step 4). Asset-free and independent of frontend types.

#include "check.h"

#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zeffect/zeff_anim_events.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zweapon/zweapon.h"
#include "gamez/zweapon/zwep_init.h"
#include "mech3/shot_presentation.h"

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

bool near_f(float a, float b, float eps = 1e-4f) { return std::abs(a - b) <= eps; }

struct DrawnRecord {
  const zcls::Node* node = nullptr;
  uint32_t mask = 0;
  std::array<float, 12> world{};
};

std::vector<DrawnRecord> g_drawn_records;

int32_t record_draw_callback(zcls::Node* node, uint32_t mask) {
  DrawnRecord rec{};
  rec.node = node;
  rec.mask = mask;
  auto& stack = zmth::matrix_stack();
  if (!stack.overflow && stack.top >= 0 && stack.top < zmth::kStackDepth && stack.slot[stack.top]) {
    if (stack.is_identity()) {
      rec.world = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    } else {
      std::memcpy(rec.world.data(), stack.slot[stack.top]->m, sizeof rec.world);
    }
  }
  g_drawn_records.push_back(rec);
  return 0;
}

struct NodeDeleter {
  void operator()(zcls::Node* n) const {
    if (n) zcls::tree_destroy(n);
  }
};
using NodePtr = std::unique_ptr<zcls::Node, NodeDeleter>;

// Sets a unit box at local origin so refresh_sphere produces a predictable
// world sphere centered at the node's world translation with radius sqrt(3).
void set_unit_box(zcls::Node* node) {
  node->set_flags(node->flags() | 0x100u | 0x200u);
  const float min_box[3] = {-1.0f, -1.0f, -1.0f};
  const float max_box[3] = {1.0f, 1.0f, 1.0f};
  std::memcpy(node->raw + 0x74, min_box, 12);
  std::memcpy(node->raw + 0x80, max_box, 12);
  node->put<uint32_t>(0x2c, node->get<uint32_t>(0x2c) | 1u);
}

struct CameraWalkEnv {
  zmod::WalkState saved_walk;
  zcls::SceneWalk saved_scene_walk;
  zmth::View saved_view;
  uint32_t saved_mask;
  NodePtr camera;
  zmth::Mat34 root_mat{};

  CameraWalkEnv()
      : saved_walk(zmod::walk_state()),
        saved_scene_walk(zcls::scene_walk()),
        saved_view(zmth::view()),
        saved_mask(zmod::mask_top()),
        camera(zcls::camera_create()) {
    g_drawn_records.clear();
    zmth::reset_stack();
    zmth::push(&root_mat);
    zmth::load_identity();
    if (camera) {
      zcls::camera_set_clip(camera.get(), 1.0f, 100.0f);
      zcls::camera_set_fov_angles(camera.get(), 1.2f, 1.2f);
      zcls::camera_set_position(camera.get(), 0.0f, 0.0f, 0.0f);
      zcls::camera_set_rotation(camera.get(), 0.0f, 0.0f, 0.0f);
      zcls::camera_update(camera.get());
      zmod::walk_state().camera = static_cast<zcls::Camera*>(camera->data);
      zcls::scene_walk().camera = static_cast<zcls::Camera*>(camera->data);
    }
    zmod::walk_state().draw = record_draw_callback;
    zmod::walk_state().top = 0;
    zmod::walk_state().mask[0] = 0;
    zcls::scene_walk().hidden_surface = 0;
    zcls::scene_walk().ring = 0;
    zcls::scene_walk().overlay = 0;
    zcls::scene_walk().recompute = 0;
    zmth::load_identity();
  }

  ~CameraWalkEnv() {
    zmth::pop();
    zmod::walk_state() = saved_walk;
    zcls::scene_walk() = saved_scene_walk;
    zmth::view() = saved_view;
    zmod::mask_top() = saved_mask;
  }
};

class MockOffsetObserver final : public mech3::shot_presentation::Observer {
 public:
  mech3::shot_presentation::NodeId target_life = 0;
  std::array<float, 3> offset{0.0f, 0.0f, 0.0f};
  int queries = 0;

  bool resolve_render_offset(const void*, mech3::shot_presentation::NodeId node_life,
                             float out_world_offset[3]) noexcept override {
    ++queries;
    if (node_life != 0 && node_life == target_life) {
      out_world_offset[0] = offset[0];
      out_world_offset[1] = offset[1];
      out_world_offset[2] = offset[2];
      return true;
    }
    return false;
  }
};

class RecordingObserver final : public mech3::shot_presentation::Observer {
 public:
  int fire_begins = 0;
  int fire_ends = 0;
  int attached_anims = 0;
  int spawns = 0;
  int commits = 0;
  int retires = 0;
  int translates = 0;
  int resets = 0;
  mech3::shot_presentation::ProjectileSpawnEvent last_spawn{};
  mech3::shot_presentation::ProjectileCommitEvent last_commit{};
  mech3::shot_presentation::ProjectileRetireEvent last_retire{};
  mech3::shot_presentation::AnimTranslateEvent last_translate{};

  void on_fire_begin(const mech3::shot_presentation::FireContext&) noexcept override { ++fire_begins; }
  void on_fire_end() noexcept override { ++fire_ends; }
  void on_attached_anim(const mech3::shot_presentation::AttachedAnimEvent&) noexcept override { ++attached_anims; }
  void on_projectile_spawn(const mech3::shot_presentation::ProjectileSpawnEvent& ev) noexcept override {
    ++spawns;
    last_spawn = ev;
  }
  void on_projectile_commit(const mech3::shot_presentation::ProjectileCommitEvent& ev) noexcept override {
    ++commits;
    last_commit = ev;
  }
  void on_projectile_retire(const mech3::shot_presentation::ProjectileRetireEvent& ev) noexcept override {
    ++retires;
    last_retire = ev;
  }
  void on_anim_translate(const mech3::shot_presentation::AnimTranslateEvent& ev) noexcept override {
    ++translates;
    last_translate = ev;
  }
  void on_reset() noexcept override { ++resets; }
};

}  // namespace

TEST(thor_shot_disabled_path_unchanged) {
  EXPECT(!mech3::shot_presentation::has_observer());

  CameraWalkEnv env;
  NodePtr node(zcls::object3d_create());
  EXPECT(node != nullptr);
  zcls::node_set_name(node.get(), "Projectile_163");
  zcls::object3d_set_translation(node.get(), 4.0f, 5.0f, 12.0f);
  zmod::Model model{};
  node->model = &model;
  set_unit_box(node.get());

  const int stack_before = zmth::matrix_stack().top;
  zcls::render_node(node.get(), 1);
  EXPECT(zmth::matrix_stack().top == stack_before);
  EXPECT(g_drawn_records.size() == 1);
  EXPECT(near_f(g_drawn_records[0].world[9], 4.0f));
  EXPECT(near_f(g_drawn_records[0].world[10], 5.0f));
  EXPECT(near_f(g_drawn_records[0].world[11], 12.0f));

  node->model = nullptr;
}

TEST(thor_shot_camera_scoped_offset_and_cull) {
  CameraWalkEnv env;
  EXPECT(env.camera != nullptr);

  NodePtr parent(zcls::object3d_create());
  NodePtr child(zcls::object3d_create());
  NodePtr sibling(zcls::object3d_create());
  EXPECT(parent && child && sibling);
  zcls::node_set_name(parent.get(), "Projectile_163");
  zcls::node_set_name(child.get(), "lbx_trc_3.flt");
  zcls::node_set_name(sibling.get(), "Unrelated_node");
  EXPECT(zcls::object3d_add_child(parent.get(), child.get()) == 0);
  // Child ownership now belongs to parent.
  zcls::Node* child_raw = child.release();

  // Camera looks along -Z, so z = -20 is centered inside the view frustum.
  zcls::object3d_set_translation(parent.get(), 0.0f, 0.0f, -20.0f);
  zcls::object3d_set_translation(child_raw, 0.5f, 0.0f, 0.0f);
  zcls::object3d_set_translation(sibling.get(), -3.0f, 2.0f, -25.0f);
  set_unit_box(parent.get());
  set_unit_box(child_raw);
  set_unit_box(sibling.get());

  zmod::Model parent_model{}, child_model{}, sibling_model{};
  parent->model = &parent_model;
  child_raw->model = &child_model;
  sibling->model = &sibling_model;

  MockOffsetObserver observer;
  observer.target_life = parent->fixture_life;
  observer.offset = {2.0f, -1.5f, -4.0f};
  mech3::shot_presentation::ScopedObserver guard(&observer);

  // 1. Subtree inherits single world translation; sibling is unaffected;
  //    native cached world matrix and sphere bounds stay untouched.
  zmod::mask_top() = 0x3fu;
  const int stack_before = zmth::matrix_stack().top;
  zcls::render_node(parent.get(), 2);
  zcls::render_node(sibling.get(), 2);
  EXPECT(zmth::matrix_stack().top == stack_before);
  EXPECT(g_drawn_records.size() == 3);
  EXPECT(g_drawn_records[0].node == parent.get());
  EXPECT(near_f(g_drawn_records[0].world[9], 2.0f));
  EXPECT(near_f(g_drawn_records[0].world[10], -1.5f));
  EXPECT(near_f(g_drawn_records[0].world[11], -24.0f));
  // Child must receive the same single offset (not doubled).
  EXPECT(g_drawn_records[1].node == child_raw);
  EXPECT(near_f(g_drawn_records[1].world[9], 2.5f));
  EXPECT(near_f(g_drawn_records[1].world[10], -1.5f));
  EXPECT(near_f(g_drawn_records[1].world[11], -24.0f));
  // Sibling after scope exit must see zero offset.
  EXPECT(g_drawn_records[2].node == sibling.get());
  EXPECT(near_f(g_drawn_records[2].world[9], -3.0f));
  EXPECT(near_f(g_drawn_records[2].world[10], 2.0f));
  EXPECT(near_f(g_drawn_records[2].world[11], -25.0f));

  // Native cached world matrix and bounding sphere must retain native coords.
  const auto* parent_data = static_cast<const zcls::Object3d*>(parent->data);
  EXPECT(near_f(parent_data->get<float>(0x60 + 36), 0.0f));
  EXPECT(near_f(parent_data->get<float>(0x60 + 40), 0.0f));
  EXPECT(near_f(parent_data->get<float>(0x60 + 44), -20.0f));
  EXPECT(near_f(parent->get<float>(0x64), 0.0f));
  EXPECT(near_f(parent->get<float>(0x68), 0.0f));
  EXPECT(near_f(parent->get<float>(0x6c), -20.0f));

  // 2. Frustum edge: native sphere outside frustum (x = 60 at z = -20),
  //    shifted sphere inside frustum (x = 0 at z = -20) -> must be drawn.
  g_drawn_records.clear();
  zcls::object3d_set_translation(parent.get(), 60.0f, 0.0f, -20.0f);
  observer.offset = {-60.0f, 0.0f, 0.0f};
  zmod::mask_top() = 0x3fu;
  zcls::render_node(parent.get(), 2);
  EXPECT(zmth::matrix_stack().top == stack_before);
  EXPECT(g_drawn_records.size() == 2);
  EXPECT(near_f(g_drawn_records[0].world[9], 0.0f));

  // 3. Parent rejection: native sphere inside frustum (x = 0 at z = -20),
  //    shifted sphere outside frustum (x = 60 at z = -20) -> must be culled
  //    and leave stack and scope balanced for subsequent draws.
  g_drawn_records.clear();
  zcls::object3d_set_translation(parent.get(), 0.0f, 0.0f, -20.0f);
  observer.offset = {60.0f, 0.0f, 0.0f};
  zmod::mask_top() = 0x3fu;
  zcls::render_node(parent.get(), 2);
  EXPECT(zmth::matrix_stack().top == stack_before);
  EXPECT(g_drawn_records.empty());
  zcls::render_node(sibling.get(), 2);
  EXPECT(g_drawn_records.size() == 1);
  EXPECT(near_f(g_drawn_records[0].world[9], -3.0f));

  // 4. Multiple views: rendering the same node twice in a row reproduces the
  //    exact same world offset without mutating shared state.
  g_drawn_records.clear();
  observer.offset = {1.5f, 0.5f, -2.0f};
  zmod::mask_top() = 0x3fu;
  zcls::render_node(parent.get(), 2);
  zcls::render_node(parent.get(), 2);
  EXPECT(g_drawn_records.size() == 4);
  EXPECT(near_f(g_drawn_records[0].world[9], 1.5f));
  EXPECT(near_f(g_drawn_records[2].world[9], 1.5f));
  EXPECT(near_f(g_drawn_records[0].world[11], -22.0f));
  EXPECT(near_f(g_drawn_records[2].world[11], -22.0f));

  parent->model = nullptr;
  child_raw->model = nullptr;
  sibling->model = nullptr;
}

TEST(thor_shot_projectile_lifecycle_and_step_equivalence) {
  auto run_flight = [](bool with_observer, RecordingObserver* recorder) {
    const auto saved_hooks = zwep::run_hooks();
    const auto saved_fire_state = zwep::fire_state();
    const auto saved_hit_state = zwep::hit_state();
    const auto saved_rs = zwep::run_state();
    auto* const saved_free_list = zwep::state().free_list;

    zwep::RunHooks hooks{};
    hooks.set_translation = [](zwep::Handle n, float x, float y, float z) {
      if (n) zcls::object3d_set_translation(static_cast<zcls::Node*>(n), x, y, z);
    };
    hooks.set_rotation = [](zwep::Handle n, float x, float y, float z) {
      if (n) zcls::object3d_set_rotation(static_cast<zcls::Node*>(n), x, y, z);
    };
    hooks.set_scale = [](zwep::Handle n, float x, float y, float z) {
      if (n) zcls::object3d_set_scale(static_cast<zcls::Node*>(n), x, y, z);
    };
    hooks.anim_attached = [](zwep::Handle a, zwep::Handle, const void*) -> zwep::Handle { return a; };
    zwep::run_hooks() = hooks;
    zwep::hit_state().dt = 1.0f / 30.0f;

    NodePtr proj_node(zcls::object3d_create());
    EXPECT(proj_node != nullptr);
    zcls::node_set_name(proj_node.get(), "Projectile_163");

    zwep::WeaponDef def{};
    def.key = "LB10XAC";
    def.name = "LB10XAC";
    def.velocity = 300.0f;
    def.range = 600.0f;
    def.fire.flags = 2;
    int fake_anim = 0;
    def.fire.animation = &fake_anim;
    def.fire.animation_choice = 0;
    def.fire.sound_choice = -1;
    def.flyout.animation_choice = -1;

    int fake_mount = 0;
    def.fire.attach_node = &fake_mount;

    zwep::Projectile slot{};
    slot.node = proj_node.get();

    const zwep::Vec3f3 muzzle{10.0f, 5.0f, 20.0f};
    const zwep::Vec3f3 dir{0.0f, 0.0f, 1.0f};
    const zwep::Vec3f3 vel{0.0f, 0.0f, 0.0f};

    std::unique_ptr<mech3::shot_presentation::ScopedObserver> obs_guard;
    if (with_observer && recorder)
      obs_guard = std::make_unique<mech3::shot_presentation::ScopedObserver>(recorder);

    zwep::Projectile* p = zwep::spawn(&def, nullptr, nullptr, &muzzle, &dir, &vel, 0, &slot);
    EXPECT(p == &slot);

    // Step 1 and Step 2 via update/commit_one, then retire.
    zwep::Vec3f3 move{};
    zwep::step(&def, p, &move);
    p->next_position = {p->position.x + move.x, p->position.y + move.y, p->position.z + move.z};
    zwep::commit_one(&def, p);
    const std::array<float, 3> pos_after_step1{p->position.x, p->position.y, p->position.z};

    zwep::step(&def, p, &move);
    p->next_position = {p->position.x + move.x, p->position.y + move.y, p->position.z + move.z};
    zwep::commit_one(&def, p);
    const std::array<float, 3> pos_after_step2{p->position.x, p->position.y, p->position.z};

    const auto* node_data = static_cast<const zcls::Object3d*>(proj_node->data);
    const std::array<float, 3> node_pos{node_data->get<float>(0x30 + 36),
                                        node_data->get<float>(0x30 + 40),
                                        node_data->get<float>(0x30 + 44)};

    def.active = nullptr;
    zwep::retire(&def, p);

    zwep::state().free_list = saved_free_list;
    zwep::run_hooks() = saved_hooks;
    zwep::fire_state() = saved_fire_state;
    zwep::hit_state() = saved_hit_state;
    zwep::run_state() = saved_rs;

    return std::array<std::array<float, 3>, 3>{pos_after_step1, pos_after_step2, node_pos};
  };

  RecordingObserver recorder;
  const auto without_obs = run_flight(false, nullptr);
  const auto with_obs = run_flight(true, &recorder);

  // Bit-for-bit simulation step equivalence with vs without observer.
  for (std::size_t i = 0; i < 3; ++i)
    for (std::size_t j = 0; j < 3; ++j)
      EXPECT(std::memcmp(&without_obs[i][j], &with_obs[i][j], sizeof(float)) == 0);

  EXPECT(recorder.spawns == 1);
  EXPECT(recorder.last_spawn.fire_anim_instance != 0);
  EXPECT(recorder.commits == 2);
  EXPECT(recorder.retires == 1);
}

TEST(thor_shot_retire_paths_emit_once) {
  const auto saved_hooks = zwep::run_hooks();
  auto* const saved_free_list = zwep::state().free_list;
  zwep::run_hooks() = zwep::RunHooks{};

  NodePtr proj_node(zcls::object3d_create());
  EXPECT(proj_node != nullptr);
  zcls::node_set_name(proj_node.get(), "Projectile_164");

  RecordingObserver recorder;
  mech3::shot_presentation::ScopedObserver guard(&recorder);

  zwep::WeaponDef def{};
  zwep::Projectile slot{};
  slot.node = proj_node.get();
  const auto expected_handle = reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(&slot);

  // Moving projectile is not released by pool_release and must not emit retire.
  slot.speed = 50.0f;
  zwep::pool_release(&def, &slot);
  EXPECT(recorder.retires == 0);
  EXPECT(zwep::state().free_list == saved_free_list);

  // Stopped projectile released directly emits exactly one retire.
  slot.speed = 0.0f;
  zwep::pool_release(&def, &slot);
  EXPECT(recorder.retires == 1);
  EXPECT(recorder.last_retire.projectile == expected_handle);
  EXPECT(recorder.last_retire.projectile_node == proj_node.get());
  EXPECT(zwep::state().free_list == &slot);

  // Direct kill() sets speed to 0 and delegates to pool_release: still exactly one retire.
  zwep::state().free_list = saved_free_list;
  recorder.retires = 0;
  recorder.last_retire = {};
  slot.speed = 120.0f;
  zwep::kill(&def, &slot);
  EXPECT(recorder.retires == 1);
  EXPECT(recorder.last_retire.projectile == expected_handle);
  EXPECT(recorder.last_retire.projectile_node == proj_node.get());
  EXPECT(slot.speed == 0.0f);
  EXPECT(zwep::state().free_list == &slot);

  // Tether-guided retire() does not release to pool, but emits one retire on the tether path.
  zwep::state().free_list = saved_free_list;
  recorder.retires = 0;
  recorder.last_retire = {};
  int fake_owner = 0;
  def.flags = zwep::kTetherGuided;
  slot.owner = &fake_owner;
  slot.speed = 80.0f;
  zwep::retire(&def, &slot);
  EXPECT(recorder.retires == 1);
  EXPECT(recorder.last_retire.projectile == expected_handle);
  EXPECT(recorder.last_retire.projectile_node == proj_node.get());
  EXPECT(slot.speed == 0.0f);
  EXPECT(slot.owner == nullptr);
  EXPECT(zwep::state().free_list == saved_free_list);

  zwep::state().free_list = saved_free_list;
  zwep::run_hooks() = saved_hooks;
}

TEST(thor_shot_ev_object_translate_observation) {
  NodePtr mount(zcls::object3d_create());
  NodePtr target(zcls::object3d_create());
  EXPECT(mount && target);
  zcls::node_set_name(mount.get(), "lhand");
  zcls::node_set_name(target.get(), "lbx_muz_dummy.flt");
  zcls::object3d_set_translation(mount.get(), 3.0f, 4.0f, 5.0f);

  zeff::NodeRef40 node_refs[2]{};
  node_refs[1].node = target.get();
  zeff::AnimDef anim{};
  anim.at_node = mount.get();
  anim.nodes = node_refs;
  const float at_off[3] = {0.25f, -0.5f, 1.0f};
  std::memcpy(anim.raw + 0x78, at_off, 12);

  uint8_t ev[0x24]{};
  const uint32_t flags = 0;  // set (not add)
  const float ev_off[3] = {0.1f, 0.2f, 0.3f};
  const int16_t target_ref = 1;
  const int16_t at_ref = -200;
  std::memcpy(ev + 0x0c, &flags, 4);
  std::memcpy(ev + 0x10, ev_off, 12);
  std::memcpy(ev + 0x1c, &target_ref, 2);
  std::memcpy(ev + 0x1e, &at_ref, 2);

  // Baseline without observer.
  zeff::ev_object_translate(anim, ev);
  const auto* target_data = static_cast<const zcls::Object3d*>(target->data);
  std::array<float, 3> baseline_pos{target_data->get<float>(0x30 + 36),
                                    target_data->get<float>(0x30 + 40),
                                    target_data->get<float>(0x30 + 44)};

  // With observer: native translation must be identical and identity observed.
  zcls::object3d_set_translation(target.get(), 0.0f, 0.0f, 0.0f);
  RecordingObserver recorder;
  mech3::shot_presentation::ScopedObserver guard(&recorder);
  zeff::ev_object_translate(anim, ev);

  std::array<float, 3> observed_pos{target_data->get<float>(0x30 + 36),
                                    target_data->get<float>(0x30 + 40),
                                    target_data->get<float>(0x30 + 44)};
  for (std::size_t i = 0; i < 3; ++i)
    EXPECT(std::memcmp(&baseline_pos[i], &observed_pos[i], sizeof(float)) == 0);

  EXPECT(recorder.translates == 1);
  EXPECT(recorder.last_translate.anim_instance ==
         reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(&anim));
  EXPECT(recorder.last_translate.ref_id == -200);
  EXPECT(recorder.last_translate.attach_node == mount.get());
  EXPECT(recorder.last_translate.attach_node_life == mount->fixture_life);
  EXPECT(recorder.last_translate.target_node == target.get());
  EXPECT(recorder.last_translate.target_node_life == target->fixture_life);
  EXPECT(recorder.last_translate.target_node_name != nullptr &&
         std::string(recorder.last_translate.target_node_name) == "lbx_muz_dummy.flt");
  EXPECT(near_f(recorder.last_translate.event_offset[0], 0.1f));
  EXPECT(near_f(recorder.last_translate.event_offset[1], 0.2f));
  EXPECT(near_f(recorder.last_translate.event_offset[2], 0.3f));
}
