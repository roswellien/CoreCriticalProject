#include "terrain_detail.hpp"
#include "../../../../platform/terrain_tile.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <type_traits>

#include "miniz/miniz_tinfl.h"

namespace cc::geometry {
namespace {

constexpr char kMagic[8] = {'C', 'C', 'T', 'D', 'T', 'L', '0', '4'};
// Polygon flag bits; any other bit set means a newer writer than this reader.
constexpr std::uint32_t kPolygonCarved = 1;
constexpr std::size_t kNameBytes = 32;
// Bounds well above every operation that still stop a corrupt count from
// allocating gigabytes. The model draw has its own, smaller vertex limit
// (checked there). C3's largest model inflates to about 7 MB.
constexpr std::uint32_t kMaxModels = 100'000;
constexpr std::uint32_t kMaxSourceCount = 65'535;
constexpr std::uint32_t kMaxRefinedCount = 1'000'000;
constexpr std::uint32_t kMaxMeshBytes = 256u << 20;
constexpr std::size_t kMaxShadowCornersPerMesh = 2'000'000;

using Clock = std::chrono::steady_clock;

long long milliseconds_since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// Reads a sidecar file from a stream, bounds-checked against the file's size.
// Startup reads only each model's header and seeks past its compressed mesh.
class FileReader {
  public:
    explicit FileReader(const std::string &path) : file_(path, std::ios::binary | std::ios::ate) {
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
    void claim_mesh(std::uint32_t bytes) {
        if (bytes > mesh_bytes_left_) {
            throw std::runtime_error("Terrain detail: total mesh size exceeds 1 GiB");
        }
        mesh_bytes_left_ -= bytes;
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
    bool at_end() const { return at_ == size_; }

  private:
    std::ifstream file_;
    std::size_t mesh_bytes_left_ = 1u << 30; // C3 is about 457 MB inflated.
    std::size_t size_ = 0, at_ = 0;
};

// Reads an inflated mesh block from memory, bounds-checked.
class MemoryReader {
  public:
    MemoryReader(const unsigned char *data, std::size_t size) : data_(data), size_(size) {}
    void bytes(void *out, std::size_t size) {
        if (size > size_ - at_)
            throw std::runtime_error("Terrain detail: mesh ends early");
        std::memcpy(out, data_ + at_, size);
        at_ += size;
    }
    std::uint32_t u32() {
        std::uint32_t value{};
        bytes(&value, sizeof value);
        return value;
    }
    bool at_end() const { return at_ == size_; }

  private:
    const unsigned char *data_;
    std::size_t size_, at_ = 0;
};

template <typename Reader>
std::uint32_t bounded_count(Reader &reader, std::uint32_t limit, const std::string &what) {
    const std::uint32_t count = reader.u32();
    if (!count || count > limit)
        throw std::runtime_error("Terrain detail: invalid " + what);
    return count;
}

template <typename Reader>
void read_floats(Reader &reader, std::vector<float> &out, std::uint32_t triples) {
    out.resize(std::size_t(triples) * 3);
    reader.bytes(out.data(), out.size() * sizeof(float));
    for (float value : out)
        if (!std::isfinite(value))
            throw std::runtime_error("Terrain detail: non-finite value");
}

// A source polygon with fewer than three corners has no triangles: zero is
// a valid triangle count, unlike the other counts.
std::uint32_t triangle_count(MemoryReader &reader, const std::string &name) {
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

// One model's header: its identity and where its compressed mesh is.
struct ModelHeader {
    std::string name;
    std::vector<float> source_positions;
    std::uint32_t polygon_count{};
    std::uint32_t packed_bytes{}, mesh_bytes{};
};

ModelHeader read_model_header(FileReader &reader) {
    char name_bytes[kNameBytes];
    reader.bytes(name_bytes, sizeof name_bytes);
    if (name_bytes[kNameBytes - 1] != 0 || name_bytes[0] == 0)
        throw std::runtime_error("Terrain detail: invalid model name");
    ModelHeader header;
    header.name = name_bytes;
    const std::uint32_t source_vertices =
        bounded_count(reader, kMaxSourceCount, "source vertex count for " + header.name);
    header.polygon_count =
        bounded_count(reader, kMaxSourceCount, "source polygon count for " + header.name);
    read_floats(reader, header.source_positions, source_vertices);
    header.packed_bytes = bounded_count(reader, kMaxMeshBytes, "mesh size for " + header.name);
    header.mesh_bytes = bounded_count(reader, kMaxMeshBytes, "mesh size for " + header.name);
    reader.claim_mesh(header.mesh_bytes);
    return header;
}

void check_magic(FileReader &reader) {
    char magic[sizeof kMagic];
    reader.bytes(magic, sizeof magic);
    if (std::memcmp(magic, kMagic, sizeof kMagic) != 0)
        throw std::runtime_error(
            "Terrain detail: not a CCTDTL04 file (rebuild it with terrain_detail.py)");
}

// Every model's header; the compressed meshes are skipped. Their sizes must
// account for the whole file.
std::vector<ModelHeader> read_headers(const std::string &path) {
    FileReader reader(path);
    check_magic(reader);
    const std::uint32_t model_count = bounded_count(reader, kMaxModels, "model count");
    std::vector<ModelHeader> headers;
    std::set<std::string> names;
    for (std::uint32_t model_index = 0; model_index < model_count; ++model_index) {
        auto header = read_model_header(reader);
        reader.skip(header.packed_bytes);
        if (!names.insert(header.name).second)
            throw std::runtime_error("Terrain detail: duplicate model " + header.name + " in " +
                                     path);
        headers.push_back(std::move(header));
    }
    if (!reader.at_end())
        throw std::runtime_error("Terrain detail: unexpected data after the last model");
    return headers;
}

// Each corner of a refined triangle: position and normal index, u, v, r, g, b,
// little-endian, exactly DetailCorner's layout on the platforms built for.
constexpr std::size_t kCornerBytes = 2 * sizeof(std::uint32_t) + 5 * sizeof(float);
static_assert(sizeof(DetailCorner) == kCornerBytes && std::is_standard_layout_v<DetailCorner>,
              "DetailCorner must match the sidecar's corner layout");

// An inflated mesh block, read and checked.
std::shared_ptr<DetailMesh> parse_mesh(const std::vector<unsigned char> &block,
                                       const ModelHeader &header) {
    const std::string &name = header.name;
    MemoryReader reader(block.data(), block.size());
    auto mesh = std::make_shared<DetailMesh>();
    read_floats(reader, mesh->positions,
                bounded_count(reader, kMaxRefinedCount, "position count for " + name));
    // Reject unusable coordinates here so the game falls back to stock
    // terrain before anything cuts shadow tiles from them.
    for (std::size_t i = 0; i < mesh->positions.size(); i += 3) {
        ::platform::terrain_tile_index(mesh->positions[i], kTerrainShadowTileSize);
        ::platform::terrain_tile_index(mesh->positions[i + 2], kTerrainShadowTileSize);
    }
    read_floats(reader, mesh->normals,
                bounded_count(reader, kMaxRefinedCount, "normal count for " + name));
    mesh->polygons.resize(header.polygon_count);
    mesh->carved.resize(header.polygon_count);
    for (std::uint32_t polygon = 0; polygon < header.polygon_count; ++polygon) {
        auto &corners = mesh->polygons[polygon];
        const std::uint32_t triangles = triangle_count(reader, name);
        const std::uint32_t flags = reader.u32();
        if (flags & ~kPolygonCarved)
            throw std::runtime_error("Terrain detail: unknown polygon flags in " + name);
        mesh->carved[polygon] = (flags & kPolygonCarved) != 0;
        // DetailCorner has the file's corner layout, so a polygon's corners
        // are copied in one go and checked afterwards.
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
    if (!reader.at_end())
        throw std::runtime_error("Terrain detail: unexpected data in the mesh of " + name);
    return mesh;
}

} // namespace

struct TerrainDetail::File {
    std::string path;
    FileStamp stamp;
    std::map<std::string, Model> models; // a name appears at most once per file
    // Where the file is; guarded by Shared::mutex.
    enum class State { idle, loading, loaded, failed } state = State::idle;
};

// The files and the loading thread. Jobs are file indices; one file loads
// at a time, the requested one, and its meshes are published only if it is
// still the requested file when it has loaded (under the mutex, so a world
// switch on the game thread never interleaves with publishing).
struct TerrainDetail::Shared {
    std::vector<File> files;
    Report report;
    // Models by (polygon count, source vertex count), for prefetch.
    std::multimap<std::pair<std::uint32_t, std::uint32_t>, std::pair<std::size_t, const Model *>>
        by_counts;

    std::mutex mutex;
    std::condition_variable wake, idle;
    std::deque<std::size_t> jobs;
    std::size_t requested = std::numeric_limits<std::size_t>::max();
    bool busy = false;
    std::atomic<bool> stop{false};
    std::thread thread;

    ~Shared() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        wake.notify_all();
        if (thread.joinable())
            thread.join();
    }

    // Calls `report`, mostly from the loading thread. A throwing report must
    // not end that thread (nothing above run() would catch it), so it is
    // dropped.
    void send_report(bool error, const std::string &message) const {
        if (!report)
            return;
        try {
            report(error, message);
        } catch (...) {
        }
    }

    // Releases every file but `keep`: their meshes are no longer drawn and
    // must not cast shadows in the new world. Mutex held.
    void release_others(std::size_t keep) {
        for (std::size_t index = 0; index < files.size(); ++index) {
            if (index == keep)
                continue;
            File &other = files[index];
            for (auto &[name, model] : other.models) {
                model.slot->set_mesh(nullptr);
                model.slot->matched.store(false, std::memory_order_release);
            }
            if (other.state == File::State::loaded)
                other.state = File::State::idle;
        }
    }

    void run() {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            wake.wait(lock, [&] { return stop || !jobs.empty(); });
            if (stop)
                return;
            const std::size_t index = jobs.front();
            jobs.pop_front();
            File &file = files[index];
            if (requested != index) {
                // Another world was requested before this file's turn came.
                file.state = File::State::idle;
                idle.notify_all();
                continue;
            }
            busy = true;
            lock.unlock();
            std::string failure, loaded;
            std::vector<std::pair<std::shared_ptr<DetailSlot>, std::shared_ptr<DetailMesh>>> meshes;
            try {
                meshes = load_file(file, loaded);
            } catch (const std::exception &error) {
                failure = error.what();
            }
            lock.lock();
            if (stop)
                return;
            if (!failure.empty()) {
                file.state = File::State::failed;
            } else if (meshes.empty() || requested != index) {
                // Stopped early, or the world changed while it loaded.
                file.state = File::State::idle;
                loaded.clear();
            } else {
                for (auto &[slot, mesh] : meshes)
                    slot->set_mesh(std::move(mesh));
                file.state = File::State::loaded;
            }
            // Still busy while reporting (outside the mutex, so a report may
            // take its time): wait_until_idle returns only once the report
            // has been made.
            lock.unlock();
            if (!failure.empty())
                send_report(true, file.path + ": " + failure +
                                      "; drawing that operation's original terrain");
            else if (!loaded.empty())
                send_report(false, loaded);
            lock.lock();
            busy = false;
            idle.notify_all();
        }
    }

    // Reads, inflates and checks a whole file, and cuts its shadow tiles.
    // Checked at startup, so a failure here means the file changed since (or
    // its compressed meshes, which startup does not inflate, are damaged):
    // the operation's terrain then draws as authored rather than end the
    // game. Size and write time catch an ordinary rewrite; the zlib checksum
    // of each mesh catches damage. The renderer keys shadow tiles by cut
    // generation, so a reloaded mesh never reuses buffers from an earlier
    // one. Returns nothing when stopped.
    std::vector<std::pair<std::shared_ptr<DetailSlot>, std::shared_ptr<DetailMesh>>>
    load_file(const File &file, std::string &summary) {
        const auto started = Clock::now();
        if (file_stamp(file.path) != file.stamp)
            throw std::runtime_error("changed since startup");
        FileReader reader(file.path);
        check_magic(reader);
        const std::uint32_t model_count = bounded_count(reader, kMaxModels, "model count");
        if (model_count != file.models.size())
            throw std::runtime_error("changed since startup");
        std::vector<std::pair<std::shared_ptr<DetailSlot>, std::shared_ptr<DetailMesh>>> meshes;
        std::vector<unsigned char> packed, block;
        Clock::duration reading{}, inflating{}, checking{}, cutting{};
        for (std::uint32_t model_index = 0; model_index < model_count; ++model_index) {
            if (stop)
                return {};
            auto at = Clock::now();
            const auto header = read_model_header(reader);
            const auto found = file.models.find(header.name);
            if (found == file.models.end() ||
                found->second.source_positions != header.source_positions ||
                found->second.polygon_count != header.polygon_count)
                throw std::runtime_error("changed since startup");
            packed.resize(header.packed_bytes);
            reader.bytes(packed.data(), packed.size());
            reading += Clock::now() - at;

            at = Clock::now();
            block.resize(header.mesh_bytes);
            const std::size_t inflated = tinfl_decompress_mem_to_mem(
                block.data(), block.size(), packed.data(), packed.size(),
                TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32);
            if (inflated != block.size())
                throw std::runtime_error("damaged mesh for " + header.name);
            inflating += Clock::now() - at;

            at = Clock::now();
            auto mesh = parse_mesh(block, header);
            checking += Clock::now() - at;

            at = Clock::now();
            mesh->shadow_tiles = shadow_tiles(*mesh, kTerrainShadowTileSize, kShadowTileCorners);
            // The render thread makes one mesh's casters in a single frame,
            // so a mesh far beyond any authored one (C3's largest has about
            // 240,000 corners) casts no terrain shadow rather than stall it.
            std::size_t shadow_corners = 0;
            for (const auto &piece : mesh->shadow_tiles)
                shadow_corners += piece.corners.size();
            if (shadow_corners > kMaxShadowCornersPerMesh)
                mesh->shadow_tiles.clear();
            cutting += Clock::now() - at;
            meshes.emplace_back(found->second.slot, std::move(mesh));
        }
        if (!reader.at_end())
            throw std::runtime_error("changed since startup");
        const auto ms = [](Clock::duration duration) {
            return std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(duration).count());
        };
        summary = "loaded " + std::to_string(meshes.size()) + " refined meshes from " + file.path +
                  " in " + std::to_string(milliseconds_since(started)) + " ms (read " +
                  ms(reading) + ", inflate " + ms(inflating) + ", check " + ms(checking) +
                  ", shadow tiles " + ms(cutting) + ") on the loading thread";
        return meshes;
    }
};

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

TerrainDetail::TerrainDetail() : shared_(std::make_shared<Shared>()) {}
TerrainDetail::TerrainDetail(TerrainDetail &&) noexcept = default;
TerrainDetail &TerrainDetail::operator=(TerrainDetail &&) noexcept = default;
TerrainDetail::~TerrainDetail() = default;

std::size_t TerrainDetail::file_count() const { return shared_ ? shared_->files.size() : 0; }

TerrainDetail TerrainDetail::load(const std::vector<std::string> &paths, Report report) {
    TerrainDetail detail;
    Shared &shared = *detail.shared_;
    shared.report = std::move(report);
    for (std::size_t index = 0; index < paths.size(); ++index) {
        if (std::find(paths.begin(), paths.begin() + index, paths[index]) != paths.begin() + index)
            throw std::runtime_error("Terrain detail: " + paths[index] + " given twice");
        File file;
        file.path = paths[index];
        file.stamp = file_stamp(file.path);
        for (auto &header : read_headers(file.path)) {
            Model model;
            model.source_positions = std::move(header.source_positions);
            model.polygon_count = header.polygon_count;
            detail.slots_.push_back(model.slot);
            file.models.emplace(header.name, std::move(model));
        }
        shared.files.push_back(std::move(file));
    }
    for (std::size_t index = 0; index < shared.files.size(); ++index)
        for (const auto &[name, model] : shared.files[index].models)
            shared.by_counts.emplace(
                std::make_pair(model.polygon_count, std::uint32_t(model.source_positions.size() / 3)),
                std::make_pair(index, &model));
    return detail;
}

void TerrainDetail::request(std::size_t file_index) const {
    Shared &shared = *shared_;
    std::unique_lock<std::mutex> lock(shared.mutex);
    if (shared.requested == file_index)
        return;
    shared.requested = file_index;
    shared.release_others(file_index);
    File &file = shared.files[file_index];
    if (file.state != File::State::idle)
        return; // already loading, loaded, or broken
    file.state = File::State::loading;
    shared.jobs.push_back(file_index);
    if (!shared.thread.joinable()) {
        try {
            shared.thread = std::thread([&shared] { shared.run(); });
        } catch (const std::exception &error) {
            // No loading thread: this world draws as authored, and nothing
            // waits for a job no thread will run.
            shared.jobs.pop_back();
            file.state = File::State::failed;
            lock.unlock();
            shared.idle.notify_all();
            shared.send_report(
                true, file.path + ": cannot start the loading thread (" + error.what() +
                          "); drawing that operation's original terrain");
            return;
        }
    }
    shared.wake.notify_all();
}

void TerrainDetail::prefetch(const std::vector<ModelIdentity> &world) const {
    if (!shared_)
        return;
    Shared &shared = *shared_;
    // A new world: no model is drawn in it yet, so nothing casts terrain
    // shadows until it is matched again (node addresses from the previous
    // world may even repeat). Meshes stay if the same world comes back.
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        for (auto &file : shared.files)
            for (auto &[name, model] : file.models) {
                model.matched_node = 0;
                model.slot->matched.store(false, std::memory_order_release);
            }
    }
    std::size_t first = std::numeric_limits<std::size_t>::max();
    for (const auto &model : world) {
        const auto range =
            shared_->by_counts.equal_range({model.polygon_count, model.position_count});
        for (auto it = range.first; it != range.second; ++it)
            if (it->second.first < first &&
                same_source_positions(it->second.second->source_positions, model.positions,
                                      model.position_count))
                first = it->second.first;
    }
    if (first < shared.files.size()) {
        request(first);
        return;
    }
    // A world with no sidecar: release every file, and a load still running
    // for the previous world is thrown away when it finishes.
    std::lock_guard<std::mutex> lock(shared.mutex);
    shared.requested = std::numeric_limits<std::size_t>::max();
    shared.release_others(shared.requested);
}

std::shared_ptr<const DetailSlot> TerrainDetail::find(const char *name, const float *positions,
                                                      std::uint32_t position_count,
                                                      std::uint32_t polygon_count,
                                                      std::uintptr_t node_id) const {
    if (!name || !shared_)
        return {};
    // Every file's model of this name is checked, so the ones from other
    // operation worlds are marked unmatched and stop casting shadows.
    // Different nodes can share a name within one world: only the node that
    // matched a model can retire its shadow when its geometry changes.
    std::shared_ptr<const DetailSlot> chosen;
    for (std::size_t index = 0; index < shared_->files.size(); ++index) {
        File &file = shared_->files[index];
        const auto found = file.models.find(name);
        if (found == file.models.end())
            continue;
        Model &model = found->second;
        bool failed;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            failed = file.state == File::State::failed;
        }
        const bool matches = !chosen && !failed && model.polygon_count == polygon_count &&
                             same_source_positions(model.source_positions, positions,
                                                   position_count);
        if (matches) {
            request(index);
            chosen = model.slot;
            model.matched_node = node_id;
            model.slot->matched.store(true, std::memory_order_release);
        } else if (model.matched_node == node_id) {
            model.slot->matched.store(false, std::memory_order_release);
        }
    }
    return chosen;
}

void TerrainDetail::wait_until_idle() const {
    if (!shared_)
        return;
    std::unique_lock<std::mutex> lock(shared_->mutex);
    shared_->idle.wait(lock, [&] { return shared_->jobs.empty() && !shared_->busy; });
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
