#include "check.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann-json/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "gamez/zclass/cls_mechlib_json.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsiscript/si_script_json.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zutil/zutl_zar.h"
#include "mech3/patch_import.h"
#include "upgrades/mods/mech_donor_export.h"
#include "upgrades/mods/content_io.h"

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

struct Bytes {
    std::string data;
    Bytes &u32(uint32_t v) {
        data.append(reinterpret_cast<const char *>(&v), 4);
        return *this;
    }
    Bytes &i32(int32_t v) { return u32(static_cast<uint32_t>(v)); }
    Bytes &f32(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        return u32(bits);
    }
    Bytes &zint(int32_t v) { return u32(zrdr::Int).i32(v); }
    Bytes &zflt(float v) { return u32(zrdr::Float).f32(v); }
    Bytes &zstr(const std::string &s) {
        u32(zrdr::String).u32(static_cast<uint32_t>(s.size()));
        data += s;
        return *this;
    }
    Bytes &zlist(uint32_t items) { return u32(zrdr::List).u32(items + 1); }
};

std::string build_zbd(const std::vector<std::pair<std::string, std::string>> &members,
                      uint32_t version = 1) {
    std::string blob;
    std::vector<zutl_zar::Entry> entries;
    entries.reserve(members.size());
    for (const auto &[name, body] : members) {
        zutl_zar::Entry e{};
        e.start = static_cast<uint32_t>(blob.size());
        e.length = static_cast<uint32_t>(body.size());
        std::strncpy(e.name, name.c_str(), sizeof(e.name) - 1);
        entries.push_back(e);
        blob += body;
    }
    blob.append(reinterpret_cast<const char *>(entries.data()),
                entries.size() * sizeof(zutl_zar::Entry));
    blob += Bytes().u32(version).u32(static_cast<uint32_t>(entries.size())).data;
    return blob;
}

