#include "gamez/zmodel/gmod_detail.h"

#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"
#include "gamez/zclass/cls_node.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "platform/render3d.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace zmod {

// The carved walls of one terrain model, ready for the GPU path, and the
// source model they were built from.
struct DetailDraw {
    // Per source polygon: 1 when its triangles are drawn here instead of by
    // the game's own model draw.
    std::vector<uint8_t> carved;

    // The carved triangles as a model of their own, grouped by material so the
    // GPU draws a few ranges per model. Its polygons point into the arrays
    // below; positions and normals are the refined mesh's.
    Model walls;
    std::vector<Polygon> polygons;
    std::vector<float> vertices, normals, uvs, colors;
    std::vector<uint32_t> vertex_indices, normal_indices, scratch;
    std::shared_ptr<const cc::geometry::Resource> resource;

    // The source model as it was when the walls were built.
    const Polygon *source_polygons = nullptr;
    const float *source_vertices = nullptr;
    uint32_t source_polygon_count = 0, source_vertex_count = 0;
    std::vector<float> source_positions;

    bool source_unchanged(const Model &source) const {
        return source.polygons == source_polygons && source.vertices == source_vertices &&
               source.count(0x10) == source_polygon_count &&
               source.count(0x14) == source_vertex_count &&
               std::memcmp(source.vertices, source_positions.data(),
                           source_positions.size() * sizeof(float)) == 0;
    }
};

namespace {

void put_count(Model &model, int offset, uint32_t value) {
    std::memcpy(model.header + offset, &value, sizeof value);
}

// The polygon flag bits a refined triangle takes from its source polygon:
// everything except the corner count (bits 0-7) and the strip bit (0x400),
// since each refined triangle is a standalone triangle. 0x100 is two-sided.
constexpr uint32_t kCornerCountBits = 0xff;
constexpr uint32_t kTwoSidedFlag = 0x100;
constexpr uint32_t kStripFlag = 0x400;
constexpr uint32_t kVertexNormalsFlag = 0x200;
// GPU geometry registration takes at most this many positions.
constexpr uint32_t kMaxDetailVertices = 1'000'000;

std::shared_ptr<DetailDraw> build_detail_draw(const Model &source,
                                              const cc::geometry::DetailMesh &mesh) {
    // Only ordinary models (type 0) with no lights or morphs, the family the
    // GPU geometry path takes.
    const uint32_t source_polygon_count = source.count(0x10);
    if (source.count(0) != 0 || source.count(0x1c) || source.count(0x20) || !source.polygons ||
        !source.vertices || mesh.polygons.size() != source_polygon_count ||
        mesh.carved.size() != source_polygon_count || mesh.position_count() > kMaxDetailVertices ||
        mesh.normal_count() > kMaxDetailVertices)
        return {};

    // The carved triangles, as (material, two-sided, source polygon, first
    // corner), sorted so each material's triangles are contiguous.
    struct WallTriangle {
        const Material *material;
        bool two_sided;
        uint32_t polygon;
        std::size_t first_corner;
    };
    std::vector<WallTriangle> triangles;
    for (uint32_t polygon = 0; polygon < source_polygon_count; ++polygon) {
        if (!mesh.carved[polygon]) continue;
        const Polygon &original = source.polygons[polygon];
        for (std::size_t first = 0; first + 2 < mesh.polygons[polygon].size(); first += 3)
            triangles.push_back(
                {original.material, (original.flags & kTwoSidedFlag) != 0, polygon, first});
    }
    if (triangles.empty()) return {};
    std::stable_sort(triangles.begin(), triangles.end(), [](const auto &a, const auto &b) {
        return std::make_pair(a.material, a.two_sided) < std::make_pair(b.material, b.two_sided);
    });

    auto draw = std::make_shared<DetailDraw>();
    draw->carved = mesh.carved;
    const std::size_t corner_total = triangles.size() * 3;
    // Every array is sized before any pointer into it is taken.
    draw->polygons.resize(triangles.size());
    draw->vertex_indices.resize(corner_total);
    draw->normal_indices.resize(corner_total);
    draw->uvs.resize(corner_total * 2);
    draw->colors.resize(corner_total * 3);
    draw->scratch.resize(corner_total);
    draw->vertices = mesh.positions;
    draw->normals = mesh.normals;

    std::vector<cc::geometry::Polygon> geometry_polygons;
    geometry_polygons.reserve(triangles.size());
    uint32_t slot = 0;
    for (std::size_t index = 0; index < triangles.size(); ++index) {
        const WallTriangle &triangle = triangles[index];
        if (index > 0 && (triangle.material != triangles[index - 1].material ||
                          triangle.two_sided != triangles[index - 1].two_sided))
            ++slot;
        const Polygon &original = source.polygons[triangle.polygon];
        const std::size_t corner_at = index * 3;
        Polygon &refined = draw->polygons[index];
        refined.flags =
            (original.flags & ~(kCornerCountBits | kStripFlag)) | 3u | kVertexNormalsFlag;
        refined.priority = original.priority;
        refined.material = original.material;
        refined.zone_set = original.zone_set;
        refined.material_index = original.material_index;
        refined.vertex_indices = &draw->vertex_indices[corner_at];
        refined.normal_indices = &draw->normal_indices[corner_at];
        // Untextured polygons have no UVs in the original either.
        refined.uvs = original.uvs ? &draw->uvs[corner_at * 2] : nullptr;
        refined.colors = &draw->colors[corner_at * 3];
        refined.scratch = &draw->scratch[corner_at];
        const auto &corners = mesh.polygons[triangle.polygon];
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &corner = corners[triangle.first_corner + k];
            draw->vertex_indices[corner_at + k] = corner.position;
            draw->normal_indices[corner_at + k] = corner.normal;
            draw->uvs[(corner_at + k) * 2] = corner.u;
            draw->uvs[(corner_at + k) * 2 + 1] = corner.v;
            std::memcpy(&draw->colors[(corner_at + k) * 3], corner.color, sizeof corner.color);
        }
        const bool textured = refined.material && (refined.material->flags & 1);
        geometry_polygons.push_back({3, refined.vertex_indices, refined.normal_indices,
                                     textured ? refined.uvs : nullptr, false,
                                     triangle.two_sided, slot});
    }

