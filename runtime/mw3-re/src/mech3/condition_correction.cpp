#include "mech3/condition_correction.h"

namespace mech3 {
namespace {
using znet::DedicatedCockpitState;

// Adds the difference between two states, so that what has changed since stays.
void add_difference(const DedicatedCockpitState& server, const DedicatedCockpitState& own,
                    DedicatedCockpitState* to) {
  to->heat += server.heat - own.heat;
  to->coolant += server.coolant - own.coolant;
  to->masc_seconds += server.masc_seconds - own.masc_seconds;
  to->ams_rounds = static_cast<int16_t>(to->ams_rounds + server.ams_rounds - own.ams_rounds);
  for (size_t i = 0; i < to->ammo.size(); ++i) {
    to->ammo[i] = static_cast<int16_t>(to->ammo[i] + server.ammo[i] - own.ammo[i]);
  }
}

// A difference cannot be added to these. If the pilot has changed one since, that
// change is still on its way to the server, and a later answer will tell.
template <typename Value>
void change_setting(Value server, Value own, Value* to) {
  if (*to == own) *to = server;
}

void change_settings(const MechCondition& server, const MechCondition& own, MechCondition* to) {
  change_setting(server.top_speed, own.top_speed, &to->top_speed);
  change_setting(server.is_powered_down, own.is_powered_down, &to->is_powered_down);
  change_setting(server.has_masc_on, own.has_masc_on, &to->has_masc_on);
  change_setting(server.has_ams_on, own.has_ams_on, &to->has_ams_on);
}
}  // namespace

void ConditionCorrection::restart() { history_.fill(Entry{}); }

void ConditionCorrection::remember(uint32_t step, const MechCondition& condition) {
  history_[step % kRememberedSteps] = {step, condition};
}

MechCondition ConditionCorrection::correct(uint32_t step, const MechCondition& server,
                                           const MechCondition& now) {
  const Entry& entry = history_[step % kRememberedSteps];
  if (step == 0 || entry.step != step) return now;
  const MechCondition own = entry.condition;
  // The same for the steps since, or their answers would correct it once more.
  for (Entry& later : history_) {
    if (later.step < step) continue;
    add_difference(server.cockpit, own.cockpit, &later.condition.cockpit);
    change_settings(server, own, &later.condition);
  }
  MechCondition corrected = now;
  add_difference(server.cockpit, own.cockpit, &corrected.cockpit);
  change_settings(server, own, &corrected);
  return corrected;
}

}  // namespace mech3
