#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_fogcalc.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "platform/prepared_environment_bank.hpp"
#include "platform/prepared_visuals.h"
#include "platform/render3d.h"
#include "platform/sha256.hpp"
#include "prepared_visual_fixture.h"
#include <nlohmann-json/json.hpp>

#include "frontend/core_critical/renderer/donor_retarget.hpp"
#include "frontend/core_critical/renderer/material_normals.hpp"
#include "frontend/core_critical/renderer/normal_codec.hpp"
#include "frontend/core_critical/renderer/resource_timing.hpp"
#include "frontend/core_critical/renderer/surface_materials.hpp"

#include <atomic>
#include <chrono>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include <array>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
static std::filesystem::path make_private_test_dir(const char *prefix) {
    static std::atomic<std::uint32_t> s_seq{0};
    const auto pid =
#if defined(_WIN32)
        ::_getpid();
#else
        ::getpid();
#endif
    const auto seq = ++s_seq;
    const auto tick = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    const auto p = std::filesystem::temp_directory_path() /
                   (std::string(prefix) + "_" + std::to_string(pid) + "_" + std::to_string(seq) +
                    "_" + std::to_string(tick));
    std::filesystem::create_directories(p);
    return p;
}

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

using prepared_fixture::mesh;
using prepared_fixture::textures;

template <class Function> void rejects(const std::string &data, Function read) {
    bool rejected = false;
    try {
        std::istringstream input(data);
        read(input);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Malformed prepared payload was accepted");
}

void write_u32(std::string &out, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<char>((value >> (i * 8)) & 0xffU));
}

void write_u64(std::string &out, std::uint64_t value) {
    write_u32(out, static_cast<std::uint32_t>(value));
    write_u32(out, static_cast<std::uint32_t>(value >> 32));
}

void write_f32(std::string &out, float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    write_u32(out, bits);
}

void write_str(std::string &out, const std::string &value) {
    write_u32(out, static_cast<std::uint32_t>(value.size()));
    out.append(value);
}

struct TestVertex {
    float x{}, y{}, z{};
    float nx{}, ny{}, nz{};
    float u{}, v{};
};

struct TestBatch {
    std::vector<TestVertex> vertices;
};

std::string build_bwsfm1(std::uint64_t mesh_hash, float height_amp, float max_disp,
                         float height_ref = 0.5f, std::uint32_t height_img = 0U,
                         std::uint32_t thick_img = mw34::materials::no_surface_image,
                         std::uint32_t tess_cap = 4U, float sss_part = 0.0f, float sss_rad = 0.0f,
                         float thick_scale = 0.0f, float roughness = 0.7f,
                         float reflectivity = 0.04f, float metallic = 0.0f,
                         std::uint32_t version = 2U) {
    using namespace mw34::materials;
    const std::array<unsigned char, 16> h_pixels{
        32, 0, 0, 255, 96, 0, 0, 255, 160, 0, 0, 255, 224, 0, 0, 255,
    };
    const std::array<unsigned char, 16> t_pixels{
        64, 0, 0, 255, 128, 0, 0, 255, 192, 0, 0, 255, 240, 0, 0, 255,
    };

    std::string out("BWSFM1\0\0", 8);
    write_u32(out, version);   // version
    write_u32(out, 2U);        // batch_count
    write_u32(out, 2U);        // record_count
    write_u32(out, 2U);        // image_count
    write_u64(out, mesh_hash); // mesh_uv_hash

    // Batch bindings: batch 0 -> record 0, batch 1 -> record 1
    write_u32(out, 0U);
    write_u32(out, 1U);

    // Record 0: ("bushwacker:close", "armor_hull")
    write_str(out, "bushwacker:close");
    write_str(out, "armor_hull");
    write_u32(out, height_img);
    write_u32(out, thick_img);
    write_f32(out, height_ref);
    write_f32(out, height_amp);
    write_f32(out, max_disp);
    write_u32(out, tess_cap);
    write_f32(out, 2.0f);  // uv_scale[0]
    write_f32(out, -2.0f); // uv_scale[1]
    write_f32(out, 0.125f);
    write_f32(out, -0.25f);
    write_u32(out, surface_address_mirror);
    write_u32(out, surface_address_clamp);
    write_f32(out, 0.125f);
    write_f32(out, 0.25f);
    write_f32(out, 0.875f);
    write_f32(out, 0.75f);
    write_f32(out, sss_part);
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_f32(out, sss_rad);
    write_f32(out, thick_scale);
    write_f32(out, roughness);
    write_f32(out, reflectivity);
    write_f32(out, metallic);

    // Record 1: ("bushwacker:close", "canopy_glass")
    write_str(out, "bushwacker:close");
    write_str(out, "canopy_glass");
    write_u32(out, no_surface_image);
    write_u32(out, 1U); // thickness_image
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_u32(out, 1U);
    write_f32(out, 1.0f);
    write_f32(out, 1.0f);
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_u32(out, surface_address_wrap);
    write_u32(out, surface_address_wrap);
    write_f32(out, 0.0f);
    write_f32(out, 0.0f);
    write_f32(out, 1.0f);
    write_f32(out, 1.0f);
    write_f32(out, 0.5f);
    write_f32(out, 0.25f);
    write_f32(out, 0.5f);
    write_f32(out, 0.75f);
    write_f32(out, 0.125f);
    write_f32(out, 0.375f);
    write_f32(out, 0.7f);
    write_f32(out, 0.04f);
    write_f32(out, 0.0f);

    // Image 0: height_armor
    write_str(out, "height_armor");
    write_u32(out, surface_role_height);
    write_u32(out, 2U);
    write_u32(out, 2U);
    if (version == 1U) {
        write_u64(out, normal_hash(h_pixels.data(), h_pixels.size()));
        out.append(reinterpret_cast<const char *>(h_pixels.data()), h_pixels.size());
    } else {
        const std::array<unsigned char, 4> scalar{h_pixels[0], h_pixels[4], h_pixels[8],
                                                  h_pixels[12]};
        write_u64(out, normal_hash(scalar.data(), scalar.size()));
        out.append(reinterpret_cast<const char *>(scalar.data()), scalar.size());
    }

    // Image 1: thick_canopy
    write_str(out, "thick_canopy");
    write_u32(out, surface_role_thickness);
    write_u32(out, 2U);
    write_u32(out, 2U);
    if (version == 1U) {
        write_u64(out, normal_hash(t_pixels.data(), t_pixels.size()));
        out.append(reinterpret_cast<const char *>(t_pixels.data()), t_pixels.size());
    } else {
        const std::array<unsigned char, 4> scalar{t_pixels[0], t_pixels[4], t_pixels[8],
                                                  t_pixels[12]};
        write_u64(out, normal_hash(scalar.data(), scalar.size()));
        out.append(reinterpret_cast<const char *>(scalar.data()), scalar.size());
    }

    return out;
}

bool rejected_surface_materials(const std::string &bytes, const std::string &asset_id,
                                std::uint64_t mesh_hash,
                                const std::vector<std::string> &materials) {
    try {
        std::istringstream stream(bytes);
        mw34::materials::read_surface_materials(stream, asset_id, mesh_hash, materials);
        return false;
    } catch (const std::runtime_error &) {
        return true;
    }
}

