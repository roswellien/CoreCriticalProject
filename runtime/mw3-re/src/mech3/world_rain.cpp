#include "mech3/world_rain.h"
#include "platform/map_lighting.hpp"  // Ours (#1019).

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "gamez/zclass/camera.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/ztwod/twod.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app_view.h"
#include "mech3/player_view.h"

namespace mech3 {
namespace {

WorldWeather g_weather;
float g_camera_ground = 0;
bool g_camera_ground_known = false;

struct CanopyState {
  CanopyField field;
  float last_time = 0, last_eye[3] = {}, last_heading = 0;
  bool have_last = false;
  float pending = 0;
  bool uploaded = false;
  bool gpu_initialized = false;
  bool gpu_active = false;
  uint32_t gpu_step_index = 0;
  float gpu_dry_elapsed = 0;
};
CanopyState g_canopy;

// A small integer hash (lowbias32): each drop and splash takes its fixed
// numbers from its index, so the rain needs no state and no game random
// numbers.
uint32_t hash32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

// A number in [0, 1) for an index and a salt (which number of that index).
float unit(uint32_t index, uint32_t salt) {
  return static_cast<float>(hash32(index * 0x9e3779b9U + hash32(salt)) >> 8) * (1.0f / 16777216.0f);
}

// a into [0, size): the box that follows the camera.
double wrap(double a, double size) { return a - size * std::floor(a / size); }

float smooth_fade(float value, float over) {
  if (!(over > 0)) return value > 0 ? 1.0f : 0.0f;
  return std::clamp(value / over, 0.0f, 1.0f);
}

// A drop falls at about a raindrop's terminal speed, 8.5 to 10.5 m/s. The
// streak is how far it falls in a short exposure, like a film camera sees it.
constexpr float kFallSpeedMin = 8.5f, kFallSpeedRange = 2.0f;
constexpr float kExposure = 0.045f;  // seconds
// How strongly a streak shows; the shader thins it across its width.
constexpr float kStreakAlpha = 0.8f;
// A cluster is this wide on each side of its drop and this much longer than
// one streak, room for its streaks to sit apart.
constexpr float kClusterHalfWidth = 0.55f;  // metres
constexpr float kClusterSpread = 1.2f;      // metres
// A raindrop is a few millimetres across. Streaks are drawn at least this many
// pixels wide so they do not flicker; past that they only grow fainter.
constexpr float kStreakHalfWidth = 0.004f;  // metres
constexpr float kMinHalfWidthPixels = 0.75f;
// The original wind speed is a per-frame step of its screen-space box; this
// many metres per second per unit gives c4's 0.2 a gentle slant (about 17
// degrees at a 10 m/s fall).
constexpr float kStockWindScale = 15.0f;
// Without a ground probe yet, the ground is taken this far below the eye (a
// mech's cockpit height).
constexpr float kEyeHeightFallback = 9.0f;
// No drop is drawn closer to the eye than this: the camera sits inside the
// cockpit canopy, and rain must not fall inside it.
constexpr float kCockpitClearance = 2.0f;

// Rain is drawn in three boxes around the eye. The near one holds single
// streaks, the ones that read as drops; the two farther ones hold clusters,
// each faded in where the box inside it fades out.
struct RainLayer {
  float share;      // of the drops
  float radius;     // the box reaches this far out from the eye
  float below;      // and from this far below the eye
  float height;     // to this far above that floor
  float fade_in;    // drops closer than this are not drawn
  float fade_over;  // and fade in over this many metres past it
  bool cluster;
};
constexpr RainLayer kLayers[3] = {
    {0.42f, 7.0f, 5.0f, 12.0f, kCockpitClearance, 2.0f, false},
    {0.33f, 18.0f, 10.0f, 26.0f, 5.5f, 2.5f, true},
    {0.25f, 45.0f, 16.0f, 46.0f, 15.0f, 5.0f, true},
};

// Splashes land in two squares around the eye: a near one for what a camera
// close to the ground sees, and a wide one for the ground ahead of a cockpit
// (whose dashboard hides the first twenty metres or so).
struct SplashLayer {
  float share;   // of the splashes
  float radius;  // the square reaches this far out from the eye
};
constexpr SplashLayer kSplashLayers[2] = {{0.35f, 20.0f}, {0.65f, 55.0f}};
// Patches fill a square this far out from the eye, each placed for this long.
constexpr float kPatchRadius = 60.0f;
constexpr double kPatchLife = 3.0;  // seconds
// A patch shows where the ground is within this height of it, and the depth
// it allows is carried as a share of kPatchToleranceScale (world_rain.h).
constexpr float kPatchHeightTolerance = 0.35f;  // metres
constexpr float kMinLookDown = 0.05f;
// The water on the cockpit glass (CanopyField), in field pixels (the field is
// kWidth = 768 across the screen, about 4.5 screen pixels each at 3440) and
// seconds.
constexpr float kMistPerSecond = 1800.0f;    // mist beads settling in a downpour
constexpr float kDropsPerSecond = 80.0f;     // drops landing in a downpour
// A drop clings until it holds enough water to slide: kRunRadius on the
// steep lower glass, more on the flatter upper glass, give or take
// kRunRadiusSpread from drop to drop. A runner goes straight down the slope at
// a speed set by the water it carries above kStopRadius, leaves kLossPerPixel
// of radius behind for every pixel it runs (a thin trail that breaks into
// beads every few pixels), and stops as a bead once it is down to kStopRadius.
constexpr float kRunRadius = 3.0f;
constexpr float kRunRadiusSpread = 1.2f;
constexpr float kStopRadius = 2.2f;
constexpr float kRunSpeed = 30.0f;           // pixels per second per pixel of radius above kStopRadius
constexpr float kRunResponse = 0.2f;         // seconds for a runner to take up its speed
constexpr float kLossPerPixel = 0.008f;      // radius left behind per pixel run
constexpr float kBeadSpacing = 5.0f;         // pixels run between trail beads, on average
constexpr float kFilmLife = 7.0f;            // seconds for mist and trails to fade (to 1/e)
constexpr float kDryRate = 0.08f;            // radius lost per second with no rain
constexpr std::size_t kMaxCanopyDrops = 4000;
// The mech's motion moves the water only gently: the glass turns with the
// camera, so turning just nudges a drop that is already running, and the
// airflow creeps the larger drops up and out only above walking pace.
constexpr float kAirflowStart = 6.0f;        // metres per second before the airflow moves water
constexpr float kAirflowPush = 0.6f;         // pixels per second per metre per second past that
constexpr float kTurnPush = 8.0f;            // pixels per second per radian per second (runners only)
constexpr float kGlassUpdatesPerSecond = 30.0f;
// Conservative dry-glass cutoff on the GPU path (no GPU readback): after this
// many dry seconds with zero rain, every drop and film value has fully dried.
constexpr float kCanopyDryCutoffSeconds = 180.0f;
// The glass is taken to be this far in front of the eye. Drops are drawn at
// that depth; the shader hides them where the cockpit's own frame or panels
// stand nearer than kCanopyClear (d3d_scene.frag).
constexpr float kGlassDistance = 0.35f;  // metres
// The wet screen pass sits this far away (metres) so the transparent sort,
// farthest first, draws it before every other effect.
constexpr float kWetScreenDistance = 50000.0f;
// The player view's camera mode with the camera in the cockpit (player_view.h).
constexpr int32_t kCockpitCameraMode = 1;
// Transparent polygons left for the game's own effects after the rain (out of
// zVideo's 6000): a heavy firefight's smoke and sparks stay well under this.
constexpr std::size_t kReservedPolygons = 2000;

struct ViewPoint {
  float p[3];
};

ViewPoint to_view(const FlameView& view, const float world[3]) {
  const float* m = view.m;
  ViewPoint out;
  for (int c = 0; c < 3; ++c) out.p[c] = world[0] * m[c] + world[1] * m[3 + c] + world[2] * m[6 + c] + m[9 + c];
  return out;
}

// A screen vertex `x`, `y` pixels from the screen centre at folded depth `z`
// (sz and rhw are near / z, as the sprites').
platform::TLVertex screen_vertex(const FlameView& view, float x, float y, float z, uint32_t colour, uint32_t specular,
                                 float u, float v) {
  const float inv = 1.0f / z;
  platform::TLVertex t;
  t.sx = x + view.cx;
  t.sy = y + view.cy;
  t.sz = inv;
  t.rhw = inv;
  t.diffuse = colour;
  t.specular = specular;
  t.tu = u, t.tv = v;
  return t;
}

// Specular alpha 0xff: no fog (TL vertices carry fog in the specular alpha).
constexpr uint32_t kNoFog = 0xff000000U;

uint32_t with_alpha(uint32_t colour, float alpha) {
  const uint32_t a = static_cast<uint32_t>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
  return (colour & 0x00ffffffU) | (a << 24);
}

// The rain's own arithmetic is not the original game's: whatever floating-point
// flags it raises are put back before the game's render carries on (the guard
// of missile_exhaust.cpp).
class PreserveFloat {
 public:
  PreserveFloat() {
    if (std::fegetenv(&saved_) != 0) throw std::runtime_error("Cannot preserve world rain FP state");
  }
  ~PreserveFloat() { std::fesetenv(&saved_); }
  PreserveFloat(const PreserveFloat&) = delete;
  PreserveFloat& operator=(const PreserveFloat&) = delete;

