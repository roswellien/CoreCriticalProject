// Ours (#781): synthetic, asset-free cases for the separate photo-camera controller.
#include <cmath>
#include <limits>

#include "check.h"
#include "mech3/photo_camera.h"

namespace {
using namespace mech3::photo;

constexpr float kPi = 3.14159265358979323846f;
// One millimetre / milliradian / thousandth of a degree covers float publication
// rounding, while still rejecting end-of-frame Euler movement during held look.
constexpr float kTolerance = 0.001f;

bool near(float first, float second) { return std::abs(first - second) < kTolerance; }

bool same_pose(const Pose &first, const Pose &second) {
    for (int axis = 0; axis < 3; ++axis) {
        if (!near(first.eye[axis], second.eye[axis])) {
            return false;
        }
    }
    return near(first.yaw, second.yaw) && near(first.pitch, second.pitch) &&
           near(first.roll, second.roll) &&
           near(first.vertical_fov_degrees, second.vertical_fov_degrees);
}

bool finite_pose(const Pose &pose) {
    return std::isfinite(pose.eye[0]) && std::isfinite(pose.eye[1]) && std::isfinite(pose.eye[2]) &&
           std::isfinite(pose.yaw) && std::isfinite(pose.pitch) && std::isfinite(pose.roll) &&
           std::isfinite(pose.vertical_fov_degrees);
}

Pose entry_pose() {
    Pose pose;
    pose.eye[0] = 7.0f;
    pose.eye[1] = 8.0f;
    pose.eye[2] = -9.0f;
    pose.yaw = 0.4f;
    pose.pitch = -0.2f;
    pose.roll = 0.6f;
    pose.vertical_fov_degrees = 83.0f;
    return pose;
}

std::vector<Target> three_targets() {
    return {{{30.0f, 4.0f, 20.0f}}, {{-20.0f, 12.0f, 5.0f}}, {{10.0f, -3.0f, 40.0f}}};
}

} // namespace

TEST(photo_camera_fly_axes_follow_the_scene_convention) {
    struct Case {
        float forward;
        float right;
        float up;
        float yaw;
        float pitch;
        float expected[3];
    };
    const Case cases[] = {
        {1, 0, 0, 0, 0, {0, 0, 4}},
        {-1, 0, 0, 0, 0, {0, 0, -4}},
        {0, 1, 0, 0, 0, {-4, 0, 0}},
        {0, -1, 0, 0, 0, {4, 0, 0}},
        {0, 0, 1, 0, 0, {0, 4, 0}},
        {0, 0, -1, 0, 0, {0, -4, 0}},
        {1, 0, 0, kPi * 0.5f, 0, {4, 0, 0}},
        {0, 1, 0, kPi * 0.5f, 0, {0, 0, 4}},
        {1, 0, 0, 0, kPi / 6.0f, {0, -2, 3.4641016f}},
    };
    for (const Case &test : cases) {
        Camera camera;
        Pose entry;
        entry.yaw = test.yaw;
        entry.pitch = test.pitch;
        entry.roll = 1.0f; // framing roll must not tilt the world-up or sideways fly axes
        camera.begin(entry);
        Input input;
        input.forward = test.forward;
        input.right = test.right;
        input.up = test.up;
        const Pose moved = camera.update(input, 0.1f);
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT(near(moved.eye[axis], test.expected[axis]));
        }
        EXPECT(moved.roll == entry.roll);
    }
}

