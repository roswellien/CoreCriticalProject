#pragma once

// Ours (#971): a mech pack's HD cockpit (contract 4, Cockpits), loaded from the
// pack's files and drawn in first person in place of the native cockpit subtree.
// A binding that fails to load is dropped alone, with a logged reason, and the
// native cockpit is drawn instead.

#include "frontend/sdl/sdl_render3d.h"
#include "platform/prepared_visuals.h"
#include "renderer/surface_materials.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace zcls {
struct Node;
}

namespace cc_mw3_re {

struct PreparedBatchDraw;

// The glass is see-through with one fixed tint (owner, 2026-12-11; no texture
// alpha in the HD format). The first values, 0.35 and 0xC8DCE6, laid a heavy
// grey-blue haze over the view in the live capture; these keep only a faint
// sheen.
constexpr float kCockpitGlassOpacity = 0.13f;
constexpr std::uint32_t kCockpitGlassTint = 0xE6EEF2; // 0xRRGGBB, a faint cool white
// Decal sizes, as fractions of the smaller extent of the glass measured in the
// plane facing the eye, set against the native marks (2026-12-12). The
// Bushwacker's dings are 0.14 to 0.21 units across on a window 0.65 units
// tall, about a quarter of it, so a ding is 0.25. Its crack quarters reach
// 0.23 to 0.46 units, but along a pane edge and faint at their far end; a
// crack decal mirrors the quarter into a whole star, four times its area, so
// it is 0.4: lines about a sixth of the extent long each way from the impact
// once faded, the native crack's dense part. Each slot keeps the place it had
// (kDecalPlacementFraction), so every decal stays on the glass.
constexpr double kCrackDecalFraction = 0.4;
constexpr double kDingDecalFraction = 0.25;
// The decal slots' offsets from the glass centre are in units of this
// fraction of the extent (the decal size they were placed with, 2026-12-11).
constexpr double kDecalPlacementFraction = 0.4;

// The marks file is small JSON; anything larger is refused before it is read.
constexpr std::uint64_t kCockpitMarksMaxBytes = 65536;
// BWMESH 4 is skinned and BWMESH 7 needs the Orion hip-guard batches; neither
// can be a cockpit.
constexpr bool cockpit_mesh_version_accepted(unsigned version) {
    return version == 1 || version == 2 || version == 3 || version == 5 || version == 6;
}

// The picture a crack or ding decal draws, made once per picture (owner,
// 2026-12-12) from the full-precision library image (an installed HD texture
// bank's when there is one), or from the uploaded pixels when no library has
// it. The copy is resampled to kDecalImageMinSize..kDecalImageMaxSize texels a
// side: area-averaged when it shrinks, bilinear with a light alpha blur when
// it grows (a small one-bit-alpha picture), colour weighted by alpha so no
// fringe bleeds in. Its alpha then fades to 0 toward the edges with a radial
// falloff, so no edge of the quad shows. Pixels are RGBA bytes packed
// little-endian (R in the low byte), as the renderer's texture table holds them.
//
// The stock crack picture (cpit_crack01) is a quarter of a radial crack, its
// impact in one corner; the native crack quads map it as is, with the impact
// at a corner of a window pane. A decal floats on the glass, so a quarter
// layout mirrors the picture into a 2 x 2 star with the impact at the centre
// (the impact corner is the one holding the most alpha). Dings are centred.
constexpr unsigned kDecalImageMinSize = 256;
constexpr unsigned kDecalImageMaxSize = 1024;
enum class DecalLayout { centred, quarter };
struct DecalImage {
    unsigned width{}, height{};
    std::vector<std::uint32_t> pixels;
};
DecalImage make_decal_image(const std::vector<std::uint32_t> &pixels, unsigned width,
                            unsigned height, DecalLayout layout = DecalLayout::centred);
// The radial edge fade: 1 inside half the decal's radius, 0 from 0.9 of it
// outwards, smooth between. `u` and `v` run 0..1 across the decal.
float decal_edge_fade(float u, float v);

// cockpit-marks-v1: which HD materials are glass and which feed screen slots.
struct CockpitMarks {
    std::vector<std::string> glass;
    std::vector<std::pair<unsigned, std::string>> screens; // slot 0..15, material
};
// Throws PackVisualError("cockpit-marks-invalid", why) on any rule break.
CockpitMarks read_cockpit_marks(const std::string &text);

// Which mech a native cockpit root hangs under. The cockpit is keyed by the
// mech's roster model, never by the _hud.flt name: a borrowed cockpit loads
// another mech's file (mech_lib.cpp:105-113) but still hangs under this mech's
// torso (Torso::set_cockpit, mech_parts.cpp:756-768).
struct CockpitOwner {
    std::string model;
    const zcls::Node *mech_root{};
};
std::optional<CockpitOwner> cockpit_owner(const zcls::Node *cockpit_root);

class PreparedCockpits {
  public:
    struct Cockpit {
        std::string model, pack;
        ::platform::prepared::Mesh mesh;
        ::platform::prepared::Textures textures;
        ::platform::prepared::Normals normals;
        std::shared_ptr<::mw34::materials::SurfaceMaterialPack> surface_materials;
        std::vector<std::shared_ptr<const ::mw34::materials::HeightBinding>> height_bindings;
        // Draw order: opaque batches, then screens, then glass, then decals.
        std::vector<std::size_t> opaque, glass;
        std::vector<std::pair<unsigned, std::size_t>> screens; // slot, batch
        // Root-space glass geometry for the crack and ding decals: the
        // area-weighted centroid and every glass vertex position.
        std::array<double, 3> glass_centroid{};
        std::vector<std::array<double, 3>> glass_vertices;
        mutable bool disabled{};
        mutable bool logged_decal_skip{}, logged_missing_decal{};
    };

    PreparedCockpits() = default;
    PreparedCockpits(const std::vector<sdlfe::PreparedCockpitBinding> &bindings,
                     const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &budget);

    // Loaded cockpits only; dropped bindings never count.
    bool empty() const { return cockpits_.empty(); }
    std::size_t size() const { return cockpits_.size(); }
    // The loaded, enabled cockpit for this native cockpit root, or null.
    const Cockpit *binding_for(const zcls::Node *root) const;
    // The draws for one frame at context.node's pose, in draw order: opaque
    // batches, screens, glass, then decals. Everything is built before any is
    // emitted. Empty after a runtime fault, which disables the cockpit for the
    // session so the native cockpit is drawn instead.
    std::vector<PreparedBatchDraw> draw(const Cockpit &cockpit,
                                        const ::platform::ModelDrawContext &context,
                                        const ::platform::CockpitLiveState &live) const;
    // A draw fault at runtime: turns the cockpit off for the session with one
    // logged warning, so every later frame draws the native cockpit.
    void disable(const Cockpit &cockpit, const std::exception &error) const;

  private:
    std::vector<Cockpit> cockpits_;
    mutable std::set<std::string> noted_root_names_;
};

} // namespace cc_mw3_re
