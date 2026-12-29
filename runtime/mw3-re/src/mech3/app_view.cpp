#include "mech3/app_view.h"
#include "mech3/mech_move.h"

#include "mech3/hud.h"
#include "mech3/mech_hud.h"
#include "mech3/world_rain.h"

#include <cstring>
#include <memory>

#include "gamez/zclass/camera.h"
#include "mech3/app_hud.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_di.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/list.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zeffect/zeff_anim_run.h"
#include "mech3/app_mech.h"
#include "mech3/live_view.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/mech_reader.h"
#include "mech3/player_view.h"
#include "upgrades/clock/blend.h"
#include "upgrades/clock/fixed_clock.h"
#include "mech3/app_vehicle.h"
#include "mech3/veh_basic.h"
#include "mech3/veh_basic_object.h"

namespace mech3 {

int32_t mw2_jump_jets();  // options.cpp

namespace {
ViewProgram g_p;
bool g_wired = false;
std::unique_ptr<PlayerView> g_view;
// The view's target as the program names it, and as a mech (null while the
// view is on the stealth object, the game editor's: editor.md S4).
void* g_target = nullptr;
Mech* g_target_mech = nullptr;
Mech* g_view_mech = nullptr;  // the view's target when it is a mech (vt+0x104 is then 0x0041b980)

zcls::Node* zn(void* p) { return static_cast<zcls::Node*>(p); }

struct ProgramViewHooks : ViewHooks {
  void set_camera_option(int32_t m) override { program_camera_set(m); }  // 0x0040ce10 (the camera key, playtest #5)
  uint32_t unported(const char* key, std::initializer_list<zgame::Arg>) override {
    return g_wired && g_p.unported ? g_p.unported(g_p.ctx, key) : 0;
  }
  void camera_set_position(Node3 cam, float x, float y, float z) override { zcls::camera_set_position(zn(cam), x, y, z); }
  // Ours (#287): a spectator's camera only watches an arena bot. The stock
  // cameras drive the viewed mech as a player's: the outside camera's look
  // ahead re-centers its torso (torso_465a00) and the cockpit sets its torso
  // and controls modes, which fought the bot's own torso aim. With its HUD
  // (mech_hud.cpp, viewed_hud) it cost the viewed side about 11 points of
  // win rate in mirrored bot matches (36% to 47% of decided matches once
  // both were fixed, 300 matches each). None of the calls below touch an
  // arena bot.
  void torso_cockpit(Mech& m, int32_t on) override {  // 0x0041ce10 -> 0x00464580 on the torso
    if (m.arena_bot) return;
    if (m.torso) m.torso->set_cockpit(on != 0);
  }
  void camera_set_rotation(Node3 cam, float x, float y, float z) override { zcls::camera_set_rotation(zn(cam), x, y, z); }
  void camera_add_position(Node3 cam, float x, float y, float z) override { zcls::camera_add_position(zn(cam), x, y, z); }
  void camera_set_horizon(Node3 cam, Node3 horizon) override {
    if (horizon) zcls::camera_set_horizon(zn(cam), zn(horizon));
  }
  Node3 find_node(int32_t list, const char* name) override { return zcls::list_find_by_name(list, name); }
  uint32_t node_flags(Node3 node) override {
    const zcls::Node* n = zn(node);
    return n && n->data ? *static_cast<const uint8_t*>(n->data) : 0;
  }
  // The object3d's world position (its data +0x84).
  const float* node_position(Node3 node) override {
    static float none[3] = {};
    const zcls::Node* n = zn(node);
    return n && n->data ? reinterpret_cast<const float*>(static_cast<const uint8_t*>(n->data) + 0x84) : none;
  }
  void node_refresh(Node3 node) override {
    zmth::Mat34 m;
    zmth::push(&m);
    zmth::load_identity();
    zcls::node_to_world(zn(node), 1);
    zmth::pop();
  }
  void node_world_position(Node3 node, float out[3]) override { zcls::node_world_position(zn(node), out); }
  Node3 node_parent(Node3 node) override {
    const zcls::Node* n = zn(node);
    return n && n->parent_count() > 0 ? n->parents[0] : nullptr;
  }
  void node_remove_child(Node3 parent, Node3 child) override {
    if (parent) zcls::node_remove_child(zn(parent), zn(child));
  }
  void node_add_child(Node3 parent, Node3 child) override {
    if (parent) zcls::node_add_child(zn(parent), zn(child));
  }
  Node3 world_node() override { return g_view ? zcls::camera_world(zn(g_view->camera)) : nullptr; }
  void node_set_intersect(Node3 node, int32_t on) override { zcls::node_set_intersect(zn(node), on); }
  void query_mode(int32_t on) override { zcls::segment_options().first_hit = on; }
  int32_t segment_query(const float* a, const float* b, uint8_t* found) override {  // 0x004eed90
    zcls::LineHits hits;
    const int32_t r = zcls::segment_list(zn(world_node()), a, b, &hits);
    *found = hits.count;
    return r;
  }
  const float* camera_position(Node3 cam) override {
    const zcls::Node* n = zn(cam);
    static float none[3] = {};
    return n && n->data ? reinterpret_cast<const float*>(static_cast<const uint8_t*>(n->data) + 0x14) : none;
  }
  // The ground under the camera (0x004edab0 on the world, kept for the
  // water check 0x004abd90): an outside camera is lifted out of the ground,
  // and under water the world takes the water's fog (0x0040b0e0).
  zcls::GroundHits ground{};
  bool ground_query(float x, float y, float z) override {
    ground.count = 0;
    Node3 w = world_node();
    return !w || zcls::ground_point(zn(w), x, y, z, &ground) != 0;
  }
  float water_query(float y, float height, int32_t* index, uint8_t flag, int32_t* kind, float* level) override {
    const float found = ground_pick(ground, y, height, index, flag, kind, level);  // 0x004abd90
    mech3::set_camera_ground(found);  // ours (#997): the world rain's splashes land near it
    return found;
  }
  uint8_t water_flag() override { return 1; }
  // Mech3.exe 1.2 @ 0x0040b080 on the ground's hit `index`: the camera's
  // zone list from that polygon's (0x004f6c80), then the render's
  // [0x0074a328], the view's target's zones (zEntity's 0x005a80d0: its +0x64,
  // its node's zone byte through 0x005a80c0 -> 0x004eb810) and the
  // animations' (0x00502d70). docs/view.md section 1.
  void camera_zone(Node3 cam, int32_t index, Vehicle* target) override {
    if (index < 0 || index >= ground.count) return;
    zcls::Node* c = zn(cam);
    zcls::camera_set_zone(c, reinterpret_cast<const uint8_t*>(&ground.hit[index].zone[0]));
    if (!c || !c->data || c->cls() != 1) return;
    const uint8_t* list = static_cast<zcls::Camera*>(c->data)->raw + 0x1e4;
    std::memcpy(zmod::zones().list, list, 4);
    // Ours (#287): an arena spectator's camera leaves the watched bot's zones
    // as the bot's own, like every other bot's.
    if (target && !world().arena_spectating) {
      std::memcpy(&target->x64, list, 4);
      zcls::node_set_zone(zn(target->node), list[1]);
    }
    zeff::anim_set_zone(list);
  }
  void world_fog_range(float a, float b) override {
    if (Node3 w = world_node()) zcls::world_set_fog_range(zn(w), a, b);
  }
  void world_fog_color(float r, float g, float b) override {
    if (Node3 w = world_node()) zcls::world_set_fog_color(zn(w), r, g, b);
  }
  void world_fog_altitude(float a, float b) override {
    if (Node3 w = world_node()) zcls::world_set_fog_altitude(zn(w), a, b);
  }
  bool has_weather() override { return program_weather_flags() != nullptr; }
  uint32_t weather_flags() override { return *program_weather_flags(); }
  void weather_hide() override { program_weather_show(false); }
  void weather_show() override { program_weather_show(true); }
  // The wall pull-in (0x0040b310) is the port's; its query, on the world.
  void world_segments(float* segs, int32_t points, zcls::SegmentHits* out) override {
    if (Node3 w = world_node()) zcls::segment_query(zn(w), segs, points, out);  // 0x004efcd0
  }
  const float* entity_position(Vehicle& t) override {
    static float p[3];
    zcls::node_world_position(zn(t.node), p);
    return p;
  }
  CameraMode* mech_camera(Mech& t, int32_t id) {
    auto* list = t.pilot ? static_cast<CameraList*>(t.pilot->cameras) : nullptr;
    return list ? list->find(id) : nullptr;
  }
  // A mech's vt+0x10c, else the stealth's (0x004acde0: the vehicles' list).
  CameraMode* target_camera(Vehicle& t, int32_t id) override {
    if (&t == g_target_mech) return mech_camera(*g_target_mech, id);
    return vehicle_camera(id);
  }
  // A mech's vt+0x100 / vt+0x104 (0x0041b930 / 0x0041b980): the mission's player suspended while the
  // view is off it, its HUD on and off; the stealth's vt+0x100 is empty (0x005ac5c0), its vt+0x104
  // (0x004a50d0) turns its overlay off.
  // (Which vehicle is a mech: the attach is program_view_attach's, which sets g_target_mech first.)
  void target_attached(Vehicle& t) override {
    g_view_mech = &t == g_target_mech ? g_target_mech : nullptr;
    if (g_view_mech) view_attached(*g_view_mech);
  }
  void target_detached(Vehicle& t) override {
    if (&t == g_view_mech) {
      g_view_mech = nullptr;
      return view_detached(*static_cast<Mech*>(&t), g_view && g_view->target == &t);
    }
    program_vehicle_view_detached(t);
  }
  uint32_t mech_dead(Mech& t) override { return t.anim_state == 10 ? 1u : 0u; }
  const float* torso_aim(Mech& t) override {
    static float q[4] = {1, 0, 0, 0};
    if (t.torso) t.torso->shake_q(q);
    return q;
  }
  // Mech3.exe 1.2 @ 0x00465900
  float torso_pitch_rate(Mech& t) override {
    const Torso* s = t.torso;
    if (!s || -s->max_yaw == s->yaw || s->yaw == s->max_yaw) return 0.0f;
    return s->twist_in;
  }
  // Mech3.exe 1.2 @ 0x004658c0
  float torso_yaw_rate(Mech& t) override {
    const Torso* s = t.torso;
    if (!s || s->pitch == s->min_pitch || s->pitch == s->max_pitch) return 0.0f;
    return s->pitch_in;
  }
  // The free look's and the cockpit's calls on the mech (playtest #14).
  void mech_41ca30(Mech& t, int32_t on) override {  // 0x0041ca30
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    mech_set_hud_fall(&t, on);
  }
  void mech_41ca60(Mech& t, int32_t on) override {  // 0x0041ca60
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    t.x634 = on ? t.x634 | 1u : t.x634 & ~1u;
  }
  void torso_464ac0(Mech& t, int32_t on) override {
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    if (t.torso) t.torso->set_pitch_lock(on != 0);
  }
  void torso_465a00(Mech& t, int32_t how) override {
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    if (t.torso) t.torso->centre(how);
  }
  void torso_466190(Mech& t, int32_t m) override {
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    if (t.torso) t.torso->set_mode(m);
  }
  void controls_426780(Mech& t, uint32_t v) override {
    if (t.arena_bot) return;  // ours (#287): see torso_cockpit
    if (t.controls) t.controls->set_view(static_cast<int32_t>(v));
  }
  // 0x00502da0: [0x0073f75c], the animations' "in the cockpit" (anim block +0x3c).
  void anim_502da0(int32_t on) override { zeff::anim().block.put<int32_t>(0x3c, on); }
  uint32_t controls_flags(Mech& t) override { return t.controls ? t.controls->flags : 0; }
  int32_t controls_kind(Mech& t) override { return t.controls ? t.controls->view : 0; }
  uint32_t option_5f4d44() override { return static_cast<uint32_t>(program_mouse_mode()); }
  uint8_t head_bob() override { return 1; }       // [0x005e2448]
  float head_bob_scale() override { return 0.15f; }  // [0x005e244c]
  Vehicle* player_target() override { return g_view ? g_view->target : nullptr; }
  // 0x00430aa0 on the view's mech (its HUD; a token, only handed back) and
  // the HUD's weapon list laid out again (0x00446240 on +0x6520).
  uint32_t mech_screen(Mech& t) override { return program_pilot_hud(t.pilot) ? 1 : 0; }
  void screen_look(uint32_t screen) override {
    Mech* t = program_view_mech();
    if (screen && t) program_hud_weapons_layout(program_pilot_hud(t->pilot));
  }
  uint32_t pilot_game() override { return 0; }
  uint8_t game_byte_8e(uint32_t) override { return 0; }
  const float* mission_fog(bool water) override { return program_mission_fog(water); }
  void* dfn_reader(int32_t roster) override {
    const MechDfn* d = mech_dfn(roster);
    return d ? d->reader : nullptr;
  }
  void* reader_find(void* node, const char* key) override {
    return node ? zrdr::find(static_cast<zrdr::Node*>(node), key) : nullptr;
  }
  bool reader_float(void* node, const char* key, float* out) override {
    return node && zrdr::get_float(static_cast<zrdr::Node*>(node), key, out);
  }
  bool reader_vec3(void* node, const char* key, float out[3]) override {
    return node && zrdr::get_vec3(static_cast<zrdr::Node*>(node), key, out);
  }
  bool view_fov(float* fov) override {
    if (!g_view || !g_view->camera) return false;
    const zcls::Node* n = zn(g_view->camera);
    *fov = n->data ? static_cast<const zcls::Camera*>(n->data)->get<float>(0xec) : 1.0471976f;
    return true;
  }
};
ProgramViewHooks g_hooks;
}  // namespace

void wire_view(const ViewProgram* p) {
  g_wired = p != nullptr;
  g_p = p ? *p : ViewProgram{};
  g_view.reset();
  set_view_hooks(p ? &g_hooks : nullptr);
  // The viewed mech's falls and getting up (0x00413af0 / 0x00413b70).
  move_calls().fall_camera = p ? +[](Mech& m) { if (g_view) g_view->mech_falls(m); } : nullptr;
  move_calls().restore_camera = p ? +[](Mech& m) { if (g_view) g_view->mech_stands(m); } : nullptr;
  // The controls' view state (0x00426780) asks the view and the mech's cameras.
  ControlsCalls& k = controls_calls();
  k.mech_camera = p ? +[](Mech& m, int32_t id) -> CameraMode* { return g_hooks.mech_camera(m, id); } : nullptr;
  k.view_target = p ? +[]() -> Mech* { return program_view_mech(); } : nullptr;
  k.view_mode = p ? +[]() -> CameraMode* { return g_view ? g_view->mode : nullptr; } : nullptr;
  // [0x005f4c8c] +0x58 +0x40: the view's camera's look (0 and 1 the side views).
  k.camera_view = p ? +[]() -> int { return g_view && g_view->mode ? g_view->mode->look_ : 0; } : nullptr;
  k.mw2_jets = p ? +[]() {
    return mech3::mw2_jump_jets() != 0;
  } : nullptr;  // 0x0040d1e0, the MW2JJets option
}
PlayerView* program_view() { return g_view.get(); }
int32_t program_view_mode_id() { return g_view && g_view->mode ? g_view->mode->id : -1; }
bool program_view_look(int32_t* look) {
  if (!g_view || !g_view->mode) return false;
  *look = g_view->mode->look_;
  return true;
}
void* program_view_target() { return g_view && g_view->target ? g_target : nullptr; }
Mech* program_view_mech() { return g_view && g_view->target ? g_target_mech : nullptr; }
int32_t program_view_mode(bool* fixed) {
  *fixed = false;
  if (!g_view || !g_view->mode) return -1;
  if (auto* c = dynamic_cast<const CockpitCamera*>(g_view->mode)) *fixed = c->fixed != 0;
  return g_view->mode->id;
}
namespace {
// q p conj(q), as 0x005255d0 multiplies (w, x, y, z).
void conjugated(const float q[4], const float p[4], float out[4]) {
  const zmth::Quat a{q[0], q[1], q[2], q[3]}, b{p[0], p[1], p[2], p[3]};
  zmth::Quat c, ab, r;
  zmth::quat_conjugate(a, c);
  zmth::quat_mul(a, b, ab);
  zmth::quat_mul(ab, c, r);
  out[0] = r.w, out[1] = r.x, out[2] = r.y, out[3] = r.z;
}
// A row-vector matrix's rotation turned by q first: M(q') = M x M(d) for q' = d q (0x00525740 lays out the
// transpose, so M(a b) = M(b) M(a)).
void turn_rows(float m[9], const float d[4]) {
  float r[9], out[9];
  zmth::quat_matrix(d, r);
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) out[3 * i + j] = m[3 * i] * r[j] + m[3 * i + 1] * r[3 + j] + m[3 * i + 2] * r[6 + j];
  std::memcpy(m, out, sizeof out);
}
}  // namespace

