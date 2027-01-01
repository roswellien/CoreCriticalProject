// Authored inputs shared with Python; expectations are geometric calculations,
// or the native reader/solver itself, never a second copy of the exporter.
#include "check.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann-json/json.hpp>
#include <vector>

#include "frontend/core_critical/renderer/donor_retarget.hpp"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zsiscript/si_script_json.h"
#include "mech3/mech.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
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

namespace {
// Inspect the real selector at the movement boundary, then sample its actual
// MechAnim/BlendAnim. Physics and rendering are outside this steady-state check.
mech3::MechAnim *selected_animation = nullptr;
float selected_speed = 0;

struct BlendMeasurement {
    mech3::Mech mech;
    mech3::MechControls controls;
    mech3::Leg legs[2];
    mech3::Foot feet[2];
    mech3::Torso torso;
    std::array<std::unique_ptr<mech3::MechAnim>, 13> animations;
    mech3::MechAnim *selected = nullptr;
    float speed = 0;

    explicit BlendMeasurement(const Json &motions, float stride_speed) {
        for (const auto &[name, slot] : std::array<std::pair<const char *, int>, 5>{
                 {{"stand", 2}, {"step", 3}, {"walk", 4}, {"trot", 5}, {"run", 6}}}) {
            std::vector<uint8_t> bytes;
            std::string why;
            if (!zsis::motion_from_json(motions.at(name).dump(), &bytes, &why))
                throw std::runtime_error(why);
            std::FILE *stream = std::tmpfile();
            if (!stream)
                throw std::runtime_error("No scratch file for the native motion reader");
            std::fwrite(bytes.data(), 1, bytes.size(), stream);
            std::rewind(stream);
            auto animation = std::make_unique<mech3::MechAnim>();
            const bool read = animation->read(stream, static_cast<int64_t>(bytes.size()));
            std::fclose(stream);
            if (!read)
                throw std::runtime_error("Native motion read failed");
            animation->set_fps(30);
            animation->bind_parts(name);
            animation->init(slot <= 3 ? 0 : stride_speed, 60);
            animation->footfalls();
            animations[slot] = std::move(animation);
        }
        animations[8] =
            std::make_unique<mech3::BlendAnim>(animations[3].get(), animations[4].get());
        animations[9] =
            std::make_unique<mech3::BlendAnim>(animations[4].get(), animations[5].get());
        animations[10] =
            std::make_unique<mech3::BlendAnim>(animations[5].get(), animations[6].get());
        for (size_t i = 0; i < animations.size(); ++i)
            mech.anims[i] = animations[i].get();
        mech.controls = &controls;
        controls.owner = &mech;
        mech.torso = &torso;
        for (int side = 0; side < 2; ++side) {
            mech.legs[side] = &legs[side];
            legs[side].foot = &feet[side];
            feet[side].ground_state = 3;
        }
        mech.height = 10;
        mech.detail = 0x10;
        mech.limp = -1;
    }

    void choose(const Json &ranges, float throttle, float stride_speed, float masc) {
        for (const auto &[name, slot] : std::array<std::pair<const char *, int>, 5>{
                 {{"stand", 2}, {"step", 3}, {"walk", 4}, {"trot", 5}, {"run", 6}}}) {
            // scale_gaits uses config_speed/max_speed. MASC raises max_speed
            // by 1.25 while the controls' throttle remains bounded by one.
            mech.gait[slot][0] = ranges.at(name)[0].get<float>() / masc;
            mech.gait[slot][1] = ranges.at(name)[1].get<float>() / masc;
        }
        for (auto &animation : animations)
            if (animation) {
                animation->set_stride_speed(stride_speed * masc);
                animation->set_speed(1);
                animation->set_time(0);
            }
        for (int slot : {8, 9, 10})
            animations[slot]->set_blend(0);
        controls.throttle = controls.throttle_target = throttle;
        mech.speed_factor = throttle < 0 ? .5f : 1.f;
        mech.anim_index = 4;
        mech.anim_state = 5;
        mech.gait_frames = 30;
        mech.gait_steps = 30;
        const auto previous_calls = mech3::move_calls();
        mech3::move_calls().move = [](mech3::Mech &, float, mech3::MechAnim *animation,
                                      float rate) {
            selected_animation = animation;
            selected_speed = rate;
        };
        selected_animation = nullptr;
        mech.select_gait(0);
        selected = selected_animation;
        speed = selected_speed;
        mech3::move_calls() = previous_calls;
        if (selected)
            selected->set_speed(speed);
    }

