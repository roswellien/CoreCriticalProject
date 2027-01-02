#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "check.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_clip2d.h"
#include "gamez/zmodel/gmod_clip3d.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zrender/zrndr_span.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "platform/render3d.h"

namespace {
// Counts the textures that reach the graphics card, and draws nothing.
struct CountingRenderer : platform::Render3D {
  int created = 0, updated = 0;
  const char* driver_name() const override { return "shadow plan test"; }
  int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return created++; }
  void release_texture(int32_t) override {}
  void set_mip_bias(float) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override { ++updated; }
  void set_viewport(int, int, int, int) override {}
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void clear_depth_rect(int, int, int, int) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int,
            const platform::DrawState&) override {}
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {}
};

// A flat triangle, wound so that it casts a shadow, with a second shape to morph into.
struct Triangle {
  float vertices[9] = {-2, 1, -2, 0, 1, 3, 3, 1, -1};
  float morphs[9] = {-3, 1, -3, 1, 1, 2, 2, 1, -3};
  uint32_t corners[3] = {0, 1, 2};
  zmod::Polygon polygon{};
  zmod::Model model{};
  Triangle() {
    polygon.flags = 3;
    polygon.vertex_indices = corners;
    model.polygons = &polygon;
    model.vertices = vertices;
    model.morphs = morphs;
    put(0x10, 1);  // polygons
    put(0x14, 3);  // vertices
    put(0x1c, 3);  // morph vertices
  }
  void put(int offset, uint32_t value) { std::memcpy(model.header + offset, &value, 4); }
  void morph(float factor) {
    put(8, 8);
    std::memcpy(model.header + 0x24, &factor, 4);
  }
};

void place(zcls::Node* node, float x, float z, float stretch) {
  const float matrix[12] = {stretch, 0, 0, 0, 1, 0, 0, 0, 1, x, 0, z};
  zcls::object3d_set_matrix(node, matrix);
}

// What the tests here change: all put back at the end. The nodes get a pool of their own.
struct SavedState {
  zcls::NodePool pool = std::move(zcls::nodes());
  zcls::Lists lists = std::move(zcls::lists());
  zcls::Frames frames = zcls::frames();
  zmod::ShadowCasters drawn_casters = zmod::shadow_casters();
  zmth::View view = zmth::view();
  platform::Render3D* renderer = zvid::render3d();
  zmod::ShadowCaster* casters = zmod::caster_list();
  zmod::ShadowState shadow = zmod::shadow_state();
  zrndr::SoftTarget target = zrndr::soft_target();
  zmth::MatrixStack stack = zmth::matrix_stack();
  zmth::Mat34 base = {};
  SavedState() {
    zcls::nodes() = zcls::NodePool{};
    zcls::lists() = zcls::Lists{};
    zmod::caster_list() = nullptr;
    zmth::reset_stack();
    zmth::push(&base);
    zmth::load_identity();
  }
  ~SavedState() {
    zcls::classes_reset();
    zcls::nodes() = std::move(pool);
    zcls::lists() = std::move(lists);
    zcls::frames() = frames;
    zmod::shadow_casters() = drawn_casters;
    zmth::view() = view;
    zmth::matrix_stack() = stack;
    zrndr::soft_target() = target;
    zmod::shadow_state() = shadow;
    zmod::caster_list() = casters;
    zvid::set_render3d(renderer);
  }
};

// A "mech" of two parts, the second with a level of detail's morph.
struct Mech {
  Triangle body, arm;
  zcls::Node* root = zcls::object3d_create();
  zcls::Node* child = zcls::object3d_create();
  Mech() {
    constexpr uint32_t kActive = 4;
    root->set_flags(root->flags() | kActive);
    child->set_flags(child->flags() | kActive);
    const float box[6] = {-9, 0, -9, 9, 4, 9};
    std::memcpy(root->raw + 0x74, box, sizeof box);
    root->model = &body.model;
    child->model = &arm.model;
    arm.morph(0.25f);
    zcls::node_add_child(root, child);
    place(root, 10, 20, 1.0f);
    place(child, 3, 2, 1.5f);
  }
  ~Mech() {
    // The models are not the pool's. SavedState frees the nodes.
    root->model = child->model = nullptr;
  }
};

