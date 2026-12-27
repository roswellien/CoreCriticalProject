#include "upgrades/gyro/gyro.h"

#include <cmath>

namespace upgrades::gyro {

float ease_noise(float r, float noise) {
  const float a = std::fabs(r);
  return a >= noise || noise <= 0.0f ? r : r * a / noise;
}

void Filter::reset() {
  const Tuning t = tuning;
  *this = Filter{};
  tuning = t;
}

void Filter::rest_break() {
  rest_sum_[0] = rest_sum_[1] = rest_sum_[2] = 0.0;
  rest_n_ = 0, rest_s_ = 0.0, rest_accel_set_ = false;
}

void Filter::accel(const float a[3]) {
  for (int i = 0; i < 3; ++i) accel_[i] = a[i];
  accel_set_ = true;
}

void Filter::gyro(uint64_t t_ns, const float rate[3]) {
  ++samples_;
  float dt = 0.0f;
  if (have_last_ && t_ns > last_ns_) dt = static_cast<float>(static_cast<double>(t_ns - last_ns_) * 1e-9);
  if (dt > tuning.gap_s) dt = tuning.gap_s;
  last_ns_ = t_ns, have_last_ = true;
  bool still = true;
  if (rest_n_ > 0)
    for (int i = 0; i < 3; ++i) still = still && std::fabs(rate[i] - rest_sum_[i] / rest_n_) <= tuning.still;
  if (still && accel_set_) {
    if (!rest_accel_set_) {
      for (int i = 0; i < 3; ++i) rest_accel_[i] = accel_[i];
      rest_accel_set_ = true;
    }
    for (int i = 0; i < 3; ++i) still = still && std::fabs(accel_[i] - rest_accel_[i]) <= tuning.accel_still;
  }
  if (!still) rest_break();
  for (int i = 0; i < 3; ++i) rest_sum_[i] += rate[i];
  ++rest_n_, rest_s_ += dt;
  if (rest_s_ >= tuning.rest_s) {
    bool near = true;
    for (int i = 0; i < 3; ++i) near = near && std::fabs(rest_sum_[i] / rest_n_) <= tuning.max_bias;
    if (near) {
      for (int i = 0; i < 3; ++i) bias_[i] = static_cast<float>(rest_sum_[i] / rest_n_);
      calibrated_ = true;
    }
  }
  float y = rate[1] - bias_[1], p = rate[0] - bias_[0];
  const float len = std::hypot(y, p);
  if (len > 0.0f) {
    const float k = ease_noise(len, tuning.noise) / len;
    y *= k, p *= k;
  }
  yaw_ += y * dt, pitch_ += p * dt;
}

bool Filter::take(float* yaw, float* pitch) {
  *yaw = yaw_, *pitch = pitch_;
  yaw_ = pitch_ = 0.0f;
  return *yaw != 0.0f || *pitch != 0.0f;
}

}  // namespace upgrades::gyro
