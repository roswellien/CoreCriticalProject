#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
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

inline constexpr double kTerrainShadowTileSize = 40.0;

struct DetailCorner {
    std::uint32_t position{}, normal{};
    float u{}, v{};
    float color[3]{}; // the model's 0..255 vertex colour, as in Polygon::colors
};

// One sun shadow tile of a detail mesh: the mesh positions of its triangles'
// corners (three per triangle), the tile's centre and the distance from the
// centre to the farthest corner. Positions are indices into the mesh, not
// copies, so a world's tiles cost a quarter of the memory.
struct ShadowTile {
    float centre[3]{};
    float radius{};
    std::vector<std::uint32_t> corners;
};

struct DetailMesh {
    std::vector<float> positions; // x, y, z each, in the model's own space
    std::vector<float> normals;   // x, y, z each, unit length
    // Per source polygon: its triangles, three corners each, in source corner
    // order (the model draw reverses corners before drawing, as for any polygon).
    std::vector<std::vector<DetailCorner>> polygons;
    // Per source polygon: 1 when it was carved. The runtime draws carved
    // polygons' triangles on the GPU path and skips them in the game's own
    // model; every other polygon draws from the game's model unchanged.
    std::vector<std::uint8_t> carved;
    // The sun shadow tiles of every triangle (carved or not), cut when the
    // sidecar loads (on its loading thread, not the render thread).
    std::vector<ShadowTile> shadow_tiles;
    std::uint32_t position_count() const { return std::uint32_t(positions.size() / 3); }
    std::uint32_t normal_count() const { return std::uint32_t(normals.size() / 3); }
};

// Cuts a mesh's triangles into square tiles of `tile_size` metres on the
// ground (by triangle centre), each split further so no piece holds more than
// `max_corners` corners. Used for terrain sun shadow casters.
std::vector<ShadowTile> shadow_tiles(const DetailMesh &mesh, double tile_size,
                                     std::size_t max_corners);
// The piece limit the loader cuts with (kTerrainShadowTileSize tiles): at most
// 65535 corners a piece (one shadow caster's vertex buffer).
constexpr std::size_t kShadowTileCorners = 65535;

// One sidecar model's state, shared by the game thread (which matches
// models), the loading thread (which publishes meshes) and the render thread
// (which builds sun shadow casters).
class DetailSlot {
  public:
    // True while the model matches the game's model in the current world:
    // turned on when TerrainDetail::find matched it and off when a later
    // lookup of that name no longer matches (another operation's world, a
    // crater) or another world's sidecar is requested, so casters follow what
    // the world actually contains.
    std::atomic<bool> matched{false};
    // The refined mesh, or nullptr while its sidecar is not loaded (yet).
    std::shared_ptr<const DetailMesh> mesh() const { return std::atomic_load(&mesh_); }
    void set_mesh(std::shared_ptr<const DetailMesh> mesh) {
        std::atomic_store(&mesh_, std::move(mesh));
    }

  private:
    std::shared_ptr<const DetailMesh> mesh_;
};

// The identity of a game model, for TerrainDetail::prefetch.
struct ModelIdentity {
    const float *positions = nullptr; // x, y, z each
    std::uint32_t position_count = 0;
    std::uint32_t polygon_count = 0;
};

class TerrainDetail {
  public:
    // Reads one sidecar per operation world (terrain_detail.py --operation).
    // Each file's header (names, counts, original positions and the
    // compressed mesh sizes, which must add up to the file's size) is read
    // and checked now, so a missing, truncated or inconsistent file (or the
    // same path twice) throws at startup: an explicitly requested option must
    // not silently draw the original terrain instead. The meshes, tens of
    // megabytes compressed per operation, are read, inflated and checked on a
    // loading thread when the operation's world is prefetched or first drawn.
    // `report` receives what happens there, on that thread (error true for a
    // file that broke after startup); it may be empty, and must not destroy
    // this TerrainDetail (its thread cannot join itself).
    using Report = std::function<void(bool error, const std::string &message)>;
    static TerrainDetail load(const std::vector<std::string> &paths, Report report = {});

    TerrainDetail();
    TerrainDetail(TerrainDetail &&) noexcept;
    TerrainDetail &operator=(TerrainDetail &&) noexcept;
    ~TerrainDetail(); // stops the loading thread (a load in progress ends early)

    bool empty() const { return slots_.empty(); }
    std::size_t model_count() const { return slots_.size(); }
    std::size_t file_count() const;
    // Every sidecar model, for the sun shadow casters.
    const std::vector<std::shared_ptr<const DetailSlot>> &slots() const { return slots_; }

    // Starts loading the sidecar whose models the world contains, before
    // anything is drawn: called whenever a mission's world has loaded, with
    // its models. Every model stops matching (nothing of the new world has
    // been drawn yet). The first file with a model of the same polygon count
    // and original positions (names are not needed) is requested, as find()
    // would request it; a world no file covers releases every file. Never
    // waits. Game thread only.
    void prefetch(const std::vector<ModelIdentity> &world) const;

    // The sidecar model for a game model, or nullptr when no sidecar has a
    // model of that name whose counts and positions equal the game's (another
    // operation's terrain, or a model a crater has already cut). Node names
    // such as g0012 repeat in every operation world, so the original
    // positions, not the name, decide which operation's model is drawn: the
    // runtime needs no mission or operation number to pick the sidecar.
    // The first match in a file requests that file: every other file's
    // meshes are released and this one loads on the loading thread. Never
    // waits for the file: the slot's mesh stays nullptr until it has loaded
    // (and for good when it fails), and the model draws as authored until
    // then. Game thread only.
    std::shared_ptr<const DetailSlot> find(const char *name, const float *positions,
                                           std::uint32_t position_count,
                                           std::uint32_t polygon_count,
                                           std::uintptr_t node_id = 0) const;

    // Waits until the loading thread has nothing left to do. For checks.
    void wait_until_idle() const;

  private:
    struct Model {
        std::vector<float> source_positions;
        std::uint32_t polygon_count{};
        std::uintptr_t matched_node{};  // Game thread only. Never dereferenced.
        std::shared_ptr<DetailSlot> slot = std::make_shared<DetailSlot>();
    };
    // A file's size and last write time, to notice it changed after startup.
    struct FileStamp {
        std::uintmax_t size{};
        long long written{};
        bool operator!=(const FileStamp &other) const {
            return size != other.size || written != other.written;
        }
    };
    static FileStamp file_stamp(const std::string &path);
    struct File;
    struct Shared;
    void request(std::size_t file_index) const;
    // The files and the loading thread. The thread never outlives them:
    // ~Shared stops and joins it.
    std::shared_ptr<Shared> shared_;
    std::vector<std::shared_ptr<const DetailSlot>> slots_;
};

// True when the game model still has the positions the sidecar was built from,
// each within a centimetre (the sidecar's copy went through a JSON extraction
// that may print a float with fewer digits than it needs).
bool same_source_positions(const std::vector<float> &sidecar, const float *game,
                           std::uint32_t game_count);

} // namespace cc::geometry
