#include "terrain_detail.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>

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

// Reads a sidecar. A full read loads the whole file into memory first:
// hundreds of megabytes read value by value through a stream would take
// seconds. A skimming read keeps the stream and seeks past the refined
// meshes, so startup reads only names, counts and original positions.
class Reader {
  public:
    Reader(const std::string &path, bool whole_file)
        : file_(path, std::ios::binary | std::ios::ate) {
        if (!file_)
            throw std::runtime_error("Terrain detail: cannot open " + path);
        const std::streamoff size = file_.tellg();
        if (size < 0)
            throw std::runtime_error("Terrain detail: cannot read " + path);
        size_ = std::size_t(size);
        file_.seekg(0);
        if (whole_file) {
            data_.resize(size_);
            if (!file_.read(data_.data(), std::streamsize(size_)))
                throw std::runtime_error("Terrain detail: cannot read " + path);
            buffered_ = true;
        }
    }
    void bytes(void *out, std::size_t size) {
        if (size > size_ - at_)
            throw std::runtime_error("Terrain detail: file ends early");
        if (buffered_)
            std::memcpy(out, data_.data() + at_, size);
        else if (!file_.read(static_cast<char *>(out), std::streamsize(size)))
            throw std::runtime_error("Terrain detail: cannot read the file");
        at_ += size;
    }
    void skip(std::size_t size) {
        if (size > size_ - at_)
            throw std::runtime_error("Terrain detail: file ends early");
        at_ += size;
        if (!buffered_)
            file_.seekg(std::streamoff(at_));
    }
    std::uint32_t u32() {
        std::uint32_t value{};
        bytes(&value, sizeof value);
        return value;
    }
    float finite_float() {
        float value{};
        bytes(&value, sizeof value);
        if (!std::isfinite(value))
            throw std::runtime_error("Terrain detail: non-finite value");
        return value;
    }
    void floats(std::vector<float> &out, std::uint32_t triples) {
        out.resize(std::size_t(triples) * 3);
        if (!buffered_) {
            bytes(out.data(), out.size() * sizeof(float));
            for (float value : out)
                if (!std::isfinite(value))
                    throw std::runtime_error("Terrain detail: non-finite value");
            return;
        }
        for (float &value : out)
            value = finite_float();
    }
    bool at_end() const { return at_ == size_; }

  private:
    std::ifstream file_;
    std::vector<char> data_;
    std::size_t size_ = 0, at_ = 0;
    bool buffered_ = false;
};

