#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

#include "check.h"
#include "crt/msvc_rand.h"
#include "physics_flight.h"

// #1155: skipping samples must give the floats the original's sample-by-sample
// sums give, and a movement bound must never be too small.

namespace {

constexpr float kDt = static_cast<float>(1.0 / 30.0);
constexpr uint32_t kLongestSpan = 3000;

uint32_t float_bits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

// Compares every length up to `span` with the plain loop.
void expect_same_as_loop(float value, float step, uint32_t span) {
  float looped = value;
  uint32_t mismatches = 0;
  for (uint32_t count = 1; count <= span; ++count) {
    looped = looped + step;
    if (float_bits(physics_flight::add_repeatedly(value, step, count)) != float_bits(looped))
      ++mismatches;
  }
  if (mismatches) std::printf("  %a + n * %a: %u of %u differ\n", value, step, mismatches, span);
  EXPECT(mismatches == 0);
}

// SRM6's flight numbers (weapons.zrd), with the shooter running along its path.
struct Missile {
  zwep::WeaponDef def;
  zwep::Projectile shot;
  zwep::HitState saved_hit_state = zwep::hit_state();
  Missile() {
    def.velocity = 400;
    def.acceleration = 40;
    def.range = 360;
    def.flags = zwep::kLockOn | zwep::kRandomDeviation | zwep::kExpires;
    shot.direction = {1, 0, 0};
    shot.base_velocity = {25, 0, 0};
    shot.velocity = {0, 0, 0};
    shot.speed = 25.0001f;
    shot.max_speed = 425;
    zwep::hit_state().dt = kDt;
  }
  ~Missile() { zwep::hit_state() = saved_hit_state; }
};

}  // namespace

TEST(physics_flight_jump_matches_every_sample) {
  // Every speed a straight shot ships with, at places all over a map.
  std::mt19937 random(1155);
  std::uniform_real_distribution<float> place(-8192.0f, 8192.0f);
  std::uniform_real_distribution<float> part(-1.0f, 1.0f);
  for (const float speed : {50.0f, 250.0f, 400.0f, 900.0f})
    for (int i = 0; i < 300; ++i)
      expect_same_as_loop(place(random), speed * part(random) * kDt, 70);
  expect_same_as_loop(0.0f, kDt, kLongestSpan);  // a shot's age
}

TEST(physics_flight_jump_settles_rounding_ties) {
  // Half the spacing of floats left over at each sum: the first two sums round
  // different ways, which a jump from only two of them got wrong.
  const float spacing = 0x1p-11f;  // between 4096 and 8192
  for (const float halves : {0.5f, 1.5f, 1000.5f, 2047.5f})
    for (const float start : {4096.0f, 4096.0f + spacing, -4096.0f - spacing, -8191.5f}) {
      expect_same_as_loop(start, halves * spacing, kLongestSpan);
      expect_same_as_loop(start, -halves * spacing, kLongestSpan);
    }
  // These start on the finer spacing below 4096: the tie is only settled by the
  // second sum after it, so two sums are not enough to know the step.
  expect_same_as_loop(0x1.fffffep+11f, 0x1.8p-11f, 100);
  expect_same_as_loop(0x1.fffffap+11f, 0x1.4p-10f, 100);
}

TEST(physics_flight_jump_crosses_zero_and_powers_of_two) {
  expect_same_as_loop(-100.0f, 13.333333f, 100);
  expect_same_as_loop(100.0f, -13.333333f, 100);
  expect_same_as_loop(-40.0f, 10.0f, 20);  // lands on zero exactly
  expect_same_as_loop(1023.99994f, 0.00006f, kLongestSpan);
  expect_same_as_loop(8192.0f, 1e-6f, 100);  // too small to move it
  expect_same_as_loop(3.75f, 0.0f, 100);
}

TEST(physics_flight_jump_work_does_not_follow_the_span) {
  uint32_t rounds = 0;
  physics_flight::add_repeatedly(-8000.0f, 1.0f, 100000, &rounds);
  EXPECT(rounds < 60);
  // A straight shot along one axis stays at zero on another.
  rounds = 0;
  EXPECT(physics_flight::add_repeatedly(0.0f, 0.0f, 100000, &rounds) == 0);
  EXPECT(rounds <= 1);
}

TEST(physics_flight_first_addition_is_the_one_that_reaches) {
  const float step = 400.0f * kDt;
  for (const float range : {30.0f, 330.0f, 810.0f}) {
    uint32_t looped = 0;
    float travelled = 0;
    while (travelled < range) {
      travelled = travelled + step;
      ++looped;
    }
    const auto is_reached = [range](float value) { return !(value < range); };
    EXPECT(physics_flight::first_addition_reaching(0.0f, step, is_reached) == looped);
  }
  const auto never = [](float) { return false; };
  EXPECT(physics_flight::first_addition_reaching(0.0f, step, never) ==
         physics_flight::kFarthestSample);
}

TEST(physics_flight_bound_covers_a_drifting_missile) {
  const uint32_t saved_seed = crt::msvc_rand_state();
  double closest = 0;  // the largest part of a bound any flight used
  for (uint32_t seed = 1; seed <= 200; ++seed) {
    crt::msvc_srand(seed);
    Missile missile;
    const zwep::Projectile start = missile.shot;
    for (uint32_t sample = 1; sample <= 60; ++sample) {
      zwep::Vec3f3 move{};
      zwep::step(&missile.def, &missile.shot, &move);
      zwep::Vec3f3& at = missile.shot.position;
      at = {at.x + move.x, at.y + move.y, at.z + move.z};
      const double moved = std::hypot(static_cast<double>(at.x), static_cast<double>(at.y),
                                      static_cast<double>(at.z));
      const double bound = physics_flight::farthest_move(missile.def, start, kDt, sample);
      EXPECT(moved < bound);
      EXPECT(missile.shot.travelled < bound);
      closest = std::max(closest, moved / bound);
    }
  }
  crt::msvc_srand(saved_seed);
  EXPECT(closest > 0.5);  // a bound far too wide would pass and wake every sample
}

TEST(physics_flight_bound_covers_a_straight_shot) {
  zwep::WeaponDef def;
  zwep::Projectile shot;
  shot.position = {8000, 100, -8000};
  shot.velocity = {380, 5, 310};  // the shooter's speed added to the weapon's 400
  shot.speed = shot.max_speed = 400;
  const float step = std::sqrt(380.0f * 380.0f + 5.0f * 5.0f + 310.0f * 310.0f) * kDt;
  for (const uint32_t samples : {1u, 10u, 61u}) {
    const double bound = physics_flight::farthest_move(def, shot, kDt, samples);
    EXPECT(bound > samples * static_cast<double>(step));
    EXPECT(bound < samples * static_cast<double>(step) * 1.01 + 0.01);
    // One sample either side of the edge.
    EXPECT(physics_flight::samples_within(def, shot, kDt, bound) == samples - 1);
    EXPECT(physics_flight::samples_within(def, shot, kDt, bound * 1.0001) == samples);
  }
  EXPECT(physics_flight::samples_within(def, shot, kDt, 0.0) == 0);
}
