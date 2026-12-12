// Ours (#971): the scene-walk hook that hands a native cockpit root to the
// renderer. The real render_node/render_object3d walk runs over an asset-free
// mech -> torso -> cockpit tree with a fake renderer, so these check what the
// hook skips, what it reads from the native subtree, and what it leaves alone.

#include "check.h"

#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_cockpit.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zmodel/gmod_matl.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/options.h"

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

std::vector<std::string> g_drawn;

struct CockpitRenderer : platform::Render3D {
  cc::geometry::Mode mode = cc::geometry::Mode::partial;
  const void* cockpit_root = nullptr;
  bool answer = false;
  mutable unsigned queries = 0;
  unsigned submits = 0;
  platform::ModelDrawContext context{};
  std::array<float, 12> world{}, camera{};
  platform::CockpitLiveState live{};

  cc::geometry::Mode geometry_mode() const override { return mode; }
  bool wants_prepared_cockpit(const void* root) const override {
    if (root != cockpit_root) return false;
    ++queries;
    return answer;
  }
  bool submit_prepared_cockpit(const platform::ModelDrawContext& draw,
                               const cc::geometry::Fog&,
                               const platform::CockpitLiveState& state) override {
    ++submits;
    context = draw;
    std::memcpy(world.data(), draw.model_to_world, sizeof world);
    if (draw.model_to_camera) std::memcpy(camera.data(), draw.model_to_camera, sizeof camera);
    live = state;
    return true;
  }
  int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return 0; }
  void release_texture(int32_t) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override {}
  void set_viewport(int, int, int, int) override {}
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int,
            const platform::DrawState&) override {}
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {}
};

// One native node with a single-polygon model drawn with `material`.
struct NativePiece {
  zmod::Material material{};
  zmod::Polygon polygon{};
  zmod::Model model{};
  NativePiece() {
    polygon.material = &material;
    model.polygons = &polygon;
    const uint32_t polygons = 1;
    std::memcpy(model.header + 0x10, &polygons, sizeof polygons);
  }
};

struct CockpitTree {
  std::unique_ptr<zcls::Node, int (*)(zcls::Node*)> mech{zcls::object3d_create(),
                                                          zcls::tree_destroy};
  zcls::Node *torso{}, *root{}, *glass{}, *screen{}, *grill{}, *crack{}, *ding{};
  std::shared_ptr<zcls::SourceAsset> mech_asset = std::make_shared<zcls::SourceAsset>();
  std::shared_ptr<zcls::SourceAsset> hud_asset = std::make_shared<zcls::SourceAsset>();
  NativePiece glass_piece, screen_piece, crack_piece, ding_piece;
  zvid::D3DTexture screen_frames[2]{{11, 1, 1, 1}, {12, 1, 1, 1}};
  zvid::D3DTexture crack_picture{21, 5, 3, 3}, ding_picture{22, 5, 1, 3};
  zimg::TextureEntry screen_entries[2]{}, crack_entry{}, ding_entry{};
  zimg::TextureEntry* cycle_textures[2]{&screen_entries[0], &screen_entries[1]};
  zmod::Cycle cycle{};

  zcls::Node* add(const char* name, zcls::Node* parent,
                  const std::shared_ptr<zcls::SourceAsset>& asset) {
    zcls::Node* node = zcls::object3d_create();
    EXPECT(node && zcls::object3d_add_child(parent, node) == 0);
    zcls::node_set_name(node, name);
    node->source_asset = asset;
    return node;
  }