 private:
  std::fenv_t saved_;
};

WorldWeather effective_weather(const platform::Render3D& renderer) {
  const bool replace_stock = platform::map_lighting().has_value() &&
                             renderer.enhanced_campaign_lighting();
  return rain_for_mission(g_weather, renderer.campaign_rain_intensity(), replace_stock);
}

}  // namespace

float canopy_heading(float forward_x, float forward_z) {
  return std::atan2(forward_z, forward_x);
}

WorldWeather rain_for_mission(WorldWeather weather, float campaign, bool replace_stock) {
  if (campaign > 0.0f || replace_stock) {
    weather.intensity = campaign;
    weather.precipitation = Precipitation::Rain;
  } else if (weather.precipitation != Precipitation::Rain) {
    weather.intensity = 0.0f;
  }
  weather.intensity = std::clamp(weather.intensity, 0.0f, 1.0f);
  return weather;
}

bool rain_fan_fits(std::size_t free_polygons, std::size_t free_vertices, std::size_t vertices) {
  return free_polygons > 0 && vertices > 0 && free_vertices >= vertices;
}

WorldWeather& mission_weather() { return g_weather; }

void reset_mission_weather() {
  g_weather = WorldWeather{};
  g_camera_ground = 0;
  g_camera_ground_known = false;
  g_canopy = CanopyState{};
}

float rain_intensity_from_particles(int32_t particles) {
  if (particles <= 0) return 0;
  return std::clamp(0.85f * static_cast<float>(particles) / 100.0f, 0.2f, 1.0f);
}

void rain_wind_from_stock(float heading, float speed, float& wind_x, float& wind_z) {
  // The original blows its particles along (sin, cos) of the heading.
  wind_x = std::sin(heading) * speed * kStockWindScale;
  wind_z = std::cos(heading) * speed * kStockWindScale;
}

void rain_streaks(const WorldWeather& weather, const float eye[3], float time, std::vector<RainStreak>& out) {
  out.clear();
  if (weather.precipitation != Precipitation::Rain || !(weather.intensity > 0)) return;
  const int count = static_cast<int>(std::lround(kMaxDrops * std::clamp(weather.intensity, 0.0f, 1.0f)));
  out.reserve(static_cast<std::size_t>(count));
  int layer_end[3];
  float share_sum = 0;
  for (int l = 0; l < 3; ++l) {
    share_sum += kLayers[l].share;
    layer_end[l] = static_cast<int>(std::lround(count * share_sum));
  }
  for (int i = 0; i < count; ++i) {
    // Drop i keeps its numbers whatever the strength, so a change of strength
    // adds or takes away drops rather than moving them all.
    const uint32_t index = static_cast<uint32_t>(i);
    const RainLayer& layer = kLayers[i < layer_end[0] ? 0 : i < layer_end[1] ? 1 : 2];
    const double width = 2.0 * layer.radius;
    const double floor_y = double{eye[1]} - layer.below;
    const double left = double{eye[0]} - layer.radius, back = double{eye[2]} - layer.radius;
    const float fall = kFallSpeedMin + kFallSpeedRange * unit(index, 3);
    const double velocity[3] = {weather.wind_x, -fall, weather.wind_z};
    // The drop's place at time 0, then carried by its velocity; double keeps
    // a long mission's time from rounding the places.
    const double start[3] = {unit(index, 0) * width, unit(index, 1) * layer.height, unit(index, 2) * width};
    const double t = time;
    RainStreak s;
    s.head[0] = static_cast<float>(left + wrap(start[0] + velocity[0] * t - left, width));
    s.head[1] = static_cast<float>(floor_y + wrap(start[1] + velocity[1] * t - floor_y, layer.height));
    s.head[2] = static_cast<float>(back + wrap(start[2] + velocity[2] * t - back, width));
    const float exposure = kExposure * (0.8f + 0.4f * unit(index, 4));
    for (int c = 0; c < 3; ++c) s.tail[c] = s.head[c] - static_cast<float>(velocity[c]) * exposure;
    const float dx = s.head[0] - eye[0], dy = s.head[1] - eye[1], dz = s.head[2] - eye[2];
    const float across = std::sqrt(dx * dx + dz * dz);
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    // Faded out towards the box's edges (so wrapping never pops) and at its
    // top and floor, and faded in past the box inside it (or the cockpit).
    const float edge = smooth_fade(layer.radius - across, layer.radius * 0.35f);
    const float above_floor = static_cast<float>(s.tail[1] - floor_y);
    const float below_top = static_cast<float>(floor_y + layer.height - s.head[1]);
    const float ends = smooth_fade(std::min(above_floor, below_top), 2.0f);
    const float near = smooth_fade(distance - layer.fade_in, layer.fade_over);
    s.alpha = kStreakAlpha * edge * ends * near;
    s.cluster = layer.cluster;
    s.seed = static_cast<uint8_t>(hash32(index ^ 0x5bd1e995U) & 0xffU);
    if (s.alpha > 0.004f) out.push_back(s);
  }
}

void rain_splashes(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                   std::vector<RainSplash>& out) {
  out.clear();
  if (weather.precipitation != Precipitation::Rain || !(weather.intensity > 0)) return;
  const int count = static_cast<int>(std::lround(kMaxSplashes * std::clamp(weather.intensity, 0.0f, 1.0f)));
  out.reserve(static_cast<std::size_t>(count));
  const int near_count = static_cast<int>(std::lround(count * kSplashLayers[0].share));
  for (int i = 0; i < count; ++i) {
    const uint32_t index = static_cast<uint32_t>(i);
    const SplashLayer& layer = kSplashLayers[i < near_count ? 0 : 1];
    // Each slot lands again every life, staggered so they do not pulse together.
    const double age = double{time} / kSplashLife + unit(index, 10);
    const double cycle = std::floor(age);
    const uint32_t landing = hash32(index * 0x27d4eb2dU ^ static_cast<uint32_t>(static_cast<int64_t>(cycle)));
    RainSplash s;
    s.phase = static_cast<float>(age - cycle);
    // A spot fixed in the world for this life: a square of the world's own,
    // wrapped to lie around the eye (as the drops' boxes), so the splash
    // stays put while the camera moves and turns.
    const double width = 2.0 * layer.radius;
    const double left = double{eye[0]} - layer.radius, back = double{eye[2]} - layer.radius;
    s.base[0] = static_cast<float>(left + wrap(unit(landing, 11) * width - left, width));
    s.base[2] = static_cast<float>(back + wrap(unit(landing, 12) * width - back, width));
    const float dx = s.base[0] - eye[0], dz = s.base[2] - eye[2];
    const float distance = std::sqrt(dx * dx + dz * dz);
    // Most land near the ground under the camera; the rest spread over a band
    // of heights that widens with distance, as the land rises and falls, so
    // slopes, roofs and mechs get some too (the renderer drops those that meet
    // no surface).
    const float pick = unit(landing, 13), spread = unit(landing, 14) - 0.5f;
    const float band = pick < 0.5f ? 0.4f + 0.04f * distance : 3.0f + 0.15f * distance;
    s.base[1] = ground_y + 2.0f * spread * band;
    // Far splashes are drawn a little larger, so a cockpit sees them at all.
    s.size = (0.35f + 0.35f * unit(landing, 15)) * (1.0f + distance / 40.0f);
    const float edge = smooth_fade(layer.radius - std::max(std::fabs(dx), std::fabs(dz)), layer.radius * 0.25f);
    const float near = smooth_fade(distance - 1.5f, 1.5f);
    s.alpha = 0.85f * edge * near;
    if (s.alpha > 0.004f) out.push_back(s);
  }
}

void rain_patches(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                  std::vector<RainPatch>& out) {
  out.clear();
  if (weather.precipitation != Precipitation::Rain || !(weather.intensity > 0)) return;
  const int count = static_cast<int>(std::lround(kMaxPatches * std::clamp(weather.intensity, 0.0f, 1.0f)));
  out.reserve(static_cast<std::size_t>(count));
  // A patch keeps its place for kPatchLife seconds, long enough that its
  // impacts (each a splash's life) come and go many times, then moves on.
  constexpr double kWidth = 2.0 * kPatchRadius;
  const double left = double{eye[0]} - kPatchRadius, back = double{eye[2]} - kPatchRadius;
  for (int i = 0; i < count; ++i) {
    const uint32_t index = static_cast<uint32_t>(i);
    const double age = double{time} / kPatchLife + unit(index, 20);
    const double cycle = std::floor(age);
    const uint32_t landing = hash32(index * 0x165667b1U ^ static_cast<uint32_t>(static_cast<int64_t>(cycle)));
    RainPatch s;
    s.centre[0] = static_cast<float>(left + wrap(unit(landing, 21) * kWidth - left, kWidth));
    s.centre[2] = static_cast<float>(back + wrap(unit(landing, 22) * kWidth - back, kWidth));
    const float dx = s.centre[0] - eye[0], dz = s.centre[2] - eye[2];
    const float distance = std::sqrt(dx * dx + dz * dz);
    const float pick = unit(landing, 23), spread = unit(landing, 24) - 0.5f;
    const float band = pick < 0.6f ? 0.2f + 0.02f * distance : 3.0f + 0.15f * distance;
    s.centre[1] = ground_y + 2.0f * spread * band;
    // Seen at a slant, flat ground a little higher or lower is a lot nearer
    // or farther along the line of sight: the depth the shader allows is the
    // height allowed over the sine of the angle the eye looks down at.
    const float drop = eye[1] - s.centre[1];
    const float slant = std::sqrt(distance * distance + drop * drop);
    const float look_down = slant > 0 ? std::max(drop / slant, kMinLookDown) : 1.0f;
    s.tolerance = kPatchHeightTolerance / look_down;
    s.size = 2.5f + distance / 15.0f;
    // The impacts' clock: splash lives passed, and how far into the current one.
    const double lives = double{time} / kSplashLife;
    s.phase = static_cast<float>(lives - std::floor(lives));
    s.cycle = static_cast<uint8_t>(static_cast<int64_t>(std::floor(lives)) % kPatchCycles);
    s.seed = static_cast<uint8_t>(landing & 0xffU);
    // Faded in and out over each placement, at the square's edge, and close
    // to the eye (where the single splashes are).
    const float placement = static_cast<float>(age - cycle);
    const float lifetime = std::min(smooth_fade(placement, 0.15f), smooth_fade(1.0f - placement, 0.15f));
    const float edge = smooth_fade(kPatchRadius - std::max(std::fabs(dx), std::fabs(dz)), kPatchRadius * 0.25f);
    const float near = smooth_fade(distance - 5.0f, 3.0f);
    s.alpha = 0.9f * lifetime * edge * near;
    if (s.alpha > 0.004f) out.push_back(s);
  }
}

bool streak_fan(const RainStreak& streak, const FlameView& view, uint32_t colour, FlameFan& out) {
  float head_world[3], tail_world[3];
  float length_share = 1.0f;
  if (streak.cluster) {
    // Lengthen the quad by the spread, half beyond each end.
    float along[3], length = 0;
    for (int c = 0; c < 3; ++c) along[c] = streak.head[c] - streak.tail[c], length += along[c] * along[c];
    length = std::sqrt(length);
    if (!(length > 1e-5f)) return false;
    for (int c = 0; c < 3; ++c) {
      head_world[c] = streak.head[c] + along[c] / length * kClusterSpread * 0.5f;
      tail_world[c] = streak.tail[c] - along[c] / length * kClusterSpread * 0.5f;
    }
    length_share = length / (length + kClusterSpread);
  } else {
    for (int c = 0; c < 3; ++c) head_world[c] = streak.head[c], tail_world[c] = streak.tail[c];
  }
  const ViewPoint head = to_view(view, head_world), tail = to_view(view, tail_world);
  if (head.p[2] < view.near_plane || tail.p[2] < view.near_plane) return false;
  // A screen offset from the centre, in pixels, is the folded x (or y) over z.
  const float head_x = head.p[0] / head.p[2], head_y = head.p[1] / head.p[2];
  const float tail_x = tail.p[0] / tail.p[2], tail_y = tail.p[1] / tail.p[2];
  float along_x = tail_x - head_x, along_y = tail_y - head_y;
  const float length = std::sqrt(along_x * along_x + along_y * along_y);
  // Seen end on, a drop falling straight at the camera is a dot along any line.
  if (length > 1e-4f) along_x /= length, along_y /= length;
  else along_x = 0, along_y = 1;
  const float side_x = -along_y, side_y = along_x;
  // Pixels per metre at a point is fx_near / z in this folded space.
  const float head_drop = kStreakHalfWidth * view.fx_near / head.p[2];
  const float tail_drop = kStreakHalfWidth * view.fx_near / tail.p[2];
  const float half_width = streak.cluster ? kClusterHalfWidth : 0.0f;
  const float head_half = std::max(head_drop + half_width * view.fx_near / head.p[2], kMinHalfWidthPixels);
  const float tail_half = std::max(tail_drop + half_width * view.fx_near / tail.p[2], kMinHalfWidthPixels);
  // A drop narrower than the minimum is drawn fainter in proportion, so far
  // rain thins out instead of turning into a grey wall.
  const float thinning = std::clamp(head_drop / kMinHalfWidthPixels, 0.3f, 1.0f);
  const uint32_t tinted = with_alpha(colour, streak.alpha * thinning);
  uint32_t specular = kNoFog;
  float u0 = 0.0f;
  if (streak.cluster) {
    const uint32_t share = static_cast<uint32_t>(std::lround(std::clamp(length_share, 0.0f, 1.0f) * 255.0f));
    specular |= (uint32_t{streak.seed} << 8) | share;
    u0 = kClusterU;
  }
  auto corner = [&](const ViewPoint& at, float x, float y, float half, float sign, float u, float v) {
    return screen_vertex(view, x + side_x * half * sign, y + side_y * half * sign, at.p[2], tinted, specular, u, v);
  };
  out.count = 4;
  out.v[0] = corner(head, head_x, head_y, head_half, -1.0f, u0, 0.0f);
  out.v[1] = corner(head, head_x, head_y, head_half, 1.0f, u0 + 1.0f, 0.0f);
  out.v[2] = corner(tail, tail_x, tail_y, tail_half, 1.0f, u0 + 1.0f, 1.0f);
  out.v[3] = corner(tail, tail_x, tail_y, tail_half, -1.0f, u0, 1.0f);
  return true;
}

bool splash_fan(const RainSplash& splash, const FlameView& view, uint32_t colour, FlameFan& out) {
  const ViewPoint base = to_view(view, splash.base);
  if (base.p[2] < view.near_plane) return false;
  // Which way is up on the screen: the camera may look up or down, so take
  // the side a point a metre above the base lands on.
  const float above[3] = {splash.base[0], splash.base[1] + 1.0f, splash.base[2]};
  const ViewPoint up = to_view(view, above);
  const float base_y = base.p[1] / base.p[2];
  const float up_sign = (up.p[2] > 0 && up.p[1] / up.p[2] > base_y) ? 1.0f : -1.0f;
  // A square facing the camera with every corner at one depth, so the shader
  // can work out the impact point's depth from any of its pixels.
  const float half_x = 0.5f * splash.size * view.fx_near / base.p[2];
  const float size_y = splash.size * view.fy_near / base.p[2];
  const float centre_x = base.p[0] / base.p[2];
  const float top_y = base_y + up_sign * size_y * kSplashBaseV;
  const float bottom_y = base_y - up_sign * size_y * (1.0f - kSplashBaseV);
  const uint32_t tinted = with_alpha(colour, splash.alpha);
  // The life phase in the specular red byte; alpha 0xff keeps fog off.
  const uint32_t phase = static_cast<uint32_t>(std::lround(std::clamp(splash.phase, 0.0f, 1.0f) * 255.0f));
  const uint32_t specular = kNoFog | (phase << 16);
  // Drawn a little nearer than the impact point, so the ground just in front
  // of it does not cut the ring off; the shader adds the same back.
  const float view_distance = base.p[2] / view.inv_near;
  const float nearer = std::max(0.25f, 1.0f - kSplashDepthBias / std::max(view_distance, 1e-3f));
  const float z = std::max(base.p[2] * nearer, view.near_plane);
  out.count = 4;
  out.v[0] = screen_vertex(view, centre_x - half_x, top_y, z, tinted, specular, kSplashU, 0.0f);
  out.v[1] = screen_vertex(view, centre_x + half_x, top_y, z, tinted, specular, kSplashU + 1, 0.0f);
  out.v[2] = screen_vertex(view, centre_x + half_x, bottom_y, z, tinted, specular, kSplashU + 1, 1.0f);
  out.v[3] = screen_vertex(view, centre_x - half_x, bottom_y, z, tinted, specular, kSplashU, 1.0f);
  return true;
}

bool patch_fan(const RainPatch& patch, const FlameView& view, uint32_t colour, FlameFan& out) {
  const float half = 0.5f * patch.size;
  const float corners[4][3] = {{patch.centre[0] - half, patch.centre[1], patch.centre[2] - half},
                               {patch.centre[0] + half, patch.centre[1], patch.centre[2] - half},
                               {patch.centre[0] + half, patch.centre[1], patch.centre[2] + half},
                               {patch.centre[0] - half, patch.centre[1], patch.centre[2] + half}};
  const float u[4] = {kPatchU, kPatchU + 1, kPatchU + 1, kPatchU};
  const float cycle = static_cast<float>(patch.cycle);
  const float v[4] = {cycle, cycle, cycle + 1, cycle + 1};
  const uint32_t tinted = with_alpha(colour, patch.alpha);
  const uint32_t phase = static_cast<uint32_t>(std::lround(std::clamp(patch.phase, 0.0f, 1.0f) * 255.0f));
  const uint32_t tolerance =
      static_cast<uint32_t>(std::lround(std::clamp(patch.tolerance / kPatchToleranceScale, 0.0f, 1.0f) * 255.0f));
  const uint32_t specular = kNoFog | (phase << 16) | (uint32_t{patch.seed} << 8) | tolerance;
  out.count = 4;
  for (int k = 0; k < 4; ++k) {
    const ViewPoint at = to_view(view, corners[k]);
    // Cut at the near plane, a patch would need clipping; patches stay out
    // past the single splashes, so one reaching behind the eye is skipped.
    if (at.p[2] < view.near_plane) return false;
    // Each corner at its own depth, so every pixel of the patch knows how far
    // the flat ground it stands for is; drawn the splash bias nearer, which
    // the shader adds back.
    const float view_distance = at.p[2] / view.inv_near;
    const float nearer = std::max(0.25f, 1.0f - kSplashDepthBias / std::max(view_distance, 1e-3f));
    const float z = std::max(at.p[2] * nearer, view.near_plane);
    out.v[k] = screen_vertex(view, at.p[0] / at.p[2], at.p[1] / at.p[2], z, tinted, specular, u[k], v[k]);
  }
  return true;
}

float CanopyField::random() {
  // xorshift32: the glass's own numbers, never the game's.
  rng_ ^= rng_ << 13;
  rng_ ^= rng_ >> 17;
  rng_ ^= rng_ << 5;
  return static_cast<float>(rng_ >> 8) * (1.0f / 16777216.0f);
}

void CanopyField::set_aspect(float aspect) {
  const int height = std::clamp(static_cast<int>(std::lround(kWidth / std::max(aspect, 0.5f))), 192, 640);
  if (height == height_ && !film_.empty()) return;
  height_ = height;
  reset();
}

void CanopyField::reset() {
  drops_.clear();
  film_.assign(static_cast<std::size_t>(kWidth) * height_, 0.0f);
  rgba_.assign(static_cast<std::size_t>(kWidth) * height_ * 4, 0);
  age_ = 0;
}

void CanopyField::stamp_film(float x, float y, float radius, float amount) {
  const int x0 = std::max(0, static_cast<int>(x - radius)), x1 = std::min(kWidth - 1, static_cast<int>(x + radius));
  const int y0 = std::max(0, static_cast<int>(y - radius)), y1 = std::min(height_ - 1, static_cast<int>(y + radius));
  for (int py = y0; py <= y1; ++py)
    for (int px = x0; px <= x1; ++px) {
      const float dx = px + 0.5f - x, dy = py + 0.5f - y;
      const float fall = 1.0f - (dx * dx + dy * dy) / std::max(radius * radius, 0.25f);
      if (fall <= 0) continue;
      float& f = film_[static_cast<std::size_t>(py) * kWidth + px];
      f = std::min(1.0f, f + amount * fall);
    }
}

void CanopyField::merge() {
  // Drops whose edges touch join into one with both their water (volume goes
  // as the radius cubed). A coarse grid keeps it from comparing every pair.
  constexpr int kCell = 16;
  const int columns = kWidth / kCell + 1, rows = height_ / kCell + 1;
  std::vector<std::vector<int>> cells(static_cast<std::size_t>(columns) * rows);
  for (int i = 0; i < static_cast<int>(drops_.size()); ++i) {
    const int cx = std::clamp(static_cast<int>(drops_[i].x) / kCell, 0, columns - 1);
    const int cy = std::clamp(static_cast<int>(drops_[i].y) / kCell, 0, rows - 1);
    cells[static_cast<std::size_t>(cy) * columns + cx].push_back(i);
  }
  for (int i = 0; i < static_cast<int>(drops_.size()); ++i) {
    Drop& a = drops_[i];
    if (a.r <= 0) continue;
    const int cx = std::clamp(static_cast<int>(a.x) / kCell, 0, columns - 1);
    const int cy = std::clamp(static_cast<int>(a.y) / kCell, 0, rows - 1);
    for (int ny = std::max(0, cy - 1); ny <= std::min(rows - 1, cy + 1); ++ny)
      for (int nx = std::max(0, cx - 1); nx <= std::min(columns - 1, cx + 1); ++nx)
        for (int j : cells[static_cast<std::size_t>(ny) * columns + nx]) {
          if (j <= i) continue;
          Drop& b = drops_[j];
          if (b.r <= 0) continue;
          const float dx = a.x - b.x, dy = a.y - b.y;
          const float reach = (a.r + b.r) * 0.85f;
          if (dx * dx + dy * dy > reach * reach) continue;
          // A runner takes in what lies in its path, not the beads it has just
          // left behind it.
          if (a.running != b.running) {
            const Drop& runner = a.running ? a : b;
            const Drop& other = a.running ? b : a;
            if (other.y < runner.y) continue;
          }
          const float va = a.r * a.r * a.r, vb = b.r * b.r * b.r;
          Drop& keep = va >= vb ? a : b;
          Drop& gone = va >= vb ? b : a;
          const float share = std::min(va, vb) / (va + vb);
          keep.x += (gone.x - keep.x) * share;
          keep.y += (gone.y - keep.y) * share;
          keep.vx += (gone.vx - keep.vx) * share;
          keep.vy += (gone.vy - keep.vy) * share;
          keep.r = std::cbrt(va + vb);
          keep.running = keep.running || gone.running;
          gone.r = 0;
        }
  }
  drops_.erase(std::remove_if(drops_.begin(), drops_.end(), [](const Drop& d) { return d.r <= 0; }),
               drops_.end());
}

void CanopyField::step(float seconds, float intensity, const Motion& motion) {
  if (film_.empty()) reset();
  const float dt = std::clamp(seconds, 0.0f, 0.1f);
  if (!(dt > 0)) return;
  age_ += dt;
  const float rain = std::clamp(intensity, 0.0f, 1.0f);
  const float speed = std::max(0.0f, motion.forward);
  const float h = static_cast<float>(height_);
  // Mist and trails fade.
  const float fade = std::exp(-dt / kFilmLife);
  for (float& f : film_) f *= fade;
  // Fine mist settles: tiny beads that only wet the film.
  for (float n = kMistPerSecond * rain * dt; n > 0; n -= 1.0f) {
    if (n < 1.0f && random() > n) break;
    stamp_film(random() * kWidth, random() * h, 0.8f + random() * 0.8f, 0.08f + 0.1f * random());
  }
  // Drops land at the rain's rate; most are small.
  for (float n = kDropsPerSecond * rain * dt; n > 0; n -= 1.0f) {
    if (n < 1.0f && random() > n) break;
    Drop d;
    d.x = random() * kWidth;
    d.y = random() * h;
    // Most are tiny beads; a few are larger drops.
    const float size = random();
    d.r = 0.35f + 4.2f * size * size * size * size;
    d.seed = static_cast<uint32_t>(random() * 16777216.0f);
    drops_.push_back(d);
  }
  merge();
  // Move them.
  const std::size_t landed = drops_.size();  // beads left by runners this step are added after these
  for (std::size_t i = 0; i < landed; ++i) {
    Drop d = drops_[i];  // Adding trail beads can reallocate drops_.
    // The upper glass is nearly flat, the lower glass steep.
    const float slope = 0.2f + 0.8f * std::clamp(d.y / h, 0.0f, 1.0f);
    const float threshold =
        (kRunRadius + kRunRadiusSpread * static_cast<float>((d.seed >> 8) & 255) / 255.0f) / (0.5f + 0.5f * slope);
    if (!d.running && d.r >= threshold) d.running = true;
    if (d.running && d.r < kStopRadius) d.running = false;  // down to a bead: it stops and stays
    // The mech's motion: the airflow creeps larger drops up and out above
    // walking pace, and a turn drifts the runners sideways, steadily.
    const float grip = std::clamp((d.r - 1.2f) / 3.0f, 0.0f, 1.0f);
    const float out_x = (d.x - kWidth * 0.5f) / kWidth;
    const float push = speed > kAirflowStart ? (speed - kAirflowStart) * kAirflowPush * grip : 0.0f;
    float want_x = out_x * push * 2.0f, want_y = -push;
    if (d.running) {
      want_x -= motion.turn * kTurnPush;
      want_y += kRunSpeed * (d.r - kStopRadius) * slope;  // more water, faster
    }
    const float take = std::min(1.0f, dt / kRunResponse);
    d.vx += (want_x - d.vx) * take;
    d.vy += (want_y - d.vy) * take;
    const float old_x = d.x, old_y = d.y;
    d.x += d.vx * dt;
    d.y += d.vy * dt;
    const float moved = std::hypot(d.x - old_x, d.y - old_y);
    if (moved < 0.02f) {
      if (rain <= 0) d.r -= kDryRate * dt;
      drops_[i] = d;
      continue;
    }
    // A small kink where it reaches dry glass; on wet glass it keeps its line.
    const int ahead_x = std::clamp(static_cast<int>(d.x), 0, kWidth - 1);
    const int ahead_y = std::clamp(static_cast<int>(d.y + d.r + 1.0f), 0, height_ - 1);
    if (d.running && film_[static_cast<std::size_t>(ahead_y) * kWidth + ahead_x] < 0.03f && random() < 2.0f * dt)
      d.x += (random() - 0.5f) * 0.6f * d.r;
    // It leaves water behind: a thin wet line, and a bead every few pixels.
    for (float t = 0; t < moved; t += 0.7f)
      stamp_film(old_x + (d.x - old_x) * t / moved, old_y + (d.y - old_y) * t / moved,
                 std::max(0.6f, d.r * 0.25f), 0.15f);
    d.r -= kLossPerPixel * moved;
    d.travel += moved;
    while (d.r > 0.0f && d.travel > kBeadSpacing * (0.5f + random())) {
      d.travel -= kBeadSpacing;
      Drop bead;
      bead.x = d.x - d.vx / std::max(moved / dt, 1e-3f) * d.r * 1.2f + (random() - 0.5f) * 0.6f * d.r;
      bead.y = d.y - d.vy / std::max(moved / dt, 1e-3f) * d.r * 1.2f;
      bead.r = std::max(0.6f, d.r * (0.2f + 0.15f * random()));
      bead.seed = static_cast<uint32_t>(random() * 16777216.0f);
      drops_.push_back(bead);
    }
    if (rain <= 0) d.r -= kDryRate * dt;
    drops_[i] = d;
  }
  drops_.erase(std::remove_if(drops_.begin(), drops_.end(),
                              [&](const Drop& d) {
                                return d.r < 0.5f || d.x < -8 || d.x > kWidth + 8 || d.y < -8 || d.y > h + 8;
                              }),
               drops_.end());
  // At most kMaxCanopyDrops: the smallest go first.
  if (drops_.size() > kMaxCanopyDrops) {
    std::nth_element(drops_.begin(), drops_.begin() + (drops_.size() - kMaxCanopyDrops), drops_.end(),
                     [](const Drop& a, const Drop& b) { return a.r < b.r; });
    drops_.erase(drops_.begin(), drops_.begin() + (drops_.size() - kMaxCanopyDrops));
  }
}

const std::vector<uint8_t>& CanopyField::render() {
  if (film_.empty()) reset();
  const int out_w = render_width(), out_h = render_height();
  const float scale = static_cast<float>(kRenderScale);
  rgba_.assign(static_cast<std::size_t>(out_w) * out_h * 4, 0);
  nearest_.assign(static_cast<std::size_t>(out_w) * out_h, 1e9f);
  // The film first, smoothly widened from the simulated field.
  for (int y = 0; y < out_h; ++y) {
    const float fy = std::clamp((y + 0.5f) / scale - 0.5f, 0.0f, height_ - 1.0f);
    const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, height_ - 1);
    const float ty = fy - y0;
    for (int x = 0; x < out_w; ++x) {
      const float fx = std::clamp((x + 0.5f) / scale - 0.5f, 0.0f, kWidth - 1.0f);
      const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, kWidth - 1);
      const float tx = fx - x0;
      const float top = film_[y0 * kWidth + x0] * (1 - tx) + film_[y0 * kWidth + x1] * tx;
      const float bottom = film_[y1 * kWidth + x0] * (1 - tx) + film_[y1 * kWidth + x1] * tx;
      const float f = top * (1 - ty) + bottom * ty;
      rgba_[(static_cast<std::size_t>(y) * out_w + x) * 4 + 2] = static_cast<uint8_t>(std::min(f, 1.0f) * 255.0f + 0.5f);
      rgba_[(static_cast<std::size_t>(y) * out_w + x) * 4 + 0] = 128;
      rgba_[(static_cast<std::size_t>(y) * out_w + x) * 4 + 1] = 128;
    }
  }
  for (const Drop& d : drops_) {
    // Nearly round, as surface tension pulls it, but not a perfect circle: a
    // little squashed, flatter along its lower edge where gravity pulls, and
    // slightly irregular, the larger the more. A runner draws out behind it,
    // the faster the longer.
    const float oval = 0.10f * (static_cast<float>(d.seed & 255) / 255.0f - 0.5f);
    const float uneven = std::min(d.r / 5.0f, 1.0f);
    const float p1 = static_cast<float>((d.seed >> 8) & 1023) * 0.00614f;
    const float p2 = static_cast<float>((d.seed >> 18) & 63) * 0.0997f;
    const float c1 = std::cos(p1), s1 = std::sin(p1), c2 = std::cos(p2), s2 = std::sin(p2);
    const float tail = d.running ? 1.0f + std::min(std::hypot(d.vx, d.vy) / 80.0f, 0.8f) : 1.0f;
    const float radius = d.r * scale;  // in render texels
    const float rx = radius * (1.0f + oval), ry = radius * (1.0f - oval);
    // Write a little past the edge too (at least 1.5 texels), so filtering
    // between texels finds the bead's own coordinates there, not nothing.
    const float margin = std::min(2.0f, std::max(1.3f, 1.0f + 1.5f / std::max(radius, 0.1f)));
    const float cx = d.x * scale, cy = d.y * scale;
    const int reach_x = static_cast<int>(std::ceil(rx * margin)) + 1;
    const int reach_y = static_cast<int>(std::ceil(ry * margin * tail)) + 1;
    const uint8_t radius_code = static_cast<uint8_t>(std::clamp(radius / kBeadRadiusRange, 0.0f, 1.0f) * 255.0f + 0.5f);
    for (int py = std::max(0, static_cast<int>(cy) - reach_y); py <= std::min(out_h - 1, static_cast<int>(cy) + reach_y); ++py) {
      for (int px = std::max(0, static_cast<int>(cx) - reach_x); px <= std::min(out_w - 1, static_cast<int>(cx) + reach_x); ++px) {
        float lx = (px + 0.5f - cx) / rx;
        float ly = (py + 0.5f - cy) / ry;
        if (ly < 0) ly /= tail;  // the tail is up, behind a runner
        if (ly > 0) ly *= 1.0f + 0.22f * uneven * ly;  // the lower edge, flatter
        // Two gentle lobes from the seed bend the outline (cos and sin of the
        // direction without trigonometry per texel).
        const float length = std::sqrt(lx * lx + ly * ly);
        if (length > 1e-4f) {
          const float cs = lx / length, sn = ly / length;
          const float sn2 = 2.0f * sn * cs, cs2 = cs * cs - sn * sn;
          const float sn3 = sn * (3.0f - 4.0f * sn * sn), cs3 = cs * (4.0f * cs * cs - 3.0f);
          const float edge = 1.0f + uneven * (0.07f * (sn2 * c1 + cs2 * s1) + 0.04f * (sn3 * c2 + cs3 * s2));
          lx /= edge, ly /= edge;
        }
        const float q = lx * lx + ly * ly;
        if (q > margin * margin) continue;
        const std::size_t i = static_cast<std::size_t>(py) * out_w + px;
        if (q >= nearest_[i]) continue;  // a nearer bead owns this texel
        nearest_[i] = q;
        uint8_t* p = &rgba_[i * 4];
        p[0] = static_cast<uint8_t>(std::clamp(128.0f + lx * 63.5f, 1.0f, 255.0f));
        p[1] = static_cast<uint8_t>(std::clamp(128.0f + ly * 63.5f, 1.0f, 255.0f));
        p[3] = std::max<uint8_t>(radius_code, 1);
      }
    }
  }
  return rgba_;
}

