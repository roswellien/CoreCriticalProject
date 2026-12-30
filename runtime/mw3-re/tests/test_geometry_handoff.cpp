#include "frontend/core_critical/renderer/geometry/native_alpha_math.hpp"
#include <bit>
#include "frontend/core_critical/renderer/geometry/resource.hpp"
#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_fogcalc.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zmodel/gmod_puff.h"
#include "gamez/zrender/zrndr_draw.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app_hud.h"
#include "mech3/hud.h"

#include <array>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)
#include <xmmintrin.h>
#define GEOMETRY_TEST_MXCSR 1
#endif

void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

struct Renderer : platform::Render3D {
    std::shared_ptr<const cc::geometry::DetailSlot> detail_slot;
    std::shared_ptr<const cc::geometry::DetailSlot> detailed_model_slot(
        const char *, const float *, uint32_t, uint32_t, std::uintptr_t) const override {
        return detail_slot;
    }
    cc::geometry::Mode mode = cc::geometry::Mode::partial;
    std::shared_ptr<const cc::geometry::Resource> submitted;
    unsigned legacy_draws{}, unsupported{};
    unsigned range{};
    cc::geometry::CpuReason last_reason = cc::geometry::CpuReason::none;
    std::string last_name;
    cc::geometry::CpuReason refusal_reason = cc::geometry::CpuReason::backend_refusal;
    std::uint64_t census_epoch = 1;
    cc::geometry::CpuCensus census;
    std::vector<std::pair<cc::geometry::CpuReason, std::string>> draw_log;
    platform::DrawState last_draw_state{};
    struct Screen2DBatch {
        std::vector<cc::geometry::Screen2DRecord> records;
        platform::DrawState state;
        cc::geometry::CpuReason family{cc::geometry::CpuReason::none};
        cc::geometry::Screen2DClip clip{};
        bool hud_canvas{};
    };
    std::vector<Screen2DBatch> screen_2d_batches;
    std::vector<char> draw_order;
    bool gpu_screen_2d = false;
    bool screen_2d_fallback = false;
    bool screen_2d_strict_fail = false;
    std::uint64_t sharp_cpu_canvas_draws = 0;
    bool capture_model_context = false;
    platform::CpuDrawDiagnostic counted_model_diagnostic{};
    bool wants_model_context() const override { return capture_model_context; }
    void begin_model_draw(const platform::ModelDrawContext &context) override {
        counted_model_diagnostic = context.cpu_diagnostic;
    }
    unsigned opaque_world_range() const override { return range; }
    bool accept = true;
    bool prepared = false;
    cc::geometry::Submission submit_prepared_geometry(const platform::ModelDrawContext &context,
                                                      const cc::geometry::Fog &) override {
      if (!prepared) return cc::geometry::Submission::unsupported;
      require(context.source_vertices == 3 && context.source_polygons == 1,
              "Early prepared source work was not accounted for");
      return cc::geometry::Submission::submitted;
    }
    cc::geometry::Mode geometry_mode() const override { return mode; }
    bool supports_gpu_screen_2d() const noexcept override { return gpu_screen_2d; }
    cc::geometry::Screen2DSubmission submit_screen_2d(
        const cc::geometry::Screen2DRecord *records, std::size_t count,
        const platform::DrawState &state, cc::geometry::CpuReason family,
        const cc::geometry::Screen2DClip &clip = {}, bool hud_canvas = false) override {
        if (!gpu_screen_2d ||
            (mode != cc::geometry::Mode::partial && mode != cc::geometry::Mode::gpu))
            return cc::geometry::Screen2DSubmission::unsupported;
        if (screen_2d_strict_fail && mode == cc::geometry::Mode::gpu)
            throw std::runtime_error(
                std::string("Strict GPU geometry: GPU 2D submission failed (reason=") +
                cc::geometry::cpu_reason_name(family) + ", detail=pipeline-unavailable)");
        if (screen_2d_fallback)
            return cc::geometry::Screen2DSubmission::fallback;
        draw_order.push_back('g');
        screen_2d_batches.push_back(
            {{records, records + count}, state, family, clip, hud_canvas});
        return cc::geometry::Screen2DSubmission::submitted;
    }
    cc::geometry::Submission submit_model_geometry(
        std::shared_ptr<const cc::geometry::Resource> source, const platform::ModelDrawContext &,
        const std::vector<cc::geometry::Material> &materials, const cc::geometry::Fog &) override {
        require(materials.size() == source->ranges.size(), "Material ownership missing");
        std::fesetround(FE_DOWNWARD);
        std::feraiseexcept(FE_INVALID);
        if (!accept)
            return cc::geometry::Submission::unsupported;
        submitted = std::move(source);
        return cc::geometry::Submission::submitted;
    }
    void note_cpu_model_geometry() override { ++unsupported; }
    uint32_t note_cpu_model_geometry(cc::geometry::CpuReason reason, const char *node_name,
                                     const platform::CpuModelIdentity &identity) override {
        ++unsupported;
        last_reason = reason;
        last_name = std::string(cc::geometry::bounded_cpu_name(node_name));
        if (mode == cc::geometry::Mode::legacy)
            return cc::geometry::CpuCensus::kNoNameId;
        return census.note_model(reason, census_epoch, identity.node_ptr, identity.node_serial,
                                 identity.model_ptr, node_name);
    }
    cc::geometry::CpuReason last_model_submission_refusal() const noexcept override {
        return refusal_reason;
    }
    int32_t create_texture(int, int, const uint8_t *, uint8_t) override { return 0; }
    void release_texture(int32_t) override {}
    void update_texture(int32_t, int, int, const uint8_t *) override {}
    void set_viewport(int, int, int, int) override {}
    void clear(bool, uint8_t, uint8_t, uint8_t) override {}
    void begin_scene() override {}
    void end_scene() override {}
    void draw(platform::Primitive primitive, const platform::TLVertex *, int count,
              const platform::DrawState &state) override {
        ++legacy_draws;
        draw_order.push_back('d');
        last_draw_state = state;
        if (count > 0 && mode != cc::geometry::Mode::legacy) {
            if (state.sharp) {
                if (state.texture >= 0)
                    ++sharp_cpu_canvas_draws;
                return;
            }
            const auto reason = platform::classify_cpu_draw(primitive, state);
            std::uint32_t name_id = state.cpu_diagnostic.name_id;
            if (state.cpu_diagnostic.reason != reason ||
                name_id == cc::geometry::CpuCensus::kStaticNameId) {
                name_id = census.intern_static_name(
                    platform::fallback_cpu_draw_name(reason, primitive));
            }
            census.note_draw(reason, name_id);
            draw_log.emplace_back(reason, std::string(census.name_for(name_id)));
            if (mode == cc::geometry::Mode::gpu)
                throw std::runtime_error(
                    cc::geometry::strict_draw_error(reason, census.name_for(name_id)));
        }
    }
    void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
    void present() override {}
};

struct MaterialOrdinalRenderer : Renderer {
    zcls::Node *expected_node{};
    std::vector<const zmod::Material *> expected_materials;
    std::vector<uint32_t> expected_colors;
    bool throw_after_submission{};

    cc::geometry::Submission submit_model_geometry(
        std::shared_ptr<const cc::geometry::Resource> source,
        const platform::ModelDrawContext &context,
        const std::vector<cc::geometry::Material> &materials,
        const cc::geometry::Fog &fog) override {
        const auto count = expected_materials.size();
        const auto &model = *expected_node->model;
        require(context.node == expected_node && source == model.render_geometry &&
                    source->source_vertices == 3 && context.source_vertices == 3 &&
                    source->source_polygons == count && context.source_polygons == count,
                "Repeated-material producer lost source ownership or counts");
        require(source->ranges.size() == count && materials.size() == count,
                "Repeated-material original polygon range/material count changed");
        require(source->vertices.size() == count * 3 && source->indices.size() == count * 3,
                "Repeated-material triangle corner/index count changed");
        require(model.render_materials == expected_materials,
                "Repeated-material producer changed original material pointers");
        for (std::size_t index = 0; index < count; ++index) {
            const auto &range = source->ranges[index];
            require(range.polygon == index && range.material_slot == index &&
                        range.first == index * 3 && range.count == 3 &&
                        model.render_materials[range.material_slot] ==
                            model.polygons[range.polygon].material &&
                        materials[index].color == expected_colors[index],
                    "Repeated-material original polygon/slot/material correspondence changed");
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const auto offset = index * 3 + corner;
                const float *position = model.vertices + (2 - corner) * 3;
                const auto &vertex = source->vertices[offset];
                require(source->indices[offset] == offset && vertex.x == position[0] &&
                            vertex.y == position[1] && vertex.z == position[2],
                        "Repeated-material triangle corner order changed");
            }
        }
        const auto result = Renderer::submit_model_geometry(source, context, materials, fog);
        if (throw_after_submission)
            throw std::runtime_error("Authored material callback failure");
        return result;
    }
};

