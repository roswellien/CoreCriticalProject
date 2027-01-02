#pragma once
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <istream>
#include <stdexcept>
#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <utility>
#include "frontend/core_critical/renderer/geometry/resource.hpp"
#include "platform/producer_view.h"
#include "platform/drawn_camera.h"

namespace cc::geometry {
class DetailSlot;  // ours (#1003): renderer/geometry/terrain_detail.hpp
}

// What the rebuilt Direct3D layer (zvid_ddd3d.c, docs/render.md section 4)
// needs from the machine: stands in for IDirect3DDevice3 and the DirectDraw
// surfaces behind it. The game keeps its own transform, cull, clip and
// projection, so vertices arrive already in screen pixels, as the original's
// D3DTLVERTEX (FVF 0x1c4) did. FIX (A): Direct3D 6 does not exist on macOS and
// is legacy on Windows; the SDL3 GPU front end implements this, a recorder
// does for tests.
namespace platform {

struct TLVertex {                  // D3DTLVERTEX, 0x20 bytes
  float sx, sy;                    // pixels in the viewport
  float sz;                        // depth: near / z, so larger is nearer (reversed)
  float rhw;                       // 1 / w, for perspective-correct UVs
  uint32_t diffuse;                // ARGB 8888
  uint32_t specular;               // ARGB; alpha = fog factor (255 no fog)
  float tu, tv;
};
static_assert(sizeof(TLVertex) == 0x20, "TLVertex must match D3DTLVERTEX");

enum class Primitive : uint8_t { kPoints = 1, kStrip = 5, kFan = 6 };  // D3DPRIMITIVETYPE values used

// Host-only diagnostic values; no native texture or vertex layout is changed.
enum class DrawQueue : uint8_t { Immediate, Transparent, Overlay };
enum class TextureFilter : uint8_t { kDefault, kNearest, kLinear };
struct FlareSpriteDiagnostic {
  int32_t slot = -1;
  float half_size_pixels = 0;  // before clipping, in the producer's screen pixels
};

// Ours (#895): what an effect sprite is, for the Core Critical renderer's
// missile exhaust and (#997) world rain. None for every other draw. BlastFire and
// BlastSmoke (#939) are the modern big blast's particles: fire adds light, smoke is
// blended. BlastSheet (#939): a frame of an explosion flipbook sheet.
enum class EffectSpriteKind : uint8_t {
  None, MissileExhaust, MissileTrail, BlastFire, BlastSmoke, BlastSheet, Rain
};
struct EffectSprite {
  EffectSpriteKind kind = EffectSpriteKind::None;
  float life_fraction = 0;  // a trail puff's age / lifetime, 0..1
  uint8_t sheet = 0;        // BlastSheet: which sheet (platform/blast_sheets.h)
};
// The host-only labels a queued polygon keeps until its queue is flushed.
struct CpuDrawDiagnostic {
  cc::geometry::CpuReason reason = cc::geometry::CpuReason::none;
  // Owned/interned by the renderer; never a borrowed pointer. kStaticNameId
  // selects the static producer name; kNoNameId (0) is an unnamed model only.
  uint32_t name_id = cc::geometry::CpuCensus::kStaticNameId;
};
struct CpuModelIdentity {
  std::uintptr_t node_ptr = 0;
  uint32_t node_serial = 0;
  std::uintptr_t model_ptr = 0;
};
struct SpriteLabels {
  FlareSpriteDiagnostic flare{};
  EffectSprite effect{};
  CpuDrawDiagnostic cpu_diagnostic{};
};

// The render and texture-stage states the draw functions set (section 4).
struct DrawState {
  bool native_sky{};
  int32_t texture = -1;            // SetTexture(0, ...): a handle from create_texture, -1 none
  uint8_t address_u = 1;           // ADDRESSU: 1 WRAP, 3 CLAMP
  uint8_t address_v = 1;           // ADDRESSV
  bool blend = false;              // ALPHABLENDENABLE
  bool additive = false;           // SRCBLEND ONE, DESTBLEND ONE
  bool multiply = false;           // the shadow passes: SRCBLEND ZERO, DESTBLEND SRCCOLOR
  // Ours, the HD menu's gain and added-light maps (platform::MenuBackgroundGpuMap); both need
  // blend set. brighten: SRCBLEND DESTCOLOR, DESTBLEND ONE (destination * (1 + source)).
  // subtract: BLENDOP REVSUBTRACT with ONE, ONE (destination - source).
  bool brighten = false;
  bool subtract = false;
  bool unsupported_blend = false;  // Source/destination pair outside the modeled modes
  int32_t source_blend = 5, destination_blend = 6;  // D3D factors retained for failure diagnostics
  bool depth_write = true;         // ZWRITEENABLE
  bool depth_always = false;       // ZFUNC ALWAYS (overlays), else GREATEREQUAL
  bool alpha_modulate = false;     // ALPHAOP MODULATE (transparent), else SELECTARG1
  bool fog = false;                // FOGENABLE
  bool flat = false;               // SHADEMODE FLAT
  bool wireframe = false;          // FILLMODE WIREFRAME (a debug mode)
  bool color_select = false;       // COLOROP SELECTARG1: the texture's colour alone (shadow passes)
  uint8_t texcoord = 0;            // TEXCOORDINDEX: which UV set of a draw_multi vertex
  bool sharp = false;              // ours: the 2D layer, a texel a game pixel, premultiplied, scaled sharp
  // Explicit canvas sampling bypasses sharp's fractional edge smoothing.
  // kDefault preserves every existing world/HUD sampling policy.
  TextureFilter filter = TextureFilter::kDefault;
  FlareSpriteDiagnostic flare_diagnostic{};
  EffectSprite effect_sprite{};  // ours (#895)
  CpuDrawDiagnostic cpu_diagnostic{};
  DrawQueue queue = DrawQueue::Immediate;
  // Ours (#107): positively identified static native terrain/scenery from the
  // non-wrapped world partition walk. Moving/unknown/effect draws stay false.
  bool static_scenery = false;
};

inline cc::geometry::CpuReason classify_cpu_draw(Primitive primitive,
                                                 const DrawState& state) noexcept {
  using Reason = cc::geometry::CpuReason;
  switch (state.effect_sprite.kind) {
    case EffectSpriteKind::MissileExhaust: return Reason::effect_missile_exhaust;
    case EffectSpriteKind::MissileTrail: return Reason::effect_missile_trail;
    case EffectSpriteKind::BlastFire: return Reason::effect_blast_fire;
    case EffectSpriteKind::BlastSmoke: return Reason::effect_blast_smoke;
    case EffectSpriteKind::BlastSheet: return Reason::effect_blast_sheet;
    case EffectSpriteKind::Rain: return Reason::weather_rain;
    case EffectSpriteKind::None: break;
  }
  if (state.flare_diagnostic.slot >= 0) return Reason::lens_flare;
  if (state.cpu_diagnostic.reason != Reason::none) return state.cpu_diagnostic.reason;
  if (state.native_sky) return Reason::native_sky;
  if (primitive == Primitive::kPoints) return Reason::unlabelled_points;
  if (state.queue == DrawQueue::Overlay || state.depth_always) return Reason::unlabelled_overlay;
  if (state.queue == DrawQueue::Transparent || state.blend) return Reason::unlabelled_transparent;
  return Reason::unlabelled_tl_draw;
}

inline const char* fallback_cpu_draw_name(cc::geometry::CpuReason reason,
                                          Primitive primitive) noexcept {
  using Reason = cc::geometry::CpuReason;
  const bool is_strip = primitive == Primitive::kStrip;
  const bool is_points = primitive == Primitive::kPoints;
  switch (reason) {
    case Reason::unlabelled_points: return "unlabelled-points";
    case Reason::unlabelled_overlay:
      if (is_strip) return "unlabelled-overlay-strip";
      if (is_points) return "unlabelled-overlay-points";
      return "unlabelled-overlay-fan";
    case Reason::unlabelled_transparent:
      if (is_strip) return "unlabelled-transparent-strip";
      if (is_points) return "unlabelled-transparent-points";
      return "unlabelled-transparent-fan";
    case Reason::unlabelled_tl_draw:
      if (is_strip) return "unlabelled-tl-strip";
      if (is_points) return "unlabelled-tl-points";
      return "unlabelled-tl-fan";
    default: return cc::geometry::cpu_reason_name(reason);
  }
}

// A synchronous model-producer view, valid until end_model_draw(). Matrices use
// GameZ row vectors. Original polygon/light/cache work still runs within the scope.
struct ModelDrawContext {
    // The native eligibility scan already visits every polygon. Other producers
    // leave this unknown so the adapter checks their material list itself.
    std::optional<bool> has_sorted_materials;
    // Borrowed only during synchronous admission; deferred packets own their ranges.
    const std::vector<cc::geometry::TransparentPiece> *transparent_pieces = nullptr;
    // Finished raw shade/clip input. Successful synchronous admission may move
    // this vector into an immutable deferred GPU lease. The producer retains
    // continuation scalars before the call; GPU results are not read back.
    std::vector<std::uint32_t> *native_alpha_words = nullptr;
    const void *node = nullptr;
    const float *model_to_world = nullptr;
    const float *model_to_camera = nullptr;
    // Optional canonical scene view, borrowed only for this synchronous scope.
    const float *world_to_camera = nullptr;
    float near_z = 0, clip_near = 0, far_z = 0, fx_near = 0, fy_near = 0, cx = 0, cy = 0;
    float opacity = 1;
    float damage_tint_rgb[3] = {};
    float damage_tint_weight = 0;
    bool ordinary = false, morphing = false, overlay = false;
    uint32_t source_vertices = 0, source_polygons = 0;
    bool second_pass = false;
    // Ours (#1003, prototype): the carved walls of a draw-only refined terrain
    // model. Only drawn, never read by the simulation, so the GPU path may take
    // them even when the original models stay on the CPU path (legacy mode).
    bool draw_only_detail = false;
    // Ours (#107): true only for ordinary rigid static terrain/scenery walked
    // from non-wrapped world partition cells (never moving/animated/sky/fade).
    bool static_scenery = false;
    // Ours (#598): the stock producer's already-counted refusal must accompany
    // late prepared CPU fallback so begin_model_draw reuses that reason/name
    // without recounting or retaining a raw node pointer across calls.
    CpuDrawDiagnostic cpu_diagnostic{};
    // Ours (#1199): development-only stable identity metadata for FidelityFX P3a
    // moving GPU model motion. Populated only while MW34_TEMPORAL_INPUTS is on;
    // never alters existing renderer eligibility fields such as morphing.
    enum class TemporalRejectReason : uint8_t {
        None = 0,
        NoLifetime,
        Blended,
        Morphing,
        Overlay,
        Cycling,
        Height,
        WrongView,
        Sky,
    };
    struct TemporalModelMetadata {
        uint64_t node_life = 0;
        uint32_t node_serial = 0;
        uint64_t source_revision = 0;
        uint64_t load_epoch = 0;
        uintptr_t model_ptr = 0;
        int32_t prepared_skin = 0;
        const char *node_name = nullptr; // borrowed synchronously for this draw scope
        TemporalRejectReason reject_reason = TemporalRejectReason::None;
        bool cockpit = false;
        bool valid = false;
    };
  TemporalModelMetadata temporal{};
};

// Ours (#971): one native texture of the live cockpit, copied by value from
// zvid::D3DTexture (zvid_ddd3d.h): its renderer handle and D3DTADDRESS
// addressing. handle -1 means none.
struct CockpitNativeTexture {
  int32_t handle = -1;
  uint8_t address_u = 1, address_v = 1;  // 1 wrap, 3 clamp
};
// Ours (#971): the native cockpit subtree's live state for one HD cockpit draw.
// Plain values only; no native pointer reaches the renderer.
struct CockpitLiveState {
  std::array<bool, 3> cracks{}, dings{};  // crack01..03, ding01..03 active
  std::array<bool, 3> hcracks{};          // hcrack01..03 (shown until their crack is)
  std::array<CockpitNativeTexture, 3> crack_textures{}, ding_textures{};
  // Screen slot 0/1/2 = the current frame of cpit_ania/b/c.
  std::array<CockpitNativeTexture, 3> screen_textures{};
};

// Borrowed native material scope. Valid only inside the synchronous model
// scope; never store these pointers in a render-worker packet or GPU resource.
struct MaterialDrawContext {
  const void *model = nullptr;
  const void *material = nullptr;
  const void *texture_entry = nullptr;
  uint32_t polygon = 0;
};

// Opaque owned admission receipt. Implementations must keep it pointer-free
// with respect to native Node/Model/Material/TextureEntry storage.
struct DeferredMaterialBinding {
  virtual ~DeferredMaterialBinding() = default;
};

struct DeferredModelGeometry {
    virtual ~DeferredModelGeometry() = default;
};
struct QueuedModelGeometry {
    std::int32_t key{};
    std::uint32_t vertices{};
    std::shared_ptr<const DeferredModelGeometry> packet;
};

// Borrowed native player actor node, valid only during the tick callback.
struct PlayerHeadlightTick {
  const void* node = nullptr;
  uint32_t tick = 0;
  float dt = 0;
  bool shutdown = true;
  uint64_t generation = 0;
};

// Ours (#895): one rocket body in flight, for the Core Critical missile
// exhaust. World units; `axis` is a unit vector from the nozzle backwards
// (the way the flame points). `id` stays the same while that body flies.
struct MissileExhaust {
  uint64_t id = 0;
  float nozzle[3] = {};
  float axis[3] = {};
  float length = 0;  // the body's length along its axis
  float radius = 0;  // the body's largest distance from its axis
};

// Ours (#939): a big blast the renderer saw start, for the game side's modern
// explosion. The position is in world units (+Y up), the radius is the
// original blast sprite's half width there.
struct Blast {
  uint64_t id = 0;
  float position[3] = {};
  float radius = 0;
};

struct HeadlightBinding {
  unsigned key = 0;
  int button = -1;
  unsigned mouse = 0;