    Model &walls = draw->walls;
    std::memcpy(walls.header, source.header, sizeof walls.header);
    put_count(walls, 0x10, uint32_t(draw->polygons.size()));
    put_count(walls, 0x14, mesh.position_count());
    put_count(walls, 0x18, mesh.normal_count());
    walls.link = 0;
    walls.polygons = draw->polygons.data();
    walls.vertices = draw->vertices.data();
    walls.normals = draw->normals.data();
    draw->resource = cc::geometry::register_resource(draw->vertices.data(), mesh.position_count(),
                                                     draw->normals.data(), mesh.normal_count(),
                                                     geometry_polygons);

    draw->source_polygons = source.polygons;
    draw->source_vertices = source.vertices;
    draw->source_polygon_count = source_polygon_count;
    draw->source_vertex_count = source.count(0x14);
    draw->source_positions.assign(source.vertices, source.vertices + 3 * source.count(0x14));
    return draw;
}

} // namespace

namespace {

// A wall build takes a few milliseconds per model (C3's largest, about 80,000
// triangles, the most). When a world's sidecar finishes loading every terrain
// model in view becomes ready at once, so builds are spread out: a build
// starts only while the builds of the current kBuildWindow of wall time have
// taken less than kBuildBudget, the rest drawn as authored until a later
// frame. One build always runs to its end, so a window can overrun by one
// build; the tool keeps models small enough (at most 65,535 positions) for
// that to stay a few milliseconds. Game thread only, like the model draw.
using BuildClock = std::chrono::steady_clock;
constexpr auto kBuildWindow = std::chrono::milliseconds(16);
constexpr auto kBuildBudget = std::chrono::milliseconds(4);
BuildClock::time_point build_window_start;
BuildClock::duration build_time_used{};

bool build_time_available(BuildClock::time_point now) {
    if (now - build_window_start >= kBuildWindow) {
        build_window_start = now;
        build_time_used = {};
    }
    return build_time_used < kBuildBudget;
}

std::shared_ptr<const cc::geometry::DetailSlot> look_up(const platform::Render3D &renderer,
                                                        zcls::Node &node, const Model &source) {
    return renderer.detailed_model_slot(node.name(), source.vertices, source.count(0x14),
                                        source.count(0x10), reinterpret_cast<std::uintptr_t>(&node));
}

} // namespace

const std::vector<uint8_t> *draw_detail_walls_on_gpu(zcls::Node &node) {
    Model &source = *node.model;
    // Looked up once per model, by the first node drawing it. C1 terrain
    // models each belong to one node; a model shared by several nodes would
    // take the first one's name.
    const auto *renderer = zvid::render3d();
    if (!source.detail_looked_up) {
        // Without a renderer nothing is looked up yet (it is tried again on
        // the next draw), and no slot from an earlier model may stay.
        if (renderer) {
            source.detail_looked_up = true;
            source.detail_slot = look_up(*renderer, node, source);
        } else {
            source.detail_slot.reset();
        }
    }
    if (source.detail_draw && !source.detail_draw->source_unchanged(source)) {
        source.detail_draw.reset();
        // Look the changed model up again (#1011): the sidecar then marks its
        // mesh unmatched, so the carved shape stops casting sun shadows over
        // the crater. A model whose arrays only moved still matches and is
        // built again.
        source.detail_slot = renderer ? look_up(*renderer, node, source) : nullptr;
    }
    // The sidecar loads on its own thread (#1011): until the mesh is there,
    // and while builds wait their turn, the whole original model draws. The
    // slot's mesh is checked on every draw, so the walls are built on the
    // first draw with build time to spare after the load finishes.
    if (!source.detail_draw && source.detail_slot) {
        const auto now = BuildClock::now();
        if (build_time_available(now) && source.detail_slot->mesh() && renderer) {
            // Matched against the model as it was when first drawn; a crater
            // may have cut it while the mesh loaded or waited its turn, so it
            // is matched again before the walls are built from it.
            source.detail_slot = look_up(*renderer, node, source);
            const auto mesh = source.detail_slot ? source.detail_slot->mesh() : nullptr;
            if (mesh) {
                source.detail_draw = build_detail_draw(source, *mesh);
                // A mesh the GPU path cannot take is not tried every frame.
                if (!source.detail_draw)
                    source.detail_slot.reset();
            }
            build_time_used += BuildClock::now() - now;
        }
    }
    DetailDraw *draw = source.detail_draw.get();
    if (!draw || !submit_detail_walls(node, draw->walls, draw->resource)) return nullptr;
    return &draw->carved;
}

} // namespace zmod
