#include "mech3/blast.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "gamez/zclass/class.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_ddd3d.h"

namespace mech3 {
namespace {

// Sizes are in units of the blast's radius R: the original blast sprite's
// half width, which the game scales to what is exploding. R is kept within
// these bounds so a stray report cannot fill the screen or vanish.
constexpr float kMinRadius = 2.0f;
constexpr float kMaxRadius = 40.0f;

// Everything that adds light is scaled by this. The owner found the original
// fireball far too bright (#882, #892, which halved it); a fireball is many
// overlapping puffs, so each stays well under full brightness. 0.45 was first
// tried; on 2026-12-09 the owner asked for all fire and explosions a little
// brighter again, and this went up with them (about 1.35 times).
constexpr float kFireBrightness = 0.6f;

// The world's up direction (+Y; zeff_anim_events.cpp's ground checks).
constexpr float kUp[3] = {0.0f, 1.0f, 0.0f};

// Gravity on sparks, in world units (metres) per second squared.
constexpr float kGravity = 12.0f;

// Each layer's particles draw their random numbers from their own range of
// indices, so changing one layer's count leaves the others' looks alone.
constexpr std::uint64_t kFlashSalt = 1, kFireballSalt = 2, kSparkSalt = 3, kSmokeSalt = 4,
                        kDustSalt = 5, kSecondarySalt = 6, kMushroomSalt = 40;

// A repeatable random number in [0, 1) for one blast, layer, particle and
// purpose (splitmix64's finaliser). The same blast always looks the same.
float random01(std::uint64_t blast_id, std::uint64_t salt, int index, int purpose) {
  std::uint64_t x = blast_id * 0x9E3779B97F4A7C15ULL;
  x ^= salt * 0xBF58476D1CE4E5B9ULL + static_cast<std::uint64_t>(index) * 0x94D049BB133111EBULL +
       static_cast<std::uint64_t>(purpose);
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= x >> 31;
  return static_cast<float>(x >> 40) / static_cast<float>(1ULL << 24);
}

float lerp(float a, float b, float t) { return a + (b - a) * t; }

// A random direction, as a unit vector.
void random_direction(std::uint64_t id, std::uint64_t salt, int index, float out[3]) {
  const float z = random01(id, salt, index, 10) * 2.0f - 1.0f;
  const float angle = random01(id, salt, index, 11) * 6.2831853f;
  const float ring = std::sqrt(std::max(0.0f, 1.0f - z * z));
  out[0] = ring * std::cos(angle);
  out[1] = z;
  out[2] = ring * std::sin(angle);
}

// How far something launched at speed 1 has travelled after `t` seconds
// against drag `k` (velocity falling as e^-kt): (1 - e^-kt) / k.
float dragged_distance(float t, float k) { return (1.0f - std::exp(-k * t)) / k; }

std::uint32_t pack_colour(float red, float green, float blue, float alpha) {
  auto channel = [](float value) {
    return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
  };
  return channel(alpha) << 24 | channel(red) << 16 | channel(green) << 8 | channel(blue);
}

// The particle's age as the specular red channel, for the shader's noise to
// drift with; alpha stays 0xff, which means no fog (clip_and_project).
std::uint32_t pack_age(float age_fraction) {
  return 0xff000000u | pack_colour(age_fraction, 0.0f, 0.0f, 0.0f);
}

// A square facing the camera, `half_size` world units from its centre to an
// edge, turned by `angle` (radians) on screen so puffs do not all show their
// noise the same way up. UVs: u = u_base + 0..1, v = seed * 2 + 0..1.
bool camera_square(const FlameView& view, const float centre[3], float half_size, float angle,
                   float u_base, int seed, FlameFan& out, float& depth) {
  const ViewVertex middle = to_view(view, centre, 0, 0);
  const float c = std::cos(angle) * half_size, s = std::sin(angle) * half_size;
  const float corner_x[4] = {-1, 1, 1, -1}, corner_y[4] = {-1, -1, 1, 1};
  const float corner_u[4] = {0, 1, 1, 0}, corner_v[4] = {0, 0, 1, 1};
  const float v_base = static_cast<float>(seed) * 2.0f;
  ViewVertex quad[4];
  for (int i = 0; i < 4; ++i) {
    quad[i] = middle;
    const float offset_x = corner_x[i] * c - corner_y[i] * s;
    const float offset_y = corner_x[i] * s + corner_y[i] * c;
    quad[i].p[0] += offset_x * view.fx_near;
    quad[i].p[1] += offset_y * view.fy_near;
    quad[i].u = u_base + corner_u[i];
    quad[i].v = v_base + corner_v[i];
  }
  depth = middle.p[2];
  return clip_and_project(quad, view, out);
}

// A spark: a thin strip from `head` back to `tail`, turned to face the
// camera. The sideways direction is worked out in true view space (the
// projection scales undone), where the camera sits at the origin.
bool camera_streak(const FlameView& view, const float head[3], const float tail[3], float half_width,
                   int seed, FlameFan& out, float& depth) {
  const ViewVertex h = to_view(view, head, 0, 0), t = to_view(view, tail, 0, 0);
  const float scale[3] = {view.fx_near, view.fy_near, view.z_scale};
  float head_true[3], tail_true[3];
  for (int c = 0; c < 3; ++c) {
    head_true[c] = h.p[c] / scale[c];
    tail_true[c] = t.p[c] / scale[c];
  }
  const float along[3] = {head_true[0] - tail_true[0], head_true[1] - tail_true[1],
                          head_true[2] - tail_true[2]};
  // Perpendicular to the streak and to the line of sight.
  float side[3] = {along[1] * head_true[2] - along[2] * head_true[1],
                   along[2] * head_true[0] - along[0] * head_true[2],
                   along[0] * head_true[1] - along[1] * head_true[0]};
  const float length = std::sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
  if (!(length > 1e-6f)) return false;  // seen end on
  for (float& value : side) value = value / length * half_width;
  const float v_base = static_cast<float>(seed) * 2.0f;
  const float* ends[2] = {head_true, tail_true};
  const float end_v[2] = {0.0f, 1.0f};  // the shader fades the streak towards its tail
  ViewVertex quad[4];
  for (int i = 0; i < 4; ++i) {
    const float* end = ends[i < 2 ? 0 : 1];
    const float sign = (i == 0 || i == 3) ? -1.0f : 1.0f;
    for (int c = 0; c < 3; ++c) quad[i].p[c] = (end[c] + side[c] * sign) * scale[c];
    quad[i].u = kBlastSparkU + (sign < 0 ? 0.0f : 1.0f);
    quad[i].v = v_base + end_v[i < 2 ? 0 : 1];
  }
  depth = h.p[2];
  return clip_and_project(quad, view, out);
}

void colour_fan(FlameFan& fan, std::uint32_t diffuse, std::uint32_t specular) {
  for (int i = 0; i < fan.count; ++i) {
    fan.v[i].diffuse = diffuse;
    fan.v[i].specular = specular;
  }
}

// A flipbook frame on a square facing the camera, `half_size` world units from
// its centre to an edge and kept upright: the top of the frame towards where
// the world's up points on screen. `push` moves it that many metres further
// from the camera, which settles the drawing order of a blast's overlapping
// sheets (the transparent queue sorts by depth). `mirror` flips it left to
// right, so two blasts of one sheet do not look the same.
// `width` narrows (below 1) or widens the frame across the screen; its height
// stays 2 x half_size.
bool camera_sheet(const FlameView& view, const float centre[3], float half_size, float push,
                  bool mirror, platform::BlastSheet sheet, const SheetFrame& frame, FlameFan& out,
                  float& depth, float width = 1.0f) {
  ViewVertex middle = to_view(view, centre, 0, 0);
  // Which way the world's up runs on screen here: the sign of the screen y
  // step from the centre to a point above it, both where they really are
  // (before the push, which would flip it off the screen's middle).
  const float above[3] = {centre[0] + kUp[0], centre[1] + kUp[1], centre[2] + kUp[2]};
  const ViewVertex top = to_view(view, above, 0, 0);
  if (!(middle.p[2] > 0.0f) || !(top.p[2] > 0.0f)) return false;
  const float up_step = top.p[1] / top.p[2] - middle.p[1] / middle.p[2];
  middle.p[2] += push * view.z_scale;
  if (!(middle.p[2] > 0.0f)) return false;
  const float up_sign = up_step < 0.0f ? -1.0f : 1.0f;
  const auto& info = platform::blast_sheet_info(sheet);
  const int column = frame.frame % platform::kBlastSheetColumns;
  const int row = frame.frame / platform::kBlastSheetColumns;
  const float corner_x[4] = {-1, 1, 1, -1}, corner_y[4] = {-1, -1, 1, 1};
  ViewVertex quad[4];
  for (int i = 0; i < 4; ++i) {
    quad[i] = middle;
    quad[i].p[0] += corner_x[i] * half_size * width * view.fx_near;
    quad[i].p[1] += corner_y[i] * half_size * view.fy_near;
    // A corner on the screen's up side shows the frame's top edge (v 0).
    const bool upper = corner_y[i] * view.fy_near * up_sign > 0.0f;
    const bool left = (corner_x[i] < 0.0f) != mirror;
    quad[i].u = kBlastSheetU + (static_cast<float>(column) + (left ? 0.0f : 1.0f)) /
                                   static_cast<float>(platform::kBlastSheetColumns);
    quad[i].v = (static_cast<float>(row) + (upper ? 0.0f : 1.0f)) / static_cast<float>(info.rows);
  }
  depth = middle.p[2];
  return clip_and_project(quad, view, out);
}

// The specular colour that tells the shader how to blend a frame towards the
// next: green the amount, blue where the next frame is (0 along the row, 0.5
// the next row's first, 1 back to the first frame of a loop). Alpha 0xff
// means no fog.
std::uint32_t pack_frame_blend(platform::BlastSheet sheet, const SheetFrame& frame) {
  const auto& info = platform::blast_sheet_info(sheet);
  const bool last = frame.frame == info.frames - 1;
  const bool row_end = frame.frame % platform::kBlastSheetColumns == platform::kBlastSheetColumns - 1;
  const float where = last ? 1.0f : row_end ? 0.5f : 0.0f;
  return 0xff000000u | pack_colour(0.0f, frame.blend, where, 0.0f);
}

// The fire's colour as it cools: white-yellow, then orange, then a deep red.
void fire_colour(float age_fraction, float out[3]) {
  const float hot[3] = {1.0f, 0.93f, 0.72f}, warm[3] = {1.0f, 0.52f, 0.14f},
              cool[3] = {0.45f, 0.10f, 0.03f};
  const float first_stage = 0.3f;
  for (int c = 0; c < 3; ++c) {
    out[c] = age_fraction < first_stage
                 ? lerp(hot[c], warm[c], age_fraction / first_stage)
                 : lerp(warm[c], cool[c], (age_fraction - first_stage) / (1.0f - first_stage));
  }
}

float smoothstep(float edge0, float edge1, float x) {
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

class Collector {
 public:
  Collector(const FlameView& view, std::vector<BlastParticle>& out) : view_(view), out_(out) {}

  void square(const float centre[3], float half_size, float angle, platform::EffectSpriteKind kind,
              float u_base, int seed, std::uint32_t diffuse, float age_fraction) {
    BlastParticle particle;
    if (!camera_square(view_, centre, half_size, angle, u_base, seed & 255, particle.fan, particle.depth))
      return;
    colour_fan(particle.fan, diffuse, pack_age(age_fraction));
    particle.kind = kind;
    out_.push_back(particle);
  }

  // A puff of fire: added light of this colour and brightness.
  void fire(const float centre[3], float half_size, float angle, int seed, const float colour[3],
            float brightness, float age_fraction) {
    if (!(brightness > 0.002f)) return;
    square(centre, half_size, angle, platform::EffectSpriteKind::BlastFire, kBlastFireU, seed,
           pack_colour(colour[0] * brightness, colour[1] * brightness, colour[2] * brightness, 1.0f),
           age_fraction);
  }

  // A puff of smoke or dust: darkens what is behind it towards its colour by
  // its opacity.
  void smoke(const float centre[3], float half_size, float angle, int seed, const float colour[3],
             float opacity, float age_fraction) {
    if (!(opacity > 0.004f)) return;
    square(centre, half_size, angle, platform::EffectSpriteKind::BlastSmoke, kBlastSmokeU, seed,
           pack_colour(colour[0], colour[1], colour[2], opacity), age_fraction);
  }

  // A frame of a flipbook sheet: drawn in the sheet's own colours, faded by
  // `opacity`.
  void sheet(platform::BlastSheet sheet, const SheetFrame& frame, const float centre[3], float half_size,
             float push, bool mirror, float opacity, float width = 1.0f) {
    if (!(opacity > 0.004f)) return;
    BlastParticle particle;
    if (!camera_sheet(view_, centre, half_size, push, mirror, sheet, frame, particle.fan, particle.depth, width))
      return;
    colour_fan(particle.fan, pack_colour(1.0f, 1.0f, 1.0f, opacity), pack_frame_blend(sheet, frame));
    particle.kind = platform::EffectSpriteKind::BlastSheet;
    particle.sheet = static_cast<std::uint8_t>(sheet);
    out_.push_back(particle);
  }

  void streak(const float head[3], const float tail[3], float half_width, int seed,
              std::uint32_t diffuse, float age_fraction) {
    BlastParticle particle;
    if (!camera_streak(view_, head, tail, half_width, seed & 255, particle.fan, particle.depth)) return;
    colour_fan(particle.fan, diffuse, pack_age(age_fraction));
    particle.kind = platform::EffectSpriteKind::BlastFire;
    out_.push_back(particle);
  }

 private:
  const FlameView& view_;
  std::vector<BlastParticle>& out_;
};

// How one type of blast looks. Sizes are in units of the blast's radius R and
// speeds in R per second; times are in seconds.
struct Style {
  // The first instant's flash.
  float flash_size, flash_life;
  float flash_colour[3];
  // The fireball's puffs.
  int fireball_puffs;
  float fireball_speed_min, fireball_speed_max, fireball_life_min, fireball_life_max;
  // Smaller explosions going off around it after the first.
  int secondary_blasts;
  // Sparks thrown out.
  int sparks;
  float spark_speed_min, spark_speed_max;
  // Smoke rising after the fire.
  int smoke_puffs;
  float smoke_life_min, smoke_life_max, smoke_grey_min, smoke_grey_max, smoke_opacity, smoke_rise;
  // The ring of dust kicked up along the ground.
  int dust_puffs;
  float dust_reach, dust_opacity;
  float dust_colour[3];
  // A mushroom cloud over everything else: the reactor going critical.
  bool mushroom;
};

const Style& style_for(BlastType type) {
  // The first blast's look, for a blast sprite with nothing to say what it is.
  static const Style kGeneral = {1.4f, 0.3f, {1.0f, 0.92f, 0.70f},
                                 26, 2.0f, 4.0f, 1.0f, 1.7f, 0,
                                 36, 5.0f, 11.0f,
                                 20, 5.0f, 8.0f, 0.20f, 0.27f, 0.45f, 1.0f,
                                 14, 3.0f, 0.45f, {0.42f, 0.36f, 0.28f}, false};
  // An arm or leg blown off: small, short, no dust ring.
  static const Style kComponent = {1.0f, 0.25f, {1.0f, 0.92f, 0.70f},
                                   12, 1.5f, 3.0f, 0.8f, 1.3f, 0,
                                   20, 4.0f, 9.0f,
                                   8, 3.5f, 5.5f, 0.22f, 0.28f, 0.4f, 0.9f,
                                   0, 0.0f, 0.0f, {0.42f, 0.36f, 0.28f}, false};
  // A vehicle: a fast, sharp fireball with a burst of debris-like sparks, a
  // fuel tank's second bang, and black oily smoke.
  static const Style kVehicle = {1.5f, 0.25f, {1.0f, 0.90f, 0.65f},
                                 20, 3.0f, 5.5f, 0.7f, 1.2f, 1,
                                 55, 7.0f, 15.0f,
                                 16, 6.0f, 9.0f, 0.12f, 0.16f, 0.55f, 1.2f,
                                 10, 2.5f, 0.4f, {0.40f, 0.35f, 0.28f}, false};
  // A building, turret or target: a slower fireball, a wide ring of dust and
  // light grey smoke, like concrete dust.
  static const Style kStructure = {1.3f, 0.3f, {1.0f, 0.92f, 0.70f},
                                   20, 2.0f, 3.5f, 1.0f, 1.6f, 0,
                                   24, 4.0f, 9.0f,
                                   18, 6.0f, 9.0f, 0.42f, 0.50f, 0.45f, 0.7f,
                                   24, 4.5f, 0.55f, {0.50f, 0.47f, 0.42f}, false};
  // A mech falling dead: the first blast, then smaller ones going off as it
  // goes down, and more smoke.
  static const Style kMechFall = {1.4f, 0.3f, {1.0f, 0.92f, 0.70f},
                                  26, 2.0f, 4.0f, 1.0f, 1.7f, 3,
                                  40, 5.0f, 11.0f,
                                  22, 6.0f, 9.0f, 0.17f, 0.23f, 0.5f, 1.0f,
                                  14, 3.0f, 0.45f, {0.42f, 0.36f, 0.28f}, false};
  // A mech whose reactor goes critical: a blinding blue-white flash, a ground
  // shock ring and a mushroom cloud (add_mushroom) instead of a plain fireball.
  static const Style kReactor = {3.0f, 0.5f, {0.85f, 0.92f, 1.0f},
                                 0, 0.0f, 0.0f, 0.0f, 0.0f, 0,
                                 60, 8.0f, 16.0f,
                                 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 28, 6.0f, 0.55f, {0.45f, 0.40f, 0.34f}, true};
  switch (type) {
    case BlastType::Component: return kComponent;
    case BlastType::Vehicle: return kVehicle;
    case BlastType::Structure: return kStructure;
    case BlastType::MechFall: return kMechFall;
    case BlastType::MechBlast: return kReactor;
    case BlastType::Sprite:
    case BlastType::None: break;
  }
  return kGeneral;
}

// The first instant: one large puff that swells and is gone.
void add_flash(const platform::Blast& b, float radius, float t, const Style& style, Collector& out) {
  if (t >= style.flash_life) return;
  const float age = t / style.flash_life;
  const float fade = (1.0f - age) * (1.0f - age);
  const float half_size = radius * style.flash_size * lerp(1.0f, 1.45f, age);
  out.fire(b.position, half_size, random01(b.id, kFlashSalt, 0, 0) * 6.28f, 0, style.flash_colour,
           kFireBrightness * 1.4f * fade, age);
}

// The fireball: `puffs` puffs thrown outward and a little upward from
// `centre`, slowing against the air and rising as they burn, growing and
// cooling from white to deep red. `salt` keeps a secondary blast's random
// numbers apart from the first's.
void add_fireball(const platform::Blast& b, const float centre[3], float radius, float t, const Style& style,
                  int puffs, std::uint64_t salt, Collector& out) {
  for (int i = 0; i < puffs; ++i) {
    const float delay = random01(b.id, salt, i, 0) * 0.1f;
    const float life = lerp(style.fireball_life_min, style.fireball_life_max, random01(b.id, salt, i, 1));
    const float age_time = t - delay;
    if (age_time < 0.0f || age_time >= life) continue;
    const float age = age_time / life;
    float direction[3];
    random_direction(b.id, salt, i, direction);
    // Mostly sideways and up: a blast on the ground does not dig downward.
    direction[1] = std::fabs(direction[1]) * 0.8f + 0.1f;
    const float speed =
        radius * lerp(style.fireball_speed_min, style.fireball_speed_max, random01(b.id, salt, i, 2));
    const float travelled = speed * dragged_distance(age_time, 3.5f);
    const float rise = radius * 0.35f * age_time;
    float at[3];
    for (int c = 0; c < 3; ++c) at[c] = centre[c] + direction[c] * travelled + kUp[c] * rise;
    const float growth = 0.6f + 1.6f * (1.0f - std::exp(-2.5f * age_time));
    const float half_size = radius * lerp(0.35f, 0.55f, random01(b.id, salt, i, 3)) * growth;
    float colour[3];
    fire_colour(age, colour);
    const float spin = (random01(b.id, salt, i, 4) - 0.5f) * 1.5f;
    const float angle = random01(b.id, salt, i, 5) * 6.28f + spin * age_time;
    out.fire(at, half_size, angle, i + 1, colour, kFireBrightness * std::pow(1.0f - age, 1.6f), age);
  }
}

// Smaller explosions going off around the first: a mech's ammunition and
// systems cooking off as it falls, a vehicle's fuel tank.
void add_secondary_blasts(const platform::Blast& b, float radius, float t, const Style& style, Collector& out) {
  for (int k = 0; k < style.secondary_blasts; ++k) {
    const float delay = 0.35f + 0.4f * static_cast<float>(k) + 0.15f * random01(b.id, kSecondarySalt, k, 0);
    if (t < delay) continue;
    float offset[3];
    random_direction(b.id, kSecondarySalt, k, offset);
    offset[1] = std::fabs(offset[1]) * 0.5f;
    float centre[3];
    for (int c = 0; c < 3; ++c) centre[c] = b.position[c] + offset[c] * radius * 0.8f;
    const float small_radius = radius * lerp(0.4f, 0.6f, random01(b.id, kSecondarySalt, k, 1));
    add_fireball(b, centre, small_radius, t - delay, style, 10, kSecondarySalt + 16 + k, out);
  }
}

// Sparks and embers: thrown fast in every direction (more upward), slowed by
// the air and pulled down by gravity, drawn as short streaks along their path.
void add_sparks(const platform::Blast& b, float radius, float t, const Style& style, Collector& out) {
  constexpr float kDrag = 1.2f;
  constexpr float kStreakSeconds = 0.05f;  // how far back along its path a streak reaches
  for (int i = 0; i < style.sparks; ++i) {
    const float life = lerp(0.5f, 1.2f, random01(b.id, kSparkSalt, i, 0));
    if (t >= life) continue;
    const float age = t / life;
    float direction[3];
    random_direction(b.id, kSparkSalt, i, direction);
    direction[1] = direction[1] * 0.6f + 0.4f;
    const float speed = radius * lerp(style.spark_speed_min, style.spark_speed_max, random01(b.id, kSparkSalt, i, 1));
    const float slowed = std::exp(-kDrag * t);
    // With linear drag k, a fall from rest covers g (t / k - (1 - e^-kt) / k^2).
    const float fall = kGravity * (t / kDrag - (1.0f - slowed) / (kDrag * kDrag));
    const float travelled = speed * dragged_distance(t, kDrag);
    float head[3], velocity[3], tail[3];
    for (int c = 0; c < 3; ++c) {
      head[c] = b.position[c] + direction[c] * travelled - kUp[c] * fall;
      velocity[c] = direction[c] * speed * slowed - kUp[c] * kGravity * (1.0f - slowed) / kDrag;
      tail[c] = head[c] - velocity[c] * kStreakSeconds;
    }
    const float half_width = std::max(0.05f, radius * 0.03f);
    const float brightness = kFireBrightness * 1.6f * (1.0f - age);
    out.streak(head, tail, half_width, i + 64,
               pack_colour(1.0f * brightness, 0.78f * brightness, 0.45f * brightness, 1.0f), age);
  }
}

// How solid a smoke puff is over its life: it thickens in a third of a
// second, holds while it rises, then thins slowly away over its last 70%
// instead of fading from the start (owner, 2026-12-09: it should float up
// and thin out).
float smoke_opacity(float age_time, float age) {
  return std::min(1.0f, age_time / 0.3f) * (1.0f - smoothstep(0.3f, 1.0f, age));
}

// The fire's glow on smoke from below: a faint warm light-adding puff over the
// smoke puff while the fire burns (adding light, so its drawing order does not
// matter, like the smoke's).
void add_underglow(const float centre[3], float half_size, float angle, int seed, float glow, float age,
                   Collector& out) {
  const float warm[3] = {1.0f, 0.42f, 0.12f};
  out.fire(centre, half_size * 0.8f, angle, seed, warm, kFireBrightness * 0.35f * glow, age);
}

// Smoke: dark puffs that appear as the fireball fades. Warm air carries them
// up faster and faster while they spread and thin out, so the cloud lifts off
// and breaks into wisps (the shader erodes each puff more as it ages).
void add_smoke(const platform::Blast& b, float radius, float t, const Style& style, Collector& out) {
  // Half again as many puffs as the style's count, each smaller, for a
  // cloud with a ragged outline.
  const int puffs = style.smoke_puffs + style.smoke_puffs / 2;
  for (int i = 0; i < puffs; ++i) {
    const float delay = lerp(0.12f, 0.5f, random01(b.id, kSmokeSalt, i, 0));
    const float life = lerp(style.smoke_life_min, style.smoke_life_max, random01(b.id, kSmokeSalt, i, 1));
    const float age_time = t - delay;
    if (age_time < 0.0f || age_time >= life) continue;
    const float age = age_time / life;
    float offset[3];
    random_direction(b.id, kSmokeSalt, i, offset);
    const float start_distance = radius * 0.35f * random01(b.id, kSmokeSalt, i, 2);
    float drift[3];
    random_direction(b.id, kSmokeSalt, i + 1000, drift);
    drift[1] = 0.0f;
    // Rising: a starting speed and a steady upward push (buoyancy), so the
    // smoke speeds up as it climbs; spreading sideways slows against the air.
    // Speeds differ a lot between puffs, so the cloud stretches into a rising
    // column instead of staying a ball.
    const float rise_speed = radius * style.smoke_rise * lerp(0.35f, 1.6f, random01(b.id, kSmokeSalt, i, 3));
    const float buoyancy = radius * style.smoke_rise * lerp(0.25f, 0.45f, random01(b.id, kSmokeSalt, i, 7));
    const float rise = rise_speed * age_time + 0.5f * buoyancy * age_time * age_time;
    const float spread = radius * 0.6f * dragged_distance(age_time, 0.5f);
    float centre[3];
    for (int c = 0; c < 3; ++c)
      centre[c] = b.position[c] + offset[c] * start_distance + kUp[c] * rise + drift[c] * spread;
    const float growth = 1.0f + 3.0f * (1.0f - std::exp(-0.5f * age_time));
    const float half_size = radius * lerp(0.35f, 0.6f, random01(b.id, kSmokeSalt, i, 4)) * growth;
    // One grey for the whole blast: puffs of one colour blend alike whichever
    // is drawn first (see frame_renderer's blast smoke).
    const float grey = lerp(style.smoke_grey_min, style.smoke_grey_max, random01(b.id, kSmokeSalt, 0, 5));
    const float colour[3] = {grey, grey * 0.97f, grey * 0.94f};
    const float angle = random01(b.id, kSmokeSalt, i, 6) * 6.28f + 0.2f * age_time;
    out.smoke(centre, half_size, angle, i + 128, colour, style.smoke_opacity * smoke_opacity(age_time, age), age);
    // The fire's glow on the smoke's underside fades out over its first 1.2 s.
    const float glow = std::max(0.0f, 1.0f - age_time / 1.2f);
    if (glow > 0.0f) add_underglow(centre, half_size, angle, i + 160, glow, age, out);
  }
}

// The shockwave's dust: a ring of puffs racing out along the ground below the
// blast and settling.
void add_dust(const platform::Blast& b, float radius, float t, const Style& style, Collector& out) {
  for (int i = 0; i < style.dust_puffs; ++i) {
    const float life = lerp(1.8f, 2.6f, random01(b.id, kDustSalt, i, 0));
    if (t >= life) continue;
    const float age = t / life;
    const float angle = (static_cast<float>(i) + random01(b.id, kDustSalt, i, 1) * 0.6f) /
                        static_cast<float>(style.dust_puffs) * 6.2831853f;
    const float distance = radius * (0.3f + style.dust_reach * (1.0f - std::exp(-3.0f * t)));
    // The sprite floats about half its size above whatever exploded.
    const float centre[3] = {b.position[0] + std::cos(angle) * distance,
                             b.position[1] - radius * 0.6f,
                             b.position[2] + std::sin(angle) * distance};
    const float half_size = radius * 0.4f * (1.0f + 1.5f * (1.0f - std::exp(-2.0f * t)));
    const float opacity = style.dust_opacity * std::min(1.0f, t / 0.08f) * (1.0f - smoothstep(0.4f, 1.0f, age));
    out.smoke(centre, half_size, random01(b.id, kDustSalt, i, 2) * 6.28f, i + 192, style.dust_colour, opacity, age);
  }
}

// The reactor going critical: a mushroom cloud, after the explosion tutorial
// the owner shared on 2026-12-09 (two emitters, a rising cap and a smoky base;
// the fire's heat short so smoke soon carries the shape; colour from heat).
// A ring-shaped cap of puffs rises and widens, rolling outward over its top;
// a column of puffs carries smoke up into it; fire shows in the first second
// and a half and then the cloud is smoke.
void add_mushroom(const platform::Blast& b, float radius, float t, Collector& out) {
  constexpr int kCapPuffs = 40, kStemPuffs = 16, kSkirtPuffs = 12;
  constexpr float kFireSeconds = 1.6f;  // the tutorial's short heat
  // One colour for all the cloud's smoke, so its puffs blend alike in any order.
  static constexpr float kCloudColour[3] = {0.24f, 0.23f, 0.21f};
  const float height = radius * 4.5f * (1.0f - std::exp(-0.6f * t));
  const float ring = radius * (0.6f + 1.4f * (1.0f - std::exp(-0.8f * t)));
  const float tube = ring * 0.45f;
  const float heat = std::clamp(t / kFireSeconds, 0.0f, 1.0f);
  float fire_tint[3];
  fire_colour(heat, fire_tint);
  const float fire_brightness = kFireBrightness * 1.2f * (1.0f - smoothstep(0.0f, kFireSeconds, t));
  const float cloud = smoothstep(0.6f, 2.0f, t) * (1.0f - smoothstep(6.0f, 11.0f, t));
  const float age = t / kBlastLifetime;
  // The cap: puffs around a ring, each rolling round the ring's tube, up the
  // inside and out over the top, as hot air does.
  for (int i = 0; i < kCapPuffs; ++i) {
    const float around = (static_cast<float>(i) + random01(b.id, kMushroomSalt, i, 0) * 0.7f) /
                         static_cast<float>(kCapPuffs) * 6.2831853f;
    const float roll = random01(b.id, kMushroomSalt, i, 1) * 6.2831853f + 0.9f * t;
    const float reach = ring + tube * std::cos(roll);
    const float centre[3] = {b.position[0] + std::cos(around) * reach,
                             b.position[1] + height + tube * std::sin(roll),
                             b.position[2] + std::sin(around) * reach};
    const float half_size = ring * 0.38f * lerp(0.8f, 1.2f, random01(b.id, kMushroomSalt, i, 2));
    const float angle = random01(b.id, kMushroomSalt, i, 3) * 6.28f + 0.15f * t;
    out.fire(centre, half_size, angle, i + 1, fire_tint, fire_brightness, heat);
    out.smoke(centre, half_size * 1.1f, angle, i + 128, kCloudColour, 0.55f * cloud, age);
  }
  // The stem: puffs climbing from the ground into the cap, fading in at the
  // bottom and into the cap at the top, so the column looks continuous.
  for (int i = 0; i < kStemPuffs; ++i) {
    const float along = std::fmod(static_cast<float>(i) / kStemPuffs + 0.25f * t, 1.0f);
    const float wobble = random01(b.id, kMushroomSalt + 1, i, 0) * 6.2831853f;
    const float centre[3] = {b.position[0] + std::cos(wobble) * radius * 0.25f,
                             b.position[1] - radius * 0.6f + (height + radius * 0.6f) * along,
                             b.position[2] + std::sin(wobble) * radius * 0.25f};
    const float half_size = radius * lerp(0.45f, 0.6f, random01(b.id, kMushroomSalt + 1, i, 1)) * (0.7f + 0.6f * along);
    const float ends = std::sin(along * 3.14159265f);
    const float angle = wobble + 0.2f * t;
    out.fire(centre, half_size, angle, i + 64, fire_tint, fire_brightness * ends * (1.0f - along), heat);
    out.smoke(centre, half_size, angle, i + 192, kCloudColour, 0.45f * cloud * ends, age);
  }
  // The skirt: low smoke spreading along the ground around the base.
  for (int i = 0; i < kSkirtPuffs; ++i) {
    const float around = static_cast<float>(i) / kSkirtPuffs * 6.2831853f;
    const float distance = radius * (0.5f + 2.5f * (1.0f - std::exp(-0.5f * t)));
    const float centre[3] = {b.position[0] + std::cos(around) * distance, b.position[1] - radius * 0.5f,
                             b.position[2] + std::sin(around) * distance};
    const float half_size = radius * 0.8f * (1.0f + 0.8f * (1.0f - std::exp(-0.4f * t)));
    out.smoke(centre, half_size, around + 0.1f * t, i + 224, kCloudColour, 0.4f * cloud, age);
  }
}

// --- Blasts drawn with the explosion flipbook sheets (platform/blast_sheets.h).
// Each part of a blast is one sheet playing from a start time: a fireball, the
// smoke after it, dust, flames left burning. Sizes are in units of the blast's
// radius R, times in seconds after the blast started.

// Which part of a blast a clip is: its random numbers and its drawing order.
// A larger push draws it further back, so smoke and dust stay behind the fire.
enum class SheetPart { Fireball, SecondFireball, Smoke, Wisp, Flames, Dust };
float push_for(SheetPart part) {
  switch (part) {
    case SheetPart::SecondFireball: return -0.3f;
    case SheetPart::Fireball: return 0.0f;
    case SheetPart::Flames: return 0.4f;
    case SheetPart::Wisp: return 1.0f;
    case SheetPart::Smoke: return 1.3f;
    case SheetPart::Dust: return 2.0f;
  }
  return 0.0f;
}
constexpr std::uint64_t kSheetSalt = 64;

// A wreck left burning (Render3D::burning_fires): the looping flames sheet
// with pale smoke rising over it, in place of the original fire sprite
// (owner, 2026-12-13). Its size R is the sprite's radius times this, kept
// within the bounds; the flames and plume are then sized in R like a blast's.
constexpr float kWreckFirePerSpriteRadius = 1.6f;
constexpr float kMinWreckFireRadius = 4.0f;
constexpr float kMaxWreckFireRadius = 10.0f;
constexpr float kWreckFlameSize = 0.75f;
constexpr std::uint64_t kWreckFireSalt = 96;
// A new fire fades in over this long rather than popping in.
constexpr float kWreckFireFadeIn = 0.5f;

// The frame's centre for a clip standing on the ground, given the point on the
// ground below it: its frames sit on the bottom edge, inside the 6% margin the
// sheets keep empty.
constexpr float kSheetGroundLift = 0.88f;

// Where the ground is under a blast. The game places the blast where the
// object was, about 0.6 R above the ground for the original blast sprite.
float ground_under(const platform::Blast& b, float radius) { return b.position[1] - radius * 0.6f; }

// The fireball sheets open at about half their full size, so drawn as they
// are a blast pops into view. Their first 0.3 s swells them from a third of
// their size instead, easing out, so the fire bursts from a point. Smoke and
// the looping flames keep their size.
float ignition_scale(platform::BlastSheet sheet, float clip_seconds) {
  const auto& info = platform::blast_sheet_info(sheet);
  if (!info.fire || info.loops) return 1.0f;
  const float progress = std::clamp(clip_seconds / 0.3f, 0.0f, 1.0f);
  const float eased = 1.0f - (1.0f - progress) * (1.0f - progress) * (1.0f - progress);
  return 0.35f + 0.65f * eased;
}

// 0 at `start`, rising to 1 over `seconds`: smoke thickening out of the fire
// rather than appearing at once.
float fade_in(float t, float start, float seconds) {
  return std::clamp((t - start) / seconds, 0.0f, 1.0f);
}

// A burning fire's smoke: plumes this many times the flames' size, at this
// opacity; a blast's start this long before its own flames would have gone
// out.
constexpr float kPlumePerFlame = 1.9f;
constexpr float kPlumeOpacity = 0.7f;
constexpr float kPlumeLead = 3.0f;
// A fallen mech's flames (SheetBlast::burn_from_torso): this wide for their
// height, their foot this far (in flame heights) under the torso's middle,
// and drawn this many metres nearer the camera than the torso.
constexpr float kTorsoFlameWidth = 0.35f;
constexpr float kTorsoFlameSink = 0.15f;
constexpr float kTorsoFlamePush = -3.0f;

class SheetBlast {
 public:
  // `ground` is the height of the ground under the blast: the clips that
  // stand on the ground stand there.
  SheetBlast(const platform::Blast& b, float radius, float t, float ground, Collector& out)
      : b_(b), radius_(radius), t_(t), ground_(ground), out_(out) {}
  float ground() const { return ground_; }
  // The wreck is still burning in the game (Render3D::burning_fires): its
  // flames keep going past their end, with smoke rising over them.
  void keep_burning(bool burning) { keep_burning_ = burning; }

  // `sheet` playing from `start`, centred on `centre`, faded by `opacity`.
  void play(platform::BlastSheet sheet, SheetPart part, float start, const float centre[3], float size,
            float opacity = 1.0f) {
    draw(sheet, part, start, centre, size * ignition_scale(sheet, t_ - start), opacity);
  }

  // `sheet` at `clip_seconds` into its clip, for a clip played at a changing
  // speed instead of from a start time.
  void play_clip(platform::BlastSheet sheet, SheetPart part, float clip_seconds, const float centre[3],
                 float size, float opacity = 1.0f) {
    draw(sheet, part, t_ - clip_seconds, centre, size * ignition_scale(sheet, clip_seconds), opacity);
  }

  // `sheet` at `clip_seconds`, its frame's bottom edge `height` R above the
  // ground: a clip standing on the ground and lifted off it.
  void play_clip_above_ground(platform::BlastSheet sheet, SheetPart part, float clip_seconds, float size,
                              float height, float opacity = 1.0f) {
    const float shown = size * ignition_scale(sheet, clip_seconds);
    float centre[3];
    offset(part, 0.0f, centre);
    centre[1] = ground_ + radius_ * (height + shown * kSheetGroundLift);
    draw(sheet, part, t_ - clip_seconds, centre, shown, opacity);
  }

  // The same, standing on the ground `along` R to one side of the blast.
  void play_on_ground(platform::BlastSheet sheet, SheetPart part, float start, float size,
                      float opacity = 1.0f, float side = 0.0f) {
    // Swelling from the ground up: the base stays put while the clip grows.
    const float shown = size * ignition_scale(sheet, t_ - start);
    float centre[3];
    offset(part, side, centre);
    centre[1] = ground_ + radius_ * shown * kSheetGroundLift;
    draw(sheet, part, start, centre, shown, opacity);
  }

  // A clip rising from the blast: centred `lift` R above it plus `rise` R per
  // second since it started.
  void play_rising(platform::BlastSheet sheet, SheetPart part, float start, float size, float lift,
                   float rise, float opacity = 1.0f, float side = 0.0f) {
    float centre[3];
    offset(part, side, centre);
    centre[1] += radius_ * (lift + rise * std::max(0.0f, t_ - start));
    play(sheet, part, start, centre, size, opacity);
  }

  // A fire left burning on the ground from `start` to `end`: it flares up
  // over a third of a second and dies down over its last second and a half.
  // While the game's wreck keeps burning (keep_burning) the flames do not die
  // down at `end`, and from a few seconds before it pale smoke plumes take
  // turns rising over them, as the blast's own smoke thins away.
  void burn(float start, float end, float size) {
    burn_from(start, end, size, ground_, 1.0f, push_for(SheetPart::Flames));
  }

  // A fallen mech's fire: narrower and taller than a vehicle's, rising from
  // its centre torso (the blast's place, which follows the torso) rather than
  // standing on the ground around it, and drawn a little nearer the camera
  // so the wreck does not hide it (owner, 2026-12-13: the fire sat behind the
  // mech and was wider than it).
  void burn_from_torso(float start, float end, float size) {
    burn_from(start, end, size, b_.position[1] - radius_ * size * kTorsoFlameSink, kTorsoFlameWidth,
              kTorsoFlamePush);
  }

 private:
  // The flames sheet standing on `base`, `width` times as wide as it is tall.
  void burn_from(float start, float end, float size, float base, float width, float push) {
    if (t_ < start || (t_ >= end && !keep_burning_)) return;
    const float fade_in = std::min(1.0f, (t_ - start) / 0.3f);
    const float fade_out = keep_burning_ ? 1.0f : std::min(1.0f, (end - t_) / 1.5f);
    float centre[3] = {b_.position[0], base + radius_ * size * kSheetGroundLift, b_.position[2]};
    draw(platform::BlastSheet::FlamesBurning, SheetPart::Flames, start, centre, size, fade_in * fade_out, width,
         push);
    if (keep_burning_) burning_plumes(end - kPlumeLead, size * width, base);
  }

  // Two pale plumes taking turns from `start`, each rising from `base` and
  // breaking up over its clip, for a fire that keeps burning.
  void burning_plumes(float start, float flame_size, float base) {
    using platform::BlastSheet;
    if (t_ < start) return;
    const float plume_seconds = platform::blast_sheet_info(BlastSheet::SmokeWisp).seconds;
    const float since = t_ - start;
    const float first = std::min(1.0f, since / 2.0f);
    const float plume_size = flame_size * kPlumePerFlame;
    float centre[3] = {b_.position[0], base + radius_ * plume_size * kSheetGroundLift, b_.position[2]};
    for (int k = 0; k < 2; ++k) {
      const float phase = std::fmod(since + 0.5f * plume_seconds * static_cast<float>(k), plume_seconds);
      const float ends = std::min(1.0f, phase / 0.8f) * std::min(1.0f, (plume_seconds - phase) / 0.8f);
      draw(BlastSheet::SmokeWisp, SheetPart::Wisp, t_ - phase, centre, plume_size, first * ends * kPlumeOpacity);
    }
  }

 public:


 private:
  void draw(platform::BlastSheet sheet, SheetPart part, float start, const float centre[3], float size,
            float opacity, float width = 1.0f, float push = std::numeric_limits<float>::quiet_NaN()) {
    SheetFrame frame;
    if (!sheet_frame_at(sheet, t_ - start, frame)) return;
    const bool mirror = random01(b_.id, kSheetSalt, static_cast<int>(part), 0) < 0.5f;
    out_.sheet(sheet, frame, centre, radius_ * size, std::isfinite(push) ? push : push_for(part), mirror, opacity,
               width);
  }

  // The blast's position moved `side` R sideways, in a direction that
  // differs per blast and part.
  void offset(SheetPart part, float side, float out[3]) const {
    const float angle = random01(b_.id, kSheetSalt, static_cast<int>(part), 1) * 6.2831853f;
    out[0] = b_.position[0] + std::cos(angle) * side * radius_;
    out[1] = b_.position[1];
    out[2] = b_.position[2] + std::sin(angle) * side * radius_;
  }

  const platform::Blast& b_;
  float radius_, t_, ground_;
  bool keep_burning_ = false;
  Collector& out_;
};

// Smaller fireballs bursting out of the first, `count` of them from 0.2 s on:
// a fuel tank, a falling mech's ammunition cooking off. They start inside the
// first fireball while it is still growing, so they read as the same blast.
void sheet_secondaries(const platform::Blast& b, float radius, float t, int count, Collector& out) {
  for (int k = 0; k < count; ++k) {
    const float delay = 0.2f + 0.35f * static_cast<float>(k) + 0.1f * random01(b.id, kSheetSalt + 1, k, 0);
    float direction[3];
    random_direction(b.id, kSheetSalt + 1, k, direction);
    direction[1] = std::fabs(direction[1]) * 0.5f;
    float centre[3];
    for (int c = 0; c < 3; ++c) centre[c] = b.position[c] + direction[c] * radius * 0.45f;
    SheetFrame frame;
    if (!sheet_frame_at(platform::BlastSheet::FireballRadial, t - delay, frame)) continue;
    const float size = 0.65f * ignition_scale(platform::BlastSheet::FireballRadial, t - delay);
    const bool mirror = random01(b.id, kSheetSalt + 1, k, 1) < 0.5f;
    // Each a little nearer the camera than the last, so their order holds.
    out.sheet(platform::BlastSheet::FireballRadial, frame, centre, radius * size,
              push_for(SheetPart::SecondFireball) * static_cast<float>(k + 1), mirror, 1.0f);
  }
}

// The reactor's mushroom cloud. The sheet is a mushroom (a cap on a short
// stem) that is smoke after its first second and gone at 5 s, and it stays
// where it started, so in the game it read as a dark ball that vanished
// (owner, 2026-12-11). Here its smoke plays at half speed, to about 9 s; the
// cap climbs and widens; smoke clouds fill the stem from the ground up to the
// cap as it rises; and smoke stays rolling along the ground at its foot.
void sheet_mushroom(const platform::Blast& b, float radius, float t, SheetBlast& blast) {
  using platform::BlastSheet;
  constexpr float kFireSeconds = 1.0f;  // clip seconds: the cap is smoke from here
  constexpr float kSmokeSlowdown = 2.0f;
  constexpr float kCapSize = 2.4f;
  constexpr float kCapGrowth = 0.35f;   // how much wider the cap is at the end
  constexpr float kCapClimb = 1.8f;     // R the cap rises in all, quickly at first
  const float smoke_time = std::max(0.0f, t - kFireSeconds);
  const float clip = std::min(t, kFireSeconds) + smoke_time / kSmokeSlowdown;
  const float settled = smoothstep(kFireSeconds, 9.0f, t);  // 0 at the fire, 1 as the cloud goes
  const float climb = kCapClimb * (1.0f - std::exp(-0.35f * smoke_time));
  const float cap_size = kCapSize * (1.0f + kCapGrowth * settled);
  blast.play_clip_above_ground(BlastSheet::ReactorMushroom, SheetPart::Fireball, clip, cap_size, climb);

  // The stem: clouds starting one after another at heights spread between the
  // ground and the cap's own short stem, carried up as the cap climbs, each
  // played at two-thirds speed (6 s). The stem thins away with the cap, from
  // 7 s to 9 s, instead of standing alone after it as a column. The billow
  // sheet's grey is close to the mushroom's smoke (about 16% against 20%).
  constexpr int kStemClouds = 8;
  static constexpr float kStemHeights[kStemClouds] = {0.15f, 0.65f, 0.95f, 0.4f, 0.8f, 0.25f, 0.55f, 0.9f};
  constexpr float kStemSize = 0.7f;
  constexpr float kStemSlowdown = 1.5f;
  // The sheet's own stem ends 16% of the frame above its bottom edge (the
  // frame is 2 x size R tall); the clouds reach a little into it.
  constexpr float kSheetStemFoot = 0.16f;
  const float stem_top = radius * (climb + kSheetStemFoot * 2.0f * cap_size + 0.2f);
  for (int k = 0; k < kStemClouds; ++k) {
    const float start = 1.0f + 0.75f * static_cast<float>(k);
    if (t < start) continue;
    const float cloud_clip = (t - start) / kStemSlowdown;
    const float wander = (random01(b.id, kSheetSalt + 2, k, 0) - 0.5f) * 0.3f * radius;
    float centre[3] = {b.position[0] + wander, blast.ground() + stem_top * kStemHeights[k],
                       b.position[2]};
    const float fade = std::min(1.0f, (t - start) / 0.6f) * (1.0f - smoothstep(7.0f, 9.0f, t));
    if (fade <= 0.0f) continue;
    blast.play_clip(BlastSheet::SmokeBillow, SheetPart::Smoke, cloud_clip, centre, kStemSize, fade);
  }

  // Smoke rolling out along the ground at the foot, lasting about 8 s.
  constexpr float kFootSize = 1.4f;
  if (t >= 0.8f) {
    const float foot_clip = (t - 0.8f) / 2.0f;
    const float fade = std::min(1.0f, (t - 0.8f) / 0.8f);
    blast.play_clip_above_ground(BlastSheet::SmokeBillow, SheetPart::Dust, foot_clip, kFootSize, 0.0f, fade);
  }
}

void add_sheet_blast(const platform::Blast& b, BlastType type, float radius, float t, float ground,
                     bool wreck_burning, Collector& out) {
  using platform::BlastSheet;
  SheetBlast blast(b, radius, t, ground, out);
  blast.keep_burning(wreck_burning);
  switch (type) {
    case BlastType::Component:
    {
      // An arm or leg blown off: a small fireball, about the size of the limb,
      // whose smoke ball then drifts up, spreads and thins away as a ball.
      // The fireball sheet turns to smoke by about 1.4 s and its smoke is gone
      // a second later, too fast for a cloud that size, so from 1.4 s its
      // last second plays three times slower while the ball grows and rises.
      // Handing over to another smoke sheet showed a jump in colour (the
      // billow sheet is far darker), and a thin plume read as the ball
      // turning into a column, which smoke does not do (owner, 2026-12-10).
      constexpr float kFireballSize = 0.75f;
      constexpr float kSmokeFrom = 1.4f;   // clip seconds: the fireball is smoke from here
      constexpr float kSmokeSlowdown = 3.0f;
      constexpr float kSmokeGrowth = 0.6f;  // how much wider the ball gets while it thins
      constexpr float kSmokeRise = 0.25f;  // R per second
      const float clip_seconds = platform::blast_sheet_info(BlastSheet::FireballRadial).seconds;
      const float smoke_time = std::max(0.0f, t - kSmokeFrom);
      const float smoke_clip_time = smoke_time / kSmokeSlowdown;
      const float clip = std::min(t, kSmokeFrom) + smoke_clip_time;
      // 0 when the fireball has just turned to smoke, 1 when its smoke is gone.
      const float thinned = std::min(1.0f, smoke_clip_time / (clip_seconds - kSmokeFrom));
      float centre[3] = {b.position[0], b.position[1] + radius * kSmokeRise * smoke_time, b.position[2]};
      blast.play_clip(BlastSheet::FireballRadial, SheetPart::Fireball, clip, centre,
                      kFireballSize * (1.0f + kSmokeGrowth * thinned));
      break;
    }
    case BlastType::Vehicle:
      // A vehicle: a fireball, its fuel going up a moment later, the wreck
      // left burning under oily smoke.
      blast.play(BlastSheet::FireballRadial, SheetPart::Fireball, 0.0f, b.position, 1.5f);
      sheet_secondaries(b, radius, t, 1, out);
      blast.burn(0.6f, 9.0f, 0.75f);
      blast.play_rising(BlastSheet::SmokeBillow, SheetPart::Smoke, 0.9f, 1.7f, 0.15f, 0.4f,
                        fade_in(t, 0.9f, 0.6f));
      blast.play_on_ground(BlastSheet::SmokeWisp, SheetPart::Wisp, 3.6f, 1.6f, fade_in(t, 3.6f, 1.0f));
      break;
    case BlastType::Structure:
      // A building, turret or target: a fireball on the ground, a wide bank of
      // dust and pale smoke rising after.
      blast.play_on_ground(BlastSheet::FireballDome, SheetPart::Fireball, 0.0f, 1.5f);
      blast.play_on_ground(BlastSheet::DustBurst, SheetPart::Dust, 0.05f, 2.4f);
      blast.play_rising(BlastSheet::SmokeBillow, SheetPart::Smoke, 1.0f, 1.6f, 0.25f, 0.35f,
                        fade_in(t, 1.0f, 0.6f));
      break;
    case BlastType::MechFall:
      // A mech falling dead: the first fireball, more going off as it goes
      // down, dust where it lands, then smoke and a fire left burning.
      blast.play(BlastSheet::FireballRadial, SheetPart::Fireball, 0.0f, b.position, 1.4f);
      sheet_secondaries(b, radius, t, 3, out);
      blast.play_on_ground(BlastSheet::DustBurst, SheetPart::Dust, 0.1f, 2.0f);
      blast.burn_from_torso(0.8f, 10.0f, 1.2f);
      blast.play_rising(BlastSheet::SmokeBillow, SheetPart::Smoke, 0.9f, 1.8f, 0.15f, 0.4f,
                        fade_in(t, 0.9f, 0.6f));
      blast.play_on_ground(BlastSheet::SmokeWisp, SheetPart::Wisp, 4.0f, 1.6f, fade_in(t, 4.0f, 1.0f));
      break;
    case BlastType::MechBlast:
      // The reactor going critical: the mushroom cloud over a ring of dust.
      sheet_mushroom(b, radius, t, blast);
      blast.play_on_ground(BlastSheet::DustBurst, SheetPart::Dust, 0.1f, 3.2f);
      break;
    case BlastType::Sprite:
    case BlastType::None:
      // A blast sprite with nothing to say what exploded.
      blast.play(BlastSheet::FireballRadial, SheetPart::Fireball, 0.0f, b.position, 1.4f);
      blast.play_rising(BlastSheet::SmokeBillow, SheetPart::Smoke, 0.9f, 1.6f, 0.15f, 0.5f,
                        fade_in(t, 0.9f, 0.6f));
      break;
  }
}

// The game's floating-point state is put back after the blast's arithmetic
// (the same guard as the missile exhaust's).
class PreserveFloat {
 public:
  PreserveFloat() {
    if (std::fegetenv(&saved_) != 0) throw std::runtime_error("Cannot preserve blast FP state");
  }
  ~PreserveFloat() { std::fesetenv(&saved_); }
  PreserveFloat(const PreserveFloat&) = delete;
  PreserveFloat& operator=(const PreserveFloat&) = delete;

 private:
  std::fenv_t saved_;
};

// At most this many blasts are drawn at once; the oldest goes first.
constexpr std::size_t kMaxActiveBlasts = 24;

// Death and explosion scripts that started since the last draw: placed then,
// once the start calls have put their node where it belongs.
struct StartedScript {
  zeff::AnimDef* def;
  BlastType type;
};
std::vector<StartedScript>& started_scripts() {
  static std::vector<StartedScript> started;
  return started;
}

// Deaths the game reported directly since the last draw, already placed.
struct DiedObject {
  float position[3];
  BlastType type;
  void* node;                // what died: a second report of it is the same blast
  void* follow;              // null, or the node the blast moves with
  float follow_local[3];     // the blast's place in that node's frame
};

// A world point in a node's own frame: the inverse of zcls::node_world_point,
// found from where the node's three unit axes land in the world. A mech
// part's frame is a rotation (perhaps scaled) and a move, so each axis is
// perpendicular to the others and the point's coordinate along one axis is its
// projection on it divided by that axis's length squared. False when a node
// has a degenerate axis or no frame.
bool world_to_node_frame(zcls::Node* node, const float world[3], float local[3]) {
  float origin[3] = {0.0f, 0.0f, 0.0f};
  if (zcls::node_world_point(node, origin) != 0) return false;
  for (int axis = 0; axis < 3; ++axis) {
    float tip[3] = {0.0f, 0.0f, 0.0f};
    tip[axis] = 1.0f;
    if (zcls::node_world_point(node, tip) != 0) return false;
    float along = 0.0f, length2 = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const float direction = tip[c] - origin[c];
      along += (world[c] - origin[c]) * direction;
      length2 += direction * direction;
    }
    if (!(length2 > 1e-8f)) return false;
    local[axis] = along / length2;
  }
  return true;
}
std::vector<DiedObject>& died_objects() {
  static std::vector<DiedObject> died;
  return died;
}

// Blasts from scripts get ids from here, apart from the renderer's (which
// count up from 1), so two blasts never share a look.
constexpr std::uint64_t kScriptBlastIdBase = 1ULL << 40;

bool contains(const char* text, const char* part) { return std::strstr(text, part) != nullptr; }

bool ends_with(const char* text, const char* end) {
  const std::size_t length = std::strlen(text), end_length = std::strlen(end);
  return length >= end_length && std::strcmp(text + length - end_length, end) == 0;
}

}  // namespace

BlastType blast_type_for(const char* script_name) {
  if (!script_name || !*script_name) return BlastType::None;
  char name[64];
  std::size_t length = 0;
  for (; script_name[length] && length + 1 < sizeof name; ++length)
    name[length] = static_cast<char>(std::tolower(static_cast<unsigned char>(script_name[length])));
  name[length] = 0;
  // A mech's death plays "<mech>_disable" and "mech_disable01" (c1m1 Owens,
  // mission_c1m1_death_scripts_for_blasts_headless); older data names
  // "mech_deathfall".
  if (contains(name, "deathfall") || contains(name, "_disable")) return BlastType::MechFall;
  const bool destroy = contains(name, "destroy");
  if (destroy && (contains(name, "arm_") || contains(name, "thigh_") || contains(name, "leg_")))
    return BlastType::Component;
  if (std::strncmp(name, "destroy_", 8) == 0) return BlastType::Structure;
  if (ends_with(name, "_explode")) return BlastType::Vehicle;
  // A mech's own death script: "<mech>_destroy", "<mech>_mdestroy" or the
  // shared "mech_destroy01" / "mech_mdestroy01". "call_destroy" only starts
  // another script, which is matched itself.
  const bool calls_another_script = std::strncmp(name, "call_", 5) == 0;
  if (destroy && !calls_another_script) return BlastType::MechBlast;
  return BlastType::None;
}

float blast_radius_for(BlastType type) {
  switch (type) {
    case BlastType::Component: return 4.0f;
    case BlastType::Vehicle: return 6.0f;
    case BlastType::Structure: return 8.0f;
    case BlastType::MechFall: return 9.0f;
    case BlastType::MechBlast: return 14.0f;
    case BlastType::Sprite:
    case BlastType::None: break;
  }
  return 8.0f;
}

bool same_blast(const ActiveBlast& earlier, const platform::Blast& later, float now) {
  if (now - earlier.start >= kSameBlastSeconds) return false;
  const float same =
      std::max(kMinSameBlastDistance, kSameBlastPerRadius * std::max(earlier.blast.radius, later.radius));
  float distance2 = 0;
  for (int c = 0; c < 3; ++c) {
    const float d = earlier.blast.position[c] - later.position[c];
    distance2 += d * d;
  }
  return distance2 < same * same;
}

bool separate_deaths(BlastType earlier, BlastType later) {
  auto object = [](BlastType type) { return type == BlastType::Vehicle || type == BlastType::Structure; };
  auto mech_death = [](BlastType type) { return type == BlastType::MechFall || type == BlastType::MechBlast; };
  if (object(earlier) && object(later)) return true;
  // A mech that lost a limb and dies a moment later explodes twice: the
  // limb's small blast must not swallow the death's (#1021 review).
  return (earlier == BlastType::Component && mech_death(later)) ||
         (mech_death(earlier) && later == BlastType::Component);
}

void blast_object_died(BlastType type, void* world_node, void* follow_node) {
  if (!world_node || type == BlastType::None) return;
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_modern_blasts() || died_objects().size() >= 64) return;
  // Called from the game's death code: the arithmetic below must leave its
  // floating-point state as it was (#1021 review).
  const PreserveFloat preserve_float;
  DiedObject died{};
  died.type = type;
  died.node = world_node;
  zcls::node_world_position(static_cast<zcls::Node*>(world_node), died.position);
  if (follow_node &&
      world_to_node_frame(static_cast<zcls::Node*>(follow_node), died.position, died.follow_local))
    died.follow = follow_node;
  died_objects().push_back(died);
}