  static HeadlightBinding read(std::istream& bindings, unsigned key_limit) {
    auto number = [&bindings](auto& value) {
      std::string field;
      if (!(bindings >> field)) return false;
      const auto end = field.data() + field.size();
      const auto result = std::from_chars(field.data(), end, value);
      return result.ec == std::errc{} && result.ptr == end;
    };
    HeadlightBinding binding;
    std::string version, extra;
    if (!(bindings >> version) ||
        (version != "CC_MW3_HEADLIGHTS_V1" && version != "CC_MW3_HEADLIGHTS_V2") ||
        !number(binding.key) || !number(binding.button) ||
        (version == "CC_MW3_HEADLIGHTS_V2" && !number(binding.mouse)) ||
        (bindings >> extra) || !bindings.eof() || bindings.bad() ||
        binding.key >= key_limit || (binding.key && !(binding.key & 255)) ||
        binding.button < -1 || binding.button > 25 || binding.mouse > 7)
      throw std::runtime_error("Headlights: invalid input binding");
    const auto scan = binding.key & 255;
    if (scan == 0x43 || scan == 0x44 || scan == 0x57)
      throw std::runtime_error("Headlights: key reserved for capture/replay");
    return binding;
  }

  static uint32_t wheel_mask(unsigned mouse) {
    return mouse == 6 ? 1u : mouse == 7 ? 2u : 0u;
  }
};

// A held constituent stays suppressed until it is physically released.
inline bool headlight_input_down(bool raw, bool suppressed, bool& suppressed_latch) {
  suppressed_latch = raw && (suppressed || suppressed_latch);
  return raw && !suppressed_latch;
}

// Synchronous receiver restoration only. This token never enters a queue/Scene.
// Cookies belong to one receiver/reset generation; reset must make old tokens inert.
struct ProducerViewRestoreToken {
  ProducerView previous{};
  std::uintptr_t receiver_cookie = 0;
  uint64_t reset_generation = 0;
  bool active = false;
};

enum class MissionAdmission : uint8_t {
  kReady,
  kOutOfVideoMemory,
};

class Render3D {
 public:
  virtual ~Render3D() = default;
  // What the load screen names as the video driver (ours; 0x005799f0 named the DirectDraw driver).
  virtual const char* driver_name() const { return "Default"; }
  // Positive only for renderers that discard opaque typed world geometry
  // outside this 3D eye radius before it can write color or depth.
  virtual unsigned opaque_world_range() const { return 0; }
  virtual cc::geometry::Mode geometry_mode() const { return cc::geometry::Mode::legacy; }
  // Ours (#598): true only when the renderer routes eligible screen-2D primitives
  // through submit_screen_2d() instead of CPU-built TLVertex lists (partial/gpu).
  virtual bool supports_gpu_screen_2d() const noexcept { return false; }
  virtual cc::geometry::Screen2DSubmission submit_screen_2d(
      const cc::geometry::Screen2DRecord* /*records*/, std::size_t /*count*/,
      const DrawState& /*state*/, cc::geometry::CpuReason /*family*/,
      const cc::geometry::Screen2DClip& /*clip*/ = {}, bool /*hud_canvas*/ = false) {
    return cc::geometry::Screen2DSubmission::unsupported;
  }
  // Dedicated admission for a rigid replacement of a stock scenery facade.
  virtual bool wants_scenery_facade(const ModelDrawContext&) const { return false; }
  virtual cc::geometry::Submission submit_prepared_geometry(const ModelDrawContext&,
                                                            const cc::geometry::Fog&) {
    return cc::geometry::Submission::unsupported;
  }
  // Ours (#971): a pack's HD cockpit for this native cockpit root (a borrowed
  // zcls::Node). True only when the renderer will draw it in place of the
  // root's whole native subtree; every other renderer answers false.
  virtual bool wants_prepared_cockpit(const void* /*root*/) const { return false; }
  // Draws the HD cockpit at context.node's pose. False when nothing was drawn,
  // and the caller then draws the native subtree in the same frame.
  virtual bool submit_prepared_cockpit(const ModelDrawContext&, const cc::geometry::Fog&,
                                       const CockpitLiveState&) {
    return false;
  }
  // Synchronously returns GPU-generated raw work and vertices, with no native
  // state mutation on refusal. Only the native alpha ABI may use this boundary.
  virtual bool compute_native_alpha(std::vector<std::uint32_t>&) { return false; }
  virtual bool supports_sorted_model_geometry() const noexcept { return false; }
  virtual bool supports_native_alpha() const noexcept { return false; }
  virtual cc::geometry::CpuReason preflight_model_geometry(
      std::shared_ptr<const cc::geometry::Resource>, const ModelDrawContext&,
      const std::vector<cc::geometry::Material>&) {
    return cc::geometry::CpuReason::backend_refusal;
  }
  virtual void draw_deferred_model_geometry(std::shared_ptr<const DeferredModelGeometry>) {
      throw std::runtime_error("Deferred GPU model geometry is unsupported");
  }
  virtual cc::geometry::Submission submit_model_geometry(
      std::shared_ptr<const cc::geometry::Resource>, const ModelDrawContext&,
      const std::vector<cc::geometry::Material>&, const cc::geometry::Fog&) {
    return cc::geometry::Submission::unsupported;
  }
  virtual void note_cpu_model_geometry() {}
  virtual uint32_t note_cpu_model_geometry(cc::geometry::CpuReason /*reason*/,
                                           const char* /*node_name*/,
                                           const CpuModelIdentity& /*identity*/) {
    note_cpu_model_geometry();
    return 0;
  }
  virtual cc::geometry::CpuReason last_model_submission_refusal() const noexcept {
    return cc::geometry::CpuReason::backend_refusal;
  }
  // Ours (#1003, prototype): the refined, draw-only terrain model matching a
  // game model (cc::geometry::TerrainDetail), or nullptr to draw the model as
  // it is. The slot's mesh may still be loading (#1011): the model draws as
  // authored until it is there. `positions` is the model's own vertex array
  // (x, y, z each), read only to recognise the model; it is not kept.
  virtual std::shared_ptr<const cc::geometry::DetailSlot> detailed_model_slot(
      const char* /*node_name*/, const float* /*positions*/, uint32_t /*position_count*/,
      uint32_t /*polygon_count*/, std::uintptr_t /*node_id*/) const {
    return {};
  }
  virtual bool wants_model_context() const { return false; }
  // Neutral consumers may ignore transport. Core supplies its owned value and
  // CPU-packet cleanup in the consumer step; these defaults claim no such work.
  // A throwing exchange must leave the previous binding unchanged.
  virtual ProducerViewRestoreToken exchange_producer_view(const ProducerView&) { return {}; }
  virtual void restore_producer_view(const ProducerViewRestoreToken&) noexcept {}
  virtual void abandon_producer_work() noexcept {}
  virtual void reset_producer_work() noexcept {}
  // For the temporal inputs, which FSR needs: the draws that follow come from a separate pass, such as the
  // player's cockpit, that uses the main world view's camera but carries no producer view.
  virtual void set_main_camera_pass(bool) {}
  virtual void begin_gameplay_world() {}
  virtual void end_gameplay_world() {}
  // Development-only camera sidecars; all original rendering stays synchronous.
  virtual bool wants_drawn_camera() const { return false; }
  virtual void begin_drawn_frame(std::uintptr_t, std::uint32_t) {}
  virtual void capture_drawn_camera(const DrawnCamera&) {}
  virtual void end_drawn_frame(bool = true) {}
  virtual void reset_drawn_camera_history() {}
  virtual void capture_zoom_flare_depth(bool /*before_zoom*/, const ProducerRect&) {}
  virtual bool enhanced_campaign_lighting() const noexcept { return false; }
  // Typed mission-change callback from the native missions object. The
  // default is a no-op so renderers that do not care are unaffected.
  virtual void mission_changed(const MissionIdentity &) {}
  // Multiplayer and IA loads have a world even without a campaign identity.
  virtual void mission_scene_changed(const MissionIdentity& identity, bool) {
    mission_changed(identity);
  }
  // Prepares renderer state and required gameplay targets at the resolved
  // gameplay dimensions before CoreState switches modes. Other backends inherit
  // mission_scene_changed and admit the mission unchanged.
  virtual MissionAdmission prepare_mission_scene(const MissionIdentity& identity,
                                                 bool world_loaded,
                                                 uint32_t gameplay_width,
                                                 uint32_t gameplay_height) {
    (void)gameplay_width;
    (void)gameplay_height;
    mission_scene_changed(identity, world_loaded);
    return MissionAdmission::kReady;
  }
  // Prepares renderer state and required gameplay targets for a prospective or
  // actual drawable pixel size. Zero drawable dimensions fall back to the
  // renderer's current drawable. Default delegates to prepare_mission_scene().
  virtual MissionAdmission prepare_mission_scene_for_drawable(
      const MissionIdentity& identity, bool world_loaded,
      uint32_t gameplay_width, uint32_t gameplay_height,
      uint32_t drawable_width, uint32_t drawable_height) {
    (void)drawable_width;
    (void)drawable_height;
    return prepare_mission_scene(identity, world_loaded, gameplay_width, gameplay_height);
  }
  // Discards any tentative/speculative mission target set staged for an
  // uncommitted resize while preserving the last active or parked working set.
  virtual void discard_pending_mission_targets() {}
  // True when mandatory mission targets could not be reserved or rebuilt after
  // a device/target-generation invalidation, leaving no valid mission targets
  // until the engine unwinds cleanly at a safe frame boundary.
  virtual bool mission_targets_unusable() const noexcept { return false; }
  // Signals whether subsequent producer clear/canvas work belongs to a frontend
  // menu/movie canvas rather than mission gameplay, returning the prior state.
  virtual bool set_frontend_canvas(bool active) {
    (void)active;
    return false;
  }
  // The Mech Lab preview: a briefing loads its mission before the Lab opens, but the
  // chassis on the turntable is not part of that mission's scene. While this is on, a
  // renderer lights it with its configured stock lighting instead of the mission's
  // campaign profile (Operation 3's red sky tint made every paint look orange).
  virtual void set_lab_preview_lighting(bool) {}
  virtual uint32_t headlight_wheel_mask() const { return 0; }
  virtual bool wants_player_headlight_ticks() const { return false; }
  virtual void player_headlight_tick(const PlayerHeadlightTick&) {}
  // Ours (benchmark scenes, arena_headlights): these mech nodes' stock headlights
  // lit at full strength this frame, replacing the last call's. Replay only: a
  // replay has no player mech, so player_headlight_tick never runs.
  virtual void replay_headlights(const void* const* /*nodes*/, std::size_t /*count*/) {}
  virtual void retire_headlight_node(std::uintptr_t /*node*/) {}
  // Ours (#895): whether the game should draw missile exhaust flames and
  // hand over the rocket bodies in flight. Off by default: other renderers
  // see the original missiles.
  virtual bool wants_missile_exhaust() const { return false; }
  // The rocket bodies flying in the view being drawn, replacing the last
  // call's for that view (one call per world render, so the zoom view too).
  virtual void missile_exhausts(const MissileExhaust* /*bodies*/, std::size_t /*count*/) {}
  // Ours (#939): whether the game should draw modern big blasts in place of the
  // original blast sprite. Off by default: other renderers keep the sprite.
  virtual bool wants_modern_blasts() const { return false; }
  // The big blasts that started since the last call, up to `capacity`; the
  // rest wait for the next call. Returns how many were written.
  virtual std::size_t take_blasts(Blast* /*out*/, std::size_t /*capacity*/) { return 0; }
  // The fires burning now (#939): each burning wreck's original fire sprite
  // the renderer hid, as one place (its height the ground under it) and size, up to `capacity`. Asked every
  // frame; a fire is listed for as long as the game keeps drawing it. The
  // game side draws modern flames there. Only while blast_sheets_ready().
  virtual std::size_t burning_fires(Blast* /*out*/, std::size_t /*capacity*/) { return 0; }
  // The burning wrecks the game side draws flames for (#939), each as a place
  // and, as its radius, how far across the ground its fire reaches; replaces
  // the last call's. Only a fire sprite inside one is hidden and listed by
  // burning_fires: elsewhere (a weapon's hit on a living mech) it is drawn.
  virtual void wreck_fire_areas(const Blast* /*areas*/, std::size_t /*count*/) {}
  // An effect script the game started (its name), counted for the exit log so
  // the scripts behind each death can be matched to a blast type (#939).
  virtual void note_effect_script(const char* /*name*/) {}
  // One line about a modern blast starting or being merged into another, for
  // the run log (#939): what reported it, its type, place and size.
  virtual void note_blast(const char* /*line*/) {}
  // Whether every explosion flipbook sheet (platform/blast_sheets.h) is loaded
  // and ready to draw as BlastSheet sprites (#939). Without them the modern
  // blast draws its own procedural puffs.
  virtual bool blast_sheets_ready() { return false; }
  // Ours (#997): whether the game should draw the world rain (mech3/world_rain)
  // in place of the original screen streaks. Off by default: other renderers
  // see the original rain.
  virtual bool wants_world_rain() const { return false; }
  // The rain strength (0..1) the renderer's campaign table gives the mission
  // now loaded; a positive value overrides the mission's own rain strength.
  virtual float campaign_rain_intensity() const { return 0.0f; }
  // The rain falling now (0..1)
  // at the game's scaled clock in seconds, once per world render while the
  // world rain is wanted; the renderer lets surfaces wet and dry from it.
  virtual void world_rain_frame(float /*intensity*/, float /*seconds*/) {}
  // The water on the cockpit glass this frame (mech3/world_rain's canopy
  // field) in RGBA8. R and G locate the texel relative to the bead centre,
  // B holds mist and trails, and A encodes the radius. The glass polygon the game
  // queues afterwards (EffectSpriteKind::Rain, u kCanopyFieldU..+1) is drawn
  // with it, refracting the scene drawn before it.
  virtual void canopy_field(const uint8_t* /*rgba*/, int /*width*/, int /*height*/) {}
  // Ours (#1148): small weather/motion/time/reset payload for GPU-simulated
  // cockpit glass water. When wants_gpu_canopy_drops() is true, the game side
  // sends only this payload instead of stepping, rasterizing or uploading
  // CanopyField on the CPU.
  struct CanopyUpdate {
    float dt = 0.0f;           // seconds to advance this update (0 if no step due)
    float intensity = 0.0f;    // rain hitting the glass (0..1; 0 under cover)
    float forward = 0.0f;      // mech forward speed (m/s)
    float turn = 0.0f;         // camera turn rate (rad/s, positive right)
    float aspect = 2.4f;       // view width / height (sets field height)
    uint32_t reset = 0;        // nonzero to clear drops and film (mission start / clock rewind)
    uint32_t seed = 0x9e3779b9U;
    uint32_t step_index = 0;   // monotonic step counter for deterministic per-step RNG
  };
  virtual bool wants_gpu_canopy_drops() const { return false; }
  virtual void canopy_update(const CanopyUpdate& /*update*/) {}
  // Whether the game should simulate and draw the cockpit glass water at all.
  // Off by default and off unless the launch asks: when off, the canopy field
  // is never stepped, rendered or uploaded and no glass polygon is queued.
  virtual bool wants_canopy_drops() const { return false; }
  // The camera of the view whose world rain is being queued: rows 0..2 of
  // the world-to-view rotation (world axis k in view space is row k) then the
  // eye in the world. The wet screen pass (mech3/world_rain kWetScreenU) uses
  // it to find each pixel's place in the world.
  virtual void world_rain_camera(const float /*rows_and_eye*/[12]) {}
  // The lightning's light this frame (mech3/world_rain lightning_at): 0 none,
  // up to about 1.5 at a near strike's peak, from `azimuth` and `elevation`
  // in degrees (the sun's convention). The renderer lights the world, its
  // shadows and the sky with it for that moment.
  virtual void world_lightning(float /*flash*/, float /*azimuth*/, float /*elevation*/) {}
  virtual bool wants_material_context() const { return false; }
  virtual std::shared_ptr<const DeferredMaterialBinding>
  capture_deferred_material_binding(int32_t) {
    return {};
  }
  virtual void
  begin_deferred_material_draw(std::shared_ptr<const DeferredMaterialBinding>) {
  }
  virtual void end_deferred_material_draw() noexcept {}
  // Source geometry is read-only within model draw scopes. A producer that
  // changes it must invalidate before submitting another polygon.
  virtual void invalidate_material_geometry() noexcept {}

