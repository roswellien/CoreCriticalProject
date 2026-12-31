// Ours (#751): the live view (mech3/live_view.h) draws the torso and the cockpit
// view on their way to the next step. The mech must keep its weight, so what it
// works out has to be the step's own result, to the last bit.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zutil/zfix.h"
#include "mech3/live_view.h"
#include "mech3/live_view_math.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
#include "mech3/mech_reader.h"
#include "mech3/player_view.h"

namespace {

constexpr float kStep = 1.0f / 30.0f;
// The torso's limits, and the free look's narrower ones, in radians.
constexpr float kMaxYaw = 1.2f, kMaxPitch = 0.5f, kMinPitch = -0.3f;
constexpr float kLookYaw = 0.9f, kLookUp = 0.4f, kLookDown = -0.2f;

bool g_zoomed_in = false;

const mech3::MechDfn &test_dfn() {
    static mech3::MechDfn dfn(0, nullptr);
    dfn.put<float>(0x174, kMaxYaw);
    dfn.put<float>(0x178, kMaxPitch);
    dfn.put<float>(0x17c, kMinPitch);
    return dfn;
}

// A player's torso with what its update reads; the hooks go back after.
struct PlayerTorso {
    mech3::Mech mech;
    mech3::MechControls controls;
    mech3::Torso torso;
    mech3::Leg legs[2];
    mech3::Foot feet[2];
    float local[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    mech3::Mech *kept_player = mech3::world().player;
    mech3::PartCalls kept_parts = mech3::part_calls();
    decltype(mech3::update_calls().dfn) kept_dfn = mech3::update_calls().dfn;
    decltype(mech3::heat_calls().screen) kept_screen = mech3::heat_calls().screen;

    PlayerTorso() {
        controls.owner = &mech;
        mech.controls = &controls;
        mech.torso = &torso;
        for (int i = 0; i < 2; ++i) {
            legs[i].foot = &feet[i];
            mech.legs[i] = &legs[i];
        }
        torso.mech = &mech;
        torso.mode = 1;
        torso.rotation = local;
        torso.translation = reinterpret_cast<mech3::Vec3 *>(local + 9);
        mech3::world().player = &mech;
        mech3::update_calls().dfn = [](mech3::Mech &) -> const mech3::MechDfn * {
            return &test_dfn();
        };
        mech3::part_calls().look_limits = [](mech3::Mech &, float *yaw, float *up, float *down) {
            *yaw = kLookYaw, *up = kLookUp, *down = kLookDown;
        };
        mech3::heat_calls().screen = [](mech3::Mech &) -> void * { return &g_zoomed_in; };
        mech3::part_calls().screen_flags = [](void *) -> uint32_t {
            return g_zoomed_in ? 0u : 0x10u;
        };
    }
    ~PlayerTorso() {
        mech3::world().player = kept_player;
        mech3::part_calls() = kept_parts;
        mech3::update_calls().dfn = kept_dfn;
        mech3::heat_calls().screen = kept_screen;
    }

    mech3::LookState state() const {
        mech3::LookState s;
        s.inputs = {controls.pitch, controls.twist, controls.axis_2c, controls.axis_30};
        s.angles = {torso.yaw, torso.pitch, torso.look_yaw_angle, torso.look_pitch_angle};
        s.pitch_lock = torso.pitch_lock;
        s.slow = g_zoomed_in;
        s.absolute = torso.absolute;
        s.is_centring = torso.centring != 0;
        s.torso = {kMaxYaw, kMaxPitch, kMinPitch};
        s.look = {kLookYaw, kLookUp, kLookDown};
        return s;
    }

    // The step: the controls' easing, then the torso's own update.
    void step(const mech3::LookInputs &targets, const mech3::LookEase &ease) {
        mech3::LookInputs eased{controls.pitch, controls.twist, controls.axis_2c, controls.axis_30};
        mech3::controls_ease_look(targets, ease, kStep, &eased);
        controls.pitch = eased.pitch, controls.twist = eased.twist;
        controls.axis_2c = eased.look_pitch, controls.axis_30 = eased.look_yaw;
        torso.set_twist(controls.twist, controls.axis_30);
        torso.set_pitch(controls.pitch, controls.axis_2c);
        torso.update(kStep);
    }
};

bool same_bits(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; }

float angle_of(const float turn[4]) {
    const float axis = std::sqrt(turn[1] * turn[1] + turn[2] * turn[2] + turn[3] * turn[3]);
    return 2.0f * std::atan2(axis, std::fabs(turn[0]));
}

struct TorsoCase {
    const char *name;
    bool absolute, pitch_lock, zoomed_in;
    mech3::TorsoAngles start;  // yaw, pitch, free look yaw, free look pitch
    mech3::LookInputs targets; // pitch, twist, free look pitch, free look yaw
    mech3::LookEase ease;
    bool is_centring = false;
};

} // namespace

TEST(live_view_next_look_is_the_steps_own_result) {
    const mech3::LookEase eased{}, precise{true, true, true, false},
        key_held{true, false, true, false};
    const mech3::LookEase vector{false, false, false, true};
    const TorsoCase cases[] = {
        {"mouse twist", false, false, false, {0.1f, 0, 0, 0}, {0, 2.4f, 0, 0}, eased},
        {"mouse pitch down", false, false, false, {0, 0.2f, 0, 0}, {-3.0f, 0, 0, 0}, eased},
        {"twist key", false, false, false, {-0.4f, 0.1f, 0, 0}, {0, -1.5f, 0, 0}, eased},
        {"into the yaw limit", false, false, false, {1.19f, 0, 0, 0}, {0, 6.0f, 0, 0}, eased},
        {"into the pitch limit", false, false, false, {0, 0.49f, 0, 0}, {9.0f, 0, 0, 0}, eased},
        {"free look", false, false, false, {0.2f, 0, 0.3f, 0.1f}, {0, 0, 2.0f, -4.0f}, eased},
        {"zoomed in", false, false, true, {0, 0, 0, 0}, {1.0f, 1.0f, 0, 0}, eased},
        {"pitch lock", false, true, false, {0, 0.3f, 0, 0.2f}, {1.0f, 0.5f, 1.0f, 0}, eased},
        {"absolute", true, false, false, {0.3f, -0.1f, 0, 0}, {0.8f, -0.6f, 0, 0}, eased},
        {"absolute, inputs past 1",
         true,
         false,
         false,
         {0.2f, 0, 0.1f, 0},
         {2.5f, -3.0f, 1.8f, -2.2f},
         eased},
        {"precise mouse",
         false,
         false,
         false,
         {0.1f, 0, 0.2f, 0},
         {-1.2f, 2.4f, 0.6f, -0.9f},
         precise},
        {"precise mouse, twist key",
         false,
         false,
         false,
         {0, 0.1f, 0, 0},
         {0.8f, 1.5f, 0, 0},
         key_held},
        {"centring", false, false, false, {0.5f, -0.2f, 0.1f, 0}, {0, 0, 0, 0}, precise, true},
        {"centring zoomed in",
         false,
         false,
         true,
         {0.5f, -0.2f, 0.1f, 0},
         {0, 0, 0, 0},
         precise,
         true},
        {"centring, then turned",
         false,
         false,
         false,
         {0.5f, 0, 0, 0},
         {0, 1.0f, 0, 0},
         precise,
         true},
        {"mouse vector", false, false, false, {0.1f, 0.1f, 0, 0}, {0.4f, 0.1f, 0.3f, 0.2f}, vector},
    };
    for (const TorsoCase &c : cases) {
        PlayerTorso player;
        g_zoomed_in = c.zoomed_in;
        player.torso.absolute = c.absolute;
        player.torso.pitch_lock = c.pitch_lock;
        player.torso.centring = c.is_centring ? 1 : 0;
        player.torso.yaw = c.start.yaw, player.torso.pitch = c.start.pitch;
        player.torso.look_yaw_angle = c.start.look_yaw,
        player.torso.look_pitch_angle = c.start.look_pitch;
        player.controls.twist = 0.3f, player.controls.pitch = -0.2f;
        player.controls.axis_30 = 0.1f, player.controls.axis_2c = 0.05f;
        for (int n = 1; n <= 2; ++n) {
            const mech3::LookStep next = 
                mech3::next_look(player.state(), c.targets, c.ease, mech3::MouseTurn{}, kStep);
            player.step(c.targets, c.ease);
            const mech3::Torso &t = player.torso;
            const bool same_angles = same_bits(next.angles.yaw, t.yaw) &&
                                     same_bits(next.angles.pitch, t.pitch) &&
                                     same_bits(next.angles.look_yaw, t.look_yaw_angle) &&
                                     same_bits(next.angles.look_pitch, t.look_pitch_angle);
            const bool same_inputs = same_bits(next.inputs.twist, t.twist_in) &&
                                     same_bits(next.inputs.pitch, t.pitch_in);
            if (!same_angles || !same_inputs)
                std::printf("  %s, step %d\n", c.name, n);
            EXPECT(same_angles && same_inputs);
        }
    }
    g_zoomed_in = false;
}

// The mech's weight, in numbers from the original's formulas rather than from
// the code: a fifth of the way at each step (6 a second), snapped within 0.05.
TEST(live_view_leaves_the_original_easing_as_it_was) {
    mech3::LookInputs inputs;
    float expected = 0.0f;
    const mech3::LookInputs twist_key{0, 1.5f, 0, 0};
    for (int step = 1; step <= 20; ++step) {
        mech3::controls_ease_look(twist_key, mech3::LookEase{}, kStep, &inputs);
        expected = (1.5f - expected) * 6.0f * kStep + expected;
        if (std::fabs(1.5f - expected) < 0.05f)
            expected = 1.5f;
        EXPECT(same_bits(inputs.twist, expected));
        if (step == 1)
            EXPECT(std::fabs(inputs.twist - 0.3f) < 1e-6f);
        if (step == 5)
            EXPECT(inputs.twist > 0.6f * 1.5f && inputs.twist < 0.7f * 1.5f);
    }
    EXPECT(inputs.twist == 1.5f);

    // The torso turns by the eased rate, at 0.3 of it while zoomed in.
    for (const bool zoomed_in : {false, true}) {
        PlayerTorso player;
        g_zoomed_in = zoomed_in;
        player.controls.twist = 1.5f;
        player.step(twist_key, mech3::LookEase{});
        EXPECT(std::fabs(player.torso.yaw - (zoomed_in ? 0.3f : 1.0f) * 1.5f * kStep) < 1e-6f);
    }
    g_zoomed_in = false;
}

TEST(live_view_meets_the_steps_at_both_ends) {
    // No mouse: from the newest step's angle to the next one's.
    EXPECT(same_bits(mech3::live_angle(0.1f, 0.2f, 0.2f, 0.0f, -1.0f, 1.0f), 0.1f));
    EXPECT(same_bits(mech3::live_angle(0.1f, 0.2f, 0.37f, 1.0f, -1.0f, 1.0f), 0.37f));
    // The mouse counts at once.
    EXPECT(std::fabs(mech3::live_angle(0.1f, 0.1f, 0.4f, 0.0f, -1.0f, 1.0f) - 0.4f) < 1e-6f);
    // Kept within the limits, unless a step itself is past them.
    EXPECT(mech3::live_angle(0.9f, 1.0f, 1.0f, 0.5f, -1.0f, 1.0f) <= 1.0f);
    EXPECT(mech3::live_angle(0.95f, 0.95f, 1.0f, 0.9f, -1.0f, 1.0f) <= 1.0f);
    EXPECT(mech3::live_angle(1.4f, 1.4f, 1.4f, 0.5f, -1.0f, 1.0f) == 1.4f);

    const float newest[4] = {1, 0, 0, 0}, still[4] = {0.9950042f, 0, 0.0998334f, 0};
    const float moved[4] = {0.9800666f, 0, 0.1986693f, 0};
    float drawn[4];
    mech3::live_rotation(newest, still, moved, 1.0f, drawn);
    EXPECT(std::memcmp(drawn, moved, sizeof drawn) == 0);
    mech3::live_rotation(newest, still, still, 0.0f, drawn);
    for (int i = 0; i < 4; ++i)
        EXPECT(std::fabs(drawn[i] - newest[i]) < 1e-6f);
}

// The view's part of the live view is only the player's aiming: a mech whose
// torso rests has none, whatever else moves the camera.
TEST(live_view_draws_only_the_aiming_ahead_in_the_view) {
    mech3::CockpitCamera camera;
    camera.torso_look = 1;
    mech3::AimedView view;
    view.camera = &camera;
    view.look_rate = 4.0f;
    view.limits = {kLookYaw, kLookUp, kLookDown};
    mech3::LookStep rest;
    rest.angles = {0.4f, -0.1f, 0, 0};
    mech3::AimedLooks looks;
    mech3::aimed_look_target(view, rest, looks.previous);
    mech3::ease_aimed_look(view, rest, kStep, looks.previous, looks.newest);
    mech3::ease_aimed_look(view, rest, kStep, looks.newest, looks.next_still);
    mech3::ease_aimed_look(view, rest, kStep, looks.newest, looks.next_moved);
    float lead[4];
    mech3::aimed_look_lead(looks, 0.5f, lead);
    EXPECT(angle_of(lead) < 1e-3f);

    // Turned by 0.2 radians, it closes the camera's own share of that in a step.
    mech3::LookStep turned = rest;
    turned.angles.yaw = 0.6f;
    float after[4], turn[4];
    mech3::ease_aimed_look(view, turned, kStep, looks.previous, after);
    mech3::turn_between(looks.previous, after, turn);
    EXPECT(std::fabs(angle_of(turn) - 0.2f * view.look_rate * kStep) < 0.002f);
}

// The picture at the end of one step's frames and at the start of the next
// one's, with the whole camera worked out as the engine does. The legs turn, a
// recoil kick shakes the torso, the player twists it, holds a side look and
// goes in and out of the free look: none of it may make the view jump.
TEST(live_view_does_not_jump_at_the_steps) {
    mech3::CockpitCamera camera;
    camera.torso_look = 1;
    mech3::AimedView view;
    view.camera = &camera;
    view.look_rate = 6.0f;
    view.limits = {kLookYaw, kLookUp, kLookDown};

    struct Drawn {
        float orientation[4], camera[4], aimed[4];
        mech3::AimedView view;
    };
    const auto look_at = [](int step) {
        mech3::LookStep look;
        look.angles.yaw = 0.05f * static_cast<float>(step);
        look.angles.look_yaw = 0.5f;
        return look;
    };
    // A step as CockpitCamera::update and PlayerView::place_look do it.
    const auto step_on = [&](const Drawn &from, int step, Drawn *to) {
        mech3::torso_yaw_pitch(0.021f * static_cast<float>(step), 0, to->orientation);
        view.is_free_look = step >= 8 && step < 12;
        mech3::torso_yaw_pitch(step >= 14 ? 1.55f : 0.0f, 0, camera.look_q);
        const mech3::LookStep look = look_at(step);
        const float kick = step >= 4 ? 0.05f * std::pow(0.8f, static_cast<float>(step - 4)) : 0.0f;
        float aim[4], free_look[4], target[4], offset[3];
        mech3::torso_yaw_pitch(look.angles.yaw, look.angles.pitch + kick, aim);
        mech3::torso_yaw_pitch(look.angles.yaw + look.angles.look_yaw, look.angles.pitch,
                               free_look);
        mech3::CockpitInputs in;
        in.orientation = to->orientation;
        in.aim = aim;
        in.held = view.is_free_look ? free_look : nullptr;
        camera.look_target(in, 0.0f, target, offset);
        mech3::PlayerView::look_step(from.camera, target, kStep, view.look_rate, to->camera);
        mech3::ease_aimed_look(view, look, kStep, from.aimed, to->aimed);
        to->view = view;
    };
    // The camera a frame draws between `previous` and `newest`.
    const auto draw = [&](const Drawn &previous, const Drawn &newest, int step, float alpha,
                          float out[4]) {
        mech3::AimedLooks looks;
        std::memcpy(looks.previous, previous.aimed, sizeof looks.previous);
        std::memcpy(looks.newest, newest.aimed, sizeof looks.newest);
        float foreseen[4];
        mech3::ease_aimed_look(previous.view, look_at(step), kStep, previous.aimed, foreseen);
        mech3::turn_between(newest.aimed, foreseen, looks.unforeseen);
        mech3::ease_aimed_look(newest.view, look_at(step + 1), kStep, newest.aimed,
                               looks.next_still);
        std::memcpy(looks.next_moved, looks.next_still, sizeof looks.next_moved);
        float lead[4], blended[4], inverse[4], a[4], b[4];
        mech3::aimed_look_lead(looks, alpha, lead);
        zmth::quat_slerp(previous.camera, newest.camera, alpha, blended);
        for (int i = 0; i < 4; ++i)
            inverse[i] = i == 0 ? newest.orientation[0] : -newest.orientation[i];
        zmth::quat_mul(newest.orientation, lead, a);
        zmth::quat_mul(a, inverse, b);
        zmth::quat_mul(b, blended, out);
    };

    Drawn steps[20] = {};
    for (Drawn &step : steps)
        step.orientation[0] = step.camera[0] = step.aimed[0] = 1.0f, step.view = view;
    for (int step = 1; step < 20; ++step)
        step_on(steps[step - 1], step, &steps[step]);
    for (int step = 2; step < 19; ++step) {
        float before[4], after[4], jump[4];
        draw(steps[step - 1], steps[step], step, 1.0f, before);
        draw(steps[step], steps[step + 1], step + 1, 0.0f, after);
        mech3::turn_between(before, after, jump);
        if (angle_of(jump) >= 0.003f)
            std::printf("  step %d: %g radians\n", step, angle_of(jump));
        EXPECT(angle_of(jump) < 0.003f); // a sixth of a degree
    }
}

TEST(live_view_ease_follows_the_options_view_and_keys) {
    const zfix::Options kept = zfix::options();
    mech3::AxisBinding *axes = mech3::axis_bindings();
    const int32_t kept_yaw_source = axes[1].source, kept_pitch_source = axes[2].source;
    axes[1].source = 9, axes[2].source = 10; // the mouse
    zfix::options().fixed = true;
    zfix::options().precise_mouse = false;
    zfix::options().mouse_vector = false;
    mech3::LookEase ease = mech3::controls_look_ease(0, false, false, false);
    EXPECT(!ease.is_pitch_straight && !ease.is_twist_straight && !ease.is_look_straight &&
           !ease.is_vector);

    zfix::options().mouse_vector = true;
    EXPECT(mech3::controls_look_ease(0, false, false, false).is_vector);
    EXPECT(!mech3::controls_look_ease(0, true, false, false).is_vector);

    zfix::options().precise_mouse = true;
    for (const int32_t view : {0, 1, 3}) {
        // The torso keeps its weight; only with TORSO AUTO RETURN does it take the mouse's places.
        ease = mech3::controls_look_ease(view, false, false, view != 1);
        EXPECT(!ease.is_pitch_straight && !ease.is_twist_straight && ease.is_look_straight &&
               !ease.is_vector && ease.is_turned_by_mouse == (view != 1));
    }
    ease = mech3::controls_look_ease(0, false, true, false);
    EXPECT(ease.is_pitch_straight && !ease.is_twist_straight && ease.is_look_straight);
    EXPECT(!mech3::controls_look_ease(2, false, false, false).is_twist_straight);

    axes[2].source = 2; // the pitch on a stick
    ease = mech3::controls_look_ease(0, false, false, false);
    EXPECT(!ease.is_pitch_straight && !ease.is_twist_straight && !ease.is_vector);
    axes[1].source = kept_yaw_source, axes[2].source = kept_pitch_source;
    zfix::options() = kept;
}

// With PRECISE MOUSE the torso owes the hand's turn and makes it with the
// original's easing. A drawn frame has to foresee that turn exactly, or the
// picture jumps when the step comes. Played through the player's own controls.
TEST(live_view_foresees_the_turn_the_torso_owes_the_mouse) {
    const zfix::Options kept_options = zfix::options();
    const mech3::ControlsCalls kept_calls = mech3::controls_calls();
    const mech3::AxisTable kept_axes = mech3::axis_table();
    zfix::options().fixed = zfix::options().precise_mouse = true;
    mech3::axis_table().axes[1] = {9, 1.0f, 0, 0}, mech3::axis_table().axes[2] = {10, 1.0f, 0, 0};
    constexpr int kTwistLeftKey = 8;
    static bool is_twist_key_held;
    static zin::MouseInfo motion;
    mech3::controls_calls().command = [](int command) {
        return is_twist_key_held && command == kTwistLeftKey ? 2u : 0u;
    };
    mech3::controls_calls().joy_present = [] { return false; };
    mech3::controls_calls().mouse_info = [] { return static_cast<const void *>(&motion); };

    PlayerTorso player;
    mech3::PlayerControls controls;
    controls.owner = &player.mech;
    player.mech.controls = &controls;
    mech3::Torso &torso = player.torso;
    float furthest_yaw = 0.0f;
    bool has_foreseen_all = true;
    for (int step = 0; step < 240; ++step) {
        const bool is_stroke = step % 40 < 12;
        const float direction = step < 120 ? -1.0f : 1.0f;
        motion = zin::MouseInfo{};
        motion.fdx = is_stroke ? direction * 0.12f * static_cast<float>(1 + step % 3) : 0.0f;
        motion.fdy = is_stroke ? 0.05f : 0.0f;
        is_twist_key_held = step >= 60 && step < 70;
        g_zoomed_in = step >= 85 && step < 95;
        // Strokes cut short by the free look (1) and the pointer (2).
        controls.view = step >= 128 && step < 140 ? 1 : step >= 168 && step < 180 ? 2 : 0;
        if (step == 215 || step == 230)
            torso.centring = 1; // CENTER TORSO, the first with a turn still owed
        const mech3::LookState state = mech3::newest_look(player.mech);
        const mech3::LookStep next = mech3::look_after_motion(player.mech, state, motion);
        controls.update(kStep);
        torso.set_twist(controls.twist, controls.axis_30);
        torso.set_pitch(controls.pitch, controls.axis_2c);
        torso.update(kStep);
        const bool is_foreseen = same_bits(next.angles.yaw, torso.yaw) &&
                                 same_bits(next.angles.pitch, torso.pitch) &&
                                 same_bits(next.angles.look_yaw, torso.look_yaw_angle) &&
                                 same_bits(next.angles.look_pitch, torso.look_pitch_angle);
        if (!is_foreseen)
            std::printf("  step %d: yaw %g foreseen %g\n", step, torso.yaw, next.angles.yaw);
        has_foreseen_all = has_foreseen_all && is_foreseen;
        furthest_yaw = std::fmax(furthest_yaw, std::fabs(torso.yaw));
    }
    EXPECT(has_foreseen_all);
    EXPECT(furthest_yaw > 0.3f); // the strokes did turn it
    g_zoomed_in = false;
    mech3::axis_table() = kept_axes;
    mech3::controls_calls() = kept_calls;
    zfix::options() = kept_options;
}

TEST(live_view_is_on_by_default) { EXPECT(mech3::live_view_enabled()); }