int CanopyField::running_count() const {
  return static_cast<int>(std::count_if(drops_.begin(), drops_.end(), [](const Drop& d) { return d.running; }));
}

float CanopyField::largest_radius() const {
  float r = 0;
  for (const Drop& d : drops_) r = std::max(r, d.r);
  return r;
}

void CanopyField::add_drop(float x, float y, float radius) {
  if (film_.empty()) reset();
  Drop d;
  d.x = x, d.y = y, d.r = radius;
  d.seed = static_cast<uint32_t>(random() * 16777216.0f);
  drops_.push_back(d);
}

float CanopyField::mean_x_share() const {
  if (drops_.empty()) return 0.5f;
  float total = 0;
  for (const Drop& d : drops_) total += d.x;
  return total / drops_.size() / kWidth;
}

float CanopyField::mean_y_share() const {
  if (drops_.empty()) return 0.5f;
  float total = 0;
  for (const Drop& d : drops_) total += d.y;
  return total / drops_.size() / height_;
}

float CanopyField::film_total() const {
  float total = 0;
  for (float f : film_) total += f;
  return total;
}

bool canopy_glass_fan(const FlameView& view, float glass_z, uint32_t colour, FlameFan& out) {
  const float w = view.cx, h = view.cy;  // the screen spans the centre plus and minus these
  if (!(w > 0) || !(h > 0)) return false;
  const uint32_t tinted = (colour & 0x00ffffffU) | 0xff000000U;
  out.count = 4;
  out.v[0] = screen_vertex(view, -w, -h, glass_z, tinted, kNoFog, kCanopyFieldU, 0.0f);
  out.v[1] = screen_vertex(view, w, -h, glass_z, tinted, kNoFog, kCanopyFieldU + 1, 0.0f);
  out.v[2] = screen_vertex(view, w, h, glass_z, tinted, kNoFog, kCanopyFieldU + 1, 1.0f);
  out.v[3] = screen_vertex(view, -w, h, glass_z, tinted, kNoFog, kCanopyFieldU, 1.0f);
  return true;
}

