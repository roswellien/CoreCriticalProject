// Authored inputs shared with Python; expectations are geometric calculations,
// or the native reader/solver itself, never a second copy of the exporter.
#include "check.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann-json/json.hpp>
#include <vector>

#include "frontend/core_critical/renderer/donor_retarget.hpp"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zsiscript/si_script_json.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_parts.h"

namespace {
using Json = nlohmann::json;
Json fixture() {
    const auto path = std::filesystem::path(__FILE__).parent_path() /
                      "../../../tests/fixtures/donor-gaits/parity-v1.json";
    std::ifstream stream(path);
    Json value;
    stream >> value;
    return value;
}
bool near(float first, float second, float tolerance = 1e-5f) {
    return std::abs(first - second) <= tolerance;
}
} // namespace

TEST(donor_gaits_native_reach_and_clamping_counterexamples) {
    for (const auto &row : fixture().at("legs")) {
        mech3::Leg leg;
        mech3::Vec3 translation{row["t"][0], row["t"][1], row["t"][2]};
        const mech3::Vec3 position{row["p"][0], row["p"][1], row["p"][2]};
        leg.translation = &translation;
        leg.thigh_len = row["a"];
        leg.calf_len = row["b"];
        leg.hip_x = row["hip_x"];
        leg.knee_back = row["chicken"];
        leg.ik_k = -(leg.thigh_len * leg.thigh_len + leg.calf_len * leg.calf_len);
        const float product = leg.calf_len * leg.thigh_len;
        leg.ik_m = 1 / (product + product);
        const float y = -(position.y - translation.y), z = -(position.z - translation.z);
        const float distance = y * y + z * z;
        const float cosine = leg.ik_m * (leg.ik_k + distance);
        EXPECT(near(cosine, row["cosine"]));
        const bool admitted =
            std::isfinite(cosine) && cosine >= -1 && cosine <= 1 &&
            distance > 1e-12f * (leg.thigh_len + leg.calf_len) * (leg.thigh_len + leg.calf_len);
        EXPECT(admitted == row["admitted"].get<bool>());
        // In particular the unreachable samples still return true. That return
        // value cannot be used by a build-time reachability check.
        EXPECT(leg.solve(position));
        if (admitted) {
            EXPECT(near(leg.knee_angle, row["knee"], 1e-4f));
            EXPECT(near(leg.thigh_angle, row["thigh"], 1e-4f));
            EXPECT(near(2 * std::atan2(leg.thigh_q[3], leg.thigh_q[0]), row["roll"], 1e-4f));
            const float recovered_y = leg.thigh_len * std::cos(leg.thigh_angle) +
                                      leg.calf_len * std::cos(leg.thigh_angle + leg.knee_angle);
            const float recovered_z = leg.thigh_len * std::sin(leg.thigh_angle) +
                                      leg.calf_len * std::sin(leg.thigh_angle + leg.knee_angle);
            EXPECT(near(recovered_y, y));
            EXPECT(near(recovered_z, z));
        } else if (cosine < -1 || cosine > 1) {
            EXPECT(leg.knee_angle == 0); // the runtime pulled the ankle in
        }
    }
}

