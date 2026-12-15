// Ours (#1011): draw-only terrain sidecars, one per operation world.
//
// Node names such as g0012 repeat in every operation world, so the runtime
// loads several sidecars and lets the model's original positions pick which
// one draws. Meshes load on a loading thread, never at the draw. These checks
// write small sidecars in the CCTDTL04 layout
// (games/mw3/mod-tools/editor/core/terrain_detail.py) and need no game data.

#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using cc::geometry::TerrainDetail;

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::printf("FAILED: %s\n", what);
        ++failures;
    }
}

// One sidecar model: a single source triangle at height `y`, refined into
// `triangles` copies of itself.
struct SidecarModel {
    std::string name;
    float y = 0;
    std::uint32_t triangles = 1;
    // When set, the bits written in place of the first refined position's
    // coordinate on `bad_axis` (0 x, 2 z), checksummed like any other value.
    std::uint32_t bad_bits = 0;
    int bad_axis = 0;
};

class Writer {
  public:
    void bytes(const void *data, std::size_t size) {
        const auto *begin = static_cast<const char *>(data);
        out_.insert(out_.end(), begin, begin + size);
    }
    void u32(std::uint32_t value) { bytes(&value, sizeof value); }
    void f32(float value) { bytes(&value, sizeof value); }
    const std::vector<char> &data() const { return out_; }

  private:
    std::vector<char> out_;
};

std::vector<float> triangle_positions(float y) { return {0, y, 0, 10, y, 0, 0, y, 10}; }

// A zlib stream of stored (uncompressed) deflate blocks: valid for any
// inflater, and simple to write without a compressor.
std::vector<char> zlib_stored(const std::vector<char> &data) {
    std::vector<char> out = {char(0x78), char(0x01)};
    std::size_t at = 0;
    do {
        const std::size_t size = std::min<std::size_t>(data.size() - at, 65535);
        const bool last = at + size == data.size();
        out.push_back(char(last ? 1 : 0));
        const std::uint16_t length = std::uint16_t(size), inverse = std::uint16_t(~length);
        out.insert(out.end(), {char(length & 0xff), char(length >> 8), char(inverse & 0xff),
                               char(inverse >> 8)});
        out.insert(out.end(), data.begin() + std::ptrdiff_t(at),
                   data.begin() + std::ptrdiff_t(at + size));
        at += size;
    } while (at < data.size());
    std::uint32_t a = 1, b = 0;
    for (char byte : data) {
        a = (a + std::uint8_t(byte)) % 65521;
        b = (b + a) % 65521;
    }
    const std::uint32_t adler = (b << 16) | a;
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(char((adler >> shift) & 0xff));
    return out;
}

std::string write_sidecar(const std::string &file_name, const std::vector<SidecarModel> &models,
                          bool truncate = false, std::uint32_t declared_bytes = 0) {
    Writer writer;
    writer.bytes("CCTDTL04", 8);
    writer.u32(std::uint32_t(models.size()));
    for (const auto &model : models) {
        char name[32] = {};
        model.name.copy(name, sizeof name - 1);
        writer.bytes(name, sizeof name);
        writer.u32(3); // source vertices
        writer.u32(1); // source polygons
        for (float value : triangle_positions(model.y))
            writer.f32(value);
        Writer mesh;
        mesh.u32(3); // refined positions
        auto refined = triangle_positions(model.y);
        if (model.bad_bits)
            std::memcpy(&refined[std::size_t(model.bad_axis)], &model.bad_bits, sizeof(float));
        for (float value : refined)
            mesh.f32(value);
        mesh.u32(1); // normals
        for (float value : {0.f, 1.f, 0.f})
            mesh.f32(value);
        mesh.u32(model.triangles);
        mesh.u32(1); // carved
        for (std::uint32_t triangle = 0; triangle < model.triangles; ++triangle)
            for (std::uint32_t corner = 0; corner < 3; ++corner) {
                mesh.u32(corner);
                mesh.u32(0);
                for (float value : {0.f, 0.f, 255.f, 255.f, 255.f})
                    mesh.f32(value);
            }
        const auto packed = zlib_stored(mesh.data());
        writer.u32(std::uint32_t(packed.size()));
        writer.u32(declared_bytes ? declared_bytes : std::uint32_t(mesh.data().size()));
        writer.bytes(packed.data(), packed.size());
    }
    const auto path = (std::filesystem::temp_directory_path() / file_name).string();
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const auto &data = writer.data();
    file.write(data.data(), std::streamsize(truncate ? data.size() - 4 : data.size()));
    return path;
}