void blast_script_started(zeff::AnimDef* def) {
  if (!def) return;
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_modern_blasts()) return;
  renderer->note_effect_script(def->name());
  const BlastType type = blast_type_for(def->name());
  if (type != BlastType::None && started_scripts().size() < 64)
    started_scripts().push_back(StartedScript{def, type});
}

bool sheet_frame_at(platform::BlastSheet sheet, float clip_seconds, SheetFrame& out) {
  const auto& info = platform::blast_sheet_info(sheet);
  if (!(clip_seconds >= 0.0f)) return false;
  float position = clip_seconds / info.seconds * static_cast<float>(info.frames);
  if (info.loops) {
    position = std::fmod(position, static_cast<float>(info.frames));
  } else if (position >= static_cast<float>(info.frames - 1)) {
    // The last frame of a clip that ends is empty, so it is shown only
    // until the clip's time is up.
    if (position >= static_cast<float>(info.frames)) return false;
    out.frame = info.frames - 1;
    out.blend = 0.0f;
    return true;
  }
  out.frame = std::min(static_cast<int>(position), info.frames - 1);
  out.blend = std::clamp(position - static_cast<float>(out.frame), 0.0f, 1.0f);
  return true;
}

std::vector<BlastParticle> blast_particles(const ActiveBlast& blast, const FlameView& view, float now,
                                           bool sheets) {
  std::vector<BlastParticle> particles;
  const float t = now - blast.start;
  if (!(t >= 0.0f) || (t >= kBlastLifetime && !blast.wreck_burning)) return particles;
  const float radius = std::clamp(blast.blast.radius, kMinRadius, kMaxRadius);
  const Style& style = style_for(blast.type);
  Collector out(view, particles);
  if (sheets) {
    // A blast that moves with a falling mech keeps the ground it started
    // over: its fire and dust stay on the ground, not a fixed height under
    // the torso, which ends up below ground once the mech lies down.
    const float ground = std::isfinite(blast.ground) ? blast.ground : ground_under(blast.blast, radius);
    add_sheet_blast(blast.blast, blast.type, radius, t, ground, blast.wreck_burning, out);
    // Sparks stay drawn by the shader: a sheet cannot throw them about.
    add_sparks(blast.blast, radius, t, style, out);
    return particles;
  }
  if (t >= kBlastLifetime) return particles;  // the procedural look has no lasting fire
  add_smoke(blast.blast, radius, t, style, out);
  add_dust(blast.blast, radius, t, style, out);
  if (style.mushroom) add_mushroom(blast.blast, radius, t, out);
  add_fireball(blast.blast, blast.blast.position, radius, t, style, style.fireball_puffs, kFireballSalt, out);
  add_secondary_blasts(blast.blast, radius, t, style, out);
  add_flash(blast.blast, radius, t, style, out);
  add_sparks(blast.blast, radius, t, style, out);
  return particles;
}

