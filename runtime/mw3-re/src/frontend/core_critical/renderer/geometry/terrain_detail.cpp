#include "terrain_detail.hpp"
#include "../../../../platform/terrain_tile.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace cc::geometry {
namespace {

constexpr char kMagic[8] = {'C', 'C', 'T', 'D', 'T', 'L', '0', '3'};
// Polygon flag bits; any other bit set means a newer writer than this reader.
constexpr std::uint32_t kPolygonCarved = 1;
constexpr std::size_t kNameBytes = 32;
// Bounds well above C1 that still stop a corrupt count from allocating
// gigabytes. The model draw has its own, smaller vertex limit (checked there).
constexpr std::uint32_t kMaxModels = 100'000;
constexpr std::uint32_t kMaxSourceCount = 65'535;
constexpr std::uint32_t kMaxRefinedCount = 1'000'000;
constexpr std::size_t kMaxShadowCornersPerMesh = 2'000'000;

// Reads a sidecar from a stream. Arrays are read in blocks (whole polygons'
// corners at a time), and skimming seeks past the refined meshes, so startup
// reads only names, counts and original positions.
class Reader {
  public:
    explicit Reader(const std::string &path) : file_(path, std::ios::binary | std::ios::ate) {
        if (!file_)
            throw std::runtime_error("Terrain detail: cannot open " + path);
        const std::streamoff size = file_.tellg();
        if (size < 0)
            throw std::runtime_error("Terrain detail: cannot read " + path);
        size_ = std::size_t(size);
        if (!file_.seekg(0)) {
            throw std::runtime_error("Terrain detail: cannot seek in the file");
        }
    }
    void bytes(void *out, std::size_t size) {
        if (size > size_ - at_)
            throw std::runtime_error("Terrain detail: file ends early");
        if (!file_.read(static_cast<char *>(out), std::streamsize(size)))
            throw std::runtime_error("Terrain detail: cannot read the file");
        at_ += size;
    }
    void skip(std::size_t size) {
        if (size > size_ - at_)
            throw std::runtime_error("Terrain detail: file ends early");
        if (!file_.seekg(std::streamoff(at_ + size))) {
            throw std::runtime_error("Terrain detail: cannot seek in the file");
        }
        at_ += size;
    }
    std::uint32_t u32() {
        std::uint32_t value{};
        bytes(&value, sizeof value);
        return value;
    }
    void floats(std::vector<float> &out, std::uint32_t triples) {
        out.resize(std::size_t(triples) * 3);
        bytes(out.data(), out.size() * sizeof(float));
        for (float value : out)
            if (!std::isfinite(value))
                throw std::runtime_error("Terrain detail: non-finite value");
    }
    bool at_end() const { return at_ == size_; }

  private:
    std::ifstream file_;
    std::size_t size_ = 0, at_ = 0;
};

std::uint32_t bounded_count(Reader &reader, std::uint32_t limit, const std::string &what) {
    const std::uint32_t count = reader.u32();
    if (!count || count > limit)
        throw std::runtime_error("Terrain detail: invalid " + what);
    return count;
}

// A source polygon with fewer than three corners has no triangles: zero is
// a valid triangle count, unlike the other counts.
std::uint32_t triangle_count(Reader &reader, const std::string &name) {
    const std::uint32_t count = reader.u32();
    if (count > kMaxRefinedCount)
        throw std::runtime_error("Terrain detail: invalid triangle count for " + name);
    return count;
}

} // namespace

bool same_source_positions(const std::vector<float> &sidecar, const float *game,
                           std::uint32_t game_count) {
    if (!game || sidecar.size() != std::size_t(game_count) * 3)
        return false;
    // An absolute centimetre: the sidecar's copy went through a JSON
    // extraction that may print a float with fewer digits than it needs, and
    // C1 coordinates (up to a few thousand metres) keep float32 steps far
    // below this. A relative tolerance would allow metres at those distances.
    constexpr float kTolerance = 0.01f;
    for (std::size_t i = 0; i < sidecar.size(); ++i)
        if (!(std::fabs(sidecar[i] - game[i]) <= kTolerance))
            return false;
    return true;
}