void check_material_ordinals(std::uint32_t polygon_count, bool force_outer_unwind = false) {
    float source_positions[]{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    const float original_positions[]{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    uint32_t source_indices[]{0, 1, 2};
    zmod::Material first{}, second{}, replacement{};
    first.alpha = second.alpha = replacement.alpha = 255;
    first.r = second.g = replacement.b = 255;
    std::vector<zmod::Polygon> source_polygons(polygon_count);
    MaterialOrdinalRenderer recorder;
    const unsigned first_count = polygon_count == 3 ? 2 : 3;
    for (unsigned index = 0; index < polygon_count; ++index) {
        auto &source_polygon = source_polygons[index];
        source_polygon.flags = 3;
        source_polygon.vertex_indices = source_indices;
        source_polygon.material = index < first_count ? &first : &second;
        recorder.expected_materials.push_back(source_polygon.material);
        recorder.expected_colors.push_back(index < first_count ? 0xffff0000 : 0xff00ff00);
    }
    zmod::Model source_model{};
    source_model.vertices = source_positions;
    source_model.polygons = source_polygons.data();
    for (const auto [offset, value] :
         {std::pair{8, 3U}, std::pair{0x10, polygon_count}, std::pair{0x14, 3U}})
        std::memcpy(source_model.header + offset, &value, sizeof value);
    zcls::Node source_node{};
    source_node.model = &source_model;
    recorder.expected_node = &source_node;
    // Declared after recorder, so its pointer is restored before recorder dies.
    struct FixtureState {
        platform::Render3D *renderer = zvid::render3d();
        std::fenv_t environment{};
        FixtureState() {
            require(std::fegetenv(&environment) == 0, "Cannot preserve material fixture FP state");
        }
        ~FixtureState() {
            zvid::set_render3d(renderer);
            std::fesetenv(&environment);
        }
    } restore;
    zvid::set_render3d(&recorder);
    std::fesetround(FE_UPWARD);
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_DIVBYZERO);
    require(zmod::submit_geometry(source_node), "Repeated-material producer rejected source");
    require(std::fegetround() == FE_UPWARD && std::fetestexcept(FE_ALL_EXCEPT) == FE_DIVBYZERO,
            "Repeated-material success leaked FP state");
    const auto original_resource = recorder.submitted;
    const auto original_indices = original_resource->indices;
    require(zmod::submit_geometry(source_node) && recorder.submitted == original_resource,
            "Repeated-material unchanged source rebuilt its immutable cache");
    source_polygons.back().material = &replacement;
    recorder.expected_materials.back() = &replacement;
    recorder.expected_colors.back() = 0xff0000ff;
    require(zmod::submit_geometry(source_node) && recorder.submitted != original_resource &&
                recorder.submitted->identity != original_resource->identity &&
                original_resource->indices == original_indices &&
                original_resource->ranges.size() == polygon_count,
            "Repeated-material pointer mutation failed immutable cache invalidation");
    for (unsigned index = 0; index < polygon_count; ++index)
        require(original_resource->ranges[index].polygon == index &&
                    original_resource->ranges[index].material_slot == index,
                "Repeated-material pending resource was overwritten");
    recorder.throw_after_submission = true;
    bool callback_failed = false;
    try {
        zmod::submit_geometry(source_node);
    } catch (const std::runtime_error &error) {
        callback_failed = std::string_view(error.what()) == "Authored material callback failure";
    }
    require(callback_failed && std::fegetround() == FE_UPWARD &&
                std::fetestexcept(FE_ALL_EXCEPT) == FE_DIVBYZERO &&
                !std::memcmp(source_positions, original_positions, sizeof source_positions) &&
                source_indices[0] == 0 && source_indices[1] == 1 && source_indices[2] == 2,
            "Repeated-material callback/source preservation failed");
    if (force_outer_unwind)
        throw std::runtime_error("Authored material fixture unwind");
}

namespace {
unsigned far_cases = 0;
unsigned sky_cases = 0;

// Draw-model writes these shared buffers even when its early handoff succeeds.
// Keep each fixture independent, including exceptions from strict GPU mode.
struct FarState {
    platform::Render3D *renderer = zvid::render3d();
    zmth::MatrixStack stack = zmth::matrix_stack();
    zmth::View view = zmth::view();
    zmth::Projection projection = zmth::projection();
    zmod::DrawState state = zmod::draw_state();
    zmod::DrawTable table = zmod::draw_table();
    zmod::DrawHooks hooks = zmod::draw_hooks();
    zmod::DrawBuffers buffers = zmod::draw_buffers();
    zmod::Clip2D clip2d = zmod::clip2d();
    zmod::Clip3dBuffers clip3d = zmod::clip3d_buffers();
    zmod::Lighting lighting = zmod::lighting();
    zmod::LightList lights = zmod::light_list();
    zcls::Frames frames = zcls::frames();
    zmod::Fog fog = zmod::fog();
    zmod::FogCalc fog_calc = zmod::fog_calc();
    zvid::DeviceState device = zvid::device_state();
    bool native_sky = zvid::draw_state().native_sky;
    std::fenv_t environment{};
#ifdef GEOMETRY_TEST_MXCSR
    unsigned mxcsr = _mm_getcsr();
#endif
    FarState() {
        require(std::fegetenv(&environment) == 0, "Cannot preserve far fixture FP state");
    }
    ~FarState() {
        zvid::set_render3d(renderer);
        zmth::matrix_stack() = stack;
        zmth::view() = view;
        zmth::projection() = projection;
        zmod::draw_state() = state;
        zmod::draw_table() = table;
        zmod::draw_hooks() = hooks;
        zmod::draw_buffers() = buffers;
        zmod::clip2d() = clip2d;
        zmod::clip3d_buffers() = clip3d;
        zmod::lighting() = lighting;
        zmod::light_list() = lights;
        zcls::frames() = frames;
        zmod::fog() = fog;
        zmod::fog_calc() = fog_calc;
        zvid::device_state() = device;
        zvid::set_native_sky(native_sky);
        std::fesetenv(&environment);
#ifdef GEOMETRY_TEST_MXCSR
        _mm_setcsr(mxcsr);
#endif
    }
};

struct FarRenderer : Renderer {
    unsigned submissions = 0;
    cc::geometry::Submission submit_model_geometry(
        std::shared_ptr<const cc::geometry::Resource> source,
        const platform::ModelDrawContext &context,
        const std::vector<cc::geometry::Material> &materials,
        const cc::geometry::Fog &fog) override {
        ++submissions;
        return Renderer::submit_model_geometry(std::move(source), context, materials, fog);
    }
};

struct LegacyEmission {
    int primitive;
    void *texture;
    bool native_sky;
    uint32_t color;
    std::vector<zmod::TLVertex> vertices;
    std::vector<std::array<float, 3>> camera;
};

struct FarFixture {
    FarRenderer renderer;
    FarState restore;
    zmth::Mat34 world{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
    zmth::Mat34 camera = world;
    std::vector<float> positions{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    std::vector<float> normals;
    std::array<uint32_t, 4> indices{{0, 1, 2, 3}};
    std::array<float, 8> uvs{{0, 0, 1, 0, 1, 1, 0, 1}};
    std::array<float, 12> colors{};
    zvid::D3DTexture texture{};
    zimg::TextureEntry entry{};
    zmod::Material material{};
    zmod::Polygon polygon{};
    zmod::Model model{};
    zcls::Node node{};
    std::vector<LegacyEmission> emissions;

    FarFixture() {
        std::fesetround(FE_TONEAREST);
        std::feclearexcept(FE_ALL_EXCEPT);
        zmth::matrix_stack() = {};
        zmth::matrix_stack().slot[0] = &world;
        zmth::matrix_stack().identity[0] = 1;
        zmth::matrix_stack().slot[1] = &camera;
        zmth::view().view = world;
        zmth::projection() = {};
        auto &projection = zmth::projection();
        projection.near_z = 1;
        projection.far_z = 10;
        projection.fx_near = projection.fy_near = 16;
        projection.cx = projection.cy = 16;
        zmod::draw_state() = {};
        zmod::draw_state().clip.near_z = 1;
        zmod::draw_state().clip.far_z = 10;
        zmod::draw_hooks() = {};
        zmod::fog().on = 0;
        zmod::lighting().tint_on = 0;
        material.alpha = 255;
        material.r = 255;
        polygon.flags = 3 | 0x100;
        polygon.vertex_indices = indices.data();
        polygon.material = &material;
        polygon.uvs = uvs.data();
        polygon.colors = colors.data();
        model.vertices = positions.data();
        model.polygons = &polygon;
        count(8, 0); // No lighting, fog, morph or static-bake effects.
        count(0x10, 1);
        count(0x14, 3);
        node.model = &model;
        texture.handle = 7;
        entry.surface = &texture;
        material.texture = &entry;
        zmod::draw_table() = {};
        auto &table = zmod::draw_table();
        table.ctx = this;
        table.flat = [](void *ctx, uint32_t color, int32_t, int32_t count, int32_t, int32_t) {
            static_cast<FarFixture *>(ctx)->record(count, nullptr, color);
        };
        table.lit = [](void *ctx, uint32_t color, const float *, uint32_t, int32_t,
                       int32_t count, int32_t, int32_t) {
            static_cast<FarFixture *>(ctx)->record(count, nullptr, color);
        };
        table.textured = [](void *ctx, int32_t count, void *texture, float, int32_t) {
            static_cast<FarFixture *>(ctx)->record(count, texture);
        };
        zvid::set_native_sky(false);
        zvid::set_render3d(&renderer);
    }
    FarFixture(const FarFixture &) = delete;
    FarFixture &operator=(const FarFixture &) = delete;
    void count(int offset, uint32_t value) {
        std::memcpy(model.header + offset, &value, sizeof value);
    }
    void depths(float a, float b, float c) {
        positions[2] = a;
        positions[5] = b;
        positions[8] = c;
        model.invalidate_render_geometry();
    }
    void record(int32_t count, void *texture, uint32_t color = 0) {
        require(count >= 3 && count <= zmod::kPolyVerts, "Invalid legacy callback count");
        LegacyEmission emission{zvid::device_state().primitive, texture,
                                zvid::draw_state().native_sky, color, {}, {}};
        for (int i = 0; i < count; ++i) {
            emission.vertices.push_back(zmod::clip2d().tl[i]);
            const float *position = zmod::clip3d_buffers().cam[i];
            emission.camera.push_back({position[0], position[1], position[2]});
        }
        emissions.push_back(std::move(emission));
    }
    void submit(bool expected) {
        ++far_cases;
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[1] = &camera;
        const auto calls = renderer.submissions;
        const auto unsupported = renderer.unsupported;
        const int rounding = std::fegetround();
        const int flags = std::fetestexcept(FE_ALL_EXCEPT);
#ifdef GEOMETRY_TEST_MXCSR
        const unsigned mxcsr = _mm_getcsr();
#endif
        const bool submitted = zmod::submit_geometry(node);
        if (submitted != expected)
            std::cerr << "Far admission expected=" << expected << " actual=" << submitted
                      << " submission calls=" << renderer.submissions - calls << '\n';
        require(submitted == expected, "Far admission result changed");
        require(renderer.submissions == calls + unsigned(expected) &&
                    renderer.unsupported == unsupported + unsigned(!expected),
                "Far admission emitted or accounted more than once");
        require(model.render_geometry && model.render_materials ==
                    std::vector<const zmod::Material *>{polygon.material},
                "Far admission lost registered geometry/material source identity");
        require(std::fegetround() == rounding && std::fetestexcept(FE_ALL_EXCEPT) == flags,
                "Far admission leaked rounding or exception state");
#ifdef GEOMETRY_TEST_MXCSR
        require(_mm_getcsr() == mxcsr, "Far admission leaked MXCSR state");
#endif
    }
    void draw(uint32_t mask) {
        ++far_cases;
        zmth::matrix_stack().top = 0;
        emissions.clear();
        require(zmod::draw_model(&node, mask) == 0 && zmth::matrix_stack().top == 0,
                "Far model draw return or matrix unwind changed");
    }
};

void check_far_cache_and_prepared() {
    FarFixture fixture;
    const auto before = zmod::draw_buffers();
    const auto before_work = zmod::clip2d();
    fixture.draw(0x3f);
    require(fixture.renderer.submissions == 1 && fixture.emissions.empty() &&
                !std::memcmp(&before, &zmod::draw_buffers(), sizeof before) &&
                !std::memcmp(&before_work, &zmod::clip2d(), sizeof before_work),
            "Safe full-mask model no longer skips CPU preparation");
    const auto original = fixture.model.render_geometry;
    fixture.submit(true);
    require(fixture.model.render_geometry == original, "Safe cached resource was rebuilt");
    fixture.positions[2] = 12;
    fixture.submit(true); // Source mutators must explicitly invalidate the owned snapshot.
    require(original->vertices[2].z == 3, "Pending resource borrowed mutable source positions");
    fixture.model.invalidate_render_geometry();
    fixture.submit(false);
    const auto declined = fixture.model.render_geometry;
    require(declined != original && declined->identity != original->identity &&
                original->vertices[2].z == 3,
            "Far-sensitive invalidation overwrote or reused an immutable resource");
    fixture.submit(false);
    require(fixture.model.render_geometry == declined, "Decline discarded the registered cache");
    zmod::Material replacement = fixture.material;
    fixture.polygon.material = &replacement;
    fixture.submit(false);
    require(fixture.model.render_geometry != declined &&
                fixture.model.render_materials[0] == &replacement,
            "Far decline failed to publish changed material identity");

    FarFixture prepared;
    prepared.depths(10, 10, 10);
    prepared.renderer.prepared = true;
    prepared.draw(0x20);
    require(!prepared.model.render_geometry && prepared.renderer.submissions == 0 &&
                prepared.renderer.unsupported == 0 && prepared.emissions.empty(),
            "At-far prepared submission lost precedence over stock registration");
}

void check_typed_radial_far() {
    using Purpose = platform::ProducerPurpose;
    for (auto purpose : {Purpose::Original, Purpose::MainWorld, Purpose::WorldZoom}) {
        FarFixture fixture;
        fixture.depths(790, 810, 830);
        zmth::projection().far_z = zmod::draw_state().clip.far_z = 800;
        const zvid::ProducerPurposeScope request(purpose);
        zvid::ProducerWorldScope world;
        world.begin_emission();
        fixture.renderer.range = 0;
        fixture.submit(false);
        fixture.renderer.range = 1200;
        fixture.submit(false);
        fixture.renderer.range = 800;
        fixture.submit(purpose != Purpose::Original);
        zmod::draw_state().clip.far_z = 799;
        fixture.submit(false);
    }
}

void check_far_planes_and_rounding() {
    const float below = std::nextafter(10.f, 0.f);
    const float above = std::nextafter(10.f, std::numeric_limits<float>::infinity());
    for (int rounding : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO}) {
        FarFixture fixture;
        require(std::fesetround(rounding) == 0, "Cannot select authored rounding mode");
        std::feraiseexcept(FE_DIVBYZERO);
        fixture.submit(true);
        for (float depth : {below, 10.f, above, 12.f}) {
            fixture.depths(depth, depth, depth);
            fixture.submit(false);
            fixture.submit(false);
        }
    }
    const float invalid[]{0.f, -0.f, -1.f, std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::denorm_min()};
    for (float plane : invalid) {
        FarFixture fixture;
        zmth::projection().far_z = plane;
        fixture.submit(false);
        zmth::projection().far_z = 10;
        zmod::draw_state().clip.far_z = plane;
        fixture.submit(false);
        zmth::projection().far_z = plane;
        fixture.submit(false);
    }
    FarFixture mismatch;
    zmod::draw_state().clip.far_z = 11;
    mismatch.submit(false);
    zmod::draw_state().clip.far_z = below;
    mismatch.submit(false);
    mismatch.renderer.mode = cc::geometry::Mode::cpu_reference;
    mismatch.submit(false);
}

void check_far_transforms() {
    struct TransformCase { float x, y, z, translation; bool safe; };
    const TransformCase cases[]{
        {1, 0, 0, 5, true}, {1, 0, 0, 9, false},
        {-1, 0, 0, 5, true}, {-1, 0, 0, 9, false},
        {2, -.5f, .25f, 4, true}, {2, -.5f, .25f, 8, false},
        {0, 0, -2, 14, true}, {0, 0, -2, 16, false},
        {0, 0, 1, 8, false}, {0, 0, 1, -8, true}};
    FarFixture fixture;
    for (const auto &test : cases) {
        fixture.camera.m[2] = test.x;
        fixture.camera.m[5] = test.y;
        fixture.camera.m[8] = test.z;
        fixture.camera.m[11] = test.translation;
        fixture.submit(test.safe);
    }
    // Exact arithmetic gives z=9. Reassociation at float precision can reach far.
    for (int rounding : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO}) {
        FarFixture cancellation;
        for (unsigned i = 0; i < 3; ++i) {
            cancellation.positions[3 * i] = 16777216.f;
            cancellation.positions[3 * i + 1] = 16777216.f;
            cancellation.positions[3 * i + 2] = 9;
        }
        cancellation.camera.m[2] = 1;
        cancellation.camera.m[5] = -1;
        require(std::fesetround(rounding) == 0, "Cannot select cancellation rounding mode");
        cancellation.submit(false);
    }
    const float uncertain[]{std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::denorm_min(),
                            -std::numeric_limits<float>::denorm_min()};
    for (int coefficient : {2, 5, 8, 11}) {
        for (float value : uncertain) {
            FarFixture nonnormal;
            nonnormal.camera.m[coefficient] = value;
            nonnormal.submit(false);
        }
    }
    FarFixture overflow;
    overflow.submit(true);
    overflow.camera.m[8] = std::numeric_limits<float>::max();
    overflow.submit(false);
    overflow.camera.m[8] = 1;
    overflow.camera.m[11] = -std::numeric_limits<float>::max();
    overflow.submit(false);
}

void check_far_subnormals() {
#ifdef GEOMETRY_TEST_MXCSR
    // Registration reads reverse corners: zero first, subnormal later, zero last.
    // DAZ makes floating min/max comparisons alone lose that middle corner.
    for (unsigned flush : {0u, 0x40u, 0x8040u}) {
        for (uint32_t bits : {1u, 0x80000001u}) {
            FarFixture fixture;
            fixture.positions[0] = fixture.positions[3] = fixture.positions[6] = 0;
            std::memcpy(&fixture.positions[3], &bits, sizeof bits);
            _mm_setcsr((_mm_getcsr() & ~0x8040u) | flush);
            const char *phase = "fresh subnormal";
            try {
                fixture.submit(false);
                phase = "cached subnormal";
                fixture.submit(false);
                fixture.positions[3] = 0;
                fixture.model.invalidate_render_geometry();
                phase = "invalidated zero";
                fixture.submit(true);
            } catch (...) {
                uint32_t source_bits{}, registered_bits{};
                std::memcpy(&source_bits, &fixture.positions[3], sizeof source_bits);
                if (fixture.model.render_geometry)
                    std::memcpy(&registered_bits, &fixture.model.render_geometry->vertices[1].x,
                                sizeof registered_bits);
                std::cerr << "Subnormal phase=" << phase << " requested bits=0x" << std::hex
                          << bits << " source bits=0x" << source_bits << " registered bits=0x"
                          << registered_bits << " flush=0x" << flush << " MXCSR=0x"
                          << _mm_getcsr() << std::dec << '\n';
                throw;
            }
        }
    }
#else
    std::cout << "Far subnormal MXCSR cases unavailable on this architecture\n";
#endif
}

void check_far_strict_and_capacity() {
    FarFixture strict;
    strict.depths(8, 12, 12);
    strict.renderer.mode = cc::geometry::Mode::gpu;
    std::fesetround(FE_UPWARD);
    std::feraiseexcept(FE_DIVBYZERO);
    const auto before_flags = std::fetestexcept(FE_ALL_EXCEPT);
    const auto before_matrix = strict.world;
    bool rejected = false;
    try {
        strict.draw(0x20);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && strict.renderer.unsupported == 1 &&
                strict.renderer.submissions == 0 && strict.emissions.empty() &&
                zmth::matrix_stack().top == 0 && std::fegetround() == FE_UPWARD &&
                std::fetestexcept(FE_ALL_EXCEPT) == before_flags &&
                !std::memcmp(&before_matrix, &strict.world, sizeof before_matrix),
            "Far strict rejection lost accounting, matrix unwind or caller FP state");

    for (bool oversized_normals : {false, true}) {
        FarFixture fixture;
        const uint32_t count = zmod::kModelVerts + 1;
        if (oversized_normals) {
            fixture.normals.resize(count * 3, 0);
            fixture.model.normals = fixture.normals.data();
            fixture.count(0x18, count);
            zmod::draw_state().vertex_shading = 1;
        } else {
            fixture.positions.resize(count * 3, 0);
            fixture.model.vertices = fixture.positions.data();
            fixture.count(0x14, count);
        }
        fixture.submit(true);
        fixture.depths(8, 12, 12);
        const auto before = zmod::draw_buffers();
        const auto work = zmod::clip2d();
        bool capacity_error = false;
        ++far_cases;
        try {
            // Direct submit keeps the RED control safe even with old production.
            zmod::submit_geometry(fixture.node);
        } catch (const std::runtime_error &error) {
            capacity_error = std::string_view(error.what()).find("capacity") !=
                             std::string_view::npos;
        }
        require(capacity_error && fixture.renderer.submissions == 1 &&
                    !std::memcmp(&before, &zmod::draw_buffers(), sizeof before) &&
                    !std::memcmp(&work, &zmod::clip2d(), sizeof work),
                "Far-unsafe oversized source did not reject before legacy buffers");
        if (oversized_normals) {
            zmod::draw_state().vertex_shading = 0;
            // Bounded normal storage can still use the ordinary CPU producer.
            fixture.count(0x18, zmod::kModelVerts);
            fixture.model.invalidate_render_geometry();
            fixture.submit(false);
        }
    }

    // Static baking indexes the normal cache independently of vertex shading.
    // Keep the direct-submit failure first so an old-guard RED run never enters
    // its unsafe CPU producer; the repaired guard also protects real draw_model.
    for (int shading : {0, 1}) {
        FarFixture fixture;
        const uint32_t count = zmod::kModelVerts + 1;
        fixture.normals.resize(count * 3, 0);
        fixture.normals[(count - 1) * 3 + 2] = 1;
        fixture.model.normals = fixture.normals.data();
        fixture.count(0x18, count);
        fixture.count(8, 1); // Lit, ordinary source with no_sun clear.
        fixture.polygon.flags = 3 | 0x200; // One-sided indexed normals.
        std::array<uint32_t, 3> normal_indices{{count - 1, count - 1, count - 1}};
        fixture.polygon.normal_indices = normal_indices.data();
        zmod::draw_state().vertex_shading = shading;
        zmod::draw_state().static_lights = 1;
        zmod::lighting().mask_base = 1;
        zmod::lighting().mask = &zmod::lighting().mask_base;
        zcls::Light sun{};
        sun.put<uint32_t>(0xb0, 0x108); // Static, directed, no range restriction.
        sun.put<float>(0x9c, 1);
        auto &lights = zmod::light_list();
        lights = {};
        lights.any = lights.count = 1;
        lights.directed = 0;
        lights.list[0].data = &sun;
        lights.list[0].full = lights.list[0].reach = 1;
        zcls::frames().update_frame = 1;
        zcls::frames().frame = 1;
        fixture.node.put<uint32_t>(0xc0, 0);
        fixture.node.put<uint32_t>(0xc4, 0);
        fixture.submit(true); // Safe-inside oversized sources stay accelerated.
        fixture.depths(8, 12, 12);
        const auto before = zmod::draw_buffers();
        const auto work = zmod::clip2d();
        for (bool actual_draw : {false, true}) {
            bool capacity_error = false;
            ++far_cases;
            try {
                if (actual_draw) {
                    zmth::matrix_stack().top = 0;
                    zmod::draw_model(&fixture.node, 0x20);
                } else {
                    zmod::submit_geometry(fixture.node);
                }
            } catch (const std::runtime_error &error) {
                capacity_error = std::string_view(error.what()).find("capacity") !=
                                 std::string_view::npos;
            }
            require(capacity_error && fixture.renderer.submissions == 1 &&
                        fixture.emissions.empty() &&
                        !std::memcmp(&before, &zmod::draw_buffers(), sizeof before) &&
                        !std::memcmp(&work, &zmod::clip2d(), sizeof work) &&
                        (!actual_draw || zmth::matrix_stack().top == 0) &&
                        fixture.node.get<uint32_t>(0xc0) == 0,
                    "Far-unsafe indexed normals reached CPU preparation or static bake");
        }
    }
}

void check_far_legacy_fans() {
    for (uint32_t mask : {0u, 0x20u}) {
        for (const auto depths : {std::array<float, 4>{8, 12, 12, 12},
                                  std::array<float, 4>{10, 10, 10, 10},
                                  std::array<float, 4>{12, 12, 12, 12}}) {
            FarFixture fixture;
            fixture.positions = {-1, -1, depths[0], 1, -1, depths[1],
                                  1, 1, depths[2], -1, 1, depths[3]};
            fixture.model.vertices = fixture.positions.data();
            fixture.count(0x14, 4);
            fixture.polygon.flags = 4 | 0x100;
            const unsigned expected = mask && depths[0] >= 10 ? 0 : 1;
            for (int cached = 0; cached < 2; ++cached) {
                const auto unsupported = fixture.renderer.unsupported;
                zmod::draw_state().clip.mask = mask ^ 0x20u;
                fixture.draw(mask);
                require(fixture.renderer.submissions == 0 &&
                            fixture.renderer.unsupported == unsupported + 1 &&
                            fixture.emissions.size() == expected &&
                            fixture.model.render_geometry &&
                            fixture.model.render_materials[0] == &fixture.material,
                        "Original far polygon rejection or once-only CPU emission changed");
                if (expected) {
                    const auto &emission = fixture.emissions[0];
                    require(emission.primitive == 6 && emission.vertices.size() == 4,
                            "Crossing original n-gon was split or clipped at far");
                    for (unsigned corner = 0; corner < 4; ++corner) {
                        const float *position = fixture.positions.data() + 3 * (3 - corner);
                        require(emission.camera[corner] ==
                                    std::array<float, 3>{position[0], position[1], position[2]} &&
                                    emission.vertices[corner].sz == 1.f / position[2],
                                "Original fan lost far-side corners or reversed ordering");
                    }
                }
            }
        }
    }
}

void check_far_legacy_strips() {
    for (uint32_t mask : {0u, 0x20u}) {
        FarFixture fixture;
        // First split triangle is wholly beyond far; the second crosses it.
        fixture.positions = {1, -1, 12, -1, -1, 12, 1, 1, 12, -1, 1, 8};
        fixture.model.vertices = fixture.positions.data();
        fixture.count(0x14, 4);
        fixture.polygon.flags = 4 | 0x400;
        fixture.material.flags = 1;
        for (int cached = 0; cached < 2; ++cached) {
            fixture.draw(mask);
            require(fixture.renderer.submissions == 0 && fixture.emissions.size() == 1,
                    "Far-sensitive textured strip bypassed original CPU emission");
            const auto &emission = fixture.emissions[0];
            require(emission.texture == &fixture.texture &&
                        emission.primitive == (mask ? 6 : 5) &&
                        emission.vertices.size() == (mask ? 3u : 4u),
                    "Textured strip split/rejection policy changed");
            const unsigned split_indices[]{1, 2, 3};
            for (unsigned corner = 0; corner < emission.vertices.size(); ++corner) {
                const unsigned source = mask ? split_indices[corner] : 3 - corner;
                const float *position = fixture.positions.data() + 3 * source;
                require(emission.camera[corner] ==
                            std::array<float, 3>{position[0], position[1], position[2]} &&
                            emission.vertices[corner].tu == fixture.uvs[2 * source] &&
                            emission.vertices[corner].tv == fixture.uvs[2 * source + 1],
                        "Textured split strip lost parity, far-side corners or UV ownership");
            }
        }
    }
}

void check_material_publication_order() {
    unsigned failures = 0;
    for (auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
        for (bool far_safe : {false, true}) {
            FarFixture fixture;
            fixture.renderer.mode = mode;
            zmth::projection().far_z = far_safe ? 100.f : 2.f;
            zmod::draw_state().clip.far_z = zmth::projection().far_z;
            fixture.material.r = std::numeric_limits<float>::quiet_NaN();
            zmth::matrix_stack().top = 1;
            const auto before_header = fixture.model.header;
            std::array<std::uint8_t, 0x5c> header_copy{};
            std::memcpy(header_copy.data(), before_header, header_copy.size());
            std::fesetround(FE_UPWARD);
            std::feclearexcept(FE_ALL_EXCEPT);
            std::feraiseexcept(FE_DIVBYZERO);
            const auto flags = std::fetestexcept(FE_ALL_EXCEPT);
#ifdef GEOMETRY_TEST_MXCSR
            const auto mxcsr = _mm_getcsr();
#endif
            bool returned = false, submitted = false;
            std::string producer_error;
            ++far_cases;
            try {
                submitted = zmod::submit_geometry(fixture.node);
                returned = true;
            } catch (const std::runtime_error &error) {
                producer_error = error.what();
            }
            try {
                require(fixture.model.render_geometry &&
                            fixture.model.render_materials ==
                                std::vector<const zmod::Material *>{&fixture.material},
                        "RGB rejection/far fallback ran before cache publication");
                require(fixture.renderer.submissions == 0 &&
                            zmth::matrix_stack().top == 1 &&
                            !std::memcmp(header_copy.data(), fixture.model.header,
                                         header_copy.size()) &&
                            std::fegetround() == FE_UPWARD &&
                            std::fetestexcept(FE_ALL_EXCEPT) == flags,
                        "RGB ordering changed producer calls, source, matrix or FP state");
#ifdef GEOMETRY_TEST_MXCSR
                require(_mm_getcsr() == mxcsr, "RGB ordering leaked MXCSR state");
#endif
                if (far_safe) {
                    require(!returned && producer_error == "Nonfinite geometry material" &&
                                fixture.renderer.unsupported == 0,
                            "Far-safe RGB packing did not reject after publication");
                } else if (mode == cc::geometry::Mode::gpu) {
                    require(!returned &&
                                producer_error ==
                                    "Strict GPU geometry: unsupported model (reason=far-plane, name=(unnamed))" &&
                                fixture.renderer.unsupported == 1,
                            "Strict far fallback did not precede RGB packing");
                } else {
                    require(returned && !submitted && producer_error.empty() &&
                                fixture.renderer.unsupported == 1,
                            "Partial far fallback did not precede RGB packing");
                }
                std::cout << "RGB ordering " << (mode == cc::geometry::Mode::gpu ? "strict" : "partial")
                          << '/' << (far_safe ? "safe" : "unsafe") << ": passed\n";
            } catch (const std::exception &error) {
                ++failures;
                std::cerr << "RGB ordering " << (mode == cc::geometry::Mode::gpu ? "strict" : "partial")
                          << '/' << (far_safe ? "safe" : "unsafe") << ": " << error.what()
                          << " (producer error: " << producer_error << ")\n";
            }
        }
    }
    require(failures == 0, "Ordinary RGB publication/far fallback ordering regression");
}

// Use the real early helper rather than FarFixture::submit: sky rejection must
// leave even an empty stock cache untouched. This also keeps old-production RED
// safe: its first unexpected GPU admission fails before any oversized CPU draw.
void require_sky_decline(FarFixture &fixture, std::string_view expected_error = {}) {
    zmth::matrix_stack().top = 1;
    zmth::matrix_stack().slot[1] = &fixture.camera;
    const auto resource = fixture.model.render_geometry;
    const auto materials = fixture.model.render_materials;
    const auto buffers = zmod::draw_buffers();
    const auto work = zmod::clip2d();
    const auto calls = fixture.renderer.submissions;
    const auto unsupported = fixture.renderer.unsupported;
    const int rounding = std::fegetround();
    const int flags = std::fetestexcept(FE_ALL_EXCEPT);
#ifdef GEOMETRY_TEST_MXCSR
    const unsigned mxcsr = _mm_getcsr();
#endif
    bool submitted = false;
    std::string actual_error;
    try {
        submitted = zmod::submit_geometry(fixture.node);
    } catch (const std::runtime_error &error) {
        actual_error = error.what();
    }
    require(!submitted && actual_error == expected_error &&
                fixture.renderer.submissions == calls &&
                fixture.model.render_geometry == resource &&
                fixture.model.render_materials == materials,
            "Native sky stock admission must decline before GPU/cache creation");
    const bool capacity = expected_error == "Legacy model draw buffer capacity exceeded";
    require(fixture.renderer.unsupported == unsupported + unsigned(!capacity) &&
                fixture.emissions.empty() && zvid::draw_state().native_sky &&
                zmth::matrix_stack().top == 1 && std::fegetround() == rounding &&
                std::fetestexcept(FE_ALL_EXCEPT) == flags &&
                !std::memcmp(&buffers, &zmod::draw_buffers(), sizeof buffers) &&
                !std::memcmp(&work, &zmod::clip2d(), sizeof work),
            "Native sky rejection changed accounting, marker, buffers or caller FP state");
#ifdef GEOMETRY_TEST_MXCSR
    require(_mm_getcsr() == mxcsr, "Native sky rejection leaked MXCSR state");
#endif
    ++sky_cases;
}

void check_native_sky_handoff() {
    const bool original_sky = zvid::draw_state().native_sky;
    {
        FarFixture fixture;
        zvid::set_native_sky(true);
        std::fesetround(FE_UPWARD);
        std::feraiseexcept(FE_DIVBYZERO);
        require_sky_decline(fixture);
        require(!fixture.model.render_geometry && fixture.model.render_materials.empty(),
                "Fresh sky rejection registered a stock source");
    }
    require(zvid::draw_state().native_sky == original_sky,
            "Sky fixture failed to restore its caller marker");
    {
        FarFixture fixture;
        zmth::matrix_stack().top = 1;
        require(zmod::submit_geometry(fixture.node) && fixture.renderer.submissions == 1 &&
                    fixture.model.render_geometry && !zvid::draw_state().native_sky,
                "False sky marker stopped ordinary stock acceleration");
        ++sky_cases;
        // A changed source pointer would invalidate this cache in source_supported.
        // Sky rejection must not even enter that stock preflight.
        zmod::Material replacement = fixture.material;
        fixture.polygon.material = &replacement;
        zvid::set_native_sky(true);
        require_sky_decline(fixture);
        require(fixture.model.render_materials ==
                    std::vector<const zmod::Material *>{&fixture.material},
                "Sky rejection republished an existing material cache");
    }
    {
        FarFixture fixture;
        fixture.renderer.prepared = true;
        fixture.normals.resize((zmod::kModelVerts + 1) * 3, 0);
        fixture.model.normals = fixture.normals.data();
        fixture.count(0x18, zmod::kModelVerts + 1);
        zvid::set_native_sky(true);
        require(zmod::draw_model(&fixture.node, 0x20) == 0 &&
                    zmth::matrix_stack().top == 0 && zvid::draw_state().native_sky &&
                    fixture.renderer.submissions == 0 && fixture.renderer.unsupported == 0 &&
                    fixture.emissions.empty() && !fixture.model.render_geometry &&
                    fixture.model.render_materials.empty(),
                "Native sky exclusion displaced explicit prepared replacement precedence");
        ++sky_cases;
    }
    // The fixture restores the marker even when strict mode unwinds by exception.
    try {
        FarFixture fixture;
        fixture.renderer.mode = cc::geometry::Mode::gpu;
        zvid::set_native_sky(true);
        std::fesetround(FE_UPWARD);
        std::feraiseexcept(FE_DIVBYZERO);
        require_sky_decline(
            fixture,
            "Strict GPU geometry: unsupported model (reason=native-sky, name=(unnamed))");
        throw std::runtime_error("Authored sky fixture unwind");
    } catch (const std::runtime_error &error) {
        require(std::string_view(error.what()) == "Authored sky fixture unwind",
                "Strict sky rejection did not follow the unsupported-family contract");
    }
    require(zvid::draw_state().native_sky == original_sky,
            "Exceptional sky fixture failed to restore its caller marker");

    LegacyEmission baseline{};
    zvid::DeviceState baseline_device{};
    uint32_t baseline_mask = 0;
    for (bool original_route : {true, false}) {
        FarFixture fixture;
        fixture.renderer.mode = original_route ? cc::geometry::Mode::legacy
                                               : cc::geometry::Mode::partial;
        zvid::set_native_sky(true);
        require(zmod::draw_model(&fixture.node, 0x20) == 0 &&
                    zmth::matrix_stack().top == 0 && zvid::draw_state().native_sky &&
                    fixture.renderer.submissions == 0 && fixture.emissions.size() == 1 &&
                    !fixture.model.render_geometry && fixture.model.render_materials.empty() &&
                    fixture.renderer.unsupported == unsigned(!original_route),
                "Safe sky did not emit exactly once through the original TL producer");
        const auto &emission = fixture.emissions[0];
        require(emission.native_sky && emission.vertices.size() == 3 &&
                    emission.primitive == 6,
                "Original sky emission lost marker, primitive or vertices");
        if (original_route) {
            baseline = emission;
            baseline_device = zvid::device_state();
            baseline_mask = zmod::draw_state().clip.mask;
        } else {
            require(emission.texture == baseline.texture && emission.color == baseline.color &&
                        emission.camera == baseline.camera &&
                        !std::memcmp(emission.vertices.data(), baseline.vertices.data(),
                                     baseline.vertices.size() * sizeof(zmod::TLVertex)) &&
                        !std::memcmp(&baseline_device, &zvid::device_state(),
                                     sizeof baseline_device) &&
                        zmod::draw_state().clip.mask == baseline_mask,
                    "Sky fallback changed original TL geometry, colors or device state");
        }
        ++sky_cases;
    }

    // Vertex overflow, shaded-normal overflow and static-bake normal overflow
    // all fit the GPU source arrays, but cannot enter fixed-size CPU buffers.
    for (int source_kind : {0, 1, 2}) {
        FarFixture fixture;
        const uint32_t count = zmod::kModelVerts + 1;
        std::array<uint32_t, 3> normal_indices{{count - 1, count - 1, count - 1}};
        zcls::Light sun{};
        if (source_kind == 0) {
            fixture.positions.resize(count * 3, 0);
            fixture.model.vertices = fixture.positions.data();
            fixture.count(0x14, count);
        } else {
            fixture.normals.resize(count * 3, 0);
            fixture.normals[(count - 1) * 3 + 2] = 1;
            fixture.model.normals = fixture.normals.data();
            fixture.count(0x18, count);
            zmod::draw_state().vertex_shading = source_kind == 1;
        }
        if (source_kind == 2) {
            fixture.count(8, 1);
            fixture.polygon.flags = 3 | 0x200;
            fixture.polygon.normal_indices = normal_indices.data();
            zmod::draw_state().static_lights = 1;
            zmod::lighting().mask_base = 1;
            zmod::lighting().mask = &zmod::lighting().mask_base;
            sun.put<uint32_t>(0xb0, 0x108);
            sun.put<float>(0x9c, 1);
            auto &lights = zmod::light_list();
            lights = {};
            lights.any = lights.count = 1;
            lights.directed = 0;
            lights.list[0].data = &sun;
            lights.list[0].full = lights.list[0].reach = 1;
            zcls::frames().update_frame = zcls::frames().frame = 1;
        }
        zmth::matrix_stack().top = 1;
        require(zmod::submit_geometry(fixture.node) && fixture.renderer.submissions == 1,
                "Non-sky safe GPU source was restricted to CPU buffer capacity");
        ++sky_cases;
        zvid::set_native_sky(true);
        require_sky_decline(fixture, "Legacy model draw buffer capacity exceeded");
        const auto resource = fixture.model.render_geometry;
        const auto materials = fixture.model.render_materials;
        const auto buffers = zmod::draw_buffers();
        const auto work = zmod::clip2d();
        bool capacity_error = false;
        zmth::matrix_stack().top = 0;
        try {
            zmod::draw_model(&fixture.node, 0x20);
        } catch (const std::runtime_error &error) {
            capacity_error = std::string_view(error.what()) ==
                             "Legacy model draw buffer capacity exceeded";
        }
        require(capacity_error && fixture.renderer.submissions == 1 &&
                    fixture.renderer.unsupported == 0 && fixture.emissions.empty() &&
                    fixture.model.render_geometry == resource &&
                    fixture.model.render_materials == materials &&
                    zmth::matrix_stack().top == 0 && zvid::draw_state().native_sky &&
                    !std::memcmp(&buffers, &zmod::draw_buffers(), sizeof buffers) &&
                    !std::memcmp(&work, &zmod::clip2d(), sizeof work) &&
                    fixture.node.get<uint32_t>(0xc0) == 0,
                "Oversized native sky reached CPU preparation or static light baking");
        ++sky_cases;
    }
    require(zvid::draw_state().native_sky == original_sky,
            "Sky capacity fixtures failed to restore their caller marker");
    std::cout << "Native sky handoff: passed (" << sky_cases << " cases)\n";
}

void check_transparent_keys() {
    unsigned cases = 0;
    for (int rounding : {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO})
        for (bool strip : {false, true})
            for (uint32_t mask : {0U, 0x10U, 0xfU, 0x3fU})
                for (unsigned scenario = 0; scenario < 16; ++scenario) {
                    FarFixture fixture;
                    fixture.renderer.mode = cc::geometry::Mode::legacy;
                    std::fesetround(rounding);
                    fixture.material.flags = 1;
                    fixture.texture.type = 4;
                    zimg::Texture image{};
                    image.flags = 2;
                    fixture.entry.image = &image;
                    auto &clip = zmod::draw_state().clip;
                    const float left = 0, top = 0, right = 32, bottom = 32;
                    std::memcpy(&clip.side_04, &left, 4);
                    std::memcpy(&clip.side_08, &top, 4);
                    std::memcpy(&clip.side_1c, &right, 4);
                    std::memcpy(&clip.side_20, &bottom, 4);
                    fixture.positions = {-1, -1, 2, 1, -1, 4, 1, 1, 6, -1, 1, 5};
                    if (scenario & 1)
                        fixture.positions[8] = .5f;
                    if (scenario & 2)
                        fixture.positions[6] = -8;
                    if (scenario & 4)
                        fixture.positions[1] = 9;
                    if (scenario & 8)
                        fixture.positions[11] = .25f;
                    fixture.model.vertices = fixture.positions.data();
                    fixture.count(0x14, 4);
                    fixture.polygon.flags = (strip ? 0x400U : 0x100U) | 4;
                    fixture.draw(mask); // Independent, full current native producer.
                    zmth::matrix_stack().top = 1;
                    zmth::matrix_stack().slot[1] = &fixture.camera;
                    const auto resource = zmod::register_rigid_source(fixture.model).resource;
                    const auto pieces =
                        zmod::measure_transparent_geometry(fixture.model, *resource, mask, true);
                    if (pieces.size() != fixture.emissions.size())
                        std::cerr << "Alpha case strip=" << strip << " mask=" << mask
                                  << " scenario=" << scenario << " measured=" << pieces.size()
                                  << " native=" << fixture.emissions.size() << '\n';
                    require(pieces.size() == fixture.emissions.size(),
                            "Alpha key/native piece count changed");
                    for (size_t i = 0; i < pieces.size(); ++i) {
                        int32_t key;
                        std::memcpy(&key, &fixture.emissions[i].vertices[0].sz, 4);
                        require(pieces[i].key == key &&
                                    pieces[i].vertices == fixture.emissions[i].vertices.size(),
                                "Alpha first-corner/near/screen/strip key parity failed");
                        require(pieces[i].count == (strip ? 3U : 6U),
                                "Alpha piece lost its GPU index range");
                    }
                    if (!strip && scenario == 0) {
                        require(pieces.size() == 1 &&
                                    fixture.emissions[0].vertices[0].sz != 1.f / 4.25f,
                                "Alpha sort key changed from first corner to centroid");
                    }
                    ++cases;
                }
    // A 64-corner input is valid when it fits; an actual 65th clipped
    // corner must refuse before writing past position-only scratch storage.
    for (bool crossing : {false, true}) {
        FarFixture fixture;
        zmod::draw_state().backface = 0;
        fixture.material.flags = 1;
        fixture.texture.type = 4;
        zimg::Texture image{};
        image.flags = 2;
        fixture.entry.image = &image;
        std::vector<uint32_t> indices(64);
        std::vector<float> uvs(128);
        fixture.positions.resize(64 * 3);
        for (unsigned j = 0; j < 64; ++j) {
            const double angle = double(j) * 6.283185307179586 / 64;
            indices[j] = j;
            fixture.positions[3 * j] = float(1.019 + 1.02 * std::cos(angle));
            fixture.positions[3 * j + 1] = float(std::sin(angle));
            fixture.positions[3 * j + 2] = 3;
        }
        fixture.model.vertices = fixture.positions.data();
        fixture.polygon.vertex_indices = indices.data();
        fixture.polygon.uvs = uvs.data();
        fixture.polygon.flags = 64 | 0x100;
        fixture.count(0x14, 64);
        auto &clip = zmod::draw_state().clip;
        const float left = crossing ? 16.f : 0.f, top = 0, right = 64, bottom = 64;
        std::memcpy(&clip.side_04, &left, 4);
        std::memcpy(&clip.side_08, &top, 4);
        std::memcpy(&clip.side_1c, &right, 4);
        std::memcpy(&clip.side_20, &bottom, 4);
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[1] = &fixture.camera;
        const auto resource = zmod::register_rigid_source(fixture.model).resource;
        bool overflow = false;
        std::vector<cc::geometry::TransparentPiece> pieces;
        try {
            pieces = zmod::measure_transparent_geometry(fixture.model, *resource, 0xf);
        } catch (const std::length_error &) {
            overflow = true;
        }
        if (overflow != crossing || (!crossing && (pieces.size() != 1 || pieces[0].vertices != 64)))
            std::cerr << "Alpha clip boundary crossing=" << crossing << " overflow=" << overflow
                      << " pieces=" << pieces.size()
                      << " vertices=" << (pieces.empty() ? 0 : pieces[0].vertices) << '\n';
        require(overflow == crossing &&
                    (crossing || (pieces.size() == 1 && pieces[0].vertices == 64)),
                "Native alpha position clip did not charge/refuse its exact scratch capacity");
    }
    {
        const auto saved = zmod::clip2d();
        struct Restore {
            zmod::Clip2D value;
            ~Restore() { zmod::clip2d() = value; }
        } restore{saved};
        for (float depth : {.5f, 7e-8f, 1e-11f}) {
            zmod::Clip2D input{};
            input.tl[0] = {-1, 1, 1};
            input.tl[1] = {0, 2, depth};
            input.tl[2] = {1, 1, depth};
            for (auto &work : input.work)
                std::fill_n(work.color, 3, 128.f);
            zmod::ScreenClip rect{};
            rect.right = rect.bottom = 32;
            zmod::clip2d() = input;
            int32_t count = 3;
            require(zmod::clip2d_textured_lit(rect, &count) && count == 4,
                    "Native perspective witness did not clip");
            if (depth == 1e-11f)
                require(!std::isfinite(zmod::clip2d().work[1].light[1]),
                        "Native zero-depth cancellation witness lost its NaN point slot");
            auto positions = input;
            count = 3;
            bool refused = false;
            try {
                zmod::clip2d_depth(rect, &count, positions, true);
            } catch (const std::domain_error &) {
                refused = true;
            }
            require(refused == (depth != .5f),
                    "Alpha position-only perspective admission accepted unsafe weights");
        }
    }
    std::cout << "Transparent alpha perspective: finite weights and zero-depth refusal passed\n";
    std::cout << "Transparent position clip capacity: passed (64-corner boundary cases)\n";
    std::cout << "Transparent native key parity: passed (" << cases << " cases)\n";
}

struct AlphaQueueRenderer : Renderer {
    struct Packet : platform::DeferredModelGeometry {
        unsigned id;
        explicit Packet(unsigned n) : id(n) {}
    };
    std::vector<unsigned> sequence;
    bool throw_deferred = false;
    bool supports_sorted_model_geometry() const noexcept override { return true; }
    void draw_deferred_model_geometry(
        std::shared_ptr<const platform::DeferredModelGeometry> packet) override {
        if (throw_deferred)
            throw std::runtime_error("Authored alpha emit interruption");
        sequence.push_back(static_cast<const Packet &>(*packet).id);
    }
    void draw(platform::Primitive, const platform::TLVertex *vertices, int,
              const platform::DrawState &state) override {
        if (state.queue == platform::DrawQueue::Overlay) {
            require(state.depth_always, "GPU alpha changed overlay depth state");
            sequence.push_back(vertices[0].diffuse);
            return;
        }
        require(state.blend && !state.depth_write && !state.depth_always &&
                    state.source_blend == 5 && state.destination_blend == 6,
                "Native mixed queue lost transparent blend/depth state");
        sequence.push_back(vertices[0].diffuse);
    }
};

void check_transparent_queue() {
    FarState restore;
    AlphaQueueRenderer renderer;
    zvid::set_render3d(&renderer);
    zvid::draw_state() = {};
    zvid::device_state() = {};
    zvid::device_state().z_write = 1;
    const std::array<float, 18> depths{.4f, .2f, .3f, .2f, .2f, .2f, .2f, .2f, .2f,
                                       .2f, .2f, .2f, .2f, .2f, .2f, .1f, .4f, .2f};
    const auto add_cpu = [&](unsigned id) {
        auto *vertices = zvid::queue_transparent(6, 3, nullptr);
        require(vertices != nullptr, "Authored queue unexpectedly refused CPU polygon");
        for (unsigned corner = 0; corner < 3; ++corner) {
            vertices[corner] = {};
            vertices[corner].sz = depths[id];
            vertices[corner].diffuse = id;
        }
    };
    for (unsigned id = 0; id < depths.size(); ++id)
        add_cpu(id);
    auto &queue = zvid::transparent_queue();
    for (unsigned i = 0; i < queue.count; ++i)
        queue.order[i] = queue.count - 1 - i;
    zvid::sort_transparent();
    std::vector<unsigned> expected(queue.order, queue.order + queue.count);
    zvid::reset_producer_transport();
    std::weak_ptr<const platform::DeferredModelGeometry> lifetime;
    for (unsigned id = 0; id < depths.size(); ++id) {
        if (id % 2) {
            add_cpu(id);
            continue;
        }
        int32_t key;
        std::memcpy(&key, &depths[id], 4);
        auto packet = std::make_shared<AlphaQueueRenderer::Packet>(id);
        lifetime = packet;
        require(zvid::queue_model_geometry({{key, 3, packet}}),
                "GPU range did not enter native queue");
    }
    require(queue.count == depths.size() && queue.vertex_count == depths.size() * 3 &&
                !lifetime.expired(),
            "GPU range did not retain ownership or native capacity charge");
    zvid::flush_transparent();
    require(renderer.sequence == expected && queue.count == 0 && queue.vertex_count == 0 &&
                lifetime.expired(),
            "Mixed queue changed native equal-key permutation or flush lifetime");
    // An intermediate flush must end this sort domain; a later entry never joins it.
    renderer.sequence.clear();
    add_cpu(0);
    zvid::flush_transparent();
    auto packet = std::make_shared<AlphaQueueRenderer::Packet>(15);
    int32_t key;
    std::memcpy(&key, &depths[15], 4);
    require(zvid::queue_model_geometry({{key, 3, packet}}),
            "Intermediate flush refused fresh range");
    zvid::flush_transparent();
    require(renderer.sequence == std::vector<unsigned>{0, 15},
            "Intermediate alpha flush was deferred");
    auto &overlay = zvid::overlay_list();
    overlay.count = 1;
    overlay.polys[0] = {};
    overlay.polys[0].type = 1;
    overlay.polys[0].count = 3;
    overlay.polys[0].verts[0].diffuse = 9;
    zvid::flush_overlay();
    require(renderer.sequence == std::vector<unsigned>{0, 15, 9},
            "GPU alpha escaped the transparent-before-overlay boundary");
    queue.count = zvid::TransparentQueue::kMaxPolys - 1;
    const auto old_count = queue.count;
    require(!zvid::queue_model_geometry({{key, 3, packet}, {key, 3, packet}}) &&
                queue.count == old_count,
            "Whole-model polygon budget admission inserted a partial batch");
    queue.count = 0;
    queue.vertex_count = zvid::TransparentQueue::kMaxVerts - 5;
    require(!zvid::queue_model_geometry({{key, 3, packet}, {key, 3, packet}}) && queue.count == 0 &&
                queue.vertex_count == zvid::TransparentQueue::kMaxVerts - 5,
            "Whole-model vertex budget admission inserted a partial batch");
    zvid::reset_producer_transport();
    require(zvid::queue_model_geometry({{key, 3, packet}}), "Unwind fixture admission failed");
    renderer.throw_deferred = true;
    bool threw = false;
    try {
        zvid::flush_transparent();
    } catch (const std::runtime_error &) {
        threw = true;
    }
    require(threw && queue.count == 0 && queue.vertex_count == 0,
            "Interrupted GPU alpha flush retained stale queue entries");
    zvid::reset_producer_transport();
    std::cout << "Transparent mixed queue/order/capacity/unwind: passed\n";
}

void check_transparent_admission() {
    FarFixture fixture;
    AlphaQueueRenderer renderer;
    zvid::set_render3d(&renderer);
    fixture.material.flags = 1;
    fixture.texture.type = 4;
    zimg::Texture image{};
    image.flags = 2;
    fixture.entry.image = &image;
    zmth::matrix_stack().top = 1;
    require(zmod::submit_geometry(fixture.node),
            "Type-4 whole model remained texture-alpha-type CPU");
    require(renderer.submitted && renderer.last_reason == cc::geometry::CpuReason::none,
            "Admitted type-4 model retained CPU census reason");
    fixture.colors.fill(126.5f);
    const auto copied = zmod::copy_rigid_materials(fixture.model, *fixture.model.render_geometry);
    require(copied.size() == 1 && copied[0].color == 0xff7f7f7f,
            "Type-4 colour used material RGB instead of native rounded polygon RGB");
    const auto refuse_colour = [&](cc::geometry::CpuReason reason) {
        for (auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
            renderer.mode = mode;
            bool refused = false;
            try {
                refused = !zmod::submit_geometry(fixture.node);
            } catch (const std::runtime_error &error) {
                refused =
                    std::string_view(error.what()).find(cc::geometry::cpu_reason_name(reason)) !=
                    std::string_view::npos;
            }
            require(
                refused && renderer.last_reason == reason && zvid::transparent_queue().count == 0,
                "Native transparent colour refusal lost whole-model atomicity or strict reason");
        }
    };
    fixture.colors[3] = 127.f;
    refuse_colour(cc::geometry::CpuReason::transparent_vertex_colour);
    fixture.colors.fill(126.5f);
    zmod::lighting().tint_on = 1;
    refuse_colour(cc::geometry::CpuReason::transparent_native_lighting);
    zmod::lighting().tint_on = 0;
    uint32_t lighting_mask = 1;
    zmod::lighting().mask = &lighting_mask;
    zmod::light_list().any = 1;
    fixture.count(8, 1);
    refuse_colour(cc::geometry::CpuReason::transparent_native_lighting);
    zmod::light_list().any = 0;
    fixture.count(8, 2);
    zmod::fog().on = 1;
    refuse_colour(cc::geometry::CpuReason::transparent_native_fog);
    zmod::fog().on = 0;
    {
        zmod::ScopedRenderFog edge_only(10.f, 20.f);
        refuse_colour(cc::geometry::CpuReason::transparent_native_fog);
    }
    fixture.count(8, 0);
    // Native screen clipping interpolates floating attributes before packing.
    // Its perspective weights need not sum to one after separate rounding.
    // This is the retained 126.5 witness, through the real native clipper.
    auto &clipped = zmod::clip2d();
    clipped = {};
    clipped.tl[0] = {679.0020751953125f, 50.f, 0.9243875741958618f};
    clipped.tl[1] = {200.f, 200.f, .75f};
    clipped.tl[2] = {-252.83314514160156f, 100.f, 0.46239006519317627f};
    for (auto &work : clipped.work)
        std::fill_n(work.color, 3, 126.5f);
    int clipped_count = 3;
    zmod::ScreenClip rectangle{};
    rectangle.right = 800;
    rectangle.bottom = 400;
    require(zmod::clip2d_textured(rectangle, &clipped_count) && clipped_count == 4 &&
                zvid::unlit_textured_diffuse(clipped.work[0].color, 1.f) == 0xff7e7e7e,
            "Native uniform 126.5 clip no longer exercises interpolated-then-packed colour");
    const auto saved_positions = fixture.positions;
    for (bool near_cut : {false, true}) {
        auto &clip = zmod::draw_state().clip;
        clip.side_04 = clip.side_08 = 0;
        const float extent = 32;
        std::memcpy(&clip.side_1c, &extent, sizeof extent);
        std::memcpy(&clip.side_20, &extent, sizeof extent);
        fixture.positions = saved_positions;
        fixture.model.vertices = fixture.positions.data();
        fixture.positions[near_cut ? 2 : 0] = near_cut ? .5f : -5.f;
        fixture.model.invalidate_render_geometry();
        for (auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
            renderer.mode = mode;
            bool refused = false;
            try {
                refused = !zmod::submit_geometry(fixture.node, nullptr, 0x1f);
            } catch (const std::runtime_error &error) {
                refused = std::string_view(error.what()).find("transparent-native-colour-clip") !=
                          std::string_view::npos;
            }
            require(refused &&
                        renderer.last_reason ==
                            cc::geometry::CpuReason::transparent_native_colour_clip &&
                        zvid::transparent_queue().count == 0,
                    "Native colour cut escaped atomic refusal or strict diagnostics");
        }
    }
    fixture.positions = saved_positions;
    fixture.model.vertices = fixture.positions.data();
    fixture.model.invalidate_render_geometry();
    for (auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
        renderer.mode = mode;
        fixture.material.alpha = 127;
        bool refused = false;
        try {
            refused = !zmod::submit_geometry(fixture.node);
        } catch (const std::runtime_error &error) {
            refused =
                std::string_view(error.what()).find("material-alpha") != std::string_view::npos;
        }
        require(refused && renderer.last_reason == cc::geometry::CpuReason::material_alpha,
                "Type-4 admission masked material-alpha first refusal");
    }
    fixture.material.alpha = 255;
    std::array<zmod::Polygon, 2> polygons{fixture.polygon, fixture.polygon};
    polygons[1].priority = 1;
    fixture.model.polygons = polygons.data();
    fixture.count(0x10, 2);
    for (auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
        renderer.mode = mode;
        bool refused = false;
        try {
            refused = !zmod::submit_geometry(fixture.node);
        } catch (const std::runtime_error &error) {
            refused =
                std::string_view(error.what()).find("material-priority") != std::string_view::npos;
        }
        require(refused && renderer.last_reason == cc::geometry::CpuReason::material_priority &&
                    zvid::transparent_queue().count == 0,
                "Type-4 model admitted an earlier polygon before a later first refusal");
    }
    fixture.model.polygons = &fixture.polygon;
    fixture.count(0x10, 1);
    renderer.mode = cc::geometry::Mode::cpu_reference;
    require(!zmod::submit_geometry(fixture.node) &&
                renderer.last_reason == cc::geometry::CpuReason::texture_alpha_type,
            "Type-4 changed the CPU-reference route");
    renderer.mode = cc::geometry::Mode::legacy;
    require(!zmod::submit_geometry(fixture.node), "Type-4 changed the legacy route");
    std::cout << "Transparent whole-model admission/remaining reasons: passed\n";
}

void check_far_regressions() {
    struct Group { const char *name; void (*run)(); };
    const Group groups[]{
        {"safe/cache/prepared identity", check_far_cache_and_prepared},
        {"planes/rounding/nextafter", check_far_planes_and_rounding},
        {"typed radial range", check_typed_radial_far},
        {"transforms/cancellation/magnitude", check_far_transforms},
        {"subnormal registration/DAZ", check_far_subnormals},
        {"strict unwind/capacity", check_far_strict_and_capacity},
        {"original legacy polygon fans", check_far_legacy_fans},
        {"original legacy textured strips", check_far_legacy_strips},
        {"material publication/RGB ordering", check_material_publication_order}};
    unsigned failures = 0;
    for (const auto &group : groups) {
        const unsigned before = far_cases;
        try {
            group.run();
            std::cout << "Far regression " << group.name << ": passed ("
                      << far_cases - before << " cases)\n";
        } catch (const std::exception &error) {
            ++failures;
            std::cerr << "Far regression " << group.name << ": " << error.what() << '\n';
        }
    }
    std::cout << "Far regression groups: " << std::size(groups) - failures << "/"
              << std::size(groups) << ", cases attempted: " << far_cases << '\n';
    require(failures == 0, "Native far coverage regression");
}

void set_node_name(zcls::Node &node, const char *name) {
    std::memset(node.raw, 0, 0x24);
    if (name)
        std::strncpy(reinterpret_cast<char *>(node.raw), name, 0x23);
}

void check_cpu_geometry_census() {
    using Reason = cc::geometry::CpuReason;
    // A real refined sidecar bypasses submit_geometry for the entire source
    // model. Its uncarved polygon must still be counted and rejected in strict mode.
    {
        FarFixture fixture;
        set_node_name(fixture.node, "carved_ground");
        std::array<zmod::Polygon, 2> polygons{fixture.polygon, fixture.polygon};
        fixture.model.polygons = polygons.data();
        fixture.count(0x10, 2);
        auto mesh = std::make_shared<cc::geometry::DetailMesh>();
        mesh->positions = fixture.positions;
        mesh->normals = {0, 0, -1};
        mesh->polygons.resize(2);
        for (std::uint32_t index = 0; index < 3; ++index) {
            cc::geometry::DetailCorner corner{};
            corner.position = index;
            corner.color[0] = corner.color[1] = corner.color[2] = 255;
            mesh->polygons[0].push_back(corner);
        }
        mesh->carved = {1, 0};
        auto slot = std::make_shared<cc::geometry::DetailSlot>();
        slot->set_mesh(mesh);
        fixture.renderer.detail_slot = slot;
        zvid::install_model_draw_table();
        fixture.draw(0);
        const auto partial = fixture.renderer.census.snapshot();
        require(fixture.model.detail_draw && fixture.renderer.legacy_draws == 1 &&
                    partial.at(Reason::carved_detail_remainder).models == 1 &&
                    partial.at(Reason::carved_detail_remainder).draws == 1 &&
                    partial.at(Reason::carved_detail_remainder).top_names[0].name ==
                        "carved_ground",
                "Carved terrain remainder bypassed CPU census attribution");
        fixture.renderer.mode = cc::geometry::Mode::gpu;
        std::string error;
        try {
            fixture.draw(0);
        } catch (const std::runtime_error &failure) {
            error = failure.what();
        }
        require(error.find("reason=carved-detail-remainder") != std::string::npos &&
                    error.find("name=carved_ground") != std::string::npos &&
                    fixture.renderer.legacy_draws == 1 && zmth::matrix_stack().top == 0 &&
                    zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "Strict carved remainder lost reason/name or failed to unwind");
    }
    // 1. Every model-level rejection producer reports its exact primary reason and name.
    {
        auto check_reason = [](const char *label, Reason expected, auto configure) {
            FarFixture fixture;
            set_node_name(fixture.node, label);
            fixture.node.serial = 42;
            zmth::matrix_stack().top = 1;
            zmth::matrix_stack().slot[1] = &fixture.camera;
            configure(fixture);
            const bool submitted = zmod::submit_geometry(fixture.node);
            require(!submitted && fixture.renderer.unsupported == 1 &&
                        fixture.renderer.last_reason == expected &&
                        fixture.renderer.last_name == label,
                    "Model rejection producer reported wrong census reason or name");
            const auto snap = fixture.renderer.census.snapshot();
            require(snap.total_models == 1 && snap.at(expected).models == 1 &&
                        snap.at(expected).top_names.size() == 1 &&
                        snap.at(expected).top_names[0].name == label,
                    "Model census snapshot did not reconcile single rejection");
        };

        check_reason("no_mat", Reason::no_matrix,
                     [](FarFixture &) { zmth::matrix_stack().top = 0; });
        check_reason("sky_dome", Reason::native_sky,
                     [](FarFixture &) { zvid::set_native_sky(true); });
        check_reason("tree_billboard", Reason::billboard_model,
                     [](FarFixture &f) { f.count(0, 1); });
        check_reason("pt_cloud", Reason::point_model,
                     [](FarFixture &f) { f.count(0, 2); });
        check_reason("odd_type", Reason::other_model_type,
                     [](FarFixture &f) { f.count(0, 9); });
        check_reason("morph_mech", Reason::morph_model,
                     [](FarFixture &f) { f.count(0x1c, 3); });
        check_reason("lamp_post", Reason::model_lights,
                     [](FarFixture &f) { f.count(0x20, 1); });
        check_reason("empty_mesh", Reason::missing_geometry,
                     [](FarFixture &f) { f.count(0x10, 0); });
        check_reason("hud_overlay", Reason::overlay_model,
                     [](FarFixture &) { zmod::draw_state().overlay = 1; });
        check_reason("second_pass", Reason::second_pass_model,
                     [](FarFixture &) { zmod::draw_state().second_pass = 1; });
        check_reason("fade_hull", Reason::model_opacity,
                     [](FarFixture &) { zmod::draw_state().opacity = 0.5f; });
        check_reason("tread_belt", Reason::uv_scroll, [](FarFixture &f) {
            const float scroll = 0.25f;
            std::memcpy(f.model.header + 0x28, &scroll, sizeof(scroll));
        });
        check_reason("no_mat_poly", Reason::missing_material,
                     [](FarFixture &f) { f.polygon.material = nullptr; });
        check_reason("glass_alpha", Reason::material_alpha,
                     [](FarFixture &f) { f.material.alpha = 128; });
        check_reason("cycle_screen", Reason::texture_cycle,
                     [](FarFixture &f) { f.material.flags = 4; });
        check_reason("decal_prio", Reason::material_priority,
                     [](FarFixture &f) { f.polygon.priority = 2; });
        check_reason("bad_arity", Reason::polygon_arity,
                     [](FarFixture &f) { f.polygon.flags = 2; });
        check_reason("no_tex", Reason::missing_texture, [](FarFixture &f) {
            f.material.flags = 1;
            f.material.texture = nullptr;
        });
        check_reason("no_uvs", Reason::missing_uvs, [](FarFixture &f) {
            f.material.flags = 1;
            f.polygon.uvs = nullptr;
        });
        check_reason("cutout_tex", Reason::texture_alpha_type, [](FarFixture &f) {
            f.material.flags = 1;
            f.texture.type = 5;
        });
        check_reason("bad_handle", Reason::invalid_texture_handle, [](FarFixture &f) {
            f.material.flags = 1;
            f.texture.handle = -1;
        });
        check_reason("bad_addr", Reason::unsupported_texture_addressing, [](FarFixture &f) {
            f.material.flags = 1;
            f.texture.address_u = 2;
        });
        check_reason("far_ridge", Reason::far_plane,
                     [](FarFixture &f) { f.depths(12, 12, 12); });
        check_reason("backend_no", Reason::backend_refusal,
                     [](FarFixture &f) { f.renderer.accept = false; });
        check_reason("prep_defer", Reason::prepared_binding_deferred, [](FarFixture &f) {
            f.renderer.accept = false;
            f.renderer.refusal_reason = Reason::prepared_binding_deferred;
        });
        check_reason("bad_backend_context", Reason::backend_invalid_context, [](FarFixture &f) {
            f.renderer.accept = false;
            f.renderer.refusal_reason = Reason::backend_invalid_context;
        });
    }

    // 2. Primary precedence with simultaneous blockers (no double count) + cycle pointer unchanged.
    {
        FarFixture fixture;
        set_node_name(fixture.node, "multi_blocker");
        fixture.count(0x1c, 2); // morph
        fixture.count(0x20, 1); // model lights
        fixture.material.alpha = 100;
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[1] = &fixture.camera;
        require(!zmod::submit_geometry(fixture.node) && fixture.renderer.unsupported == 1 &&
                    fixture.renderer.last_reason == Reason::morph_model,
                "Simultaneous blockers did not pick authoritative primary reason once");
        const auto snap = fixture.renderer.census.snapshot();
        require(snap.total_models == 1 && snap.at(Reason::morph_model).models == 1 &&
                    snap.at(Reason::model_lights).models == 0 &&
                    snap.at(Reason::material_alpha).models == 0,
                "Simultaneous blockers double-counted secondary reasons");

        // Live cycle pointer without flags&4 still admits GPU geometry.
        FarFixture cycle_ptr;
        zmod::Cycle cycle{};
        cycle_ptr.material.cycle = &cycle;
        cycle_ptr.material.flags = 0;
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[1] = &cycle_ptr.camera;
        require(zmod::submit_geometry(cycle_ptr.node) && cycle_ptr.renderer.unsupported == 0,
                "Census widened refusal for cycle pointer without flags&4");
    }

    // 3. Strict mode names exact reason and node, including early point model, and unwinds state.
    {
        FarFixture strict;
        strict.renderer.mode = cc::geometry::Mode::gpu;
        set_node_name(strict.node, "star_pts");
        strict.count(0, 2);
        std::string err;
        try {
            zmod::draw_model(&strict.node, 0x3f);
        } catch (const std::runtime_error &error) {
            err = error.what();
        }
        require(err == "Strict GPU geometry: unsupported model (reason=point-model, name=star_pts)" &&
                    zmth::matrix_stack().top == 0 &&
                    zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "Strict point model did not report exact reason/name or unwind state");

        FarFixture strict_alpha;
        strict_alpha.renderer.mode = cc::geometry::Mode::gpu;
        set_node_name(strict_alpha.node, "cockpit_glass");
        strict_alpha.material.alpha = 120;
        err.clear();
        try {
            zmod::draw_model(&strict_alpha.node, 0x3f);
        } catch (const std::runtime_error &error) {
            err = error.what();
        }
        require(err == "Strict GPU geometry: unsupported model (reason=material-alpha, name=cockpit_glass)" &&
                    zmth::matrix_stack().top == 0 &&
                    zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "Strict material-alpha model did not report exact reason/name or unwind state");
    }

    // 4. Queued transparent & overlay attribution survives scope exit and flush order.
    {
        FarFixture fixture;
        zvid::install_model_draw_table();
        zvid::reset_producer_transport();

        // Model A queues a transparent polygon (material_alpha).
        set_node_name(fixture.node, "glass_a");
        fixture.node.serial = 101;
        fixture.material.alpha = 128;
        fixture.draw(0);
        require(zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "draw_model leaked cpu_diagnostic scope after transparent queue");

        // Model B queues an overlay polygon (overlay_model).
        FarFixture overlay_node;
        set_node_name(overlay_node.node, "hud_ovl_b");
        overlay_node.node.serial = 202;
        zvid::set_render3d(&fixture.renderer);
        zvid::install_model_draw_table();
        zmod::draw_state().overlay = 1;
        overlay_node.draw(0);
        zmod::draw_state().overlay = 0;
        require(zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "draw_model leaked cpu_diagnostic scope after overlay queue");

        // Model C draws immediately (uv_scroll) BEFORE queues flush.
        FarFixture scroll_node;
        set_node_name(scroll_node.node, "tread_c");
        scroll_node.node.serial = 303;
        zvid::set_render3d(&fixture.renderer);
        zvid::install_model_draw_table();
        const float scroll = 0.5f;
        std::memcpy(scroll_node.model.header + 0x28, &scroll, sizeof(scroll));
        scroll_node.draw(0);

        // Flush transparent and overlay queues AFTER all model scopes have exited.
        zvid::flush_transparent();
        zvid::flush_overlay();

        const auto snap = fixture.renderer.census.snapshot();
        require(snap.at(Reason::material_alpha).models == 1 &&
                    snap.at(Reason::material_alpha).draws == 1 &&
                    snap.at(Reason::material_alpha).top_names[0].name == "glass_a",
                "Queued transparent draw lost original model reason/name at flush");
        require(snap.at(Reason::overlay_model).models == 1 &&
                    snap.at(Reason::overlay_model).draws == 1 &&
                    snap.at(Reason::overlay_model).top_names[0].name == "hud_ovl_b",
                "Queued overlay draw lost original model reason/name at flush");
        require(snap.at(Reason::uv_scroll).models == 1 &&
                    snap.at(Reason::uv_scroll).draws == 1 &&
                    snap.at(Reason::uv_scroll).top_names[0].name == "tread_c",
                "Immediate uv_scroll draw lost reason/name");
        std::uint64_t sum_models = 0, sum_draws = 0;
        for (const auto &entry : snap.reasons) {
            sum_models += entry.models;
            sum_draws += entry.draws;
        }
        require(sum_models == snap.total_models && sum_draws == snap.total_draws &&
                    snap.total_models == 3 && snap.total_draws == 3,
                "Census category totals failed to reconcile across immediate and queued draws");
    }

    // 5. Non-model CPU 3D producers: clear_fan, draw_tint_quad, draw_sprite, flare, effects.
    {
        FarFixture fixture;
        zvid::install_model_draw_table();
        zvid::reset_producer_transport();

        const float fan_pts[9]{1.f, 1.f, 0.5f, 10.f, 1.f, 0.5f, 5.f, 10.f, 0.5f};
        zvid::clear_fan(fan_pts, 3);

        const int32_t rect[4]{0, 0, 32, 32};
        zvid::set_tint_quad(0xffff, rect, 0.5);
        zvid::draw_tint_quad();

        const auto saved_fog_active = zrndr::device_fog().active;
        zrndr::device_fog().active = 1;
        zmod::draw_state().clip.side_04 = 0;
        zmod::draw_state().clip.side_08 = 0;
        const float max_xy = 64.f;
        std::memcpy(&zmod::draw_state().clip.side_1c, &max_xy, 4);
        std::memcpy(&zmod::draw_state().clip.side_20, &max_xy, 4);
        const float sprite_pos[3]{16.f, 16.f, 0.5f};
        require(zrndr::draw_sprite(sprite_pos, &fixture.entry, 4.f, 1.f, 0) ==
                    zrndr::SpriteDrawResult::Dispatched,
                "Generic billboard draw_sprite failed to dispatch");
        {
            const zvid::FlareDiagnosticScope flare(0, 8.f);
            require(zrndr::draw_sprite(sprite_pos, &fixture.entry, 4.f, 1.f, 0) ==
                        zrndr::SpriteDrawResult::Dispatched,
                    "Flare draw_sprite failed to dispatch");
        }
        {
            platform::EffectSprite rain{};
            rain.kind = platform::EffectSpriteKind::Rain;
            const zvid::EffectSpriteScope rain_scope(rain);
            require(zrndr::draw_sprite(sprite_pos, &fixture.entry, 4.f, 1.f, 0) ==
                        zrndr::SpriteDrawResult::Dispatched,
                    "Rain draw_sprite failed to dispatch");
        }
        zcls::Camera camera{};
        camera.floats(0xb8)[2] = 1;
        camera.floats(0x1b8)[2] = 1;
        camera.floats(0xc4)[2] = 10;
        camera.floats(0x1c4)[2] = -1;
        struct CameraScope {
            zcls::Camera *previous = zmod::walk_state().camera;
            ~CameraScope() { zmod::walk_state().camera = previous; }
        } camera_scope;
        zmod::walk_state().camera = &camera;
        zmod::Particle particle{};
        particle.pos[2] = 3;
        particle.size = 1.5f;
        particle.age = 0.5f;
        particle.life = particle.inv_life = 1;
        particle.far_start = particle.far_end = 100;
        particle.textures.push_back({0, &fixture.entry});
        zmod::particle_draw(particle, fixture.camera.m, 1, 16);
        particle.presentation_tag = zmod::kPuffTagMissileTrail;
        zmod::particle_draw(particle, fixture.camera.m, 1, 16);
        zvid::flush_transparent();
        zrndr::device_fog().active = saved_fog_active;

        const auto snap = fixture.renderer.census.snapshot();
        require(snap.at(Reason::clear_fan).draws == 1 &&
                    snap.at(Reason::clear_fan).top_names[0].name == "clear-fan" &&
                    snap.at(Reason::tint_quad).draws == 1 &&
                    snap.at(Reason::tint_quad).top_names[0].name == "tint-quad" &&
                    snap.at(Reason::sprite_billboard).draws == 1 &&
                    snap.at(Reason::sprite_billboard).top_names[0].name == "sprite-billboard" &&
                    snap.at(Reason::lens_flare).draws == 1 &&
                    snap.at(Reason::lens_flare).top_names[0].name == "lens-flare" &&
                    snap.at(Reason::weather_rain).draws == 1 &&
                    snap.at(Reason::weather_rain).top_names[0].name == "weather-rain" &&
                    snap.at(Reason::particle_sprite).draws == 1 &&
                    snap.at(Reason::particle_sprite).top_names[0].name == "particle-sprite" &&
                    snap.at(Reason::effect_missile_trail).draws == 1 &&
                    snap.at(Reason::effect_missile_trail).top_names[0].name == "effect-missile-trail" &&
                    snap.total_draws == 7 &&
                    zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "Non-model CPU 3D producers did not attribute cleanly");
    }

    // Unnamed models keep a real name ID through queued draws and late callbacks.
    {
        FarFixture fixture;
        zvid::install_model_draw_table();
        zvid::reset_producer_transport();
        fixture.renderer.capture_model_context = true;
        fixture.material.alpha = 128;
        fixture.draw(0);
        zvid::flush_transparent();
        const auto snapshot = fixture.renderer.census.snapshot();
        const auto &reason = snapshot.at(Reason::material_alpha);
        require(reason.models == 1 && reason.draws == 1 && reason.top_names.size() == 1 &&
                    reason.top_names[0].name == "(unnamed)" &&
                    reason.top_names[0].models == 1 && reason.top_names[0].draws == 1,
                "Unnamed model count and queued draw were split across names");
        require(fixture.renderer.counted_model_diagnostic.reason == Reason::material_alpha &&
                    fixture.renderer.counted_model_diagnostic.name_id ==
                        cc::geometry::CpuCensus::kNoNameId,
                "Late model callback lost its already-counted refusal diagnostic");
    }
    {
        Renderer renderer;
        const auto model_name = renderer.census.note_model(
            Reason::material_alpha, 1, 1, 1, 1, "outer_model");
        platform::DrawState state;
        state.cpu_diagnostic = {Reason::material_alpha, model_name};
        state.effect_sprite.kind = platform::EffectSpriteKind::Rain;
        renderer.draw(platform::Primitive::kFan, nullptr, 3, state);
        state.effect_sprite = {};
        state.flare_diagnostic.slot = 0;
        renderer.draw(platform::Primitive::kFan, nullptr, 3, state);
        const auto snapshot = renderer.census.snapshot();
        require(snapshot.at(Reason::weather_rain).top_names[0].name == "weather-rain" &&
                    snapshot.at(Reason::lens_flare).top_names[0].name == "lens-flare",
                "Overriding effect or flare inherited the outer model name");
    }
    {
        zcls::Node node{};
        std::memset(node.raw, 'N', 0x24);
        node.put<uint32_t>(0x24, 0x020a7f01);
        node.put<uint32_t>(0x28, 0x01020304);
        cc::geometry::CpuCensus census;
        const auto first = census.note_model(Reason::model_lights, 1, 1, 1, 1, node.name());
        const std::string expected(0x24, 'N');
        require(census.name_for(first) == expected,
                "Unterminated node name read binary fields after its 36-byte field");
        node.put<uint32_t>(0x24, 0x11223344);
        const auto second = census.note_model(Reason::model_lights, 2, 1, 1, 1, node.name());
        require(second == first && census.snapshot().interned_names == 1,
                "Changing node flags invented another model name");
        require(cc::geometry::strict_model_error(Reason::model_lights, node.name()).find(
                    "name=" + expected + ")") != std::string::npos,
                "Strict model error read beyond the node name field");
        std::memcpy(node.raw, "a\n\x02\x7f" "b", 6);
        const auto clean = census.note_model(Reason::model_lights, 3, 1, 1, 1, node.name());
        const auto safe_name = census.name_for(clean);
        require(safe_name.size() == 5 && safe_name.front() == 'a' && safe_name.back() == 'b',
                "Sanitizing a model name lost its printable bytes");
        for (unsigned char byte : safe_name)
            require(byte >= 0x20 && byte != 0x7f,
                    "Interned node name retained an ASCII control byte");
        const auto error = cc::geometry::strict_model_error(Reason::model_lights, node.name());
        require(error.find(std::string(safe_name)) != std::string::npos,
                "Strict model error did not use the sanitized census name");
        const auto draw_error = cc::geometry::strict_draw_error(Reason::model_lights, "a\nb");
        require(draw_error.find('\n') == std::string::npos,
                "Strict draw error retained an ASCII control byte");
    }
    {
        cc::geometry::CpuCensus census;
        std::uint32_t first{};
        for (std::uintptr_t identity = 1; identity <= census.kMaxInternedNames; ++identity) {
            const auto name = "bounded_" + std::to_string(identity);
            const auto id = census.note_model(Reason::material_alpha, 1, identity, 1,
                                              identity, name.c_str());
            require(id != census.kOverflowNameId, "Name table capped before its admitted limit");
            if (identity == 1)
                first = id;
        }
        const auto overflow = census.note_model(Reason::material_alpha, 1,
            census.kMaxInternedNames + 1, 1, 1, "overflow");
        census.note_draw(Reason::material_alpha, overflow);
        const auto existing = census.intern_static_name("bounded_1");
        const auto snapshot = census.snapshot();
        require(overflow == census.kOverflowNameId && existing == first &&
                    snapshot.interned_names == census.kMaxInternedNames &&
                    snapshot.name_table_capped &&
                    snapshot.at(Reason::material_alpha).top_names[0].name == "(other)" &&
                    snapshot.at(Reason::material_alpha).top_names[0].models == 1 &&
                    snapshot.at(Reason::material_alpha).top_names[0].draws == 1,
                "Name table saturation lost bounds, existing IDs or overflow counts");
    }
    {
        cc::geometry::CpuCensus census;
        const auto old_name = census.note_model(Reason::model_lights, 1, 1, 7, 2, "old_epoch");
        census.note_draw(Reason::model_lights, old_name);
        for (std::uintptr_t identity = 2; identity <= census.kMaxIdentityCache; ++identity)
            census.intern_model_name(1, identity, 7, 2, "old_epoch");
        census.reset_identity_cache();
        const auto new_name = census.note_model(Reason::model_lights, 2, 1, 7, 2, "new_epoch");
        census.note_draw(Reason::model_lights, new_name);
        const auto snapshot = census.snapshot();
        require(new_name != old_name && new_name != census.kOverflowNameId &&
                    census.name_for(old_name) == "old_epoch" &&
                    census.name_for(new_name) == "new_epoch" &&
                    snapshot.total_models == 2 && snapshot.total_draws == 2 &&
                    snapshot.at(Reason::model_lights).top_names.size() == 2 &&
                    !snapshot.name_table_capped,
                "Epoch reset retained a saturated identity cache or lost historical counts");
    }

    // 6. Top-5 ordering (draws desc, models desc, name asc) & identity/epoch interning.
    {
        cc::geometry::CpuCensus census;
        const auto id_a = census.note_model(Reason::material_alpha, 1, 0x100, 1, 0x200, "z_alpha");
        census.note_draw(Reason::material_alpha, id_a);
        census.note_draw(Reason::material_alpha, id_a);
        // Same identity hits cache without adding a second interned name.
        const auto id_a2 = census.note_model(Reason::material_alpha, 1, 0x100, 1, 0x200, "ignored");
        require(id_a2 == id_a, "Same model identity did not reuse interned name ID");
        // Recycled pointer with new serial gets its own name.
        const auto id_b = census.note_model(Reason::material_alpha, 1, 0x100, 2, 0x200, "a_tie");
        census.note_draw(Reason::material_alpha, id_b);
        const auto id_c = census.note_model(Reason::material_alpha, 1, 0x101, 3, 0x201, "b_tie");
        census.note_draw(Reason::material_alpha, id_c);
        const auto id_d = census.note_model(Reason::material_alpha, 1, 0x102, 4, 0x202, "c_high");
        census.note_draw(Reason::material_alpha, id_d);
        census.note_draw(Reason::material_alpha, id_d);
        census.note_draw(Reason::material_alpha, id_d);
        const auto id_e = census.note_model(Reason::material_alpha, 1, 0x103, 5, 0x203, "d_mid");
        census.note_model(Reason::material_alpha, 1, 0x103, 5, 0x203, "d_mid");
        census.note_draw(Reason::material_alpha, id_e);
        const auto id_f = census.note_model(Reason::material_alpha, 1, 0x104, 6, 0x204, "e_zero");
        (void)id_f;
        const auto snap = census.snapshot();
        const auto &top = snap.at(Reason::material_alpha).top_names;
        require(top.size() == 5 &&
                    top[0].name == "c_high" && top[0].draws == 3 &&
                    top[1].name == "z_alpha" && top[1].draws == 2 &&
                    top[2].name == "d_mid" && top[2].draws == 1 && top[2].models == 2 &&
                    top[3].name == "a_tie" && top[3].draws == 1 && top[3].models == 1 &&
                    top[4].name == "b_tie" && top[4].draws == 1 && top[4].models == 1,
                "Top-5 census ordering or deterministic tie-breaking failed");
    }

    // Late frequent names must remain eligible for the top list, even after
    // hundreds of other names in the same family have been observed.
    {
        cc::geometry::CpuCensus census;
        for (std::uintptr_t identity = 1; identity <= 300; ++identity) {
            const auto name = "cold_" + std::to_string(identity);
            census.note_model(Reason::material_alpha, 1, identity, 1, identity, name.c_str());
        }
        const auto hot = census.note_model(Reason::material_alpha, 1, 301, 1, 301, "late_hot");
        for (unsigned draw = 0; draw < 500; ++draw)
            census.note_draw(Reason::material_alpha, hot);
        const auto snapshot = census.snapshot();
        require(snapshot.at(Reason::material_alpha).top_names[0].name == "late_hot" &&
                    snapshot.at(Reason::material_alpha).top_names[0].draws == 500 &&
                    !snapshot.name_table_capped,
                "Late frequent model names were silently lost from the top list");
    }
    {
        cc::geometry::CpuCensus census;
        for (std::uintptr_t identity = 1; identity <= census.kMaxIdentityCache; ++identity)
            census.intern_model_name(1, identity, 1, identity, "shared_name");
        const auto before = census.snapshot().name_intern_requests;
        const auto id = census.intern_model_name(1, census.kMaxIdentityCache + 1, 1, 1,
                                                 "must_not_collect_this_name");
        const auto after = census.snapshot();
        require(id == census.kOverflowNameId && after.name_table_capped &&
                    after.name_intern_requests == before && after.interned_names == 1,
                "Saturated identity cache continued to collect model names");
    }

    // 7. Legacy off path produces zero census work and keeps CpuDrawDiagnostic neutral.
    {
        FarFixture legacy;
        legacy.renderer.mode = cc::geometry::Mode::legacy;
        set_node_name(legacy.node, "legacy_mesh");
        legacy.material.alpha = 128;
        legacy.draw(0);
        const auto snap = legacy.renderer.census.snapshot();
        require(legacy.renderer.unsupported == 0 && snap.total_models == 0 &&
                    snap.total_draws == 0 && snap.interned_names == 0 &&
                    zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                "Legacy off path mutated CPU geometry census or diagnostic state");
    }

    // 8. HUD panel flat_quad producer: deferred transparent attribution, scope
    // restoration and legacy neutral diagnostics.
    {
        require(std::string_view(cc::geometry::cpu_reason_name(
                    Reason::screen_2d_canvas_rectangle)) == "screen-2d-canvas-rectangle" &&
                    std::string_view(cc::geometry::cpu_reason_name(
                        Reason::screen_2d_canvas_stroke)) == "screen-2d-canvas-stroke" &&
                    std::string_view(cc::geometry::cpu_reason_name(Reason::screen_2d_hud_panel)) ==
                        "screen-2d-hud-panel",
                "Screen-space 2D census reason names did not match expected static strings");

        struct HudHooksGuard {
            HudHooksGuard() { mech3::wire_hud(); }
            ~HudHooksGuard() { mech3::unwire_hud(); }
        } hud_hooks_guard;

        const float panel_corners[4][3]{
            {10.f, 20.f, 0.9f}, {10.f, 60.f, 0.9f}, {90.f, 60.f, 0.9f}, {90.f, 20.f, 0.9f}};

        {
            FarFixture fixture;
            zvid::reset_producer_transport();
            {
                const zvid::CpuDrawDiagnosticScope outer({Reason::material_alpha, 77u});
                mech3::hud_hooks().flat_quad(panel_corners, 0x0400, 153);
                require(zvid::transparent_queue().count == 1 &&
                            fixture.renderer.legacy_draws == 0 &&
                            zvid::draw_state().cpu_diagnostic.reason == Reason::material_alpha &&
                            zvid::draw_state().cpu_diagnostic.name_id == 77u,
                        "HUD panel flat_quad failed to queue or restore outer diagnostic scope");
            }
            require(zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                    "Outer diagnostic scope did not restore neutral state before flush");
            zvid::flush_transparent();
            const auto snap = fixture.renderer.census.snapshot();
            require(fixture.renderer.legacy_draws == 1 && !fixture.renderer.last_draw_state.sharp &&
                        fixture.renderer.last_draw_state.cpu_diagnostic.reason ==
                            Reason::screen_2d_hud_panel &&
                        fixture.renderer.last_draw_state.cpu_diagnostic.name_id ==
                            cc::geometry::CpuCensus::kStaticNameId &&
                        snap.total_draws == 1 && snap.total_models == 0 &&
                        snap.at(Reason::screen_2d_hud_panel).draws == 1 &&
                        snap.at(Reason::screen_2d_hud_panel).models == 0 &&
                        snap.at(Reason::screen_2d_hud_panel).top_names.size() == 1 &&
                        snap.at(Reason::screen_2d_hud_panel).top_names[0].name ==
                            "screen-2d-hud-panel" &&
                        snap.at(Reason::screen_2d_hud_panel).top_names[0].draws == 1 &&
                        snap.at(Reason::unlabelled_transparent).draws == 0 &&
                        snap.at(Reason::unlabelled_overlay).draws == 0 &&
                        zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                    "Deferred HUD panel transparent flush did not attribute cleanly");
        }

        {
            FarFixture legacy;
            legacy.renderer.mode = cc::geometry::Mode::legacy;
            zvid::reset_producer_transport();
            mech3::hud_hooks().flat_quad(panel_corners, 0x0400, 153);
            require(zvid::transparent_queue().count == 1 &&
                        zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                    "Legacy HUD panel flat_quad mutated diagnostic state while queueing");
            zvid::flush_transparent();
            const auto snap = legacy.renderer.census.snapshot();
            require(legacy.renderer.legacy_draws == 1 && !legacy.renderer.last_draw_state.sharp &&
                        legacy.renderer.last_draw_state.cpu_diagnostic.reason == Reason::none &&
                        legacy.renderer.last_draw_state.cpu_diagnostic.name_id ==
                            cc::geometry::CpuCensus::kStaticNameId &&
                        snap.total_draws == 0 &&
                        zvid::draw_state().cpu_diagnostic.reason == Reason::none,
                    "Legacy HUD panel flat_quad did not retain neutral diagnostics");
        }
    }
    std::cout << "CPU geometry per-reason census checks pass\n";
}
} // namespace

void check_native_alpha_cpu_arithmetic() {
    namespace arithmetic = cc::geometry::alpha;
    const int saved = std::fegetround();
    std::fesetround(FE_TONEAREST);
    unsigned divisions = 0, roots = 0;
    const auto check = [&](float x, float y) {
        volatile float quotient = x / y;
        if (std::isfinite(quotient)) {
            require(cc::geometry::alpha::bits<std::uint32_t>(arithmetic::divide(x, y)) ==
                        cc::geometry::alpha::bits<std::uint32_t>(float(quotient)),
                    "Native alpha CPU integer division differs from native RTE");
            ++divisions;
        }
        const float positive = std::abs(x);
        require(cc::geometry::alpha::bits<std::uint32_t>(arithmetic::sqrt32(positive)) ==
                    cc::geometry::alpha::bits<std::uint32_t>(std::sqrt(positive)),
                "Native alpha CPU integer sqrt32 differs from native RTE");
        volatile double xx = double(x) * double(x), yy = double(y) * double(y);
        volatile double sum = xx + yy;
        require(cc::geometry::alpha::bits<std::uint64_t>(arithmetic::sqrt64(sum)) ==
                    cc::geometry::alpha::bits<std::uint64_t>(std::sqrt(sum)),
                "Native alpha CPU integer sqrt64 differs from native RTE");
        ++roots;
    };
    for (unsigned exponent = 0; exponent < 255; ++exponent) {
        for (unsigned mantissa : {0u, 1u, 2u, 0x3fffffu, 0x400000u, 0x7ffffeu, 0x7fffffu}) {
            const float x = cc::geometry::alpha::bits<float>((exponent << 23) | mantissa);
            for (float y : {1.f, -1.f, 2.f, 3.f, 853.f, 16777215.f})
                check(x, y);
        }
    }
    std::uint32_t random = 5984;
    const auto next = [&] {
        random = random * 1664525u + 1013904223u;
        return random;
    };
    for (unsigned i = 0; i < 200000; ++i) {
        const auto xb = next(), yb = next();
        const float x =
            cc::geometry::alpha::bits<float>((xb & 0x807fffffu) | ((next() % 255u) << 23));
        const float y =
            cc::geometry::alpha::bits<float>((yb & 0x807fffffu) | ((1u + next() % 254u) << 23));
        check(x, y);
    }
    // Native double squares avoid binary32 overflow and preserve the distance.
    const float huge = 0x1p100f;
    volatile float squared = huge * huge;
    require(std::isinf(squared) && float(arithmetic::sqrt64(double(huge) * huge)) == huge,
            "Double hypot overflow witness stopped distinguishing binary32");
    // Packing boundaries remain truncation of a separately rounded +0.5.
    for (unsigned byte = 0; byte < 255; ++byte) {
        const float boundary = float(byte) + .5f;
        for (float source :
             {std::nextafter(boundary, 0.f), boundary, std::nextafter(boundary, 256.f)}) {
            volatile float shifted = source + .5f;
            require(std::uint32_t(shifted) ==
                        ((zvid::unlit_textured_diffuse(std::array<float, 3>{source, 0, 0}.data(),
                                                       1.f) >>
                          16u) &
                         255u),
                    "Native alpha byte boundary contract changed");
        }
    }
    std::fesetround(saved);
    std::cout << "Native alpha CPU arithmetic: " << divisions << " divisions, " << roots
              << " sqrt32/sqrt64 pairs and 765 byte-boundary rows passed\n";
}

int main() try {
    check_native_alpha_cpu_arithmetic();
    check_transparent_keys();
    check_transparent_queue();
    check_transparent_admission();
    float positions[]{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    uint32_t indices[]{0, 1, 2};
    zmod::Material material{};
    material.alpha = 255;
    material.r = 255;
    zmod::Polygon polygon{};
    polygon.flags = 3;
    polygon.vertex_indices = indices;
    polygon.material = &material;
    zmod::Model model{};
    model.vertices = positions;
    model.polygons = &polygon;
    auto set = [&](int offset, uint32_t value) { std::memcpy(model.header + offset, &value, 4); };
    set(8, 3);
    set(0x10, 1);
    set(0x14, 3);
    zcls::Node node{};
    node.model = &model;
    zmth::Mat34 base{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
    zmth::matrix_stack() = {};
    zmth::matrix_stack().slot[0] = &base;
    zmth::matrix_stack().identity[0] = 1;
    zmth::view().view = base;
    auto &projection = zmth::projection();
    projection.near_z = 1;
    projection.far_z = 10;
    projection.fx_near = projection.fy_near = 16;
    projection.cx = projection.cy = 16;
    zmod::draw_state() = {};
    zmod::draw_state().clip.near_z = 1;
    zmod::draw_state().clip.far_z = 10;
    Renderer renderer;
    zvid::set_render3d(&renderer);
    auto &buffers = zmod::draw_buffers();
    std::memset(buffers.cam, 0x5a, sizeof buffers.cam);
    std::memset(buffers.normals, 0x6b, sizeof buffers.normals);
    auto &work = zmod::clip2d();
    std::memset(work.tl, 0x7c, sizeof work.tl);
    const auto before = buffers;
    const auto before_work = work;
    renderer.prepared = true;
    require(zmod::draw_model(&node, 0x3f) == 0 && !model.render_geometry && !renderer.submitted &&
                renderer.legacy_draws == 0 &&
                !std::memcmp(before.cam, buffers.cam, sizeof buffers.cam) &&
                !std::memcmp(before.normals, buffers.normals, sizeof buffers.normals) &&
                !std::memcmp(before_work.tl, work.tl, sizeof work.tl),
            "Prepared early handoff still registered stock geometry or ran CPU producer loops");
    renderer.prepared = false;
    require(zmod::draw_model(&node, 0x3f) == 0, "Original model return changed");
    require(renderer.submitted && renderer.legacy_draws == 0,
            "Early owned submission was bypassed");
    require(!std::memcmp(before.cam, buffers.cam, sizeof buffers.cam) &&
                !std::memcmp(before.normals, buffers.normals, sizeof buffers.normals) &&
                !std::memcmp(before_work.tl, work.tl, sizeof work.tl),
            "CPU transform/normal/polygon output was still produced");
    require(zmth::matrix_stack().top == 0, "Original matrix stack did not unwind");
    const auto original = renderer.submitted;
    require(original->indices.size() == 3 && original->vertices[0].y == 1,
            "Corner ordering was not normalized");
    require(zmod::draw_model(&node, 0x3f) == 0 && renderer.submitted == original,
            "Unchanged source rebuilt immutable geometry");
    positions[0] = -2;
    model.invalidate_render_geometry();
    require(zmod::draw_model(&node, 0x3f) == 0 && renderer.submitted != original &&
                renderer.submitted->identity != original->identity && original->vertices[2].x == -1,
            "Changed source reused or overwrote a pending immutable resource");
    std::fesetround(FE_UPWARD);
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_DIVBYZERO);
    zmth::Mat34 camera = base;
    zmth::matrix_stack().top = 1;
    zmth::matrix_stack().slot[1] = &camera;
    require(zmod::submit_geometry(node), "Direct early handoff rejected authored geometry");
    require(std::fegetround() == FE_UPWARD && std::fetestexcept(FE_ALL_EXCEPT) == FE_DIVBYZERO,
            "Rendering callback leaked FP environment");
    std::fenv_t before_material_fixtures{};
    require(std::fegetenv(&before_material_fixtures) == 0,
            "Cannot preserve material fixture caller FP state");
    unsigned material_failures = 0;
    for (unsigned polygon_count : {3U, 14U}) {
        const auto *prior_renderer = zvid::render3d();
        std::fesetround(FE_TOWARDZERO);
        std::feclearexcept(FE_ALL_EXCEPT);
        std::feraiseexcept(FE_OVERFLOW);
        const auto prior_round = std::fegetround();
        const auto prior_flags = std::fetestexcept(FE_ALL_EXCEPT);
        try {
            check_material_ordinals(polygon_count);
            require(zvid::render3d() == prior_renderer && std::fegetround() == prior_round &&
                        std::fetestexcept(FE_ALL_EXCEPT) == prior_flags,
                    "Material fixture success changed caller renderer/FP state");
            bool unwound = false;
            try {
                check_material_ordinals(polygon_count, true);
            } catch (const std::runtime_error &error) {
                unwound = std::string_view(error.what()) == "Authored material fixture unwind";
            }
            require(unwound && zvid::render3d() == prior_renderer &&
                        std::fegetround() == prior_round &&
                        std::fetestexcept(FE_ALL_EXCEPT) == prior_flags,
                    "Material fixture unwind changed caller renderer/FP state");
            std::cout << "Material ordinal fixture " << polygon_count << ": passed\n";
        } catch (const std::exception &error) {
            ++material_failures;
            std::cerr << "Material ordinal fixture " << polygon_count << ": " << error.what()
                      << '\n';
        }
    }
    std::fesetenv(&before_material_fixtures);
    zvid::set_render3d(&renderer);
    require(material_failures == 0, "Original polygon material identity regression");
    std::cout << "Material fixture renderer/FP restoration and outer unwind pass\n";
    std::fesetround(FE_TONEAREST);
    zmth::matrix_stack().top = 0;
    material.alpha = 100;
    renderer.mode = cc::geometry::Mode::gpu;
    bool rejected = false;
    try {
        zmod::draw_model(&node, 0x3f);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && renderer.unsupported == 1 && zmth::matrix_stack().top == 0,
            "Strict GPU mode silently used CPU geometry or failed to unwind");
    material.alpha = 255;
    renderer.mode = cc::geometry::Mode::partial;
    renderer.accept = false;
    require(!zmod::submit_geometry(node), "Unsupported backend was reported as submitted");
    bool bad_index = false;
    indices[0] = 999;
    try {
        cc::geometry::register_resource(positions, 3, nullptr, 0,
                                        {{3, indices, nullptr, nullptr, false, false}});
    } catch (const std::runtime_error &) {
        bad_index = true;
    }
    require(bad_index, "Registration accepted an out-of-bounds index");
    float strip_positions[]{-1, -1, 3, 1, -1, 3, -1, 1, 3, 1, 1, 3};
    uint32_t strip_indices[]{0, 1, 2, 3};
    const auto strip = cc::geometry::register_resource(
        strip_positions, 4, nullptr, 0, {{4, strip_indices, nullptr, nullptr, true, false}});
    require(strip->indices == std::vector<uint32_t>{0, 1, 2, 2, 1, 3} && strip->ranges[0].two_sided,
            "Registered strip changed legacy winding or two-sided behavior");
    zvid::set_render3d(nullptr);
    std::cout << "Early geometry handoff, skipped CPU loops, immutable revisions, FP and strict "
                 "rejection pass\n";
    check_native_sky_handoff();
    check_far_regressions();
    check_cpu_geometry_census();
    {
        auto check_raw_ordinals = [&](std::uint32_t poly_count) {
            float pos[]{-1, -1, 3, 1, -1, 3, 0, 1, 3, 1, 1, 3};
            float nrm[]{0, 0, -1, 0, 1, 0, 1, 0, 0, 0, 0, 1};
            float uv_coords[]{0.f, 0.f, 1.f, 0.f, 0.5f, 1.f, 1.f, 1.f};
            uint32_t idx[]{0, 1, 2, 3};
            uint32_t nidx[]{0, 1, 2, 3};
            zvid::D3DTexture tex_a{}, tex_b{};
            tex_a.type = tex_b.type = 1;
            tex_a.handle = 11;
            tex_b.handle = 22;
            tex_a.address_u = 1;
            tex_a.address_v = 3;
            tex_b.address_u = 3;
            tex_b.address_v = 1;
            zimg::TextureEntry entry_a{}, entry_b{};
            entry_a.surface = &tex_a;
            entry_b.surface = &tex_b;
            zmod::Material mat_a{}, mat_b{}, poison_mat{};
            mat_a.alpha = mat_b.alpha = poison_mat.alpha = 255;
            mat_a.flags = 1;
            mat_a.texture = &entry_a;
            mat_a.r = 300.f;
            mat_a.g = -10.f;
            mat_a.b = 128.f;
            mat_b.flags = 1;
            mat_b.texture = &entry_b;
            mat_b.r = 16.f;
            mat_b.g = 240.f;
            mat_b.b = 32.f;
            std::vector<zmod::Polygon> polys(poly_count);
            const unsigned first_a = poly_count == 3 ? 2u : 3u;
            for (unsigned i = 0; i < poly_count; ++i) {
                auto &p = polys[i];
                const bool use_strip = (i % 2 == 1);
                const bool use_two_sided = (i % 3 == 0);
                p.flags = (use_strip ? 4u : 3u) | 0x200u | (use_strip ? 0x400u : 0u) |
                          (use_two_sided ? 0x100u : 0u);
                p.vertex_indices = idx;
                p.normal_indices = nidx;
                p.uvs = uv_coords;
                p.material = (i < first_a) ? &mat_a : &mat_b;
            }
            zmod::Model raw_model{};
            raw_model.vertices = pos;
            raw_model.normals = nrm;
            raw_model.polygons = polys.data();
            const uint32_t vcount = 4, ncount = 4;
            std::memcpy(raw_model.header + 0x10, &poly_count, 4);
            std::memcpy(raw_model.header + 0x14, &vcount, 4);
            std::memcpy(raw_model.header + 0x18, &ncount, 4);

            zmod::draw_state().overlay = 1;
            zmod::draw_state().second_pass = 1;
            zmod::draw_state().opacity = 0.25f;
            const zmod::RigidGeometryEligibility ok_elig{false, false, 1.f};
            require(zmod::rigid_source_supported(raw_model, ok_elig),
                    "Raw eligibility read global draw_state instead of explicit argument");
            require(!zmod::rigid_source_supported(raw_model, {true, false, 1.f}) &&
                        !zmod::rigid_source_supported(raw_model, {false, true, 1.f}) &&
                        !zmod::rigid_source_supported(raw_model, {false, false, 0.5f}),
                    "Explicit raw eligibility flags were ignored");
            zmod::draw_state().overlay = 0;
            zmod::draw_state().second_pass = 0;
            zmod::draw_state().opacity = 1.f;

            require(!raw_model.render_geometry && raw_model.render_materials.empty(),
                    "Empty model caches were mutated before raw registration");
            const auto preflight_bytes = zmod::preflight_rigid_source_bytes(raw_model);
            const auto reg_empty = zmod::register_rigid_source(raw_model);
            const auto mats_empty = zmod::copy_rigid_materials(raw_model, *reg_empty.resource);
            require(!raw_model.render_geometry && raw_model.render_materials.empty(),
                    "Raw helpers mutated empty model caches");

            const std::size_t expected_logical_bytes =
                sizeof(cc::geometry::Resource) +
                reg_empty.resource->vertices.size() * sizeof(cc::geometry::Vertex) +
                reg_empty.resource->indices.size() * sizeof(std::uint32_t) +
                reg_empty.resource->polygon_spans.size() * sizeof(cc::geometry::PolygonSpan) +
                poly_count * (sizeof(cc::geometry::Range) + sizeof(cc::geometry::Material) +
                              sizeof(const zmod::Material *));
            require(preflight_bytes == expected_logical_bytes,
                    "Preflight logical retained byte count did not match registered resource");

            float poison_pos[]{9, 9, 9, 8, 8, 8, 7, 7, 7};
            uint32_t poison_idx[]{0, 1, 2};
            const auto poison_res = cc::geometry::register_resource(
                poison_pos, 3, nullptr, 0, {{3, poison_idx, nullptr, nullptr, false, false, 0}});
            const std::vector<const zmod::Material *> poison_vec{&poison_mat};
            raw_model.render_geometry = poison_res;
            raw_model.render_materials = poison_vec;

            require(zmod::rigid_source_supported(raw_model, ok_elig),
                    "Raw eligibility rejected model with poisoned caches");
            const auto reg = zmod::register_rigid_source(raw_model);
            const auto mats = zmod::copy_rigid_materials(raw_model, *reg.resource);
            require(raw_model.render_geometry == poison_res &&
                        raw_model.render_materials == poison_vec,
                    "Raw helpers modified poisoned model caches");
            require(reg.resource != poison_res && reg.resource->ranges.size() == poly_count &&
                        reg.original_materials.size() == poly_count && mats.size() == poly_count,
                    "Raw registration/material copy cardinality mismatch");
            std::size_t v_offset = 0;
            for (unsigned i = 0; i < poly_count; ++i) {
                const auto &range = reg.resource->ranges[i];
                const bool is_strip = (i % 2 == 1);
                const bool is_two_sided = (i % 3 == 0) || is_strip;
                const unsigned ccount = is_strip ? 4u : 3u;
                require(range.polygon == i && range.material_slot == i &&
                            range.two_sided == is_two_sided &&
                            range.count == (ccount - 2u) * 3u &&
                            reg.original_materials[i] == polys[i].material,
                        "Raw range ordinal/slot/two-sided/material pointer mismatch");
                const auto &m = mats[i];
                if (i < first_a) {
                    require(m.color == 0xffff0080u && m.texture == 11 && m.address_u == 1 &&
                                m.address_v == 3,
                            "Material A color/handle/addressing mismatch");
                } else {
                    require(m.color == 0xff10f020u && m.texture == 22 && m.address_u == 3 &&
                                m.address_v == 1,
                            "Material B color/handle/addressing mismatch");
                }
                for (unsigned c = 0; c < ccount; ++c) {
                    const unsigned src_c = ccount - 1u - c;
                    const auto &v = reg.resource->vertices[v_offset + c];
                    require(v.x == pos[src_c * 3] && v.y == pos[src_c * 3 + 1] &&
                                v.z == pos[src_c * 3 + 2] && v.nx == nrm[src_c * 3] &&
                                v.ny == nrm[src_c * 3 + 1] && v.nz == nrm[src_c * 3 + 2] &&
                                v.u == uv_coords[src_c * 2] && v.v == uv_coords[src_c * 2 + 1],
                            "Raw vertex position/normal/UV reversal mismatch");
                }
                v_offset += ccount;
            }

            polys.back().priority = 1;
            require(!zmod::rigid_source_supported(raw_model, ok_elig) &&
                        raw_model.render_geometry == poison_res &&
                        raw_model.render_materials == poison_vec,
                    "Late unsupported polygon in raw check altered poisoned model caches");
            zcls::Node raw_node{};
            raw_node.model = &raw_model;
            zmth::matrix_stack().top = 1;
            zmth::matrix_stack().slot[1] = &camera;
            zvid::set_render3d(&renderer);
            renderer.accept = true;
            require(!zmod::submit_geometry(raw_node) && !raw_model.render_geometry &&
                        raw_model.render_materials.empty(),
                    "Baseline submit_geometry did not invalidate mismatched cache before late unsupported polygon");
            zvid::set_render3d(nullptr);
            zmth::matrix_stack().top = 0;
            polys.back().priority = 0;

            raw_model.render_geometry = poison_res;
            raw_model.render_materials = poison_vec;
            std::fesetround(FE_DOWNWARD);
            std::feclearexcept(FE_ALL_EXCEPT);
            std::feraiseexcept(FE_INEXACT);
            const auto saved_round = std::fegetround();
            const auto saved_except = std::fetestexcept(FE_ALL_EXCEPT);

            auto expect_preflight_throw = [&](auto mutator, auto restorer) {
                mutator();
                bool threw = false;
                try {
                    (void)zmod::register_rigid_source(raw_model);
                } catch (const std::runtime_error &) {
                    threw = true;
                }
                restorer();
                require(threw && raw_model.render_geometry == poison_res &&
                            raw_model.render_materials == poison_vec &&
                            std::fegetround() == saved_round &&
                            std::fetestexcept(FE_ALL_EXCEPT) == saved_except,
                        "Preflight rejection failed to throw or mutated caches/FP state");
            };
            const uint32_t bad_vcount = 1'000'001u;
            expect_preflight_throw(
                [&] { std::memcpy(raw_model.header + 0x14, &bad_vcount, 4); },
                [&] { std::memcpy(raw_model.header + 0x14, &vcount, 4); });
            expect_preflight_throw([&] { idx[0] = 99u; }, [&] { idx[0] = 0u; });
            expect_preflight_throw([&] { nidx[0] = 99u; }, [&] { nidx[0] = 0u; });
            expect_preflight_throw(
                [&] { pos[0] = std::numeric_limits<float>::infinity(); },
                [&] { pos[0] = -1.f; });
            expect_preflight_throw(
                [&] { uv_coords[0] = std::numeric_limits<float>::quiet_NaN(); },
                [&] { uv_coords[0] = 0.f; });
            mat_a.r = std::numeric_limits<float>::quiet_NaN();
            require(zmod::rigid_source_supported(raw_model, ok_elig) &&
                        zmod::preflight_rigid_source_bytes(raw_model) > 0,
                    "Geometry admission inspected RGB values before material packing");
            const auto invalid_rgb_geometry = zmod::register_rigid_source(raw_model);
            bool packing_rejected = false;
            try {
                (void)zmod::copy_rigid_materials(raw_model, *invalid_rgb_geometry.resource);
            } catch (const std::runtime_error &error) {
                packing_rejected = std::string_view(error.what()) == "Nonfinite geometry material";
            }
            mat_a.r = 300.f;
            require(packing_rejected && raw_model.render_geometry == poison_res &&
                        raw_model.render_materials == poison_vec &&
                        std::fegetround() == saved_round &&
                        std::fetestexcept(FE_ALL_EXCEPT) == saved_except,
                    "Deferred RGB packing rejection changed caches or FP state");
        };
        check_raw_ordinals(3u);
        check_raw_ordinals(14u);
        std::fesetround(FE_TONEAREST);
        std::feclearexcept(FE_ALL_EXCEPT);
        zvid::set_render3d(nullptr);
        std::cout << "Raw rigid source extraction, cache isolation and preflight checks pass\n";
    }
    // Temporal-only cycling-material rejection: material.cycle (even without
    // flags & 4) keeps rigid_source_supported() true for default GPU rendering,
    // while conservatively rejecting both static_scenery and P3a temporal.valid.
    {
        FarState guard;
        struct HistoryEnableGuard {
            bool prev = zcls::interp::camera_history_enabled();
            ~HistoryEnableGuard() { zcls::interp::set_camera_history_enabled(prev); }
        } history_guard;
        float pos[]{-1.f, -1.f, 3.f, 1.f, -1.f, 3.f, 0.f, 1.f, 3.f};
        uint32_t idx[]{0, 1, 2};
        zmod::Cycle cycle{};
        zmod::Material mat{};
        mat.alpha = 255;
        mat.flags = 0;
        mat.r = 255.f;
        zmod::Polygon poly{};
        poly.flags = 3u;
        poly.vertex_indices = idx;
        poly.material = &mat;
        zmod::Model cyc_model{};
        cyc_model.vertices = pos;
        cyc_model.polygons = &poly;
        const uint32_t one = 1u, three = 3u;
        std::memcpy(cyc_model.header + 0x10, &one, 4);
        std::memcpy(cyc_model.header + 0x14, &three, 4);

        zcls::Node cyc_node{};
        cyc_node.model = &cyc_model;
        cyc_node.fixture_life = 77u;
        cyc_node.temporal_static_scenery = true;
        zmth::Mat34 world_m{};
        zmth::Mat34 cam_m{};
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[0] = &world_m;
        zmth::matrix_stack().slot[1] = &cam_m;
        zmod::draw_state().overlay = 0;
        zmod::draw_state().second_pass = 0;
        zmod::draw_state().opacity = 1.f;
        zvid::set_native_sky(false);

        // Temporal OFF: default context stays false and does not touch polygons.
        zcls::interp::set_camera_history_enabled(false);
        zmod::draw_state().static_world_walk = false;
        mat.cycle = &cycle;
        require(zmod::rigid_source_supported(cyc_model, {false, false, 1.f}),
                "Cycling material without flags&4 broke default rigid_source_supported");
        const auto off_ctx = zmod::current_model_context(cyc_node);
        require(!off_ctx.static_scenery && !off_ctx.temporal.valid,
                "Temporal-off context unexpectedly enabled static_scenery or temporal.valid");

        // Temporal ON: clean material is admitted for both static and moving.
        zcls::interp::set_camera_history_enabled(true);
        zmod::draw_state().static_world_walk = true;
        mat.cycle = nullptr;
        const auto clean_ctx = zmod::current_model_context(cyc_node);
        require(clean_ctx.static_scenery,
                "Clean rigid model was rejected from static_scenery");
#ifndef MW3_PACKAGE_BUILD
        require(clean_ctx.temporal.valid,
                "Clean rigid model was rejected from P3a moving temporal eligibility");
#endif
        // Live cycle pointer without flags&4: GPU source still supported, but
        // temporal static and moving eligibility both reject conservatively.
        mat.cycle = &cycle;
        require(zmod::rigid_source_supported(cyc_model, {false, false, 1.f}),
                "Cycling material check altered rigid_source_supported");
        const auto cyc_ctx = zmod::current_model_context(cyc_node);
        require(!cyc_ctx.static_scenery && !cyc_ctx.temporal.valid,
                "Cycling material (material.cycle != nullptr) was admitted for temporal motion");

        // flags&4 alone also rejected in temporal context.
        mat.cycle = nullptr;
        mat.flags = 4u;
        const auto flag_ctx = zmod::current_model_context(cyc_node);
        require(!flag_ctx.static_scenery && !flag_ctx.temporal.valid,
                "Cycling material (flags & 4) was admitted for temporal motion");
        std::cout << "Temporal cycling-material rejection check passed\n";
    }
    // P3a appearance vs structural motion-source revision continuity check.
    {
        FarState guard;
        struct HistoryEnableGuard {
            bool prev = zcls::interp::camera_history_enabled();
            ~HistoryEnableGuard() { zcls::interp::set_camera_history_enabled(prev); }
        } history_guard;
        zcls::Object3d obj_data{};
        zcls::Node node{};
        node.put<int32_t>(0x34, 5);
        node.data = &obj_data;
        struct NodeRetireGuard {
            zcls::Node *node{};
            ~NodeRetireGuard() {
                if (node)
                    zcls::fixture_source_retire(node);
            }
        } retire_guard{&node};
        zcls::fixture_source_begin(&node);
        const std::uint64_t life1 = node.fixture_life;
        require(life1 != 0, "P3a appearance check failed to register fixture_life");

        // Temporal OFF: motion-source revision query must return nullopt without allocation.
        zcls::interp::set_camera_history_enabled(false);
        require(!zcls::fixture_motion_source_revision(life1).has_value(),
                "fixture_motion_source_revision returned a value while camera history was off");

#ifndef MW3_PACKAGE_BUILD
        zcls::interp::set_camera_history_enabled(true);
        const auto p0 = zcls::fixture_source_proof(life1);
        const auto m0 = zcls::fixture_motion_source_revision(life1);
        require(p0.has_value() && m0.has_value() && *m0 == p0->source_revision,
                "fixture_motion_source_revision did not seed from proof.source_revision");

        float pos[]{-1.f, -1.f, 3.f, 1.f, -1.f, 3.f, 0.f, 1.f, 3.f};
        uint32_t idx[]{0, 1, 2};
        zmod::Material mat{};
        mat.alpha = 255;
        mat.flags = 0;
        mat.r = 255.f;
        zmod::Polygon poly{};
        poly.flags = 3u;
        poly.vertex_indices = idx;
        poly.material = &mat;
        zmod::Model model{};
        model.vertices = pos;
        model.polygons = &poly;
        const uint32_t one = 1u, three = 3u;
        std::memcpy(model.header + 0x10, &one, 4);
        std::memcpy(model.header + 0x14, &three, 4);
        node.model = &model;

        zmth::Mat34 world_m{};
        zmth::Mat34 cam_m{};
        zmth::matrix_stack().top = 1;
        zmth::matrix_stack().slot[0] = &world_m;
        zmth::matrix_stack().slot[1] = &cam_m;
        zmod::draw_state().overlay = 0;
        zmod::draw_state().second_pass = 0;
        zmod::draw_state().opacity = 1.f;
        zvid::set_native_sky(false);

        const auto ctx0 = zmod::current_model_context(node);
        require(ctx0.temporal.valid && ctx0.temporal.source_revision == *m0,
                "current_model_context did not use initial motion_source_revision");

        // Actual 3 HUD MFD tint calls: original proof advances +3, motion revision stays stable.
        const float tint_rgb[3]{0.2f, 0.8f, 0.3f};
        require(zcls::object3d_set_blend(&node, tint_rgb, 0.5f) == 0 &&
                    zcls::object3d_use_blend(&node, 1) == 0 &&
                    zcls::object3d_use_blend(&node, 0) == 0,
                "HUD tint Object3d blend setters failed");
        const auto p1 = zcls::fixture_source_proof(life1);
        const auto m1 = zcls::fixture_motion_source_revision(life1);
        const auto ctx1 = zmod::current_model_context(node);
        require(p1.has_value() && p1->source_revision == p0->source_revision + 3 &&
                    m1.has_value() && *m1 == *m0 && ctx1.temporal.valid &&
                    ctx1.temporal.source_revision == *m0,
                "HUD tint calls invalidated motion_source_revision or broke proof.source_revision");

        // Idempotent set_camera_history_enabled(true) must preserve the existing
        // motion counter rather than resetting and reseeding from proof.source_revision.
        zcls::interp::set_camera_history_enabled(true);
        const auto m_idem = zcls::fixture_motion_source_revision(life1);
        const auto ctx_idem = zmod::current_model_context(node);
        require(m_idem.has_value() && *m_idem == *m0 && *m_idem != p1->source_revision &&
                    ctx_idem.temporal.valid && ctx_idem.temporal.source_revision == *m0,
                "Idempotent set_camera_history_enabled(true) unexpectedly reseeded motion revision");

        // Opacity setters also advance proof.source_revision without breaking motion continuity.
        require(zcls::object3d_set_opacity(&node, 1.0f) == 0 &&
                    zcls::object3d_use_opacity(&node, 0) == 0,
                "Object3d opacity setters failed");
        const auto p_op = zcls::fixture_source_proof(life1);
        const auto m_op = zcls::fixture_motion_source_revision(life1);
        require(p_op.has_value() && p_op->source_revision == p1->source_revision + 2 &&
                    m_op.has_value() && *m_op == *m0,
                "Opacity setters invalidated motion_source_revision or broke proof.source_revision");

        // Structural fixture_source_changed advances both proof and motion revision.
        zcls::fixture_source_changed(&node);
        const auto p2 = zcls::fixture_source_proof(life1);
        const auto m2 = zcls::fixture_motion_source_revision(life1);
        const auto ctx2 = zmod::current_model_context(node);
        require(p2.has_value() && p2->source_revision == p_op->source_revision + 1 &&
                    m2.has_value() && *m2 == *m0 + 1 && ctx2.temporal.valid &&
                    ctx2.temporal.source_revision == *m2,
                "Structural fixture_source_changed did not advance motion_source_revision");

        // Disable history, perform structural + appearance edits while off, then
        // re-enable: off query must return nullopt and re-enable must reseed to
        // the exact current proof.source_revision (not the prior motion counter).
        zcls::interp::set_camera_history_enabled(false);
        require(!zcls::fixture_motion_source_revision(life1).has_value(),
                "fixture_motion_source_revision returned a value after disabling history");
        zcls::fixture_source_changed(&node);
        require(zcls::object3d_set_blend(&node, tint_rgb, 0.25f) == 0 &&
                    zcls::object3d_use_blend(&node, 1) == 0 &&
                    zcls::object3d_use_blend(&node, 0) == 0,
                "Appearance setters failed while camera history was disabled");
        const auto p_off = zcls::fixture_source_proof(life1);
        require(p_off.has_value() && p_off->source_revision == p2->source_revision + 4 &&
                    !zcls::fixture_motion_source_revision(life1).has_value(),
                "Off-path edits did not advance proof.source_revision or returned motion revision");

        zcls::interp::set_camera_history_enabled(true);
        const auto m_reseeded = zcls::fixture_motion_source_revision(life1);
        const auto ctx_reseeded = zmod::current_model_context(node);
        require(m_reseeded.has_value() && *m_reseeded == p_off->source_revision &&
                    *m_reseeded != *m2 && *m_reseeded != *m2 + 1 && ctx_reseeded.temporal.valid &&
                    ctx_reseeded.temporal.source_revision == p_off->source_revision,
                "Re-enabling camera history did not reseed motion revision from current proof");

        // Retire and re-register at the exact same Node address: new life cannot reuse old value.
        zcls::fixture_source_retire(&node);
        require(!zcls::fixture_motion_source_revision(life1).has_value(),
                "Retired life still returned a motion_source_revision");
        zcls::fixture_source_begin(&node);
        const std::uint64_t life2 = node.fixture_life;
        const auto p_new = zcls::fixture_source_proof(life2);
        const auto m_new = zcls::fixture_motion_source_revision(life2);
        const auto ctx_new = zmod::current_model_context(node);
        require(life2 != 0 && life2 != life1 && p_new.has_value() && p_new->source_revision == 1 &&
                    m_new.has_value() && *m_new == 1 && *m_new != *m_reseeded &&
                    ctx_new.temporal.valid && ctx_new.temporal.node_life == life2 &&
                    ctx_new.temporal.source_revision == 1,
                "Same-address re-registered node reused stale motion_source_revision");
#endif
        std::cout << "Temporal appearance vs motion-source revision check passed\n";
    }
    // #598: GPU screen-2D handoff checks for screen-2d-hud-panel (transparent queue
    // and opaque flat_quad), tint-quad, interleaved transparent order, partial
    // fallback, strict failure, first-3D-family strict rejection, and sharp canvas count.
    {
        using Reason = cc::geometry::CpuReason;
        using Kind = cc::geometry::Screen2DKind;
        const auto run_hud_panel_and_tint = [&](cc::geometry::Mode mode, bool gpu_2d,
                                                bool fallback, bool strict_fail) {
            FarState guard;
            Renderer recorder;
            recorder.mode = mode;
            recorder.gpu_screen_2d = gpu_2d;
            recorder.screen_2d_fallback = fallback;
            recorder.screen_2d_strict_fail = strict_fail;
            zvid::set_render3d(&recorder);
            zvid::reset_producer_transport();
            zvid::reset_tint_quad();
            zvid::set_tint_depth(0.99f);
            zvid::device_state().primitive = 6;

            // Queue one translucent HUD panel quad (sz=0.5), one textured transparent
            // quad (sz=0.25, farther), and a second HUD panel quad (sz=0.75, nearer).
            zvid::TLVertex *tl = zvid::draw_buffers().tl;
            auto set_panel_verts = [&](float x0, float y0, float x1, float y1, float z) {
                tl[0].sx = x0; tl[0].sy = y0; tl[0].sz = z;
                tl[1].sx = x1; tl[1].sy = y0; tl[1].sz = z;
                tl[2].sx = x1; tl[2].sy = y1; tl[2].sz = z;
                tl[3].sx = x0; tl[3].sy = y1; tl[3].sz = z;
            };
            {
                const zvid::CpuDrawDiagnosticScope scope({Reason::screen_2d_hud_panel});
                set_panel_verts(10.f, 20.f, 110.f, 80.f, 0.5f);
                zvid::draw_flat(0x07e0u, 128, 4, 0, 0);
            }
            zvid::D3DTexture tex{};
            if (mode != cc::geometry::Mode::gpu) {
                tex.handle = 7;
                tex.type = 4;
                set_panel_verts(0.f, 0.f, 50.f, 50.f, 0.25f);
                zvid::draw_textured_white(4, &tex, 0, 0.5f, 0);
            }
            {
                const zvid::CpuDrawDiagnosticScope scope({Reason::screen_2d_hud_panel});
                set_panel_verts(20.f, 30.f, 120.f, 90.f, 0.75f);
                zvid::draw_flat(0xf800u, 192, 4, 0, 0);
            }
            const auto queued_before_flush = zvid::transparent_queue().count;
            zvid::flush_transparent();
            require(zvid::transparent_queue().count == 0 && queued_before_flush >= 2,
                    "Transparent queue guest state was not preserved across GPU 2D flush");

            // Tint quad: preserves guest pending/state writes and routes to GPU 2D rect.
            const int32_t tint_rect[4]{0, 0, 640, 480};
            zvid::set_tint_quad(0x001fu, tint_rect, 0.5);
            zvid::draw_tint_quad();
            require(zvid::device_state().alpha_blend == 0 && zvid::device_state().z_write == 1,
                    "draw_tint_quad did not restore guest DeviceState");
            return recorder;
        };

        // Legacy and cpu-reference stay on CPU TL path.
        for (const auto mode : {cc::geometry::Mode::legacy, cc::geometry::Mode::cpu_reference}) {
            const auto rec = run_hud_panel_and_tint(mode, true, false, false);
            require(rec.screen_2d_batches.empty() && rec.legacy_draws == 4,
                    "Legacy or cpu-reference routed HUD panel or tint quad to GPU 2D");
            if (mode == cc::geometry::Mode::cpu_reference) {
                const auto snap = rec.census.snapshot();
                require(snap.reasons[cc::geometry::cpu_reason_index(Reason::screen_2d_hud_panel)].draws == 2 &&
                            snap.reasons[cc::geometry::cpu_reason_index(Reason::tint_quad)].draws == 1,
                        "cpu-reference lost screen-2d-hud-panel or tint-quad CPU census counts");
            }
        }

        // Partial mode routes HUD panels + tint quad to GPU 2D while preserving
        // exact transparent depth sort order against the interleaved textured quad.
        {
            const auto rec = run_hud_panel_and_tint(cc::geometry::Mode::partial, true, false, false);
            const std::vector<char> expected_order{'d', 'g', 'g', 'g'};
            require(rec.draw_order == expected_order,
                    "Partial mode broke depth-sorted order between textured transparent poly and GPU 2D panels");
            require(rec.screen_2d_batches.size() == 3 && rec.legacy_draws == 1,
                    "Partial mode did not offload HUD panels and tint quad to GPU 2D");
            require(rec.screen_2d_batches[0].family == Reason::screen_2d_hud_panel &&
                        cc::geometry::screen_2d_kind(rec.screen_2d_batches[0].records[0]) == Kind::quad &&
                        rec.screen_2d_batches[0].records[0].data2[0] == 0.5f &&
                        rec.screen_2d_batches[1].family == Reason::screen_2d_hud_panel &&
                        rec.screen_2d_batches[1].records[0].data2[0] == 0.75f &&
                        rec.screen_2d_batches[2].family == Reason::tint_quad &&
                        cc::geometry::screen_2d_kind(rec.screen_2d_batches[2].records[0]) == Kind::rect &&
                        rec.screen_2d_batches[2].records[0].data0[2] == 640.f &&
                        rec.screen_2d_batches[2].records[0].data0[3] == 480.f &&
                        rec.screen_2d_batches[2].records[0].data1[0] == 0.99f &&
                        rec.screen_2d_batches[2].records[0].specular == 0xff000000u,
                    "GPU 2D HUD panel or tint quad record payload mismatch");
            const auto snap = rec.census.snapshot();
            require(snap.reasons[cc::geometry::cpu_reason_index(Reason::screen_2d_hud_panel)].draws == 0 &&
                        snap.reasons[cc::geometry::cpu_reason_index(Reason::tint_quad)].draws == 0,
                    "Successful GPU 2D submissions were wrongly counted in CPU census");
        }

        // Strict gpu mode admits HUD panels and tint quad with zero CPU census,
        // counts textured state.sharp canvas draws separately, and still rejects
        // the first 3D CPU draw family visibly.
        {
            const auto rec = run_hud_panel_and_tint(cc::geometry::Mode::gpu, true, false, false);
            require(rec.screen_2d_batches.size() == 3 && rec.legacy_draws == 0 &&
                        rec.census.snapshot().total_draws == 0,
                    "Strict gpu mode did not admit GPU 2D HUD panels and tint quad cleanly");
        }
        {
            Renderer strict_rec;
            strict_rec.mode = cc::geometry::Mode::gpu;
            strict_rec.gpu_screen_2d = true;
            platform::TLVertex quad[4]{};
            platform::DrawState sharp_state{};
            sharp_state.sharp = true;
            sharp_state.texture = 3;
            strict_rec.draw(platform::Primitive::kFan, quad, 4, sharp_state);
            require(strict_rec.sharp_cpu_canvas_draws == 1 &&
                        strict_rec.census.snapshot().total_draws == 0,
                    "Textured sharp CPU canvas draw was not counted separately from CPU census");
            platform::DrawState world_3d{};
            world_3d.sharp = false;
            world_3d.cpu_diagnostic = {Reason::particle_sprite};
            bool rejected_3d = false;
            try {
                strict_rec.draw(platform::Primitive::kFan, quad, 4, world_3d);
            } catch (const std::runtime_error &err) {
                rejected_3d = std::string_view(err.what()).find("particle-sprite") !=
                              std::string_view::npos;
            }
            require(rejected_3d, "Strict gpu mode failed to reject first 3D CPU family");
        }

        // Partial fallback counts HUD panels and tint quad in CPU census; strict gpu
        // throws visibly on unavailable pipeline.
        {
            const auto rec = run_hud_panel_and_tint(cc::geometry::Mode::partial, true, true, false);
            const auto snap = rec.census.snapshot();
            require(rec.screen_2d_batches.empty() &&
                        snap.reasons[cc::geometry::cpu_reason_index(Reason::screen_2d_hud_panel)].draws == 2 &&
                        snap.reasons[cc::geometry::cpu_reason_index(Reason::tint_quad)].draws == 1,
                    "Partial GPU 2D fallback did not count HUD panels and tint quad in CPU census");
        }
        {
            bool strict_threw = false;
            try {
                (void)run_hud_panel_and_tint(cc::geometry::Mode::gpu, true, false, true);
            } catch (const std::runtime_error &err) {
                strict_threw = std::string_view(err.what()).find("screen-2d-hud-panel") !=
                               std::string_view::npos;
            }
            require(strict_threw, "Strict gpu mode did not fail visibly on unavailable GPU 2D pipeline");
        }
        std::cout << "Screen-2D GPU handoff check passed\n";
    }
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