// Lightning: slots of this many seconds each hold at most one strike.
constexpr float kLightningSlot = 14.0f;
constexpr float kSoundSpeed = 343.0f;
constexpr float kPreviewStrikeEvery = 4.5f;  // m/s: thunder trails the flash by distance / this

Lightning lightning_at(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                       float facing) {
  Lightning out;
  if (weather.precipitation != Precipitation::Rain || !(weather.intensity > 0)) return out;
  // A steady shower (training's 0.51) strikes about once a minute; a downpour
  // (c4's 0.85) in most slots.
  const float chance = std::clamp(0.25f + (weather.intensity - 0.5f) * 1.5f, 0.0f, 0.9f);
  // A preview for videos: MW3_RAIN_PREVIEW_STRIKES=seconds plays a strike
  // every kPreviewStrikeEvery seconds from then on, in front of the camera,
  // bolts and cloud flashes in turn, each with its natural pulses.
  static const char* strikes = std::getenv("MW3_RAIN_PREVIEW_STRIKES");
  float slot_length = kLightningSlot;
  float strikes_from = 0.0f;
  if (strikes) {
    strikes_from = static_cast<float>(std::atof(strikes));
    slot_length = kPreviewStrikeEvery;
    if (time < strikes_from) return out;
    time -= strikes_from;
  }
  const double slot_index = std::floor(time / slot_length);
  for (int back = 1; back >= 0; --back) {
    const double slot = slot_index - back;
    if (slot < 0) continue;
    const uint32_t id = static_cast<uint32_t>(static_cast<int64_t>(slot) & 0x7fffffff);
    // A preview for stills: MW3_RAIN_PREVIEW_LIGHTNING=seconds holds a bolt
    // strike at its first peak from that game time on (this slot's strike).
    static const char* preview = std::getenv("MW3_RAIN_PREVIEW_LIGHTNING");
    const float preview_at = preview ? static_cast<float>(std::atof(preview)) : -1.0f;
    const bool previewed = preview_at >= 0 && time >= preview_at && back == 0;
    if (!previewed && !strikes && unit(id, 101) >= chance) continue;
    const float start = strikes ? static_cast<float>(slot * slot_length) + 0.3f
                                : static_cast<float>(slot * kLightningSlot) + unit(id, 102) * (kLightningSlot - 2.0f);
    const float since = previewed ? 0.015f : time - start;
    if (since < 0 || since > 1.6f) continue;
    // Two to four pulses, the first the brightest, each a quick rise and a
    // fast fade.
    const int pulses = 2 + static_cast<int>(unit(id, 103) * 3.0f);
    float light = 0;
    float at = 0;
    for (int p = 0; p < pulses; ++p) {
      const float peak = (p == 0 ? 1.0f : 0.35f + 0.55f * unit(id, 110 + p));
      const float local = since - at;
      if (local >= 0) {
        const float rise = std::min(local / 0.015f, 1.0f);
        light = std::max(light, peak * rise * std::exp(-local / 0.07f));
      }
      at += 0.06f + 0.16f * unit(id, 120 + p);
    }
    const float distance = 450.0f + 750.0f * unit(id, 104);
    // A previewed strike stands a little off the way the camera faces, so a
    // still shows its bolt.
    const float azimuth = previewed ? facing + 15.0f
                          : strikes ? facing + (unit(id, 105) - 0.5f) * 60.0f
                                    : 360.0f * unit(id, 105);
    const bool bolt = previewed || (strikes ? (id % 2) == 0 : unit(id, 106) < 0.55f);
    // A strike's light falls off with distance; a flash inside the clouds is softer.
    const float strength = (bolt ? 1.0f : 0.6f) * std::clamp(700.0f / distance, 0.55f, 1.5f);
    out.flash = light * strength;
    out.azimuth = azimuth;
    const float height = 380.0f + 140.0f * unit(id, 107);
    // Cloud light comes from high up; a bolt's from its upper part.
    out.elevation = bolt ? std::atan2(height * 0.6f, distance) * 57.29578f : 45.0f + 25.0f * unit(id, 108);
    out.bolt = bolt && light > 0.02f;
    const float radians = azimuth * 0.017453293f;
    out.bolt_ground[0] = eye[0] + std::cos(radians) * distance;
    out.bolt_ground[1] = ground_y;
    out.bolt_ground[2] = eye[2] + std::sin(radians) * distance;
    out.bolt_height = height;
    out.bolt_alpha = std::min(light * 1.4f, 1.0f);
    out.seed = hash32(id + 7);
    out.distance = distance;
    out.since = since;
    return out;
  }
  return out;
}