zmod::ShadowCaster* caster_for(const Mech& mech) {
  zmod::ShadowCaster* caster = zmod::shadow_new();
  zmod::shadow_set_size(caster, 32, 32);
  zmod::shadow_set_node(caster, mech.root);
  zmod::shadow_enable(caster, 1);
  zmod::shadow_set_color(caster, 0x4208);
  const float position[3] = {10, 0, 20};
  zmod::shadow_set_position(caster, position);
  return caster;
}

std::vector<uint16_t> pixels_of(const zmod::ShadowCaster* caster) {
  const auto* image = static_cast<const zimg::Texture*>(caster->image);
  const auto* first = static_cast<const uint16_t*>(image->pixels);
  return {first, first + image->width * image->height};
}

const float kLight[3] = {0.5f, -1.0f, 0.25f};
constexpr float kGround = -1.0f;
}  // namespace

// A planned shadow costs no painting and no upload until something is drawn with it. Then its
// image is the one shadow_draw would have made when it was planned, whatever moved since.
TEST(shadow_image_planned_is_painted_on_use_as_it_was_then) {
  SavedState saved;
  CountingRenderer renderer;
  zvid::set_render3d(&renderer);
  Mech mech;
  zmod::ShadowCaster* at_once = caster_for(mech);
  zmod::ShadowCaster* planned = caster_for(mech);
  EXPECT(zmod::shadow_draw(at_once, kLight, kGround) == 0);
  const std::vector<uint16_t> expected = pixels_of(at_once);
  bool shows_something = false;
  for (const uint16_t pixel : expected) shows_something |= pixel != expected[0];
  EXPECT(shows_something);

  EXPECT(zmod::shadow_plan(planned, kLight, kGround) == 0);
  EXPECT(renderer.created == 0 && planned->texture == nullptr);
  EXPECT(std::memcmp(planned->box_min, at_once->box_min, sizeof planned->box_min) == 0);
  EXPECT(std::memcmp(planned->box_max, at_once->box_max, sizeof planned->box_max) == 0);
  EXPECT(std::memcmp(planned->scale, at_once->scale, sizeof planned->scale) == 0);

  // What a frame does between the plan and the use: hides the player's own mech, moves parts
  // for the view, and changes a level of detail.
  mech.root->set_flags(mech.root->flags() & ~4u);
  place(mech.child, -4, -1, 0.5f);
  mech.arm.morph(0.9f);
  zmod::shadow_use_image(planned);
  EXPECT(pixels_of(planned) == expected);
  EXPECT(renderer.created == 1 && planned->texture != nullptr);

  zmod::shadow_use_image(planned);  // the next polygon of the same frame
  EXPECT(renderer.created == 1 && renderer.updated == 0);

  // The next frame, as things are now.
  mech.root->set_flags(mech.root->flags() | 4u);
  EXPECT(zmod::shadow_draw(at_once, kLight, kGround) == 0);
  EXPECT(zmod::shadow_plan(planned, kLight, kGround) == 0);
  EXPECT(renderer.updated == 0);
  zmod::shadow_use_image(planned);
  EXPECT(pixels_of(planned) == pixels_of(at_once));
  EXPECT(pixels_of(planned) != expected);
  EXPECT(renderer.updated == 1);
  zmod::shadow_delete(planned);
  zmod::shadow_delete(at_once);
}