// Ours (BT-50, docs/fixed-clock.md): the player's torso angles after the last two steps, for the aim preview.
struct AimSteps {
  const Mech* mech = nullptr;
  uint64_t step = 0;
  float yaw[2] = {}, pitch[2] = {};  // the step before, the last
};
AimSteps g_aim;

void program_aim_step() {
  const Mech* m = program_view_mech();
  if (!m || !m->torso) return void(g_aim.mech = nullptr);
  const uint64_t s = fclock::state().steps;
  const bool next = g_aim.mech == m && g_aim.step + 1 == s;
  g_aim.yaw[0] = next ? g_aim.yaw[1] : m->torso->yaw, g_aim.pitch[0] = next ? g_aim.pitch[1] : m->torso->pitch;
  g_aim.yaw[1] = m->torso->yaw, g_aim.pitch[1] = m->torso->pitch;
  g_aim.mech = m, g_aim.step = s;
}

// Ours (BT-50, docs/fixed-clock.md): in the cockpit with PRECISE MOUSE, the torso drawn at the last step's angles
// plus what the mouse has moved since (the next step's turn), not between the last two steps: its node and the
// camera turned from the blended angles to those, for this drawing only (fclock's blend puts both back).
Mech* g_pointer_previewed = nullptr;

// Ours (#766): the preview runs on Core Critical's fixed step and its interp
// blend; upstream's fixed clock (forced off in Core Critical) kept as the other
// source so its code still runs if that clock is ever on. -1: no blended draw.
float g_step_draw_alpha = -1.0f;
void program_aim_preview_blend(float alpha) { g_step_draw_alpha = alpha; }

