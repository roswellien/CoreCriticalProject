#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include "gamez/znetwork/dedicated_rules.h"
#include "gamez/znetwork/wire_bytes.h"

// How mechs move and fight in a dedicated round (ours, development servers only).
// A pilot sends what its controls do in each simulation step, and the server
// answers with where the mechs are and what is left of them. A pilot never says
// where its mech is, whom it has hit or what it has left.
namespace znet {

// The game's own fixed step (mech3/fixed_step.h).
constexpr uint32_t kDedicatedStepsPerSecond = 30;
// Half a second. After so many steps without news the server stops a pilot's
// mech, and the pilot's own game stops its copy, so that both stay together.
constexpr int kDedicatedMaxStepsWithoutNews = 15;

// What brings a twisted torso and the legs into line again (Torso::centring).
enum class TorsoCentring : uint8_t { kNone = 0, kTorso = 1, kLegs = 2 };

// The most weapons that a mech can carry (WeaponManager::weapons).
constexpr size_t kDedicatedMaxWeapons = 16;
constexpr uint8_t kNoWeapon = 255;
// Farther out than any map. The same limit as for the original's craters.
constexpr float kDedicatedMaxCoordinate = 1.0e5f;

constexpr uint8_t kNoPlace = 255;
// Instead of a place: the server has taken the mech out, because its pilot has left or
// its place has a new pilot, who gets a mech of their own. Nobody's kill.
constexpr uint8_t kByServer = 254;

// How one pull of the trigger fires the selected group (WeaponManager::mode).
enum class FireMode : uint8_t { kChain = 0, kSingle = 1, kGroup = 2 };

// Looking to the side, a pilot can only fire the weapons of the arm on that side.
enum class ArmLimit : uint8_t { kNone = 0, kLeftOnly = 1, kRightOnly = 2 };

// What a pilot does with a single press of a key.
enum class PilotCommand : uint8_t {
  kAlphaStrike,
  kToggleAms,
  kJettisonAmmo,
  kTogglePower,
  kOverrideShutdown,
  kFlushCoolant,
  kToggleMasc,
  kGetUp,
};
constexpr size_t kPilotCommandCount = 8;

// One step of a pilot's controls: the values that MechControls hands to the
// mech. Whole numbers, so that the server and the client's own copy of the mech
// calculate with exactly the same values, and no NaN can be sent.
struct DedicatedControls {
  static constexpr int16_t kFull = 32767;           // 1.0 on the axes below
  static constexpr float kTorsoUnitsPerOne = 4096;  // the torso's go beyond 1.0 (a fast mouse)

  int16_t throttle = 0;  // the wanted one; the mech follows at its own rate
  int16_t turn = 0;
  int16_t jump = 0;  // never negative
  int16_t jets_sideways = 0;
  int16_t jets_forward = 0;
  int16_t twist = 0;
  int16_t pitch = 0;
  bool is_crouched = false;
  // The pilot's TORSO AUTO RETURN: twist and pitch are positions, not speeds.
  bool torso_is_absolute = false;
  TorsoCentring centring = TorsoCentring::kNone;

  bool is_trigger_down = false;
  // The point in the world under the pilot's reticle, if the weapons have one.
  bool has_aim = false;
  std::array<float, 3> aim = {};
  // The place whose mech is this pilot's target, or kNoPlace, and whether the missiles
  // are locked onto it.
  uint8_t target_place = kNoPlace;
  bool has_lock = false;
  FireMode fire_mode = FireMode::kChain;
  ArmLimit arm_limit = ArmLimit::kNone;
  // The weapons of the selected group, bit 0 for the mech's first weapon, and the
  // one of them that fires next. Not the group's number: pilots regroup their
  // weapons. No bit at all means that the server's selection stays as it is.
  uint16_t selected_weapons = 0;
  uint8_t current_weapon = kNoWeapon;
  // How often each PilotCommand was given since the step numbers began, modulo
  // 256. A count and not an event, so that a lost message loses no press and a
  // repeated one adds none.
  std::array<uint8_t, kPilotCommandCount> presses = {};