  CockpitTree() {
    mech_asset->name = "mech_alpha.flt";
    hud_asset->name = "mech_alpha_hud.flt";
    zcls::node_set_name(mech.get(), "alpha");
    mech->source_asset = mech_asset;
    mech->source_asset_root = true;
    torso = add("torso", mech.get(), mech_asset);
    root = add("cockpit", torso, hud_asset);
    root->source_asset_root = true;
    root->loaded_as_cockpit = true;  // as mech3::hud_model marks it
    glass = add("window", root, hud_asset);
    screen = add("cpit_ania", root, hud_asset);
    grill = add("grill", root, hud_asset);
    crack = add("crack01", grill, hud_asset);
    ding = add("ding01", root, hud_asset);
    glass->model = &glass_piece.model;
    screen->model = &screen_piece.model;
    crack->model = &crack_piece.model;
    ding->model = &ding_piece.model;
    for (int index = 0; index < 2; ++index) screen_entries[index].surface = &screen_frames[index];
    crack_entry.surface = &crack_picture;
    ding_entry.surface = &ding_picture;
    crack_piece.material.flags = 1;
    crack_piece.material.texture = &crack_entry;
    ding_piece.material.flags = 1;
    ding_piece.material.texture = &ding_entry;
    // CycleTextureSetOn's shape (docs/cockpit-damage.md): flag 4 and a cycle.
    cycle.looping = 1;
    cycle.frame = 0xffffffffu;
    cycle.speed = 1.0f;
    cycle.texture_count = 2;
    cycle.added = 2;
    cycle.textures = cycle_textures;
    screen_piece.material.flags = 1 | 4;
    screen_piece.material.cycle = &cycle;
    screen_piece.material.texture = &screen_entries[0];
    // Active and tree-valid (render_object3d draws without rebuilding bounds).
    for (zcls::Node* node : {mech.get(), torso, root, glass, screen, grill, crack, ding}) {
      node->set_flags(node->flags() | 0x80004u);
      node->put<uint32_t>(0x2c, node->get<uint32_t>(0x2c) & ~1u);
    }
  }
  ~CockpitTree() {
    for (zcls::Node* node : {glass, screen, crack, ding})
      if (node) node->model = nullptr;
  }
};

// The walk state a render touches, restored after each test.
struct WalkFixture {
  std::unique_ptr<zcls::SceneWalk> old_walk =
      std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
  zmod::WalkState old_model_walk = zmod::walk_state();
  zmod::DrawState old_draw = zmod::draw_state();
  zmod::Zones old_zones = zmod::zones();
  zmth::MatrixStack old_stack = zmth::matrix_stack();
  zmth::View old_view = zmth::view();
  zmth::Projection old_projection = zmth::projection();
  platform::Render3D* old_renderer = zvid::render3d();
  uint32_t old_frame = zcls::frames().frame;
  float old_dt = ztimer::state().dt;
  zmth::Mat34 parent{{1, 0, 0, 0, 1, 0, 0, 0, 1, 5, 6, 7}};
  CockpitRenderer renderer;

  WalkFixture() {
    auto& walk = zcls::scene_walk();
    walk.camera = nullptr;
    walk.hidden_surface = walk.ring = walk.recompute = walk.overlay = walk.morph = 0;
    walk.opacity_top = walk.color_top = -1;
    zmod::walk_state() = {};
    zmod::walk_state().draw = [](zcls::Node* node, uint32_t) -> int32_t {
      g_drawn.emplace_back(node->name());
      return 0;
    };
    zmod::draw_state() = {};
    zmod::zones().mode = 0;
    ztimer::state().dt = 1.0f;
    zvid::set_render3d(&renderer);
  }
  ~WalkFixture() {
    zvid::set_render3d(old_renderer);
    zcls::scene_walk() = *old_walk;
    zmod::walk_state() = old_model_walk;
    zmod::draw_state() = old_draw;
    zmod::zones() = old_zones;
    zmth::matrix_stack() = old_stack;
    zmth::view() = old_view;
    zmth::projection() = old_projection;
    zcls::frames().frame = old_frame;
    ztimer::state().dt = old_dt;
    g_drawn.clear();
  }
  // One walk from the mech root, with `parent` as the world matrix above it.
  void render(CockpitTree& tree) {
    g_drawn.clear();
    zmth::matrix_stack() = {};
    zmth::matrix_stack().slot[0] = zmth::matrix_stack().slot[1] = &parent;
    zmth::matrix_stack().top = 1;
    zcls::render_node(tree.mech.get(), 1);
  }
};

// A camera, its window and an empty world, as tests/test_camera_visual_far.cpp
// builds them, so zcls::render_subtree runs its own camera setup (camera_update,
// set_camera, the view matrix and the culling walk in mode 2) before the hook.
// The camera sits at (0, 0, 10) looking down -z at the cockpit.
struct CameraRig {
  mech3::Rect old_render = mech3::render();
  zmod::Lighting old_lighting = zmod::lighting();
  zmod::LightList old_lights = zmod::light_list();
  zmod::ViewPolygon old_polygon = zmod::view_polygon();
  zcls::WorldRenderHooks old_hooks = zcls::world_render_hooks();
  zcls::Node camera_node{}, window_node{}, world_node{};
  zcls::Camera camera{};
  zcls::Window window{};
  zcls::World world{};
  zcls::Partition partitions[25]{};
  zcls::Partition* rows[5]{};