namespace {
float preview_alpha() { return fclock::on() ? fclock::draw_alpha() : g_step_draw_alpha; }
bool preview_blended() { return fclock::on() ? fclock::blend_applied() : g_step_draw_alpha >= 0.0f; }
float* preview_hold(zcls::Node* n) { return fclock::on() ? fclock::blend_hold(n) : zcls::interp::hold(n); }
void preview_held(zcls::Node* n) {
  if (fclock::on()) fclock::blend_held(n);
  else zcls::interp::held(n);
}
}  // namespace

bool program_turn_drawn_torso(Mech& m, const float turn[4]) {
  zcls::Node* torso = zn(m.torso->node);
  if (!torso || torso->cls() != 5) return false;
  float* place = preview_hold(torso);
  if (!place) return false;
  float in_pose[4];
  conjugated(m.torso->rot, turn, in_pose);  // the node is rot x the turn x the rest (0x004659c0)
  turn_rows(place, in_pose);
  preview_held(torso);
  return true;
}

bool program_turn_drawn_camera(Mech& m, const float torso_turn[4], const float look_turn[4]) {
  zcls::Node* cam = zn(g_view->camera);
  if (!cam || cam->cls() != 1 || !cam->data) return false;
  if (static_cast<zcls::Camera*>(cam->data)->get<uint32_t>(0x10) & 2) return false;  // its own matrix
  float* place = preview_hold(cam);
  if (!place) return false;
  float torso_in_world[4], look_in_world[4];
  conjugated(m.orientation, torso_turn, torso_in_world);
  conjugated(m.orientation, look_turn, look_in_world);
  float at[3];  // the place swings round the torso's with it (the offset turned by the same rotation)
  if (zcls::node_world_position(zn(m.torso->node), at) == 0) {
    const zmth::Quat c{torso_in_world[0], torso_in_world[1], torso_in_world[2], torso_in_world[3]};
    const zmth::Vec3 off{place[0] - at[0], place[1] - at[1], place[2] - at[2]};
    zmth::Vec3 r;
    zmth::quat_rotate(c, off, r);
    place[0] = at[0] + r.x, place[1] = at[1] + r.y, place[2] = at[2] + r.z;
  }
  static const float kOnes[3] = {1.0f, 1.0f, 1.0f};
  zmth::Mat34 mat;
  zmth::push(&mat);
  zmth::load_identity();
  zmth::euler(place + 3, place, kOnes);
  zmth::Mat34 e = zmth::matrix_stack().matrix();
  zmth::pop();
  turn_rows(e.m, look_in_world);
  zmth::matrix_to_euler(e, place + 3);
  preview_held(cam);
  return true;
}

