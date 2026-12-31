// How the heat, ammunition and switches of a pilot's own mech are kept where a
// dedicated server has them.
#include <cmath>

#include "check.h"
#include "mech3/condition_correction.h"

namespace {
using mech3::ConditionCorrection;
using mech3::MechCondition;

bool is_near(float a, float b) { return std::fabs(a - b) < 0.001f; }

MechCondition condition(float heat, int16_t rounds) {
  MechCondition result;
  result.cockpit.heat = heat;
  result.cockpit.ammo[3] = rounds;
  result.top_speed = 20;
  return result;
}
}  // namespace

// The mech has fired since the answered step, and that stays.
TEST(condition_correction_keeps_what_happened_since) {
  ConditionCorrection correction;
  correction.remember(1, condition(0.2f, 10));
  correction.remember(2, condition(0.3f, 9));
  const MechCondition same = correction.correct(1, condition(0.2f, 10), condition(0.3f, 9));
  EXPECT(is_near(same.cockpit.heat, 0.3f) && same.cockpit.ammo[3] == 9);
  // The server's mech was hotter, and had fired once more.
  const MechCondition corrected = correction.correct(1, condition(0.5f, 9), condition(0.3f, 9));
  EXPECT(is_near(corrected.cockpit.heat, 0.6f) && corrected.cockpit.ammo[3] == 8);
}

TEST(condition_correction_corrects_a_difference_once) {
  ConditionCorrection correction;
  MechCondition now = condition(0.2f, 10);
  for (uint32_t step = 1; step <= 200; ++step) {
    correction.remember(step, now);
    if (step <= 5) continue;  // the answers come 5 steps late
    now = correction.correct(step - 5, condition(0.7f, 4), now);
    EXPECT(is_near(now.cockpit.heat, 0.7f) && now.cockpit.ammo[3] == 4);
  }
}

// The pilot has just shut the mech down, which the server cannot know yet.
TEST(condition_correction_waits_for_the_pilots_own_changes) {
  ConditionCorrection correction;
  const MechCondition running = condition(0, 0);
  MechCondition shut_down = running;
  shut_down.is_powered_down = true;
  correction.remember(1, running);
  correction.remember(2, shut_down);
  EXPECT(correction.correct(1, running, shut_down).is_powered_down);
  EXPECT(correction.correct(2, shut_down, shut_down).is_powered_down);
  // The server did not do it: too hot, or destroyed by then.
  EXPECT(!correction.correct(2, running, shut_down).is_powered_down);

  MechCondition slower = running;
  slower.top_speed = 17;
  EXPECT(correction.correct(1, slower, running).top_speed == 17);
}

TEST(condition_correction_ignores_unknown_steps) {
  ConditionCorrection correction;
  const MechCondition now = condition(0.1f, 5);
  const MechCondition other = condition(0.9f, 1);
  EXPECT(is_near(correction.correct(0, other, now).cockpit.heat, 0.1f));
  EXPECT(is_near(correction.correct(7, other, now).cockpit.heat, 0.1f));
  correction.remember(7, now);
  correction.remember(7 + 128, now);  // in the same place of the memory
  EXPECT(is_near(correction.correct(7, other, now).cockpit.heat, 0.1f));
  correction.restart();
  EXPECT(is_near(correction.correct(7 + 128, other, now).cockpit.heat, 0.1f));
}
