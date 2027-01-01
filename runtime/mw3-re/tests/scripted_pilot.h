#pragma once
#include <functional>

#include "gamez/znetwork/dedicated_motion.h"

// Drives the mech a mission launched as a player at the keyboard would, and
// reads it exactly. In a file of its own because the mech's headers and the
// app's cannot be included together (their Handles differ).

// The game's command numbers (mech_control.cpp, Mech::command).
namespace pilot_command {
constexpr int kTurnLeft = 2, kTurnRight = 3, kPitchUp = 4, kPitchDown = 5, kTwistLeft = 8, kTwistRight = 9;
constexpr int kCentreTorso = 6, kCrouch = 0x13, kThrottleUp = 0x18, kThrottleDown = 0x19;
constexpr int kFire = 0x3d, kPower = 0x3f, kMasc = 0x6e;
constexpr int kJetsUp = 0xc, kJetsForward = 0xd, kJetsLeft = 0xf;
constexpr int kFireMode = 0x28, kFirstGroup = 0x2c, kSecondGroup = 0x2d, kThirdGroup = 0x2e;
constexpr int kFourthGroup = 0x2f, kFifthGroup = 0x30;
}  // namespace pilot_command

// While this lives, `is_held` says which of the held commands' keys are down.
struct ScriptedPilot {
  explicit ScriptedPilot(std::function<bool(int command)> is_held);
  ~ScriptedPilot();
  ScriptedPilot(const ScriptedPilot&) = delete;
  ScriptedPilot& operator=(const ScriptedPilot&) = delete;

  // A command that acts once when its key goes down.
  void press(int command);
  // The options for a throttle that stays where it was set, and for a torso that
  // returns to the middle by itself.
  void choose_steady_throttle_and_torso_return();
  // The launched mech now; the pilot's numbers stay 0. False without one.
  bool read_mech(znet::DedicatedMechState* out) const;
  // Its heat, ammunition and so on.
  znet::DedicatedCockpitState read_cockpit() const;
  // What is left for its jump jets, 0 to 1.
  float read_jet_fuel() const;
  // The other pilot's mech, by its owner. False when there is none.
  bool read_other_mech(uint32_t pilot_id, znet::DedicatedMechState* out) const;
  // How many of the one pilot's shots in the air are locked onto the other one's mech.
  int count_shots_locked_on(uint32_t shooter_id, uint32_t target_id) const;
  // How many shots are in the air, whoever fired them. Without the beams.
  static int count_shots();
  // Which chassis they have, -1 without a mech.
  int32_t read_roster() const;
  int32_t read_other_roster(uint32_t pilot_id) const;
  // How often the game has said that a mech was destroyed, since this one began.
  int count_kill_lines() const;
};

// A new process has launched no mech; the tests run several games in one.
void forget_player_mech();
