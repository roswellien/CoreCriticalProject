#pragma once
#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gamez/zrender/zrndr_blit.h"
#include "platform/prepared_hud.h"
#include "platform/prepared_menu_background.h"
#include "platform/render3d.h"

namespace sdlfe {
class FrameRenderer;
struct MenuRippleCommand {
    int32_t x{}, y{}, inner{}, outer{}, amplitude{};
    float wavelength{}, phase{};
    bool has_clip{};
    int32_t clip[4]{};
};
struct HudOptions {
  std::string mode = "original";
  std::vector<std::string> artwork;
  std::string menu_background;
  std::string menu_background_renderer = "gpu";
  bool text = true;
  // Diagnostic only: count what the menu draws without changing it. Off by default.
  bool observe_menu = false;
  // HD menu stage D (menu_sprites.h). Also off when MW3_HD_MENU_SPRITES=0.
  bool menu_sprites = true;
};
// Named-artwork selection input (issue 732 task 5 seam), populated at startup
// from mech3::HudStartupResult via sdlfe::build_hud_artwork_selection.
struct HudNamedCandidate {
  std::string key;     // public catalogue name (contract 4's catalogue)
  std::string path;    // filesystem path, used only to open the image
  std::string image_path;  // pack-relative path, shared with legacy charge labels
  size_t binding = 0;  // the binding's manifest visual index
  bool valid = false;  // registry-level validation already passed
};
struct HudLegacyFileCandidate {
  uint64_t identity = 0;   // 64-bit FNV-1a sprite identity
  std::string path;        // filesystem path, used only to open the image
  std::string image_path;  // pack-relative path, shared with named charge labels
};
struct HudLegacyBindingInput {
  size_t binding = 0;  // the binding's manifest visual index
  // Already-decoded legacy artwork (the value seam), each with its image path
  // label in `image_paths` (required when artwork is nonempty): the pack's
  // source plus that path is the shared charge/cache key across named and
  // legacy records. First identity wins within the pack's ordered bindings.
  platform::HudArtwork artwork;
  std::map<uint64_t, std::string> image_paths;
  // Validated legacy file candidates (ascending identity) decoded by GpuHud in
  // combined standalone -> pack (named then legacy) budget order, avoiding
  // early overbudget allocations.
  std::vector<HudLegacyFileCandidate> files;
};
struct HudSelectedPackInput {
  std::string source;  // pack id / source identity
  std::vector<HudNamedCandidate> named;       // named candidates (charged by public name)
  std::vector<HudLegacyBindingInput> legacy;  // legacy bindings (ascending binding index)
};
struct HudArtworkSelection {
  std::vector<HudSelectedPackInput> packs;  // selected packs, in order
  // Optional tightening of the combined decoded-image ceiling (contract 4),
  // clamped to platform::kHudDecodeLimitBytes; the default is that ceiling.
  uint64_t decoded_limit_bytes = platform::kHudDecodeLimitBytes;
};
// An instance-owned HUD draw list. The original canvas remains a CPU shadow
// for native reads; display uses owned GPU images and ordered primitives.
class GpuHud final : public zrndr::DrawObserver {
 public:
  static constexpr uint64_t kMaxFrameResolvedBytes = 32ULL * 1024 * 1024;
  static constexpr uint64_t kMaxFrameResolvedRegions = 4096;
  static constexpr uint64_t kMaxFrameStrokeVertices = 65536;
  static constexpr uint64_t kMaxFrameStrokeCommands = 16384;
  static constexpr int kMaxCircleSegments = 16384;
  static constexpr size_t kDefaultMaxCachedResources = kMaxFrameResolvedRegions + 512;
  static constexpr uint64_t kDefaultMaxCachedResourceBytes = 256ULL * 1024 * 1024;
  static constexpr size_t kMaxReasonKeys = 32;
  // Static comes and goes as heat moves, so its textures outlive a few seconds without any.
  static constexpr uint64_t kStaticTextureIdleFrames = 600;

  struct FrameStats {
    uint64_t images{};
    uint64_t points{};
    uint64_t spans{};
    uint64_t lines{};
    uint64_t circles{};
    uint64_t text_hits{};
    uint64_t resolved_regions{};
    // Panel static drawn as an overlay (#957); also counted in resolved_regions.
    uint64_t static_overlays{};
    // HD menu stage D: images drawn from a registered high-resolution artwork pack.
    uint64_t artwork_hits{};
    bool fallback{};
    std::map<std::string, uint64_t> shadow_reasons;
  };