// A plan that fails leaves the image as it is, and nothing of the plan before it: the models that
// one points at may be gone.
TEST(shadow_plan_that_fails_drops_the_one_before) {
  SavedState saved;
  CountingRenderer renderer;
  zvid::set_render3d(&renderer);
  Mech mech;
  zmod::ShadowCaster* caster = caster_for(mech);
  EXPECT(zmod::shadow_plan(caster, kLight, kGround) == 0);
  const std::vector<uint16_t> before = pixels_of(caster);
  const float light_from_below[3] = {0.5f, 1.0f, 0.25f};
  EXPECT(zmod::shadow_plan(caster, light_from_below, kGround) == 1);
  zmod::shadow_use_image(caster);
  EXPECT(pixels_of(caster) == before && renderer.created == 0);
  zmod::shadow_delete(caster);
}

// The ground under the mech, drawn polygon by polygon, asks for the image and gets its texture.
// Ground out of the shadow's reach does not.
TEST(shadow_image_is_made_when_a_polygon_lies_in_the_shadow) {
  SavedState saved;
  CountingRenderer renderer;
  zvid::set_render3d(&renderer);
  Mech mech;
  zmod::ShadowCaster* caster = caster_for(mech);
  EXPECT(zmod::shadow_plan(caster, kLight, kGround) == 0);
  const float straight_up[3] = {0, 1, 0};
  std::memcpy(caster->slope_cam, straight_up, sizeof straight_up);
  zmod::ShadowCasters& casters = zmod::shadow_casters();
  casters.all[0] = caster;
  casters.all_count = 1;
  zmod::use_all_casters();
  zmth::view().camera = zmth::Mat34{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};

  const auto draw_ground_at = [&](float x, float z) {
    const float corners[3][3] = {
        {x - 5, kGround, z - 5}, {x, kGround, z + 5}, {x + 5, kGround, z - 5}};
    std::memcpy(zmod::clip3d_buffers().cam, corners, sizeof corners);
    zmod::clip2d().shadow.count = 0;
    zmod::collect_shadows(3, straight_up);
    return zmod::clip2d().shadow.count;
  };
  EXPECT(draw_ground_at(500, 500) == 0);
  EXPECT(renderer.created == 0);
  EXPECT(draw_ground_at(10, 20) == 1);
  EXPECT(renderer.created == 1);
  EXPECT(zmod::clip2d().shadow.texture[0] != nullptr);
  EXPECT(zmod::clip2d().shadow.texture[0] == caster->texture);
  zmod::clip2d().shadow.count = 0;
  zmod::shadow_delete(caster);
}

// The use comes in the middle of a model's drawing, which goes on with the same buffers.
TEST(shadow_image_painted_in_mid_draw_leaves_the_draws_buffers_alone) {
  SavedState saved;
  CountingRenderer renderer;
  zvid::set_render3d(&renderer);
  Mech mech;
  zmod::ShadowCaster* caster = caster_for(mech);
  EXPECT(zmod::shadow_plan(caster, kLight, kGround) == 0);

  auto& model = zmod::draw_buffers().cam;
  auto& polygon = zmod::clip3d_buffers().cam;
  for (int i = 0; i < zmod::kModelVerts; ++i)
    for (float& value : model[i]) value = static_cast<float>(i) + 0.5f;
  for (auto& vertex : polygon)
    for (float& value : vertex) value = 7.25f;
  zrndr::soft_target().winding = 5;
  zrndr::soft_target().pitch = 1234;
  const int top = zmth::matrix_stack().top;

  zmod::shadow_use_image(caster);

  bool model_kept = true, polygon_kept = true;
  for (int i = 0; i < zmod::kModelVerts; ++i)
    for (const float value : model[i]) model_kept &= value == static_cast<float>(i) + 0.5f;
  for (const auto& vertex : polygon)
    for (const float value : vertex) polygon_kept &= value == 7.25f;
  EXPECT(model_kept);
  EXPECT(polygon_kept);
  EXPECT(zrndr::soft_target().winding == 5 && zrndr::soft_target().pitch == 1234);
  EXPECT(zmth::matrix_stack().top == top);
  zmod::shadow_delete(caster);
}