void program_aim_preview() {
  Mech* m = program_view_mech();
  const auto* pc = m ? dynamic_cast<const PlayerControls*>(m->controls) : nullptr;
  if (!pc) return;
  float px = 0.0f, py = 0.0f;
  if (pc->preview_pointer(&px, &py)) {  // view 2: the reticle where the pointer will be
    hud_preview_pointer(*m, px, py);
    g_pointer_previewed = m;
    const float* at = m->controls->look_position();
    if (at && (at[0] != px || at[1] != py)) ++fclock::state().previewed;
    return;
  }
  if (live_view_placed()) return;  // ours (#751): the motion is in the live view's torso and camera
  if (!m->torso || !m->torso->node || !g_view || !g_view->mode || g_view->mode->id != 1) return;
  const float alpha = preview_alpha();
  if (g_aim.mech != m || g_aim.step != fclock::state().steps || alpha < 0.0f || !preview_blended()) return;
  float dyaw = 0.0f, dpitch = 0.0f, y = 0.0f, p = 0.0f;
  if (!pc->preview_turn(&dyaw, &dpitch) || !m->torso->preview_angles(*m, dyaw, dpitch, &y, &p)) return;
  const float by = g_aim.yaw[0] + (g_aim.yaw[1] - g_aim.yaw[0]) * alpha;
  const float bp = g_aim.pitch[0] + (g_aim.pitch[1] - g_aim.pitch[0]) * alpha;
  if (y == by && p == bp) return;
  ++fclock::state().previewed;
  const auto angles = [](float yaw, float pitch) {  // as the torso's turn (0x00464e80's end)
    zmth::Quat a, b, c, n;
    zmth::quat_yaw(yaw, a);
    zmth::quat_pitch(pitch, b);
    zmth::quat_mul(a, b, c);
    zmth::quat_normalize(c, n);
    return n;
  };
  zmth::Quat back, dq;
  zmth::quat_conjugate(angles(by, bp), back);
  zmth::quat_mul(angles(y, p), back, dq);  // the turn from the drawn angles to the previewed
  const float d[4] = {dq.w, dq.x, dq.y, dq.z};
  program_turn_drawn_torso(*m, d);
  // The camera, at the torso looking along it (0x00421e40): the mech's orientation x the turn x the rest.
  const auto* cc = dynamic_cast<const CockpitCamera*>(g_view->mode);
  if (cc && !cc->fixed && cc->torso_look) program_turn_drawn_camera(*m, d, d);
}

