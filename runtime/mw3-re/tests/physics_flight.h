#pragma once
#include <cstdint>

#include "gamez/zweapon/zweapon.h"

// Test only (#1155, PR 3 of 5): the arithmetic that lets a shot skip samples and
// still land on the original's exact floats. The game does not use it.
namespace physics_flight {

// No search looks further ahead than this many samples (over 9 hours).
constexpr uint32_t kFarthestSample = 1u << 20;

// `value = value + step` in floats, `count` times, without the loop: within one
// power of two the sum moves by the same amount each time. `rounds`, if given,
// grows by the work done, which depends on the powers of two crossed, not on
// `count`.
float add_repeatedly(float value, float step, uint32_t count, uint32_t* rounds = nullptr);

// The first addition (1 or later) after which `value` has reached a limit, asked
// as `is_reached(value)`, or kFarthestSample. `step` may not be negative.
template <typename IsReached>
uint32_t first_addition_reaching(float value, float step, IsReached is_reached) {
  uint32_t below = 0;
  uint32_t reached = 1;
  while (reached < kFarthestSample && !is_reached(add_repeatedly(value, step, reached))) {
    below = reached;
    reached *= 2;
  }
  if (reached >= kFarthestSample) return kFarthestSample;
  while (reached - below > 1) {
    const uint32_t middle = below + (reached - below) / 2;
    (is_reached(add_repeatedly(value, step, middle)) ? reached : below) = middle;
  }
  return reached;
}

// The most a flying shot can move in its next `samples` samples of `dt` seconds.
// Never too little; a little too much, to cover float rounding.
double farthest_move(const zwep::WeaponDef& def, const zwep::Projectile& shot, float dt,
                     uint32_t samples);

// The most samples, up to kFarthestSample, in which it cannot move `room` metres.
uint32_t samples_within(const zwep::WeaponDef& def, const zwep::Projectile& shot, float dt,
                        double room);

}  // namespace physics_flight