int bolt_fans(const Lightning& lightning, const FlameView& view, FlameFan* out, int room) {
  if (!lightning.bolt || room <= 0) return 0;
  // The trunk: from the cloud down to the ground in jagged steps, each step
  // knocked sideways by a seeded amount; branches leave it partway down.
  constexpr int kTrunkSteps = 16;
  float trunk[kTrunkSteps + 1][3];
  const float* ground = lightning.bolt_ground;
  float drift_x = 0, drift_z = 0;
  for (int i = 0; i <= kTrunkSteps; ++i) {
    const float share = static_cast<float>(i) / kTrunkSteps;  // 0 at the top
    if (i > 0) {
      drift_x += (unit(lightning.seed, 200 + i) - 0.5f) * 70.0f;
      drift_z += (unit(lightning.seed, 300 + i) - 0.5f) * 70.0f;
    }
    // The bottom ends where it strikes.
    const float pull = share * share;
    trunk[i][0] = ground[0] + drift_x * (1.0f - pull);
    trunk[i][1] = ground[1] + lightning.bolt_height * (1.0f - share);
    trunk[i][2] = ground[2] + drift_z * (1.0f - pull);
  }
  int count = 0;
  const uint32_t colour = with_alpha(0x00dfe8ffU, lightning.bolt_alpha);
  auto segment = [&](const float a[3], const float b[3], float half_width) {
    if (count >= room) return;
    const ViewPoint head = to_view(view, a), tail = to_view(view, b);
    if (head.p[2] < view.near_plane || tail.p[2] < view.near_plane) return;
    const float head_x = head.p[0] / head.p[2], head_y = head.p[1] / head.p[2];
    const float tail_x = tail.p[0] / tail.p[2], tail_y = tail.p[1] / tail.p[2];
    float along_x = tail_x - head_x, along_y = tail_y - head_y;
    const float length = std::sqrt(along_x * along_x + along_y * along_y);
    if (!(length > 1e-3f)) return;
    along_x /= length, along_y /= length;
    const float side_x = -along_y, side_y = along_x;
    // At least a few pixels wide, so a far bolt still glows.
    const float head_half = std::max(half_width * view.fx_near / head.p[2], 3.0f);
    const float tail_half = std::max(half_width * view.fx_near / tail.p[2], 3.0f);
    FlameFan& fan = out[count++];
    fan.count = 4;
    fan.v[0] = screen_vertex(view, head_x - side_x * head_half, head_y - side_y * head_half, head.p[2], colour, kNoFog, kBoltU, 0.0f);
    fan.v[1] = screen_vertex(view, head_x + side_x * head_half, head_y + side_y * head_half, head.p[2], colour, kNoFog, kBoltU + 1, 0.0f);
    fan.v[2] = screen_vertex(view, tail_x + side_x * tail_half, tail_y + side_y * tail_half, tail.p[2], colour, kNoFog, kBoltU + 1, 1.0f);
    fan.v[3] = screen_vertex(view, tail_x - side_x * tail_half, tail_y - side_y * tail_half, tail.p[2], colour, kNoFog, kBoltU, 1.0f);
  };
  for (int i = 0; i < kTrunkSteps; ++i) segment(trunk[i], trunk[i + 1], 6.0f);
  // One to three thinner branches, each a few steps reaching out and down.
  const int branches = 1 + static_cast<int>(unit(lightning.seed, 400) * 3.0f);
  for (int b = 0; b < branches; ++b) {
    const int from = 2 + static_cast<int>(unit(lightning.seed, 410 + b) * (kTrunkSteps / 2));
    float at[3] = {trunk[from][0], trunk[from][1], trunk[from][2]};
    const float heading = unit(lightning.seed, 420 + b) * 6.2831853f;
    for (int step = 0; step < 5; ++step) {
      float next[3];
      next[0] = at[0] + std::cos(heading) * 22.0f + (unit(lightning.seed, 500 + b * 10 + step) - 0.5f) * 30.0f;
      next[1] = at[1] - 18.0f - 12.0f * unit(lightning.seed, 520 + b * 10 + step);
      next[2] = at[2] + std::sin(heading) * 22.0f + (unit(lightning.seed, 540 + b * 10 + step) - 0.5f) * 30.0f;
      segment(at, next, 3.0f);
      std::memcpy(at, next, sizeof at);
    }
  }
  return count;
}