TEST(photo_camera_mouse_and_held_look_have_separate_units) {
    struct Case {
        float mouse_right;
        float mouse_down;
        float arrow_right;
        float arrow_down;
        float roll;
        float seconds;
        float expected_yaw;
        float expected_pitch;
        float expected_roll;
    };
    const Case cases[] = {
        {25, 50, 0, 0, 0, 0, -0.1f, 0.2f, 0},       {-25, -50, 0, 0, 0, 0, 0.1f, -0.2f, 0},
        {0, 0, 1, 1, 1, 0.1f, -0.15f, 0.15f, 0.1f}, {0, 0, -1, -1, -1, 0.1f, 0.15f, -0.15f, -0.1f},
        {25, 50, 1, 1, 1, 0, -0.1f, 0.2f, 0},       {0, 100000, 0, 0, 0, 0, 0, kMaxPitch, 0},
        {0, -100000, 0, 0, 0, 0, 0, -kMaxPitch, 0},
    };
    for (const Case &test : cases) {
        Camera camera;
        Input input;
        input.look_dx = test.mouse_right;
        input.look_dy = test.mouse_down;
        input.look_right = test.arrow_right;
        input.look_down = test.arrow_down;
        input.roll = test.roll;
        const Pose looked = camera.update(input, test.seconds);
        EXPECT(near(looked.yaw, test.expected_yaw));
        EXPECT(near(looked.pitch, test.expected_pitch));
        EXPECT(near(looked.roll, test.expected_roll));
        EXPECT(looked.eye[0] == 0 && looked.eye[1] == 0 && looked.eye[2] == 0);
    }
}

TEST(photo_camera_speed_modifiers_adjustment_and_bounds) {
    struct Case {
        bool fast;
        bool slow;
        float speed_steps;
        float expected_speed;
        float expected_travel;
    };
    const Case cases[] = {
        {false, false, 0, 40, 4},
        {true, false, 0, 40, 16},
        {false, true, 0, 40, 1},
        {true, true, 0, 40, 4},
        {false, false, 1, 50, 5},
        {false, false, -1, 32, 3.2f},
        {false, false, 10000, kMaximumSpeed, 100},
        {false, false, -10000, kMinimumSpeed, 0.1f},
    };
    for (const Case &test : cases) {
        Camera camera;
        Input input;
        input.forward = 1;
        input.fast = test.fast;
        input.slow = test.slow;
        input.speed_steps = test.speed_steps;
        const Pose moved = camera.update(input, 0.1f);
        EXPECT(near(camera.movement_speed(), test.expected_speed));
        EXPECT(near(moved.eye[2], test.expected_travel));
    }
    Camera camera;
    Input faster;
    faster.speed_steps = 1;
    camera.update(faster, 0);
    faster.speed_steps = -1;
    camera.update(faster, 0);
    EXPECT(near(camera.movement_speed(), kDefaultSpeed));
}

TEST(photo_camera_vertical_fov_clamps_wheel_and_held_changes) {
    struct Case {
        float entry_fov;
        float wheel_steps;
        float held_fov;
        float seconds;
        float expected;
    };
    const Case cases[] = {
        {60, 10000, 0, 0, 10},  {60, -10000, 0, 0, 120}, {70, 1, 0, 0, 65},
        {70, -1, 0, 0, 75},     {70, 0, 1, 0.1f, 74.5f}, {70, 0, -1, 0.1f, 65.5f},
        {119, 0, 1, 0.1f, 120}, {11, 0, -1, 0.1f, 10},   {200, 0, 0, 0, 120},
        {-10, 0, 0, 0, 10},
    };
    for (const Case &test : cases) {
        Camera camera;
        Pose entry;
        entry.vertical_fov_degrees = test.entry_fov;
        camera.begin(entry);
        Input input;
        input.fov_steps = test.wheel_steps;
        input.fov = test.held_fov;
        EXPECT(near(camera.update(input, test.seconds).vertical_fov_degrees, test.expected));
    }
}

TEST(photo_camera_horizontal_fov_uses_vertical_fov_and_drawable_aspect) {
    struct Case {
        float vertical;
        float aspect;
        float expected;
    };
    const float invalid = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    const Case cases[] = {
        {60, 1, 60},
        {90, 2, 126.8698976f},
        {90, 0.5f, 53.1301024f},
        {60, 16.0f / 9.0f, 91.4928445f},
        {60, 4.0f / 3.0f, 75.1781789f},
        {75, 0, 75},
        {75, -1, 75},
        {75, invalid, 75},
        {75, infinity, 75},
        {75, -infinity, 75},
        {invalid, 1, 60},
        {infinity, 1, 60},
        {0, 1, 10},
        {180, 1, 120},
    };
    for (const Case &test : cases) {
        EXPECT(near(horizontal_fov_degrees(test.vertical, test.aspect), test.expected));
    }
}

