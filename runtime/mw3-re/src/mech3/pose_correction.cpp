#include "mech3/pose_correction.h"

#include <algorithm>
#include <cmath>

namespace mech3 {

namespace {
constexpr float kPi = 3.14159265f;
constexpr float kNoticeableDistance = 0.05f;
// Below these nothing is corrected; the two games' rounding is about as large.
constexpr float kNegligibleDistance = 0.001f;
constexpr float kNegligibleYaw = 0.0001f;
constexpr float kNegligiblePush = 0.01f;  // the game itself drops a smaller push
constexpr float kNegligibleControl = 0.0001f;
constexpr float kNegligibleStride = 0.001f;

float length_of(const std::array<float, 3>& v) {
  return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// The difference, or nothing if it is only rounding.
float take_at_once(float* difference, float negligible) {
  const float taken = std::fabs(*difference) < negligible ? 0.0f : *difference;
  *difference = 0;
  return taken;
}

// The part of an angle's difference that this step removes.
float take_part_of_angle(float* difference) {
  const float size = std::fabs(*difference);
  float part = PoseCorrection::kSmoothPart;
  if (size < kNegligibleYaw) part = 0.0f;
  if (size > PoseCorrection::kMaxSmoothYaw) part = 1.0f;
  const float taken = *difference * part;
  *difference -= taken;
  return taken;
}
}  // namespace

float shortest_turn(float radians) { return std::remainder(radians, 2.0f * kPi); }
float shortest_stride(float strides) { return std::remainder(strides, 1.0f); }

void PoseCorrection::restart() {
  history_ = {};
  waiting_.clear();
  newest_ = 0;
  last_compared_ = 0;
  difference_ = MechPose{};
}

const PoseCorrection::Entry* PoseCorrection::find(uint32_t step) const {
  const Entry& entry = history_[step % kRememberedSteps];
  return step != 0 && entry.step == step ? &entry : nullptr;
}

void PoseCorrection::remember(uint32_t step, const MechPose& pose) {
  if (step == 0) return;
  history_[step % kRememberedSteps] = {step, pose};
  newest_ = step;
  const auto is_due = [step](const Entry& entry) { return entry.step <= step; };
  for (const Entry& entry : waiting_) {
    const Entry* own = is_due(entry) ? find(entry.step) : nullptr;
    if (own != nullptr) compare_with(*own, entry.pose);
  }
  waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), is_due), waiting_.end());
}

void PoseCorrection::compare(uint32_t step, const MechPose& server) {
  if (step == 0) return;
  if (step > newest_) {
    if (waiting_.size() == kMaxWaiting) waiting_.erase(waiting_.begin());
    waiting_.push_back({step, server});
    return;
  }
  if (const Entry* own = find(step)) compare_with(*own, server);
}

void PoseCorrection::compare_with(const Entry& own, const MechPose& server) {
  // The server can count a step twice when it adjusts to the pilot's clock. The
  // later answer for it is the present one, so only older steps are skipped.
  if (own.step < last_compared_) return;
  last_compared_ = own.step;
  for (size_t i = 0; i < 3; ++i) {
    difference_.position[i] = server.position[i] - own.pose.position[i];
  }
  difference_.yaw = shortest_turn(server.yaw - own.pose.yaw);
  for (size_t i = 0; i < 2; ++i) {
    // Not the shorter way round: the torso cannot turn through the back.
    difference_.torso[i] = server.torso[i] - own.pose.torso[i];
    difference_.push[i] = server.push[i] - own.pose.push[i];
  }
  difference_.throttle = server.throttle - own.pose.throttle;
  difference_.turn = server.turn - own.pose.turn;
  const bool is_same_gait = server.gait == own.pose.gait;
  difference_.stride = is_same_gait ? shortest_stride(server.stride - own.pose.stride) : 0.0f;

  const float distance = length_of(difference_.position);
  ++totals_.compared;
  if (distance > kNoticeableDistance) ++totals_.noticeable;
  totals_.largest = std::max(totals_.largest, distance);
}

MechPose PoseCorrection::take_change() {
  const float distance = length_of(difference_.position);
  const float turn = std::fabs(difference_.yaw);
  const bool is_place_right = distance < kNegligibleDistance && turn < kNegligibleYaw;
  const bool is_jump = distance > kMaxSmoothDistance || turn > kMaxSmoothYaw;
  float part = kSmoothPart;
  if (is_place_right) part = 0.0f;
  if (is_jump) part = 1.0f;
  MechPose change;
  for (size_t i = 0; i < 2; ++i) {
    change.push[i] = take_at_once(&difference_.push[i], kNegligiblePush);
    change.torso[i] = take_part_of_angle(&difference_.torso[i]);
  }
  change.throttle = take_at_once(&difference_.throttle, kNegligibleControl);
  change.turn = take_at_once(&difference_.turn, kNegligibleControl);
  change.stride = take_at_once(&difference_.stride, kNegligibleStride);
  for (size_t i = 0; i < 3; ++i) {
    change.position[i] = difference_.position[i] * part;
    difference_.position[i] -= change.position[i];
  }
  change.yaw = difference_.yaw * part;
  difference_.yaw -= change.yaw;

  // The past moves along. Otherwise the server's next answers, for steps from
  // before this change, would ask for the same change again.
  for (Entry& entry : history_) {
    for (size_t i = 0; i < 3; ++i) entry.pose.position[i] += change.position[i];
    entry.pose.yaw += change.yaw;
    for (size_t i = 0; i < 2; ++i) {
      entry.pose.push[i] += change.push[i];
      entry.pose.torso[i] += change.torso[i];
    }
    entry.pose.throttle += change.throttle;
    entry.pose.turn += change.turn;
    entry.pose.stride += change.stride;
  }
  if (is_jump) ++totals_.jumps;
  totals_.moved += distance * part;
  return change;
}

}  // namespace mech3