void write_file_bytes(const fs::path &path, const std::string &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string read_file_bytes(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Authored controller JSON covering hierarchy, RTS/Initial/Matrix transforms,
// negative zero via `signs`, polygons with/without normals/UVs/vertex colors,
// zone sets, and flags.
std::string authored_controller_json(const std::string &root_name, float offset_z) {
    Json doc = {
        {"nodes",
         Json::array({
             {{"name", root_name},
              {"flags", {{"active", true}, {"bbox_child", true}, {"tree_valid", true}}},
              {"update_flags", 3},
              {"zone_id", -1},
              {"model_index", 0},
              {"area_partition", {{"x", 2}, {"z", -3}}},
              {"virtual_partition", nullptr},
              {"active_bbox", "Child"},
              {"parent_indices", Json::array()},
              {"child_indices", Json::array({1, 2})},
              {"node_bbox",
               {{"a", {{"x", -1.0}, {"y", 0.0}, {"z", -1.0}}},
                {"b", {{"x", 1.0}, {"y", 2.0}, {"z", 1.0}}}}},
              {"model_bbox",
               {{"a", {{"x", -0.5}, {"y", 0.0}, {"z", -0.5}}},
                {"b", {{"x", 0.5}, {"y", 1.0}, {"z", 0.5}}}}},
              {"child_bbox",
               {{"a", {{"x", -1.0}, {"y", 0.0}, {"z", -1.0}}},
                {"b", {{"x", 1.0}, {"y", 2.0}, {"z", 1.0}}}}},
              {"field192", 11},
              {"field196", 22},
              {"field200", 33},
              {"field204", 44},
              {"data",
               {{"Object3d",
                 {{"opacity", 0.75},
                  {"color", {{"r", 0.25}, {"g", 0.5}, {"b", 0.75}}},
                  {"unk", 0.5},
                  // Negative zero bits on m[1] (bit 1) and rot[0] (bit 12).
                  {"signs", (1u << 1) | (1u << 12)},
                  {"transform",
                   {{"RotateTranslateScale",
                     {{"rotate", {{"x", -0.0}, {"y", 0.25}, {"z", 0.0}}},
                      {"translate", {{"x", 0.0}, {"y", 1.25}, {"z", offset_z}}},
                      {"scale", {{"x", 1.0}, {"y", 1.0}, {"z", 1.0}}},
                      {"original",
                       {{"r00", 1.0},
                        {"r01", -0.0},
                        {"r02", 0.0},
                        {"r10", 0.0},
                        {"r11", 1.0},
                        {"r12", 0.0},
                        {"r20", 0.0},
                        {"r21", 0.0},
                        {"r22", 1.0},
                        {"r30", 0.0},
                        {"r31", 1.25},
                        {"r32", offset_z}}}}}}}}}}},
              {"data_ptr", 1},
              {"parent_array_ptr", 0},
              {"child_array_ptr", 2},
              {"index", 1}},
             {{"name", "torso"},
              {"flags", {{"active", true}, {"bbox_node", true}}},
              {"update_flags", 0},
              {"zone_id", 0},
              {"model_index", nullptr},
              {"area_partition", nullptr},
              {"virtual_partition", nullptr},
              {"active_bbox", "Node"},
              {"parent_indices", Json::array({0})},
              {"child_indices", Json::array()},
              {"node_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"model_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"child_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"field192", 0},
              {"field196", 0},
              {"field200", 0},
              {"field204", 0},
              {"data",
               {{"Object3d",
                 {{"opacity", nullptr},
                  {"color", nullptr},
                  {"unk", 0.0},
                  {"signs", (1u << 9) | (1u << 13)},
                  {"transform", "Initial"}}}}},
              {"data_ptr", 3},
              {"parent_array_ptr", 4},
              {"child_array_ptr", 0},
              {"index", 0}},
             {{"name", "larm"},
              {"flags", {{"active", true}, {"bbox_node", true}}},
              {"update_flags", 0},
              {"zone_id", 1},
              {"model_index", nullptr},
              {"area_partition", nullptr},
              {"virtual_partition", nullptr},
              {"active_bbox", "Node"},
              {"parent_indices", Json::array({0})},
              {"child_indices", Json::array()},
              {"node_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"model_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"child_bbox",
               {{"a", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}},
                {"b", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}}}}},
              {"field192", 0},
              {"field196", 0},
              {"field200", 0},
              {"field204", 0},
              {"data",
               {{"Object3d",
                 {{"opacity", nullptr},
                  {"color", nullptr},
                  {"unk", 0.0},
                  {"signs", 0},
                  {"transform",
                   {{"Matrix",
                     {{"r00", 1.0},
                      {"r01", 0.0},
                      {"r02", 0.0},
                      {"r10", 0.0},
                      {"r11", 1.0},
                      {"r12", 0.0},
                      {"r20", 0.0},
                      {"r21", 0.0},
                      {"r22", 1.0},
                      {"r30", -1.5},
                      {"r31", 2.0},
                      {"r32", 0.25}}}}}}}}},
              {"data_ptr", 5},
              {"parent_array_ptr", 6},
              {"child_array_ptr", 0},
              {"index", 0}},
         })},
        {"models",
         Json::array({
             {{"model_type", "Default"},
              {"facade_mode", "CylindricalY"},
              {"flags", {{"lighting", true}, {"fog", true}}},
              {"parent_count", 1},
              {"vertices",
               Json::array({{{"x", 0.0}, {"y", 0.0}, {"z", 0.0}},
                            {{"x", 1.0}, {"y", 0.0}, {"z", 0.0}},
                            {{"x", 0.0}, {"y", 1.0}, {"z", 0.0}},
                            {{"x", 1.0}, {"y", 1.0}, {"z", -0.0}}})},
              {"normals",
               Json::array({{{"x", 0.0}, {"y", 0.0}, {"z", 1.0}},
                            {{"x", 0.0}, {"y", 0.0}, {"z", -1.0}}})},
              {"morphs", Json::array({{{"x", 0.0}, {"y", 0.125}, {"z", 0.0}}})},
              {"lights", Json::array()},
              {"texture_scroll", {{"u", 0.25}, {"v", -0.5}}},
              {"bbox_mid", {{"x", 0.5}, {"y", 0.5}, {"z", 0.0}}},
              {"bbox_diag", 0.75},
              {"polygons_ptr", 10},
              {"vertices_ptr", 11},
              {"normals_ptr", 12},
              {"lights_ptr", 0},
              {"morphs_ptr", 13},
              {"polygons",
               Json::array({
                   {{"flags", {{"show_backface", true}}},
                    {"priority", 3},
                    {"zone_set", Json::array({0, -1})},
                    {"vertex_indices", Json::array({0, 1, 2})},
                    {"normal_indices", Json::array({0, 0, 1})},
                    {"vertex_colors",
                     Json::array({{{"r", 255.0}, {"g", 128.0}, {"b", 0.0}},
                                  {{"r", 0.0}, {"g", 255.0}, {"b", 128.0}},
                                  {{"r", 128.0}, {"g", 0.0}, {"b", 255.0}}})},
                    {"materials",
                     Json::array({{{"material_index", 4},
                                   {"uv_coords",
                                    Json::array({{{"u", 0.0}, {"v", 0.0}},
                                                 {{"u", 1.0}, {"v", 0.0}},
                                                 {{"u", 0.5}, {"v", 1.0}}})}}})},
                    {"vertex_indices_ptr", 20},
                    {"normal_indices_ptr", 21},
                    {"uvs_ptr", 22},
                    {"vertex_colors_ptr", 23},
                    {"matl_refs_ptr", 0}},
                   {{"flags", {{"tri_strip", true}}},
                    {"priority", -2},
                    {"zone_set", Json::array()},
                    {"vertex_indices", Json::array({1, 2, 3})},
                    {"normal_indices", nullptr},
                    {"vertex_colors", Json::array()},
                    {"materials",
                     Json::array({{{"material_index", 0}, {"uv_coords", nullptr}}})},
                    {"vertex_indices_ptr", 30},
                    {"normal_indices_ptr", 0},
                    {"uvs_ptr", 0},
                    {"vertex_colors_ptr", 0},
                    {"matl_refs_ptr", 0}},
               })}},
         })},
    };
    return doc.dump();
}

