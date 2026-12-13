#include "terrain_detail.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace cc::geometry {
namespace {

// Version 03 (#1003) has carved walls only; version 04 (#1006) adds the
// ground height images and each polygon's height image index.
constexpr char kMagic03[8] = {'C', 'C', 'T', 'D', 'T', 'L', '0', '3'};
constexpr char kMagic04[8] = {'C', 'C', 'T', 'D', 'T', 'L', '0', '4'};
// Polygon flag bits; any other bit set means a newer writer than this reader.
constexpr std::uint32_t kPolygonCarved = 1;
constexpr std::uint32_t kPolygonGroundPatches = 2;
// Ground height images: a few per operation, each small (64 pixels by default).
constexpr std::uint32_t kMaxHeightImages = 256;
constexpr std::uint32_t kMaxHeightImageSide = 4096;
constexpr std::size_t kNameBytes = 32;
// Bounds well above C1 that still stop a corrupt count from allocating
// gigabytes. The model draw has its own, smaller vertex limit (checked there).
constexpr std::uint32_t kMaxModels = 100'000;
constexpr std::uint32_t kMaxSourceCount = 65'535;
constexpr std::uint32_t kMaxRefinedCount = 1'000'000;

// Reads the whole file once and parses from memory: a C1 sidecar is about
// 160 MB of small values, which a stream read one value at a time took more
// than a minute to load (#1006).
class Reader {
  public:
    explicit Reader(const std::string &path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            throw std::runtime_error("Terrain detail: cannot open " + path);
        const std::streamoff size = file.tellg();
        if (size < 0)
            throw std::runtime_error("Terrain detail: cannot read " + path);
        data_.resize(std::size_t(size));
        file.seekg(0);
        if (!file.read(data_.data(), size))
            throw std::runtime_error("Terrain detail: cannot read " + path);
    }
    void bytes(void *out, std::size_t size) {
        if (size > data_.size() - offset_)
            throw std::runtime_error("Terrain detail: file ends early");
        std::memcpy(out, data_.data() + offset_, size);
        offset_ += size;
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
        bytes(out.data(), out.size() * sizeof(float));
        for (float value : out)
            if (!std::isfinite(value))
                throw std::runtime_error("Terrain detail: non-finite value");
    }
    bool at_end() const { return offset_ == data_.size(); }

  private:
    std::vector<char> data_;
    std::size_t offset_ = 0;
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

TerrainDetail TerrainDetail::load(const std::string &path) {
    Reader reader(path);
    char magic[sizeof kMagic04];
    reader.bytes(magic, sizeof magic);
    const bool version04 = std::memcmp(magic, kMagic04, sizeof kMagic04) == 0;
    if (!version04 && std::memcmp(magic, kMagic03, sizeof kMagic03) != 0)
        throw std::runtime_error(
            "Terrain detail: not a CCTDTL03/04 file (rebuild it with terrain_detail.py)");
    TerrainDetail detail;
    if (version04) {
        const std::uint32_t image_count = reader.u32();
        if (image_count > kMaxHeightImages)
            throw std::runtime_error("Terrain detail: invalid height image count");
        detail.height_images_.resize(image_count);
        for (auto &image : detail.height_images_) {
            char name_bytes[kNameBytes];
            reader.bytes(name_bytes, sizeof name_bytes);
            if (name_bytes[kNameBytes - 1] != 0 || name_bytes[0] == 0)
                throw std::runtime_error("Terrain detail: invalid height image name");
            image.name = name_bytes;
            image.width = bounded_count(reader, kMaxHeightImageSide, "height image width");
            image.height = bounded_count(reader, kMaxHeightImageSide, "height image height");
            image.pixels.resize(std::size_t(image.width) * image.height);
            reader.bytes(image.pixels.data(), image.pixels.size());
        }
    }
    const std::uint32_t model_count = bounded_count(reader, kMaxModels, "model count");
    for (std::uint32_t model_index = 0; model_index < model_count; ++model_index) {
        char name_bytes[kNameBytes];
        reader.bytes(name_bytes, sizeof name_bytes);
        if (name_bytes[kNameBytes - 1] != 0 || name_bytes[0] == 0)
            throw std::runtime_error("Terrain detail: invalid model name");
        const std::string name(name_bytes);

        Model model;
        auto mesh = std::make_shared<DetailMesh>();
        const std::uint32_t source_vertices =
            bounded_count(reader, kMaxSourceCount, "source vertex count for " + name);
        const std::uint32_t source_polygons =
            bounded_count(reader, kMaxSourceCount, "source polygon count for " + name);
        reader.floats(model.source_positions, source_vertices);
        reader.floats(mesh->positions,
                      bounded_count(reader, kMaxRefinedCount, "position count for " + name));
        reader.floats(mesh->normals,
                      bounded_count(reader, kMaxRefinedCount, "normal count for " + name));
        mesh->polygons.resize(source_polygons);
        mesh->carved.resize(source_polygons);
        mesh->ground.resize(source_polygons);
        mesh->height_image.assign(source_polygons, -1);
        for (std::uint32_t polygon = 0; polygon < source_polygons; ++polygon) {
            auto &corners = mesh->polygons[polygon];
            const std::uint32_t triangles =
                bounded_count(reader, kMaxRefinedCount, "triangle count for " + name);
            const std::uint32_t flags = reader.u32();
            const std::uint32_t known = version04 ? kPolygonCarved | kPolygonGroundPatches
                                                  : kPolygonCarved;
            if (flags & ~known)
                throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
            mesh->carved[polygon] = (flags & kPolygonCarved) != 0;
            mesh->ground[polygon] = (flags & kPolygonGroundPatches) != 0;
            if (version04) {
                std::int32_t image{};
                reader.bytes(&image, sizeof image);
                const bool valid_image =
                    image >= 0 && std::size_t(image) < detail.height_images_.size();
                // Ground patches need their height image; nothing else has one.
                if (mesh->ground[polygon] ? !valid_image : image != -1)
                    throw std::runtime_error("Terrain detail: invalid height image index in " +
                                             name);
                if (mesh->carved[polygon] && mesh->ground[polygon])
                    throw std::runtime_error(
                        "Terrain detail: polygon both carved and ground patches in " + name);
                mesh->height_image[polygon] = image;
            }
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
        if (!detail.models_.emplace(name, std::move(model)).second)
            throw std::runtime_error("Terrain detail: duplicate model " + name);
    }
    if (!reader.at_end())
        throw std::runtime_error("Terrain detail: unexpected data after the last model");
    return detail;
}

std::shared_ptr<const DetailMesh> TerrainDetail::find(const char *name, const float *positions,
                                                      std::uint32_t position_count,
                                                      std::uint32_t polygon_count) const {
    if (!name)
        return {};
    const auto found = models_.find(name);
    if (found == models_.end())
        return {};
    const Model &model = found->second;
    const bool matches = model.mesh->polygons.size() == polygon_count &&
                         same_source_positions(model.source_positions, positions, position_count);
    model.matched->store(matches, std::memory_order_relaxed);
    return matches ? model.mesh : nullptr;
}

} // namespace cc::geometry