  CameraRig() {
    zcls::world_render_hooks() = {};
    mech3::set_render_origin(0, 0);
    mech3::set_render_size(640, 480);
    zmod::draw_state().shadows = 0;
    camera_node.put<int32_t>(0x34, 1);
    camera_node.data = &camera;
    window_node.put<int32_t>(0x34, 3);
    window_node.data = &window;
    world_node.put<int32_t>(0x34, 2);
    world_node.data = &world;
    camera.nodes[0] = &world_node;
    camera.nodes[1] = &window_node;
    for (int row = 0; row < 5; ++row) rows[row] = &partitions[row * 5];
    camera.put(0xd8, 1.0f);
    camera.put(0xdc, 1.0f);
    EXPECT(zcls::camera_set_clip(&camera_node, 1.0f, 800.0f) == 0);
    window.put<int32_t>(8, 640);
    window.put<int32_t>(12, 480);
    world.rows = rows;
    world.put(0x34, -2000.0f);
    world.put(0x38, -2000.0f);
    world.put(0x44, 2000.0f);
    world.put(0x48, 2000.0f);
    world.put(0x64, 4000.0f);
    world.put(0x68, 4000.0f);
    world.put(0x74, 1.0f / 4000.0f);
    world.put(0x78, 1.0f / 4000.0f);
    world.put<int32_t>(0x88, 1);
    world.put<int32_t>(0x8c, 1);
    EXPECT(zcls::camera_set_fov_angles(&camera_node, 1.0f, 0.8f) == 0);
    EXPECT(zcls::camera_set_position(&camera_node, 0.0f, 0.0f, 10.0f) == 0);
    EXPECT(zcls::camera_set_rotation(&camera_node, 0.0f, 0.0f, 0.0f) == 0);
  }
  ~CameraRig() {
    zmod::retire_world_lights(&world);
    zcls::world_render_hooks() = old_hooks;
    mech3::render() = old_render;
    zmod::lighting() = old_lighting;
    zmod::light_list() = old_lights;
    zmod::view_polygon() = old_polygon;
  }
  // Every node of the tree gets bounds around the cockpit, so the culling walk
  // keeps it: a valid bounding sphere, and a box (flag 0x100) for when a moved
  // ancestor makes the walk rebuild the sphere (it skips a node with no box).
  static void place_in_view(zcls::Node* node) {
    const float sphere[4] = {0.0f, 0.0f, 0.0f, 50.0f};
    std::memcpy(node->raw + 0x64, sphere, sizeof sphere);
    const float box[6] = {-20.0f, -20.0f, -20.0f, 20.0f, 20.0f, 20.0f};
    std::memcpy(node->raw + 0x74, box, sizeof box);
    node->set_flags(node->flags() | 0x100u);
    for (int32_t child = 0; child < node->child_count(); ++child)
      place_in_view(node->children[child]);
  }
};

bool drew(const char* name) {
  for (const auto& drawn : g_drawn)
    if (drawn == name) return true;
  return false;
}

}  // namespace

TEST(cockpit_hook_false_draws_the_native_subtree) {
  WalkFixture fixture;
  CockpitTree tree;
  fixture.renderer.cockpit_root = tree.root;
  // The pre-971 path: a root hud_model did not load is never offered.
  tree.root->loaded_as_cockpit = false;
  fixture.render(tree);
  const auto expected = g_drawn;
  const auto expected_texture = tree.screen_piece.material.texture;
  EXPECT(fixture.renderer.queries == 0);
  EXPECT(expected.size() == 4 && drew("window") && drew("cpit_ania") && drew("crack01"));
  // Answering false: the same native draws in the same order.
  tree.root->loaded_as_cockpit = true;
  tree.screen_piece.material.texture = &tree.screen_entries[0];
  fixture.render(tree);
  EXPECT(fixture.renderer.queries == 1 && fixture.renderer.submits == 0);
  EXPECT(g_drawn == expected);
  EXPECT(tree.screen_piece.material.texture == expected_texture);
  // The live state was not read: reading it steps the screen cycle, which
  // would leave index 1 and this frame even though frame 0's picture is the
  // same one.
  EXPECT(tree.cycle.index == 0.0f && tree.cycle.frame == 0xffffffffu);
  // Legacy geometry stops before the query, and steps nothing either.
  fixture.renderer.mode = cc::geometry::Mode::legacy;
  fixture.render(tree);
  EXPECT(fixture.renderer.queries == 1 && g_drawn == expected);
  EXPECT(tree.cycle.index == 0.0f && tree.cycle.frame == 0xffffffffu);
}

