#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mech3/missile_exhaust.h"
#include "platform/render3d.h"

// Ours (#997): the Core Critical renderer's world-space rain. The original
// rain (gamez/ztwod/twod_weather, docs/weather.md) draws a hundred one-pixel
// streaks at fresh random screen spots each frame. This draws drops that fall
// through the world around the camera instead, hidden by whatever stands in
// front of them, and splashes where they land. It reads the mission's rain and
// the camera and never writes game state: every drop and splash is worked out
// from the time alone, so nothing is stored between frames and the game's
// random numbers are not used (docs/world-rain.md).
namespace mech3 {

// What falls and how hard. The game side fills it from the mission's world
// parameters; a positive campaign strength takes precedence.
// Precipitation names the kind so that later weather (snow, sand) can share it.
enum class Precipitation : uint8_t { None, Rain };
struct WorldWeather {
  Precipitation precipitation = Precipitation::None;
  float intensity = 0;           // 0 none .. 1 a downpour
  float wind_x = 0, wind_z = 0;  // world units (metres) per second
  uint8_t color[3] = {128, 128, 172};
};

// The mission's weather as its world parameters set it (mission_world.cpp),
// none between missions.
WorldWeather& mission_weather();
void reset_mission_weather();

// Azimuth in radians, increasing toward screen right.
float canopy_heading(float forward_x, float forward_z);
// Ours (#1019): an authored map's zero rain also replaces stock weather.
WorldWeather rain_for_mission(WorldWeather weather, float campaign, bool replace_stock = false);
// Screen passes can consume reserved slots before the glass pass.
bool rain_fan_fits(std::size_t free_polygons, std::size_t free_vertices, std::size_t vertices);

// A stock RAIN block's strength from its particle count: the c4 missions'
// 100 particles are heavy rain (0.85), training's 60 a steady shower (0.51).
float rain_intensity_from_particles(int32_t particles);
// A stock wind (the original's heading in radians and its per-frame speed)
// as metres per second along world x and z.
void rain_wind_from_stock(float heading, float speed, float& wind_x, float& wind_z);

// How much rain at full strength: falling quads and splashes. Together they
// stay inside the share of zVideo's transparent queue the rain may take.
constexpr int kMaxDrops = 2900;
constexpr int kMaxSplashes = 450;
constexpr int kMaxPatches = 350;
constexpr float kSplashLife = 0.32f;  // seconds from impact to gone

// One falling quad in the world: where its drop is now (the head) and where
// it was a short exposure ago (the tail), and how strongly it shows. Near the
// eye a quad is one drop's streak. Farther out it is a cluster: a wider quad
// the shader fills with a few thin streaks at different places along it, so
// distant rain is dense without a quad per drop.
struct RainStreak {
  float head[3] = {}, tail[3] = {};
  float alpha = 0;
  bool cluster = false;
  uint8_t seed = 0;  // a cluster's streak layout
};
// One splash: the impact point, its size (metres across), how far through its
// life it is (0..1) and how strongly it shows.
struct RainSplash {
  float base[3] = {};
  float size = 0;
  float phase = 0;
  float alpha = 0;
};

// A patch of ground being hit: a flat square lying at one height, which the
// shader fills with drop impacts (a brief flick of spray and a dark wet spot
// that fades) at seeded places and times, drawn only where the patch meets a
// surface. Many impacts for one quad, so the ground ahead looks rained on.
// `phase` (0..1) is the splash clock within its current life and `cycle` how
// many lives have passed (mod kPatchCycles), so each impact lands somewhere
// new every life.
struct RainPatch {
  float centre[3] = {};
  float size = 0;       // metres along each side
  float phase = 0;
  float alpha = 0;
  float tolerance = 0;  // how far (metres along the line of sight) a surface may lie from it
  uint8_t seed = 0;
  uint8_t cycle = 0;
};
constexpr int kPatchCycles = 64;

// The rain around `eye` at `time` (seconds). Each drop is fixed in the world
// and falls with the wind; a box around the camera wraps it back to the top
// once it falls through the floor, so walking does not drag the rain along.
void rain_streaks(const WorldWeather& weather, const float eye[3], float time,
                  std::vector<RainStreak>& out);
// The splashes near `eye` at `time`. Each lands at a fresh spot every life,
// fixed in the world for that life, at a height near `ground_y` (the ground
// under the camera): the renderer shows only the ones that touch a surface,
// so a spread of heights gives splashes on slopes, roofs and mechs too.
void rain_splashes(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                   std::vector<RainSplash>& out);
// The patches near `eye` at `time`, fixed in the world and at heights near
// `ground_y` like the splashes.
void rain_patches(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                  std::vector<RainPatch>& out);

// Screen polygons through a FlameView; false when the polygon is behind the
// camera. The renderer tells the shapes apart by u:
// - a streak, u 0..1 across, v 0 at the head to 1 at the tail;
// - a splash, u kSplashU..kSplashU + 1 across a square facing the camera
//   standing on its impact point (at v kSplashBaseV; v 0 at the top), its life
//   phase in the specular colour's red byte;
// - a cluster, u kClusterU..kClusterU + 1 across, v as a streak's, its layout
//   seed in the specular green byte and its streaks' length (a share of the
//   quad's) in the blue byte;
// - a patch, u kPatchU..kPatchU + 1 across it and v cycle..cycle + 1 (the
//   splash lives passed, so the shader can move each impact), its phase in the
//   specular red byte, its seed in the green byte and its tolerance (a share
//   of kPatchToleranceScale metres) in the blue byte;
// - the cockpit glass, u kCanopyFieldU..kCanopyFieldU + 1 and v 0..1 across
//   the whole screen (declared below with the canopy field).
constexpr float kSplashU = 2.0f;
constexpr float kSplashBaseV = 0.75f;
constexpr float kClusterU = 4.0f;
constexpr float kPatchU = 6.0f;
constexpr float kPatchToleranceScale = 12.0f;
// A splash is drawn this many metres nearer than its impact point; the shader
// (d3d_scene.frag) adds it back before it compares the scene depth.
constexpr float kSplashDepthBias = 0.6f;
bool streak_fan(const RainStreak& streak, const FlameView& view, uint32_t colour, FlameFan& out);
bool splash_fan(const RainSplash& splash, const FlameView& view, uint32_t colour, FlameFan& out);
bool patch_fan(const RainPatch& patch, const FlameView& view, uint32_t colour, FlameFan& out);

// The water on the cockpit glass, kept from frame to frame in screen space
// (it is visual state only: nothing the game reads). A fine mist of beads
// settles and evaporates; small drops land, grow and merge where they touch;
// a drop grown heavy enough breaks away and runs down in a wobbly path,
// leaving a thin trail that fades. Standing still lets the water build up;
// moving pushes the drops up and out with the airflow and turning pushes
// them sideways; the upper glass, nearly flat, holds drops longer than the
// steep lower glass. With no rain the water slowly dries.
class CanopyField {
 public:
  static constexpr int kWidth = 768;
  // render() draws the field this many times finer than it is simulated, so
  // the smallest beads still come out round.
  static constexpr int kRenderScale = 2;
  // Forward speed in metres per second and turn rate in radians per second
  // (positive right).
  struct Motion {
    float forward = 0, turn = 0;
  };
  // One drop on the glass, in field pixels (read-only outside the field).
  struct Drop {
    float x = 0, y = 0, r = 0;  // field pixels
    float vx = 0, vy = 0;       // field pixels per second
    uint32_t seed = 0;
    bool running = false;
    float travel = 0;  // pixels run since its last trail bead
  };
  // The field's height follows the screen's shape (width / height).
  void set_aspect(float aspect);
  void reset();
  // Advance by `seconds` of the game clock in rain of `intensity` (0..1).
  void step(float seconds, float intensity, const Motion& motion);
  // The field as RGBA8, render_width() x render_height(). Inside a bead
  // (and a little past its edge), R and G are where the texel sits within
  // the bead, 63.5 per radius (128 the centre, so -2..2 radii), and A is the bead's
  // radius in render texels / kBeadRadiusRange (0 where there is no bead).
  // B is the thin film of mist and trails. The renderer draws each bead as a
  // small lens from these (d3d_scene.frag).
  static constexpr float kBeadRadiusRange = 24.0f;
  const std::vector<uint8_t>& render();
  int width() const { return kWidth; }
  int height() const { return height_; }
  int render_width() const { return kWidth * kRenderScale; }
  int render_height() const { return height_ * kRenderScale; }
  int drop_count() const { return static_cast<int>(drops_.size()); }
  int running_count() const;
  float largest_radius() const;
  float film_total() const;
  // Where the drops are on average, as shares of the field (0 left/top, 1 right/bottom).
  float mean_x_share() const;
  float mean_y_share() const;
  const std::vector<Drop>& drops() const { return drops_; }
  // Put a drop on the glass (for tests: to follow one drop's run).
  void add_drop(float x, float y, float radius);