// Looks a model up, then waits for its sidecar to load, as the game would
// over a few frames. The mesh, or nullptr.
std::shared_ptr<const cc::geometry::DetailMesh> find_loaded(const TerrainDetail &detail,
                                                            const char *name,
                                                            const std::vector<float> &positions,
                                                            std::uint32_t polygons = 1) {
    const auto slot =
        detail.find(name, positions.data(), std::uint32_t(positions.size() / 3), polygons);
    detail.wait_until_idle();
    return slot ? slot->mesh() : nullptr;
}

bool throws(const std::vector<std::string> &paths) {
    try {
        TerrainDetail::load(paths);
    } catch (const std::runtime_error &) {
        return true;
    }
    return false;
}

void same_name_in_one_world() {
    const auto first = write_sidecar("cc-terrain-detail-one.bin", {{"g0001", 0, 2}});
    std::vector<std::string> errors;
    const auto detail = TerrainDetail::load({first}, [&](bool error, const std::string &message) {
        if (error)
            errors.push_back(message);
    });
    check(detail.file_count() == 1 && detail.model_count() == 1, "sidecar is read");

    // Node 17 at height 0 matches.
    const auto first_world = triangle_positions(0);
    const auto slot = detail.find("g0001", first_world.data(), 3, 1, 17);
    detail.wait_until_idle();
    check(slot && slot->mesh() && slot->mesh()->polygons[0].size() == 2 * 3,
          "the matching operation's mesh is chosen");
    check(detail.slots()[0]->matched, "the drawn operation's model is matched");

    // An unrelated node of the same name, 23, at height 99.
    const auto other_world = triangle_positions(99);
    check(!detail.find("g0001", other_world.data(), 3, 1, 23), "an unknown model draws original");
    check(detail.slots()[0]->matched, "an unrelated node cannot clear the matched shadow");

    // Node 17 again, changed (a crater).
    check(!detail.find("g0001", other_world.data(), 3, 1, 17),
          "a changed owner draws original terrain");
    check(!detail.slots()[0]->matched, "the changed owner retires its shadow");
    check(errors.empty(), "no errors in one world");
}

void same_name_in_two_operations() {
    // g0001 is in both worlds, at different heights; g0002 only in the first.
    const auto first =
        write_sidecar("cc-terrain-detail-c1.bin", {{"g0001", 0, 2}, {"g0002", 5, 1}});
    const auto second = write_sidecar("cc-terrain-detail-c2.bin", {{"g0001", 50, 4}});
    std::vector<std::string> errors;
    const auto detail =
        TerrainDetail::load({first, second}, [&](bool error, const std::string &message) {
            if (error)
                errors.push_back(message);
        });
    check(detail.file_count() == 2 && detail.model_count() == 3, "both sidecars are read");
    for (const auto &slot : detail.slots())
        check(!slot->mesh(), "no mesh is loaded before a model is drawn");

    // The second operation's g0001 is drawn: its positions pick the second file.
    const auto second_world = triangle_positions(50);
    const auto pending = detail.find("g0001", second_world.data(), 3, 1);
    check(pending != nullptr, "the drawn model is matched at once");
    detail.wait_until_idle();
    const auto mesh = pending->mesh();
    check(mesh && mesh->polygons[0].size() == 4 * 3, "the matching operation's mesh is chosen");
    check(!detail.slots()[0]->matched && detail.slots()[2]->matched,
          "only the drawn operation's model is matched");
    check(!detail.slots()[0]->mesh() && !detail.slots()[1]->mesh(),
          "the other operation's meshes stay unloaded");

    // Back to the first world: its file loads and the second one's is released.
    const auto first_world = triangle_positions(0);
    const auto first_mesh = find_loaded(detail, "g0001", first_world);
    check(first_mesh && first_mesh->polygons[0].size() == 2 * 3, "the first operation is chosen");
    check(detail.slots()[0]->matched && !detail.slots()[2]->matched,
          "switching worlds moves the match");
    check(!detail.slots()[2]->mesh(), "the previous operation's meshes are released");
    check(detail.slots()[1]->mesh() != nullptr, "the whole matching file is loaded");

    // A model that matches no sidecar (a crater cut it, or a third world).
    const auto other_world = triangle_positions(99);
    check(!find_loaded(detail, "g0001", other_world), "an unknown model draws original");
    check(!detail.slots()[0]->matched && !detail.slots()[2]->matched,
          "an unmatched model casts no shadow");
    check(!find_loaded(detail, "g0001", first_world, 2),
          "a different polygon count draws original");
    check(!find_loaded(detail, "g9999", first_world), "an unknown name draws original");
    check(errors.empty(), "no errors while switching worlds");
}