TEST(photo_camera_reset_restores_only_roll_and_entry_fov) {
    for (const Mode mode : {Mode::Free, Mode::Orbit}) {
        Camera camera;
        camera.begin(entry_pose());
        camera.set_targets(three_targets());
        camera.set_mode(mode);
        Input input;
        input.forward = 1;
        input.look_right = 1;
        input.look_down = 1;
        input.roll = 1;
        input.speed_steps = 1;
        input.fov_steps = 3;
        const Pose before_reset = camera.update(input, 0.1f);
        const float speed = camera.movement_speed();
        const float radius = camera.orbit_radius();
        camera.reset();
        Pose expected = before_reset;
        expected.roll = 0;
        expected.vertical_fov_degrees = 83;
        EXPECT(same_pose(camera.pose(), expected));
        EXPECT(camera.movement_speed() == speed);
        EXPECT(camera.orbit_radius() == radius);
        EXPECT(camera.mode() == mode);
        EXPECT(camera.entry_fov_degrees() == 83);
        EXPECT(same_pose(camera.update({}, 0.1f), expected));
    }
}

TEST(photo_camera_switching_modes_and_targets_keeps_the_displayed_pose) {
    Camera camera;
    camera.begin(entry_pose());
    camera.set_targets(three_targets());
    const Pose initial = camera.pose();
    camera.toggle_mode();
    EXPECT(camera.mode() == Mode::Orbit);
    EXPECT(same_pose(camera.pose(), initial));
    EXPECT(same_pose(camera.update({}, 0), initial));
    EXPECT(same_pose(camera.update({}, 0.1f), initial));

    Input input;
    input.look_dx = 30;
    input.look_dy = -20;
    const Pose orbited = camera.update(input, 0);
    EXPECT(!same_pose(orbited, initial));
    camera.cycle_target(1);
    EXPECT(camera.target_index() == 1);
    EXPECT(same_pose(camera.update({}, 0.1f), orbited));
    camera.toggle_mode();
    EXPECT(camera.mode() == Mode::Free);
    EXPECT(same_pose(camera.update({}, 0.1f), orbited));
    camera.toggle_mode();
    EXPECT(camera.mode() == Mode::Orbit);
    EXPECT(same_pose(camera.update({}, 0.1f), orbited));

    camera.set_targets({{{-50, 30, 15}}});
    EXPECT(camera.target_index() == 0);
    EXPECT(same_pose(camera.update({}, 0.1f), orbited));
    camera.set_targets({});
    EXPECT(camera.mode() == Mode::Free);
    EXPECT(same_pose(camera.update({}, 0.1f), orbited));
}

TEST(photo_camera_explicit_framing_centres_each_target_outside_the_mech) {
    Camera camera;
    camera.begin(entry_pose());
    camera.frame_target();
    EXPECT(same_pose(camera.pose(), entry_pose()));
    EXPECT(camera.mode() == Mode::Free);
    auto targets = three_targets();
    targets.insert(targets.begin(), Target{{7.0f, 8.0f, -9.0f}}); // coincident eye/subject
    camera.set_targets(targets);
    for (std::size_t index = 0; index < targets.size(); ++index) {
        if (index != 0) camera.cycle_target(1);
        const Pose before = camera.pose();
        camera.frame_target();
        const Pose framed = camera.update({}, 0.1f);
        EXPECT(camera.mode() == Mode::Orbit);
        EXPECT(!same_pose(framed, before));
        EXPECT(near(camera.orbit_radius(), kTargetFrameRadius));
        EXPECT(near(framed.yaw, entry_pose().yaw));
        EXPECT(near(framed.pitch, 0.25f));
        EXPECT(near(framed.roll, entry_pose().roll));
        EXPECT(near(framed.vertical_fov_degrees, entry_pose().vertical_fov_degrees));
        const float direction[3] = {std::cos(framed.pitch) * std::sin(framed.yaw),
                                    -std::sin(framed.pitch),
                                    std::cos(framed.pitch) * std::cos(framed.yaw)};
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT(near(framed.eye[axis] + kTargetFrameRadius * direction[axis],
                        targets[index].centre[axis]));
        }
    }
    const Pose framed = camera.pose();
    camera.set_mode(Mode::Free);
    EXPECT(same_pose(camera.update({}, 0.1f), framed));
    camera.set_targets({});
    camera.frame_target();
    EXPECT(same_pose(camera.pose(), framed));
}