void program_controls_view(int32_t v) {
  if (Mech* m = program_view_mech(); m && m->controls) m->controls->set_view(v);
}

void program_aim_preview_end() {
  if (Mech* m = g_pointer_previewed) {
    g_pointer_previewed = nullptr;
    if (m == program_view_mech()) hud_preview_end(*m);
  }
}

const uint8_t* program_view_camera_zones() {
  const zcls::Node* c = g_view ? zn(g_view->camera) : nullptr;
  if (!c || !c->data || c->cls() != 1) return nullptr;
  return static_cast<const zcls::Camera*>(c->data)->raw + 0x1e4;
}

bool program_view_positions(float camera[3], float torso[3]) {
  Mech* m = program_view_mech();
  if (!m || !m->torso) return false;
  zcls::node_world_position(zn(g_view->camera), camera);
  zcls::node_world_position(zn(m->torso->node), torso);
  return true;
}

namespace {
void sync() {
  if (g_p.sync) g_p.sync(g_p.ctx);
}
}  // namespace

void program_view_make(void* camera) {
  if (!g_wired) return;
  g_view = std::make_unique<PlayerView>(camera, nullptr, nullptr, g_p.hardware ? g_p.hardware(g_p.ctx) : 1);
  sync();
}

void program_view_free() {
  g_view.reset();
  g_target = nullptr, g_target_mech = nullptr, g_view_mech = nullptr;
}