void a_file_broken_after_startup_draws_original() {
    const auto path = write_sidecar("cc-terrain-detail-broken.bin", {{"g0001", 0, 1}});
    std::vector<std::string> errors;
    const auto detail = TerrainDetail::load({path}, [&](bool error, const std::string &message) {
        if (error)
            errors.push_back(message);
    });
    write_sidecar("cc-terrain-detail-broken.bin", {{"g0001", 0, 1}}, true);
    const auto world = triangle_positions(0);
    check(!find_loaded(detail, "g0001", world), "a broken file draws the original terrain");
    check(errors.size() == 1, "a broken file is reported as an error");
    check(!find_loaded(detail, "g0001", world) && errors.size() == 1,
          "a broken file is not read again");
}

void a_file_rewritten_after_startup_draws_original() {
    // Valid, but one model fewer and different refined triangles: nothing of
    // the new file may be mixed with what startup checked.
    const auto path =
        write_sidecar("cc-terrain-detail-rewritten.bin", {{"g0001", 0, 1}, {"g0002", 5, 1}});
    std::vector<std::string> errors;
    const auto detail = TerrainDetail::load({path}, [&](bool error, const std::string &message) {
        if (error)
            errors.push_back(message);
    });
    write_sidecar("cc-terrain-detail-rewritten.bin", {{"g0001", 0, 3}});
    const auto world = triangle_positions(0);
    check(!find_loaded(detail, "g0001", world), "a rewritten file draws the original terrain");
    check(errors.size() == 1, "a rewritten file is reported as an error");
    for (const auto &slot : detail.slots())
        check(!slot->mesh(), "no mesh of a rewritten file is published");
}

void a_mesh_corrupted_in_place_draws_original() {
    // Same size and write time, so only the full read can tell: a byte of the
    // compressed mesh changes, which the startup header check does not read
    // and the mesh's zlib checksum catches.
    const auto path = write_sidecar("cc-terrain-detail-corrupt.bin", {{"g0001", 0, 1}});
    std::vector<std::string> errors;
    const auto detail = TerrainDetail::load({path}, [&](bool error, const std::string &message) {
        if (error)
            errors.push_back(message);
    });
    const auto written = std::filesystem::last_write_time(path);
    {
        // Header 8 + count 4 + name 32 + counts 8 + source positions 36 +
        // mesh sizes 8 + zlib header 2 + stored block header 5 + position
        // count 4: the first refined position.
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(8 + 4 + 32 + 8 + 36 + 8 + 2 + 5 + 4);
        const std::uint32_t not_a_number = 0x7fc00000;
        file.write(reinterpret_cast<const char *>(&not_a_number), sizeof not_a_number);
    }
    std::filesystem::last_write_time(path, written);
    const auto world = triangle_positions(0);
    check(!find_loaded(detail, "g0001", world), "a corrupted mesh draws the original terrain");
    check(errors.size() == 1, "a corrupted mesh is reported as an error");
}

