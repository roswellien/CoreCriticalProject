#include "mech3/blast.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <stdexcept>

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
// overlapping puffs, so each stays well under full brightness.
constexpr float kFireBrightness = 0.45f;

// The world's up direction (+Y; zeff_anim_events.cpp's ground checks).
constexpr float kUp[3] = {0.0f, 1.0f, 0.0f};

// Gravity on sparks, in world units (metres) per second squared.
constexpr float kGravity = 12.0f;

// Particle counts per layer.
constexpr int kFireballPuffs = 26;
constexpr int kSparks = 36;
constexpr int kSmokePuffs = 20;
constexpr int kDustPuffs = 14;

// Each layer's particles draw their random numbers from their own range of
// indices, so changing one layer's count leaves the others' looks alone.
constexpr std::uint64_t kFlashSalt = 1, kFireballSalt = 2, kSparkSalt = 3, kSmokeSalt = 4,
                        kDustSalt = 5;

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

// The first instant: one large white-yellow puff that swells and is gone in a
// third of a second.
void add_flash(const platform::Blast& b, float radius, float t, Collector& out) {
  constexpr float kLife = 0.3f;
  if (t >= kLife) return;
  const float age = t / kLife;
  const float fade = (1.0f - age) * (1.0f - age);
  const float brightness = kFireBrightness * 1.4f * fade;
  const float half_size = radius * lerp(1.4f, 2.0f, age);
  out.square(b.position, half_size, random01(b.id, kFlashSalt, 0, 0) * 6.28f,
             platform::EffectSpriteKind::BlastFire, kBlastFireU, 0,
             pack_colour(1.0f * brightness, 0.92f * brightness, 0.70f * brightness, 1.0f), age);
}

// The fireball: puffs thrown outward and a little upward, slowing against the
// air and rising as they burn, growing and cooling from white to deep red.
void add_fireball(const platform::Blast& b, float radius, float t, Collector& out) {
  for (int i = 0; i < kFireballPuffs; ++i) {
    const float delay = random01(b.id, kFireballSalt, i, 0) * 0.1f;
    const float life = lerp(1.0f, 1.7f, random01(b.id, kFireballSalt, i, 1));
    const float age_time = t - delay;
    if (age_time < 0.0f || age_time >= life) continue;
    const float age = age_time / life;
    float direction[3];
    random_direction(b.id, kFireballSalt, i, direction);
    // Mostly sideways and up: a blast on the ground does not dig downward.
    direction[1] = std::fabs(direction[1]) * 0.8f + 0.1f;
    const float speed = radius * lerp(2.0f, 4.0f, random01(b.id, kFireballSalt, i, 2));
    const float travelled = speed * dragged_distance(age_time, 3.5f);
    const float rise = radius * 0.35f * age_time;
    float centre[3];
    for (int c = 0; c < 3; ++c) centre[c] = b.position[c] + direction[c] * travelled + kUp[c] * rise;
    const float growth = 0.6f + 1.6f * (1.0f - std::exp(-2.5f * age_time));
    const float half_size = radius * lerp(0.35f, 0.55f, random01(b.id, kFireballSalt, i, 3)) * growth;
    float colour[3];
    fire_colour(age, colour);
    const float brightness = kFireBrightness * std::pow(1.0f - age, 1.6f);
    const float spin = (random01(b.id, kFireballSalt, i, 4) - 0.5f) * 1.5f;
    const float angle = random01(b.id, kFireballSalt, i, 5) * 6.28f + spin * age_time;
    out.square(centre, half_size, angle, platform::EffectSpriteKind::BlastFire, kBlastFireU,
               i + 1,
               pack_colour(colour[0] * brightness, colour[1] * brightness, colour[2] * brightness, 1.0f),
               age);
  }
}