namespace {

struct ParsedModel {
    std::string name;
    std::vector<float> source_positions;
    std::uint32_t polygon_count{};
    std::shared_ptr<const DetailMesh> mesh; // nullptr unless meshes are kept
};

// Each corner of a refined triangle: position and normal index, u, v, r, g, b,
// little-endian, exactly DetailCorner's layout on the platforms built for.
constexpr std::size_t kCornerBytes = 2 * sizeof(std::uint32_t) + 5 * sizeof(float);
static_assert(sizeof(DetailCorner) == kCornerBytes && std::is_standard_layout_v<DetailCorner>,
              "DetailCorner must match the sidecar's corner layout");

// Reads a sidecar. With `keep_meshes` everything is read and checked. Without
// it only names, counts and original positions are read (and the layout
// checked); the refined meshes are skipped, so startup stays quick and only
// the identities stay in memory.
std::vector<ParsedModel> parse_sidecar(const std::string &path, bool keep_meshes) {
    Reader reader(path);
    char magic[sizeof kMagic];
    reader.bytes(magic, sizeof magic);
    if (std::memcmp(magic, kMagic, sizeof kMagic) != 0)
        throw std::runtime_error(
            "Terrain detail: not a CCTDTL03 file (rebuild it with terrain_detail.py)");
    const std::uint32_t model_count = bounded_count(reader, kMaxModels, "model count");
    std::vector<ParsedModel> models;
    std::set<std::string> names;
    for (std::uint32_t model_index = 0; model_index < model_count; ++model_index) {
        char name_bytes[kNameBytes];
        reader.bytes(name_bytes, sizeof name_bytes);
        if (name_bytes[kNameBytes - 1] != 0 || name_bytes[0] == 0)
            throw std::runtime_error("Terrain detail: invalid model name");
        const std::string name(name_bytes);

        ParsedModel model;
        model.name = name;
        const std::uint32_t source_vertices =
            bounded_count(reader, kMaxSourceCount, "source vertex count for " + name);
        const std::uint32_t source_polygons =
            bounded_count(reader, kMaxSourceCount, "source polygon count for " + name);
        reader.floats(model.source_positions, source_vertices);
        if (!keep_meshes) {
            const std::uint32_t positions =
                bounded_count(reader, kMaxRefinedCount, "position count for " + name);
            reader.skip(std::size_t(positions) * 3 * sizeof(float));
            const std::uint32_t normals =
                bounded_count(reader, kMaxRefinedCount, "normal count for " + name);
            reader.skip(std::size_t(normals) * 3 * sizeof(float));
            for (std::uint32_t polygon = 0; polygon < source_polygons; ++polygon) {
                const std::uint32_t triangles = triangle_count(reader, name);
                if (reader.u32() & ~kPolygonCarved)
                    throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
                reader.skip(std::size_t(triangles) * 3 * kCornerBytes);
            }
        } else {
            auto mesh = std::make_shared<DetailMesh>();
            reader.floats(mesh->positions,
                          bounded_count(reader, kMaxRefinedCount, "position count for " + name));
            // Reject unusable coordinates here so the game can fall back to stock
            // terrain before the render thread tries to build shadow tiles.
            for (std::size_t i = 0; i < mesh->positions.size(); i += 3) {
                ::platform::terrain_tile_index(mesh->positions[i], kTerrainShadowTileSize);
                ::platform::terrain_tile_index(mesh->positions[i + 2], kTerrainShadowTileSize);
            }
            reader.floats(mesh->normals,
                          bounded_count(reader, kMaxRefinedCount, "normal count for " + name));
            mesh->polygons.resize(source_polygons);
            mesh->carved.resize(source_polygons);
            for (std::uint32_t polygon = 0; polygon < source_polygons; ++polygon) {
                auto &corners = mesh->polygons[polygon];
                const std::uint32_t triangles = triangle_count(reader, name);
                const std::uint32_t flags = reader.u32();
                if (flags & ~kPolygonCarved)
                    throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
                mesh->carved[polygon] = (flags & kPolygonCarved) != 0;
                // DetailCorner has the file's corner layout, so a polygon's
                // corners are copied in one go and checked afterwards:
                // millions of corners read one value at a time stalled the
                // first terrain draw for seconds.
                corners.resize(std::size_t(triangles) * 3);
                reader.bytes(corners.data(), corners.size() * sizeof(DetailCorner));
                for (const auto &corner : corners) {
                    if (corner.position >= mesh->position_count() ||
                        corner.normal >= mesh->normal_count())
                        throw std::runtime_error("Terrain detail: corner index outside " + name);
                    if (!std::isfinite(corner.u) || !std::isfinite(corner.v) ||
                        !std::isfinite(corner.color[0]) || !std::isfinite(corner.color[1]) ||
                        !std::isfinite(corner.color[2]))
                        throw std::runtime_error("Terrain detail: non-finite value");
                }
            }
            mesh->shadow_tiles = shadow_tiles(*mesh, kTerrainShadowTileSize, kShadowTileCorners);
            // The render thread makes one mesh's casters in a single frame,
            // so a mesh far beyond any authored one (C3's largest has about
            // 240,000 corners) casts no terrain shadow rather than stall it.
            std::size_t shadow_corners = 0;
            for (const auto &piece : mesh->shadow_tiles)
                shadow_corners += piece.corners.size();
            if (shadow_corners > kMaxShadowCornersPerMesh)
                mesh->shadow_tiles.clear();
            model.mesh = std::move(mesh);
        }
        model.polygon_count = source_polygons;
        if (!names.insert(name).second)
            throw std::runtime_error("Terrain detail: duplicate model " + name + " in " + path);
        models.push_back(std::move(model));
    }
    if (!reader.at_end())
        throw std::runtime_error("Terrain detail: unexpected data after the last model");
    return models;
}

} // namespace