  static int16_t axis_from(float value) { return whole_from(value * kFull); }
  // The game's own jump input can be negative, which means the same as none.
  static int16_t jump_from(float value) { return std::max<int16_t>(0, axis_from(value)); }
  static float axis_to_float(int16_t value) { return static_cast<float>(value) / kFull; }
  static int16_t torso_from(float value) { return whole_from(value * kTorsoUnitsPerOne); }
  static float torso_to_float(int16_t value) {
    return static_cast<float>(value) / kTorsoUnitsPerOne;
  }

  bool operator==(const DedicatedControls& other) const {
    return throttle == other.throttle && turn == other.turn && jump == other.jump &&
           jets_sideways == other.jets_sideways && jets_forward == other.jets_forward &&
           twist == other.twist && pitch == other.pitch && is_crouched == other.is_crouched &&
           torso_is_absolute == other.torso_is_absolute && centring == other.centring &&
           is_trigger_down == other.is_trigger_down && has_aim == other.has_aim &&
           aim == other.aim && target_place == other.target_place && has_lock == other.has_lock &&
           fire_mode == other.fire_mode && arm_limit == other.arm_limit &&
           selected_weapons == other.selected_weapons && current_weapon == other.current_weapon &&
           presses == other.presses;
  }

 private:
  static int16_t whole_from(float value) {
    if (!std::isfinite(value)) return 0;
    const float limited = std::clamp(value, -static_cast<float>(kFull), static_cast<float>(kFull));
    return static_cast<int16_t>(std::lround(limited));
  }
};
constexpr size_t kDedicatedControlsBytes = 7 * 2 + 2 + 1 + 3 * 4 + 2 + 1 + kPilotCommandCount;

// The parts of a mech that have their own armour, and those with their own
// structure below it. The torso comes first, in the order of its sections.
constexpr size_t kTorsoArmourSections = 6;
constexpr size_t kTorsoStructureSections = 3;
constexpr size_t kLimbs = 5;  // head, left arm, right arm, left leg, right leg

// What is left of a mech, each as a part of 255. Rounded up, so that 0 always
// means that nothing is left.
struct DedicatedDamage {
  std::array<uint8_t, kTorsoArmourSections + kLimbs> armour = {};
  std::array<uint8_t, kTorsoStructureSections + kLimbs> structure = {};

  static uint8_t from_fraction(float fraction) {
    if (!(fraction > 0)) return 0;
    return static_cast<uint8_t>(std::ceil(std::clamp(fraction, 0.0f, 1.0f) * 255.0f));
  }
};

constexpr uint8_t kMechActions = 9;  // Mech::action_objects, without the empty first one

// One mech as the server has it after a step.
struct DedicatedMechState {
  uint32_t pilot_id = 0;
  // The step of the pilot's controls that this state includes; 0 while the
  // server has none and the mech stands. It can be a few steps ahead of what
  // the pilot has sent, if its messages are late.
  uint32_t controls_step = 0;
  std::array<float, 3> position = {};
  std::array<float, 3> velocity = {};
  // The part of the velocity that comes from slopes and walls (Mech::push, x and
  // z), not from walking. It lasts for a while, so the pilot's game needs it too.
  std::array<float, 2> push = {};
  // The mech's turn as the two parts of its quaternion that are ever set
  // (cos and sin of half the yaw), so nothing is lost by converting it.
  float facing_w = 1;
  float facing_y = 0;
  float torso_yaw = 0;
  float torso_pitch = 0;
  float throttle = 0;  // the present one, not the wanted one
  float turn = 0;
  uint8_t motion = 0;  // Mech::anim_state
  // The fall or the getting up that the mech is in the middle of, as the game
  // numbers them (Mech::action_objects); 0 for none.
  uint8_t action = 0;
  // How far the mech is through its two steps, 0 to 1. A limping mech moves in
  // surges, so without this two mechs in the same gait would still drift apart.
  float stride = 0;
  // In metres a second. Hits on the engine lower it for good, and MASC raises it.
  float top_speed = 0;
  bool is_crouched = false;