 private:
  float random();
  void stamp_film(float x, float y, float radius, float amount);
  void merge();
  int height_ = 160;
  float age_ = 0;
  uint32_t rng_ = 0x9e3779b9U;
  std::vector<Drop> drops_;
  std::vector<float> film_;
  std::vector<float> nearest_;  // render's scratch: the nearest bead's distance per texel, in radii squared
  std::vector<uint8_t> rgba_;
};
// The glass polygon covering the screen at the glass's depth, u kCanopyFieldU
// ..+1 and v 0..1 across it; the renderer draws it with the uploaded field.
constexpr float kCanopyFieldU = 12.0f;
bool canopy_glass_fan(const FlameView& view, float glass_z, uint32_t colour, FlameFan& out);

// The wet screen pass: one polygon over the whole screen, far behind
// everything so the transparent sort draws it first, after the opaque world.
// u is kWetScreenU plus the view ray's x over z at that corner and v its y
// over z, so the shader can rebuild any pixel's place in view space from the
// depth; the colour is the rain's (a stand-in for the sky where a reflection
// leaves the screen) with the rain's strength in its alpha.
constexpr float kWetScreenU = 100.0f;
bool wet_screen_fan(const FlameView& view, float intensity, uint32_t colour, FlameFan& out);
// The effects reflection pass: the same polygon but just past the near plane,
// so the transparent sort draws it after every other effect; u starts at
// kEffectsReflectionU. It adds the light of weapons fire, explosions and
// lightning to the same reflections.
constexpr float kEffectsReflectionU = 200.0f;
bool effects_reflection_fan(const FlameView& view, float intensity, uint32_t colour, FlameFan& out);

// Lightning in a storm. Like the rain it is worked out from the clock alone:
// the time is cut into slots, and a slot may hold one strike at a seeded
// moment, direction and distance. A strike is a few quick pulses of light;
// some show a bolt to the ground in the distance, the rest only light the
// clouds. Heavier rain strikes more often; light showers rarely.
struct Lightning {
  float flash = 0;                  // the light now (0 none .. about 1.5 at a close strike's peak)
  float azimuth = 0, elevation = 0;  // degrees, where the light comes from (the sun's convention)
  bool bolt = false;                // a bolt is showing
  float bolt_ground[3] = {};        // where it strikes the ground
  float bolt_height = 0;            // how far above the ground it starts (metres)
  float bolt_alpha = 0;             // how brightly it shows (follows the pulses)
  uint32_t seed = 0;                // its jagged shape
  float distance = 0;               // metres from the eye
  float since = 0;                  // seconds since the strike began
};
// `facing` (degrees, the camera's heading) only places a previewed strike.
Lightning lightning_at(const WorldWeather& weather, const float eye[3], float ground_y, float time,
                       float facing = 0.0f);
// A bolt as screen quads (u kBoltU..kBoltU + 1 across a segment, the shader
// drawing a white-hot core in a blue glow): a jagged trunk from the cloud to
// the ground and a branch or two. Fewer than kMaxBoltQuads.
constexpr float kBoltU = 8.0f;
constexpr int kMaxBoltQuads = 40;
int bolt_fans(const Lightning& lightning, const FlameView& view, FlameFan* out, int room);

// The ground height under the player's camera, as the view's own ground
// query found it (app_view.cpp); the eye's height less a mech's when unset.
void set_camera_ground(float y);

// The world render's puffer step, after the missile exhausts: when the
// renderer wants world rain and the mission has some, queue the splashes and
// drops as transparent polygons labelled EffectSpriteKind::Rain.
void draw_world_rain();

// Whether this frame's rain is the world rain; the original screen streaks are
// then not drawn (they still update, so the game's random numbers are used as
// before).
bool world_rain_replaces_original();

}  // namespace mech3
