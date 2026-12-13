#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Ours (#1003, prototype): draw-only refined terrain.
//
// The game answers ground height, shots and collision from the same terrain
// models it draws (docs/terrain-ground-query-findings-2026-12-11.md), so finer
// terrain may only change what is drawn. A sidecar written by
// games/mw3/mod-tools/editor/core/terrain_detail.py holds, per terrain model,
// the original positions (to recognise the model) and a refined mesh: for each
// source polygon, in source order, the small triangles that replace it. The
// model draw (zmod::draw_model) builds a draw-only model from this and keeps
// the source polygon's material, priority and flags. The game's own model is
// never changed.
namespace cc::geometry {

struct DetailCorner {
    std::uint32_t position{}, normal{};
    float u{}, v{};
    float color[3]{};  // the model's 0..255 vertex colour, as in Polygon::colors
};

struct DetailMesh {
    std::vector<float> positions;  // x, y, z each, in the model's own space
    std::vector<float> normals;    // x, y, z each, unit length
    // Per source polygon: its triangles, three corners each, in source corner
    // order (the model draw reverses corners before drawing, as for any polygon).
    std::vector<std::vector<DetailCorner>> polygons;
    // Per source polygon: 1 when it was carved. The runtime draws carved
    // polygons' triangles on the GPU path and skips them in the game's own
    // model; every other polygon draws from the game's model unchanged.
    std::vector<std::uint8_t> carved;
    // Ours (#1006): per source polygon, 1 when its triangles are flat ground
    // patches for GPU tessellation, and the index of its height image in
    // TerrainDetail::height_images() (-1 for none). Patches go to the GPU path
    // only while ground tessellation is on; otherwise the polygon draws from
    // the game's model like any other. A patch corner's normal is 2 units
    // long where the tessellation may displace it and 1 unit where it must
    // stay (edges shared with other terrain, texture seams, open borders).
    std::vector<std::uint8_t> ground;
    std::vector<std::int32_t> height_image;
    std::uint32_t position_count() const { return std::uint32_t(positions.size() / 3); }
    std::uint32_t normal_count() const { return std::uint32_t(normals.size() / 3); }
};

class TerrainDetail {
  public:
    // Throws on a missing, malformed or inconsistent file: an explicitly
    // requested option must not silently draw the original terrain instead.
    static TerrainDetail load(const std::string &path);

    // Ours (#1006): a ground texture's height, shrunk for displacement:
    // width * height bytes, row by row; 0 is the deepest, 255 the highest and
    // 127.5 the image's mean height. Textures repeat, so sample with wrap.
    struct HeightImage {
        std::string name;
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> pixels;
    };

    bool empty() const { return models_.empty(); }
    const std::vector<HeightImage> &height_images() const { return height_images_; }
    std::size_t model_count() const { return models_.size(); }
    // Every refined mesh with its "matched" flag (for sun shadow casters).
    // The flag turns on when find() matched the mesh to the game's model and
    // off when a later lookup no longer matches (another operation, a crater),
    // so casters follow what the world actually contains. It is set on the
    // game thread and read by the render thread.
    struct MeshEntry {
        std::shared_ptr<const DetailMesh> mesh;
        std::shared_ptr<const std::atomic<bool>> matched;
    };
    std::vector<MeshEntry> meshes() const {
        std::vector<MeshEntry> all;
        for (const auto &[name, model] : models_) all.push_back({model.mesh, model.matched});
        return all;
    }

    // The refined mesh for a game model, or nullptr when the sidecar has no
    // model of that name or its counts or positions differ from the game's
    // (another operation's terrain, or a model a crater has already cut).
    std::shared_ptr<const DetailMesh> find(const char *name, const float *positions,
                                           std::uint32_t position_count,
                                           std::uint32_t polygon_count) const;

  private:
    struct Model {
        std::vector<float> source_positions;
        std::shared_ptr<const DetailMesh> mesh;
        std::shared_ptr<std::atomic<bool>> matched = std::make_shared<std::atomic<bool>>(false);
    };
    std::map<std::string, Model> models_;
    std::vector<HeightImage> height_images_;
};

// True when the game model still has the positions the sidecar was built from,
// each within a centimetre (the sidecar's copy went through a JSON extraction
// that may print a float with fewer digits than it needs).
bool same_source_positions(const std::vector<float> &sidecar, const float *game,
                           std::uint32_t game_count);

} // namespace cc::geometry