  DedicatedDamage damage;
  int8_t limping_leg = -1;  // 0 the left one, 1 the right one, -1 none
  bool is_powered_down = false;
  bool has_masc_on = false;
  bool has_ams_on = false;
  bool has_narc = false;  // a NARC beacon is stuck to it
  // The place whose mech destroyed this one, kByServer, or kNoPlace while it stands.
  uint8_t destroyed_by = kNoPlace;
  // How often the place's mech has come back, modulo 256. When it changes, this is a
  // new mech in a new place, and nothing before that says anything about it.
  uint8_t respawns = 0;

  bool has_aim = false;
  std::array<float, 3> aim = {};
  // The place whose mech this one's missiles are locked onto, or kNoPlace.
  uint8_t lock_place = kNoPlace;
  // Of each weapon, in the order of the mech's own list: whether it is lost, how
  // many shots it has fired in this round, modulo 256 (a missile salvo counts each
  // missile, a beam counts once), and whether its beam is on.
  uint16_t lost_weapons = 0;
  uint16_t firing_beams = 0;
  std::array<uint8_t, kDedicatedMaxWeapons> shots = {};
};
constexpr size_t kDedicatedMechStateBytes = 2 * 4 + 16 * 4 + 3 + 19 + 4 + 3 * 4 + 2 * 2 +
                                            kDedicatedMaxWeapons;

// What only the mech's own pilot may know.
struct DedicatedCockpitState {
  float heat = 0;  // Mech::heat, 0 to 2
  float coolant = 0;
  float masc_seconds = 0;
  int16_t ams_rounds = 0;
  // In the order of the mech's own list. -1 for beams, and above the last weapon.
  std::array<int16_t, kDedicatedMaxWeapons> ammo = {};
};
constexpr size_t kDedicatedCockpitStateBytes = 3 * 4 + 2 + 2 * kDedicatedMaxWeapons;

// A hole that a shot has made in the ground, in the server's order. Both pilots
// must have the same ones, because mechs walk through them.
struct DedicatedCrater {
  static constexpr float kMinRadius = 0.25f;  // the original's limits
  static constexpr float kMaxRadius = 64.0f;

  uint32_t material = 0;  // the ground's, by its index in the map
  std::array<float, 3> position = {};
  float radius = 0;

