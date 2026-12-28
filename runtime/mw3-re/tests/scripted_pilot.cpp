#include "scripted_pilot.h"

#include "mech3/dedicated_damage.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/mission_launch.h"

namespace {
std::function<bool(int)> g_is_held;
}  // namespace

ScriptedPilot::ScriptedPilot(std::function<bool(int)> is_held) {
  g_is_held = std::move(is_held);
  mech3::controls_calls().command = [](int command) -> uint32_t {
    constexpr uint32_t kDown = 2;
    return g_is_held && g_is_held(command) ? kDown : 0;
  };
}

ScriptedPilot::~ScriptedPilot() {
  mech3::controls_calls().command = nullptr;
  g_is_held = nullptr;
  forget_player_mech();
}

void ScriptedPilot::press(int command) {
  if (mech3::Mech* mech = mech3::launched_mech()) mech->command(command);
}

void ScriptedPilot::choose_steady_throttle_and_torso_return() {
  mech3::Mech* mech = mech3::launched_mech();
  if (mech == nullptr) return;
  mech->torso->absolute = true;
  auto* controls = dynamic_cast<mech3::PlayerControls*>(mech->controls);
  if (controls != nullptr) controls->throttle_returns = false;
}

bool ScriptedPilot::read_mech(znet::DedicatedMechState* out) const {
  mech3::Mech* mech = mech3::launched_mech();
  if (mech == nullptr) return false;
  *out = mech3::read_dedicated_state(*mech);
  mech3::read_dedicated_damage(*mech, out);
  return mech3::net_calls().position(*mech, out->position.data());
}

bool ScriptedPilot::read_other_mech(uint32_t pilot_id, znet::DedicatedMechState* out) const {
  mech3::Mech* mech = mech3::net_mech(pilot_id);
  if (mech == nullptr) return false;
  *out = mech3::read_dedicated_state(*mech);
  mech3::read_dedicated_damage(*mech, out);
  return mech3::net_calls().position(*mech, out->position.data());
}

znet::DedicatedCockpitState ScriptedPilot::read_cockpit() const {
  const mech3::Mech* mech = mech3::launched_mech();
  return mech != nullptr ? mech3::read_dedicated_cockpit(*mech) : znet::DedicatedCockpitState{};
}

void forget_player_mech() { mech3::forget_launched_mech(); }