TEST(photo_camera_orbit_angles_and_radius_are_controlled_not_automatic) {
    struct Case {
        float look_right;
        float look_down;
        float forward;
        float expected_yaw;
        float expected_pitch;
        float expected_radius;
    };
    const Case cases[] = {
        {0, 0, 0, 0, 0, 10},     {1, 0, 0, -0.15f, 0, 10},  {-1, 0, 0, 0.15f, 0, 10},
        {0, 1, 0, 0, 0.15f, 10}, {0, -1, 0, 0, -0.15f, 10}, {0, 0, 1, 0, 0, 6},
        {0, 0, -1, 0, 0, 14},
    };
    for (const Case &test : cases) {
        Camera camera;
        Pose entry;
        entry.eye[2] = -10;
        camera.begin(entry);
        camera.set_targets({{}});
        camera.set_mode(Mode::Orbit);
        Input input;
        input.look_right = test.look_right;
        input.look_down = test.look_down;
        input.forward = test.forward;
        input.right = 1; // orbit reserves lateral/vertical flying for free mode
        input.up = 1;
        const Pose orbited = camera.update(input, 0.1f);
        EXPECT(near(camera.orbit_radius(), test.expected_radius));
        EXPECT(near(orbited.yaw, test.expected_yaw));
        EXPECT(near(orbited.pitch, test.expected_pitch));
        const float expected_x =
            -test.expected_radius * std::cos(test.expected_pitch) * std::sin(test.expected_yaw);
        const float expected_y = test.expected_radius * std::sin(test.expected_pitch);
        const float expected_z =
            -test.expected_radius * std::cos(test.expected_pitch) * std::cos(test.expected_yaw);
        EXPECT(near(orbited.eye[0], expected_x));
        EXPECT(near(orbited.eye[1], expected_y));
        EXPECT(near(orbited.eye[2], expected_z));
    }
    Camera camera;
    Pose entry;
    entry.eye[2] = -10;
    camera.begin(entry);
    camera.set_targets({{}});
    camera.set_mode(Mode::Orbit);
    Input inward;
    inward.forward = 1;
    inward.fast = true;
    camera.update(inward, 0.25f);
    EXPECT(camera.orbit_radius() == kMinimumOrbitRadius);
    EXPECT(near(camera.pose().eye[2], -kMinimumOrbitRadius));
    camera.update(inward, 0.25f);
    EXPECT(camera.orbit_radius() == kMinimumOrbitRadius);
    inward.forward = -1;
    inward.fast = false;
    camera.update(inward, 0.1f);
    EXPECT(near(camera.orbit_radius(), kMinimumOrbitRadius + 4));
}

TEST(photo_camera_target_cycling_wraps_both_directions_and_empty_stays_free) {
    struct Case {
        int direction;
        std::size_t expected_index;
    };
    const Case cases[] = {{1, 1},  {1, 2}, {1, 0},  {-1, 2}, {-1, 1},
                          {-1, 0}, {7, 1}, {-8, 2}, {0, 2},  {std::numeric_limits<int>::min(), 0}};
    Camera camera;
    camera.begin(entry_pose());
    camera.set_targets(three_targets());
    for (const Case &test : cases) {
        camera.cycle_target(test.direction);
        EXPECT(camera.target_index() == test.expected_index);
        EXPECT(camera.mode() == Mode::Free);
    }
    camera.set_targets({three_targets()[0]});
    camera.cycle_target(-1);
    EXPECT(camera.target_index() == 0);
    camera.set_targets({});
    const Pose free_pose = camera.pose();
    for (const int direction : {-1, 0, 1}) {
        camera.cycle_target(direction);
        camera.toggle_mode();
        EXPECT(camera.mode() == Mode::Free);
        EXPECT(camera.target_count() == 0);
        EXPECT(camera.target_index() == 0);
        EXPECT(same_pose(camera.update({}, 0.1f), free_pose));
    }
}