// Mech3.exe 1.2 @ 0x0041ce30: the view onto the mech in its data's current
// camera, then the HUD's set-up for it (0x00430aa0, 0x0043bb80).
void program_view_attach(Mech& m) {
  if (!g_view) return;
  auto* list = m.pilot ? static_cast<CameraList*>(m.pilot->cameras) : nullptr;
  g_target = &m, g_target_mech = &m;
  g_view->attach(&m, list ? list->find(list->current) : nullptr);
  if (Hud* h = m.pilot ? pilot_hud(*m.pilot) : nullptr) h->setup(&m);
  sync();
}
void program_view_attach_vehicle(Vehicle& v, void* handle, CameraMode* mode) {
  if (!g_view) return;
  g_target = handle, g_target_mech = nullptr;
  g_view->attach(&v, mode);
  sync();
}
void program_view_detach() {
  if (!g_view) return;
  g_view->attach(nullptr, nullptr);
  g_target = nullptr, g_target_mech = nullptr;
  sync();
}
// The look keys and FREELOOK's: the view's mode vt+0x10 (0 left, 1 right,
// 2 ahead, 4 up, 5 down; 3 none).
void program_view_look(int32_t look) {
  if (!g_view || !g_view->mode) return;
  g_view->mode->set_look(look);
  sync();
}
// Ours (#289): after the replay placed the camera, its zone (what the world
// draws and runs effects in) and fog follow it, as each game frame's do.
bool program_view_follow_ground() { return g_view && g_view->follow_ground(); }
void* program_view_world() { return g_view ? zcls::camera_world(zn(g_view->camera)) : nullptr; }
bool program_view_ground_probe(float x, float y, float z, float* y_after, bool* under) {
  if (!g_view) return false;
  zcls::camera_set_position(zn(g_view->camera), x, y, z);
  const bool found = g_view->follow_ground();
  float p[3];
  zcls::node_world_position(zn(g_view->camera), p);
  if (const float* c = g_hooks.camera_position(g_view->camera)) p[1] = c[1];
  *y_after = p[1];
  *under = g_view->underwater != 0;
  return found;
}
bool program_view_find_water(float x0, float z0, float range, float out[4]) {
  Node3 w = g_view ? g_hooks.world_node() : nullptr;
  if (!w) return false;
  zcls::GroundHits hits{};
  for (float dz = -range; dz <= range; dz += 10.0f)
    for (float dx = -range; dx <= range; dx += 10.0f) {
      const float x = x0 + dx, z = z0 + dz;
      if (zcls::ground_point(zn(w), x, 2000.0f, z, &hits) != 0) continue;
      int32_t best = 0, in_water = 0;
      float surface = -200.0f;
      const float ground = ground_pick(hits, 2000.0f, 4000.0f, &best, 1, &in_water, &surface);  // water not ground, as the view
      if (surface > ground + 2.0f) {
        out[0] = x, out[1] = surface, out[2] = z, out[3] = ground;
        return true;
      }
    }
  return false;
}
int32_t program_view_look_state() { return g_view && g_view->mode ? g_view->mode->look_ : -1; }
int32_t program_view_camera_id() { return g_view && g_view->mode ? g_view->mode->id : -1; }
void program_view_set_camera(int32_t id) {
  if (!g_view) return;
  g_view->set_camera_mode(id);
  sync();
}
void* program_cameras(int32_t roster) { return make_cameras(roster); }
void program_cameras_free(void* list) { delete static_cast<CameraList*>(list); }

}  // namespace mech3