TEST(cockpit_hook_ignores_a_distance_lod_tree) {
  WalkFixture fixture;
  CockpitTree tree;
  // lod_switch hangs the distance-LOD tree's clone under the mech root: a
  // library root of another asset of the same mech, as a cockpit is under the
  // torso. hud_model never loaded it, so it is never offered and its subtree
  // draws natively, even to a renderer that would take it.
  auto lod_asset = std::make_shared<zcls::SourceAsset>();
  lod_asset->name = "mech_alpha_1.flt";
  zcls::Node* lod = tree.add("alpha_lod", tree.mech.get(), lod_asset);
  lod->source_asset_root = true;
  zcls::Node* lod_part = tree.add("lod_part", lod, lod_asset);
  NativePiece lod_piece;
  lod_part->model = &lod_piece.model;
  for (zcls::Node* node : {lod, lod_part}) {
    node->set_flags(node->flags() | 0x80004u);
    node->put<uint32_t>(0x2c, node->get<uint32_t>(0x2c) & ~1u);
  }
  zcls::node_set_active(tree.root, 0);
  fixture.renderer.cockpit_root = lod;
  fixture.renderer.answer = true;
  fixture.render(tree);
  lod_part->model = nullptr;
  EXPECT(fixture.renderer.queries == 0 && fixture.renderer.submits == 0);
  EXPECT(g_drawn.size() == 1 && drew("lod_part"));
}

TEST(cockpit_hook_true_skips_the_native_subtree) {
  WalkFixture fixture;
  CockpitTree tree;
  fixture.renderer.cockpit_root = tree.root;
  fixture.renderer.answer = true;
  const float local[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0.5f, 1.5f, 2.5f};
  EXPECT(zcls::object3d_set_matrix(tree.root, local) == 0);
  zcls::frames().frame = 100;
  fixture.render(tree);
  EXPECT(fixture.renderer.queries == 1 && fixture.renderer.submits == 1);
  EXPECT(g_drawn.empty());
  // The root has no model; the context is still built at its live pose.
  const auto& context = fixture.renderer.context;
  EXPECT(context.node == tree.root && context.ordinary && !context.morphing &&
         context.source_vertices == 0 && context.source_polygons == 0);
  EXPECT(fixture.renderer.world[9] == 5.5f && fixture.renderer.world[10] == 7.5f &&
         fixture.renderer.world[11] == 9.5f);
  // Live state: crack and ding activity and their native pictures.
  const auto& live = fixture.renderer.live;
  EXPECT(live.cracks[0] && !live.cracks[1] && live.dings[0] && !live.dings[2]);
  EXPECT(live.crack_textures[0].handle == 21 && live.crack_textures[0].address_u == 3 &&
         live.crack_textures[0].address_v == 3);
  EXPECT(live.ding_textures[0].handle == 22 && live.ding_textures[0].address_u == 1);
  EXPECT(live.crack_textures[1].handle == -1);
  EXPECT(live.screen_textures[0].handle == 11 && live.screen_textures[1].handle == -1);
  // The cycle steps once a frame, as the native polygon draw would.
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == 11);
  zcls::frames().frame = 101;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == 12);
  // A photo draw keeps the frozen frame.
  zcls::frames().frame = 102;
  {
    zcls::interp::PhotoDrawScope photo(0.0f);
    zvid::set_render3d(&fixture.renderer);
    fixture.render(tree);
  }
  EXPECT(fixture.renderer.live.screen_textures[0].handle == 12);
  // An inactive ancestor hides a crack, exactly as the native walk would.
  zcls::node_set_active(tree.grill, 0);
  fixture.render(tree);
  EXPECT(!fixture.renderer.live.cracks[0] && fixture.renderer.live.dings[0]);
  zcls::node_set_active(tree.grill, 1);
  zcls::node_set_active(tree.crack, 0);
  fixture.render(tree);
  EXPECT(!fixture.renderer.live.cracks[0]);
}