std::vector<uint8_t> authored_motion_bytes(float loop_time, float hip_y) {
    Json doc = {
        {"loop_time", loop_time},
        {"frame_count", 2},
        {"parts",
         Json::array({
             {{"name", "hip"},
              {"frames",
               Json::array({
                   {{"translation", {{"x", 0.0}, {"y", hip_y}, {"z", 0.0}}},
                    {"rotation", {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}, {"w", 1.0}}}},
                   {{"translation", {{"x", 0.0}, {"y", hip_y + 0.5}, {"z", 0.25}}},
                    {"rotation", {{"x", 0.0}, {"y", 0.25}, {"z", 0.0}, {"w", 0.9682458}}}},
               })}},
         })},
    };
    std::vector<uint8_t> bytes;
    std::string why;
    EXPECT(zsis::motion_from_json(doc.dump(), &bytes, &why));
    return bytes;
}

std::string authored_dfn_bytes() {
    // ("version" (2) "chicken" (0) "camera" ("attach" ("desired_pos" (0.0 1.5 0.25)))
    //  "skins" ("default" ()) "configurations" ("Prime" ())
    //  "animations" ("canned" ("eject" ("ej_fx"))
    //                "motion" ("walk" ("anim" "thor_walk_override"))))
    Bytes b;
    b.zlist(14)
        .zstr("version").zlist(1).zint(2)
        .zstr("chicken").zlist(1).zint(0)
        .zstr("camera").zlist(2).zstr("attach").zlist(2).zstr("desired_pos").zlist(3).zflt(0.0f).zflt(1.5f).zflt(0.25f)
        .zstr("skins").zlist(2).zstr("default").zlist(0)
        .zstr("configurations").zlist(2).zstr("Prime").zlist(0)
        .zstr("animations").zlist(4)
            .zstr("canned").zlist(2).zstr("eject").zlist(1).zstr("ej_fx")
            .zstr("motion").zlist(2).zstr("walk").zlist(2).zstr("anim").zstr("thor_walk_override")
        .zstr("firepoints").zlist(2).zstr("MuzzleA").zlist(0);
    return b.data;
}

struct FixtureStock {
    fs::path root;
    fs::path stock;
    fs::path runtime_exe;