TEST(photo_camera_singular_orbit_entry_stays_free_without_a_jump) {
    for (const float radius : {0.0f, kMinimumOrbitRadius * 0.5f, kMinimumOrbitRadius}) {
        Camera camera;
        Pose entry;
        entry.eye[2] = -radius;
        camera.begin(entry);
        camera.set_targets({{}});
        const Pose before = camera.pose();
        camera.set_mode(Mode::Orbit);
        EXPECT(camera.mode() == (radius < kMinimumOrbitRadius ? Mode::Free : Mode::Orbit));
        EXPECT(same_pose(camera.update({}, 0.1f), before));
    }
    Camera camera;
    Pose entry;
    entry.eye[1] = 10;
    camera.begin(entry);
    camera.set_targets({{}});
    camera.set_mode(Mode::Orbit);
    EXPECT(same_pose(camera.update({}, 0.1f), entry));
    Input input;
    input.look_right = 1;
    EXPECT(finite_pose(camera.update(input, 0.1f)));
}

TEST(photo_camera_held_movement_look_roll_and_fov_are_frame_rate_independent) {
    // Include clamp crossings and angle wrapping, as well as ordinary simultaneous
    // translation/rotation. Mouse and wheel displacements are deliberately absent.
    for (const Mode mode : {Mode::Free, Mode::Orbit}) {
        for (const float initial_pitch : {-1.45f, -0.2f, 1.45f}) {
            for (const float direction : {-1.0f, 1.0f}) {
                Pose entry = entry_pose();
                entry.pitch = initial_pitch;
                entry.yaw = 3.1f;
                entry.roll = 3.1f;
                Camera one_frame;
                Camera ten_frames;
                one_frame.begin(entry);
                ten_frames.begin(entry);
                one_frame.set_targets(three_targets());
                ten_frames.set_targets(three_targets());
                one_frame.set_mode(mode);
                ten_frames.set_mode(mode);
                Input input;
                input.forward = direction;
                input.right = 0.7f;
                input.up = -0.4f;
                input.look_right = direction;
                input.look_down = direction;
                input.roll = 1;
                input.fov = direction;
                input.fast = true;
                one_frame.update(input, 0.1f);
                for (int frame = 0; frame < 10; ++frame) {
                    ten_frames.update(input, 0.01f);
                }
                EXPECT(same_pose(one_frame.pose(), ten_frames.pose()));
                if (mode == Mode::Orbit) {
                    EXPECT(near(one_frame.orbit_radius(), ten_frames.orbit_radius()));
                }
            }
        }
    }

    // An independent geometric oracle for a constant-speed forward turn, not merely
    // agreement between two runs of the same implementation.
    Camera camera;
    Input input;
    input.forward = 1;
    input.look_right = 1;
    const Pose curved = camera.update(input, 0.1f);
    EXPECT(near(curved.eye[0], kDefaultSpeed * (std::cos(0.15f) - 1) / kArrowLookRadiansPerSecond));
    EXPECT(near(curved.eye[2], kDefaultSpeed * std::sin(0.15f) / kArrowLookRadiansPerSecond));
}

TEST(photo_camera_mouse_displacement_is_independent_of_elapsed_time) {
    for (const Mode mode : {Mode::Free, Mode::Orbit}) {
        Camera one_frame;
        Camera ten_frames;
        one_frame.begin(entry_pose());
        ten_frames.begin(entry_pose());
        one_frame.set_targets(three_targets());
        ten_frames.set_targets(three_targets());
        one_frame.set_mode(mode);
        ten_frames.set_mode(mode);
        Input input;
        input.look_dx = 50;
        input.look_dy = -20;
        input.fov_steps = 2;
        one_frame.update(input, 0.1f);
        input.look_dx /= 10;
        input.look_dy /= 10;
        input.fov_steps /= 10;
        for (int frame = 0; frame < 10; ++frame) {
            ten_frames.update(input, 0.01f);
        }
        EXPECT(same_pose(one_frame.pose(), ten_frames.pose()));
        EXPECT(near(one_frame.pose().yaw, entry_pose().yaw - 0.2f));
        EXPECT(near(one_frame.pose().pitch, entry_pose().pitch - 0.08f));
    }
}

