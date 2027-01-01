#include "mech3/dedicated_drive.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "gamez/zdeclient/zdec_crater.h"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/znetwork/znet_dplay.h"
#include "gamez/znetwork/znet_session.h"
#include "mech3/condition_correction.h"
#include "mech3/dedicated_damage.h"
#include "mech3/dedicated_mech.h"
#include "mech3/dedicated_opponent.h"
#include "mech3/dedicated_score.h"
#include "mech3/dedicated_weapons.h"
#include "mech3/mech_collide.h"
#include "mech3/mech_data.h"
#include "mech3/mech_dead.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/message_panel.h"
#include "mech3/mission_launch.h"
#include "mech3/pose_correction.h"
#include "mech3/weapon.h"

namespace mech3 {

namespace {
// The free-for-all's side of this pilot; that of the others is in dedicated_opponent.cpp.
constexpr uint32_t kOwnTeam = 1;
constexpr int kDead = 10;  // Mech::anim_state
constexpr float kStepsPerSecond = static_cast<float>(znet::kDedicatedStepsPerSecond);
constexpr int kReportSteps = 60 * 30;  // a minute

struct Drive {
  bool is_running = false;
  bool has_world_state = false;
  bool has_new_world_state = false;
  znet::DedicatedWorldState world_state;
  PoseCorrection correction;
  ConditionCorrection condition_correction;
  bool has_condition = false;  // the server's first one is taken over as it is
  uint32_t step = 0;  // the number of the controls last sent, 0 without a round
  // The pilot's controls before they were rounded for the network. The game
  // eases them from step to step, and a rounded value could stop short.
  float unrounded_twist = 0;
  float unrounded_pitch = 0;
  // Settings that stay until the pilot changes them, kept while the mech rests or
  // is shut down.
  bool is_resting = false;
  float wanted_throttle = 0;
  bool wants_absolute_torso = false;
  // How often each PilotCommand was given since the steps' numbers began, and the
  // key presses since the last step.
  std::array<uint8_t, znet::kPilotCommandCount> presses = {};
  std::array<uint8_t, znet::kPilotCommandCount> new_presses = {};
  bool is_carrying_out_presses = false;
  // A fall begins here later than on the server, by this. The mech then lies here
  // for a shorter time, so that both get up at the same step.
  float seconds_to_lie_less = 0;
  std::vector<znet::DedicatedCrater> craters;
  bool has_respawn = false;  // the round's rule
  bool is_watching = false;  // from outside, after the own mech's end without a new one
  uint8_t own_respawns = 0;  // DedicatedMechState::respawns of the mech shown here
  // By their places. This pilot's own place stays empty here.
  std::array<DedicatedOpponent, znet::kDedicatedPlaces> opponents;
  bool has_told_replacement = false;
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

// Null if the place is empty, or its mech could not be made.
Mech* mech_of_place(uint8_t place) {
  if (place >= znet::kDedicatedPlaces) return nullptr;
  const bool is_own = g_drive.world_state.mechs[place].pilot_id == znet::local_id();
  if (is_own) return launched_mech();
  return g_drive.opponents[place].mech();
}

uint32_t pilot_of_place(uint8_t place) {
  return place < znet::kDedicatedPlaces ? g_drive.world_state.mechs[place].pilot_id : 0;
}

MechPose pose_of(Mech& mech) {
  MechPose pose;
  if (net_calls().position) net_calls().position(mech, pose.position.data());
  pose.yaw = yaw_of(mech.orientation[0], mech.orientation[2]);
  pose.torso = {mech.torso->yaw, mech.torso->pitch};
  pose.push = {mech.push.x, mech.push.z};
  pose.throttle = mech.controls->throttle;
  pose.turn = mech.controls->turn;
  pose.stride = dedicated_stride_of(mech);
  pose.gait = mech.anim_state;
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
  pose.stride = state.stride;
  pose.gait = state.motion;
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

// What is left of all armour and structure, as this client shows it.
int left_of(const Mech& mech) {
  znet::DedicatedMechState state;
  read_dedicated_damage(mech, &state);
  int sum = 0;
  for (uint8_t part : state.damage.armour) sum += part;
  for (uint8_t part : state.damage.structure) sum += part;
  return sum;
}

// All pilots' clients must say the same of each mech.
void report_damage() {
  std::printf("mw3: dedicated round: left of the mechs");
  for (size_t place = 0; place < znet::kDedicatedPlaces; ++place) {
    const Mech* mech = mech_of_place(static_cast<uint8_t>(place));
    if (mech == nullptr) continue;
    std::printf(" %u:%d", g_drive.world_state.mechs[place].pilot_id, left_of(*mech));
  }
  std::printf("\n");
  std::fflush(stdout);
}

void correct_mech(Mech& mech, const MechPose& change) {
  mech.push.x += change.push[0];
  mech.push.z += change.push[1];
  mech.controls->throttle += change.throttle;
  mech.controls->turn += change.turn;
  if (change.stride != 0) move_dedicated_stride(mech, change.stride);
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

MechCondition condition_of(const Mech& mech) {
  MechCondition condition;
  condition.cockpit = read_dedicated_cockpit(mech);
  condition.top_speed = mech.max_speed;
  condition.is_powered_down = mech.is_powered_down();
  condition.has_masc_on = mech.masc_time != 0.0f;
  condition.has_ams_on = mech.ams != nullptr && mech.ams->on;
  return condition;
}

MechCondition condition_of(const znet::DedicatedMechState& state,
                           const znet::DedicatedCockpitState& cockpit) {
  return {cockpit, state.top_speed, state.is_powered_down, state.has_masc_on, state.has_ams_on};
}

void set_condition(Mech& mech, const MechCondition& wanted) {
  constexpr float kMaxHeat = 2.0f;
  if (mech.is_powered_down() != wanted.is_powered_down) mech.power(wanted.is_powered_down ? 1 : 0);
  if ((mech.masc_time != 0.0f) != wanted.has_masc_on) mech.masc(wanted.has_masc_on);
  // MASC changes the top speed too, but it does not know of hits on the engine.
  if (mech.max_speed != wanted.top_speed) mech.set_max_speed(wanted.top_speed);
  if (mech.masc_time != 0.0f && wanted.cockpit.masc_seconds > 0) {
    mech.masc_time = wanted.cockpit.masc_seconds;
  }
  mech.heat = std::clamp(wanted.cockpit.heat, 0.0f, kMaxHeat);
  mech.coolant = std::max(wanted.cockpit.coolant, 0.0f);
  if (mech.ams != nullptr) {
    mech.ams->on = wanted.has_ams_on;
    mech.ams->rounds = std::max<int32_t>(wanted.cockpit.ams_rounds, 0);
  }
  const auto& weapons = *static_cast<const WeaponManager*>(mech.ammo);
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const Weapon& weapon = *weapons.weapons[slot];
    const int32_t amount = std::max<int32_t>(wanted.cockpit.ammo[slot], 0);
    const bool has_ammunition = !weapon.is_beam() && weapon.bin != nullptr;
    // Weapons can share a bin, but then all of them have the same number.
    if (has_ammunition && weapon.bin->amount != amount) weapon.bin->set_amount(amount);
  }
}

// The original's own line for it, with both pilots' names.
void show_kill(uint32_t victim, uint32_t killer) {
  struct {
    uint16_t type = 0x13;
    uint16_t size = 12;
    uint32_t victim = 0;
    uint32_t killer = 0;
  } message;
  static_assert(sizeof message == 12);
  message.victim = victim;
  message.killer = killer;
  net_kill_in(reinterpret_cast<const uint8_t*>(&message), sizeof message);
}

void follow_falls(Mech& mech, const znet::DedicatedMechState& server) {
  const bool is_down_here = is_on_the_ground(mech) || !mech.actions.empty();
  const DedicatedFall fall = dedicated_fall_of(server);
  if (fall != DedicatedFall::kNone && !is_down_here) {
    const bool has_fallen = make_dedicated_fall(mech, fall);
    // A server that has not heard from this pilot for a while says step 0.
    const bool is_known = server.controls_step != 0 && server.controls_step < g_drive.step;
    constexpr uint32_t kMostStepsLate = znet::kDedicatedStepsPerSecond;
    const uint32_t steps_late =
        is_known ? std::min(g_drive.step - server.controls_step, kMostStepsLate) : 0;
    g_drive.seconds_to_lie_less =
        has_fallen ? static_cast<float>(steps_late) / kStepsPerSecond : 0.0f;
  }
  const bool gets_up_there = server.action == 5 || server.action == 6;
  if (gets_up_there && is_on_the_ground(mech) && mech.actions.empty()) mech.get_up();
}

// What every new mech of this pilot needs, at the launch and after each respawn.
void hand_over_to_server(Mech& mech) {
  mech.set_team(kOwnTeam);
  mech.invincible = false;
  mech.is_hurt_by_server_only = true;
  static_cast<WeaponManager*>(mech.ammo)->set_unlimited(false);  // whatever the options say
}

// net_pilot_respawn(), but where and when the server says. The mech is made again in
// its own memory, so that every pointer to it stays valid.
void begin_new_life(Mech& mech, const znet::DedicatedMechState& server) {
  const NetCalls& calls = net_calls();
  dead_mechs().remove(&mech);
  end_effects_of_old_mech(mech);
  if (calls.pilot_set_mech) calls.pilot_set_mech(mech, mech.pilot->roster);
  // Not place(): the call above has put the mech into the world, and one that is in it
  // twice does not stay where it is put.
  mech.in_dedicated_round = true;
  mech.set_place(server.position.data(), yaw_of(server.facing_w, server.facing_y));
  if (calls.options_apply) calls.options_apply();  // the pilot's camera too
  hand_over_to_server(mech);                       // after the options, which it overrules
  if (mech.pilot->cockpit_explosion && mech.pilot->cockpit_model) {
    mech_data_hooks().anim_restart(mech.pilot->cockpit_explosion, mech.pilot->cockpit_model->node);
  }
  if (calls.sensor_range) calls.sensor_range(mech);
  if (calls.objectives_again) calls.objectives_again();
  if (calls.ff_respawn) calls.ff_respawn();

  // Nothing about the old mech holds for this one: neither where it was, nor the keys
  // that were pressed while it was a wreck.
  g_drive.correction.restart();
  g_drive.condition_correction.restart();
  g_drive.has_condition = false;
  g_drive.new_presses = {};
  g_drive.seconds_to_lie_less = 0;
  g_drive.own_respawns = server.respawns;
  std::printf("mw3: dedicated round: this pilot's mech has come back\n");
  std::fflush(stdout);
}

void take_own_state(Mech& mech, const znet::DedicatedMechState& server) {
  if (server.respawns != g_drive.own_respawns) begin_new_life(mech, server);
  const bool is_first = !g_drive.has_condition;
  Mech* killer = mech_of_place(server.destroyed_by);
  const bool is_kill = server.destroyed_by != znet::kByServer;
  const bool is_destroyed =
      take_dedicated_damage(mech, server, killer != nullptr ? killer : &mech);
  if (is_destroyed && !is_first && is_kill) {
    show_kill(server.pilot_id, pilot_of_place(server.destroyed_by));
  }
  g_drive.correction.compare(server.controls_step, pose_of(server));
  g_drive.has_condition = true;
  if (mech.anim_state == kDead) return;

  const uint8_t place = znet::place_of_pilot(g_drive.world_state, znet::local_id());
  const MechCondition wanted = condition_of(server, g_drive.world_state.cockpits[place]);
  const uint32_t step = server.controls_step;
  set_condition(mech, is_first ? wanted
                               : g_drive.condition_correction.correct(step, wanted,
                                                                      condition_of(mech)));
  follow_falls(mech, server);
}

void show_opponents() {
  const znet::DedicatedMechState* own = own_state();
  if (own == nullptr) return;
  // The shot of the newest step meets the mech as it will be when the server has
  // done that step.
  const bool is_known = own->controls_step != 0 && own->controls_step < g_drive.step;
  const uint32_t steps_ahead = is_known ? g_drive.step - own->controls_step : 0;
  const float seconds_ahead = static_cast<float>(steps_ahead) / kStepsPerSecond;
  // First those that are gone, so that nobody below still means one of them.
  for (size_t place = 0; place < znet::kDedicatedPlaces; ++place) {
    const uint32_t pilot_id = g_drive.world_state.mechs[place].pilot_id;
    DedicatedOpponent& opponent = g_drive.opponents[place];
    const bool is_opponent = pilot_id != 0 && pilot_id != own->pilot_id;
    opponent.set_pilot(is_opponent ? pilot_id : 0);
    if (!is_opponent) opponent.remove();
  }
  for (size_t place = 0; place < znet::kDedicatedPlaces; ++place) {
    const znet::DedicatedMechState& state = g_drive.world_state.mechs[place];
    DedicatedOpponent& opponent = g_drive.opponents[place];
    if (opponent.pilot_id() == 0) continue;
    const bool is_destroyed =
        opponent.show(state, g_drive.world_state.step, seconds_ahead,
                      pilot_of_place(state.lock_place), mech_of_place(state.destroyed_by));
    const bool is_kill = is_destroyed && state.destroyed_by != znet::kByServer;
    if (is_kill) show_kill(state.pilot_id, pilot_of_place(state.destroyed_by));
  }
}

bool is_same_crater(const znet::DedicatedCrater& a, const znet::DedicatedCrater& b) {
  return a.material == b.material && a.position == b.position && a.radius == b.radius;
}

// Asked before each crater; 0 forbids it. A shot lands here not quite where it does
// on the server, so only the server's craters are made. Their radius is negative
// (net_crater_in), which is how the original tells them apart too.
int may_make_crater(const zwep::CraterOrder* order) {
  if (order->radius > 0) return 0;
  const_cast<zwep::CraterOrder*>(order)->radius = -order->radius;
  return 1;
}

void make_new_craters() {
  znet::DedicatedCrater crater;
  while (znet::receive_dedicated_crater(&crater)) {
    // After a lost connection they all come again.
    const auto is_known = [&](const znet::DedicatedCrater& made) {
      return is_same_crater(made, crater);
    };
    const auto& made = g_drive.craters;
    if (std::any_of(made.begin(), made.end(), is_known)) continue;
    g_drive.craters.push_back(crater);

    constexpr uint32_t kFromServer = 0x80;
    struct {
      uint16_t type = 0x19;
      uint16_t size = 0x1c;
      uint32_t flags = kFromServer;
      uint32_t material = 0;
      float position[3] = {};
      float radius = 0;
    } message;
    static_assert(sizeof message == 0x1c);
    message.material = crater.material;
    std::memcpy(message.position, crater.position.data(), sizeof message.position);
    message.radius = crater.radius;
    net_crater_in(reinterpret_cast<const uint8_t*>(&message), sizeof message);
  }
}

// The original asks this again and again, some seconds after the player's end. In
// its games without respawn the player then watches from outside. With it, the
// server says when the mech comes back, and until then the wreck stays faded out.
bool wait_for_server(Mech& mech) {
  if (g_drive.has_respawn) {
    dead_fade(mech, true);
    return false;
  }
  constexpr int32_t kWatchingCamera = 4;
  if (!g_drive.is_watching && net_calls().view_camera) net_calls().view_camera(kWatchingCamera);
  g_drive.is_watching = true;
  return false;
}

// One press of each key in a step, as on the server.
std::array<bool, znet::kPilotCommandCount> count_presses() {
  std::array<bool, znet::kPilotCommandCount> is_pressed = {};
  for (size_t i = 0; i < is_pressed.size(); ++i) {
    is_pressed[i] = g_drive.new_presses[i] > 0;
    if (!is_pressed[i]) continue;
    --g_drive.new_presses[i];
    ++g_drive.presses[i];
  }
  return is_pressed;
}

void carry_out_presses(Mech& mech, const std::array<bool, znet::kPilotCommandCount>& is_pressed) {
  g_drive.is_carrying_out_presses = true;
  for (size_t i = 0; i < is_pressed.size(); ++i) {
    if (is_pressed[i]) mech.command(command_number(static_cast<znet::PilotCommand>(i)));
  }
  g_drive.is_carrying_out_presses = false;
}

// A new connection numbers the steps from 1 again, and forgets the presses.
void note_step(uint32_t step) {
  if (step != g_drive.step + 1) {
    g_drive.correction.restart();
    g_drive.condition_correction.restart();
  }
  if (step == 0) {
    g_drive.presses = {};
    g_drive.new_presses = {};
  }
  g_drive.step = step;
}

// A destroyed mech has no controls any more. The steps go on, because the server's
// answers to them tell how long the messages take.
void follow_wreck(Mech& mech) {
  g_drive.new_presses = {};
  correct_mech(mech, g_drive.correction.take_change());
  // Standing upright, because the next mech starts with the last controls that were sent.
  znet::DedicatedControls at_rest;
  at_rest.presses = g_drive.presses;
  note_step(znet::send_dedicated_controls(at_rest));
  if (g_drive.step != 0) g_drive.correction.remember(g_drive.step, pose_of(mech));
}
// The lobby has checked this pilot's mech by the same rules, so this is rare.
void tell_replacement() {
  if (g_drive.has_told_replacement || message_panel() == nullptr) return;
  const auto mech = znet::dedicated_mech_of(znet::local_id());
  if (!mech.has_value()) return;
  g_drive.has_told_replacement = true;
  constexpr float kSeconds = 10.0f;
  if (!mech->is_own_choice) {
    message_panel_add_for(kSeconds, "%s", "The server does not allow your mech. You have another.");
  }
}
}  // namespace

void dedicated_drive_receive() {
  if (znet::receive_dedicated_world_state(&g_drive.world_state)) {
    g_drive.has_world_state = true;
    g_drive.has_new_world_state = true;
  }
  if (!g_drive.is_running) return;
  make_new_craters();
  Mech* mech = launched_mech();
  if (!g_drive.has_new_world_state || mech == nullptr) return;
  g_drive.has_new_world_state = false;
  if (const znet::DedicatedMechState* own = own_state()) take_own_state(*mech, *own);
  show_opponents();
  show_dedicated_score(g_drive.world_state);
  tell_replacement();
}

bool dedicated_drive_can_launch() {
  const bool is_active = znet::dedicated_round_status().phase == znet::DedicatedRoundPhase::kActive;
  return is_active && !g_drive.is_running && own_state() != nullptr &&
         znet::dedicated_mech_of(znet::local_id()).has_value();
}

void dedicated_drive_prepare_launch() {
  const znet::DedicatedMechState* own = own_state();
  const auto mech = znet::dedicated_mech_of(znet::local_id());
  if (own == nullptr || !mech.has_value()) return;
  DedicatedSpawn spawn;
  spawn.mech = mech->loadout;
  std::memcpy(spawn.position, own->position.data(), sizeof spawn.position);
  spawn.yaw = yaw_of(own->facing_w, own->facing_y);
  set_dedicated_spawn(spawn);
}

void dedicated_drive_begin() {
  clear_dedicated_spawn();
  Mech* mech = launched_mech();
  if (mech == nullptr) return;
  hand_over_to_server(*mech);
  const znet::DedicatedMechState* own = own_state();
  g_drive.own_respawns = own != nullptr ? own->respawns : 0;
  // Kept here, because the network forgets it while the connection is lost.
  g_drive.has_respawn = znet::dedicated_round_status().load.rules.has_respawn;
  zdec::craters().veto = may_make_crater;
  dead_calls().respawn = wait_for_server;
  world().is_enemy_shot = is_shot_of_another;
  g_drive.is_running = true;
  g_drive.has_new_world_state = true;  // the one of the launch has the other mechs too
}

bool dedicated_drive_is_running() { return g_drive.is_running; }
bool dedicated_drive_is_resting() { return g_drive.is_running && g_drive.is_resting; }

void dedicated_drive_end() {
  clear_dedicated_spawn();
  if (g_drive.is_running) {
    report_corrections();
    report_damage();
    zdec::craters().veto = nullptr;
    dead_calls().respawn = nullptr;
    world().is_enemy_shot = nullptr;
  }
  forget_dedicated_score();
  for (DedicatedOpponent& opponent : g_drive.opponents) opponent.remove();
  g_drive = Drive{};
}

void dedicated_drive_before_step(MechControls& controls) {
  Mech& mech = *controls.owner;
  if (!g_drive.is_running || &mech != launched_mech()) return;
  correct_mech(mech, g_drive.correction.take_change());

  g_drive.unrounded_twist = controls.twist;
  g_drive.unrounded_pitch = controls.pitch;
  znet::DedicatedControls wanted = read_controls_of(mech);
  DedicatedOpponentMechs opponents = {};
  for (size_t place = 0; place < opponents.size(); ++place) {
    opponents[place] = g_drive.opponents[place].mech();
  }
  read_dedicated_weapon_controls(mech, opponents, &wanted);
  const auto is_pressed = count_presses();
  wanted.presses = g_drive.presses;
  const uint32_t step = znet::send_dedicated_controls(wanted);
  // Without a connection the server's mech stops, long before the loss is sure.
  // The pilot's own must not walk on meanwhile, only to be put back later.
  g_drive.is_resting = step == 0 || !znet::is_following_dedicated_controls();
  g_drive.wanted_throttle = controls.throttle_target;
  g_drive.wants_absolute_torso = mech.torso->absolute;
  if (g_drive.is_resting) wanted = controls_at_rest(mech);
  note_step(step);
  const bool is_off = mech.is_powered_down();
  apply_dedicated_controls(mech, is_off ? controls_at_rest(mech) : wanted);
  apply_dedicated_weapon_controls(mech, wanted);
  if (step != 0) carry_out_presses(mech, is_pressed);
}

void dedicated_drive_after_step(Mech& mech) {
  if (!g_drive.is_running || &mech != launched_mech()) return;
  if (mech.anim_state == kDead) return follow_wreck(mech);
  mech.controls->twist = g_drive.unrounded_twist;
  mech.controls->pitch = g_drive.unrounded_pitch;
  mech.torso->absolute = g_drive.wants_absolute_torso;
  if (g_drive.is_resting) {
    // After a short silence the mech goes on by itself. After a lost connection
    // it does not walk off before the pilot is back at the controls.
    const bool is_connected = g_drive.step != 0;
    if (is_connected) mech.controls->throttle_target = g_drive.wanted_throttle;
  }
  if (g_drive.seconds_to_lie_less > 0 && is_on_the_ground(mech) && mech.actions.empty()) {
    mech.lie_time -= g_drive.seconds_to_lie_less;
    g_drive.seconds_to_lie_less = 0;
  }
  if (g_drive.step != 0) {
    g_drive.correction.remember(g_drive.step, pose_of(mech));
    g_drive.condition_correction.remember(g_drive.step, condition_of(mech));
  }
  if (++g_drive.steps_since_report == kReportSteps) report_corrections();
}

bool dedicated_drive_holds_back(int32_t command) {
  if (!g_drive.is_running || g_drive.is_carrying_out_presses) return false;
  for (size_t i = 0; i < znet::kPilotCommandCount; ++i) {
    if (command != command_number(static_cast<znet::PilotCommand>(i))) continue;
    constexpr uint8_t kMostAtOnce = 8;  // no pilot presses faster than the steps for long
    if (g_drive.new_presses[i] < kMostAtOnce) ++g_drive.new_presses[i];
    return true;
  }
  return false;
}

}  // namespace mech3