// When a blast's own flames go out (SheetBlast::burn in add_sheet_blast), in
// seconds after it started; 0 for a blast that leaves none.
float wreck_burn_end(BlastType type) {
  switch (type) {
    case BlastType::Vehicle: return 9.0f;
    case BlastType::MechFall: return 10.0f;
    default: return 0.0f;
  }
}
constexpr std::size_t kMaxWreckFires = 32;

std::vector<BlastParticle> wreck_fire_particles(const platform::Blast& fire, const FlameView& view, float now,
                                                float opacity) {
  using platform::BlastSheet;
  std::vector<BlastParticle> particles;
  if (!(opacity > 0.0f)) return particles;
  Collector out(view, particles);
  const float sprite_radius = std::max(fire.radius, 0.5f);
  const float radius = std::clamp(sprite_radius * kWreckFirePerSpriteRadius, kMinWreckFireRadius, kMaxWreckFireRadius);
  // The renderer gives the ground under the fire as its height: the bottom
  // of its lowest sprite.
  const platform::Blast& placed = fire;
  SheetBlast blast(placed, radius, now, fire.position[1], out);
  // The flames loop from the fire's own offset, so two wrecks do not flicker
  // in step.
  const float offset = random01(fire.id, kWreckFireSalt, 0, 0) * 10.0f;
  blast.play_on_ground(BlastSheet::FlamesBurning, SheetPart::Flames, -offset, kWreckFlameSize, opacity);
  // Two pale plumes taking turns, each rising and breaking up over its clip.
  const float plume_seconds = platform::blast_sheet_info(BlastSheet::SmokeWisp).seconds;
  for (int k = 0; k < 2; ++k) {
    const float phase = std::fmod(now + offset + 0.5f * plume_seconds * static_cast<float>(k), plume_seconds);
    const float ends = std::min(1.0f, phase / 0.8f) * std::min(1.0f, (plume_seconds - phase) / 0.8f);
    blast.play_on_ground(BlastSheet::SmokeWisp, SheetPart::Wisp, now - phase, kWreckFlameSize * kPlumePerFlame,
                         opacity * ends * kPlumeOpacity);
  }
  return particles;
}