// Sparks and embers: thrown fast in every direction (more upward), slowed by
// the air and pulled down by gravity, drawn as short streaks along their path.
void add_sparks(const platform::Blast& b, float radius, float t, Collector& out) {
  constexpr float kDrag = 1.2f;
  constexpr float kStreakSeconds = 0.05f;  // how far back along its path a streak reaches
  for (int i = 0; i < kSparks; ++i) {
    const float life = lerp(0.5f, 1.2f, random01(b.id, kSparkSalt, i, 0));
    if (t >= life) continue;
    const float age = t / life;
    float direction[3];
    random_direction(b.id, kSparkSalt, i, direction);
    direction[1] = direction[1] * 0.6f + 0.4f;
    const float speed = radius * lerp(5.0f, 11.0f, random01(b.id, kSparkSalt, i, 1));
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

// Smoke: dark puffs that appear as the fireball fades, rise and spread for
// several seconds, lit orange from below while the fire still burns.
void add_smoke(const platform::Blast& b, float radius, float t, Collector& out) {
  for (int i = 0; i < kSmokePuffs; ++i) {
    const float delay = lerp(0.12f, 0.5f, random01(b.id, kSmokeSalt, i, 0));
    const float life = lerp(3.5f, 6.0f, random01(b.id, kSmokeSalt, i, 1));
    const float age_time = t - delay;
    if (age_time < 0.0f || age_time >= life) continue;
    const float age = age_time / life;
    float offset[3];
    random_direction(b.id, kSmokeSalt, i, offset);
    const float start_distance = radius * 0.5f * random01(b.id, kSmokeSalt, i, 2);
    float drift[3];
    random_direction(b.id, kSmokeSalt, i + 1000, drift);
    drift[1] = 0.0f;
    const float rise_speed = radius * lerp(0.5f, 1.0f, random01(b.id, kSmokeSalt, i, 3));
    const float moved = dragged_distance(age_time, 0.6f);
    float centre[3];
    for (int c = 0; c < 3; ++c)
      centre[c] = b.position[c] + offset[c] * start_distance +
                  (kUp[c] * rise_speed + drift[c] * radius * 0.3f) * moved;
    const float growth = 1.0f + 2.0f * (1.0f - std::exp(-0.7f * age_time));
    const float half_size = radius * lerp(0.5f, 0.8f, random01(b.id, kSmokeSalt, i, 4)) * growth;
    const float grey = lerp(0.10f, 0.18f, random01(b.id, kSmokeSalt, i, 5));
    // The fire's glow on the smoke's underside fades out over its first 1.2 s.
    const float glow = std::max(0.0f, 1.0f - age_time / 1.2f) * 0.7f;
    const float red = lerp(grey, 0.90f, glow), green = lerp(grey, 0.35f, glow),
                blue = lerp(grey, 0.08f, glow);
    const float fade_in = std::min(1.0f, age_time / 0.35f);
    const float fade_out = std::min(1.0f, (1.0f - age) / 0.4f);
    const float opacity = 0.65f * fade_in * fade_out;
    const float angle = random01(b.id, kSmokeSalt, i, 6) * 6.28f + 0.2f * age_time;
    out.square(centre, half_size, angle, platform::EffectSpriteKind::BlastSmoke, kBlastSmokeU,
               i + 128, pack_colour(red, green, blue, opacity), age);
  }
}

// The shockwave's dust: a ring of brown puffs racing out along the ground
// below the blast and settling.
void add_dust(const platform::Blast& b, float radius, float t, Collector& out) {
  for (int i = 0; i < kDustPuffs; ++i) {
    const float life = lerp(1.5f, 2.2f, random01(b.id, kDustSalt, i, 0));
    if (t >= life) continue;
    const float age = t / life;
    const float angle = (static_cast<float>(i) + random01(b.id, kDustSalt, i, 1) * 0.6f) /
                        static_cast<float>(kDustPuffs) * 6.2831853f;
    const float distance = radius * (0.3f + 3.0f * (1.0f - std::exp(-3.0f * t)));
    // The sprite floats about half its size above whatever exploded.
    const float centre[3] = {b.position[0] + std::cos(angle) * distance,
                             b.position[1] - radius * 0.6f,
                             b.position[2] + std::sin(angle) * distance};
    const float half_size = radius * 0.4f * (1.0f + 1.5f * (1.0f - std::exp(-2.0f * t)));
    const float opacity = 0.45f * std::min(1.0f, t / 0.08f) * (1.0f - age);
    out.square(centre, half_size, random01(b.id, kDustSalt, i, 2) * 6.28f,
               platform::EffectSpriteKind::BlastSmoke, kBlastSmokeU, i + 192,
               pack_colour(0.42f, 0.36f, 0.28f, opacity), age);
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

}  // namespace

std::vector<BlastParticle> blast_particles(const ActiveBlast& blast, const FlameView& view, float now) {
  std::vector<BlastParticle> particles;
  const float t = now - blast.start;
  if (!(t >= 0.0f) || t >= kBlastLifetime) return particles;
  const float radius = std::clamp(blast.blast.radius, kMinRadius, kMaxRadius);
  Collector out(view, particles);
  add_smoke(blast.blast, radius, t, out);
  add_dust(blast.blast, radius, t, out);
  add_fireball(blast.blast, radius, t, out);
  add_flash(blast.blast, radius, t, out);
  add_sparks(blast.blast, radius, t, out);
  return particles;
}

void draw_blasts() {
  static std::vector<ActiveBlast> active;
  static float last_now = 0.0f;
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_modern_blasts()) {
    active.clear();
    return;
  }
  const PreserveFloat preserve_float;
  const float now = ztimer::state().total_scaled;
  if (now < last_now) active.clear();  // a new mission restarts the clock
  last_now = now;

  platform::Blast incoming[16];
  for (std::size_t count; (count = renderer->take_blasts(incoming, 16)) > 0;) {
    for (std::size_t i = 0; i < count; ++i) active.push_back(ActiveBlast{incoming[i], now});
    if (count < 16) break;
  }
  active.erase(std::remove_if(active.begin(), active.end(),
                              [&](const ActiveBlast& b) { return now - b.start >= kBlastLifetime; }),
               active.end());
  if (active.size() > kMaxActiveBlasts)
    active.erase(active.begin(), active.begin() + static_cast<std::ptrdiff_t>(active.size() - kMaxActiveBlasts));
  if (active.empty()) return;

  const FlameView view = current_flame_view();
  std::vector<BlastParticle> smoke, fire;
  for (const ActiveBlast& blast : active) {
    for (BlastParticle& particle : blast_particles(blast, view, now))
      (particle.kind == platform::EffectSpriteKind::BlastSmoke ? smoke : fire).push_back(particle);
  }
  // Blended smoke goes far to near so nearer puffs cover farther ones; the
  // fire adds light, so its order does not matter, and it goes on top.
  std::stable_sort(smoke.begin(), smoke.end(),
                   [](const BlastParticle& a, const BlastParticle& b) { return a.depth > b.depth; });
  for (const std::vector<BlastParticle>* layer : {&smoke, &fire}) {
    for (const BlastParticle& particle : *layer) {
      platform::EffectSprite effect;
      effect.kind = particle.kind;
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
