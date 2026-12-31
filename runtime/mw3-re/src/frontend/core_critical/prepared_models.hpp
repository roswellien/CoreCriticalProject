#pragma once

#include "frontend/sdl/cpu_interval.h"
#include "frontend/sdl/sdl_render3d.h"
#include "platform/prepared_model_emission.h"
#include "renderer/surface_materials.hpp"
#include "live_hierarchy.hpp"
#include "prepared_cockpits.hpp"
#include "prepared_skin_cache.hpp"
#include "thor_socket.hpp"

#include "renderer/prepared_skinning.hpp"

#include <optional>
#include <string_view>

#include <cfenv>
#include <cstring>
#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace cc_mw3_re {

// Producer-only. One entry per immutable model, invalidated at scene start.
template <typename Inputs = std::map<std::string, std::array<double, 16>>,
          typename World = std::vector<std::array<double, 16>>>
class PoseReuse {
public:
    PoseReuse() noexcept = default;

    void reset() noexcept {
        valid = false;
        cached_inputs.clear();
        cached_world.clear();
    }

    template <class Solve>
    const World& resolve(const Inputs& live, Solve solve) {
        const int round = std::fegetround();
        unsigned mxcsr = 0;
        bool new_cacheable = false;
#if defined(__SSE__) || defined(_M_X64)
        mxcsr = _mm_getcsr() & ~0x3fu;
        new_cacheable = live.size() <= 4096 && round >= 0;
#endif
        if (!valid || !new_cacheable || cached_mxcsr != mxcsr ||
            cached_round != round || !inputs_match(live)) {
            valid = false;
            cached_world = solve();
            if (new_cacheable) {
                cached_inputs = live;
                cached_mxcsr = mxcsr;
                cached_round = round;
                valid = true;
            }
        }

        return cached_world;
    }

private:
    Inputs cached_inputs;
    World cached_world;
    bool valid = false;
    unsigned int cached_mxcsr = 0;
    int cached_round = 0;

    bool inputs_match(const Inputs& live) const {
        if (live.size() != cached_inputs.size()) {
            return false;
        }

        auto live_it = live.begin();
        auto cached_it = cached_inputs.begin();

        while (live_it != live.end()) {
            if (live_it->first != cached_it->first ||
                std::memcmp(live_it->second.data(), cached_it->second.data(), 16 * sizeof(double)) != 0) {
                return false;
            }
            ++live_it;
            ++cached_it;
        }

        return true;
    }
};


std::optional<::platform::prepared::Matrix>
original_headlight_socket(const ::platform::ModelDrawContext &context,
                          const std::string &attachment,
                          std::vector<std::uintptr_t> *ancestry = nullptr);

// Ours (#971): which producer made a prepared draw and its stable identity, for
// the later motion-vector work. The key never includes draw order.
struct PreparedDrawIdentity {
    bool cockpit{};
    std::uintptr_t instance{};  // the mech instance root's address
    std::uint64_t generation{}; // that node's fixture_life: new on spawn, reuse and load
    std::uint32_t batch{};      // HD batch index; decals follow the mesh batches
};

struct PreparedBatchDraw {
    const ::platform::prepared::Batch *batch{};
    const ::platform::prepared::Image *texture{};
    std::shared_ptr<const ::platform::prepared::Textures> texture_owner;
    const ::platform::prepared::NormalImage *normal{};
    // Skin albedo and normals share one decoded cache allocation.
    std::shared_ptr<const ::platform::prepared::Textures> normal_owner;
    const ::mw34::materials::SurfaceMaterialRecord *surface_material{};
    const ::mw34::emission::Record *emission{};
    std::shared_ptr<const ::mw34::materials::HeightBinding> height_binding;
    ::platform::prepared::Matrix camera{}, world{};
    // Legacy rendering and consumers such as emission retain CPU vertices.
    // GPU callers request matrices without assembling per-frame vertices.
    mutable std::vector<::platform::prepared::Vertex> deformed;
    std::vector<::platform::prepared::Matrix> donor_world;
    const std::vector<::platform::prepared::Vertex> &cpu_vertices() const;
    std::string_view source_mesh_sha256;
    std::vector<mw34::skinning::Bone> donor_bones;
    // Ours (#971): per-batch extensions for the HD cockpit. The defaults keep
    // every model draw exactly as before.
    float opacity = 1.f;                   // multiplied by the node's opacity
    std::optional<std::uint32_t> tint_rgb; // 0xRRGGBB, multiplies the texture colour
    // A renderer texture handle (the native textures' own table) drawn instead
    // of `texture`, with its D3DTADDRESS addressing: 1 wrap, 3 clamp.
    std::int32_t native_texture = -1;
    std::uint8_t native_address_u = 1, native_address_v = 1;
    bool texture_alpha = false; // alpha from the texture too, for transparent decals
    // #971: a crack decal, whose picture is a quarter crack faded from its
    // impact corner (make_decal_image); a ding decal's picture is centred.
    bool quarter_crack_decal = false;
    // #971: drawn without scene lighting, as the native crack and ding
    // pictures show: lit, the grey-white HD pictures darken into smudges.
    bool unlit = false;
    // #971: a cockpit damage batch's texture name. The renderer draws the
    // texture libraries' full-precision picture it names (damage_library_name)
    // with its alpha when they hold one (an HD bank's cpit_crack01, say);
    // otherwise the batch's own HD texture, opaque, since BWTEX1 has no alpha.
    const std::string *library_texture{};
    PreparedDrawIdentity identity{};
    // Ours (#1199): temporal-only stable identity populated only while
    // MW34_TEMPORAL_INPUTS is active, leaving `identity` and `stable_key`
    // unchanged when temporal inputs are off.
    PreparedDrawIdentity temporal_identity{};
    // Ours (#1199): temporal-only marker set for animated HD cockpit screens
    // (stock cycling MFD animations). Read only while MW34_TEMPORAL_INPUTS is on.
    bool temporal_animated_screen = false;
};
struct PreparedModelDraw {
    bool replace{};
    std::vector<PreparedBatchDraw> batches;
};
struct PreparedTextureResources {
    std::vector<const ::platform::prepared::Batch *> rigid_batches;
    std::size_t matched_source_assets{};
    std::vector<const ::platform::prepared::Image *> textures;
    std::vector<const ::platform::prepared::NormalImage *> normals;
};

