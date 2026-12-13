#include "gamez/zmodel/gmod_detail.h"

#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"
#include "gamez/zclass/cls_node.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "platform/render3d.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

namespace zmod {

// The carved walls (and, with ground tessellation, the ground patches) of one
// terrain model, ready for the GPU path, and the source model they were built
// from.
struct DetailDraw {
    // Per source polygon: 1 when its triangles are drawn here instead of by
    // the game's own model draw.
    std::vector<uint8_t> on_gpu;
    // Ours (#1006): per material slot of `walls`, the height image of its
    // ground patches (TerrainDetail::height_images), or -1 for carved walls.
    // A slot holds one height image, so the GPU tessellates it as one range.
    std::vector<int32_t> slot_heights;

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
                                              const cc::geometry::DetailMesh &mesh,
                                              bool tessellate_ground) {
    // Only ordinary models (type 0) with no lights or morphs, the family the
    // GPU geometry path takes.
    const uint32_t source_polygon_count = source.count(0x10);
    if (source.count(0) != 0 || source.count(0x1c) || source.count(0x20) || !source.polygons ||
        !source.vertices || mesh.polygons.size() != source_polygon_count ||
        mesh.carved.size() != source_polygon_count || mesh.position_count() > kMaxDetailVertices ||
        mesh.normal_count() > kMaxDetailVertices)
        return {};
    // A version 03 sidecar has no ground patches.
    const bool has_ground = mesh.ground.size() == source_polygon_count &&
                            mesh.height_image.size() == source_polygon_count;

    // The triangles drawn here, as (height image, material, two-sided, source
    // polygon, first corner), sorted so each slot's triangles are contiguous:
    // carved walls (height image -1) first, then ground patches by image.
    struct GpuTriangle {
        int32_t height_image;
        const Material *material;
        bool two_sided;
        uint32_t polygon;
        std::size_t first_corner;
        auto slot_key() const { return std::make_tuple(height_image, material, two_sided); }
    };
    std::vector<GpuTriangle> triangles;
    std::vector<uint8_t> on_gpu(source_polygon_count, 0);
    for (uint32_t polygon = 0; polygon < source_polygon_count; ++polygon) {
        const bool ground = tessellate_ground && has_ground && mesh.ground[polygon];
        if (!mesh.carved[polygon] && !ground) continue;
        on_gpu[polygon] = 1;
        const Polygon &original = source.polygons[polygon];
        const int32_t height_image = ground ? mesh.height_image[polygon] : -1;
        for (std::size_t first = 0; first + 2 < mesh.polygons[polygon].size(); first += 3)
            triangles.push_back({height_image, original.material,
                                 (original.flags & kTwoSidedFlag) != 0, polygon, first});
    }
    if (triangles.empty()) return {};
    std::stable_sort(triangles.begin(), triangles.end(), [](const auto &a, const auto &b) {
        return a.slot_key() < b.slot_key();
    });

    auto draw = std::make_shared<DetailDraw>();
    draw->on_gpu = std::move(on_gpu);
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
    draw->slot_heights.push_back(triangles.front().height_image);
    for (std::size_t index = 0; index < triangles.size(); ++index) {
        const GpuTriangle &triangle = triangles[index];
        if (index > 0 && triangle.slot_key() != triangles[index - 1].slot_key()) {
            ++slot;
            draw->slot_heights.push_back(triangle.height_image);
        }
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

const std::vector<uint8_t> *draw_detail_walls_on_gpu(zcls::Node &node) {
    Model &source = *node.model;
    // Looked up once per model, by the first node drawing it. C1 terrain
    // models each belong to one node; a model shared by several nodes would
    // take the first one's name.
    const auto *renderer = zvid::render3d();
    // Looked up again when ground tessellation has turned on since (the
    // renderer's device, which decides it, may be created after the first
    // draws), so visible ground and its tessellated shadow always agree.
    const bool tessellate_ground = renderer && renderer->tessellated_ground();
    if (renderer &&
        (!source.detail_looked_up || source.detail_tessellated != tessellate_ground)) {
        source.detail_looked_up = true;
        source.detail_tessellated = tessellate_ground;
        source.detail_draw.reset();
        if (const auto mesh = renderer->detailed_model_mesh(
                node.name(), source.vertices, source.count(0x14), source.count(0x10)))
            source.detail_draw = build_detail_draw(source, *mesh, tessellate_ground);
    }
    if (source.detail_draw && !source.detail_draw->source_unchanged(source))
        source.detail_draw.reset();
    DetailDraw *draw = source.detail_draw.get();
    if (!draw || !submit_detail_walls(node, draw->walls, draw->resource, draw->slot_heights))
        return nullptr;
    return &draw->on_gpu;
}

} // namespace zmod