  // `selection` is the ordered named-artwork value input (task 5 seam). The
  // default is empty: no pack artwork, only the standalone HudOptions::artwork
  // roots. The mode check runs before any decode, so original mode never
  // decodes anything.
  GpuHud(FrameRenderer& renderer, const HudOptions& options,
         const HudArtworkSelection& selection = {});
  ~GpuHud() override;
  void begin(const uint16_t* target, int width, int height, int pitch, int output_height);
  // Records menu coverage without uploading textures or submitting GPU draws.
  bool begin_observation(const uint16_t* target, int width, int height, int pitch, int output_height);
  // Records a live menu command list for deferred replay during present_16.
  bool begin_menu(const uint16_t* target, int width, int height, int pitch, int output_height,
                  bool skip_background_source = false);
  // Detaches the observer at the end of a menu frame while retaining the sealed command list.
  bool seal_menu();
  // Collects distinct texture handles referenced by the sealed menu command list for preflight.
  void collect_menu_textures(std::vector<int32_t>* out) const;
  // Marks a preflight failure on the sealed menu frame and clears its retained command list.
  void record_menu_preflight_failure();
  // Submits a sealed menu command list inside the active canvas scene or a full canvas pass.
  bool submit_menu(const platform::MenuBackgroundLayerRect* destination = nullptr,
                   bool manage_scene = true);
  bool menu_sealed() const { return menu_sealed_; }
  bool has_menu_ripples() const { return !menu_ripples_.empty(); }
  bool menu_empty() const { return commands_.empty(); }
  uint64_t menu_background_skipped() const { return menu_background_skipped_; }
  void set_resource_cache_limits(size_t max_resources, uint64_t max_bytes);
  size_t cached_resource_count() const { return resources_.size(); }
  // How often an image was hashed and converted, rather than found unchanged.
  uint64_t source_reads() const { return source_reads_; }
  bool finish();
  void cancel();
  const FrameStats& frame_stats() const { return frame_stats_; }
  void image(const zimg::Texture*, int32_t x, int32_t y, uint16_t key,
             const zrndr::BlitRect*) override;
  void pixel(const uint16_t* destination, uint16_t colour) override;
  bool line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t colour, const int32_t *clip,
            int32_t dash) override;
  bool line_list(const int32_t *points, int32_t count, const int32_t *clip,
                 uint16_t colour) override;
  bool circle(int32_t cx, int32_t cy, int32_t radius, uint16_t colour,
              const int32_t *clip) override;
  void span(const uint16_t* destination, uint32_t count, uint16_t colour) override;
  void resolved_region(const uint16_t* destination, uint32_t width, uint32_t height,
                       uint32_t pitch_bytes, const char* operation) override;
  // HUD panel static (#957): the painted noise pixels as one nearest-sampled overlay over the
  // HD panel, transparent elsewhere; false (the caller falls back) in resolved_region's refusals.
  bool static_overlay(const uint16_t* origin, uint32_t width, uint32_t height,
                      uint32_t pitch_bytes, const uint8_t* painted) override;
  bool ripple(const void *target, int32_t x, int32_t y, int32_t inner, int32_t outer,
              int32_t amplitude, float wavelength, float phase, const int32_t *clip_rect) override;
  void framebuffer_write(const void* target, const char* operation) override;

  // HD menu stage D (gpu_hud_menu_sprites.cpp, menu_sprites.h). Called after a
  // begin for a menu frame: until the frame ends, menu text and sprites are
  // drawn from output-resolution sources (text re-rasterised at menu_scale,
  // registered artwork, else the native image) instead of native pixels, and
  // blit16 reports alpha-plane images as images rather than resolved regions.
  // Does nothing when HudOptions::menu_sprites is false or MW3_HD_MENU_SPRITES
  // is 0. The presenter passes menu_presentation_scale() for the frame.
  void set_menu_presentation(float menu_scale);
  bool menu_presentation_active() const { return menu_presentation_.active; }
  bool wants_source_alpha_images() const override;
  // Registers (or replaces) one artwork image after construction. Today
  // artwork is only loaded by the constructor; this is the single path that
  // changes it later, and it bumps the generation so cached native textures
  // are rebuilt rather than kept after artwork availability changed.
  void register_menu_artwork(uint64_t identity,
                             std::shared_ptr<const platform::HudImage> image);