using PreparedMaterialBinding = sdlfe::PreparedMaterialBinding;

// Optional surface materials and their height bindings for one prepared mesh,
// shared by models and cockpits. `expected_asset_id` is "<model>:close",
// "<model>:distance" or "<model>:cockpit".
struct LoadedSurfaceMaterials {
    std::shared_ptr<::mw34::materials::SurfaceMaterialPack> pack;
    std::vector<std::shared_ptr<const ::mw34::materials::HeightBinding>> height_bindings;
};
LoadedSurfaceMaterials load_surface_materials(
    const ::platform::prepared::Mesh &mesh, const ::platform::prepared::Textures &textures,
    const ::platform::prepared::Normals &normals, std::istream &input, std::uint64_t sidecar_bytes,
    const std::string &expected_asset_id, const std::string &source_sha,
    const std::string &sidecar_sha,
    const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &budget);

// The assets the prepared models are built from. With no pack models and no
// pack cockpits, prepared lighting and model normals have nothing to light, so
// both are turned off.
sdlfe::CoreCriticalAssets sanitize_prepared_assets(sdlfe::CoreCriticalAssets assets);

class PreparedModels {
  public:
    struct CpuStatistics {
        std::uint64_t calls{}, selection_ticks{}, retarget_ticks{}, deform_ticks{};
    };
    const CpuStatistics &cpu_statistics() const { return cpu_statistics_; }
    explicit PreparedModels(const sdlfe::CoreCriticalAssets &options,
                            const std::vector<PreparedMaterialBinding> &materials = {});
    // Make exactly the models and cockpits of `options` active, for a game session with other
    // mods. Files that are already loaded are not read again. A model that is no longer selected
    // is kept aside, because the renderer finds its GPU copies by the address of its pictures.
    // Call it between sessions, with no scene being recorded. The named textures and the
    // surface-material budget stay as the constructor set them. If it throws, the selection is
    // incomplete and the caller must not go on drawing with it.
    void select(const sdlfe::CoreCriticalAssets &options,
                const std::vector<PreparedMaterialBinding> &materials);
    // Whether every model and cockpit of `options` was loaded; one that cannot be is left out.
    bool holds_all(const sdlfe::CoreCriticalAssets &options) const;
    void reset_poses() const;
    bool empty() const { return models_.empty() && cockpits_.empty(); }
    struct LoadedAssets {
        std::size_t lods{}, normals{}, materials{}, skins{}, pack_lods{}, cockpits{};
    };
    LoadedAssets loaded_assets() const;
    std::uint64_t surface_decoded_bytes() const { return surface_budget_->used(); }
    const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &surface_budget() const {
        return surface_budget_;
    }
    bool has_binding(const ::platform::ModelDrawContext &context) const;
    const PreparedCockpits &cockpits() const { return cockpits_; }
    const ::platform::prepared::Image *named_texture(const char *name) const;
    PreparedTextureResources
    resources_for_assets(const std::vector<std::string> &source_assets) const;
    // Mission preload and draw share the decoded visual and its ownership.
    std::shared_ptr<const PreparedSkinVisual>
    resolve_skin_visual(const std::string &source_asset, int32_t index) const;
    std::shared_ptr<const ::platform::prepared::Textures>
    resolve_skin(const std::string &source_asset, int32_t index) const;
    void clear_skin_cache() const {
        skin_cache_.clear();
        warned_skin_eviction_ = false;
    }
    void set_skin_cache_budget_for_test(std::size_t bytes) const { skin_cache_.set_budget(bytes); }
    std::size_t skin_cache_budget() const { return skin_cache_.budget(); }
    std::size_t skin_cache_bytes() const { return skin_cache_.bytes(); }
    std::size_t skin_cache_evictions() const { return skin_cache_.evictions(); }
    std::size_t skin_texture_loads() const { return skin_cache_.loads(); }
    PreparedModelDraw draw(const ::platform::ModelDrawContext &context,
                           bool gpu_skinning = false, bool lab_preview = false) const;
    std::optional<::platform::prepared::Matrix>
    donor_headlight_socket(const ::platform::ModelDrawContext &context,
                           const std::string &bone_name,
                           std::vector<std::uintptr_t> *ancestry = nullptr) const;