  virtual void begin_material_draw(const MaterialDrawContext &) {}
  virtual void end_material_draw() noexcept {}
  virtual void select_terrain_cell(int32_t, int32_t, int32_t) {}
  virtual void begin_model_draw(const ModelDrawContext&) {}
  virtual void end_model_draw() noexcept {}
  virtual bool replaces_model_geometry() const { return false; }
  // 0x0057b130's surfaces: RGBA8, width * height * 4 bytes. `type` is the
  // record's 1 opaque, 4 alpha plane, 5 one-bit alpha; returns a handle.
  virtual int32_t create_texture(int width, int height, const uint8_t* rgba, uint8_t type) = 0;
  virtual int32_t create_named_texture(const char*, int width, int height, const uint8_t* rgba,
                                       uint8_t type) { return create_texture(width, height, rgba, type); }
  virtual void release_texture(int32_t handle) = 0;
  // Ours: a screen image (the 2D layer's frame), a texel a pixel, so one level; else as create_texture, whose
  // textures carry mip levels on a GPU (platform/mipmaps.h).
  virtual int32_t create_screen_texture(int width, int height, const uint8_t* rgba) {
    return create_texture(width, height, rgba, 1);
  }
  // Ours: the textures' level bias (Pirate's Moon's common.gw MipBias; 0 for MW3), negative the sharper.
  virtual void set_mip_bias(float bias) { (void)bias; }
  // 0x0057baa0's reload: new pixels for a texture create_texture made, same size.
  virtual void update_texture(int32_t handle, int width, int height, const uint8_t* rgba) = 0;
  virtual void set_viewport(int x, int y, int width, int height) = 0;  // Viewport3::SetViewport2
  // Ours: the viewport set_viewport last set, so a caller that changes it can put it back. False when unknown.
  virtual bool viewport(int* x, int* y, int* width, int* height) const {
    (void)x, (void)y, (void)width, (void)height;
    return false;
  }
  // The frame clear (0x005777f0): colour when asked, depth always to 0 (reversed).
  virtual void clear(bool color, uint8_t r, uint8_t g, uint8_t b) = 0;
  // The depth inside a rect (left, top, right, bottom: pixels, exclusive)
  // back to 0, the colour kept: the depth surface's DDBLT_DEPTHFILL Blt
  // (0x00577770 through 0x00576ce0), which a HUD 3D view starts with. The
  // default draws an unseen quad there (alpha 0, blended) at depth 0 with
  // ZFUNC ALWAYS and depth writes on.
  virtual void clear_depth_rect(int left, int top, int right, int bottom) {
    DrawState s;
    s.blend = true, s.depth_write = true, s.depth_always = true;
    const float l = static_cast<float>(left), t = static_cast<float>(top), r = static_cast<float>(right),
                b = static_cast<float>(bottom);
    const TLVertex v[4] = {{l, t, 0, 1, 0, 0xff000000u, 0, 0}, {r, t, 0, 1, 0, 0xff000000u, 0, 0},
                           {r, b, 0, 1, 0, 0xff000000u, 0, 0}, {l, b, 0, 1, 0, 0xff000000u, 0, 0}};
    draw(Primitive::kFan, v, 4, s);
  }
  virtual void begin_scene() = 0;  // BeginScene (vt+0x24)
  virtual void end_scene() = 0;    // EndScene (vt+0x28)
  // DrawPrimitive (vt+0x70) with flags 0x18.
  virtual void draw(Primitive type, const TLVertex* vertices, int count, const DrawState& state) = 0;
  // DrawPrimitive with FVF 0x0c4 | uv_sets << 8 (the projected-shadow draws,
  // docs/render-shadows.md): per vertex sx, sy, sz, rhw, diffuse, specular,
  // then uv_sets (u, v) pairs, 6 + 2 * uv_sets dwords. The default draws the
  // set state.texcoord as a TLVertex, white in place of diffuse when
  // color_select, so a backend needs nothing more.
  virtual void draw_multi(Primitive type, const uint32_t* vertices, int uv_sets, int count, const DrawState& state) {
    std::vector<TLVertex> v(static_cast<size_t>(count > 0 ? count : 0));
    const int stride = 6 + 2 * uv_sets;
    const int set = state.texcoord < uv_sets ? state.texcoord : 0;
    for (int i = 0; i < count; ++i) {
      const uint32_t* s = vertices + stride * i;
      std::memcpy(&v[i], s, 24);
      std::memcpy(&v[i].tu, s + 6 + 2 * set, 8);
      if (state.color_select) v[i].diffuse |= 0x00ffffffu;
    }
    draw(type, v.data(), count, state);
  }
  virtual void set_fog_color(uint8_t r, uint8_t g, uint8_t b) = 0;  // FOGCOLOR (0x0057bcf0)
  virtual void reset_scene_resources() {}
  // Complete queued host rendering and surface asynchronous failures before a
  // window mutation, readback, world teardown or final timing report.
  virtual void drain() {}
  // Ours: the draws so far sent on (a 2D layer laid over them); for the front ends' Screen2D, which draws
  // through any renderer.
  virtual void flush() {}
  virtual void present() = 0;      // Flip, or the windowed Blt (0x0057a850 / 0x00577130)
  // FIX (A): the back buffer read back (DirectDraw's Lock read it in the exe;
  // a GPU frame has to be downloaded): 0xAARRGGBB, top row first, at the
  // back buffer's own size. False when the backend cannot.
  virtual bool read_back(std::vector<uint32_t>* argb, int* width, int* height) {
    (void)argb, (void)width, (void)height;
    return false;
  }
  // Ours (playtest W25): the frame just shown kept at its own size, put back
  // as the next frame's start (a message box's 2D over it), and let go.
  virtual bool hold_frame() { return false; }
  virtual bool restore_frame() { return false; }
  virtual void drop_frame() {}
};

// Scopes non-gameplay frontend canvas work (menus, movies, non-gameplay mode
// transition clears). Call restore() on normal exit so flush/worker errors
// propagate; unwinding restores the prior scope without throwing.
class FrontendCanvasScope {
 public:
  FrontendCanvasScope(Render3D* render, bool active)
      : render_(active ? render : nullptr) {
    if (render_) previous_ = render_->set_frontend_canvas(true);
  }
  void restore() {
    if (Render3D* render = std::exchange(render_, nullptr)) {
      try {
        render->set_frontend_canvas(previous_);
      } catch (...) {
        render->abandon_producer_work();
        throw;
      }
    }
  }
  ~FrontendCanvasScope() noexcept {
    try {
      restore();
    } catch (...) {
    }
  }
  FrontendCanvasScope(const FrontendCanvasScope&) = delete;
  FrontendCanvasScope& operator=(const FrontendCanvasScope&) = delete;