  // hud-redundant evidence for task 6: a named record that won a draw over a
  // matching legacy record in the same pack, with the actual key, source and
  // binding indices.
  struct HudRedundantWin {
    std::string key;
    std::string source;
    size_t binding = 0;
    size_t legacy_binding = 0;
  };
  const std::vector<HudRedundantWin>& redundant_named_wins() const { return redundant_wins_; }
  // Bytes charged so far against the combined decoded-image ceiling
  // (standalone roots, named records and legacy bindings together).
  uint64_t decoded_bytes() const { return decoded_bytes_; }

 private:
  // HD menu stage D state for the current frame; begin_frame resets it.
  struct MenuPresentation {
    bool active{};
    float scale{1};
  };
  // Draws one menu image for stage D. Returns false when the ordinary image
  // path should draw it instead (the menu background source, owned by stage C).
  bool draw_menu_sprite(const zimg::Texture* source, uint16_t key, int64_t destination_x,
                        int64_t destination_y, int64_t left, int64_t top, int64_t right,
                        int64_t bottom);
  void log_menu_artwork_miss(uint64_t identity, int width, int height);
  MenuPresentation menu_presentation_;
  std::set<uint64_t> logged_menu_artwork_misses_;
  bool menu_artwork_miss_limit_logged_{};
  bool menu_text_failure_logged_{};
  // Bumped on every artwork change after construction; folded into the
  // native image cache key (0, the constructor's artwork, folds nothing).
  uint64_t artwork_generation_{};