TEST(donor_gaits_native_reader_wrap_footfalls_and_ground_velocity) {
    const auto data = fixture();
    std::vector<uint8_t> bytes;
    std::string reason;
    EXPECT(zsis::motion_from_json(data["motion"].dump(), &bytes, &reason));
    std::FILE *stream = std::tmpfile();
    EXPECT(stream != nullptr);
    if (!stream)
        return;
    std::fwrite(bytes.data(), 1, bytes.size(), stream);
    std::rewind(stream);
    mech3::MechAnim animation;
    EXPECT(animation.read(stream, static_cast<int64_t>(bytes.size())));
    std::fclose(stream);
    animation.set_fps(30);
    animation.bind_parts("authored-gait");
    EXPECT(animation.active);
    for (uint32_t part = 0; part < animation.part_count; ++part) {
        const auto *track = animation.parts[part];
        for (int axis = 0; axis < 3; ++axis)
            EXPECT(track->translations[axis] ==
                   track->translations[3 * animation.frame_count + axis]);
        float dot = 0;
        for (int axis = 0; axis < 4; ++axis)
            dot += track->rotations[axis] * track->rotations[4 * animation.frame_count + axis];
        EXPECT(near(std::abs(dot), 1, 1e-6f));
    }
    float position[3];
    const float time = animation.loop_time * data["wrapped"]["time_fraction"].get<float>();
    animation.hip_part->translation(time, position);
    EXPECT(near(position[2], data["wrapped"]["hip_z"]));
    animation.feet[0]->translation(time, position);
    EXPECT(near(position[2], data["wrapped"]["left_z"]));
    const auto turn = data["rotation"];
    for (int axis = 0; axis < 4; ++axis) {
        animation.torso_part->rotations[axis] = turn["first"][axis];
        animation.torso_part->rotations[4 + axis] = turn["second"][axis];
    }
    float quaternion[4];
    animation.torso_part->rotation(animation.loop_time / 8, quaternion);
    for (int axis = 0; axis < 4; ++axis)
        EXPECT(near(quaternion[axis], turn["expected"][axis], 1e-6f));
    animation.init(10, 60);
    const auto expected = data["native"];
    EXPECT(near(animation.loop_time, expected["duration"]));
    EXPECT(near(animation.stride, expected["stride"]));
    EXPECT(near(animation.mult, expected["mult"]));
    for (int axis = 0; axis < 3; ++axis)
        EXPECT(animation.hip_part->velocities[axis] ==
               animation.hip_part->velocities[3 * animation.frame_count + axis]);
    EXPECT(near(animation.footfalls(), expected["best"]));
    for (int event = 0; event < 3; ++event)
        EXPECT(near(animation.events[event], expected["events"][event], .01001f));
    for (int side = 0; side < 2; ++side) {
        animation.feet[side]->translation(animation.events[0], position);
        for (int axis = 0; axis < 3; ++axis)
            EXPECT(near(position[axis], expected["event_feet"][side][axis]));
    }
    animation.hip_part->velocity(.017f, position);
    EXPECT(near(position[2], expected["velocity"].get<float>() * animation.rate, 1e-4f));
    animation.set_stride_speed(20);
    EXPECT(near(animation.mult, 2 * expected["mult"].get<float>()));
}

TEST(donor_gaits_visual_fixed_lengths_and_wrong_reference_refusal) {
    using namespace mw34::donor;
    const auto data = fixture().at("visual");
    Rig rig;
    std::map<std::string, Mat> current;
    for (const auto &row : data["bones"]) {
        Bone bone;
        bone.name = row["name"];
        bone.control = row["control"];
        bone.parent = row["parent"];
        bone.rest = translate(identity(), {row["point"][0], row["point"][1], row["point"][2]});
        rig.bones.push_back(bone);
        if (!bone.control.empty()) {
            rig.reference[bone.control] = bone.rest;
            current[bone.control] = bone.rest;
        }
    }
    rig.walk_z = {1, 1};
    current["lfoot"][3] += 1;
    const auto posed = retarget(rig, current, locomotion(rig, current));
    EXPECT(posed.reach_clamps == 0);
    for (const auto &row : data["segments"]) {
        const auto first = row[0].get<size_t>(), second = row[1].get<size_t>();
        EXPECT(std::abs(length(sub(position(posed.world[second]), position(posed.world[first]))) -
                        length(sub(position(rig.bones[second].rest),
                                   position(rig.bones[first].rest)))) < 1e-8);
    }
    EXPECT(std::abs(posed.world[7][3] - data["left_knee"][0].get<double>()) < 1e-7);
    EXPECT(std::abs(posed.world[7][11] - data["left_knee"][2].get<double>()) < 1e-7);
    // A gap can remain zero while an ankle moves. The counter is essential.
    current["lfoot"][3] = 20;
    EXPECT(retarget(rig, current, 1).reach_clamps > 0);
    current["lfoot"][3] = 1;
    rig.reference["hip"] = product(rig.reference["hip"], axis());
    const auto wrong = retarget(rig, current, locomotion(rig, current));
    EXPECT(length(sub(position(wrong.world[7]), position(posed.world[7]))) > .1 ||
           wrong.reach_clamps > 0);
}