    explicit FixtureStock(const std::string &tag, bool duplicate_motion = false,
                          uint32_t mechlib_version = 27) {
        root = fs::path(MW3_TEST_TMP) / ("donor-export-" + tag);
        std::error_code ec;
        fs::remove_all(root, ec);
        stock = root / "stock";
        runtime_exe = root / "mw3_fixture.exe";
        write_file_bytes(runtime_exe, "MZ_AUTHORED_FIXTURE_RUNTIME");

        std::vector<uint8_t> ctrl0;
        std::vector<uint8_t> ctrl1;
        std::string why;
        auto close = Json::parse(authored_controller_json("mech_thor", 0.0f));
        auto distant = Json::parse(authored_controller_json("mech_thor_1", 1.5f));
        close["nodes"][2]["name"] = "MuzzleA";
        distant["nodes"][2]["name"] = "MuzzleA";
        EXPECT(zcls::mechlib_model_from_json(close.dump(), &ctrl0,
                                             &why));
        EXPECT(zcls::mechlib_model_from_json(distant.dump(), &ctrl1,
                                             &why));

        const std::string reader_zbd = build_zbd({
            {"dfn_thor.zrd", authored_dfn_bytes()},
            // Unrelated garbage entry proves only required bank members are decoded.
            {"unrelated.zrd", std::string("\xff\xff\xff\xff\x01\x02", 6)},
        });
        write_file_bytes(stock / "zbd/reader.zbd", reader_zbd);

        const std::string mechlib_zbd = build_zbd({
            {"version", Bytes().u32(mechlib_version).data},
            {"format", Bytes().u32(1).data},
            {"mech_thor.flt", std::string(reinterpret_cast<const char *>(ctrl0.data()), ctrl0.size())},
            {"mech_thor_1.flt",
             std::string(reinterpret_cast<const char *>(ctrl1.data()), ctrl1.size())},
            {"mech_other.flt", "NOT_A_VALID_MODEL"},
        });
        write_file_bytes(stock / "zbd/mechlib.zbd", mechlib_zbd);

        std::vector<std::pair<std::string, std::string>> motion_members;
        const std::vector<std::pair<std::string, float>> gaits = {
            {"thor_stand", 1.0f},         {"thor_step", 1.5f},
            {"thor_walk_override", 2.0f}, {"thor_trot", 2.5f},
            {"thor_run", 3.0f},           {"thor_limp", 3.5f},
        };
        for (const auto &[name, hip_y] : gaits) {
            const auto bytes = authored_motion_bytes(1.25f, hip_y);
            motion_members.emplace_back(
                name, std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
        }
        if (duplicate_motion) {
            const auto dup = authored_motion_bytes(1.25f, 9.0f);
            motion_members.emplace_back(
                "THOR_STAND", std::string(reinterpret_cast<const char *>(dup.data()), dup.size()));
        }
        motion_members.emplace_back("unused_corrupt_motion", "BAD");
        write_file_bytes(stock / "zbd/motion.zbd", build_zbd(motion_members));
    }
};

bool throws_runtime_error(const std::function<void()> &fn, std::string *message = nullptr) {
    try {
        fn();
    } catch (const std::runtime_error &error) {
        if (message)
            *message = error.what();
        return true;
    }
    return false;
}

} // namespace

TEST(mech_donor_export_controller_byte_roundtrip_and_negative_zero) {
    const std::string authored = authored_controller_json("mech_thor", 0.5f);
    std::vector<uint8_t> bytes1;
    std::string why;
    EXPECT(zcls::mechlib_model_from_json(authored, &bytes1, &why));

    std::string exported_json;
    EXPECT(zcls::mechlib_model_to_json(bytes1.data(), bytes1.size(), &exported_json, &why));

    const Json parsed = Json::parse(exported_json);
    EXPECT(parsed.is_object() && parsed.size() == 2);
    EXPECT(parsed.contains("nodes") && parsed.contains("models"));
    EXPECT(parsed["nodes"].size() == 3 && parsed["models"].size() == 1);
    EXPECT(parsed["nodes"][0]["data"]["Object3d"]["signs"] == ((1u << 1) | (1u << 12)));
    EXPECT(parsed["nodes"][1]["data"]["Object3d"]["signs"] == ((1u << 9) | (1u << 13)));

    std::vector<uint8_t> bytes2;
    EXPECT(zcls::mechlib_model_from_json(exported_json, &bytes2, &why));
    EXPECT(bytes1 == bytes2);

    // Verify negative zero bit pattern 0x80000000 survived in Object3d rot[0] and m[1].
    uint32_t rot0_bits = 0;
    uint32_t m1_bits = 0;
    std::memcpy(&rot0_bits, bytes2.data() + 0xd0 + 24, 4);
    std::memcpy(&m1_bits, bytes2.data() + 0xd0 + 48 + 4, 4);
    EXPECT(rot0_bits == 0x80000000u && m1_bits == 0x80000000u);
}