void check_normal_codec() {
    using namespace mw34::materials;

    // 1. Round-trip test of decode_normal_pixels covering literal, repeat, and
    // nibble tokens. We decode 4 pixels (16 bytes) across 4 channels (R, G, B,
    // A). Channel 0 (R): 1 pixel delta 128 (literal run token 0, count 1), then 3
    // pixels delta 0 (repeat token 128+2=130, count 3) -> 128, 128, 128, 128
    // Channel 1 (G): 4 pixels via literal deltas (token 3, count 4): [100, 20, 5,
    // 2] -> 100, 120, 125, 127 Channel 2 (B): 4 pixels via nibble deltas (token
    // 192+3=195, count 4): [0x12, 0xf0] -> 1, 2, -1(255), 0 -> 1, 3, 2, 2 Channel
    // 3 (A): 1 pixel delta 255 (literal token 0), then 3 pixels delta 0 (repeat
    // token 130) -> 255, 255, 255, 255
    const std::vector<unsigned char> encoded{
        0,   128,  130,  0,    // Channel 0 (R)
        3,   100,  20,   5, 2, // Channel 1 (G)
        195, 0x12, 0xf0,       // Channel 2 (B)
        0,   255,  130,  0     // Channel 3 (A)
    };

    const std::vector<unsigned char> expected{
        128, 100, 1, 255, // Pixel 0 (RGBA)
        128, 120, 3, 255, // Pixel 1 (RGBA)
        128, 125, 2, 255, // Pixel 2 (RGBA)
        128, 127, 2, 255  // Pixel 3 (RGBA)
    };

    std::vector<unsigned char> decoded(16, 0);
    decode_normal_pixels(encoded, decoded.data(), 16);

    require(decoded == expected, "decode_normal_pixels bit-exact RGBA8 mismatch");
    require(normal_hash(decoded.data(), 16) == normal_hash(expected.data(), 16),
            "FNV-1a64 hash mismatch on decoded pixels");

    // Verify alpha is preserved and intact
    for (std::size_t p = 0; p < 4; ++p) {
        require(decoded[p * 4 + 3] == 255, "Alpha channel was not preserved");
    }

    // Error cases: invalid arguments / corrupted streams fail closed
    std::vector<unsigned char> out_buf(16);
    bool rejected = false;
    try {
        decode_normal_pixels({}, out_buf.data(), 16);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Empty encoded buffer was accepted");

    rejected = false;
    try {
        decode_normal_pixels(encoded, out_buf.data(), 15); // not multiple of 4
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Unaligned pixel bytes was accepted");

    rejected = false;
    try {
        auto bad_enc = encoded;
        bad_enc.pop_back(); // truncated
        decode_normal_pixels(bad_enc, out_buf.data(), 16);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Truncated compressed stream was accepted");

    rejected = false;
    try {
        auto bad_enc = encoded;
        bad_enc.push_back(0); // trailing
        decode_normal_pixels(bad_enc, out_buf.data(), 16);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Trailing byte in compressed stream was accepted");
}

void check_bwnrm_formats() {
    using namespace mw34::materials;

    // BWNRM1 test: material name Window/Glass maps to no_normal
    {
        std::string stream("BWNRM1\0\0", 8);
        write_u32(stream, 2U); // batches
        write_u32(stream, 2U); // count
        write_u32(stream, 0U); // binding 0 -> image 0
        write_u32(stream, 1U); // binding 1 -> image 1
        std::string img0 = "Armor";
        img0.resize(32, '\0');
        stream.append(img0);
        write_u32(stream, 1U);
        write_u32(stream, 1U);
        write_u64(stream, 0ULL); // hash (ignored in v1)
        const unsigned char px0[]{128, 128, 255, 255};
        stream.append(reinterpret_cast<const char *>(px0), 4);

        std::string img1 = "Glass";
        img1.resize(32, '\0');
        stream.append(img1);
        write_u32(stream, 1U);
        write_u32(stream, 1U);
        write_u64(stream, 0ULL);
        const unsigned char px1[]{128, 128, 255, 255};
        stream.append(reinterpret_cast<const char *>(px1), 4);

        std::istringstream iss(stream);
        const auto pack = read_normals(iss, {"Armor", "Glass"});
        require(pack.bindings[0] == 0U, "BWNRM1 normal binding 0 mismatch");
        require(pack.bindings[1] == no_normal, "BWNRM1 Glass was not mapped to no_normal");
    }

    // BWNRM3 test: compressed normal payload decoded via decode_normal_pixels
    {
        std::string stream("BWNRM3\0\0", 8);
        write_u32(stream, 1U); // batches
        write_u32(stream, 1U); // count
        write_u32(stream, 0U); // binding 0
        std::string name = "Armor";
        name.resize(32, '\0');
        stream.append(name);
        write_u32(stream, 1U);
        write_u32(stream, 1U);
        const unsigned char pixel[]{128, 128, 255, 255};
        const auto hash = normal_hash(pixel, 4);
        write_u64(stream, hash);
        // Compressed payload: literal token 3 (count 4), 4 deltas
        const unsigned char encoded[]{3, 128, 128, 255, 255};
        write_u64(stream, sizeof(encoded));
        stream.append(reinterpret_cast<const char *>(encoded), sizeof(encoded));

        std::istringstream iss(stream);
        const auto pack = read_normals(iss, {"Armor"});
        require(pack.images.size() == 1, "BWNRM3 image count mismatch");
        require(pack.images[0].pixels[0] == 0xffff8080U, "BWNRM3 pixel mismatch");
        require(pack.images[0].hash == hash, "BWNRM3 hash mismatch");

        // Corrupted hash fails closed
        auto bad = stream;
        bad[60] ^= 1; // alter hash byte at offset 60
        std::istringstream bad_iss(bad);
        bool failed = false;
        try {
            read_normals(bad_iss, {"Armor"});
        } catch (const std::runtime_error &) {
            failed = true;
        }
        require(failed, "BWNRM3 corrupted hash was accepted");
    }
}

void check_surface_materials_contract() {
    using namespace mw34::materials;

    // 1. Geometry batch fixture and mesh_uv_hash computation
    std::vector<TestBatch> batches(2);
    for (std::size_t b = 0; b < 2; ++b) {
        const float u_step = (b == 0) ? 0.25f : 0.75f;
        for (int idx = 0; idx < 3; ++idx) {
            batches[b].vertices.push_back(TestVertex{float(idx), float(idx + 1), float(idx + 2),
                                                     0.0f, 0.0f, 1.0f, u_step * float(idx),
                                                     0.5f * float(idx)});
        }
    }

    const auto mesh_hash = compute_mesh_uv_hash(batches, 0, batches.size());
    require(mesh_hash != 0, "compute_mesh_uv_hash produced 0");

    // Modifying UV must alter mesh_uv_hash
    auto modified_batches = batches;
    modified_batches[1].vertices[2].v = 0.999f;
    require(compute_mesh_uv_hash(modified_batches, 0, modified_batches.size()) != mesh_hash,
            "Altering UV did not change mesh_uv_hash");

    const std::vector<std::string> materials{"armor_hull", "canopy_glass"};

    // 2. Signed height amplitude tests:
    // A) Negative amplitude (-4.0f) with max_displacement = 4.0f (valid: 4.0 >=
    // abs(-4.0))
    {
        const auto sidecar = build_bwsfm1(mesh_hash, -4.0f, 4.0f, 0.5f);
        std::istringstream iss(sidecar);
        const auto pack = read_surface_materials(iss, "bushwacker:close", mesh_hash, materials);
        require(pack.records[0]->height_amplitude == -4.0f, "Negative height_amplitude mismatch");
        require(pack.records[0]->max_displacement == 4.0f, "max_displacement mismatch");
        require(pack.records[0]->roughness == 0.7f, "Default roughness mismatch");
        require(pack.records[0]->reflectivity == 0.04f, "Default reflectivity mismatch");
        require(pack.records[0]->metallic == 0.0f, "Default metallic mismatch");
        require(pack.version == 2U, "Version-2 scalar sidecar was not accepted");
        require(pack.images[0].pixels.size() == 4 && pack.images[0].pixels[0] == 32U,
                "Grayscale scalar height mismatch");
        std::istringstream exact(sidecar);
        const auto bounded = read_surface_materials(exact, "bushwacker:close", mesh_hash,
                                                    materials, sidecar.size(), 8);
        require(bounded.images.size() == 2, "Exact file and decoded budgets rejected");
        for (const auto limits : {std::make_pair(sidecar.size() - 1, std::size_t{8}),
                                 std::make_pair(sidecar.size(), std::size_t{7})}) {
            std::istringstream limited(sidecar);
            bool rejected = false;
            try {
                (void)read_surface_materials(limited, "bushwacker:close", mesh_hash, materials,
                                             limits.first, limits.second);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            require(rejected, "Sidecar exceeded its file or cumulative decoded budget");
        }
    }

    // Existing version-1 RGBA sidecars remain readable and normalize to scalar bytes.
    {
        const auto sidecar = build_bwsfm1(mesh_hash, 1.0f, 1.0f, 0.5f, 0U,
                                          no_surface_image, 4U, 0.0f, 0.0f, 0.0f,
                                          0.7f, 0.04f, 0.0f, 1U);
        std::istringstream iss(sidecar);
        const auto pack = read_surface_materials(iss, "bushwacker:close", mesh_hash, materials);
        require(pack.version == 1U && pack.images[0].pixels.size() == 4 &&
                    pack.images[0].pixels[0] == 32U,
                "Legacy RGBA height sidecar did not normalize to grayscale");
    }

    // B) Zero amplitude (0.0f) with max_displacement = 0.0f and no height image
    {
        const auto sidecar =
            build_bwsfm1(mesh_hash, 0.0f, 0.0f, 0.0f, no_surface_image, no_surface_image, 1U);
        std::istringstream iss(sidecar);
        const auto pack = read_surface_materials(iss, "bushwacker:close", mesh_hash, materials);
        require(pack.records[0]->height_amplitude == 0.0f, "Zero height_amplitude mismatch");
        require(pack.records[0]->max_displacement == 0.0f, "Zero max_displacement mismatch");
    }

    // C) Positive amplitude (+4.0f) with max_displacement = 4.0f
    {
        const auto sidecar = build_bwsfm1(mesh_hash, 4.0f, 4.0f, 0.5f);
        std::istringstream iss(sidecar);
        const auto pack = read_surface_materials(iss, "bushwacker:close", mesh_hash, materials);
        require(pack.records[0]->height_amplitude == 4.0f, "Positive height_amplitude mismatch");
        require(pack.records[0]->max_displacement == 4.0f, "max_displacement mismatch");
    }

    // D) Height reference tests: 0.0f, 0.5f, 1.0f all valid
    for (float ref : {0.0f, 0.5f, 1.0f}) {
        const auto sidecar = build_bwsfm1(mesh_hash, 2.0f, 2.0f, ref);
        std::istringstream iss(sidecar);
        const auto pack = read_surface_materials(iss, "bushwacker:close", mesh_hash, materials);
        require(pack.records[0]->height_reference == ref, "height_reference value mismatch");
    }

    // 3. Invariant check: max_displacement >= std::abs(height_amplitude)
    // CRITICAL: Negative amplitude (-4.0f) with max_displacement = 3.5f MUST be
    // rejected! (This tests the exact condition targeted by the production
    // negative control!)
    {
        const auto invalid_neg = build_bwsfm1(mesh_hash, -4.0f, 3.5f, 0.5f);
        require(rejected_surface_materials(invalid_neg, "bushwacker:close", mesh_hash, materials),
                "Invariant max_displacement >= abs(height_amplitude) violated for "
                "negative amplitude but accepted");
    }

    // Positive amplitude (+4.0f) with max_displacement = 3.5f MUST be rejected
    {
        const auto invalid_pos = build_bwsfm1(mesh_hash, 4.0f, 3.5f, 0.5f);
        require(rejected_surface_materials(invalid_pos, "bushwacker:close", mesh_hash, materials),
                "Invariant max_displacement >= abs(height_amplitude) violated for "
                "positive amplitude but accepted");
    }

    // 4. Fail-closed rejection tests on corrupted sidecars
    const auto valid_sidecar = build_bwsfm1(mesh_hash, -4.0f, 4.0f, 0.5f);

    // Truncated header (e.g. cut off at byte 16)
    require(rejected_surface_materials(valid_sidecar.substr(0, 16), "bushwacker:close", mesh_hash,
                                       materials),
            "Truncated 16-byte header was accepted");

    // Truncated at every byte offset
    for (std::size_t cut = 0; cut < valid_sidecar.size(); ++cut) {
        require(rejected_surface_materials(valid_sidecar.substr(0, cut), "bushwacker:close",
                                           mesh_hash, materials),
                "Truncated surface materials sidecar was accepted");
    }

    // Trailing bytes rejected
    require(rejected_surface_materials(valid_sidecar + "trailing", "bushwacker:close", mesh_hash,
                                       materials),
            "Trailing bytes in sidecar was accepted");

    // Unsorted records rejected: swap record names
    {
        auto unsorted = valid_sidecar;
        // Locate "armor_hull" and replace with "zebra" so that record 0 > record 1
        auto pos = unsorted.find("armor_hull");
        require(pos != std::string::npos, "armor_hull not found");
        unsorted.replace(pos, 10, "zebra_hull");
        require(rejected_surface_materials(unsorted, "bushwacker:close", mesh_hash, materials),
                "Unsorted records table was accepted");
    }

    // Bad FNV-1a64 hash on image pixels rejected
    {
        auto bad_hash = valid_sidecar;
        bad_hash.back() ^= 0xff; // corrupt pixel
        require(rejected_surface_materials(bad_hash, "bushwacker:close", mesh_hash, materials),
                "Corrupted pixel with bad FNV-1a64 hash was accepted");
    }

    // Mismatched mesh_uv_hash rejected
    require(
        rejected_surface_materials(valid_sidecar, "bushwacker:close", mesh_hash ^ 1ULL, materials),
        "Mismatched mesh_uv_hash was accepted");

    // Mismatched asset_id rejected
    require(rejected_surface_materials(valid_sidecar, "wrong:asset", mesh_hash, materials),
            "Mismatched asset_id was accepted");

    // Swapped batch materials rejected
    require(rejected_surface_materials(valid_sidecar, "bushwacker:close", mesh_hash,
                                       {"canopy_glass", "armor_hull"}),
            "Swapped batch materials was accepted");
}

void check_world_normals_lru_and_precedence() {
    using namespace mw34::materials;

    // 1. MW34SNA1 authored catalog tests in private invocation directory
    const auto temp_dir = make_private_test_dir("mw34_test_catalogs");
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } cleanup{temp_dir};

    // Test directory traversal rejection in MW34SNA1
    {
        const auto sna1_path = temp_dir / "bad_sna1.txt";
        {
            std::ofstream f(sna1_path, std::ios::binary);
            f << "MW34SNA1\n../outside_page.bin\n";
        }
        bool rejected = false;
        try {
            surface_normal_catalog_paths(sna1_path);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "MW34SNA1 path with directory traversal was accepted");
    }

    // 2. MW34SNP1 WorldNormalCache & 512 MiB LRU eviction tests
    auto make_page = [](std::uint64_t hash_base) {
        std::string stream("BWSNR2\0\0", 8);
        write_u32(stream, 1U); // 1 surface key
        write_u32(stream, 1U); // width
        write_u32(stream, 1U); // height
        write_u32(stream, 1U); // format RGB565
        write_u64(stream, hash_base);
        std::string mat = "Armor";
        mat.resize(32, '\0');
        stream.append(mat);

        // BWNRM2 payload: 1 batch, 1 image
        stream.append("BWNRM2\0\0", 8);
        write_u32(stream, 1U);
        write_u32(stream, 1U);
        write_u32(stream, 0U);
        stream.append(mat);
        write_u32(stream, 1U);
        write_u32(stream, 1U);
        const unsigned char px[]{128, 128, 255, 255};
        write_u64(stream, normal_hash(px, 4));
        stream.append(reinterpret_cast<const char *>(px), 4);
        return stream;
    };

    const auto p0_path = temp_dir / "page-0.bin";
    const auto p1_path = temp_dir / "page-1.bin";
    const auto p2_path = temp_dir / "page-2.bin";

    {
        std::ofstream(p0_path, std::ios::binary) << make_page(0x1000ULL);
        std::ofstream(p1_path, std::ios::binary) << make_page(0x2000ULL);
        std::ofstream(p2_path, std::ios::binary) << make_page(0x3000ULL);
    }

    const auto manifest_path = temp_dir / "world.txt";
    {
        std::ofstream f(manifest_path, std::ios::binary);
        f << "MW34SNP1\npage-0.bin\npage-1.bin\npage-2.bin\n";
    }

    // Test 16 MiB compressed page limit rejection
    {
        const auto huge_page = temp_dir / "huge_page.bin";
        {
            std::ofstream f(huge_page, std::ios::binary);
            f.seekp(16ULL * 1024 * 1024 + 1);
            f.write("X", 1);
        }
        const auto bad_manifest = temp_dir / "bad_world.txt";
        {
            std::ofstream f(bad_manifest, std::ios::binary);
            f << "MW34SNP1\nhuge_page.bin\n";
        }
        WorldNormalCache cache;
        bool rejected = false;
        try {
            cache.load_world_manifest(bad_manifest);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "Page exceeding 16 MiB limit was accepted");
    }

    // Test WP01-R01: Public lazy lookup without prior load_page call
    {
        WorldNormalCache cache;
        cache.load_world_manifest(manifest_path);
        require(cache.pages.size() == 3, "Manifest pages count mismatch");
        SurfaceKey key0{1, 1, 1, 0x1000ULL};
        require(!cache.pages[0].loaded, "Page 0 should not be loaded before first lookup");

        // First public surface_normal_index call MUST lazily load the page
        const auto lazy_index = cache.surface_normal_index(key0);
        require(lazy_index >= 0, "Lazy lookup returned negative index on valid world page");
        require(cache.pages[0].loaded,
                "First public surface_normal_index call failed to load page");
        require(cache.world_bytes == 4, "Resident byte accounting mismatch after lazy load");
        require(cache.textures.at(static_cast<std::size_t>(lazy_index)).pixels32.size() == 1,
                "Lazy lookup did not decode normal pixels into texture record");

        // Verify bounded LRU eviction and reload through the public API
        // Set budget to 8 bytes: fits 2 pages of 4 bytes each
        const std::uint64_t budget = 8;
        SurfaceKey key1{1, 1, 1, 0x2000ULL};
        const auto idx1 = cache.surface_normal_index(key1);
        require(idx1 >= 0 && cache.pages[1].loaded, "Page 1 lazy load failed");

        // Load page 2 with budget = 8 bytes -> evicts least recently used (page 0)
        cache.load_page(2, budget);
        require(cache.pages[2].loaded, "Page 2 load failed");
        require(!cache.pages[0].loaded, "Page 0 should have been evicted under 8-byte budget");
        require(cache.textures.at(static_cast<std::size_t>(lazy_index)).pixels32.empty(),
                "Evicted page 0 pixels were not freed");

        // Public lookup on key0 must transparently reload page 0 and return stable
        // index
        const auto reloaded_index = cache.surface_normal_index(key0);
        require(reloaded_index == lazy_index, "Reloaded normal index changed after eviction");
        require(cache.pages[0].loaded, "Public lookup did not reload evicted page 0");
        require(!cache.textures.at(static_cast<std::size_t>(reloaded_index)).pixels32.empty(),
                "Reloaded page 0 pixels were not restored");
    }

    // Test WP01-R01: Authored-over-world precedence via public API
    {
        WorldNormalCache cache;
        SurfaceKey authored_key{1, 1, 1, 0x1000ULL}; // matches key in page 0
        cache.register_authored(authored_key, 42);   // authored binding to index 42

        SurfaceKey excluded_key{1, 1, 1, 0x2000ULL}; // matches key in page 1
        cache.register_authored(excluded_key,
                                -1); // explicit authored exclusion (no_normal)

        cache.load_world_manifest(manifest_path);
        // Public lookup must preserve authored precedence without loading pages
        require(cache.surface_normal_index(authored_key) == 42,
                "Authored binding was not preserved by public surface_normal_index");
        require(cache.surface_normal_index(excluded_key) == -1,
                "Explicit authored exclusion was not preserved by public "
                "surface_normal_index");
        require(!cache.pages[0].loaded, "Page 0 loaded despite authored binding override");
        require(!cache.pages[1].loaded, "Page 1 loaded despite authored exclusion override");

        // Third unauthored key in page 2 DOES lazily load page 2
        SurfaceKey world_key{1, 1, 1, 0x3000ULL};
        const auto world_idx = cache.surface_normal_index(world_key);
        require(world_idx >= 0 && cache.pages[2].loaded,
                "Unauthored world key failed to lazily load page 2");
    }

    // Test WP01-R03: Typed configuration ownership (independent per-instance &
    // per-call choices)
    {
        SurfaceKey key0{1, 1, 1, 0x1000ULL};

        // Typed ON instance:
        WorldNormalCache cache_on(true);
        cache_on.load_world_manifest(manifest_path);
        require(cache_on.surface_normal_index(key0) >= 0, "Typed ON cache returned -1");

        // Typed OFF instance:
        WorldNormalCache cache_off(false);
        cache_off.load_world_manifest(manifest_path);
        require(cache_off.surface_normal_index(key0) == -1,
                "Typed OFF cache returned normal index");
        require(!cache_off.pages[0].loaded, "Typed OFF cache loaded page unexpectedly");

        // Per-call typed parameter override:
        require(cache_on.surface_normal_index(key0, false) == -1,
                "Per-call disabled lookup returned normal index");
        require(cache_on.surface_normal_index(key0, true) >= 0,
                "Per-call enabled lookup failed to return normal index");
    }

    // 3. First-turn stutter fix: preload_surface at texture admission
    {
        const auto preload_dir = temp_dir / "preload_checks";
        std::filesystem::create_directories(preload_dir);
        const auto preload_p0 = preload_dir / "page-0.bin";
        const auto preload_p1 = preload_dir / "page-1.bin";
        const auto preload_p2 = preload_dir / "page-2.bin";
        const auto write_preload_pages = [&]() {
            std::ofstream(preload_p0, std::ios::binary) << make_page(0x1000ULL);
            std::ofstream(preload_p1, std::ios::binary) << make_page(0x2000ULL);
            std::ofstream(preload_p2, std::ios::binary) << make_page(0x3000ULL);
        };
        write_preload_pages();
        const auto preload_manifest = preload_dir / "world.txt";
        {
            std::ofstream f(preload_manifest, std::ios::binary);
            f << "MW34SNP1\npage-0.bin\npage-1.bin\npage-2.bin\n";
        }

        const SurfaceKey key0{1, 1, 1, 0x1000ULL};
        const SurfaceKey key1{1, 1, 1, 0x2000ULL};
        const SurfaceKey key2{1, 1, 1, 0x3000ULL};
        const SurfaceKey unmatched_key{1, 1, 1, 0x9999ULL};

        // A) Preload loads a matching page before first lookup, and repeat preload
        // or subsequent lookup performs no disk IO even if the page file is removed.
        {
            WorldNormalCache cache(true);
            cache.load_world_manifest(preload_manifest);
            require(!cache.pages[0].loaded, "Page 0 loaded before preload_surface");

            cache.preload_surface(unmatched_key);
            require(!cache.pages[0].loaded && !cache.pages[1].loaded && !cache.pages[2].loaded,
                    "Unmatched key preload should not load any world page");

            cache.preload_surface(key0);
            require(cache.pages[0].loaded, "preload_surface did not load matching page 0");
            require(!cache.pages[1].loaded && !cache.pages[2].loaded,
                    "preload_surface loaded non-matching pages");
            require(cache.world_bytes == 4, "Preloaded page resident bytes mismatch");
            const auto clock_after_first_preload = cache.world_clock;

            // Remove the page file from disk after preload: repeat preload and first
            // surface_normal_index lookup must succeed from resident memory without IO.
            std::filesystem::remove(preload_p0);
            cache.preload_surface(key0);
            require(cache.pages[0].loaded && cache.world_bytes == 4,
                    "Repeat preload_surface altered resident page state");
            require(cache.pages[0].last_use > clock_after_first_preload,
                    "Repeat preload_surface did not refresh LRU use stamp");

            const int index0 = cache.surface_normal_index(key0);
            require(index0 == 0, "Lookup after preload_surface returned unexpected index");
            require(cache.textures.at(static_cast<std::size_t>(index0)).pixels32.size() == 1,
                    "Preloaded normal texture pixels missing on lookup");
            write_preload_pages();
        }

        // B) Authored exclusion and authored binding prevent world page preload.
        {
            WorldNormalCache cache(true);
            cache.register_authored(key0, -1); // explicit exclusion (no_normal)
            cache.register_authored(key1, 77); // authored normal index
            cache.load_world_manifest(preload_manifest);

            cache.preload_surface(key0);
            cache.preload_surface(key1);
            require(!cache.pages[0].loaded,
                    "Authored exclusion failed to prevent world page 0 preload");
            require(!cache.pages[1].loaded,
                    "Authored binding failed to prevent world page 1 preload");
            require(cache.surface_normal_index(key0) == -1,
                    "Authored exclusion index changed after preload_surface");
            require(cache.surface_normal_index(key1) == 77,
                    "Authored binding index changed after preload_surface");
        }

        // C) Disabled preload does nothing (both per-instance and per-call).
        {
            WorldNormalCache cache_disabled(false);
            cache_disabled.load_world_manifest(preload_manifest);
            cache_disabled.preload_surface(key0);
            require(!cache_disabled.pages[0].loaded && cache_disabled.world_bytes == 0,
                    "Disabled WorldNormalCache preloaded a page");

            WorldNormalCache cache_enabled(true);
            cache_enabled.load_world_manifest(preload_manifest);
            cache_enabled.preload_surface(key0, false);
            require(!cache_enabled.pages[0].loaded && cache_enabled.world_bytes == 0,
                    "Per-call disabled preload_surface loaded a page");
        }

        // D) Small-budget boundary/eviction via optional pixel_budget parameter,
        // and repeat preload after eviction reloads cleanly with stable indices.
        {
            WorldNormalCache cache(true);
            cache.load_world_manifest(preload_manifest);
            const std::uint64_t eight_byte_budget = 8; // fits at most 2 pages (4 bytes each)

            cache.preload_surface(key0, true, eight_byte_budget);
            cache.preload_surface(key1, true, eight_byte_budget);
            require(cache.pages[0].loaded && cache.pages[1].loaded && cache.world_bytes == 8,
                    "Two pages should fit inside 8-byte preload budget");
            const int initial_index0 = cache.surface_normal_index(key0);

            // Touching key0 above makes page 1 the least-recently-used page.
            cache.preload_surface(key2, true, eight_byte_budget);
            require(cache.pages[0].loaded && !cache.pages[1].loaded && cache.pages[2].loaded,
                    "preload_surface with 8-byte budget did not evict LRU page 1");
            require(cache.world_bytes == 8, "Resident bytes exceeded 8-byte preload budget");

            // Evict page 0 by touching page 2 and preloading page 1 under the 8-byte budget.
            cache.preload_surface(key2, true, eight_byte_budget);
            cache.preload_surface(key1, true, eight_byte_budget);
            require(!cache.pages[0].loaded && cache.pages[1].loaded && cache.pages[2].loaded,
                    "Page 0 was not evicted when page 1 was preloaded");
            require(cache.textures.at(static_cast<std::size_t>(initial_index0)).pixels32.empty(),
                    "Evicted page 0 retained decoded pixels");

            // Preloading key0 again reloads page 0 and preserves its normal index.
            cache.preload_surface(key0, true, eight_byte_budget);
            require(cache.pages[0].loaded && cache.surface_normal_index(key0) == initial_index0,
                    "Reloaded page 0 via preload_surface changed its normal index");
        }

        // E) Issue 461: an evicted page's index and identity are readable without
        // reading the page again; a never-read page is read exactly once.
        {
            WorldNormalCache cache(true);
            cache.load_world_manifest(preload_manifest);
            const std::uint64_t one_page_budget = 4;
            const int index0 = cache.resident_normal_index(key0);
            require(index0 >= 0 && cache.page_loads == 1,
                    "First resident lookup did not read its never-read page once");
            const auto hash0 = cache.normal_record(index0).hash;
            cache.load_page(1, one_page_budget);
            require(!cache.pages[0].loaded && cache.page_loads == 2,
                    "Page 0 was not evicted under a one-page budget");
            require(cache.resident_normal_index(key0) == index0 && cache.page_loads == 2,
                    "Resident lookup reloaded an evicted page");
            require(cache.normal_record(index0).hash == hash0 &&
                        cache.normal_record(index0).width == 1 && cache.page_loads == 2,
                    "Normal record identity needed its evicted page");
        }

        // G) Issue 461: chunked normal_hash keeps the FNV-1a result, including
        // across its 4 MiB checkpoint boundary.
        {
            std::vector<unsigned char> buffer((4u << 20) + 3);
            for (std::size_t i = 0; i < buffer.size(); ++i)
                buffer[i] = static_cast<unsigned char>(i * 31u + 7u);
            std::uint64_t expected = 0xcbf29ce484222325ULL;
            for (const auto byte : buffer) {
                expected ^= byte;
                expected *= 0x100000001b3ULL;
            }
            require(normal_hash(buffer.data(), buffer.size()) == expected,
                    "Chunked normal_hash changed the FNV-1a result");
            require(normal_hash(buffer.data(), 0) == 0xcbf29ce484222325ULL,
                    "normal_hash of no bytes changed");
        }

        // F) Issue 461: grouped preload reads each page once even when keys
        // alternate between pages under a one-page budget, and every key's
        // pixels are resident when its callback runs.
        {
            const std::vector<SurfaceKey> mixed{key0, key1, key0, key2, key1};
            const std::uint64_t one_page_budget = 4;

            WorldNormalCache ungrouped(true);
            ungrouped.load_world_manifest(preload_manifest);
            for (const auto &key : mixed)
                ungrouped.preload_surface(key, true, one_page_budget);
            require(ungrouped.page_loads == 5,
                    "Baseline arrival-order preload no longer re-reads pages");

            WorldNormalCache grouped(true);
            grouped.load_world_manifest(preload_manifest);
            std::vector<int> resolved;
            bool pixels_resident = true;
            grouped.preload_keys_grouped(
                mixed,
                [&](int index) {
                    resolved.push_back(index);
                    pixels_resident = pixels_resident &&
                                      !grouped.normal_record(index).pixels32.empty();
                },
                [] { return false; }, one_page_budget);
            require(grouped.page_loads == 3, "Grouped preload read a page more than once");
            require(resolved.size() == mixed.size() && pixels_resident,
                    "Grouped preload resolved a key without its page resident");

            // A stopped preload reads no further pages.
            WorldNormalCache stopped(true);
            stopped.load_world_manifest(preload_manifest);
            stopped.preload_keys_grouped(
                mixed, [](int) {}, [&] { return stopped.page_loads >= 1; }, one_page_budget);
            require(stopped.page_loads == 1, "Stopped grouped preload kept reading pages");
        }

        // H) Issue 617: a page decodes only the images that were asked for, plus
        // the images those take their colour data from.
        {
            struct PageImage {
                std::string name;
                std::uint32_t reference;
                std::array<unsigned char, 4> pixel;  // the finished RGBA pixel
            };
            const std::vector<PageImage> page_images{
                {"Base", no_normal, {130, 120, 250, 255}},
                {"Shared", 0U, {130, 120, 250, 90}},
                {"SharedAgain", 1U, {130, 120, 250, 40}},
                {"Other", no_normal, {100, 140, 240, 255}},
            };
            constexpr std::uint64_t first_key_hash = 0x5000ULL;
            const auto key_of = [&](std::size_t image) {
                return SurfaceKey{1, 1, 1, first_key_hash + image};
            };
            const auto write_name = [](std::string &stream, std::string name) {
                name.resize(32, '\0');
                stream.append(name);
            };

            std::string shared_page("BWSNR4\0\0", 8);
            write_u32(shared_page, std::uint32_t(page_images.size()));
            for (std::size_t i = 0; i < page_images.size(); ++i) {
                write_u32(shared_page, 1U);  // width
                write_u32(shared_page, 1U);  // height
                write_u32(shared_page, 1U);  // format RGB565
                write_u64(shared_page, first_key_hash + i);
                write_name(shared_page, page_images[i].name);
            }
            shared_page.append("BWNRM4\0\0", 8);
            write_u32(shared_page, std::uint32_t(page_images.size()));
            write_u32(shared_page, std::uint32_t(page_images.size()));
            for (std::size_t i = 0; i < page_images.size(); ++i)
                write_u32(shared_page, std::uint32_t(i));
            std::size_t other_payload_offset = 0;
            for (const auto &image : page_images) {
                write_name(shared_page, image.name);
                write_u32(shared_page, 1U);
                write_u32(shared_page, 1U);
                write_u64(shared_page, normal_hash(image.pixel.data(), image.pixel.size()));
                write_u32(shared_page, image.reference);
                // Literal token 3 (count 4), then one delta per channel. An image
                // with a reference stores zero colour and only its own alpha.
                std::array<unsigned char, 5> encoded{3, 0, 0, 0, image.pixel[3]};
                if (image.reference == no_normal)
                    std::copy(image.pixel.begin(), image.pixel.end(), encoded.begin() + 1);
                write_u64(shared_page, encoded.size());
                other_payload_offset = shared_page.size();
                shared_page.append(reinterpret_cast<const char *>(encoded.data()), encoded.size());
            }

            const auto partial_dir = temp_dir / "partial_page";
            std::filesystem::create_directories(partial_dir);
            const auto shared_path = partial_dir / "shared.bin";
            const auto single_path = partial_dir / "single.bin";
            const auto partial_manifest = partial_dir / "world.txt";
            const auto write_shared_page = [&](const std::string &contents) {
                std::ofstream(shared_path, std::ios::binary) << contents;
            };
            write_shared_page(shared_page);
            std::ofstream(single_path, std::ios::binary) << make_page(0x1000ULL);
            std::ofstream(partial_manifest, std::ios::binary)
                << "MW34SNP1\nshared.bin\nsingle.bin\n";

            const auto pixel_matches = [&](const WorldNormalCache &cache, std::size_t image) {
                const auto &pixels = cache.textures.at(image).pixels32;
                return pixels.size() == 1 &&
                       !std::memcmp(pixels.data(), page_images[image].pixel.data(), 4);
            };
            const auto resident_images = [&](const WorldNormalCache &cache) {
                std::set<std::size_t> resident;
                for (std::size_t i = 0; i < page_images.size(); ++i)
                    if (!cache.textures.at(i).pixels32.empty())
                        resident.insert(i);
                return resident;
            };

            const auto preload_image = [&](WorldNormalCache &cache, std::size_t image,
                                           std::uint64_t budget) {
                std::vector<int> resolved;
                cache.preload_keys_grouped(
                    {key_of(image)}, [&](int index) { resolved.push_back(index); },
                    [] { return false; }, budget);
                return resolved;
            };
            constexpr std::uint64_t whole_page_budget = 16;

            WorldNormalCache cache(true);
            cache.load_world_manifest(partial_manifest);
            require(preload_image(cache, 1, whole_page_budget) == std::vector<int>{1} &&
                        pixel_matches(cache, 1),
                    "Partial page decode changed the requested image");
            require(resident_images(cache) == std::set<std::size_t>{0, 1} &&
                        cache.world_bytes == 8,
                    "Partial page decode did not stop at the requested image and its reference");
            cache.require_image(1);
            require(preload_image(cache, 0, whole_page_budget) == std::vector<int>{0} &&
                        cache.page_loads == 1,
                    "Resident images of a partly decoded page needed another page read");

            // Every key's index is known after the first read, without its pixels.
            require(cache.resident_normal_index(key_of(3)) == 3 && cache.page_loads == 1,
                    "Index of an image that was not decoded needed another page read");

            // An image first needed by a draw completes the page, so the draws
            // that follow don't read the same file again for each image.
            cache.require_image(3);
            require(cache.page_loads == 2 && cache.world_bytes == whole_page_budget,
                    "Image needed later did not complete its page");
            for (std::size_t i = 0; i < page_images.size(); ++i) {
                cache.require_image(int(i));
                require(cache.surface_normal_index(key_of(i)) == int(i) && pixel_matches(cache, i),
                        "Completed page has a wrong image");
            }
            require(cache.page_loads == 2, "Completed page was read again");

            WorldNormalCache chained(true);
            chained.load_world_manifest(partial_manifest);
            preload_image(chained, 2, whole_page_budget);
            require(pixel_matches(chained, 2) &&
                        resident_images(chained) == std::set<std::size_t>{0, 1, 2},
                    "Reference of a reference was not decoded");

            // Evicting a partly decoded page frees exactly what it held.
            const std::uint64_t two_image_budget = 8;
            WorldNormalCache evicted(true);
            evicted.load_world_manifest(partial_manifest);
            preload_image(evicted, 1, two_image_budget);
            evicted.preload_surface(key0, true, two_image_budget);
            require(!evicted.pages[0].loaded && resident_images(evicted).empty() &&
                        evicted.world_bytes == 4,
                    "Evicting a partly decoded page left wrong byte accounting");
            preload_image(evicted, 3, two_image_budget);
            require(evicted.pages[0].loaded && pixel_matches(evicted, 3) &&
                        evicted.world_bytes == 8,
                    "Partly decoded page did not come back after eviction");

            // Every image header is still compared when a page is read again.
            auto changed_page = shared_page;
            const std::size_t other_hash_offset = other_payload_offset - 8 - 4 - 8;
            changed_page[other_hash_offset] ^= 1;
            write_shared_page(changed_page);
            bool rejected = false;
            try {
                preload_image(evicted, 0, whole_page_budget);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            require(rejected, "Changed header of an image that was not asked for was accepted");

            // A damaged image that nothing asked for stays unused, and is refused
            // as soon as something needs it. Truncated pages are always refused.
            auto damaged_page = shared_page;
            damaged_page[other_payload_offset + 1] ^= 1;
            write_shared_page(damaged_page);
            WorldNormalCache damaged(true);
            damaged.load_world_manifest(partial_manifest);
            preload_image(damaged, 0, whole_page_budget);
            require(pixel_matches(damaged, 0), "Undamaged image was not decoded");
            rejected = false;
            try {
                preload_image(damaged, 3, whole_page_budget);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            require(rejected, "Damaged image was accepted when it was needed");

            write_shared_page(shared_page.substr(0, shared_page.size() - 1));
            WorldNormalCache truncated(true);
            truncated.load_world_manifest(partial_manifest);
            rejected = false;
            try {
                preload_image(truncated, 0, whole_page_budget);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            require(rejected, "Truncated page was accepted by a partial decode");
        }
    }
}

void check_resource_timing_and_rate_limit() {
    using namespace mw34::timing;

    // 1. Disabled timing does not report or accumulate via target pointers.
    {
        ProducerResourceTiming producer_disabled(false);
        GpuResourceTiming gpu_disabled(false);
        require(producer_disabled.page_decode_target() == nullptr &&
                    producer_disabled.page_upload_target() == nullptr,
                "Disabled producer timing returned non-null timer target");
        require(gpu_disabled.pipeline_target() == nullptr &&
                    gpu_disabled.texture_upload_target() == nullptr,
                "Disabled GPU timing returned non-null timer target");
        producer_disabled.page_decode_nanoseconds = 25000000ULL;
        gpu_disabled.pipeline_nanoseconds = 25000000ULL;
        require(!producer_disabled.finish_present(nullptr),
                "Disabled producer timing logged a report");
        require(!gpu_disabled.finish_present(nullptr),
                "Disabled GPU timing logged a report");
        require(producer_disabled.page_decode_nanoseconds == 0 &&
                    gpu_disabled.pipeline_nanoseconds == 0,
                "finish_present did not reset accumulated nanoseconds on disabled owner");
    }

    // 2. Enabled producer and GPU timing: sub-8ms frames stay silent, first >8ms
    // qualifying frame logs immediately, rate limit suppresses until 60 presented
    // frames have elapsed, and multi-packet GPU accumulation resets per present.
    {
        ProducerResourceTiming producer(true);
        GpuResourceTiming gpu(true);

        // Frame 1: exactly 8.0 ms (not > 8 ms) must not report.
        producer.page_decode_nanoseconds = hitch_threshold_nanoseconds;
        gpu.pipeline_nanoseconds = hitch_threshold_nanoseconds;
        require(!producer.finish_present(nullptr),
                "Producer reported at 8.0 ms boundary instead of strictly > 8 ms");
        require(!gpu.finish_present(nullptr),
                "GPU reported at 8.0 ms boundary instead of strictly > 8 ms");
        require(producer.presented_frame_sequence == 1 && gpu.presented_frame_sequence == 1,
                "Present counter did not increment on frame 1");

        // Frame 2: first qualifying frame (> 8 ms) MUST log immediately.
        producer.page_decode_nanoseconds = 9500000ULL;
        producer.page_upload_nanoseconds = 1200000ULL;
        require(producer.finish_present(nullptr),
                "First qualifying producer hitch frame failed to report");
        require(producer.page_decode_nanoseconds == 0 && producer.page_upload_nanoseconds == 0,
                "Producer counters did not reset after reporting");

        // Simulate multiple render packets within GPU presented frame 2 whose sum exceeds 8 ms.
        gpu.pipeline_nanoseconds += 3000000ULL;
        gpu.texture_upload_nanoseconds += 4500000ULL; // packet 1
        gpu.texture_upload_nanoseconds += 4000000ULL; // packet 2 -> 8.5 ms total texture_upload
        require(gpu.finish_present(nullptr),
                "Aggregated multi-packet GPU hitch frame failed to report");
        require(gpu.pipeline_nanoseconds == 0 && gpu.texture_upload_nanoseconds == 0,
                "GPU counters did not reset after reporting");

        // Frames 3..61 (59 frames after frame 2): > 8 ms hitches are suppressed by ~60-frame limit,
        // while counters still reset every presented frame.
        for (std::uint64_t frame = 3; frame < 62; ++frame) {
            producer.page_upload_nanoseconds = 12000000ULL;
            gpu.pipeline_nanoseconds = 15000000ULL;
            require(!producer.finish_present(nullptr),
                    "Producer reported before 60 presented frames elapsed");
            require(!gpu.finish_present(nullptr),
                    "GPU reported before 60 presented frames elapsed");
            require(producer.page_upload_nanoseconds == 0 && gpu.pipeline_nanoseconds == 0,
                    "Rate-limited frame did not reset its per-frame durations");
        }

        // Frame 62 (60 frames after frame 2): qualifying hitch reports again.
        producer.page_decode_nanoseconds = 10000000ULL;
        gpu.texture_upload_nanoseconds = 11000000ULL;
        require(producer.finish_present(nullptr),
                "Producer failed to report once 60-frame interval elapsed");
        require(gpu.finish_present(nullptr),
                "GPU failed to report once 60-frame interval elapsed");

        // Early return scope helper still increments present sequence and resets counters.
        {
            producer.page_decode_nanoseconds = 5000000ULL;
            PresentBoundaryScope<ProducerResourceTiming> scope(producer, nullptr);
        }
        require(producer.presented_frame_sequence == 63 &&
                    producer.page_decode_nanoseconds == 0,
                "PresentBoundaryScope did not reset producer counters on scope exit");
    }
    // Timing diagnostics must preserve guest rounding and sticky exceptions.
    for (const bool gpu_owner : {false, true}) {
        std::FILE *stream = std::tmpfile();
        require(stream != nullptr, "Cannot create timing diagnostic fixture");
        std::fenv_t saved_environment;
        require(std::fegetenv(&saved_environment) == 0,
                "Cannot save timing diagnostic FP environment");
        std::feclearexcept(FE_ALL_EXCEPT);
        std::fesetround(FE_DOWNWARD);
        std::feraiseexcept(FE_DIVBYZERO);
        const auto expected_flags = std::fetestexcept(FE_ALL_EXCEPT);
        const auto expected_rounding = std::fegetround();
        volatile std::uint64_t elapsed_nanoseconds = 9500001ULL;
        ProducerResourceTiming producer(true);
        GpuResourceTiming gpu(true);
        producer.page_decode_nanoseconds = elapsed_nanoseconds;
        gpu.pipeline_nanoseconds = elapsed_nanoseconds;
        const bool reported = gpu_owner ? gpu.finish_present(stream)
                                        : producer.finish_present(stream);
        const auto actual_flags = std::fetestexcept(FE_ALL_EXCEPT);
        const auto actual_rounding = std::fegetround();
        std::fesetenv(&saved_environment);
        std::fclose(stream);
        require(reported && actual_flags == expected_flags &&
                    actual_rounding == expected_rounding,
                "Resource timing log changed native floating-point state");
    }

}

#include "prepared_environment_checks.inc"

namespace measured_donor_checks {
using namespace mw34::donor;

double error(const Mat &a, const Mat &b) {
    double e = 0;
    for (unsigned i = 0; i < 16; ++i)
        e = std::max(e, std::abs(a[i] - b[i]));
    return e;
}
Rig fixture() {
    Rig r;
    auto bone = [&](const char *name, const char *control, int parent, Vec p) {
        r.bones.push_back({name, control, parent, translate(identity(), p)});
        r.reference.emplace(control, r.bones.back().rest);
    };
    bone("Pelvis", "hip", -1, {0, 0, 4});
    bone("Torso_Twist", "torso", 0, {0, 0, 5});
    bone("Upperarm_Left", "larm", 1, {0, 2, 5});
    bone("Forearm_Left", "lhand", 2, {1, 2, 4});
    bone("Upperarm_Right", "rarm", 1, {0, -2, 5});
    bone("Forearm_Right", "rhand", 4, {1, -2, 4});
    bone("Thigh_Left", "lthigh", 0, {0, 1, 4});
    bone("Calf_Left", "lcalf", 6, {1, 1, 2});
    bone("Foot0_Left", "lfoot", 7, {0, 1, .5});
    bone("Thigh_Right", "rthigh", 0, {0, -1, 4});
    bone("Calf_Right", "rcalf", 9, {1, -1, 2});
    bone("Foot0_Right", "rfoot", 10, {0, -1, .5});
    r.walk_z = {.5, .5};
    return r;
}
void lengths(const Rig &r, const Pose &p) {
    for (auto edge :
         std::array<std::pair<unsigned, unsigned>, 4>{{{6, 7}, {7, 8}, {9, 10}, {10, 11}}}) {
        require(std::abs(length(sub(position(r.bones[edge.first].rest),
                                    position(r.bones[edge.second].rest))) -
                         length(sub(position(p.world[edge.first]),
                                    position(p.world[edge.second])))) < 1e-9,
                "fixed donor limb length");
    }
}
Rig hinged_fixture() {
    auto r = fixture();
    r.hinge_axes = true;
    auto helper = [&](const std::string &name, int parent, Vec p) {
        r.bones.push_back({name, "", parent, translate(identity(), p)});
    };
    for (const auto &side : std::array<std::string, 2>{"Left", "Right"}) {
        const bool left = side == "Left";
        const int thigh = left ? 6 : 9, calf = left ? 7 : 10, foot = left ? 8 : 11,
                  arm = left ? 2 : 4, forearm = left ? 3 : 5;
        helper("HingeAxis_Calf_" + side, thigh,
               position(r.bones[static_cast<std::size_t>(calf)].rest));
        helper("HingeAxis_Foot0_" + side, calf,
               position(r.bones[static_cast<std::size_t>(foot)].rest));
        helper("HingeAxis_Forearm_" + side, arm,
               position(r.bones[static_cast<std::size_t>(forearm)].rest));
        helper("KneeHousing_" + side, thigh,
               position(r.bones[static_cast<std::size_t>(calf)].rest));
        for (int i = 0; i < 4; ++i)
            helper("Sole_" + side + "_" + std::to_string(i), foot,
                   {(i & 1) ? .8 : -.8, (left ? 1. : -1.) + ((i & 2) ? .3 : -.3), 0});
    }
    return r;
}
void hinge_checks() {
    auto r = hinged_fixture();
    const auto original = r.reference;
    const auto stand = retarget(r, original, 0);
    for (size_t i = 0; i < r.bones.size(); ++i)
        require(error(stand.world[i], r.bones[i].rest) < 1e-9,
                "hinged stand retains every rest frame");
    for (int sample = 0; sample < 40; ++sample) {
        auto pose = original;
        const double t = sample * .157;
        for (const auto &name : std::array<std::string, 2>{"lfoot", "rfoot"}) {
            pose.at(name)[3] += .3 * std::sin(t);
            pose.at(name)[7] += .4 * std::cos(t);
            pose.at(name)[11] += .25;
            pose.at(name) = translate(
                product(hinge_rotation({0, 1, 0}, .2 * std::sin(t)), rotation(pose.at(name))),
                position(pose.at(name)));
        }
        // Intentionally request a compound elbow rotation; its hinge must reject twist.
        pose.at("lhand") =
            translate(product(hinge_rotation({1, 0, 0}, .4), hinge_rotation({0, 1, 0}, .5)),
                      position(pose.at("lhand")));
        const auto p = retarget(r, pose, 1);
        lengths(r, p);
        for (auto edge : std::array<std::pair<unsigned, unsigned>, 6>{
                 {{6, 7}, {9, 10}, {2, 3}, {4, 5}, {7, 8}, {10, 11}}})
            require(length(sub(vector(p.world[edge.first], {0, 1, 0}),
                               vector(p.world[edge.second], {0, 1, 0}))) < 1e-9,
                    "measured hinge axle stays coaxial");
        for (size_t i = 0; i < r.bones.size(); ++i)
            if (r.bones[i].name.rfind("Sole_", 0) == 0)
                require(position(p.world[i])[2] >= -1e-8,
                        "footprint contact does not penetrate ground");
        auto moved = pose;
        for (auto &[name, m] : moved)
            m = translate(m, add(position(m), {4, -2, 0}));
        const auto q = retarget(r, moved, 1);
        for (size_t i = 0; i < p.world.size(); ++i)
            require(error(q.world[i],
                          translate(p.world[i], add(position(p.world[i]), {4, -2, 0}))) < 1e-9,
                    "hinged root travel remains controller driven");
    }
    // A tall controller swing must not pull a short donor's knee up to its hip.
    auto marching = original;
    marching.at("lfoot")[11] += 3.;
    marching.at("rfoot")[11] += 3.;
    const auto low_step = retarget(r, marching, 1);
    for (auto side : std::array<std::array<unsigned, 3>, 2>{{{6, 7, 8}, {9, 10, 11}}}) {
        const double leg =
            length(sub(position(r.bones[side[0]].rest), position(r.bones[side[1]].rest))) +
            length(sub(position(r.bones[side[1]].rest), position(r.bones[side[2]].rest)));
        double minimum = 1e300;
        for (size_t i = 0; i < r.bones.size(); ++i)
            if (r.bones[i].parent == static_cast<int>(side[2]) &&
                r.bones[i].name.rfind("Sole_", 0) == 0)
                minimum = std::min(minimum, position(low_step.world[i])[2]);
        require(minimum > 0 && minimum <= .08 * leg + 1e-8,
                "controller lift is bounded to donor leg proportions");
        require(position(low_step.world[side[1]])[2] < position(low_step.world[side[0]])[2] - .5,
                "walking knee remains below the hip");
    }
    // A long stride must retain the clearance needed to avoid a new reach clamp.
    auto long_stride = marching;
    long_stride.at("lfoot")[3] = 3.;
    const auto long_step = retarget(r, long_stride, 1);
    lengths(r, long_step);
    require(!long_step.reach_clamps, "long strides retain necessary controller clearance");
    // An oblique, valid ankle frame exposed an oscillating contact solve. Never
    // silently return that last pose with penetrated soles and no reach warning.
    auto oblique = r;
    for (auto &bone : oblique.bones)
        if (bone.name == "HingeAxis_Foot0_Left")
            bone.rest =
                translate(product(hinge_rotation({1, 0, 0}, .7), hinge_rotation({0, 0, 1}, .7)),
                          position(bone.rest));
    auto adverse = original;
    adverse.at("lfoot") = translate(product(product(hinge_rotation({1, 0, 0}, -1.2604103704185106),
                                                    hinge_rotation({0, 1, 0}, -.28769548245009124)),
                                            hinge_rotation({0, 0, 1}, -.44237892405550272)),
                                    {-.18757766967971279, 1.65310343749380917, .5});
    const auto oblique_pose = retarget(oblique, adverse, 0);
    double oblique_floor = 1e300;
    for (size_t i = 0; i < oblique.bones.size(); ++i)
        if (oblique.bones[i].name.rfind("Sole_Left_", 0) == 0)
            oblique_floor = std::min(oblique_floor, position(oblique_pose.world[i])[2]);
    require(std::abs(oblique_floor) < 1e-8,
            "oblique contact converges instead of oscillating below ground");
    auto impossible = original;
    impossible.at("hip")[11] += 100.;
    bool unresolved = false;
    try {
        retarget(r, impossible, 0);
    } catch (const std::runtime_error &e) {
        unresolved = std::string(e.what()).find("contact did not converge") != std::string::npos;
    }
    require(unresolved, "impossible contact is rejected instead of silently penetrating");
    require(r.reference == original, "hinged solver does not change original controller inputs");
    for (int kind = 0; kind < 3; ++kind) {
        auto invalid = r;
        if (kind == 0)
            invalid.bones[12].name = "MissingAxis";
        if (kind == 1)
            invalid.bones[16].parent = 0;
        if (kind == 2)
            invalid.bones.resize(18);
        bool rejected = false;
        try {
            retarget(invalid, original, 0);
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "malformed hinge metadata rejected");
    }
}
void shoulder_checks() {
    auto rig = hinged_fixture();
    rig.shoulder_limits = true;
    auto find = [](const Rig &r, const std::string &name) {
        for (std::size_t i = 0; i < r.bones.size(); ++i)
            if (r.bones[i].name == name)
                return i;
        throw std::runtime_error("missing test bone: " + name);
    };
    for (const std::string side : {"Left", "Right"}) {
        const auto upper = find(rig, "Upperarm_" + side);
        const auto origin = position(rig.bones[upper].rest);
        for (const auto &limit : std::array<std::pair<std::string, double>, 3>{
                 {{"Axis", 0}, {"Min", -.4}, {"Max", .3}}})
            rig.bones.push_back({"Hinge" + limit.first + "_Upperarm_" + side, "", 1,
                                 translate(hinge_rotation({0, 1, 0}, limit.second), origin)});
        rig.bones.push_back({"Guard_" + side, "", 1, translate(identity(), origin)});
    }
    const auto original = rig.reference;
    const auto stand = retarget(rig, original, 0);
    for (std::size_t i = 0; i < rig.bones.size(); ++i)
        require(error(stand.world[i], rig.bones[i].rest) < 1e-9,
                "limited shoulder stand retains rest pose");
    for (const std::string side : {"Left", "Right"})
        for (double requested : {-1., -.4, -.1, 0., .2, .3, 1.}) {
            auto pose = original;
            const std::string prefix = side == "Left" ? "l" : "r";
            const auto upper = find(rig, "Upperarm_" + side), lower = find(rig, "Forearm_" + side),
                       guard = find(rig, "Guard_" + side);
            pose.at(prefix + "arm") = translate(hinge_rotation({0, 1, 0}, requested),
                                                position(original.at(prefix + "arm")));
            pose.at(prefix + "hand") = translate(hinge_rotation({0, 1, 0}, requested + .2),
                                                 position(original.at(prefix + "hand")));
            const auto out = retarget(rig, pose, 0);
            require(error(rotation(out.world[upper]),
                          hinge_rotation({0, 1, 0}, std::clamp(requested, -.4, .3))) < 1e-9,
                    "shoulder respects authored travel limits");
            require(length(sub(position(out.world[upper]), position(rig.bones[upper].rest))) < 1e-9,
                    "limited shoulder stays in socket");
            require(error(product(inverse(rotation(out.world[upper])), rotation(out.world[lower])),
                          hinge_rotation({0, 1, 0}, .2)) < 1e-9,
                    "shoulder clamp preserves independent elbow flex");
            require(error(out.world[guard], rig.bones[guard].rest) < 1e-9,
                    "shoulder guard stays with torso");
        }
    // The shoulder envelope is relative to a moving torso, including its sockets.
    for (const std::string side : {"Left", "Right"})
        for (double requested : {-1., 1.}) {
            auto pose = original;
            const std::string prefix = side == "Left" ? "l" : "r";
            const auto torso_rotation = hinge_rotation({0, 0, 1}, .37);
            pose.at("torso") = translate(torso_rotation, position(original.at("torso")));
            pose.at(prefix + "arm") =
                translate(product(torso_rotation, hinge_rotation({0, 1, 0}, requested)),
                          position(original.at(prefix + "arm")));
            pose.at(prefix + "hand") =
                translate(product(torso_rotation, hinge_rotation({0, 1, 0}, requested + .2)),
                          position(original.at(prefix + "hand")));
            const auto out = retarget(rig, pose, 0);
            const auto torso = product(out.world[1], inverse(rig.bones[1].rest));
            const auto upper = find(rig, "Upperarm_" + side), lower = find(rig, "Forearm_" + side),
                       guard = find(rig, "Guard_" + side);
            require(length(sub(position(out.world[upper]),
                               point(torso, position(rig.bones[upper].rest)))) < 1e-9,
                    "rotating torso carries the shoulder socket");
            require(error(out.world[guard], product(torso, rig.bones[guard].rest)) < 1e-9,
                    "fixed guard follows rotating torso");
            require(error(rotation(out.world[upper]),
                          product(torso_rotation,
                                  hinge_rotation({0, 1, 0}, std::clamp(requested, -.4, .3)))) <
                        1e-9,
                    "shoulder limits remain torso relative");
            require(error(product(inverse(rotation(out.world[upper])), rotation(out.world[lower])),
                          hinge_rotation({0, 1, 0}, .2)) < 1e-9,
                    "rotating torso preserves independent elbow flex");
        }
    for (int kind = 0; kind < 10; ++kind) {
        auto invalid = rig;
        const auto axis = find(invalid, "HingeAxis_Upperarm_Left"),
                   minimum = find(invalid, "HingeMin_Upperarm_Left");
        switch (kind) {
        case 0:
            invalid.hinge_axes = false;
            break;
        case 1:
            invalid.bones[find(invalid, "HingeMax_Upperarm_Left")].name = "MissingMaximum";
            break;
        case 2:
            invalid.bones[axis].parent = 2;
            break;
        case 3:
            invalid.bones[axis].rest[3] += .01;
            break;
        case 4:
            invalid.bones[axis].rest[2] = 0;
            invalid.bones[axis].rest[6] = 1;
            invalid.bones[axis].rest[10] = 0;
            break;
        case 5:
            for (auto i : {1, 5, 9})
                invalid.bones[minimum].rest[static_cast<std::size_t>(i)] *= -1;
            break;
        case 6:
            invalid.bones[minimum].rest =
                translate(hinge_rotation({0, 1, 0}, .2), position(invalid.bones[minimum].rest));
            break;
        case 7:
            invalid.bones[axis].rest[0] = std::numeric_limits<double>::quiet_NaN();
            break;
        case 8:
            invalid.bones[axis].control = "torso";
            break;
        case 9:
            invalid.bones[find(invalid, "Upperarm_Left")].parent = 0;
            break;
        }
        bool rejected = false;
        try {
            retarget(invalid, original, 0);
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "malformed shoulder metadata rejected");
    }
    auto unlimited = rig;
    unlimited.shoulder_limits = false;
    auto pose = original;
    pose.at("larm") = translate(hinge_rotation({0, 1, 0}, -1.), position(original.at("larm")));
    pose.at("lhand") = translate(hinge_rotation({0, 1, 0}, -1.), position(original.at("lhand")));
    const auto legacy = retarget(unlimited, pose, 0);
    require(error(rotation(legacy.world[find(unlimited, "Upperarm_Left")]),
                  hinge_rotation({0, 1, 0}, -1.)) < 1e-9,
            "non-opted-in shoulders retain full legacy motion");
    require(rig.reference == original, "shoulder solver preserves controller references");
}
void admission_checks() {
    constexpr auto read = platform::prepared::read_mesh;
    for (const auto flags : {0u, 1u, 2u, 3u, 8u, 9u, 24u, 25u}) {
        auto bytes = prepared_fixture::build_valid_v4_mesh();
        bytes[20] = static_cast<char>(flags);
        std::istringstream input(bytes);
        const auto prepared = read(input);
        const auto rig = platform::prepared::rig_for(prepared.rig);
        require(rig.ground_reference == (flags == 1 || flags == 9 || flags == 25), "Unexpected ground-reference mode");
        require(rig.source_joint_pose == (flags == 2 || flags == 3), "Atlas source mode drift");
        require(rig.authored_arm_rest == (flags == 3), "Atlas authored arm mode drift");
        require(rig.hinge_axes == ((flags & 8) != 0), "Unexpected measured-hinge mode");
        require(rig.shoulder_limits == ((flags & 16) != 0), "Unexpected shoulder-limit mode");
    }
    for (const auto flags : {4u, 6u, 7u, 10u, 16u, 17u, 26u, 32u}) {
        auto bytes = prepared_fixture::build_valid_v4_mesh();
        bytes[20] = static_cast<char>(flags);
        rejects(bytes, read);
    }

    // Old measured mode used the same low values later assigned to Atlas.
    for (const auto flags : {2u, 3u}) {
        auto bytes = prepared_fixture::build_valid_v4_mesh();
        bytes[20] = static_cast<char>(flags);
        bytes.replace(64, 18, "HingeAxis_Calf_Lef");
        rejects(bytes, read);
    }

    platform::prepared::Mesh prepared;
    prepared.version = 4;
    prepared.rig.hinge_axes = true;
    const auto rig = hinged_fixture();
    for (const auto &bone : rig.bones)
        prepared.rig.bones.push_back({bone.name, bone.control, bone.parent, bone.rest});
    for (const auto &[name, frame] : rig.reference)
        prepared.rig.references.push_back({name, frame});
    platform::prepared::validate_mech_rig(prepared);
    const auto reject_rig = [](const platform::prepared::Mesh &mesh, const char *reason) {
        bool rejected = false;
        try {
            platform::prepared::validate_mech_rig(mesh);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, reason);
    };
    auto malformed = prepared;
    for (auto &bone : malformed.rig.bones)
        if (bone.name == "HingeAxis_Calf_Left")
            bone.parent = -1;
    reject_rig(malformed, "Malformed measured rig passed shared model admission");

    malformed = prepared;
    const auto &calf = rig.bones[7];
    for (auto &bone : malformed.rig.bones)
        if (bone.name == "Foot0_Left")
            bone.rest = calf.rest;
    reject_rig(malformed, "Degenerate knee chain passed shared model admission");

    malformed = prepared;
    const auto toe = translate(identity(), {0, 1, 0});
    auto axis = toe;
    axis[5] = 1e-11;
    malformed.rig.bones.push_back({"ToeFront_Left", "ltoe02", 8, toe});
    malformed.rig.references.push_back({"ltoe02", toe});
    malformed.rig.bones.push_back({"HingeAxis_ToeFront_Left", "", 8, toe});
    platform::prepared::validate_mech_rig(malformed);
    malformed.rig.bones.back().rest = axis;
    reject_rig(malformed, "Degenerate optional toe hinge passed shared model admission");
}

} // namespace measured_donor_checks

void checks() {
  check_environment_packs();
  std::istringstream tex_input(textures());
  const auto tex = platform::prepared::read_textures(tex_input);
  require(tex.images.size() == 1 &&
              tex.images[0].pixels == std::vector<uint16_t>{0xf800, 0x07e0},
          "RGB565 material pixels changed");
  const auto read_normals = [&](std::istream &input) {
    return platform::prepared::read_normals(input, tex);
  };
  std::istringstream normal_input(prepared_fixture::normals(0x40ff8080));
  const auto normals = read_normals(normal_input);
  require(normals.images.size() == 1 &&
              normals.images[0].pixels[0] == 0x40ff8080,
          "Normal bytes or authored alpha changed");
  std::istringstream absent_input(prepared_fixture::normals(0, true));
  require(read_normals(absent_input).bindings[0] ==
              platform::prepared::no_normal,
          "Explicit absent normal binding was lost");
  const auto normal_bytes = prepared_fixture::normals();
  rejects(normal_bytes.substr(0, normal_bytes.size() - 1), read_normals);
  rejects(normal_bytes + "extra", read_normals);
  for (size_t offset : {size_t(6), size_t(8), size_t(16), size_t(20),
                        size_t(52), size_t(60), size_t(68)}) {
    auto bad = normal_bytes;
    bad[offset] ^= char(0x7f);
    rejects(bad, read_normals);
  }
    for (unsigned version = 1; version <= 6; ++version) {
        const auto data = mesh(version);
        std::istringstream input(data);
        const auto parsed = platform::prepared::read_mesh(input);
        require(parsed.version == version && parsed.batches.size() == 1 &&
                    parsed.batches[0].vertices.size() == 3,
                "Prepared mesh layout changed");
        platform::prepared::validate_bindings(parsed, tex);
        rejects(data.substr(0, data.size() - 1), platform::prepared::read_mesh);
        rejects(data + "extra", platform::prepared::read_mesh);
    }
    auto bad_mesh = mesh(2);
    bad_mesh[8] = 0;
    rejects(bad_mesh, platform::prepared::read_mesh);
    bad_mesh = mesh(2);
    bad_mesh.replace(bad_mesh.size() - 4, 4, std::string("\0\0\x80\x7f", 4));
    rejects(bad_mesh, platform::prepared::read_mesh);
    auto bad_texture = textures();
    bad_texture[16] = 1;
    rejects(bad_texture, platform::prepared::read_textures);
    bad_texture = textures();
    bad_texture[52] = 0;
    rejects(bad_texture, platform::prepared::read_textures);
    rejects(textures() + "extra", platform::prepared::read_textures);
    rejects(textures().substr(0, textures().size() - 1), platform::prepared::read_textures);
    auto *root = zcls::object3d_create();
    require(root != nullptr, "Could not create an authored model tree");
    auto identity = std::make_shared<zcls::SourceAsset>();
    identity->name = "mech_authored.flt";
    root->source_asset = identity;
    root->source_asset_root = true;
    auto *copy = zcls::tree_copy(root, 0, 0);
    require(copy && copy->source_asset == root->source_asset && copy->source_asset_root,
            "Model-tree copy lost source identity");
    zcls::tree_destroy(copy);
    zcls::tree_destroy(root);
    const auto saved_fog = zmod::fog();
    const auto saved_calc = zmod::fog_calc();
    zmod::fog() = {};
    auto &fog = zmod::fog();
    fog.on = 1;
    fog.far_range = 10;
    fog.far_sq = 100;
    fog.inv_range = .1f;
    fog.alt_high = 10;
    fog.inv_alt = .1f;
    zmod::fog_calc().camera_to_world[1][1] = 1;
    const float vertices[][3] = {{0, 0, 0}, {0, -1, 100}, {0, 11, 100}, {0, 5, 100}};
    const float expected[] = {0, 1, 0, .5f};
    zmod::fog_calc().verts = vertices;
    require(zmod::fog_vertices(4) == 1, "Native vertex fog did not report visible fog");
    for (unsigned i = 0; i < 4; ++i)
        require(zmod::fog_at(vertices[i]) == expected[i] &&
                    zmod::fog_calc().factor[i] == expected[i],
                "Prepared/native fog sampling changed near/far or altitude semantics");
    {
        zmod::ScopedRenderFog scope(800.0f, 800.0f);
        // POPIN-B deliberately revises the altitude-escape expectation: high terrain
        // still escapes mission haze inside the clear region, but never escapes the edge.
        const float elevated[][3] = {{0, 500, 600}, {0, 500, 700},
                                      {0, 500, 750}, {0, 500, 800}};
        const float edge_expected[] = {0, 0, .5f, 1};
        zmod::fog_calc().verts = elevated;
        require(zmod::fog_vertices(4) == 1, "Elevated terrain skipped edge fog");
        for (unsigned i = 0; i < 4; ++i)
            require(std::abs(zmod::fog_at(elevated[i]) - edge_expected[i]) < 1e-6f &&
                        std::abs(zmod::fog_calc().factor[i] - edge_expected[i]) < 1e-6f,
                    "Altitude escape leaked through the render edge band");
    }
    zmod::fog() = saved_fog;
    zmod::fog_calc() = saved_calc;
}

// An invalid binding fails inside the synchronous producer callback. Both its
// visual scope and the native matrix push must unwind before another frame.
void check_producer_unwind() {
    struct RejectingRenderer : platform::Render3D {
        bool ended = false;
        bool wants_model_context() const override { return true; }
        void begin_model_draw(const platform::ModelDrawContext &) override {
            throw std::runtime_error("authored binding rejection");
        }
        void end_model_draw() noexcept override { ended = true; }
        int32_t create_texture(int, int, const uint8_t *, uint8_t) override { return 0; }
        void release_texture(int32_t) override {}
        void update_texture(int32_t, int, int, const uint8_t *) override {}
        void set_viewport(int, int, int, int) override {}
        void clear(bool, uint8_t, uint8_t, uint8_t) override {}
        void begin_scene() override {}
        void end_scene() override {}
        void draw(platform::Primitive, const platform::TLVertex *, int,
                  const platform::DrawState &) override {}
        void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
        void present() override {}
    } renderer;
    const auto saved_stack = zmth::matrix_stack();
    const auto saved_view = zmth::view();
    const auto saved_draw = zmod::draw_state();
    auto *saved_renderer = zvid::render3d();
    zmth::reset_stack();
    zmth::Mat34 root{};
    zmth::push(&root);
    zmth::load_identity();
    zmth::view().view = root;
    const auto depth = zmth::matrix_stack().top;
    zcls::Node node{};
    zmod::Model model{};
    node.model = &model;
    zvid::set_render3d(&renderer);
    bool rejected = false;
    try {
        zmod::draw_model(&node, 0);
    } catch (const std::runtime_error &error) {
        rejected = std::string(error.what()) == "authored binding rejection";
    }
    const bool balanced =
        zmth::matrix_stack().top == depth && zmth::matrix_stack().slot[depth] == &root;
    zvid::set_render3d(saved_renderer);
    zmth::matrix_stack() = saved_stack;
    zmth::view() = saved_view;
    zmod::draw_state() = saved_draw;
    require(rejected && renderer.ended && balanced,
            "Model rejection did not unwind the native matrix/visual scopes");
}
} // namespace

int main(int argc, char **argv) {
    try {
      if (argc >= 3 && std::string(argv[1]) == "--check-environment") {
        std::vector<std::string> roots;
        for (int i = 2; i < argc; ++i)
          roots.emplace_back(argv[i]);
        const auto admitted = platform::prepared::load_environment_packs(roots);
        std::printf(
            "Environment selection: %zu regions, %zu banks, identity=%s\n",
            admitted.regions.size(), admitted.banks.size(),
            admitted.identity.c_str());
      } else if ((argc == 4 || argc == 5) &&
                 std::string(argv[1]) == "--check") {
        std::ifstream mesh_input(std::filesystem::u8path(argv[2]),
                                 std::ios::binary),
            texture_input(std::filesystem::u8path(argv[3]), std::ios::binary);
        if (!mesh_input || !texture_input)
          throw std::runtime_error(
              "Cannot open the selected prepared components");
        const auto geometry = platform::prepared::read_mesh(mesh_input);
        const auto materials = platform::prepared::read_textures(texture_input);
        platform::prepared::validate_bindings(geometry, materials);
        if (argc == 5) {
          std::ifstream normal_input(std::filesystem::u8path(argv[4]),
                                     std::ios::binary);
          if (!normal_input)
            throw std::runtime_error("Cannot open selected normal component");
          const auto normals =
              platform::prepared::read_normals(normal_input, materials);
          std::printf("BWNRM: %zu images; ", normals.images.size());
        }
        std::printf("BWMESH%u: %zu batches; BWTEX1: %zu images\n",
                    geometry.version, geometry.batches.size(),
                    materials.images.size());
      } else if (argc == 1) {
        checks();
        measured_donor_checks::admission_checks();
        measured_donor_checks::hinge_checks();
        measured_donor_checks::shoulder_checks();
        check_normal_codec();
        check_bwnrm_formats();
        check_surface_materials_contract();
        check_world_normals_lru_and_precedence();
        check_resource_timing_and_rate_limit();
        check_producer_unwind();
        std::printf(
            "All prepared visual, normal, and surface material contract "
            "checks passed successfully.\n");
      } else
        throw std::runtime_error(
            "usage: mw3prepared_checks [--check MESH TEXTURES [NORMALS]]");
      return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
