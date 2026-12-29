// How a pilot's own mech is kept where a dedicated server has it.
#include <cmath>

#include "check.h"
#include "mech3/pose_correction.h"

namespace {
using mech3::MechPose;
using mech3::PoseCorrection;

bool is_near(float a, float b) { return std::fabs(a - b) < 0.001f; }
bool is_nothing(const MechPose& change) {
  return change.position == std::array<float, 3>{} && change.yaw == 0;
}

// A mech that walks a metre a step along x, moved by the corrections.
struct Walker {
  PoseCorrection correction;
  MechPose pose;
  uint32_t step = 0;

  void walk() {
    const MechPose change = correction.take_change();
    for (size_t i = 0; i < 3; ++i) pose.position[i] += change.position[i];
    pose.yaw += change.yaw;
    pose.position[0] += 1.0f;
    correction.remember(++step, pose);
  }
};
}  // namespace

TEST(pose_correction_leaves_a_right_mech_alone) {
  Walker walker;
  for (int i = 0; i < 300; ++i) {
    walker.walk();
    if (walker.step > 5) {
      const float server_x = static_cast<float>(walker.step - 5);
      walker.correction.compare(walker.step - 5, {{server_x, 0, 0}, 0});
    }
    EXPECT(is_nothing(walker.correction.take_change()));
  }
  EXPECT(walker.correction.totals().compared == 295);
  EXPECT(walker.correction.totals().noticeable == 0 && walker.correction.totals().moved == 0);
}

// The server's answers come 5 steps late and all say the same: 1 m aside.
TEST(pose_correction_removes_a_small_difference_smoothly_and_once) {
  Walker walker;
  float largest_step = 0;
  for (int i = 0; i < 100; ++i) {
    const float before = walker.pose.position[2];
    walker.walk();
    largest_step = std::max(largest_step, std::fabs(walker.pose.position[2] - before));
    EXPECT(walker.pose.position[2] <= 1.001f);  // never too far
    if (walker.step > 5) {
      const float server_x = static_cast<float>(walker.step - 5);
      walker.correction.compare(walker.step - 5, {{server_x, 0, 1.0f}, 0});
    }
  }
  EXPECT(is_near(walker.pose.position[2], 1.0f) || walker.pose.position[2] > 0.99f);
  EXPECT(largest_step < 0.11f);
  EXPECT(walker.correction.totals().jumps == 0);
}

TEST(pose_correction_moves_a_far_mech_at_once) {
  Walker walker;
  walker.walk();
  walker.walk();
  walker.correction.compare(1, {{1.0f, 0, 30.0f}, 0});
  const MechPose change = walker.correction.take_change();
  EXPECT(is_near(change.position[2], 30.0f) && is_near(change.position[0], 0));
  EXPECT(is_nothing(walker.correction.take_change()));
  // The next answer, for a step before the jump, does not ask for it again.
  walker.correction.compare(2, {{2.0f, 0, 30.0f}, 0});
  EXPECT(is_nothing(walker.correction.take_change()));
  EXPECT(walker.correction.totals().jumps == 1);
}

// The torso alone is off, which nothing else would ever repair.
TEST(pose_correction_brings_the_torso_into_line) {
  constexpr float kSlightly = 0.2f, kFar = 1.0f;
  Walker walker;
  walker.walk();
  MechPose server = walker.pose;
  server.torso = {kSlightly, -kFar};
  walker.correction.compare(1, server);
  const MechPose first = walker.correction.take_change();
  EXPECT(is_near(first.torso[0], kSlightly * PoseCorrection::kSmoothPart));
  EXPECT(is_near(first.torso[1], -kFar));
  float yaw = first.torso[0];
  for (int i = 0; i < 100; ++i) yaw += walker.correction.take_change().torso[0];
  EXPECT(is_near(yaw, kSlightly));
  // The same answer again asks for nothing more.
  walker.correction.compare(1, server);
  EXPECT(is_near(walker.correction.take_change().torso[0], 0));
  EXPECT(walker.correction.totals().jumps == 0);
}