TEST(photo_camera_zero_invalid_time_and_invalid_values_cannot_poison_the_pose) {
    const float invalid = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    for (const Mode mode : {Mode::Free, Mode::Orbit}) {
        for (const float seconds : {0.0f, -1.0f, invalid, infinity, -infinity}) {
            Camera camera;
            camera.begin(entry_pose());
            camera.set_targets(three_targets());
            camera.set_mode(mode);
            const Pose before = camera.pose();
            Input held;
            held.forward = held.right = held.up = 1;
            held.look_right = held.look_down = held.roll = held.fov = 1;
            EXPECT(same_pose(camera.update(held, seconds), before));
        }
        for (const float bad_value : {invalid, infinity, -infinity}) {
            Camera camera;
            camera.begin(entry_pose());
            camera.set_targets(three_targets());
            camera.set_mode(mode);
            const Pose before = camera.pose();
            Input input;
            input.forward = input.right = input.up = bad_value;
            input.look_right = input.look_down = input.roll = input.fov = bad_value;
            input.look_dx = input.look_dy = input.speed_steps = input.fov_steps = bad_value;
            EXPECT(same_pose(camera.update(input, 0.1f), before));
            EXPECT(camera.movement_speed() == kDefaultSpeed);
        }
    }
    for (const float bad_value : {invalid, infinity, -infinity}) {
        Camera camera;
        Pose entry;
        entry.eye[0] = entry.eye[1] = entry.eye[2] = bad_value;
        entry.yaw = entry.pitch = entry.roll = entry.vertical_fov_degrees = bad_value;
        camera.begin(entry);
        EXPECT(same_pose(camera.pose(), Pose{}));
        camera.set_targets({{{bad_value, 1, 2}}, {{1, bad_value, 2}}, {{1, 2, bad_value}}});
        camera.set_mode(Mode::Orbit);
        EXPECT(camera.target_count() == 0);
        EXPECT(camera.mode() == Mode::Free);
        camera.set_targets({{{bad_value, 0, 0}}, {{0, 0, 10}}, {{1, bad_value, 0}}, {{0, 0, 20}}});
        EXPECT(camera.target_count() == 2);
        camera.set_mode(Mode::Orbit);
        EXPECT(camera.orbit_radius() == 10);
        camera.cycle_target(1);
        EXPECT(camera.orbit_radius() == 20);
    }
    Camera camera;
    Input extreme;
    const float largest = std::numeric_limits<float>::max();
    extreme.forward = extreme.right = extreme.up = largest;
    extreme.look_right = extreme.look_down = extreme.roll = extreme.fov = largest;
    extreme.look_dx = extreme.look_dy = extreme.speed_steps = extreme.fov_steps = largest;
    EXPECT(finite_pose(camera.update(extreme, largest)));
    Pose entry;
    entry.eye[0] = largest;
    entry.eye[1] = -largest;
    entry.eye[2] = largest;
    camera.begin(entry);
    camera.set_targets({{{-largest, largest, -largest}}});
    camera.set_mode(Mode::Orbit);
    EXPECT(camera.mode() == Mode::Free); // that radius cannot be represented by the public float
    EXPECT(finite_pose(camera.update(extreme, 0.1f)));
    EXPECT(std::isfinite(horizontal_fov_degrees(largest, largest)));
    camera.begin({});
    EXPECT(camera.target_count() == 0);
    EXPECT(camera.target_index() == 0);
    EXPECT(camera.movement_speed() == kDefaultSpeed);

    Input forward;
    forward.forward = 1;
    EXPECT(near(camera.update(forward, 10).eye[2], kDefaultSpeed * 0.25f));
}