    std::array<float, 7> sample(float phase) {
        std::array<float, 7> result{};
        if (!selected)
            return result;
        selected->set_time(selected->rate == 0 ? 0 : phase * selected->loop_time / selected->rate);
        selected->phase_at(selected->t, nullptr, nullptr, nullptr);
        float hip[3], hip_q[4], matrix[9];
        selected->hip(hip, hip_q);
        hip[2] = 0;
        zmth::quat_matrix(hip_q, matrix);
        for (int side = 0; side < 2; ++side) {
            float foot[3], quaternion[4];
            selected->foot(side, foot, quaternion);
            for (int axis = 0; axis < 3; ++axis)
                result[3 * side + axis] = hip[axis] + foot[0] * matrix[axis] +
                                          foot[1] * matrix[3 + axis] + foot[2] * matrix[6 + axis];
        }
        mech3::Vec3 velocity{};
        selected->velocity(&velocity);
        result[6] = velocity.z;
        return result;
    }
};

Json measure_blend_cost(const Json &input) {
    const float stride_speed = input.at("stride_speed");
    BlendMeasurement original(input.at("motions"), stride_speed);
    BlendMeasurement capped(input.at("motions"), stride_speed);
    Json result = Json::array();
    for (float masc : {1.f, 1.25f})
        for (int tick = -200; tick <= 200; ++tick) {
            const float throttle = tick / 200.f;
            original.choose(input.at("original"), throttle, stride_speed, masc);
            capped.choose(input.at("capped"), throttle, stride_speed, masc);
            Json row = {{"masc", masc},
                        {"throttle", throttle},
                        {"physical_speed",
                         std::abs(throttle) * stride_speed * masc * (tick < 0 ? .5f : 1.f)},
                        {"original_slot", original.mech.anim_index},
                        {"capped_slot", capped.mech.anim_index},
                        {"original_weight", original.mech.blend_weight},
                        {"capped_weight", capped.mech.blend_weight},
                        {"original_selected", original.selected != nullptr},
                        {"capped_selected", capped.selected != nullptr}};
            float foot_difference = 0, velocity_difference = 0;
            if (original.selected && capped.selected) {
                row["original_cadence"] = original.selected->rate / original.selected->loop_time;
                row["capped_cadence"] = capped.selected->rate / capped.selected->loop_time;
                for (int frame = 0; frame < 120; ++frame) {
                    const auto first = original.sample(frame / 120.f),
                               second = capped.sample(frame / 120.f);
                    for (int side = 0; side < 2; ++side) {
                        float squared = 0;
                        for (int axis = 0; axis < 3; ++axis) {
                            const float delta = first[3 * side + axis] - second[3 * side + axis];
                            squared += delta * delta;
                        }
                        foot_difference = std::max(foot_difference, std::sqrt(squared));
                    }
                    velocity_difference =
                        std::max(velocity_difference, std::abs(first[6] - second[6]));
                }
            }
            row["maximum_ankle_difference"] = foot_difference;
            row["maximum_velocity_difference"] = velocity_difference;
            if (!original.selected || !capped.selected) {
                row["maximum_ankle_difference"] = nullptr;
                row["maximum_velocity_difference"] = nullptr;
            }
            result.push_back(std::move(row));
        }
    return result;
}
} // namespace

TEST(donor_gaits_native_range_capping_blend_cost) {
    const auto data = fixture();
    Json motions;
    for (const char *gait : {"stand", "step", "walk", "trot", "run"})
        motions[gait] = data.at("motion");
    // Distinct authored run ankles make a wrong blend observable geometrically.
    for (auto &part : motions["run"]["parts"])
        if (part["name"] == "lfoot" || part["name"] == "rfoot")
            for (auto &frame : part["frames"])
                frame["translation"]["z"] = frame["translation"]["z"].get<float>() * 2;
    Json ranges = {{"stand", {0, .01}},
                   {"step", {0, .05}},
                   {"walk", {.02, .5}},
                   {"trot", {.35, 1.45}},
                   {"run", {.8, 1.45}}};
    Json capped = ranges;
    capped["trot"][1] = capped["run"][1] = 1;
    const auto result = measure_blend_cost(
        {{"motions", motions}, {"stride_speed", 10}, {"original", ranges}, {"capped", capped}});
    const auto &top = result.at(400); // normal mode, throttle=1
    EXPECT(top["original_slot"] == 10 && top["capped_slot"] == 6);
    EXPECT(near(top["original_weight"], .2f / .65f));
    EXPECT(top["maximum_ankle_difference"].get<float>() > .1f);
    // Optional local evidence uses the same native path as the authored check.
    // No files are opened unless the caller explicitly supplies both paths.
    const char *source = std::getenv("MW3_DONOR_BLEND_INPUT");
    const char *destination = std::getenv("MW3_DONOR_BLEND_OUTPUT");
    if (source && destination) {
        std::ifstream stream(source);
        Json actual;
        stream >> actual;
        std::ofstream output(destination);
        output << measure_blend_cost(actual).dump(2);
    }
}
