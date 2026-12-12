#include "gamez/zmodel/gmod_detail.h"

#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"
#include "gamez/zclass/cls_node.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "platform/render3d.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace zmod {


// The owned, draw-only copy of one terrain model, and what it was built from.
struct DetailDraw {
    Model model;
    std::vector<Polygon> polygons;
    std::vector<float> vertices, normals, uvs, colors;
    std::vector<uint32_t> vertex_indices, normal_indices, scratch;

    // The source model as it was when the copy was built.
    const Polygon *source_polygons = nullptr;
    const float *source_vertices = nullptr;
    uint32_t source_polygon_count = 0, source_vertex_count = 0;
    std::vector<float> source_positions;

    // The copy split for the GPU path: `walls` holds the triangles of carved
    // source polygons, grouped by material so the GPU draws a few ranges per
    // model; `rest` holds every other triangle, with only the positions and
    // normals it uses, for the CPU draw. Both reuse the copy's per-corner
    // arrays (UVs, colours, scratch).
    Model walls, rest;
    std::vector<Polygon> wall_polygons, rest_polygons;
    std::vector<float> rest_vertices, rest_normals;
    std::vector<uint32_t> rest_vertex_indices, rest_normal_indices;
    std::shared_ptr<const cc::geometry::Resource> wall_resource;
    bool has_walls = false;
    // Which form the last draw took: the static-light stamp must be cleared
    // when it changes (see drawn_model).
    bool walls_were_on_gpu = false;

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
// since each refined triangle is a standalone triangle.
constexpr uint32_t kCornerCountBits = 0xff;
constexpr uint32_t kStripFlag = 0x400;
constexpr uint32_t kVertexNormalsFlag = 0x200;

// Splits a refined copy into the GPU wall part and the CPU rest. A source
// polygon counts as carved when it became more triangles than the game draws
// for it; its whole set of triangles then goes to the wall part. Leaves
// has_walls false (draw the original) when nothing is carved or the rest does
// not fit the model draw's buffers (kModelVerts, as in the original game).
void split_walls(DetailDraw &draw, const Model &source, const cc::geometry::DetailMesh &mesh) {
    std::vector<std::pair<std::pair<const Material *, bool>, std::size_t>> wall_triangles;
    std::vector<std::size_t> rest_triangles;
    std::size_t triangle = 0;
    for (uint32_t polygon_index = 0; polygon_index < source.count(0x10); ++polygon_index) {
        const Polygon &original = source.polygons[polygon_index];
        const std::size_t refined_count = mesh.polygons[polygon_index].size() / 3;
        const std::size_t drawn_count = std::max<uint32_t>(original.flags & kCornerCountBits, 3) - 2;
        const bool carved = refined_count > drawn_count;
        for (std::size_t k = 0; k < refined_count; ++k, ++triangle) {
            if (carved) {
                const Polygon &refined = draw.polygons[triangle];
                wall_triangles.push_back({{refined.material, bool(refined.flags & 0x100)}, triangle});
            } else {
                rest_triangles.push_back(triangle);
            }
        }
    }
    if (wall_triangles.empty()) return;
    // Group by material (and two-sidedness, which also splits GPU ranges).
    std::stable_sort(wall_triangles.begin(), wall_triangles.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    draw.wall_polygons.reserve(wall_triangles.size());
    std::vector<cc::geometry::Polygon> geometry_polygons;
    geometry_polygons.reserve(wall_triangles.size());
    uint32_t slot = 0;
    for (std::size_t i = 0; i < wall_triangles.size(); ++i) {
        if (i > 0 && wall_triangles[i].first != wall_triangles[i - 1].first) ++slot;
        const Polygon &refined = draw.polygons[wall_triangles[i].second];
        draw.wall_polygons.push_back(refined);
        const bool textured = refined.material && (refined.material->flags & 1);
        geometry_polygons.push_back({3, refined.vertex_indices, refined.normal_indices,
                                     textured ? refined.uvs : nullptr, false,
                                     bool(refined.flags & 0x100), slot});
    }

    // The CPU rest keeps only the positions and normals its triangles use.
    // It is the original model minus its carved walls, so it fits the
    // original draw buffers; check anyway rather than overrun them.
    draw.rest_polygons.reserve(rest_triangles.size());
    draw.rest_vertex_indices.resize(rest_triangles.size() * 3);
    draw.rest_normal_indices.resize(rest_triangles.size() * 3);
    std::map<uint32_t, uint32_t> vertex_remap, normal_remap;
    for (std::size_t i = 0; i < rest_triangles.size(); ++i) {
        Polygon polygon = draw.polygons[rest_triangles[i]];
        for (int k = 0; k < 3; ++k) {
            const uint32_t vertex = polygon.vertex_indices[k];
            const uint32_t normal = polygon.normal_indices[k];
            auto [vertex_at, new_vertex] = vertex_remap.try_emplace(vertex, uint32_t(vertex_remap.size()));
            if (new_vertex)
                draw.rest_vertices.insert(draw.rest_vertices.end(), &draw.vertices[3 * vertex],
                                          &draw.vertices[3 * vertex] + 3);
            auto [normal_at, new_normal] = normal_remap.try_emplace(normal, uint32_t(normal_remap.size()));
            if (new_normal)
                draw.rest_normals.insert(draw.rest_normals.end(), &draw.normals[3 * normal],
                                         &draw.normals[3 * normal] + 3);
            draw.rest_vertex_indices[3 * i + k] = vertex_at->second;
            draw.rest_normal_indices[3 * i + k] = normal_at->second;
        }
        polygon.vertex_indices = &draw.rest_vertex_indices[3 * i];
        polygon.normal_indices = &draw.rest_normal_indices[3 * i];
        draw.rest_polygons.push_back(polygon);
    }

    if (draw.rest_vertices.size() / 3 > std::size_t(kModelVerts) ||
        draw.rest_normals.size() / 3 > std::size_t(kModelVerts))
        return;

    const auto shape = [&](Model &model, std::vector<Polygon> &polygons, const float *vertices,
                           uint32_t vertex_count, const float *normals, uint32_t normal_count) {
        std::memcpy(model.header, draw.model.header, sizeof model.header);
        put_count(model, 0x10, uint32_t(polygons.size()));
        put_count(model, 0x14, vertex_count);
        put_count(model, 0x18, normal_count);
        model.link = 0;
        model.polygons = polygons.empty() ? nullptr : polygons.data();
        model.vertices = const_cast<float *>(vertices);
        model.normals = const_cast<float *>(normals);
    };
    shape(draw.walls, draw.wall_polygons, draw.vertices.data(), mesh.position_count(),
          draw.normals.data(), mesh.normal_count());
    shape(draw.rest, draw.rest_polygons, draw.rest_vertices.data(),
          uint32_t(draw.rest_vertices.size() / 3), draw.rest_normals.data(),
          uint32_t(draw.rest_normals.size() / 3));
    draw.wall_resource = cc::geometry::register_resource(
        draw.vertices.data(), mesh.position_count(), draw.normals.data(), mesh.normal_count(),
        geometry_polygons);
    draw.has_walls = true;
}

std::shared_ptr<DetailDraw> build_detail_draw(const Model &source,
                                              const cc::geometry::DetailMesh &mesh) {
    // Only ordinary models (type 0) with no lights or morphs: the copy keeps
    // no light or morph arrays. The whole copy is never drawn by the CPU (its
    // carved walls go to the GPU path), so its size is bounded only by the
    // GPU geometry registration limit.
    constexpr uint32_t kMaxDetailVertices = 1'000'000;
    const uint32_t source_polygon_count = source.count(0x10);
    if (source.count(0) != 0 || source.count(0x1c) || source.count(0x20) || !source.polygons ||
        !source.vertices || mesh.polygons.size() != source_polygon_count ||
        mesh.position_count() > kMaxDetailVertices || mesh.normal_count() > kMaxDetailVertices)
        return {};

    auto draw = std::make_shared<DetailDraw>();
    std::size_t corner_total = 0;
    for (const auto &corners : mesh.polygons)
        corner_total += corners.size();
    const std::size_t triangle_total = corner_total / 3;
    // Every array is sized before any pointer into it is taken.
    draw->polygons.resize(triangle_total);
    draw->vertex_indices.resize(corner_total);
    draw->normal_indices.resize(corner_total);
    draw->uvs.resize(corner_total * 2);
    draw->colors.resize(corner_total * 3);
    draw->scratch.resize(corner_total);
    draw->vertices = mesh.positions;
    draw->normals = mesh.normals;

    std::size_t triangle = 0, corner_at = 0;
    for (uint32_t polygon_index = 0; polygon_index < source_polygon_count; ++polygon_index) {
        const Polygon &original = source.polygons[polygon_index];
        const auto &corners = mesh.polygons[polygon_index];
        for (std::size_t first = 0; first < corners.size(); first += 3, ++triangle) {
            Polygon &refined = draw->polygons[triangle];
            refined.flags = (original.flags & ~(kCornerCountBits | kStripFlag)) | 3u |
                            kVertexNormalsFlag;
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
            for (std::size_t k = 0; k < 3; ++k, ++corner_at) {
                const auto &corner = corners[first + k];
                draw->vertex_indices[corner_at] = corner.position;
                draw->normal_indices[corner_at] = corner.normal;
                draw->uvs[corner_at * 2] = corner.u;
                draw->uvs[corner_at * 2 + 1] = corner.v;
                std::memcpy(&draw->colors[corner_at * 3], corner.color, sizeof corner.color);
            }
        }
    }

    Model &model = draw->model;
    std::memcpy(model.header, source.header, sizeof model.header);
    put_count(model, 0x10, uint32_t(triangle_total));
    put_count(model, 0x14, mesh.position_count());
    put_count(model, 0x18, mesh.normal_count());
    model.link = 0;
    model.polygons = draw->polygons.data();
    model.vertices = draw->vertices.data();
    model.normals = draw->normals.data();

    draw->source_polygons = source.polygons;
    draw->source_vertices = source.vertices;
    draw->source_polygon_count = source_polygon_count;
    draw->source_vertex_count = source.count(0x14);
    draw->source_positions.assign(source.vertices, source.vertices + 3 * source.count(0x14));
    split_walls(*draw, source, mesh);
    if (!draw->has_walls) return {};
    return draw;
}

} // namespace

Model &drawn_model(zcls::Node &node) {
    Model &source = *node.model;
    if (!source.detail_looked_up) {
        source.detail_looked_up = true;
        if (const auto *renderer = zvid::render3d())
            if (const auto mesh = renderer->detailed_model_mesh(
                    node.name(), source.vertices, source.count(0x14), source.count(0x10)))
                source.detail_draw = build_detail_draw(source, *mesh);
    }
    if (source.detail_draw && !source.detail_draw->source_unchanged(source))
        source.detail_draw.reset();
    const bool use_detail = source.detail_draw != nullptr;
    if (use_detail != source.detail_was_drawn) {
        // The node's static-light stamp (+0xc0) says its polygons' baked light
        // is current. The baked light lives in the drawn model's polygons, so a
        // switch between copy and original must bake again before reading it.
        node.put<uint32_t>(0xc0, 0);
        source.detail_was_drawn = use_detail;
    }
    return use_detail ? source.detail_draw->model : source;
}

Model *draw_detail_walls_on_gpu(zcls::Node &node) {
    DetailDraw *draw = node.model->detail_draw.get();
    if (!draw || !draw->has_walls) return nullptr;
    const bool on_gpu = submit_detail_walls(node, draw->walls, draw->wall_resource);
    if (on_gpu != draw->walls_were_on_gpu) {
        // The CPU now lights a different set of polygons: bake again.
        node.put<uint32_t>(0xc0, 0);
        draw->walls_were_on_gpu = on_gpu;
    }
    return on_gpu ? &draw->rest : nullptr;
}

} // namespace zmod