TEST(mech_donor_export_controller_and_motion_malformed_truncated_trailing_and_limits) {
    std::vector<uint8_t> valid_ctrl;
    std::string why;
    EXPECT(zcls::mechlib_model_from_json(authored_controller_json("mech_thor", 0.0f), &valid_ctrl,
                                         &why));

    std::string out;
    // Truncated member.
    EXPECT(!zcls::mechlib_model_to_json(valid_ctrl.data(), valid_ctrl.size() - 1, &out, &why));
    // Trailing bytes.
    std::vector<uint8_t> trailing = valid_ctrl;
    trailing.push_back(0);
    EXPECT(!zcls::mechlib_model_to_json(trailing.data(), trailing.size(), &out, &why));
    // Nonfinite Object3d unk float (NaN).
    std::vector<uint8_t> nan_ctrl = valid_ctrl;
    const float nan_value = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(nan_ctrl.data() + 0xd0 + 20, &nan_value, 4);
    EXPECT(!zcls::mechlib_model_to_json(nan_ctrl.data(), nan_ctrl.size(), &out, &why));
    // Unsupported node class (cls != 5).
    std::vector<uint8_t> bad_cls = valid_ctrl;
    const uint32_t wrong_cls = 2;
    std::memcpy(bad_cls.data() + 52, &wrong_cls, 4);
    EXPECT(!zcls::mechlib_model_to_json(bad_cls.data(), bad_cls.size(), &out, &why));
    // Unsupported Object3d flag bit.
    std::vector<uint8_t> bad_obj_flags = valid_ctrl;
    const uint32_t unknown_obj_flag = 0x8000u;
    std::memcpy(bad_obj_flags.data() + 0xd0, &unknown_obj_flag, 4);
    EXPECT(!zcls::mechlib_model_to_json(bad_obj_flags.data(), bad_obj_flags.size(), &out, &why));
    // Unsupported node flag bit.
    std::vector<uint8_t> bad_node_flags = valid_ctrl;
    const uint32_t unknown_node_flag = 1u << 31;
    std::memcpy(bad_node_flags.data() + 36, &unknown_node_flag, 4);
    EXPECT(!zcls::mechlib_model_to_json(bad_node_flags.data(), bad_node_flags.size(), &out, &why));
    // Depth > 64 (65 nested nodes).
    std::vector<uint8_t> deep;
    for (int i = 0; i < 65; ++i) {
        std::vector<uint8_t> node(0xd0 + 0x90, 0);
        const std::string nm = "n" + std::to_string(i);
        std::memcpy(node.data(), nm.c_str(), nm.size());
        const uint32_t cls = 5;
        const uint32_t child_count = (i < 64) ? 1u : 0u;
        const uint32_t obj_flags = 0x28u; // unk25 | Initial
        std::memcpy(node.data() + 52, &cls, 4);
        std::memcpy(node.data() + 92, &child_count, 4);
        std::memcpy(node.data() + 0xd0, &obj_flags, 4);
        deep.insert(deep.end(), node.begin(), node.end());
    }
    EXPECT(!zcls::mechlib_model_to_json(deep.data(), deep.size(), &out, &why));

    // Motion serializer: valid roundtrip, nonfinite rejection, truncation, trailing bytes.
    const std::vector<uint8_t> valid_motion = authored_motion_bytes(1.5f, 2.0f);
    std::string motion_json;
    EXPECT(zsis::motion_to_json(valid_motion.data(), valid_motion.size(), &motion_json));
    std::vector<uint8_t> motion_rt;
    EXPECT(zsis::motion_from_json(motion_json, &motion_rt, &why));
    EXPECT(motion_rt == valid_motion);

    // Nonfinite loop_time.
    std::vector<uint8_t> bad_loop = valid_motion;
    std::memcpy(bad_loop.data() + 4, &nan_value, 4);
    EXPECT(!zsis::motion_to_json(bad_loop.data(), bad_loop.size(), &motion_json));

    // Nonfinite frame float (infinite translation x in key 0 and wraparound key).
    std::vector<uint8_t> bad_frame = valid_motion;
    const float inf_value = std::numeric_limits<float>::infinity();
    // Header 24 bytes + part name len (4) + "hip" (3) + flags (4) = 35 bytes.
    std::memcpy(bad_frame.data() + 35, &inf_value, 4);
    std::memcpy(bad_frame.data() + 35 + 2 * 12, &inf_value, 4);
    EXPECT(!zsis::motion_to_json(bad_frame.data(), bad_frame.size(), &motion_json));

    // Truncated and trailing motion bytes.
    EXPECT(!zsis::motion_to_json(valid_motion.data(), valid_motion.size() - 1, &motion_json));
    std::vector<uint8_t> trailing_motion = valid_motion;
    trailing_motion.push_back(0);
    EXPECT(!zsis::motion_to_json(trailing_motion.data(), trailing_motion.size(), &motion_json));
}