  // False also for NaN and infinity.
  bool is_valid() const {
    const auto is_in_the_world = [](float value) {
      return std::fabs(value) <= kDedicatedMaxCoordinate;
    };
    return std::all_of(position.begin(), position.end(), is_in_the_world) &&
           radius >= kMinRadius && radius <= kMaxRadius;
  }
};
constexpr size_t kDedicatedCraterBytes = 5 * 4;
// In one round. The ground stays as it is after that, on all sides alike.
constexpr size_t kDedicatedMaxCraters = 256;

struct DedicatedWorldState {
  uint32_t step = 0;  // of the server's world, from 1
  // A place without a pilot has the pilot id 0 and nothing else that means anything.
  std::array<DedicatedMechState, kDedicatedPlaces> mechs = {};
  // In a pilot's own game only that pilot's is filled in.
  std::array<DedicatedCockpitState, kDedicatedPlaces> cockpits = {};
  DedicatedScoreboard board;
};
constexpr size_t kMostDedicatedWorldStateBytes =
    4 + sizeof(DedicatedPlaceMask) +
    kDedicatedPlaces * (kDedicatedMechStateBytes + kDedicatedCockpitStateBytes) +
    kMostDedicatedScoreboardBytes;
// What a pilot is told of a round with so many pilots.
constexpr size_t dedicated_pilot_view_bytes(size_t pilots) {
  return 4 + sizeof(DedicatedPlaceMask) + pilots * kDedicatedMechStateBytes +
         kDedicatedCockpitStateBytes + pilots * kDedicatedScoreBytes + 1 + 4;
}

inline void write_controls(WireWriter* out, const DedicatedControls& controls) {
  for (int16_t value : {controls.throttle, controls.turn, controls.jump, controls.jets_sideways,
                        controls.jets_forward, controls.twist, controls.pitch}) {
    out->u16(static_cast<uint16_t>(value));
  }
  // Bits 0 to 4 as below, then two each for the centring, fire mode and arm limit.
  out->u16(static_cast<uint16_t>(
      (controls.is_crouched ? 1 : 0) | (controls.torso_is_absolute ? 2 : 0) |
      (controls.is_trigger_down ? 4 : 0) | (controls.has_aim ? 8 : 0) |
      (controls.has_lock ? 16 : 0) | static_cast<int>(controls.centring) << 5 |
      static_cast<int>(controls.fire_mode) << 7 | static_cast<int>(controls.arm_limit) << 9));
  out->u8(controls.target_place);
  for (float value : controls.aim) out->f32(value);
  out->u16(controls.selected_weapons);
  out->u8(controls.current_weapon);
  for (uint8_t count : controls.presses) out->u8(count);
}

// False if a value is outside its range; *out is then unusable.
inline bool read_controls(WireReader* in, DedicatedControls* out) {
  bool is_valid = true;
  for (int16_t* value : {&out->throttle, &out->turn, &out->jump, &out->jets_sideways,
                         &out->jets_forward, &out->twist, &out->pitch}) {
    *value = static_cast<int16_t>(in->u16());
    is_valid = is_valid && *value >= -DedicatedControls::kFull;
  }
  const uint16_t flags = in->u16();
  const uint8_t centring = flags >> 5 & 3;
  const uint8_t fire_mode = flags >> 7 & 3;
  const uint8_t arm_limit = flags >> 9 & 3;
  const bool has_unknown_flags = flags >> 11 != 0;
  out->is_crouched = (flags & 1) != 0;
  out->torso_is_absolute = (flags & 2) != 0;
  out->is_trigger_down = (flags & 4) != 0;
  out->has_aim = (flags & 8) != 0;
  out->has_lock = (flags & 16) != 0;
  out->target_place = in->u8();
  out->centring = static_cast<TorsoCentring>(centring);
  out->fire_mode = static_cast<FireMode>(fire_mode);
  out->arm_limit = static_cast<ArmLimit>(arm_limit);
  const bool is_known_target =
      out->target_place < kDedicatedPlaces || out->target_place == kNoPlace;
  is_valid = is_valid && !has_unknown_flags && is_known_target &&
             centring <= static_cast<uint8_t>(TorsoCentring::kLegs) &&
             fire_mode <= static_cast<uint8_t>(FireMode::kGroup) &&
             arm_limit <= static_cast<uint8_t>(ArmLimit::kRightOnly);
  for (float& value : out->aim) {
    value = in->f32();
    is_valid = is_valid && std::fabs(value) <= kDedicatedMaxCoordinate;  // false for NaN too
  }
  out->selected_weapons = in->u16();
  out->current_weapon = in->u8();
  for (uint8_t& count : out->presses) count = in->u8();
  return is_valid && !in->bad && out->jump >= 0;
}

inline void write_mech_state(WireWriter* out, const DedicatedMechState& mech) {
  out->u32(mech.pilot_id);
  out->u32(mech.controls_step);
  for (float value : mech.position) out->f32(value);
  for (float value : mech.velocity) out->f32(value);
  for (float value : mech.push) out->f32(value);
  for (float value : {mech.facing_w, mech.facing_y, mech.torso_yaw, mech.torso_pitch,
                      mech.throttle, mech.turn, mech.stride, mech.top_speed}) {
    out->f32(value);
  }
  out->u8(mech.motion);
  out->u8(mech.action);
  out->u8(static_cast<uint8_t>(
      (mech.is_crouched ? 1 : 0) | (mech.is_powered_down ? 2 : 0) | (mech.has_masc_on ? 4 : 0) |
      (mech.has_ams_on ? 8 : 0) | (mech.has_narc ? 16 : 0) | (mech.has_aim ? 32 : 0)));
  for (uint8_t value : mech.damage.armour) out->u8(value);
  for (uint8_t value : mech.damage.structure) out->u8(value);
  out->u8(static_cast<uint8_t>(mech.limping_leg));
  out->u8(mech.destroyed_by);
  out->u8(mech.respawns);
  out->u8(mech.lock_place);
  for (float value : mech.aim) out->f32(value);
  out->u16(mech.lost_weapons);
  out->u16(mech.firing_beams);
  for (uint8_t count : mech.shots) out->u8(count);
}

// False if the message is cut off or holds something that no mech can have.
inline bool read_mech_state(WireReader* in, DedicatedMechState* out) {
  bool is_valid = true;
  const auto read_number = [&](float* value) {
    *value = in->f32();
    is_valid = is_valid && std::isfinite(*value);
  };
  out->pilot_id = in->u32();
  out->controls_step = in->u32();
  for (float& value : out->position) read_number(&value);
  for (float& value : out->velocity) read_number(&value);
  for (float& value : out->push) read_number(&value);
  for (float* value : {&out->facing_w, &out->facing_y, &out->torso_yaw, &out->torso_pitch,
                       &out->throttle, &out->turn, &out->stride, &out->top_speed}) {
    read_number(value);
  }
  out->motion = in->u8();
  out->action = in->u8();
  const uint8_t flags = in->u8();
  out->is_crouched = (flags & 1) != 0;
  out->is_powered_down = (flags & 2) != 0;
  out->has_masc_on = (flags & 4) != 0;
  out->has_ams_on = (flags & 8) != 0;
  out->has_narc = (flags & 16) != 0;
  out->has_aim = (flags & 32) != 0;
  for (uint8_t& value : out->damage.armour) value = in->u8();
  for (uint8_t& value : out->damage.structure) value = in->u8();
  out->limping_leg = static_cast<int8_t>(in->u8());
  out->destroyed_by = in->u8();
  out->respawns = in->u8();
  out->lock_place = in->u8();
  for (float& value : out->aim) read_number(&value);
  out->lost_weapons = in->u16();
  out->firing_beams = in->u16();
  for (uint8_t& count : out->shots) count = in->u8();
  const bool is_known_leg = out->limping_leg >= -1 && out->limping_leg <= 1;
  const bool is_known_place = out->destroyed_by < kDedicatedPlaces ||
                              out->destroyed_by == kNoPlace || out->destroyed_by == kByServer;
  const bool is_known_lock = out->lock_place < kDedicatedPlaces || out->lock_place == kNoPlace;
  return is_valid && !in->bad && out->pilot_id != 0 && out->top_speed >= 0 &&
         out->stride >= 0 && out->stride <= 1 &&
         out->action <= kMechActions && flags < 64 && is_known_leg && is_known_place &&
         is_known_lock;
}

inline void write_cockpit_state(WireWriter* out, const DedicatedCockpitState& cockpit) {
  for (float value : {cockpit.heat, cockpit.coolant, cockpit.masc_seconds}) out->f32(value);
  out->u16(static_cast<uint16_t>(cockpit.ams_rounds));
  for (int16_t count : cockpit.ammo) out->u16(static_cast<uint16_t>(count));
}

inline bool read_cockpit_state(WireReader* in, DedicatedCockpitState* out) {
  bool is_valid = true;
  for (float* value : {&out->heat, &out->coolant, &out->masc_seconds}) {
    *value = in->f32();
    is_valid = is_valid && std::isfinite(*value);
  }
  out->ams_rounds = static_cast<int16_t>(in->u16());
  for (int16_t& count : out->ammo) count = static_cast<int16_t>(in->u16());
  return is_valid && !in->bad;
}

inline DedicatedPlaceMask places_with_pilots(const DedicatedWorldState& state) {
  DedicatedPlaceMask mask = 0;
  for (size_t place = 0; place < state.mechs.size(); ++place) {
    if (state.mechs[place].pilot_id != 0) mask |= static_cast<DedicatedPlaceMask>(1u << place);
  }
  return mask;
}

// The step, and the mechs of all places that have a pilot.
inline DedicatedPlaceMask write_mechs(WireWriter* out, const DedicatedWorldState& state) {
  const DedicatedPlaceMask places = places_with_pilots(state);
  out->u32(state.step);
  out->u16(places);
  for (const DedicatedMechState& mech : state.mechs) {
    if (mech.pilot_id != 0) write_mech_state(out, mech);
  }
  return places;
}

inline bool read_mechs(WireReader* in, DedicatedWorldState* out, DedicatedPlaceMask* places) {
  *out = {};
  out->step = in->u32();  // 0: the round has not begun
  *places = in->u16();
  bool is_valid = !in->bad;
  for (size_t place = 0; place < out->mechs.size() && is_valid; ++place) {
    if (has_place(*places, place)) is_valid = read_mech_state(in, &out->mechs[place]);
  }
  return is_valid;
}

// Everything, for the server itself.
inline void write_world_state(WireWriter* out, const DedicatedWorldState& state) {
  const DedicatedPlaceMask places = write_mechs(out, state);
  for (size_t place = 0; place < state.cockpits.size(); ++place) {
    if (has_place(places, place)) write_cockpit_state(out, state.cockpits[place]);
  }
  write_scoreboard(out, state.board, places);
}

inline bool read_world_state(WireReader* in, DedicatedWorldState* out) {
  DedicatedPlaceMask places = 0;
  bool is_valid = read_mechs(in, out, &places);
  for (size_t place = 0; place < out->cockpits.size() && is_valid; ++place) {
    if (has_place(places, place)) is_valid = read_cockpit_state(in, &out->cockpits[place]);
  }
  return is_valid && read_scoreboard(in, &out->board, places);
}

// The place of this pilot's mech, or kNoPlace.
inline uint8_t place_of_pilot(const DedicatedWorldState& state, uint32_t pilot_id) {
  if (pilot_id == 0) return kNoPlace;  // as the places without a pilot have it
  for (uint8_t place = 0; place < kDedicatedPlaces; ++place) {
    if (state.mechs[place].pilot_id == pilot_id) return place;
  }
  return kNoPlace;
}

// The part of the state that this pilot may see. False, and nothing written, if
// no mech is the pilot's.
inline bool write_pilot_view(WireWriter* out, const DedicatedWorldState& state,
                             uint32_t pilot_id) {
  const uint8_t own_place = place_of_pilot(state, pilot_id);
  if (own_place == kNoPlace) return false;
  const DedicatedPlaceMask places = write_mechs(out, state);
  write_cockpit_state(out, state.cockpits[own_place]);
  write_scoreboard(out, state.board, places);
  return true;
}

inline bool read_pilot_view(WireReader* in, uint32_t pilot_id, DedicatedWorldState* out) {
  DedicatedPlaceMask places = 0;
  const bool is_valid = read_mechs(in, out, &places) && out->step != 0;
  const uint8_t own_place = place_of_pilot(*out, pilot_id);
  return is_valid && own_place != kNoPlace &&
         read_cockpit_state(in, &out->cockpits[own_place]) &&
         read_scoreboard(in, &out->board, places);
}

inline void write_crater(WireWriter* out, const DedicatedCrater& crater) {
  out->u32(crater.material);
  for (float value : crater.position) out->f32(value);
  out->f32(crater.radius);
}

inline bool read_crater(WireReader* in, DedicatedCrater* out) {
  out->material = in->u32();
  for (float& value : out->position) value = in->f32();
  out->radius = in->f32();
  return !in->bad && out->is_valid();
}

}  // namespace znet