TerrainDetail::FileStamp TerrainDetail::file_stamp(const std::string &path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error)
        throw std::runtime_error("Terrain detail: cannot read " + path);
    const auto written = std::filesystem::last_write_time(path, error);
    if (error)
        throw std::runtime_error("Terrain detail: cannot read " + path);
    return {size, written.time_since_epoch().count()};
}

TerrainDetail TerrainDetail::load(const std::vector<std::string> &paths, Report report) {
    TerrainDetail detail;
    detail.report_ = std::move(report);
    for (std::size_t index = 0; index < paths.size(); ++index) {
        if (std::find(paths.begin(), paths.begin() + index, paths[index]) != paths.begin() + index)
            throw std::runtime_error("Terrain detail: " + paths[index] + " given twice");
        File file;
        file.path = paths[index];
        file.stamp = file_stamp(file.path);
        for (auto &parsed : parse_sidecar(file.path, false)) {
            Model model;
            model.source_positions = std::move(parsed.source_positions);
            model.polygon_count = parsed.polygon_count;
            detail.slots_.push_back(model.slot);
            file.models.emplace(parsed.name, std::move(model));
        }
        detail.files_.push_back(std::move(file));
    }
    return detail;
}

void TerrainDetail::report(bool error, const std::string &message) const {
    if (report_)
        report_(error, message);
}

void TerrainDetail::load_meshes(File &file) const {
    // Checked at startup, so a failure here means the file changed since: draw
    // this operation's terrain as authored rather than end the game. Size and
    // write time catch an ordinary rewrite even when the original positions
    // are unchanged; they are not a content hash (hashing hundreds of
    // megabytes would slow the load). The renderer keys shadow tiles by cut
    // generation, so a reloaded mesh never reuses buffers from an earlier one.
    // The world has changed either way: another operation's meshes are no
    // longer drawn and must not cast shadows here, whether or not this file
    // loads. They are released only after this file is read, so a slow read
    // never leaves the old world drawn without its carving.
    const auto release_other_files = [&] {
        for (auto &other : files_) {
            if (&other == &file || !other.loaded)
                continue;
            for (auto &[name, model] : other.models) {
                model.slot->set_mesh(nullptr);
                model.slot->matched.store(false, std::memory_order_release);
            }
            other.loaded = false;
        }
    };
    const auto changed = [&](const std::string &why) {
        release_other_files();
        file.failed = true;
        report(true, file.path + ": " + why + "; drawing that operation's original terrain");
    };
    const auto started = std::chrono::steady_clock::now();
    std::vector<ParsedModel> parsed;
    try {
        if (file_stamp(file.path) != file.stamp)
            return changed("changed since startup");
        parsed = parse_sidecar(file.path, true);
    } catch (const std::exception &error) {
        return changed(error.what());
    }
    // Every model is checked before any mesh is published, so a file is used
    // whole or not at all.
    if (parsed.size() != file.models.size())
        return changed("changed since startup");
    for (const auto &model : parsed) {
        const auto found = file.models.find(model.name);
        if (found == file.models.end() ||
            found->second.source_positions != model.source_positions ||
            found->second.polygon_count != model.polygon_count)
            return changed("changed since startup");
    }
    release_other_files();
    for (auto &model : parsed)
        file.models.at(model.name).slot->set_mesh(std::move(model.mesh));
    file.loaded = true;
    // The load stalls the game thread at the world's first terrain draw, so
    // its length is worth seeing in the log.
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
    report(false, "loaded " + std::to_string(parsed.size()) + " refined meshes from " + file.path +
                      " in " + std::to_string(milliseconds) + " ms");
}