TEST(mech_donor_export_authored_archives_end_to_end) {
    FixtureStock fixture("e2e");
    const fs::path output = fixture.root / "out/thor-donor";
    const zutl::Mounts mounts_before = zutl::mounts();
    const size_t reader_archives_before = zrdr::state().archives.size();

    const std::string result =
        mech3::export_mech_donor("thor", fixture.stock, output, fixture.runtime_exe);

    // No global mount or zrdr archive state left behind.
    EXPECT(zutl::mounts().read == mounts_before.read);
    EXPECT(zutl::mounts().write == mounts_before.write);
    EXPECT(zutl::mounts().stock_only == mounts_before.stock_only);
    EXPECT(zrdr::state().archives.size() == reader_archives_before);

    const Json summary = Json::parse(result);
    if (const auto *folder = std::getenv("MW3_DONOR_TEST_CONTRACT_DIR"))
        write_file_bytes(fs::u8path(folder) / "stock-summary.json", result);
    EXPECT(summary.at("version") == 1);
    EXPECT(summary.at("motion_donor") == "thor");
    EXPECT(summary.at("stock_build") == "content-hashed");
    EXPECT(summary.at("runtime").at("path") == "mw3_fixture.exe");
    EXPECT(summary.at("runtime").at("bytes") ==
           static_cast<uint64_t>(fs::file_size(fixture.runtime_exe)));
    EXPECT(summary.at("stock_inputs").size() == 3);
    EXPECT(summary.at("containers").size() == 3);
    EXPECT(summary.at("containers").at("reader").at("path") == "zbd/reader.zbd");
    EXPECT(summary.at("containers").at("mechlib").at("path") == "zbd/mechlib.zbd");
    EXPECT(summary.at("containers").at("motion").at("path") == "zbd/motion.zbd");
    EXPECT(summary.at("members").at("definition").at("container") == "reader");
    EXPECT(summary.at("members").at("controller_0").at("path") == "mech_thor.flt");
    EXPECT(summary.at("members").at("controller_1").at("path") == "mech_thor_1.flt");
    EXPECT(summary.at("members").at("motion_walk").at("path") == "thor_walk_override");
    EXPECT(summary.at("definition").at("path") == "definition.json");
    EXPECT(summary.at("controllers").size() == 2);
    EXPECT(summary.at("controllers")[0].at("path") == "controller-0.json");
    EXPECT(summary.at("controllers")[1].at("path") == "controller-1.json");
    EXPECT(summary.at("motions").size() == 6);

    // Output hashes are separate from container/member hashes and match disk bytes.
    const std::string def_disk = read_file_bytes(output / "definition.json");
    EXPECT(summary.at("definition").at("sha256") ==
           mech3::sha256_hex(reinterpret_cast<const uint8_t *>(def_disk.data()), def_disk.size()));
    EXPECT(summary.at("definition").at("sha256") !=
           summary.at("members").at("definition").at("sha256"));
    EXPECT(summary.at("members").at("definition").at("sha256") !=
           summary.at("containers").at("reader").at("sha256"));

    // Definition JSON roundtrips through zrdr::parse_json and preserves all sections.
    std::string why;
    zrdr::Node *parsed_def = zrdr::parse_json(def_disk, &why);
    EXPECT(parsed_def != nullptr);
    if (parsed_def) {
        EXPECT(zrdr::find(parsed_def, "chicken") != nullptr);
        EXPECT(zrdr::find(parsed_def, "camera") != nullptr);
        EXPECT(zrdr::find(parsed_def, "skins") != nullptr);
        EXPECT(zrdr::find(parsed_def, "configurations") != nullptr);
        EXPECT(zrdr::find(parsed_def, "canned") != nullptr);
        zrdr::free_node(parsed_def);
    }

    // Controllers are directly build_mech_base.py-compatible (no wrapper) and roundtrip.
    for (const char *file : {"controller-0.json", "controller-1.json"}) {
        const std::string ctrl_disk = read_file_bytes(output / file);
        const Json ctrl_doc = Json::parse(ctrl_disk);
        EXPECT(ctrl_doc.is_object() && ctrl_doc.at("version") == 1 && ctrl_doc.contains("nodes") &&
               ctrl_doc.contains("models"));
        const std::set<std::string> expected = {"version", "lod", "basis", "nodes", "models", "controls", "emitters", "references"};
        std::set<std::string> actual;
        for (const auto &item : ctrl_doc.items()) actual.insert(item.key());
        EXPECT(actual == expected);
        EXPECT(ctrl_doc.at("emitters") == Json::array({"MuzzleA"}));
        if (const auto *folder = std::getenv("MW3_DONOR_TEST_CONTRACT_DIR"))
            write_file_bytes(fs::u8path(folder) / file, ctrl_disk);
        std::vector<uint8_t> recompiled;
        EXPECT(zcls::mechlib_model_from_json(ctrl_disk, &recompiled, &why));
    }

    // Walk motion used the override from dfn_thor.zrd.
    const Json walk_doc = Json::parse(read_file_bytes(output / "motions/walk.json"));
    EXPECT(walk_doc.at("parts")[0].at("frames")[0].at("translation").at("y") == 2.0);
}