namespace {
bool screen_pass_fan(const FlameView& view, float intensity, uint32_t colour, float u_base, float folded_z,
                     FlameFan& out) {
  const float w = view.cx, h = view.cy;
  if (!(w > 0) || !(h > 0) || !(view.fx_near != 0) || !(view.fy_near != 0)) return false;
  const uint32_t tinted = with_alpha(colour, intensity);
  // A screen offset over the folded z is the view ray: x / z = offset *
  // inv_near / fx_near (and the same in y), as streak_fan projects it.
  const float ray_x = w * view.inv_near / view.fx_near, ray_y = h * view.inv_near / view.fy_near;
  out.count = 4;
  out.v[0] = screen_vertex(view, -w, -h, folded_z, tinted, kNoFog, u_base - ray_x, -ray_y);
  out.v[1] = screen_vertex(view, w, -h, folded_z, tinted, kNoFog, u_base + ray_x, -ray_y);
  out.v[2] = screen_vertex(view, w, h, folded_z, tinted, kNoFog, u_base + ray_x, ray_y);
  out.v[3] = screen_vertex(view, -w, h, folded_z, tinted, kNoFog, u_base - ray_x, ray_y);
  return true;
}
}  // namespace

bool wet_screen_fan(const FlameView& view, float intensity, uint32_t colour, FlameFan& out) {
  return screen_pass_fan(view, intensity, colour, kWetScreenU, kWetScreenDistance * view.inv_near, out);
}

