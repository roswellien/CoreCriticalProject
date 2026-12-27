#include "mech3/dedicated_drive.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "gamez/zmath/zmth_vector.h"
#include "gamez/znetwork/znet_dplay.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_collide.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/mech_reader.h"
#include "mech3/mech_skin.h"
#include "mech3/mission_launch.h"
#include "mech3/pose_correction.h"

namespace mech3 {

namespace {
// The free-for-all's sides: each pilot is the other's enemy.
constexpr uint32_t kOwnTeam = 1;
constexpr uint32_t kOtherTeam = 2;
constexpr int kReportSteps = 60 * 30;  // a minute

struct Drive {
  bool is_running = false;
  bool has_world_state = false;
  bool has_new_world_state = false;
  znet::DedicatedWorldState world_state;
  PoseCorrection correction;
  uint32_t step = 0;  // the number of the controls last sent, 0 without a round
  // The pilot's controls before they were rounded for the network. The game
  // eases them from step to step, and a rounded value could stop short.
  float unrounded_twist = 0;
  float unrounded_pitch = 0;
  // Settings that stay until the pilot changes them, kept while the mech rests.
  bool is_resting = false;
  float wanted_throttle = 0;
  bool wants_absolute_torso = false;
  NetMech* other = nullptr;
  int steps_since_report = 0;
};
Drive g_drive;

float yaw_of(float facing_w, float facing_y) { return 2.0f * std::atan2(facing_y, facing_w); }

const znet::DedicatedMechState* own_state() {
  if (!g_drive.has_world_state) return nullptr;
  for (const znet::DedicatedMechState& state : g_drive.world_state.mechs) {
    if (state.pilot_id == znet::local_id()) return &state;
  }
  return nullptr;
}

const znet::DedicatedMechState* other_state() {
  if (own_state() == nullptr) return nullptr;
  for (const znet::DedicatedMechState& state : g_drive.world_state.mechs) {
    if (state.pilot_id != znet::local_id()) return &state;
  }
  return nullptr;
}

MechPose pose_of(Mech& mech) {
  MechPose pose;
  if (net_calls().position) net_calls().position(mech, pose.position.data());
  pose.yaw = yaw_of(mech.orientation[0], mech.orientation[2]);
  pose.torso = {mech.torso->yaw, mech.torso->pitch};
  pose.push = {mech.push.x, mech.push.z};
  pose.throttle = mech.controls->throttle;
  pose.turn = mech.controls->turn;
  return pose;
}

MechPose pose_of(const znet::DedicatedMechState& state) {
  MechPose pose;
  pose.position = state.position;
  pose.yaw = yaw_of(state.facing_w, state.facing_y);
  pose.torso = {state.torso_yaw, state.torso_pitch};
  pose.push = state.push;
  pose.throttle = state.throttle;
  pose.turn = state.turn;
  return pose;
}

void report_corrections() {
  const PoseCorrection::Totals& totals = g_drive.correction.totals();
  std::printf(
      "mw3: dedicated round: %d s, %d answers, %d more than 5 cm off, largest %.3f m, "
      "%d jumps, corrected by %.2f m in all\n",
      g_drive.steps_since_report / 30, totals.compared, totals.noticeable, totals.largest,
      totals.jumps, totals.moved);
  std::fflush(stdout);
  g_drive.correction.clear_totals();
  g_drive.steps_since_report = 0;
}

void correct_mech(Mech& mech, const MechPose& change) {
  mech.push.x += change.push[0];
  mech.push.z += change.push[1];
  mech.controls->throttle += change.throttle;
  mech.controls->turn += change.turn;
  if (change.torso != std::array<float, 2>{}) {
    mech.torso->yaw += change.torso[0];
    mech.torso->pitch += change.torso[1];
    mech.torso->refresh_turn();
  }

  const bool has_moved = change.position != std::array<float, 3>{} || change.yaw != 0;
  if (!has_moved) return;
  const MechPose now = pose_of(mech);
  const Vec3 position{now.position[0] + change.position[0], now.position[1] + change.position[1],
                      now.position[2] + change.position[2]};
  if (collide_calls().set_position) collide_calls().set_position(mech, &position);

  zmth::Quat turn;
  zmth::quat_yaw(now.yaw + change.yaw, turn);
  mech.orientation[0] = turn.w, mech.orientation[1] = turn.x;
  mech.orientation[2] = turn.y, mech.orientation[3] = turn.z;
  // Mech::update leans the shown mech into its turns, and so must this.
  zmth::Quat shown = turn;
  if (mech.lean != 0) {
    zmth::Quat roll;
    zmth::quat_roll(mech.lean, roll);
    zmth::quat_mul(shown, roll, shown);
  }
  const float shown_parts[4] = {shown.w, shown.x, shown.y, shown.z};
  zmth::quat_matrix(shown_parts, mech.transform);
  mech.entity_moved();
  // The collision looks at the way since the last step, and this was no walk.
  mech.collider.place(mech.transform);
}

znet::DedicatedControls read_controls_of(const Mech& mech) {
  using Controls = znet::DedicatedControls;
  const MechControls& controls = *mech.controls;
  Controls read;
  read.throttle = Controls::axis_from(controls.throttle_target);
  read.turn = Controls::axis_from(controls.turn_target);
  read.jump = Controls::jump_from(controls.jump_target);
  read.jets_sideways = Controls::axis_from(controls.jj_strafe);
  read.jets_forward = Controls::axis_from(controls.jj_forward);
  read.twist = Controls::torso_from(controls.twist);
  read.pitch = Controls::torso_from(controls.pitch);
  read.is_crouched = mech.crouched;
  read.torso_is_absolute = mech.torso->absolute;
  read.centring = static_cast<znet::TorsoCentring>(mech.torso->centring);
  return read;
}

// What the server does with a pilot's mech when it hears nothing from the pilot.
znet::DedicatedControls controls_at_rest(const Mech& mech) {
  znet::DedicatedControls at_rest;
  at_rest.is_crouched = mech.crouched;
  return at_rest;
}

NetMech* make_other_mech(uint32_t pilot_id) {
  MechData* data = mech_build_hooks().mech_data(kDedicatedMechRoster, 1);
  if (data == nullptr) return nullptr;
  auto* controls = new NetControls();
  controls->init();
  const char* name = znet::player_name(pilot_id);
  NetMech* mech = net_mech_new(pilot_id, data, controls, mech_data_config(*data, 0),
                               name != nullptr ? name : "Pilot");
  mech->set_team(kOtherTeam);
  mech->invincible = true;  // as on the server
  const MechDfn* definition = mech_dfn(kDedicatedMechRoster);
  if (definition != nullptr && definition->skins != nullptr) {
    mech_set_skin(*mech, definition->skins->resolve_selection({}));
  }
  if (net_calls().sensor_range) net_calls().sensor_range(*mech);
  return mech;
}

int16_t network_velocity(float metres_per_second) {
  constexpr float kUnitsPerMetre = 127.0f;
  constexpr float kLargest = 32767.0f;
  return static_cast<int16_t>(
      std::fmax(-kLargest, std::fmin(kLargest, metres_per_second * kUnitsPerMetre)));
}

int8_t network_axis(float value) {
  return static_cast<int8_t>(std::fmax(-1.0f, std::fmin(1.0f, value)) * 127.0f);
}

// The server's state as the message that the original game would have sent for
// this mech (net_state_message), so that its own network mech can show it.
void show_other_mech(NetMech& mech, const znet::DedicatedMechState& state, bool is_first) {
  NetStateIn message;
  message.type = 0xf;
  message.size = sizeof message;
  std::memcpy(message.pos, state.position.data(), sizeof message.pos);
  for (size_t i = 0; i < 3; ++i) message.vel[i] = network_velocity(state.velocity[i]);
  message.heading = yaw_of(state.facing_w, state.facing_y) * 0.5f;
  message.torso[0] = state.torso_pitch;
  message.torso[1] = state.torso_yaw;
  message.throttle = network_axis(state.throttle);
  message.turn = network_axis(state.turn);

  // It aims where its torso points.
  float torso[4];
  zmth::quat_two_angles(state.torso_yaw, state.torso_pitch, torso);
  const zmth::Quat facing{state.facing_w, 0, state.facing_y, 0};
  zmth::Quat aim;
  zmth::quat_mul(facing, {torso[0], torso[1], torso[2], torso[3]}, aim);
  zmth::Vec3 direction;
  zmth::quat_rotate(aim, {0, 0, -1}, direction);
  const float ahead[3] = {0, 0, -1};
  float aim_turn[4];
  float aim_angles[3];
  zmth::quat_between(ahead, &direction.x, aim_turn);
  zmth::quat_log(aim_turn, aim_angles);
  message.aim[0] = aim_angles[0];
  message.aim[1] = aim_angles[1];
  constexpr float kAimDistance = 500.0f;
  message.range = kAimDistance;

  constexpr uint32_t kGoThereAtOnce = 1u << 0;
  constexpr int kMotionShift = 2;
  constexpr uint32_t kCrouched = 1u << 31;
  message.flags = (state.motion & 0x1fu) << kMotionShift;
  if (is_first) message.flags |= kGoThereAtOnce;
  if (state.is_crouched) message.flags |= kCrouched;

  net_state_apply(mech, reinterpret_cast<const uint8_t*>(&message), sizeof message);
  if (is_first) net_reckon(mech, 0);
}

void update_other_mech() {
  const znet::DedicatedMechState* state = other_state();
  if (state == nullptr) return;
  const bool is_first = g_drive.other == nullptr;
  if (is_first) g_drive.other = make_other_mech(state->pilot_id);
  if (g_drive.other == nullptr) return;
  g_drive.other->owner = state->pilot_id;  // a new pilot can take over the place
  show_other_mech(*g_drive.other, *state, is_first);
}
}  // namespace

void dedicated_drive_receive() {
  if (znet::receive_dedicated_world_state(&g_drive.world_state)) {
    g_drive.has_world_state = true;
    g_drive.has_new_world_state = true;
  }
  if (!g_drive.is_running || !g_drive.has_new_world_state) return;
  g_drive.has_new_world_state = false;
  if (const znet::DedicatedMechState* own = own_state()) {
    g_drive.correction.compare(own->controls_step, pose_of(*own));
  }
  update_other_mech();
}

bool dedicated_drive_can_launch() {
  const bool is_active = znet::dedicated_round_status().phase == znet::DedicatedRoundPhase::kActive;
  return is_active && !g_drive.is_running && own_state() != nullptr;
}

void dedicated_drive_prepare_launch() {
  const znet::DedicatedMechState* own = own_state();
  if (own == nullptr) return;
  DedicatedSpawn spawn;
  spawn.roster = kDedicatedMechRoster;
  std::memcpy(spawn.position, own->position.data(), sizeof spawn.position);
  spawn.yaw = yaw_of(own->facing_w, own->facing_y);
  set_dedicated_spawn(spawn);
}

void dedicated_drive_begin() {
  clear_dedicated_spawn();
  Mech* mech = launched_mech();
  if (mech == nullptr) return;
  mech->set_team(kOwnTeam);
  g_drive.is_running = true;
  g_drive.has_new_world_state = true;  // the one of the launch has the other mech too
}

bool dedicated_drive_is_running() { return g_drive.is_running; }

void dedicated_drive_end() {
  clear_dedicated_spawn();
  if (g_drive.is_running) report_corrections();
  if (NetMech* other = g_drive.other) {
    if (net_calls().forget) net_calls().forget(*other);
    if (net_calls().free)
      net_calls().free(other);
    else
      net_mech_delete(other);
  }
  g_drive = Drive{};
}

void dedicated_drive_before_step(MechControls& controls) {
  Mech& mech = *controls.owner;
  if (!g_drive.is_running || &mech != launched_mech()) return;
  correct_mech(mech, g_drive.correction.take_change());

  controls.fire = 0;
  g_drive.unrounded_twist = controls.twist;
  g_drive.unrounded_pitch = controls.pitch;
  znet::DedicatedControls wanted = read_controls_of(mech);
  const uint32_t step = znet::send_dedicated_controls(wanted);
  // Without a connection the server's mech stops, long before the loss is sure.
  // The pilot's own must not walk on meanwhile, only to be put back later.
  g_drive.is_resting = step == 0 || !znet::is_following_dedicated_controls();
  g_drive.wanted_throttle = controls.throttle_target;
  g_drive.wants_absolute_torso = mech.torso->absolute;
  if (g_drive.is_resting) wanted = controls_at_rest(mech);
  // A new connection numbers the steps from 1 again.
  if (step != g_drive.step + 1) g_drive.correction.restart();
  g_drive.step = step;
  apply_dedicated_controls(mech, wanted);
}

void dedicated_drive_after_step(Mech& mech) {
  if (!g_drive.is_running || &mech != launched_mech()) return;
  mech.controls->twist = g_drive.unrounded_twist;
  mech.controls->pitch = g_drive.unrounded_pitch;
  if (g_drive.is_resting) {
    mech.torso->absolute = g_drive.wants_absolute_torso;
    // After a short silence the mech goes on by itself. After a lost connection
    // it does not walk off before the pilot is back at the controls.
    const bool is_connected = g_drive.step != 0;
    if (is_connected) mech.controls->throttle_target = g_drive.wanted_throttle;
  }
  if (g_drive.step != 0) g_drive.correction.remember(g_drive.step, pose_of(mech));
  if (++g_drive.steps_since_report == kReportSteps) report_corrections();
}

bool dedicated_drive_refuses(int32_t command) {
  if (!g_drive.is_running) return false;
  switch (command) {
    case 0x39:  // alpha strike
    case 0x3a:  // the anti-missile system
    case 0x3b:  // jettison the ammunition
    case 0x3f:  // power down or up
    case 0x40:  // override a heat shutdown
    case 0x41:  // flush coolant
    case 0x6e:  // MASC
      return true;
    default:
      return false;
  }
}

}  // namespace mech3
