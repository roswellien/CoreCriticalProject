#ifdef _MSC_VER
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#endif
#include "renderer/headlight_catalog.hpp"
#include "renderer/headlight_original_binding.hpp"
#include "renderer/headlight_spotlight.hpp"
#include "renderer/mech_headlights.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

namespace {
unsigned checks = 0;
void require(bool value, const char *message) {
    ++checks;
    if (!value)
        throw std::runtime_error(message);
}
using namespace mw34::headlights;
void check_envelope() {
    Envelope full{true, 0, 0}, split{true, 0, 0};
    full.advance(.1, 1, false);
    require(std::abs(full.current - (1 - std::exp(-3.7446653419424887 * .1))) < 1e-12,
            "fade differs from independent exponential");
    split.advance(.05, 1, false);
    split.advance(.05, 2, false);
    require(std::abs(full.current - split.current) < 1e-12, "fade depends on timestep splitting");
    const double prior = full.current;
    full.advance(0, 2, false);
    require(full.current == prior && full.tick == 2, "pause advanced fade");
    full.advance(.2, 2, false);
    require(full.current == prior, "repeated tick advanced fade");
    for (double seconds : {-1.0, std::numeric_limits<double>::quiet_NaN()}) {
        bool rejected = false;
        try {
            full.advance(seconds, 3, false);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected && full.current == prior && full.tick == 2 && full.desired,
                "invalid delta mutated envelope or was accepted");
    }
    full.advance(0, 2, true);
    require(!full.desired && full.current == 0 && full.tick == 2,
            "paused shutdown did not retire immediately");
    Envelope invalid{true, 2, 7};
    bool rejected = false;
    try {
        invalid.advance(.1, 8, false);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && invalid.current == 2 && invalid.tick == 7,
            "invalid current was accepted or changed");
}
void check_edge() {
    Edge edge;
    require(!edge.sample(true, true), "initial held input triggered");
    require(!edge.sample(false, true), "release triggered");
    require(edge.sample(true, true), "released edge did not arm");
    require(!edge.sample(true, true), "held input repeated");
    require(!edge.sample(true, false), "disabled input triggered");
    require(!edge.sample(true, true), "reenabling held input triggered");
    require(!edge.sample(false, true) && edge.sample(true, true),
            "release did not rearm after disable");
}
void check_retirement() {
    Owner owner;
    owner.generation = 9;
    owner.bind_root(10);
    owner.valid_emitters = {{"left", true}, {"right", true}};
    owner.source_ancestry = {{"left", {10, 42, 43}}, {"right", {10, 42, 44}}};
    owner.bind_root(10);
    require(owner.valid_emitters.size() == 2 && owner.generation == 9,
            "same root changed lifetime");
    require(!owner.retire_node(42, 8) && owner.retired_emitters.empty() &&
                owner.valid_emitters.at("left"),
            "stale generation retired a current lamp");
    require(!owner.retire_node(0, 9) && owner.retired_emitters.empty(),
            "zero node changed retirement");
    require(!owner.retire_node(999, 9) && owner.retired_emitters.empty(),
            "unrelated node reported retirement");
    require(owner.retire_node(42, 9), "current generation retirement rejected");
    require(!owner.valid_emitters.at("left") && !owner.valid_emitters.at("right") &&
                owner.retired_emitters.size() == 2,
            "saved ancestor did not retire every mounted lamp");
    owner.bind_root(20);
    require(owner.root == 20 && owner.generation == 9 && owner.retired_emitters.size() == 2 &&
                owner.valid_emitters.empty() && owner.source_ancestry.empty(),
            "root change repaired damage or changed generation");
    owner.valid_emitters["new"] = true;
    owner.source_ancestry["new"] = {20, 50};
    require(owner.retire_node(20, 9) && owner.root == 0 && owner.source_ancestry.empty() &&
                owner.valid_emitters.empty() && owner.generation == 9,
            "root retirement kept node identities");

    Owner limb_owner;
    limb_owner.generation = 1;
    limb_owner.bind_root(10);
    limb_owner.valid_emitters = {{"torso_lamp", true}, {"arm_lamp", true}};
    limb_owner.source_ancestry = {{"torso_lamp", {10, 100}}, {"arm_lamp", {10, 100, 200, 201}}};
    require(limb_owner.retire_node(200, 1), "retiring severed arm node should succeed");
    require(limb_owner.valid_emitters.at("torso_lamp"), "torso lamp should survive severed arm");
    require(!limb_owner.valid_emitters.at("arm_lamp"), "arm lamp should be marked invalid");
    require(limb_owner.retired_emitters.count("arm_lamp") == 1,
            "arm lamp should be in retired set");
    require(limb_owner.retired_emitters.count("torso_lamp") == 0,
            "torso lamp should not be retired");
}
void check_player_state() {
    PlayerState player;
    player.update(1, 10, 1, 0, false, false, true);
    player.update(1, 10, 1, 0, false, true, true);
    require(!player.owner.envelope.desired, "duplicate tick accepted input");
    player.update(1, 10, 2, .1, false, true, true);
    require(player.owner.envelope.desired && player.owner.envelope.current > 0,
            "player edge did not start fade");
    player.owner.retired_emitters.insert("left");
    player.update(1, 0, 3, 0, false, true, true);
    player.update(1, 20, 4, 0, false, true, true);
    require(player.owner.envelope.desired && player.owner.retired_emitters.count("left") == 1,
            "temporary root loss reset actor state");
    player.update(1, 20, 4, 0, true, true, true);
    require(!player.owner.envelope.desired && player.owner.envelope.current == 0,
            "shutdown did not clear light on repeated tick");
    player.update(2, 20, 5, .1, false, true, true);
    require(player.owner.generation == 2 && player.owner.retired_emitters.empty() &&
                !player.owner.envelope.desired,
            "replacement actor inherited retired lamps or held input");
}
void check_spotlight() {
    Lamp lamp;
    lamp.id = "test_lamp";
    lamp.space = "guest_node";
    lamp.attachment = "torso";
    lamp.position = {1.0f, 2.0f, 3.0f};
    lamp.direction = {0.0f, 0.0f, -1.0f};
    lamp.color = {1.0f, 0.9f, 0.8f};
    lamp.intensity = 4.0f;
    lamp.range = 100.0f;
    lamp.inner_angle = 10.0f;
    lamp.outer_angle = 30.0f;

    std::array<double, 16> identity_world{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    require(!spotlight(lamp, identity_world, 0.0, 1), "spotlight accepted zero envelope");
    require(!spotlight(lamp, identity_world, -0.5, 1), "spotlight accepted negative envelope");
    require(!spotlight(lamp, identity_world, 1.5, 1), "spotlight accepted >1 envelope");
    require(!spotlight(lamp, identity_world, 1.0, 0), "spotlight accepted zero source");

    Lamp donor_lamp = lamp;
    donor_lamp.space = "donor_bone";
    auto donor_cand = spotlight(donor_lamp, identity_world, 1.0, 1);
    require(donor_cand.has_value(), "valid donor_bone spotlight rejected");
    require(donor_cand->source == 1, "donor_bone spotlight source mismatch");

    Lamp invalid_space_lamp = lamp;
    invalid_space_lamp.space = "invalid_space";
    require(!spotlight(invalid_space_lamp, identity_world, 1.0, 1),
            "spotlight accepted invalid space");

    auto cand = spotlight(lamp, identity_world, 0.5, 42);
    require(cand.has_value(), "valid spotlight rejected");
    require(cand->source == 42, "spotlight source mismatch");
    require(cand->light.start[0] == 1.0f && cand->light.start[1] == 2.0f &&
                cand->light.start[2] == 3.0f,
            "spotlight position mismatch");
    require(cand->light.start[3] == 100.0f, "spotlight range mismatch");
    require(cand->light.end[0] == 0.0f && cand->light.end[1] == 0.0f && cand->light.end[2] == -1.0f,
            "spotlight direction mismatch");
    require(cand->light.end[3] == 2.0f, "spotlight type mismatch");
    require(cand->light.color[3] == 2.0f, "spotlight intensity not scaled by envelope");

    std::array<double, 16> rotated_world{0, 0, 1, 10, 0, 1, 0, 20, -1, 0, 0, 30, 0, 0, 0, 1};
    auto trans_cand = spotlight(lamp, rotated_world, 1.0, 1);
    require(trans_cand.has_value(), "transformed spotlight rejected");
    require(std::abs(trans_cand->light.start[0] - 13.0f) < 1e-4 &&
                std::abs(trans_cand->light.start[1] - 22.0f) < 1e-4 &&
                std::abs(trans_cand->light.start[2] - 29.0f) < 1e-4,
            "transformed position mismatch");
    require(std::abs(trans_cand->light.end[0] - (-1.0f)) < 1e-4 &&
                std::abs(trans_cand->light.end[1] - 0.0f) < 1e-4 &&
                std::abs(trans_cand->light.end[2] - 0.0f) < 1e-4,
            "transformed direction mismatch");
}

void check_catalog() {
    auto make_blob = [](uint32_t profiles, uint32_t start_id, uint32_t kind,
                        const std::string &hash, uint32_t lamps, float inner = 15.0f,
                        float outer = 25.0f, const char *magic_prefix = "MWHDLT1\0") {
        std::string s;
        s.append(magic_prefix, 8);
        auto put_u32 = [&](uint32_t v) { s.append(reinterpret_cast<const char *>(&v), 4); };
        put_u32(profiles);
        for (uint32_t p = 0; p < profiles; ++p) {
            put_u32(start_id + p);
            put_u32(kind);
            put_u32(static_cast<uint32_t>(hash.size()));
            s.append(hash);
            put_u32(0);
            put_u32(0);
            s.append(32, '\x01');
            put_u32(lamps);
            for (uint32_t l = 0; l < lamps; ++l) {
                std::string id = "l_" + std::to_string(l);
                put_u32(static_cast<uint32_t>(id.size()));
                s.append(id);
                std::string sp = "guest_node";
                put_u32(static_cast<uint32_t>(sp.size()));
                s.append(sp);
                std::string att = "hip";
                put_u32(static_cast<uint32_t>(att.size()));
                s.append(att);
                float pos[3] = {0, 0, 0};
                s.append(reinterpret_cast<const char *>(pos), 12);
                float dir[3] = {0, 0, -1.0f};
                s.append(reinterpret_cast<const char *>(dir), 12);
                float col[3] = {1, 1, 1};
                s.append(reinterpret_cast<const char *>(col), 12);
                float params[4] = {3.0f, 315.0f, inner, outer};
                s.append(reinterpret_cast<const char *>(params), 16);
            }
        }
        return s;
    };

    const std::string valid_hash(64, 'a');

    require(is_valid_stock_id(0), "stock_id 0 should be valid");
    require(is_valid_stock_id(18), "stock_id 18 should be valid");
    require(!is_valid_stock_id(7), "elemental stock_id 7 should be invalid");
    require(!is_valid_stock_id(19), "stock_id 19 should be invalid");

    {
        std::stringstream ss(make_blob(1, 0, 0, valid_hash, 1));
        auto profiles = read_stock_catalog(ss);
        require(profiles.size() == 1, "valid catalog single profile mismatch");
        require(profiles[0].stock_id == 0, "stock_id mismatch");
        require(profiles[0].lamps.size() == 1, "lamps count mismatch");
        require(profiles[0].lamps[0].range == 315.0f, "extended stock range mismatch");
    }

    {
        std::stringstream ss(make_blob(1, 18, 0, valid_hash, 1));
        auto profiles = read_stock_catalog(ss);
        require(profiles.size() == 1 && profiles[0].stock_id == 18, "stock_id 18 catalog mismatch");
        require(match_original(profiles, "mech_vulture.flt", valid_hash) != nullptr,
                "match_original failed for stock_id 18 vulture");
    }

    {
        std::stringstream ss(make_blob(1, 19, 0, valid_hash, 1));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted stock_id 19");
    }

    {
        std::stringstream ss(make_blob(1, 0, 0, valid_hash, 1, 15, 25, "BADMAG1\0"));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted bad magic");
    }

    {
        std::stringstream ss(make_blob(19, 0, 0, valid_hash, 1));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted count > 18");
    }

    {
        std::stringstream ss(make_blob(1, 7, 0, valid_hash, 1));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted elemental stock_id 7");
    }

    {
        std::stringstream ss(make_blob(1, 0, 0, valid_hash, 9));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted lamps > 8");
    }

    {
        std::stringstream ss(make_blob(1, 0, 0, valid_hash, 1, 30.0f, 20.0f));
        bool rejected = false;
        try {
            read_stock_catalog(ss);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "catalog accepted inner >= outer angle");
    }

    {
        std::stringstream ss(make_blob(1, 9, 0, valid_hash, 1));
        auto profiles = read_stock_catalog(ss);
        require(match_original(profiles, "mech_madcat.flt", valid_hash) != nullptr,
                "match_original failed");
        require(match_original(profiles, "mech_madcat.flt", std::string(64, 'b')) == nullptr,
                "match_original accepted wrong hash");
        require(match_original(profiles, "mech_bushwacker.flt", valid_hash) == nullptr,
                "match_original accepted wrong member");
    }

    const char *cat_path = std::getenv("MW34_STOCK_HEADLIGHTS");
    if (cat_path) {
        std::ifstream disk_file(cat_path, std::ios::binary);
        if (disk_file) {
            auto disk_profiles = read_stock_catalog(disk_file);
            unsigned stock_profiles = 0, stock_lamps = 0;
            for (const auto &profile : disk_profiles) {
                if (!profile.replacement) {
                    ++stock_profiles;
                    stock_lamps += static_cast<unsigned>(profile.lamps.size());
                }
            }
            require(stock_profiles == 18 && stock_lamps == 93,
                    "real catalog should have 18 stock profiles and 93 stock lamps");
            const auto find_bushwacker = [&](const std::string &mesh_hash) {
                return match_headlight_profile(disk_profiles, "mech_bushwacker.flt",
                    "439dcd024df0f945fab04eb4accf243f8ac90de53b8948e7354aa468961b8f21", mesh_hash);
            };
            if (disk_profiles.size() > stock_profiles) {
                const auto *replacement = find_bushwacker(
                    "3103701d65e32a6ea1f19fa688275fd3da2fc5b5c2f49d9305588543bc3cf316");
                require(replacement && replacement->replacement && replacement->lamps.size() == 6,
                        "installed Bushwacker replacement profile did not round trip");
                require(replacement->lamps.front().space == "mesh_batch",
                        "compiled Bushwacker lost its prepared batch attachment");
                require(find_bushwacker(std::string(64, 'b')) == nullptr,
                        "wrong replacement mesh hash fell back to stock headlamps");
            }
            require(match_original(
                        disk_profiles, "mech_madcat.flt",
                        "2a045eb890655ad5144a759e27a26880805d1d3ce96069613b688db5db6c3565") !=
                        nullptr,
                    "real madcat original match");
        }
    }
}

void check_headlight_lenses() {
    require(max_lens_count == 8, "stock profile lens limit changed");
    require(lens_radius > 0.f && lens_depth_tolerance > 0.f,
            "lens bounds must be positive");

    Lamp lamp;
    lamp.id = "torso_polys-01";
    lamp.space = "guest_node";
    lamp.attachment = "torso_polys";
    lamp.position = {1.75f, 2.70f, -0.21f};
    lamp.direction = {0.0f, 0.0f, -1.0f};
    lamp.color = {1.0f, 0.95f, 0.85f};
    lamp.intensity = 0.80f;
    lamp.range = 315.0f;
    lamp.inner_angle = 15.0f;
    lamp.outer_angle = 25.5f;

    const std::array<double, 16> identity_world{
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::array<double, 16> rotated_world{
        0, 0, 1, 10, 0, 1, 0, 20, -1, 0, 0, 30, 0, 0, 0, 1};

    // Unchanged spotlight data and matching lens pose/fade.
    const auto spot = spotlight(lamp, rotated_world, 0.5, 42);
    const auto lens = lens_emitter(lamp, rotated_world, 0.5, 42);
    require(spot.has_value() && lens.has_value(),
            "valid guest_node lens or spotlight rejected");
    for (unsigned axis = 0; axis < 3; ++axis) {
        require(lens->position[axis] == spot->light.start[axis],
                "lens position diverged from spotlight");
        require(lens->direction[axis] == spot->light.end[axis],
                "lens direction diverged from spotlight");
        require(lens->color[axis] == lamp.color[axis], "lens color mismatch");
    }
    require(lens->fade == 0.5f && lens->radius == lens_radius &&
                lens->depth_tolerance == lens_depth_tolerance,
            "lens fade or bounds mismatch");
    require(spot->light.start[3] == 315.0f && spot->light.end[3] == 2.0f &&
                std::abs(spot->light.color[3] - 0.40f) < 1e-6f,
            "spotlight data changed");

    // Reject donor_bone, invalid fade, zero source, invalid color/bounds/pose.
    Lamp donor = lamp;
    donor.space = "donor_bone";
    require(!lens_emitter(donor, identity_world, 1.0, 1),
            "donor_bone lamp accepted as stock lens");
    require(!lens_emitter(lamp, identity_world, 0.0, 1), "zero fade accepted");
    require(!lens_emitter(lamp, identity_world, -0.1, 1), "negative fade accepted");
    require(!lens_emitter(lamp, identity_world, 1.1, 1), "fade > 1 accepted");
    require(!lens_emitter(lamp, identity_world, std::numeric_limits<double>::quiet_NaN(), 1),
            "NaN fade accepted");
    require(!lens_emitter(lamp, identity_world, 1.0, 0), "zero source accepted");
    require(!lens_emitter(lamp, identity_world, 1.0, 1, 0.0f, lens_depth_tolerance),
            "zero radius accepted");
    require(!lens_emitter(lamp, identity_world, 1.0, 1, lens_radius, 0.0f),
            "zero depth tolerance accepted");
    auto bad_world = identity_world;
    bad_world[3] = std::numeric_limits<double>::quiet_NaN();
    require(!lens_emitter(lamp, bad_world, 1.0, 1), "nonfinite world accepted");
    Lamp bad_color = lamp;
    bad_color.color[0] = -0.1f;
    require(!lens_emitter(bad_color, identity_world, 1.0, 1), "negative color accepted");

    // Packing bounds and row layout (params.z = count, 3 Float4 rows per lens).
    const auto empty = pack_lens_payload({});
    require(empty.has_value() && empty->empty() && empty->row_count() == 0 &&
                empty->params[0] == 0.f && empty->params[1] == 0.f &&
                empty->params[2] == 0.f && empty->params[3] == 0.f,
            "empty lens payload mismatch");

    std::vector<LensEmitter> eight(max_lens_count, *lens);
    eight.back().position[0] += 1.f;
    const auto packed = pack_lens_payload(eight);
    require(packed.has_value() && packed->count == max_lens_count &&
                packed->row_count() == 24 &&
                packed->params[0] == 0.f && packed->params[1] == 0.f &&
                packed->params[2] == 8.f && packed->params[3] == 0.f,
            "eight-lens payload packing mismatch");
    require(packed->rows[0][0] == lens->position[0] &&
                packed->rows[0][3] == lens->radius &&
                packed->rows[1][0] == lens->direction[0] &&
                packed->rows[1][3] == lens->depth_tolerance &&
                packed->rows[2][0] == lens->color[0] &&
                packed->rows[2][3] == lens->fade,
            "packed lens row layout mismatch");
    const auto surface_point = pack_lens_payload(eight, true);
    require(surface_point.has_value() && surface_point->params[3] == 1.f &&
                surface_point->count == packed->count && surface_point->rows == packed->rows,
            "replacement surface-point mode changed the packed mount data");
    require(packed->rows[21][0] == eight.back().position[0],
            "eighth lens position was not packed");

    std::vector<LensEmitter> nine(max_lens_count + 1, *lens);
    require(!pack_lens_payload(nine).has_value(), "payload accepted >8 lenses");
    LensEmitter bad_lens = *lens;
    bad_lens.direction = {0.f, 0.f, 0.f};
    require(!pack_lens_payload({bad_lens}).has_value(), "zero direction packed");

    // Mount ancestry matching: exact mount, transform-only parent, wrong actor,
    // detached subtree, and retired mount handling.
    Lamp hand_lamp = lamp;
    hand_lamp.id = "rhand-04";
    hand_lamp.attachment = "rhand";
    const std::uintptr_t player_root = 100;
    const std::uintptr_t other_root = 900;
    const std::uintptr_t torso_mount = 200;
    const std::uintptr_t rhand_mount = 300;
    const std::uintptr_t rhand_child = 301;
    const std::uintptr_t leg_node = 400;
    const std::vector<LiveLensMount> mounts{
        {lamp, torso_mount, 1}, {hand_lamp, rhand_mount, 2}};

    std::set<std::string> retired;
    const auto torso_match =
        match_live_lens_mounts({torso_mount, player_root}, player_root, mounts, retired);
    require(torso_match.size() == 1 && torso_match[0] == 0,
            "exact mount node did not match");
    const auto child_match =
        match_live_lens_mounts({rhand_child, rhand_mount, player_root}, player_root, mounts,
                               retired);
    require(child_match.size() == 1 && child_match[0] == 1,
            "child of transform-only mount parent did not match");
    require(match_live_lens_mounts({leg_node, player_root}, player_root, mounts, retired).empty(),
            "unrelated limb under same player root matched");
    require(match_live_lens_mounts({torso_mount, other_root}, player_root, mounts, retired).empty(),
            "same-asset wrong actor root matched");
    require(match_live_lens_mounts({rhand_child, rhand_mount}, player_root, mounts, retired).empty(),
            "detached subtree matched without player root");
    require(match_live_lens_mounts({}, player_root, mounts, retired).empty(),
            "empty ancestry matched");
    require(match_live_lens_mounts({torso_mount, player_root}, 0, mounts, retired).empty(),
            "zero owner root matched");

    // Retiring rhand leaves torso active.
    Owner owner;
    owner.generation = 3;
    owner.bind_root(player_root);
    owner.source_ancestry = {
        {lamp.id, {torso_mount, player_root}},
        {hand_lamp.id, {rhand_mount, player_root}}};
    require(owner.retire_node(rhand_mount, 3), "hand mount retirement failed");
    require(match_live_lens_mounts({rhand_child, rhand_mount, player_root}, owner.root, mounts,
                                   owner.retired_emitters)
                .empty(),
            "retired hand mount still matched");
    const auto surviving = match_live_lens_mounts({torso_mount, player_root}, owner.root, mounts,
                                                  owner.retired_emitters);
    require(surviving.size() == 1 && surviving[0] == 0,
            "surviving torso mount lost after hand retirement");
    require(owner.retire_node(player_root, 3) && owner.root == 0,
            "player root retirement failed");
    require(match_live_lens_mounts({torso_mount, player_root}, owner.root, mounts,
                                   owner.retired_emitters)
                .empty(),
            "retired player root still matched");
}
} // namespace
int main() {
    try {
        check_envelope();
        check_edge();
        check_retirement();
        check_player_state();
        check_spotlight();
        check_catalog();
        check_headlight_lenses();
        std::printf("Headlight state: %u checks passed\n", checks);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Headlight state: %s\n", error.what());
        return 1;
    }
}