  struct Resource {
    std::shared_ptr<const platform::HudImage> image;
    int texture;
    uint64_t used;
  };
  struct Source {
    uint64_t hash;
    std::shared_ptr<const platform::HudImage> image;
  };
  // What one drawn image was made from, kept so the next draw can see that nothing changed.
  // Most HUD images stay the same for many frames, and comparing the bytes costs far less than
  // hashing and converting every pixel again. Everything that can change the result is here.
  struct SourceSnapshot {
    int width{}, height{};
    uint16_t key{};
    uint8_t flags{};
    bool menu_mode{};
    bool has_identity{};
    std::vector<uint8_t> pixels, alpha;  // the rows without the padding between them
    std::vector<uint16_t> palette;
    uint64_t identity{};
    // The converted image, if a draw needed it; replaced artwork and HD text never do.
    std::shared_ptr<const platform::HudImage> image;
    size_t bytes() const {
      return pixels.size() + alpha.size() + palette.size() * sizeof(uint16_t) +
             (image ? image->pixels.size() * sizeof(uint32_t) : 0);
    }
  };
  // The result of reading every pixel of a source image.
  struct SourceReading {
    uint64_t hash{}, identity{};
    std::shared_ptr<platform::HudImage> image;  // null when the image in sources_ still matches
  };
  // The processed selection input: named candidates with their decoded image
  // (null: invalid or undecodable, falls through) and budget-filtered legacy
  // bindings, sorted by public name and binding index respectively.
  struct NamedReady {
    std::string key;
    size_t binding = 0;
    std::shared_ptr<const platform::HudImage> image;
  };
  struct LegacyReady {
    std::string source;
    size_t binding = 0;
    platform::HudArtwork artwork;
  };
  struct PackReady {
    std::string source;
    std::vector<NamedReady> named;
    std::vector<LegacyReady> legacy;
  };
  std::vector<PackReady> packs_ready_;
  using ImageKey = std::pair<std::string, std::string>;
  // Charge key plus the filesystem path actually opened.
  using NamedCacheKey = std::pair<ImageKey, std::string>;
  std::map<NamedCacheKey, std::shared_ptr<const platform::HudImage>> named_cache_;
  bool has_pack_legacy_ = false;
  // Pack/source + image path accepted into the combined byte charge, shared
  // by named and legacy records (one charge per distinct path, losers too),
  // with the decoded bytes that charge covered.
  std::map<ImageKey, uint64_t> charged_paths_;
  std::map<std::string, std::string> native_to_key_;
  uint64_t decoded_bytes_ = 0;
  uint64_t decode_limit_ = platform::kHudDecodeLimitBytes;
  std::vector<HudRedundantWin> redundant_wins_;
  struct Command {
    int texture;
    unsigned first, count;
    platform::Primitive primitive;
    bool sharp;
    platform::TextureFilter filter{platform::TextureFilter::kDefault};
    int ripple_index{-1};
    // Value-carried attribution survives deferred replay; legacy recording stays neutral.
    cc::geometry::CpuReason cpu_reason{cc::geometry::CpuReason::none};
    // Ours (#598): when true, first/count index screen_2d_records_ instead of vertices_.
    bool is_screen_2d{false};
    cc::geometry::Screen2DKind screen_2d_kind{cc::geometry::Screen2DKind::rect};
    cc::geometry::Screen2DClip clip{};
  };
  void begin_frame(const uint16_t* target, int width, int height, int pitch, int output_height,
                   bool observation_only, bool menu_mode = false,
                   bool skip_background_source = false);
  // Named-artwork seam: a resolved named candidate or legacy image for one
  // mission draw, in pack order (named for the native name, then that pack's
  // matching legacy bindings). Null when nothing in any pack matches.
  std::shared_ptr<const platform::HudImage> lookup_pack_artwork(const zimg::Texture* source,
                                                                 uint64_t identity);
  // Decodes one pack/source+image path once (failures cached too) against the
  // remaining combined decode budget.
  std::shared_ptr<const platform::HudImage> decode_pack_image(const std::string& source,
                                                              const std::string& image_path,
                                                              const std::string& path);
  std::shared_ptr<const platform::HudImage> decode_named(const std::string& source,
                                                         const HudNamedCandidate& candidate);
  // Charges one already-decoded image against the combined budget, keyed by
  // pack/source + image path and shared with the named records: an already
  // charged path is accepted without charging again, a malformed value is
  // never accepted, and an overbudget value is excluded (never inserted, so
  // it cannot be accepted later — the budget only shrinks).
  bool charge_image_path(const std::string& source, const std::string& path,
                         const std::shared_ptr<const platform::HudImage>& image);
  // The snapshot for a source that would give the same result as last time, or null.
  SourceSnapshot* unchanged_source(const zimg::Texture* source, uint16_t key, bool want_identity);
  SourceSnapshot& remember_source(const zimg::Texture* source, uint16_t key, bool has_identity,
                                  uint64_t identity);
  // Hashes and converts a source. False when the frame must fall back; the reason is recorded.
  bool read_source(const zimg::Texture* source, uint16_t key, bool want_identity,
                   SourceReading& reading);
  void record_redundant(const std::string& key, const std::string& source, size_t binding,
                        size_t legacy_binding);
  void evict_old_resources();
  // The texture for one panel's static this frame, holding `pixels` (width x height, RGBA8).
  int static_texture(uint32_t width, uint32_t height, const std::vector<uint32_t> &pixels);
  void release_idle_static_textures();
  // The texture for a label's HD text. When the text changes at the same size, the label's
  // earlier texture is refilled, for the reason static_textures_ gives: the mission timer and
  // the radar's distance change often, the distance every frame while the radar has static.
  int text_texture(const zimg::Texture *source,
                   const std::shared_ptr<const platform::HudImage> &image);
  void remove_resolved_cache_entry(const platform::HudImage* image);
  struct StrokeVertex {
    float x, y, alpha;
  };
  struct StrokeClip {
    float left, top, right, bottom;
  };
  struct StrokeCommand {
    platform::Primitive primitive;
    unsigned first;
    unsigned count;
  };
  struct StrokeBatch {
    std::vector<platform::TLVertex> vertices;
    std::vector<StrokeCommand> commands;
    uint64_t expanded_vertices{};
    uint64_t vertex_budget{};
    uint64_t command_budget{};
    uint64_t command_count{};
    bool measure_only{};
  };
  struct CircleSample { float cos_a, sin_a; };
  struct StrokeScratch {
    std::vector<float> dir_x, dir_y, miter_x, miter_y;
    std::vector<StrokeVertex> core_pos, core_neg, outer_pos, outer_neg, strip;
    std::vector<CircleSample> samples;
  };
  void prepare_stroke_scratch();
  static bool clip_stroke_strip(const StrokeVertex *strip, size_t strip_count,
                                const StrokeClip &clip, uint32_t argb, StrokeBatch &batch);
  static bool clip_stroke_strip(const std::vector<StrokeVertex> &strip, const StrokeClip &clip,
                                uint32_t argb, StrokeBatch &batch) {
    return clip_stroke_strip(strip.data(), strip.size(), clip, argb, batch);
  }
  template <size_t Count>
  static bool clip_stroke_strip(const StrokeVertex (&strip)[Count], const StrokeClip &clip,
                                uint32_t argb, StrokeBatch &batch) {
    return clip_stroke_strip(strip, Count, clip, argb, batch);
  }
  static bool clip_stroke_strip(std::initializer_list<StrokeVertex> strip, const StrokeClip &clip,
                                uint32_t argb, StrokeBatch &batch) {
    return clip_stroke_strip(strip.begin(), strip.size(), clip, argb, batch);
  }
  StrokeBatch make_stroke_batch() const;
  static bool measure_unclipped_stroke(uint64_t vertices, uint64_t commands, StrokeBatch &batch);
  void commit_stroke_batch(const StrokeBatch &batch);
  bool position(const uint16_t* pointer, int& x, int& y) const;
  bool geometry_bounds(uint16_t colour, const int32_t *clip, int64_t pixel_bounds[4],
                       float bounds[4]) const;
  int texture(const std::shared_ptr<const platform::HudImage>& image);
  void rectangle(float x0, float y0, float x1, float y1, uint32_t colour, int texture = -1,
                 float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1,
                 platform::TextureFilter filter = platform::TextureFilter::kDefault);
  bool use_gpu_screen_2d() const;
  void append_screen_2d(const cc::geometry::Screen2DRecord& record,
                        cc::geometry::CpuReason cpu_reason,
                        const cc::geometry::Screen2DClip& clip);
  void draw_screen_2d_cpu_fallback(const cc::geometry::Screen2DRecord* records, size_t count,
                                   const platform::DrawState& state,
                                   const cc::geometry::Screen2DClip& clip);
  void append(platform::TLVertex vertex, int texture, platform::Primitive primitive, bool sharp,
              platform::TextureFilter filter = platform::TextureFilter::kDefault,
              cc::geometry::CpuReason cpu_reason = cc::geometry::CpuReason::none);
  void record_shadow_reason(const char* operation);
  FrameRenderer& renderer_;
  HudOptions options_;
  platform::HudArtwork artwork_;
  std::map<uint64_t, std::string> artwork_roots_;
  std::map<const platform::HudImage*, Resource> resources_;
  std::map<uint64_t, std::vector<std::shared_ptr<const platform::HudImage>>> resolved_cache_;
  // Panel static changes every frame, but its textures are kept and refilled: a new texture
  // changes the HUD's reserved texture set, which makes the game thread wait for the render
  // worker every frame (#1415). They stay out of resources_, so artwork eviction ignores them.
  struct StaticTexture {
      int texture;
      uint32_t width, height;
      uint64_t used; // the frame_ that last drew it
  };
  std::vector<StaticTexture> static_textures_;
  std::vector<uint32_t> static_pixels_; // scratch: the overlay being built
  // The image each label last drew. A weak pointer, because resources_ may evict the image: a
  // plain address could then belong to a newer image, whose texture would be taken from it.
  std::map<const zimg::Texture *, std::weak_ptr<const platform::HudImage>> last_text_images_;
  std::map<const zimg::Texture*, Source> sources_;
  std::map<const zimg::Texture*, SourceSnapshot> source_snapshots_;
  uint64_t source_reads_{};
  std::vector<platform::TLVertex> vertices_;
  std::vector<cc::geometry::Screen2DRecord> screen_2d_records_;
  std::vector<Command> commands_;
  StrokeScratch stroke_scratch_;
  std::vector<MenuRippleCommand> menu_ripples_;
  const uint16_t* target_{};
  int width_{}, height_{}, pitch_{};
  float density_{1};
  float output_pixel_width_{1};
  uint64_t lines_{}, circles_{}, static_overlays_{};
  uint64_t frame_{}, layers_{}, images_{}, hits_{}, text_hits_{}, points_{}, spans_{},
      resolved_regions_{};
  size_t max_cached_resources_{kDefaultMaxCachedResources};
  uint64_t max_cached_resource_bytes_{kDefaultMaxCachedResourceBytes};
  uint64_t resource_bytes_{};
  uint64_t frame_resolved_bytes_{};
  uint64_t frame_resolved_regions_{};
  uint64_t frame_stroke_vertices_{};
  uint64_t frame_stroke_commands_{};
  bool shadow_layer_{};
  bool observation_only_{};
  bool menu_mode_{};
  bool menu_sealed_{};
  bool skip_menu_background_source_{};
  bool menu_foreground_seen_{};
  uint64_t menu_background_skipped_{};
  uint64_t observed_draws_{};
  FrameStats frame_stats_;
  uint64_t shadow_layers_{};
  std::map<std::string, uint64_t> shadow_reasons_;
  std::set<std::string> logged_shadow_reasons_;
};
}  // namespace sdlfe