    std::string_view headlight_mesh_identity(const std::string &source_asset) const;
    std::optional<::platform::prepared::Matrix>
    batch_headlight_socket(const ::platform::ModelDrawContext &context, std::size_t batch_index,
                           std::vector<std::uintptr_t> *ancestry = nullptr) const;
    std::optional<std::array<float, 3>>
    thor_muzzle(const ::platform::ModelDrawContext &context) const;

  private:
    struct SkinEmission {
        std::weak_ptr<const PreparedSkinVisual> skin;
        std::set<size_t> batches;
    };
    struct Model {
        std::string source_asset, pack, mesh_sha256;
        PreparedFiles files;
        bool distance_lod{};
        mutable bool disabled{};
        mutable PoseReuse<> pose;
        mutable bool warned_cross_lod_fallback{};
        mutable bool logged_guard_clearance{};
        mutable bool warned_skin_fallback{};
        mutable std::set<int32_t> logged_skins;
        std::map<int32_t, std::string> skins;
        std::map<int32_t, std::shared_ptr<const ::platform::prepared::PackFileSet>> skin_sources;
        std::map<int32_t, std::string> skin_normals;
        mutable std::set<int32_t> failed_skins;
        ::platform::prepared::Mesh mesh;
        // Shared by every model that names the same file, such as a mech's near
        // and distant models (#1277). Never null; normals can be empty.
        std::shared_ptr<const ::platform::prepared::Textures> textures;
        std::shared_ptr<const ::platform::prepared::Normals> normals =
            std::make_shared<const ::platform::prepared::Normals>();
        std::map<size_t, ::mw34::emission::Record> emissions;
        mutable std::map<int32_t, SkinEmission> skin_emissions;
        std::shared_ptr<::mw34::materials::SurfaceMaterialPack> surface_materials;
        std::vector<std::shared_ptr<const ::mw34::materials::HeightBinding>> height_bindings;
    };
    enum class BatchSocketFailurePolicy {
        OrdinaryHeadlight,
        ReadOnly,
    };
    void disable_pack_model(const Model &, const std::exception &) const;
    static live_hierarchy::Cache::Entry::ModelCheck &
    model_check(live_hierarchy::Cache::Entry &hierarchy, const Model &selected);
    static void require_model_sources(const zcls::Node &root, const Model &selected);
    PreparedModelDraw draw_impl(const ::platform::ModelDrawContext &, bool, bool) const;
    std::optional<::platform::prepared::Matrix> donor_headlight_socket_impl(
        const ::platform::ModelDrawContext &, const std::string &,
        std::vector<std::uintptr_t> *) const;
    std::optional<::platform::prepared::Matrix>
    batch_socket_lookup(const ::platform::ModelDrawContext &context, std::size_t batch_index,
                        BatchSocketFailurePolicy failure_policy,
                        std::vector<std::uintptr_t> *ancestry = nullptr) const;
    const Model *model_for_asset(const std::string &source_asset) const;
    ::platform::prepared::Textures named_;
    std::vector<Model> models_;
    // A list never moves its elements when it grows, so the pictures keep their addresses.
    std::list<Model> unselected_;
    PreparedCockpits cockpits_;
    // Held by pointer so the drawing calls, which are const, can fill it.
    const std::shared_ptr<live_hierarchy::Cache> hierarchies_ =
        std::make_shared<live_hierarchy::Cache>();
    mutable PreparedSkinCache skin_cache_;
    mutable bool warned_skin_eviction_{};
    const bool cpu_profile_ = sdlfe::cpu_profile_requested();
    mutable CpuStatistics cpu_statistics_;
    std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> surface_budget_;
    std::optional<thor_socket::Config> thor_socket_;
};

} // namespace cc_mw3_re