TEST(mech_donor_export_refuses_bad_roster_overwrite_stock_output_and_rolls_back) {
    FixtureStock fixture("errors");
    const fs::path good_out = fixture.root / "out-never-created";

    // Reject non-built-in roster names and non-canonical casing.
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("not_a_mech", fixture.stock, good_out, fixture.runtime_exe);
    }));
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("Thor", fixture.stock, good_out, fixture.runtime_exe);
    }));
    EXPECT(!fs::exists(good_out));

    // Reject output inside stock directory.
    const fs::path inside_stock = fixture.stock / "exported";
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("thor", fixture.stock, inside_stock, fixture.runtime_exe);
    }));
    EXPECT(!fs::exists(inside_stock));

    // Reject overwriting an existing output directory, preserving its contents.
    const fs::path existing_out = fixture.root / "existing-out";
    write_file_bytes(existing_out / "keep.txt", "untouched");
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("thor", fixture.stock, existing_out, fixture.runtime_exe);
    }));
    EXPECT(read_file_bytes(existing_out / "keep.txt") == "untouched");

    // Ambiguous duplicate archive member fails and leaves no output directory.
    FixtureStock dup_fixture("dup", /*duplicate_motion=*/true);
    const fs::path dup_out = dup_fixture.root / "dup-out";
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("thor", dup_fixture.stock, dup_out, dup_fixture.runtime_exe);
    }));
    EXPECT(!fs::exists(dup_out));

    // Unsupported mechlib version fails and leaves no output directory.
    FixtureStock bad_ver_fixture("badver", /*duplicate_motion=*/false, /*mechlib_version=*/26);
    const fs::path bad_ver_out = bad_ver_fixture.root / "badver-out";
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("thor", bad_ver_fixture.stock, bad_ver_out,
                                 bad_ver_fixture.runtime_exe);
    }));
    EXPECT(!fs::exists(bad_ver_out));

    // Bounds checks inspect the native table before any member allocation.
    const auto reader_path = fixture.stock / "zbd/reader.zbd";
    const auto original_reader = read_file_bytes(reader_path);
    const auto table_at = original_reader.size() - 8 - 2 * sizeof(zutl_zar::Entry);
    for (int malformed : {0, 1, 2}) {
        auto reader = original_reader;
        const size_t at = malformed == 2 ? reader.size() - 4 : table_at + size_t(malformed) * 4;
        const uint32_t invalid = malformed == 2 ? 4097u : uint32_t(original_reader.size());
        std::memcpy(reader.data() + at, &invalid, 4);
        write_file_bytes(reader_path, reader);
        EXPECT(throws_runtime_error([&] {
            mech3::export_mech_donor("thor", fixture.stock, good_out, fixture.runtime_exe);
        }));
        EXPECT(!fs::exists(good_out));
    }
    write_file_bytes(reader_path, original_reader);

    // Fail after definition.json is really on disk, preserving the existing parent.
    const auto owned_parent = fixture.root / "existing-parent";
    write_file_bytes(owned_parent / "keep.txt", "preserved");
    const auto failing_output = owned_parent / "new-parent/snapshot";
    {
        mech3::mech_donor_export_detail::ScopedWriteHook fail_after_definition([](const fs::path &path) {
            if (path.filename() == "controller-0.json") {
                EXPECT(fs::is_regular_file(path.parent_path() / "definition.json"));
                throw std::runtime_error("authored mid-write failure");
            }
        });
        std::string error;
        EXPECT(throws_runtime_error([&] {
            mech3::export_mech_donor("thor", fixture.stock, failing_output, fixture.runtime_exe);
        }, &error));
        EXPECT(error == "authored mid-write failure");
    }
    EXPECT(!fs::exists(owned_parent / "new-parent"));
    EXPECT(read_file_bytes(owned_parent / "keep.txt") == "preserved");
}