void a_coordinate_out_of_tile_range_draws_original() {
    // A refined coordinate that is NaN or too large for a shadow tile index,
    // in an otherwise valid file: the full check refuses the file.
    for (std::uint32_t bits : {0x7fc00000u, 0x7f7fffffu, 0xff7fffffu}) {
        for (int axis : {0, 2}) {
            const auto path = write_sidecar("cc-terrain-detail-range.bin", {{"g0001", 0, 1, bits, axis}});
            std::vector<std::string> errors;
            const auto detail = TerrainDetail::load({path}, [&](bool error, const std::string &message) {
                if (error)
                    errors.push_back(message);
            });
            const auto world = triangle_positions(0);
            check(!find_loaded(detail, "g0001", world),
                  "a coordinate out of range draws the original terrain");
            check(errors.size() == 1, "a coordinate out of range is reported as an error");
            for (const auto &slot : detail.slots())
                check(!slot->mesh(), "no mesh with a coordinate out of range is published");
        }
    }
}

void prefetch_loads_the_world_before_any_draw() {
    // The world's models, as a loaded mission has them: only their contents
    // pick the sidecar, and nothing is drawn yet.
    const auto first =
        write_sidecar("cc-terrain-detail-p1.bin", {{"g0001", 0, 2}, {"g0002", 5, 1}});
    const auto second = write_sidecar("cc-terrain-detail-p2.bin", {{"g0001", 50, 4}});
    const auto detail = TerrainDetail::load({first, second});
    const auto unrelated = triangle_positions(77);
    const auto second_world = triangle_positions(50);
    detail.prefetch({{unrelated.data(), 3, 1}, {second_world.data(), 3, 1}});
    detail.wait_until_idle();
    check(!detail.slots()[0]->mesh() && !detail.slots()[1]->mesh(),
          "prefetch leaves other worlds unloaded");
    const auto mesh = detail.slots()[2]->mesh();
    check(mesh && mesh->polygons[0].size() == 4 * 3, "prefetch loads the world's sidecar");
    check(mesh && !mesh->shadow_tiles.empty(), "shadow tiles are cut on the loading thread");
    check(!detail.slots()[2]->matched, "a prefetched model casts no shadow until it is drawn");
    // The same world loaded again (a restart): its drawn model stops
    // matching until drawn again, and its meshes stay.
    check(detail.find("g0001", second_world.data(), 3, 1, 41) != nullptr, "the model is drawn");
    detail.prefetch({{second_world.data(), 3, 1}});
    detail.wait_until_idle();
    check(!detail.slots()[2]->matched, "a reloaded world casts nothing until drawn again");
    check(detail.slots()[2]->mesh() == mesh, "a reloaded world keeps its meshes");

    // A world no sidecar covers: nothing of the previous world may cast
    // shadows there, whatever node addresses the new world has.
    check(detail.find("g0001", second_world.data(), 3, 1, 41) != nullptr, "drawn again");
    detail.prefetch({{unrelated.data(), 3, 1}});
    detail.wait_until_idle();
    for (const auto &slot : detail.slots())
        check(!slot->matched && !slot->mesh(), "an uncovered world releases every sidecar");
}

void a_world_switch_during_a_load_publishes_only_the_new_world() {
    // Several models per file so the first load is still running (or still
    // queued) when the second world is drawn.
    std::vector<SidecarModel> first_models, second_models;
    for (int index = 0; index < 200; ++index) {
        first_models.push_back({"g" + std::to_string(1000 + index), float(index), 200});
        second_models.push_back({"g" + std::to_string(1000 + index), float(500 + index), 200});
    }
    const auto first = write_sidecar("cc-terrain-detail-s1.bin", first_models);
    const auto second = write_sidecar("cc-terrain-detail-s2.bin", second_models);
    for (int round = 0; round < 5; ++round) {
        const auto detail = TerrainDetail::load({first, second});
        const auto first_world = triangle_positions(0);
        const auto second_world = triangle_positions(500);
        detail.find("g1000", first_world.data(), 3, 1);
        detail.find("g1000", second_world.data(), 3, 1);
        detail.wait_until_idle();
        bool first_published = false, second_complete = true;
        for (std::size_t index = 0; index < detail.slots().size(); ++index) {
            const bool loaded = detail.slots()[index]->mesh() != nullptr;
            if (index < first_models.size())
                first_published = first_published || loaded;
            else
                second_complete = second_complete && loaded;
        }
        check(!first_published, "a world left during its load publishes nothing");
        check(second_complete, "the world switched to loads whole");
    }
}