 private:
  Render3D* render_ = nullptr;
  bool previous_ = false;
};

// Ours (#507): an AI arena match's chosen time of day, as the campaign mission
// whose lighting profile it borrows ("t1m1" for dawn ...); empty for the map's
// own lighting. Set by the arena before its mission loads and read by a
// renderer when the mission changes. Purely visual: nothing in the simulation
// reads it, so AI sight and the match log are the same at every time of day.
inline std::string& arena_lighting_mission() {
  static std::string id;
  return id;
}

// Ours (benchmark scenes): weather added to a watched arena map that has none
// of its own. "rain" or empty. Visual only, like arena_lighting_mission: set
// before the mission loads and read where the mission's world params are.
inline std::string& arena_weather() {
  static std::string kind;
  return kind;
}

// Ours (benchmark scenes): every replayed mech's stock headlights lit, not only
// a player's. Set before the replay starts; read by the replay viewer.
inline bool& arena_headlights() {
  static bool on = false;
  return on;
}

// Ours (benchmark scenes): sets the three arena look globals above for one scene
// and puts back what was there when it is destroyed, also when the scene fails or
// exits early by an exception, so nothing later in the process inherits them.
class ArenaLookScope {
 public:
  ArenaLookScope(std::string lighting_mission, std::string weather, bool headlights)
      : lighting_(arena_lighting_mission()), weather_(arena_weather()),
        headlights_(arena_headlights()) {
    arena_lighting_mission() = std::move(lighting_mission);
    arena_weather() = std::move(weather);
    arena_headlights() = headlights;
  }
  ~ArenaLookScope() {
    arena_lighting_mission() = std::move(lighting_);
    arena_weather() = std::move(weather_);
    arena_headlights() = headlights_;
  }
  ArenaLookScope(const ArenaLookScope&) = delete;
  ArenaLookScope& operator=(const ArenaLookScope&) = delete;

 private:
  std::string lighting_, weather_;
  bool headlights_;
};

}  // namespace platform