std::uint32_t bounded_count(Reader &reader, std::uint32_t limit, const std::string &what) {
    const std::uint32_t count = reader.u32();
    if (!count || count > limit)
        throw std::runtime_error("Terrain detail: invalid " + what);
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

// Each corner of a refined triangle: position and normal index, u, v, r, g, b.
constexpr std::size_t kCornerBytes = 2 * sizeof(std::uint32_t) + 5 * sizeof(float);

// Reads a sidecar. With `keep_meshes` everything is read and checked. Without
// it only names, counts and original positions are read (and the layout
// checked); the refined meshes are skipped, so startup stays quick and only
// the identities stay in memory.
std::vector<ParsedModel> parse_sidecar(const std::string &path, bool keep_meshes) {
    Reader reader(path, keep_meshes);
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
                const std::uint32_t triangles =
                    bounded_count(reader, kMaxRefinedCount, "triangle count for " + name);
                if (reader.u32() & ~kPolygonCarved)
                    throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
                reader.skip(std::size_t(triangles) * 3 * kCornerBytes);
            }
        } else {
            auto mesh = std::make_shared<DetailMesh>();
            reader.floats(mesh->positions,
                          bounded_count(reader, kMaxRefinedCount, "position count for " + name));
            reader.floats(mesh->normals,
                          bounded_count(reader, kMaxRefinedCount, "normal count for " + name));
            mesh->polygons.resize(source_polygons);
            mesh->carved.resize(source_polygons);
            for (std::uint32_t polygon = 0; polygon < source_polygons; ++polygon) {
                auto &corners = mesh->polygons[polygon];
                const std::uint32_t triangles =
                    bounded_count(reader, kMaxRefinedCount, "triangle count for " + name);
                const std::uint32_t flags = reader.u32();
                if (flags & ~kPolygonCarved)
                    throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
                mesh->carved[polygon] = (flags & kPolygonCarved) != 0;
                corners.resize(std::size_t(triangles) * 3);
                for (auto &corner : corners) {
                    corner.position = reader.u32();
                    corner.normal = reader.u32();
                    if (corner.position >= mesh->position_count() ||
                        corner.normal >= mesh->normal_count())
                        throw std::runtime_error("Terrain detail: corner index outside " + name);
                    corner.u = reader.finite_float();
                    corner.v = reader.finite_float();
                    for (float &channel : corner.color)
                        channel = reader.finite_float();
                }
            }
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

TerrainDetail TerrainDetail::load(const std::vector<std::string> &paths, Report report) {
    TerrainDetail detail;
    detail.report_ = std::move(report);
    for (std::size_t index = 0; index < paths.size(); ++index) {
        if (std::find(paths.begin(), paths.begin() + index, paths[index]) != paths.begin() + index)
            throw std::runtime_error("Terrain detail: " + paths[index] + " given twice");
        File file;
        file.path = paths[index];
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
    // Another operation's meshes are no longer drawn: the world has changed.
    for (auto &other : files_) {
        if (&other == &file || !other.loaded)
            continue;
        for (auto &[name, model] : other.models) {
            model.slot->set_mesh(nullptr);
            model.slot->matched.store(false, std::memory_order_relaxed);
        }
        other.loaded = false;
    }
    std::vector<ParsedModel> parsed;
    try {
        parsed = parse_sidecar(file.path, true);
    } catch (const std::exception &error) {
        // Checked at startup, so the file changed since: draw this
        // operation's terrain as authored rather than end the game.
        file.failed = true;
        report(true, std::string(error.what()) + "; drawing that operation's original terrain");
        return;
    }
    std::size_t meshes = 0;
    for (auto &model : parsed) {
        const auto found = file.models.find(model.name);
        if (found == file.models.end() ||
            found->second.source_positions != model.source_positions ||
            found->second.polygon_count != model.polygon_count) {
            file.failed = true;
            report(true, file.path + " changed since startup; drawing that operation's "
                                     "original terrain");
            for (auto &[name, entry] : file.models)
                entry.slot->set_mesh(nullptr);
            return;
        }
        found->second.slot->set_mesh(std::move(model.mesh));
        ++meshes;
    }
    file.loaded = true;
    report(false, "loaded " + std::to_string(meshes) + " refined meshes from " + file.path);
}

std::shared_ptr<const DetailMesh> TerrainDetail::find(const char *name, const float *positions,
                                                      std::uint32_t position_count,
                                                      std::uint32_t polygon_count) const {
    if (!name)
        return {};
    // Every file's model of this name is checked, so the ones from other
    // operation worlds are marked unmatched and stop casting shadows.
    std::shared_ptr<const DetailMesh> chosen;
    bool found_match = false;
    for (auto &file : files_) {
        const auto found = file.models.find(name);
        if (found == file.models.end())
            continue;
        const Model &model = found->second;
        const bool matches =
            !found_match && !file.failed && model.polygon_count == polygon_count &&
            same_source_positions(model.source_positions, positions, position_count);
        if (matches) {
            found_match = true;
            if (!file.loaded)
                load_meshes(file);
            chosen = model.slot->mesh();
        }
        model.slot->matched.store(matches && chosen, std::memory_order_relaxed);
    }
    return chosen;
}

std::vector<ShadowTile> shadow_tiles(const DetailMesh &mesh, double tile_size,
                                     std::size_t max_corners) {
    // Whole triangles only: a piece never splits one.
    max_corners -= max_corners % 3;
    if (tile_size <= 0 || max_corners < 3)
        throw std::invalid_argument("Terrain detail: invalid shadow tile size");
    // Triangle corner positions per tile, in world space.
    std::map<std::pair<long, long>, std::vector<float>> tiles;
    for (const auto &triangles : mesh.polygons)
        for (std::size_t first = 0; first + 2 < triangles.size(); first += 3) {
            double centre_x = 0, centre_z = 0;
            const float *corner[3];
            for (int k = 0; k < 3; ++k) {
                corner[k] = &mesh.positions[3 * std::size_t(triangles[first + k].position)];
                centre_x += corner[k][0] / 3.0;
                centre_z += corner[k][2] / 3.0;
            }
            auto &tile = tiles[{long(std::floor(centre_x / tile_size)),
                                long(std::floor(centre_z / tile_size))}];
            for (int k = 0; k < 3; ++k)
                tile.insert(tile.end(), corner[k], corner[k] + 3);
        }
    std::vector<ShadowTile> pieces;
    for (const auto &[cell, positions] : tiles) {
        const std::size_t corner_total = positions.size() / 3;
        for (std::size_t start = 0; start < corner_total; start += max_corners) {
            const std::size_t end = std::min(corner_total, start + max_corners);
            double low[3] = {1e30, 1e30, 1e30}, high[3] = {-1e30, -1e30, -1e30};
            for (std::size_t i = start; i < end; ++i)
                for (int axis = 0; axis < 3; ++axis) {
                    low[axis] = std::min(low[axis], double(positions[3 * i + axis]));
                    high[axis] = std::max(high[axis], double(positions[3 * i + axis]));
                }
            ShadowTile piece;
            double radius_squared = 0;
            for (int axis = 0; axis < 3; ++axis)
                piece.centre[axis] = float((low[axis] + high[axis]) / 2);
            piece.corners.reserve((end - start) * 3);
            for (std::size_t i = start; i < end; ++i) {
                double distance_squared = 0;
                for (int axis = 0; axis < 3; ++axis) {
                    const double offset = positions[3 * i + axis] - double(piece.centre[axis]);
                    distance_squared += offset * offset;
                    piece.corners.push_back(float(offset));
                }
                radius_squared = std::max(radius_squared, distance_squared);
            }
            piece.radius = float(std::sqrt(radius_squared));
            pieces.push_back(std::move(piece));
        }
    }
    return pieces;
}

} // namespace cc::geometry
