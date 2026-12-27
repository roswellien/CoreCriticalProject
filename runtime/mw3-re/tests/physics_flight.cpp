#include "physics_flight.h"

#include <algorithm>
#include <cmath>

// Folding a multiply and an add into one would round differently from the game.
#pragma STDC FP_CONTRACT OFF

namespace physics_flight {
namespace {

double length(const zwep::Vec3f3& v) {
  return std::hypot(static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z));
}

double largest_axis(const zwep::Vec3f3& v) {
  return std::max({std::fabs(static_cast<double>(v.x)), std::fabs(static_cast<double>(v.y)),
                   std::fabs(static_cast<double>(v.z))});
}

// How many more steps of `change` keep `value` inside its power of two, where
// floats are evenly spaced. One step short, so that no step rounds at the edge.
uint32_t steps_inside_power_of_two(float value, float step, double change) {
  int exponent = 0;
  std::frexp(value, &exponent);
  const double top = std::ldexp(1.0, exponent);
  const double bottom = top / 2;
  const double magnitude = std::fabs(static_cast<double>(value));
  const bool is_growing = (change > 0) == (value > 0);
  const double room = is_growing ? top - magnitude : magnitude - bottom;
  const double largest_step = std::max(std::fabs(change), std::fabs(static_cast<double>(step)));
  const double steps = std::floor(room / largest_step) - 1;
  return static_cast<uint32_t>(std::clamp(steps, 0.0, static_cast<double>(UINT32_MAX)));
}

bool in_same_power_of_two(float left, float right) {
  int left_exponent = 0;
  int right_exponent = 0;
  std::frexp(left, &left_exponent);
  std::frexp(right, &right_exponent);
  return left_exponent == right_exponent && std::signbit(left) == std::signbit(right);
}

}  // namespace

float add_repeatedly(float value, float step, uint32_t count, uint32_t* rounds) {
  if (step == 0 && count > 0) return value + step;  // the sum also turns -0 into 0
  while (count > 0) {
    if (rounds) ++*rounds;
    // The first sum lands on this power of two's grid. An exact tie then rounds
    // to even, which the second sum settles, so the third moves by the amount
    // every later one does.
    const float first = value + step;
    if (--count == 0) return first;
    const float second = first + step;
    if (--count == 0) return second;
    const float third = second + step;
    if (--count == 0 || !std::isfinite(third)) return third;
    value = third;

    const bool touches_zero = first == 0 || second == 0 || third == 0;
    if (touches_zero || !in_same_power_of_two(first, second) ||
        !in_same_power_of_two(second, third))
      continue;
    const double change = static_cast<double>(third) - static_cast<double>(second);
    if (change == 0) return third;  // the step is too small to move it
    const uint32_t skipped = std::min(count, steps_inside_power_of_two(third, step, change));
    value = static_cast<float>(static_cast<double>(third) + skipped * change);
    count -= skipped;
  }
  return value;
}

double farthest_move(const zwep::WeaponDef& def, const zwep::Projectile& shot, float dt,
                     uint32_t samples) {
  // A missile gains `acceleration` until `max_speed`; homing only slows it.
  const double speed = shot.speed;
  const double gain = static_cast<double>(def.acceleration) * dt;
  const double left_to_gain = std::max(0.0, static_cast<double>(shot.max_speed) - speed);
  double gaining = 0;  // the samples until it has its full speed
  if (gain > 0) gaining = std::min(static_cast<double>(samples), std::ceil(left_to_gain / gain));
  double distance = dt * (samples * speed + gain * gaining * (gaining + 1) / 2 +
                          (samples - gaining) * (gain > 0 ? left_to_gain : 0.0));
  // The shooter's speed comes on top. A straight shot has it in its velocity.
  const double base_speed = length(shot.base_velocity);
  const double above_own_speed = std::max(0.0, length(shot.velocity) - speed - base_speed);
  distance += samples * dt * (base_speed + above_own_speed);
  if (def.flags & zwep::kRandomDeviation) {
    // step() adds up to 5 dt of random drift speed to each axis, and up to 10 dt
    // more to push the drift back, every sample.
    const double growth_per_sample = 15.0 * dt;
    const double samples_squared_half = 0.5 * samples * (samples + 1.0);
    const double per_axis =
        dt * (samples * largest_axis(shot.deviation) + growth_per_sample * samples_squared_half);
    distance += std::sqrt(3.0) * per_axis;
  }
  // Directions are unit length only to float accuracy, and each sum rounds to
  // the spacing of floats at the shot's place.
  const float farthest_place = static_cast<float>(largest_axis(shot.position) + distance);
  const double spacing = std::nextafter(farthest_place, INFINITY) - farthest_place;
  return distance * 1.0001 + 2 * samples * spacing + 0.001;
}

uint32_t samples_within(const zwep::WeaponDef& def, const zwep::Projectile& shot, float dt,
                        double room) {
  const auto fits = [&](uint32_t samples) { return farthest_move(def, shot, dt, samples) < room; };
  if (!fits(1)) return 0;
  uint32_t inside = 1;
  uint32_t outside = 2;
  while (outside < kFarthestSample && fits(outside)) {
    inside = outside;
    outside *= 2;
  }
  if (outside >= kFarthestSample) return kFarthestSample;
  while (outside - inside > 1) {
    const uint32_t middle = inside + (outside - inside) / 2;
    (fits(middle) ? inside : outside) = middle;
  }
  return inside;
}

}  // namespace physics_flight