TEST(cockpit_hook_fixed_screen_slots_and_guards) {
  WalkFixture fixture;
  CockpitTree tree;
  fixture.renderer.cockpit_root = tree.root;
  fixture.renderer.answer = true;
  // Only cpit_anib: slot 1 animates, slots 0 and 2 keep their HD textures.
  zcls::node_set_name(tree.screen, "cpit_anib");
  zcls::frames().frame = 200;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[1].handle == 11);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == -1 &&
         fixture.renderer.live.screen_textures[2].handle == -1);
  zcls::node_set_name(tree.screen, "cpit_ania");
  // A screen with no cycle count, no cycle flag, no polygons or no model gives
  // no screen texture and no crash.
  tree.cycle.texture_count = 0;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == -1);
  tree.cycle.texture_count = 2;
  tree.screen_piece.material.flags = 1;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == -1);
  tree.screen_piece.material.flags = 1 | 4;
  const uint32_t no_polygons = 0;
  std::memcpy(tree.screen_piece.model.header + 0x10, &no_polygons, sizeof no_polygons);
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == -1);
  tree.screen->model = nullptr;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.screen_textures[0].handle == -1);
  // A crack whose texture has no surface gives no picture.
  tree.crack_entry.surface = nullptr;
  fixture.render(tree);
  EXPECT(fixture.renderer.live.cracks[0] && fixture.renderer.live.crack_textures[0].handle == -1);
}

TEST(cockpit_hook_inactive_root_and_identity_local) {
  WalkFixture fixture;
  CockpitTree tree;
  fixture.renderer.cockpit_root = tree.root;
  fixture.renderer.answer = true;
  // An inactive cockpit root is neither offered nor drawn natively.
  zcls::node_set_active(tree.root, 0);
  fixture.render(tree);
  EXPECT(fixture.renderer.queries == 0 && g_drawn.empty());
  zcls::node_set_active(tree.root, 1);
  // Data flag 8 (identity local, nothing pushed) gives the same pose as an
  // explicit identity matrix.
  fixture.render(tree);
  const auto implicit = fixture.renderer.world;
  const float identity[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  EXPECT(zcls::object3d_set_matrix(tree.root, identity) == 0);
  fixture.render(tree);
  EXPECT(fixture.renderer.submits == 2 && fixture.renderer.world == implicit);
  EXPECT(implicit[9] == 5.f && implicit[10] == 6.f && implicit[11] == 7.f);
}

TEST(cockpit_hook_through_render_subtree_with_a_camera) {
  WalkFixture fixture;
  CameraRig rig;
  CockpitTree tree;
  CameraRig::place_in_view(tree.mech.get());
  fixture.renderer.cockpit_root = tree.root;
  const float local[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0.5f, 1.5f, 2.5f};
  EXPECT(zcls::object3d_set_matrix(tree.root, local) == 0);
  zcls::frames().frame = 300;
  // Answering false: the whole native subtree draws, nothing is submitted.
  g_drawn.clear();
  EXPECT(zcls::render_subtree(&rig.camera_node, tree.mech.get(), 1) == 0);
  EXPECT(fixture.renderer.queries == 1 && fixture.renderer.submits == 0);
  EXPECT(g_drawn.size() == 4 && drew("window") && drew("cpit_ania") && drew("crack01") &&
         drew("ding01"));
  // Answering true: the HD cockpit is submitted at the root's world pose and
  // the camera's view, and no native piece draws.
  fixture.renderer.answer = true;
  g_drawn.clear();
  EXPECT(zcls::render_subtree(&rig.camera_node, tree.mech.get(), 1) == 0);
  EXPECT(fixture.renderer.queries == 2 && fixture.renderer.submits == 1);
  EXPECT(g_drawn.empty());
  const auto& context = fixture.renderer.context;
  EXPECT(context.node == tree.root && context.world_to_camera != nullptr);
  EXPECT(fixture.renderer.world[9] == 0.5f && fixture.renderer.world[10] == 1.5f &&
         fixture.renderer.world[11] == 2.5f);
  // Camera space is x right, y down, z forward: the camera 10 units up +z
  // looking down -z sees the root at (0.5, -1.5, 7.5).
  const auto& camera = fixture.renderer.camera;
  EXPECT(std::abs(camera[9] - 0.5f) < 1e-4f && std::abs(camera[10] + 1.5f) < 1e-4f &&
         std::abs(camera[11] - 7.5f) < 1e-4f);
  EXPECT(fixture.renderer.live.cracks[0] && fixture.renderer.live.screen_textures[0].handle == 11);
}