// From one side's stop to the other's, the torso turns through the front. The
// shorter way, through the back, is one it cannot take.
TEST(pose_correction_turns_the_torso_through_the_front) {
  constexpr float kNearTheStop = 1.7f;
  MechPose own, server;
  own.torso[0] = -kNearTheStop;
  server.torso[0] = kNearTheStop;
  PoseCorrection correction;
  correction.remember(1, own);
  correction.compare(1, server);
  EXPECT(is_near(correction.take_change().torso[0], 2 * kNearTheStop));
}

TEST(pose_correction_turns_the_shorter_way) {
  PoseCorrection correction;
  correction.remember(1, {{0, 0, 0}, 3.1f});
  correction.compare(1, {{0, 0, 0}, -3.1f});
  const float whole_way = 2 * 3.14159265f - 6.2f;
  EXPECT(is_near(correction.take_change().yaw, whole_way * PoseCorrection::kSmoothPart));
}

TEST(pose_correction_waits_for_a_step_it_has_not_reached) {
  PoseCorrection correction;
  correction.remember(1, {});
  correction.compare(3, {{0, 0, 40.0f}, 0});
  EXPECT(is_nothing(correction.take_change()));
  correction.remember(2, {});
  EXPECT(is_nothing(correction.take_change()));
  correction.remember(3, {});
  EXPECT(is_near(correction.take_change().position[2], 40.0f));
}

TEST(pose_correction_ignores_old_and_unknown_steps) {
  PoseCorrection correction;
  for (uint32_t step = 1; step <= 300; ++step) correction.remember(step, {});
  correction.compare(0, {{9, 0, 0}, 0});   // no controls used yet
  correction.compare(10, {{9, 0, 0}, 0});  // longer ago than is remembered
  EXPECT(is_nothing(correction.take_change()));
  correction.compare(290, {});
  correction.compare(280, {{9, 0, 0}, 0});  // overtaken by a newer answer
  EXPECT(is_nothing(correction.take_change()));
  correction.compare(295, {{9, 0, 0}, 0});
  correction.restart();  // a new connection counts from 1 again
  EXPECT(is_nothing(correction.take_change()));
  correction.compare(295, {{9, 0, 0}, 0});
  correction.remember(1, {});
  EXPECT(is_nothing(correction.take_change()));
}

// A mech that missed a bump also needs its speed, or it would be off again.
TEST(pose_correction_gives_the_speed_at_once_and_once) {
  PoseCorrection correction;
  for (uint32_t step = 1; step <= 5; ++step) correction.remember(step, {});
  MechPose server;
  server.push = {3.0f, -2.0f};
  server.throttle = 0.1f;
  server.turn = -0.5f;
  correction.compare(3, server);
  const MechPose change = correction.take_change();
  EXPECT(is_near(change.push[0], 3.0f) && is_near(change.push[1], -2.0f));
  EXPECT(is_near(change.throttle, 0.1f) && is_near(change.turn, -0.5f));
  EXPECT(is_nothing(change));  // the place was right
  // The next answer, for a step from before the change, does not add it again.
  correction.compare(4, server);
  const MechPose again = correction.take_change();
  EXPECT(again.push[0] == 0 && again.push[1] == 0 && again.throttle == 0 && again.turn == 0);
}

// Where a mech is in its stride decides how it limps on.
TEST(pose_correction_brings_the_stride_into_line) {
  PoseCorrection correction;
  MechPose own, server;
  own.gait = server.gait = 2;
  own.stride = 0.9f;
  server.stride = 0.1f;
  correction.remember(1, own);
  correction.compare(1, server);
  const float change = correction.take_change().stride;
  EXPECT(is_near(change, 0.2f));  // on through the end of the stride, not back
  EXPECT(correction.take_change().stride == 0);
  // The server still walks, or limps already: nothing to compare.
  server.gait = 3;
  correction.remember(2, own);
  correction.compare(2, server);
  EXPECT(correction.take_change().stride == 0);
}
