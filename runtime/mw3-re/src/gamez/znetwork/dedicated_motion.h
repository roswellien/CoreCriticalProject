#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include "gamez/znetwork/wire_bytes.h"

// How mechs move in a dedicated round (ours, development servers only). A pilot
// sends what its controls do in each simulation step, and the server answers
// with where the mechs are. A pilot never says where its mech is.
namespace znet {

constexpr size_t kDedicatedPlaces = 2;
// The game's own fixed step (mech3/fixed_step.h).
constexpr uint32_t kDedicatedStepsPerSecond = 30;
// Half a second. After so many steps without news the server stops a pilot's
// mech, and the pilot's own game stops its copy, so that both stay together.
constexpr int kDedicatedMaxStepsWithoutNews = 15;

// What brings a twisted torso and the legs into line again (Torso::centring).
enum class TorsoCentring : uint8_t { kNone = 0, kTorso = 1, kLegs = 2 };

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
           torso_is_absolute == other.torso_is_absolute && centring == other.centring;
  }

 private:
  static int16_t whole_from(float value) {
    if (!std::isfinite(value)) return 0;
    const float limited = std::clamp(value, -static_cast<float>(kFull), static_cast<float>(kFull));
    return static_cast<int16_t>(std::lround(limited));
  }
};
constexpr size_t kDedicatedControlsBytes = 7 * 2 + 1;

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
  bool is_crouched = false;
};
constexpr size_t kDedicatedMechStateBytes = 2 * 4 + 14 * 4 + 2;

struct DedicatedWorldState {
  uint32_t step = 0;  // of the server's world, from 1
  std::array<DedicatedMechState, kDedicatedPlaces> mechs = {};
};
constexpr size_t kDedicatedWorldStateBytes = 4 + kDedicatedPlaces * kDedicatedMechStateBytes;

inline void write_controls(WireWriter* out, const DedicatedControls& controls) {
  for (int16_t value : {controls.throttle, controls.turn, controls.jump, controls.jets_sideways,
                        controls.jets_forward, controls.twist, controls.pitch}) {
    out->u16(static_cast<uint16_t>(value));
  }
  // Bit 0 crouched, bit 1 absolute torso, bits 2 and 3 the centring.
  out->u8(static_cast<uint8_t>((controls.is_crouched ? 1 : 0) |
                               (controls.torso_is_absolute ? 2 : 0) |
                               static_cast<int>(controls.centring) << 2));
}

// False if a value is outside its range; *out is then unusable.
inline bool read_controls(WireReader* in, DedicatedControls* out) {
  bool is_valid = true;
  for (int16_t* value : {&out->throttle, &out->turn, &out->jump, &out->jets_sideways,
                         &out->jets_forward, &out->twist, &out->pitch}) {
    *value = static_cast<int16_t>(in->u16());
    is_valid = is_valid && *value >= -DedicatedControls::kFull;
  }
  const uint8_t flags = in->u8();
  const uint8_t centring = flags >> 2;
  out->is_crouched = (flags & 1) != 0;
  out->torso_is_absolute = (flags & 2) != 0;
  out->centring = static_cast<TorsoCentring>(centring);
  const bool is_known_centring = centring <= static_cast<uint8_t>(TorsoCentring::kLegs);
  return is_valid && !in->bad && out->jump >= 0 && is_known_centring;
}

inline void write_world_state(WireWriter* out, const DedicatedWorldState& state) {
  out->u32(state.step);
  for (const DedicatedMechState& mech : state.mechs) {
    out->u32(mech.pilot_id);
    out->u32(mech.controls_step);
    for (float value : mech.position) out->f32(value);
    for (float value : mech.velocity) out->f32(value);
    for (float value : mech.push) out->f32(value);
    for (float value : {mech.facing_w, mech.facing_y, mech.torso_yaw, mech.torso_pitch,
                        mech.throttle, mech.turn}) {
      out->f32(value);
    }
    out->u8(mech.motion);
    out->u8(mech.is_crouched ? 1 : 0);
  }
}

// False if the message is cut off or holds a number that no mech can have.
inline bool read_world_state(WireReader* in, DedicatedWorldState* out) {
  bool is_valid = true;
  const auto read_number = [&](float* value) {
    *value = in->f32();
    is_valid = is_valid && std::isfinite(*value);
  };
  out->step = in->u32();
  for (DedicatedMechState& mech : out->mechs) {
    mech.pilot_id = in->u32();
    mech.controls_step = in->u32();
    for (float& value : mech.position) read_number(&value);
    for (float& value : mech.velocity) read_number(&value);
    for (float& value : mech.push) read_number(&value);
    for (float* value : {&mech.facing_w, &mech.facing_y, &mech.torso_yaw, &mech.torso_pitch,
                         &mech.throttle, &mech.turn}) {
      read_number(value);
    }
    mech.motion = in->u8();
    const uint8_t crouched = in->u8();
    mech.is_crouched = crouched == 1;
    is_valid = is_valid && mech.pilot_id != 0 && crouched <= 1;
  }
  return is_valid && !in->bad && out->step != 0;
}

}  // namespace znet