bool effects_reflection_fan(const FlameView& view, float intensity, uint32_t colour, FlameFan& out) {
  // Nearer than anything the sort sees, the cockpit glass included.
  return screen_pass_fan(view, intensity, colour, kEffectsReflectionU, view.near_plane * 1.0001f, out);
}

void set_camera_ground(float y) {
  if (!std::isfinite(y)) return;
  g_camera_ground = y;
  g_camera_ground_known = true;
}

bool world_rain_replaces_original() {
  const platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_world_rain()) return false;
  // Ours (#1019): a dry profile must hide the inherited screen streaks as well as world drops.
  if (platform::map_lighting() && renderer->enhanced_campaign_lighting()) return true;
  return effective_weather(*renderer).intensity > 0;
}

void draw_world_rain() {
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_world_rain()) return;
  const PreserveFloat preserve_float;
  const WorldWeather weather = effective_weather(*renderer);
  const float time = ztimer::state().total_scaled;
  // Surfaces wet while it rains and dry after, even under cover.
  renderer->world_rain_frame(weather.intensity, time);
  // The player view hides the mission's weather while the camera is under
  // cover (player_view.cpp, 0x0040b9a0); the world rain stays off with it.
  const uint32_t* weather_flags = program_weather_flags();
  const bool covered = weather_flags && (*weather_flags & ztwod::kHidden);
  // The camera as puff_draw sees it (missile_exhaust.cpp): the view with the
  // projection folded in.
  FlameView view;
  const float* camera = zmth::view().view.m;
  const zmth::Projection& projection = zmth::projection();
  for (int row = 0; row < 4; ++row) {
    view.m[3 * row] = camera[3 * row] * projection.fx_near;
    view.m[3 * row + 1] = camera[3 * row + 1] * projection.fy_near;
    view.m[3 * row + 2] = camera[3 * row + 2] * projection.inv_near;
  }
  view.cx = projection.cx, view.cy = projection.cy;
  view.fx_near = projection.fx_near, view.fy_near = projection.fy_near;
  view.near_plane = projection.near_z * projection.inv_near;
  view.inv_near = projection.inv_near;
  // The eye in the world: the view matrix's rows 0..2 turn a world point and
  // row 3 moves it, so the eye is minus row 3 turned back.
  float eye[3];
  for (int k = 0; k < 3; ++k)
    eye[k] = -(camera[9] * camera[3 * k] + camera[10] * camera[3 * k + 1] + camera[11] * camera[3 * k + 2]);
  const uint32_t colour = 0xff000000U | (uint32_t{weather.color[0]} << 16) | (uint32_t{weather.color[1]} << 8) |
                          uint32_t{weather.color[2]};
  // Only the player's own camera in the cockpit view has glass in front of it
  // (not the zoom window, not an outside camera).
  const PlayerView* player = program_view();
  const zcls::Node* drawn = zcls::puffer_step_camera();
  const bool cockpit = player && player->mode && player->mode->id == kCockpitCameraMode && drawn &&
                       static_cast<const zcls::Node*>(player->camera) == drawn;
  platform::EffectSprite effect;
  effect.kind = platform::EffectSpriteKind::Rain;
  const zvid::EffectSpriteScope label(effect);
  // The transparent queue is shared with the game's own smoke, fire and
  // sparks, and the game reports an error when it overflows: the rain takes
  // only what leaves them plenty of room.
  const zvid::TransparentQueue& queue = zvid::transparent_queue();
  const std::size_t free_polygons = zvid::TransparentQueue::kMaxPolys - queue.count;
  const std::size_t free_quads = (zvid::TransparentQueue::kMaxVerts - queue.vertex_count) / 4;
  const std::size_t room = std::min(free_polygons, free_quads);
  std::size_t budget = room > kReservedPolygons ? room - kReservedPolygons : 0;
  constexpr int32_t kFan = 6;  // D3DPT_TRIANGLEFAN
  FlameFan fan;
  auto queue_fan = [&]() {
    if (budget == 0 || !rain_fan_fits(zvid::TransparentQueue::kMaxPolys - queue.count,
                                      zvid::TransparentQueue::kMaxVerts - queue.vertex_count, fan.count)) {
      return false;
    }
    zvid::TLVertex* dst = zvid::queue_transparent(kFan, fan.count, nullptr);
    if (!dst) return false;
    std::memcpy(dst, fan.v, sizeof(platform::TLVertex) * fan.count);
    --budget;
    return true;
  };
  // The wet screen pass: the camera first, then the polygon (the renderer
  // draws it only while something is wet). It may use a reserved place.
  {
    float rows[12];
    for (int k = 0; k < 9; ++k) rows[k] = camera[k];
    for (int k = 0; k < 3; ++k) rows[9 + k] = eye[k];
    renderer->world_rain_camera(rows);
    if (wet_screen_fan(view, covered ? 0.0f : weather.intensity, colour, fan) && room > 0) {
      const std::size_t kept = budget;
      budget = std::max<std::size_t>(budget, 1);
      queue_fan();
      budget = kept > 0 ? kept - 1 : 0;
    }
    if (effects_reflection_fan(view, covered ? 0.0f : weather.intensity, colour, fan) && room > 1) {
      const std::size_t kept = budget;
      budget = std::max<std::size_t>(budget, 1);
      queue_fan();
      budget = kept > 0 ? kept - 1 : 0;
    }
  }
  // Lightning: the renderer lights the world and sky from it; a bolt is
  // queued like the rain (behind cover the light still shows, the bolt too).
  {
    const float ground_here = g_camera_ground_known ? g_camera_ground : eye[1] - kEyeHeightFallback;
    // The camera's facing in the sun's azimuth convention (x = cos, z = sin).
    const float facing = std::atan2(camera[8], camera[2]) * 57.29578f;
    const Lightning lightning = lightning_at(weather, eye, ground_here, time, facing);
    renderer->world_lightning(lightning.flash, lightning.azimuth, lightning.elevation);
    static FlameFan bolt[kMaxBoltQuads];
    const int quads = bolt_fans(lightning, view, bolt, kMaxBoltQuads);
    for (int i = 0; i < quads; ++i) {
      fan = bolt[i];
      if (!queue_fan()) break;
    }
  }
  if (weather.intensity > 0 && !covered) {
    const float ground = g_camera_ground_known ? g_camera_ground : eye[1] - kEyeHeightFallback;
    static std::vector<RainStreak> streaks;
    static std::vector<RainSplash> splashes;
    static std::vector<RainPatch> patches;
    rain_streaks(weather, eye, time, streaks);
    rain_splashes(weather, eye, ground, time, splashes);
    rain_patches(weather, eye, ground, time, patches);
    bool room_left = true;
    for (const RainPatch& patch : patches)
      if (room_left && patch_fan(patch, view, colour, fan)) room_left = queue_fan();
    for (const RainSplash& splash : splashes)
      if (room_left && splash_fan(splash, view, colour, fan)) room_left = queue_fan();
    for (const RainStreak& streak : streaks)
      if (room_left && streak_fan(streak, view, colour, fan)) room_left = queue_fan();
  }
  // The glass water is shelved (owner, 2026-12-12): nothing below runs unless
  // the launch asks for it.
  if (!cockpit || !renderer->wants_canopy_drops()) return;
  // The water on the glass: stepped on the game clock with the mech's motion
  // (from the eye's move and turn since the last cockpit frame), handed to
  // the renderer, and drawn as one polygon over the screen.
  auto& [field, last_time, last_eye, last_heading, have_last, pending, uploaded,
         gpu_initialized, gpu_active, gpu_step_index, gpu_dry_elapsed] = g_canopy;
  const float heading = canopy_heading(camera[2], camera[8]);  // the view's forward, in x and z
  CanopyField::Motion motion;
  const float seconds = have_last ? time - last_time : 0.0f;
  if (seconds > 0 && seconds < 0.5f) {
    const float move_x = (eye[0] - last_eye[0]) / seconds, move_z = (eye[2] - last_eye[2]) / seconds;
    motion.forward = move_x * camera[2] + move_z * camera[8];
    float turn = heading - last_heading;
    turn = std::remainder(turn, 6.283185307179586f);
    motion.turn = turn / seconds;
  }
  have_last = true;
  last_time = time, last_heading = heading;
  std::memcpy(last_eye, eye, sizeof eye);
  const float aspect = view.cy > 0 ? view.cx / view.cy : 2.4f;
  // Ours (#1148): on the live Vulkan path, cockpit droplets simulate and
  // rasterize wholly on the GPU with no CPU field stepping, rasterization,
  // texture upload or readback.
  if (renderer->wants_gpu_canopy_drops()) {
    const float rain_on_glass = covered ? 0.0f : weather.intensity;
    const bool need_reset = !gpu_initialized || seconds < 0.0f;
    if (need_reset) {
      gpu_initialized = true;
      gpu_active = false;
      gpu_step_index = 0;
      gpu_dry_elapsed = 0.0f;
      pending = 0.0f;
    }
    if (seconds > 0.0f) pending += seconds;
    if (rain_on_glass > 0.0f) {
      gpu_active = true;
      gpu_dry_elapsed = 0.0f;
    }
    float step_dt = 0.0f;
    bool finish_drying = false;
    if (pending >= 1.0f / kGlassUpdatesPerSecond) {
      step_dt = pending;
      pending = 0.0f;
      ++gpu_step_index;
      if (rain_on_glass <= 0.0f && gpu_active) {
        gpu_dry_elapsed += std::min(step_dt, 0.1f);
        if (gpu_dry_elapsed >= kCanopyDryCutoffSeconds) {
          gpu_active = false;
          gpu_dry_elapsed = 0.0f;
          finish_drying = true;
        }
      }
    }
    if (need_reset || finish_drying || (gpu_active && step_dt > 0.0f)) {
      platform::Render3D::CanopyUpdate update;
      update.dt = gpu_active ? step_dt : 0.0f;
      update.intensity = rain_on_glass;
      update.forward = motion.forward;
      update.turn = motion.turn;
      update.aspect = aspect;
      update.reset = (need_reset || finish_drying) ? 1u : 0u;
      update.seed = 0x9e3779b9U;
      update.step_index = gpu_step_index;
      renderer->canopy_update(update);
    }
    if (!gpu_active) return;
    const float glass_z = std::max(kGlassDistance * view.inv_near, view.near_plane * 1.01f);
    if (canopy_glass_fan(view, glass_z, colour, fan) && room > 0) {
      budget = std::max<std::size_t>(budget, 1);
      queue_fan();
    }
    return;
  }
  field.set_aspect(aspect);
  // Water on glass moves slowly: the field is stepped, drawn and uploaded at
  // most kGlassUpdatesPerSecond times a second; between, the glass is drawn
  // from the last upload.
  if (seconds < 0) field.reset(), pending = 0, uploaded = false;  // the clock went back: a new mission
  if (seconds > 0) pending += seconds;
  if (pending >= 1.0f / kGlassUpdatesPerSecond) {
    field.step(pending, covered ? 0.0f : weather.intensity, motion);
    pending = 0;
    if (field.drop_count() == 0 && field.film_total() < 1.0f) {
      uploaded = false;  // dry glass: draw nothing
    } else {
      const std::vector<uint8_t>& pixels = field.render();
      renderer->canopy_field(pixels.data(), field.render_width(), field.render_height());
      uploaded = true;
    }
  }
  if (!uploaded) return;
  const float glass_z = std::max(kGlassDistance * view.inv_near, view.near_plane * 1.01f);
  // The glass is one polygon; it may use one of the reserved places.
  if (canopy_glass_fan(view, glass_z, colour, fan) && room > 0) {
    budget = std::max<std::size_t>(budget, 1);
    queue_fan();
  }
}

}  // namespace mech3
