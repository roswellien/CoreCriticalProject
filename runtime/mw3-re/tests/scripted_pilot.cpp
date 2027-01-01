#include "scripted_pilot.h"

#include <set>

#include "mech3/dedicated_damage.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_data.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/mission_launch.h"
#include "mech3/weapon.h"

namespace {
std::function<bool(int)> g_is_held;

int g_kill_lines = 0;
void (*g_shown_line)(float, int32_t, const char*) = nullptr;
void (*g_shown_line_with_two)(float, int32_t, const char*, const char*) = nullptr;

void count_line(float seconds, int32_t id, const char* name) {
  constexpr int32_t kKilledItself = 0xf0a;
  if (id == kKilledItself) ++g_kill_lines;
  if (g_shown_line != nullptr) g_shown_line(seconds, id, name);
}
void count_line_with_two(float seconds, int32_t id, const char* a, const char* b) {
  constexpr int32_t kKilledBy = 0xf09;
  if (id == kKilledBy) ++g_kill_lines;
  if (g_shown_line_with_two != nullptr) g_shown_line_with_two(seconds, id, a, b);
}
}  // namespace

ScriptedPilot::ScriptedPilot(std::function<bool(int)> is_held) {
  g_is_held = std::move(is_held);
  mech3::controls_calls().command = [](int command) -> uint32_t {
    constexpr uint32_t kDown = 2;
    return g_is_held && g_is_held(command) ? kDown : 0;
  };
  g_kill_lines = 0;
}

ScriptedPilot::~ScriptedPilot() {
  mech3::controls_calls().command = nullptr;
  g_is_held = nullptr;
  mech3::NetCalls& calls = mech3::net_calls();
  if (calls.hud_message == count_line) {
    calls.hud_message = g_shown_line;
    calls.hud_message2 = g_shown_line_with_two;
  }
  forget_player_mech();
}

int ScriptedPilot::count_kill_lines() const {
  // The program sets its own when it starts, so this comes later than that.
  mech3::NetCalls& calls = mech3::net_calls();
  if (calls.hud_message != count_line) {
    g_shown_line = calls.hud_message;
    g_shown_line_with_two = calls.hud_message2;
    calls.hud_message = count_line;
    calls.hud_message2 = count_line_with_two;
  }
  return g_kill_lines;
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

int32_t ScriptedPilot::read_roster() const {
  const mech3::Mech* mech = mech3::launched_mech();
  return mech != nullptr ? mech->pilot->roster : -1;
}

int32_t ScriptedPilot::read_other_roster(uint32_t pilot_id) const {
  const mech3::NetMech* mech = mech3::net_mech(pilot_id);
  return mech != nullptr ? mech->pilot->roster : -1;
}

bool ScriptedPilot::read_other_mech(uint32_t pilot_id, znet::DedicatedMechState* out) const {
  mech3::Mech* mech = mech3::net_mech(pilot_id);
  if (mech == nullptr) return false;
  *out = mech3::read_dedicated_state(*mech);
  mech3::read_dedicated_damage(*mech, out);
  return mech3::net_calls().position(*mech, out->position.data());
}

int ScriptedPilot::count_shots_locked_on(uint32_t shooter_id, uint32_t target_id) const {
  const mech3::Mech* shooter = mech3::net_mech(shooter_id);
  const mech3::Mech* target = mech3::net_mech(target_id);
  if (shooter == nullptr || target == nullptr) return 0;
  const auto& weapons = *static_cast<const mech3::WeaponManager*>(shooter->ammo);
  std::set<const zwep::Projectile*> locked;  // weapons of one kind share a list
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const zwep::Projectile* shot = weapons.weapons[slot]->def->active;
    for (; shot != nullptr; shot = shot->next) {
      const bool is_locked = shot->target_at != nullptr && shot->lock_entity == target;
      if (is_locked && shot->owner == shooter->node) locked.insert(shot);
    }
  }
  return static_cast<int>(locked.size());
}

int ScriptedPilot::count_shots() {
  int count = 0;
  for (const zwep::WeaponDef& def : zwep::state().defs) {
    if (def.flags & zwep::kBeam) continue;
    for (const zwep::Projectile* shot = def.active; shot != nullptr; shot = shot->next) ++count;
  }
  return count;
}

znet::DedicatedCockpitState ScriptedPilot::read_cockpit() const {
  const mech3::Mech* mech = mech3::launched_mech();
  return mech != nullptr ? mech3::read_dedicated_cockpit(*mech) : znet::DedicatedCockpitState{};
}

float ScriptedPilot::read_jet_fuel() const {
  const mech3::Mech* mech = mech3::launched_mech();
  return mech != nullptr ? mech->jet_fuel : 0.0f;
}

void forget_player_mech() { mech3::forget_launched_mech(); }