TEST(mech_donor_export_trailing_separator_and_unsafe_paths) {
    FixtureStock fixture("paths");
    const auto output = fixture.root / "trailing" / "";
    EXPECT(!mech3::export_mech_donor("thor", fixture.stock, output, fixture.runtime_exe).empty());
    EXPECT(fs::is_regular_file(output / "controller-0.json"));
    for (const auto &bad : {fixture.root / "child/../escape", fixture.root / "stream:alias",
                            fs::u8path("//server/share/out"), fs::u8path("\\\\?\\C:\\device"),
                            fixture.root / std::string("control\x01")}) {
        std::string error;
        EXPECT(throws_runtime_error([&] {
            mech3::export_mech_donor("thor", fixture.stock, bad, fixture.runtime_exe);
        }, &error));
        EXPECT(error.find("output directory") != std::string::npos);
    }
    std::string error;
    EXPECT(throws_runtime_error([&] {
        mech3::export_mech_donor("thor", fixture.stock / "../stock", fixture.root / "never-created", fixture.runtime_exe);
    }, &error));
    EXPECT(error.find("'..'") != std::string::npos);
    EXPECT(!fs::exists(fixture.root / "never-created"));
}

TEST(mech_donor_export_command_dispatch_runtime_identity_and_error_json) {
    FixtureStock fixture("command");
    const auto run = [&](std::vector<std::string> args) {
        std::vector<char *> argv;
        for (auto &arg : args) argv.push_back(arg.data());
        FILE *capture = std::tmpfile();
        EXPECT(capture != nullptr);
        if (!capture) return std::make_pair(-2, std::string());
        std::fflush(stdout);
#if defined(_WIN32)
        const int saved = _dup(_fileno(stdout));
        _dup2(_fileno(capture), _fileno(stdout));
#else
        const int saved = dup(fileno(stdout));
        dup2(fileno(capture), fileno(stdout));
#endif
        int status = -2;
        try { status = mech3::donor_command(static_cast<int>(argv.size()), argv.data()); }
        catch (const std::exception &) { EXPECT(false); }
        std::fflush(stdout);
#if defined(_WIN32)
        _dup2(saved, _fileno(stdout)); _close(saved);
#else
        dup2(saved, fileno(stdout)); close(saved);
#endif
        std::rewind(capture);
        std::string text;
        char buffer[4096];
        while (const auto count = std::fread(buffer, 1, sizeof buffer, capture)) text.append(buffer, count);
        std::fclose(capture);
        return std::make_pair(status, text);
    };
    for (const char *value : {"--export-mech-donor", "--inventory-mech-source"}) {
        const auto result = run({"not-on-disk", "--patch", value});
        EXPECT(result.first == -1 && result.second.empty());
    }
    const auto output = fixture.root / fs::u8path("unicode-\xc3\xa9");
    const auto success = run({"not-on-disk", "--export-mech-donor", "thor", "--install",
                              mech3::content_io::utf8(fixture.stock), "--output", mech3::content_io::utf8(output)});
    EXPECT(success.first == 0);
    if (success.first == 0) {
        const auto summary = Json::parse(success.second);
        EXPECT(summary.at("runtime").at("path") != "not-on-disk");
        EXPECT(summary.at("runtime").at("bytes").get<uint64_t>() > 0);
    }
    const auto invalid = run({"not-on-disk", "--export-mech-donor", "thor", std::string("--bad-\xff"), "unused"});
    EXPECT(invalid.first == 1);
    if (!invalid.second.empty()) EXPECT(Json::parse(invalid.second).at("ok") == false);
}
