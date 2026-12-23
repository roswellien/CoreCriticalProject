#pragma once
#include <cstdint>

// Ours (BT-26; docs/input.md section 17): GYRO AIM's sensor arithmetic, no SDL. A pad's gyro samples (rad/s, SDL's
// axes: x right, y up, z toward the player) integrated by their own timestamps into the yaw and pitch turned since
// the last take, less a bias learned while the pad lies still, with small rates (hand noise) eased toward nothing.
namespace upgrades::gyro {

// Unchecked against a real pad: from the Switch Pro's IMU class (LSM6DS3-type, factory offsets applied by SDL).
struct Tuning {
  float still = 0.03f;        // rad/s (1.7 deg/s): a sample this close to the rest's mean keeps the rest going
  float max_bias = 0.1f;      // rad/s: a rest's mean past this on any axis is a slow turn, not a bias
  float accel_still = 0.4f;   // m/s^2: the accelerometer this close to the rest's first reading keeps it going
  float rest_s = 1.0f;        // s of rest before its mean is the bias
  float noise = 0.012f;       // rad/s (0.7 deg/s): below it a rate is eased toward 0 (r * |r| / noise)
  float deliberate = 0.35f;   // rad/s (20 deg/s): while the torso centres, slower turns are dropped
  float gap_s = 0.05f;        // s: a longer gap between samples counts as this (a stall, a sleep)
};

class Filter {
 public:
  Tuning tuning;
  // One gyro sample at t (ns, the sensor's own clock).
  void gyro(uint64_t t_ns, const float rate[3]);
  void accel(const float a[3]);
  // The yaw (left +) and pitch (up +) turned since the last take, radians; cleared.
  bool take(float* yaw, float* pitch);
  void drop() { yaw_ = pitch_ = 0.0f; }   // what's pending forgotten (the focus lost, a menu)
  void reset();                           // a new pad: the bias and the clock forgotten
  bool calibrated() const { return calibrated_; }
  const float* bias() const { return bias_; }
  uint64_t samples() const { return samples_; }

 private:
  void rest_break();
  float bias_[3] = {};
  bool calibrated_ = false;
  uint64_t last_ns_ = 0;
  bool have_last_ = false;
  float yaw_ = 0.0f, pitch_ = 0.0f;
  uint64_t samples_ = 0;
  double rest_sum_[3] = {};
  uint32_t rest_n_ = 0;
  double rest_s_ = 0.0;
  float rest_accel_[3] = {};
  bool rest_accel_set_ = false;
  float accel_[3] = {};
  bool accel_set_ = false;
};

// The rate after the noise ease: unchanged at or above `noise`, r * |r| / noise below.
float ease_noise(float r, float noise);

}  // namespace upgrades::gyro