// Everything draw_blasts keeps from frame to frame. It holds the game's nodes
// (blasts follow a torso), so a mission's unload clears it (clear_blasts)
// before those nodes are freed.
// How far across the ground from a wreck's blast its fire can be: the same
// reach that makes two reports one blast.
static float wreck_fire_reach(const ActiveBlast& blast) {
  return std::max(kMinSameBlastDistance, kSameBlastPerRadius * blast.blast.radius);
}

struct BlastState {
  std::vector<ActiveBlast> active;
  float last_now = 0.0f;
  std::uint64_t next_script_id = kScriptBlastIdBase;
  std::vector<std::pair<std::uint64_t, float>> fire_first_seen;
};
BlastState& blast_state() {
  static BlastState state;
  return state;
}

void clear_blasts() {
  BlastState& state = blast_state();
  state.active.clear();
  state.fire_first_seen.clear();
  started_scripts().clear();
  died_objects().clear();
}

void blasts_let_go_of(const void* node) {
  for (ActiveBlast& blast : blast_state().active) {
    if (blast.follow == node) blast.follow = nullptr;
  }
  for (DiedObject& died : died_objects()) {
    if (died.follow == node) died.follow = nullptr;
  }
}

void draw_blasts() {
  BlastState& state = blast_state();
  std::vector<ActiveBlast>& active = state.active;
  float& last_now = state.last_now;
  std::uint64_t& next_script_id = state.next_script_id;
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_modern_blasts()) {
    active.clear();
    started_scripts().clear();
    died_objects().clear();
    return;
  }
  const PreserveFloat preserve_float;
  // Asked every frame, so the sheets start loading as soon as a mission
  // draws rather than at its first blast.
  const bool sheets = renderer->blast_sheets_ready();
  const float now = ztimer::state().total_scaled;
  if (now < last_now) active.clear();  // a new mission restarts the clock
  last_now = now;

  // One line per report for the run log: started, or merged into a blast
  // already showing (and which).
  auto note = [&](const char* what, const char* source, const platform::Blast& blast, BlastType type,
                  std::uint64_t into) {
    char line[200];
    std::snprintf(line, sizeof line, "%s from=%s type=%d at=(%.1f, %.1f, %.1f) radius=%.1f id=%llu into=%llu",
                  what, source, static_cast<int>(type), blast.position[0], blast.position[1], blast.position[2],
                  blast.radius, static_cast<unsigned long long>(blast.id), static_cast<unsigned long long>(into));
    renderer->note_blast(line);
  };
  auto add = [&](const platform::Blast& blast, BlastType type, const char* source,
                 const DiedObject* died = nullptr) {
    for (ActiveBlast& earlier : active) {
      if (!same_blast(earlier, blast, now)) continue;
      // A second report of the same dead object (a vehicle's death called
      // again) is that blast; two objects dying close together are not.
      if (died && died->node && earlier.source == died->node) {
        note("merged", source, blast, type, earlier.blast.id);
        return;
      }
      if (died && earlier.from_death && separate_deaths(earlier.type, type)) continue;
      if (died && earlier.from_death && died->follow && earlier.follow && died->follow != earlier.follow) continue;
      // A later report that knows more about what exploded (a death after
      // the sprite drew, say) gives the blast its type.
      if (earlier.type == BlastType::Sprite && type != BlastType::Sprite) earlier.type = type;
      // ... and a death that knows what to move with gives it that too.
      if (died && died->follow && !earlier.follow &&
          world_to_node_frame(static_cast<zcls::Node*>(died->follow), earlier.blast.position,
                              earlier.follow_local))
        earlier.follow = died->follow;
      note("merged", source, blast, type, earlier.blast.id);
      return;
    }
    ActiveBlast started{blast, now, type};
    started.ground = ground_under(blast, std::clamp(blast.radius, kMinRadius, kMaxRadius));
    started.from_death = died != nullptr;
    started.source = died ? died->node : nullptr;
    if (died && died->follow) {
      started.follow = died->follow;
      for (int c = 0; c < 3; ++c) started.follow_local[c] = died->follow_local[c];
    }
    active.push_back(started);
    note("started", source, blast, type, 0);
  };
  // Reported deaths first, then scripts: they know what exploded, so the
  // sprite the same blast draws a frame later is recognised as theirs and
  // dropped. A death and its own script are one blast too.
  for (const DiedObject& died : died_objects()) {
    platform::Blast blast;
    for (int c = 0; c < 3; ++c) blast.position[c] = died.position[c];
    blast.radius = blast_radius_for(died.type);
    blast.id = next_script_id++;
    add(blast, died.type, "death", &died);
  }
  died_objects().clear();
  for (const StartedScript& script : started_scripts()) {
    zcls::Node* node = script.def->node;
    if (!node) continue;
    platform::Blast blast;
    zcls::node_world_position(node, blast.position);
    blast.radius = blast_radius_for(script.type);
    blast.id = next_script_id++;
    add(blast, script.type, script.def->name());
  }
  started_scripts().clear();
  platform::Blast incoming[16];
  for (std::size_t count; (count = renderer->take_blasts(incoming, 16)) > 0;) {
    for (std::size_t i = 0; i < count; ++i) add(incoming[i], BlastType::Sprite, "sprite");
    if (count < 16) break;
  }
  // Blasts that are over (and whose wreck was not still burning last frame)
  // go before their nodes are read.
  active.erase(std::remove_if(active.begin(), active.end(),
                              [&](const ActiveBlast& b) {
                                return now - b.start >= kBlastLifetime && !b.wreck_burning;
                              }),
               active.end());
  // Blasts that move with a node take its position this frame. Only the
  // position changes: the time since the start, and so every closed-form
  // part of the blast, is unchanged.
  for (ActiveBlast& blast : active) {
    if (!blast.follow) continue;
    float place[3] = {blast.follow_local[0], blast.follow_local[1], blast.follow_local[2]};
    if (zcls::node_world_point(static_cast<zcls::Node*>(blast.follow), place) != 0) continue;
    for (int c = 0; c < 3; ++c) blast.blast.position[c] = place[c];
  }
  // Where each wreck whose blast leaves flames (wreck_burn_end) can be
  // burning: the renderer hides only the fire sprites there. The same sprite
  // where a weapon hit a mech that lives on stays the game's own (owner,
  // 2026-12-13: turned into a wreck's flames, it lay on the ground behind the
  // mech).
  {
    std::vector<platform::Blast> wreck_areas;
    for (const ActiveBlast& blast : active) {
      if (wreck_burn_end(blast.type) <= 0.0f) continue;
      platform::Blast area = blast.blast;
      area.radius = wreck_fire_reach(blast);
      wreck_areas.push_back(area);
    }
    renderer->wreck_fire_areas(wreck_areas.data(), wreck_areas.size());
  }
  // Wrecks left burning, with the sheets only (the renderer hides their
  // original fire sprite only then).
  std::vector<std::pair<std::uint64_t, float>>& fire_first_seen = state.fire_first_seen;
  platform::Blast fires[kMaxWreckFires];
  const std::size_t fire_count = sheets ? renderer->burning_fires(fires, kMaxWreckFires) : 0;
  {
    std::vector<std::pair<std::uint64_t, float>> kept;
    for (std::size_t i = 0; i < fire_count; ++i) {
      float first = now;
      bool known = false;
      for (const auto& seen : fire_first_seen)
        if (seen.first == fires[i].id && seen.second <= now) first = seen.second, known = true;
      kept.emplace_back(fires[i].id, first);
      if (!known) {
        char line[160];
        std::snprintf(line, sizeof line, "fire id=%llu ground=(%.1f, %.1f, %.1f) sprite_radius=%.2f",
                      static_cast<unsigned long long>(fires[i].id), fires[i].position[0], fires[i].position[1],
                      fires[i].position[2], fires[i].radius);
        renderer->note_blast(line);
      }
    }
    for (const auto& seen : fire_first_seen) {
      bool still = false;
      for (const auto& k : kept) still = still || k.first == seen.first;
      if (still) continue;
      char line[96];
      std::snprintf(line, sizeof line, "fire out id=%llu after %.1f s", static_cast<unsigned long long>(seen.first),
                    now - seen.second);
      renderer->note_blast(line);
    }
    fire_first_seen.swap(kept);
  }
  // A fire at a wreck whose own blast leaves flames (a vehicle's or a fallen
  // mech's, SheetBlast::burn) is that blast's: the blast keeps burning for as
  // long as the game's fire does, and the fire is not drawn again on its own.
  // Each fire belongs to the nearest such blast within reach only, so one
  // wreck's fire never keeps a neighbour's flames burning (#1021 review).
  std::vector<bool> fire_of_blast(fire_count, false);
  for (ActiveBlast& blast : active) blast.wreck_burning = false;
  for (std::size_t i = 0; i < fire_count; ++i) {
    ActiveBlast* nearest = nullptr;
    float nearest2 = 0.0f;
    for (ActiveBlast& blast : active) {
      if (wreck_burn_end(blast.type) <= 0.0f) continue;
      const float reach = wreck_fire_reach(blast);
      // Across the ground: the blast follows the wreck's torso, the fire
      // gives the ground's height.
      const float dx = blast.blast.position[0] - fires[i].position[0];
      const float dz = blast.blast.position[2] - fires[i].position[2];
      const float distance2 = dx * dx + dz * dz;
      if (distance2 >= reach * reach || (nearest && distance2 >= nearest2)) continue;
      nearest = &blast;
      nearest2 = distance2;
    }
    if (!nearest) continue;
    nearest->wreck_burning = true;
    fire_of_blast[i] = true;
  }
  active.erase(std::remove_if(active.begin(), active.end(),
                              [&](const ActiveBlast& b) {
                                return now - b.start >= kBlastLifetime && !b.wreck_burning;
                              }),
               active.end());
  if (active.size() > kMaxActiveBlasts)
    active.erase(active.begin(), active.begin() + static_cast<std::ptrdiff_t>(active.size() - kMaxActiveBlasts));
  if (active.empty() && fire_count == 0) return;
  const FlameView view = current_flame_view();
  std::vector<BlastParticle> smoke, fire;
  for (const ActiveBlast& blast : active) {
    for (BlastParticle& particle : blast_particles(blast, view, now, sheets))
      (particle.kind == platform::EffectSpriteKind::BlastFire ? fire : smoke).push_back(particle);
  }
  for (std::size_t i = 0; i < fire_count; ++i) {
    if (fire_of_blast[i]) continue;
    const float opacity = std::min(1.0f, (now - fire_first_seen[i].second) / kWreckFireFadeIn);
    for (BlastParticle& particle : wreck_fire_particles(fires[i], view, now, opacity))
      (particle.kind == platform::EffectSpriteKind::BlastFire ? fire : smoke).push_back(particle);
  }
  // Fire adds light, so its order does not matter. Smoke is blended, but each
  // blast's puffs share one colour, which blends alike in either order: the
  // game's transparent queue re-sorts everything by depth anyway.
  for (const std::vector<BlastParticle>* layer : {&smoke, &fire}) {
    for (const BlastParticle& particle : *layer) {
      platform::EffectSprite effect;
      effect.kind = particle.kind;
      effect.sheet = particle.sheet;
      const zvid::EffectSpriteScope label(effect);
      constexpr int32_t kFan = 6;  // D3DPT_TRIANGLEFAN
      // Untextured: the shader draws the particle from its UVs and colours.
      zvid::TLVertex* dst = zvid::queue_transparent(kFan, particle.fan.count, nullptr);
      if (!dst) return;  // the queue is full; the rest wait for the next frame
      std::memcpy(dst, particle.fan.v, sizeof(platform::TLVertex) * particle.fan.count);
    }
  }
}

}  // namespace mech3