std::shared_ptr<const DetailMesh> TerrainDetail::find(const char *name, const float *positions,
                                                      std::uint32_t position_count,
                                                      std::uint32_t polygon_count,
                                                      std::uintptr_t node_id) const {
    if (!name)
        return {};
    // Different nodes can share a name within one world. Only the node that
    // matched the mesh can retire its shadow when its geometry changes.
    std::shared_ptr<const DetailMesh> chosen;
    bool found_match = false;
    for (auto &file : files_) {
        const auto found = file.models.find(name);
        if (found == file.models.end())
            continue;
        Model &model = found->second;
        const bool matches =
            !found_match && !file.failed && model.polygon_count == polygon_count &&
            same_source_positions(model.source_positions, positions, position_count);
        if (matches) {
            found_match = true;
            if (!file.loaded)
                load_meshes(file);
            chosen = model.slot->mesh();
            if (chosen) model.matched_node = node_id;
            model.slot->matched.store(bool(chosen), std::memory_order_release);
        } else if (model.matched_node == node_id) {
            model.slot->matched.store(false, std::memory_order_release);
        }
    }
    return chosen;
}

std::vector<ShadowTile> shadow_tiles(const DetailMesh &mesh, double tile_size,
                                     std::size_t max_corners) {
    // Whole triangles only: a piece never splits one.
    max_corners -= max_corners % 3;
    if (tile_size <= 0 || max_corners < 3)
        throw std::invalid_argument("Terrain detail: invalid shadow tile size");
    // Triangle corners' position indices per tile.
    std::map<std::pair<std::int32_t, std::int32_t>, std::vector<std::uint32_t>> tiles;
    for (const auto &triangles : mesh.polygons)
        for (std::size_t first = 0; first + 2 < triangles.size(); first += 3) {
            double centre_x = 0, centre_z = 0;
            for (int k = 0; k < 3; ++k) {
                const float *corner = &mesh.positions[3 * std::size_t(triangles[first + k].position)];
                centre_x += corner[0] / 3.0;
                centre_z += corner[2] / 3.0;
            }
            auto &tile = tiles[{::platform::terrain_tile_index(centre_x, tile_size),
                                ::platform::terrain_tile_index(centre_z, tile_size)}];
            for (int k = 0; k < 3; ++k)
                tile.push_back(triangles[first + k].position);
        }
    std::vector<ShadowTile> pieces;
    for (const auto &[cell, corners] : tiles) {
        for (std::size_t start = 0; start < corners.size(); start += max_corners) {
            const std::size_t end = std::min(corners.size(), start + max_corners);
            double low[3] = {1e30, 1e30, 1e30}, high[3] = {-1e30, -1e30, -1e30};
            for (std::size_t i = start; i < end; ++i)
                for (int axis = 0; axis < 3; ++axis) {
                    const double value = mesh.positions[3 * std::size_t(corners[i]) + axis];
                    low[axis] = std::min(low[axis], value);
                    high[axis] = std::max(high[axis], value);
                }
            ShadowTile piece;
            for (int axis = 0; axis < 3; ++axis)
                piece.centre[axis] = float((low[axis] + high[axis]) / 2);
            double radius_squared = 0;
            for (std::size_t i = start; i < end; ++i) {
                double distance_squared = 0;
                for (int axis = 0; axis < 3; ++axis) {
                    const double offset = mesh.positions[3 * std::size_t(corners[i]) + axis] -
                                          double(piece.centre[axis]);
                    distance_squared += offset * offset;
                }
                radius_squared = std::max(radius_squared, distance_squared);
            }
            piece.radius = float(std::sqrt(radius_squared));
            piece.corners.assign(corners.begin() + std::ptrdiff_t(start),
                                 corners.begin() + std::ptrdiff_t(end));
            pieces.push_back(std::move(piece));
        }
    }
    return pieces;
}

} // namespace cc::geometry