void destruction_during_a_load_stops_the_thread() {
    std::vector<SidecarModel> models;
    for (int index = 0; index < 200; ++index)
        models.push_back({"g" + std::to_string(2000 + index), float(index), 200});
    const auto path = write_sidecar("cc-terrain-detail-stop.bin", models);
    const auto world = triangle_positions(0);
    for (int round = 0; round < 10; ++round) {
        const auto detail = TerrainDetail::load({path});
        detail.find("g2000", world.data(), 3, 1);
        // Destroyed at once, mid-load: the destructor stops and joins.
    }
    check(true, "destroying a loading TerrainDetail returns");
}

void reports_finish_before_idle() {
    // wait_until_idle returns only once the loading thread's report is made,
    // even a slow one.
    const auto path = write_sidecar("cc-terrain-detail-slow.bin", {{"g0001", 0, 1}});
    std::vector<std::string> messages;
    const auto detail = TerrainDetail::load({path}, [&](bool, const std::string &message) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        messages.push_back(message);
    });
    const auto world = triangle_positions(0);
    check(find_loaded(detail, "g0001", world) != nullptr, "the slow-reporting file loads");
    check(messages.size() == 1, "the report is made before the thread is idle");
}

void bad_files_are_refused_at_startup() {
    std::vector<SidecarModel> models = {{"g1", 0}, {"g2", 0}, {"g3", 0}, {"g4", 0}};
    check(!throws({write_sidecar("cc-limit.bin", models, false, 256u << 20)}), "exact mesh budget allowed");
    models.push_back({"g5", 0});
    check(throws({write_sidecar("cc-over.bin", models, false, 256u << 20)}), "aggregate mesh budget enforced");
    const auto duplicate = write_sidecar("cc-terrain-detail-dup.bin", {{"g0001", 0}, {"g0001", 1}});
    check(throws({duplicate}), "a name twice in one file is refused");
    const auto good = write_sidecar("cc-terrain-detail-good.bin", {{"g0001", 0}});
    check(throws({good, good}), "the same file twice is refused");
    const auto truncated = write_sidecar("cc-terrain-detail-short.bin", {{"g0001", 0}}, true);
    check(throws({truncated}), "a truncated file is refused");
    check(throws({(std::filesystem::temp_directory_path() / "cc-no-such-file.bin").string()}),
          "a missing file is refused");
}

void shadow_tiles_split_large_tiles() {
    cc::geometry::DetailMesh mesh;
    mesh.positions = triangle_positions(0);
    mesh.normals = {0, 1, 0};
    mesh.polygons.resize(1);
    mesh.carved = {1};
    for (int triangle = 0; triangle < 5; ++triangle)
        for (std::uint32_t corner = 0; corner < 3; ++corner)
            mesh.polygons[0].push_back({corner, 0});
    // Five triangles in one 40 m tile, at most two triangles (7 corners,
    // rounded down to 6) per piece: three pieces.
    const auto tiles = cc::geometry::shadow_tiles(mesh, 40.0, 7);
    check(tiles.size() == 3, "a full tile is split into pieces");
    std::size_t corners = 0;
    for (const auto &tile : tiles)
        corners += tile.corners.size();
    check(corners == 15, "every corner is in a piece");
    check(tiles[0].radius > 7.0f && tiles[0].radius < 7.1f, "radius reaches the farthest corner");
}

} // namespace

int main() {
    same_name_in_one_world();
    same_name_in_two_operations();
    a_file_broken_after_startup_draws_original();
    a_file_rewritten_after_startup_draws_original();
    a_mesh_corrupted_in_place_draws_original();
    a_coordinate_out_of_tile_range_draws_original();
    prefetch_loads_the_world_before_any_draw();
    reports_finish_before_idle();
    a_world_switch_during_a_load_publishes_only_the_new_world();
    destruction_during_a_load_stops_the_thread();
    bad_files_are_refused_at_startup();
    shadow_tiles_split_large_tiles();
    if (failures) {
        std::printf("%d terrain detail checks failed\n", failures);
        return 1;
    }
    std::printf("terrain detail checks passed\n");
    return 0;
}
