#include <cmath>
#include <cstring>
#include <utility>

#include "check.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zutil/ztimer.h"
#include "upgrades/clock/blend.h"

namespace {
float* local(zcls::Node* n) { return static_cast<zcls::Object3d*>(n->data)->floats(0x30); }
void place(zcls::Node* n, float x, float y, float z) {
  const float m[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, x, y, z};
  zcls::object3d_set_matrix(n, m);
}
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }
}  // namespace

// BT-49 (docs/fixed-clock.md): the drawing between the last two steps. A node that moved is drawn part way, its
// world marked stale; a node that jumped, or a slot made again since the step, is drawn where it is; a camera's angle
// goes the short way round; after the drawing every step's value is back, so no step reads a drawn one.
TEST(fixed_clock_blend_draws_between_steps_and_puts_the_steps_back) {
  zcls::NodePool pool = std::move(zcls::nodes());
  zcls::Lists lists = std::move(zcls::lists());
  zcls::nodes() = zcls::NodePool{};
  zcls::nodes().free_head = -1;
  zcls::lists() = zcls::Lists{};
  fclock::blend_forget();
  zcls::Node* walker = zcls::object3d_create();
  zcls::Node* jumper = zcls::object3d_create();
  zcls::Node* reused = zcls::object3d_create();
  zcls::Node* cam = zcls::camera_create();
  place(walker, 0, 0, 0), place(jumper, 0, 0, 0), place(reused, 0, 0, 0);
  zcls::camera_set_position(cam, 0, 0, 0);
  zcls::camera_set_rotation(cam, 0, 3.1f, 0);
  fclock::blend_snapshot();
  place(walker, 1, 2, 3), place(jumper, 100, 0, 0), place(reused, 1, 0, 0);
  ++reused->serial;  // as node_alloc gives a slot used again
  zcls::camera_set_position(cam, 2, 0, 0);
  zcls::camera_set_rotation(cam, 0, -3.1f, 0);
  fclock::blend_snapshot();
  auto* c = static_cast<zcls::Camera*>(cam->data);
  static_cast<zcls::Object3d*>(walker->data)->put<uint32_t>(0, 0);  // its world clean, as after a walk

  fclock::blend_apply(0.5f);
  EXPECT(fclock::blend_applied());
  EXPECT(ztimer::state().blend == 0.5f);
  EXPECT(near(local(walker)[9], 0.5f) && near(local(walker)[10], 1.0f) && near(local(walker)[11], 1.5f));
  EXPECT(static_cast<zcls::Object3d*>(walker->data)->get<uint32_t>(0) & 0x20);  // its world made again
  EXPECT(local(jumper)[9] == 100.0f);
  EXPECT(local(reused)[9] == 1.0f);
  EXPECT(near(c->get<float>(0x14), 1.0f));
  EXPECT(std::fabs(c->get<float>(0x24)) > 3.1f);  // past pi, not through 0

  fclock::blend_restore();
  EXPECT(!fclock::blend_applied());
  EXPECT(ztimer::state().blend == -1.0f);
  EXPECT(local(walker)[9] == 1.0f && local(walker)[10] == 2.0f && local(walker)[11] == 3.0f);
  EXPECT(static_cast<zcls::Object3d*>(walker->data)->get<uint32_t>(0) & 0x20);
  EXPECT(c->get<float>(0x14) == 2.0f && c->get<float>(0x24) == -3.1f);

  fclock::blend_forget();
  zcls::nodes() = std::move(pool);
  zcls::lists() = std::move(lists);
}
