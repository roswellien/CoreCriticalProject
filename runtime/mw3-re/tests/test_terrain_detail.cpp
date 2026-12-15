// Ours (#1011): draw-only terrain sidecars, one per operation world.
//
// Node names such as g0012 repeat in every operation world, so the runtime
// loads several sidecars and lets the model's original positions pick which
// one draws. These checks write small sidecars in the CCTDTL03 layout
// (games/mw3/mod-tools/editor/core/terrain_detail.py) and need no game data.

#include "frontend/core_critical/renderer/geometry/terrain_detail.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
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

std::string write_sidecar(const std::string &file_name, const std::vector<SidecarModel> &models,
                          bool truncate = false) {
    Writer writer;
    writer.bytes("CCTDTL03", 8);
    writer.u32(std::uint32_t(models.size()));
    for (const auto &model : models) {
        char name[32] = {};
        model.name.copy(name, sizeof name - 1);
        writer.bytes(name, sizeof name);
        writer.u32(3); // source vertices
        writer.u32(1); // source polygons
        for (float value : triangle_positions(model.y))
            writer.f32(value);
        writer.u32(3); // refined positions
        for (float value : triangle_positions(model.y))
            writer.f32(value);
        writer.u32(1); // normals
        for (float value : {0.f, 1.f, 0.f})
            writer.f32(value);
        writer.u32(model.triangles);
        writer.u32(1); // carved
        for (std::uint32_t triangle = 0; triangle < model.triangles; ++triangle)
            for (std::uint32_t corner = 0; corner < 3; ++corner) {
                writer.u32(corner);
                writer.u32(0);
                for (float value : {0.f, 0.f, 255.f, 255.f, 255.f})
                    writer.f32(value);
            }
    }
    const auto path = (std::filesystem::temp_directory_path() / file_name).string();
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const auto &data = writer.data();
    file.write(data.data(), std::streamsize(truncate ? data.size() - 4 : data.size()));
    return path;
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
    const auto first = write_sidecar("cc-terrain-detail-c1.bin", {{"g0001", 0, 2}});
    std::vector<std::string> errors;
    const auto detail = TerrainDetail::load({first}, [&](bool error, const std::string &message) {
        if (error)
            errors.push_back(message);
    });
    check(detail.file_count() == 1 && detail.model_count() == 1, "sidecar is read");

    // Match node_id 17 at height 0
    const auto first_world = triangle_positions(0);
    const auto mesh1 = detail.find("g0001", first_world.data(), 3, 1, 17);
    check(mesh1 && mesh1->polygons[0].size() == 2 * 3, "the matching operation's mesh is chosen");
    check(detail.slots()[0]->matched, "the drawn operation's model is matched");

    // Lookup unrelated node_id 23 at height 99
    const auto other_world = triangle_positions(99);
    const auto mesh2 = detail.find("g0001", other_world.data(), 3, 1, 23);
    check(!mesh2, "an unknown model draws original");
    check(detail.slots()[0]->matched, "an unrelated node cannot clear the matched shadow");

    // Lookup changed 17
    const auto mesh3 = detail.find("g0001", other_world.data(), 3, 1, 17);
    check(!mesh3, "a changed owner draws original terrain");
    check(!detail.slots()[0]->matched, "the changed owner retires its shadow");
    check(errors.empty(), "no errors while switching worlds");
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
    const auto mesh = detail.find("g0001", second_world.data(), 3, 1);
    check(mesh && mesh->polygons[0].size() == 4 * 3, "the matching operation's mesh is chosen");
    check(!detail.slots()[0]->matched && detail.slots()[2]->matched,
          "only the drawn operation's model is matched");
    check(!detail.slots()[0]->mesh() && !detail.slots()[1]->mesh(),
          "the other operation's meshes stay unloaded");

    // Back to the first world: its file loads and the second one's is released.
    const auto first_world = triangle_positions(0);
    const auto first_mesh = detail.find("g0001", first_world.data(), 3, 1);
    check(first_mesh && first_mesh->polygons[0].size() == 2 * 3, "the first operation is chosen");
    check(detail.slots()[0]->matched && !detail.slots()[2]->matched,
          "switching worlds moves the match");
    check(!detail.slots()[2]->mesh(), "the previous operation's meshes are released");
    check(detail.slots()[1]->mesh() != nullptr, "the whole matching file is loaded");

    // A model that matches no sidecar (a crater cut it, or a third world).
    const auto other_world = triangle_positions(99);
    check(!detail.find("g0001", other_world.data(), 3, 1), "an unknown model draws original");
    check(!detail.slots()[0]->matched && !detail.slots()[2]->matched,
          "an unmatched model casts no shadow");
    check(!detail.find("g0001", first_world.data(), 3, 2),
          "a different polygon count draws original");
    check(!detail.find("g9999", first_world.data(), 3, 1), "an unknown name draws original");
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
    check(!detail.find("g0001", world.data(), 3, 1), "a broken file draws the original terrain");
    check(errors.size() == 1, "a broken file is reported as an error");
    check(!detail.find("g0001", world.data(), 3, 1) && errors.size() == 1,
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
    check(!detail.find("g0001", world.data(), 3, 1), "a rewritten file draws the original terrain");
    check(errors.size() == 1, "a rewritten file is reported as an error");
    for (const auto &slot : detail.slots())
        check(!slot->mesh(), "no mesh of a rewritten file is published");
}

void a_mesh_corrupted_in_place_draws_original() {
    for (std::uint32_t bits : {0x7fc00000u, 0x7f7fffffu, 0xff7fffffu}) {
        for (int offset : {0, 8}) {
            // Same size and write time, so only the full read can tell: a refined
            // coordinate becomes NaN or too large for a shadow tile index.
            const auto path = write_sidecar("cc-terrain-detail-corrupt.bin", {{"g0001", 0, 1}});
            std::vector<std::string> errors;
            const auto detail = TerrainDetail::load({path}, [&](bool error, const std::string &message) {
                if (error)
                    errors.push_back(message);
            });
            const auto written = std::filesystem::last_write_time(path);
            {
                // Header 8 + count 4 + name 32 + counts 8 + source positions 36 +
                // position count 4: the first refined position.
                std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
                file.seekp(8 + 4 + 32 + 8 + 36 + 4 + offset);
                file.write(reinterpret_cast<const char *>(&bits), sizeof bits);
            }
            std::filesystem::last_write_time(path, written);
            const auto world = triangle_positions(0);
            check(!detail.find("g0001", world.data(), 3, 1), "a corrupted mesh draws the original terrain");
            check(errors.size() == 1, "a corrupted mesh is reported as an error");
            for (const auto &slot : detail.slots())
                check(!slot->mesh(), "no corrupted mesh is published");
        }
    }
}

void bad_files_are_refused_at_startup() {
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
        corners += tile.corners.size() / 3;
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
    bad_files_are_refused_at_startup();
    shadow_tiles_split_large_tiles();
    if (failures) {
        std::printf("%d terrain detail checks failed\n", failures);
        return 1;
    }
    std::printf("terrain detail checks passed\n");
    return 0;
}
