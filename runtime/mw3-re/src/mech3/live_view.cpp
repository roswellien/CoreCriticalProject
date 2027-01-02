#include "mech3/live_view.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "gamez/zinput/zinput.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zutil/zfix.h"
#include "mech3/app_view.h"
#include "mech3/dedicated_drive.h"
#include "mech3/fixed_step.h"
#include "mech3/live_view_math.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
#include "mech3/mech_reader.h"
#include "mech3/player_view.h"
#include "upgrades/clock/fixed_clock.h"

// The step's results are matched to the last bit, so no fused multiply-adds.
#pragma STDC FP_CONTRACT OFF

namespace mech3 {

LookStep next_look(const LookState &state, const LookInputs &targets, const LookEase &ease,
                   const MouseTurn &mouse_turn, float dt) {
    LookInputs eased = state.inputs;
    controls_ease_look(targets, ease, dt, &eased);
    if (ease.is_turned_by_mouse) {
        MouseTorsoAxis mouse_yaw = state.mouse_yaw, mouse_pitch = state.mouse_pitch;
        controls_turn_by_mouse(mouse_turn, &mouse_yaw, &mouse_pitch, &eased);
    }
    LookStep next;
    next.inputs = {eased.twist, eased.pitch, eased.look_yaw, eased.look_pitch};
    next.angles = state.angles;
    // Torso::update levels a locked pitch once before the angles, and again in them.
    if (state.pitch_lock) {
        torso_update_pitch_level(dt, &next.angles.pitch);
        next.inputs.pitch = 0.0f;
    }
    TorsoStep step;
    step.dt = dt;
    step.pitch_lock = state.pitch_lock;
    step.slow = state.slow;
    const bool is_turned = next.inputs.twist != 0.0f || next.inputs.pitch != 0.0f ||
                           next.inputs.look_yaw != 0.0f || next.inputs.look_pitch != 0.0f;
    next.has_ended_centring = state.is_centring && is_turned;
    const bool is_centring = state.is_centring && !is_turned;
    step.approach_mode = state.absolute || is_centring;
    if (is_centring)
        step.rate = state.slow ? kTorsoZoomedRate : kTorsoCentreRate;
    else if (state.absolute)
        step.rate = kTorsoLevelRate;
    step.torso = state.torso;
    step.look = state.look;
    torso_player_angles(step, &next.inputs, &next.angles);
    return next;
}

float live_angle(float newest, float next_still, float next_moved, float alpha, float low,
                 float high) {
    if (alpha >= 1.0f)
        return next_moved;
    const float drawn = newest + alpha * (next_still - newest) + (next_moved - next_still);
    // A step past the limits (SMALL FIXES off, the absolute mode) is drawn there.
    const float lowest = std::min({low, newest, next_moved}),
                highest = std::max({high, newest, next_moved});
    return std::clamp(drawn, lowest, highest);
}

void live_rotation(const float newest[4], const float next_still[4], const float next_moved[4],
                   float alpha, float out[4]) {
    if (alpha >= 1.0f) {
        std::memcpy(out, next_moved, 4 * sizeof(float));
        return;
    }
    float without_mouse[4], mouse_turn[4];
    zmth::quat_slerp(newest, next_still, alpha, without_mouse);
    const float still_inverse[4] = {next_still[0], -next_still[1], -next_still[2], -next_still[3]};
    zmth::quat_mul(still_inverse, next_moved, mouse_turn);
    zmth::quat_mul(without_mouse, mouse_turn, out);
}

void aimed_look_target(const AimedView &view, const LookStep &look, float out[4]) {
    const float still_mech[4] = {1, 0, 0, 0};
    const TorsoAngles &angles = look.angles;
    float aim[4], free_look[4];
    torso_yaw_pitch(angles.yaw, angles.pitch, aim);
    torso_yaw_pitch(angles.look_yaw + angles.yaw, angles.look_pitch + angles.pitch, free_look);
    CockpitInputs in;
    in.orientation = still_mech;
    in.aim = aim;
    in.held = view.is_free_look ? free_look : nullptr;
    in.is_look_direction_left_out = true;
    if (view.has_head_bob) {
        in.head_bob = true;
        in.head_bob_scale = view.head_bob_scale;
        // The head leans into the torso's turn, not at a limit. As the hooks answer
        // (0x00465900, 0x004658c0), whose names are swapped: the pitch rate is the twist.
        const bool is_yaw_at_limit = std::fabs(angles.yaw) == view.limits.max_yaw;
        const bool is_pitch_at_limit =
            angles.pitch == view.limits.min_pitch || angles.pitch == view.limits.max_pitch;
        in.torso_pitch_rate = is_yaw_at_limit ? 0.0f : look.inputs.twist;
        in.torso_yaw_rate = is_pitch_at_limit ? 0.0f : look.inputs.pitch;
    }
    float offset[3];
    view.camera->look_target(in, 0.0f, out, offset);
}

void ease_aimed_look(const AimedView &view, const LookStep &look, float dt, const float from[4],
                     float out[4]) {
    float target[4];
    aimed_look_target(view, look, target);
    PlayerView::look_step(from, target, dt, view.look_rate, out);
}

void turn_between(const float from[4], const float to[4], float out[4]) {
    const float from_inverse[4] = {from[0], -from[1], -from[2], -from[3]};
    zmth::quat_mul(to, from_inverse, out);
}

void aimed_look_lead(const AimedLooks &looks, float alpha, float out[4]) {
    const float no_turn[4] = {1, 0, 0, 0};
    float blended[4], next[4], unforeseen_left[4], live[4];
    zmth::quat_slerp(looks.previous, looks.newest, alpha, blended);
    live_rotation(looks.newest, looks.next_still, looks.next_moved, alpha, next);
    zmth::quat_slerp(looks.unforeseen, no_turn, alpha, unforeseen_left);
    zmth::quat_mul(unforeseen_left, next, live);
    turn_between(blended, live, out);
}

namespace {

// The commands that turn the torso (docs/controls.md), as PlayerControls::update reads them.
constexpr int kPitchUp = 4, kPitchDown = 5, kTwistLeft = 8, kTwistRight = 9;
constexpr float kTwistKey = 1.5f; // a twist key's target
constexpr int kCockpitCamera = 1; // CameraMode::id
constexpr int kPointerView = 2; // the mouse moves the reticle, and the torso turns by the keys
constexpr float kPlacedDistance = 50.0f; // metres in one step: interp draws such a mech where it is
constexpr float kStepSeconds = static_cast<float>(FixedStep::kStepSeconds);

// The player's aim as a step left it.
struct AimRecord {
    const Mech *mech = nullptr; // null: no such step
    float yaw = 0, pitch = 0;
    const void *torso_node = nullptr;
    Vec3 position{};
    AimedView view; // its camera null: the view isn't from the cockpit
    float aimed_look[4] = {1, 0, 0, 0};
    float unforeseen[4] = {1, 0, 0, 0}; // AimedLooks'
};

bool g_enabled = true;
uint64_t g_frames_placed = 0;
AimRecord g_previous, g_newest;

void copy4(float *to, const float *from) { std::memcpy(to, from, 4 * sizeof(float)); }
float lerp(float a, float b, float t) { return a + (b - a) * t; }

// A mech rebuilt or put elsewhere by the newest step, which the drawing doesn't blend.
bool was_placed_elsewhere() {
    const float x = g_newest.position.x - g_previous.position.x;
    const float y = g_newest.position.y - g_previous.position.y;
    const float z = g_newest.position.z - g_previous.position.z;
    const bool is_far = x * x + y * y + z * z > kPlacedDistance * kPlacedDistance;
    return is_far || g_newest.torso_node != g_previous.torso_node;
}

// False where the next step does more to the torso than next_look works out, or
// where the view isn't the player's: the frame then stays the blend.
bool can_place(const Mech *mech, const PlayerView *view) {
    if (!mech || !view || view->target != mech || mech->arena_bot)
        return false;
    if (!mech->torso || !mech->torso->node || !mech->torso->rotation || !mech->controls ||
        !mech->pilot)
        return false;
    if (g_previous.mech != mech || g_newest.mech != mech || was_placed_elsewhere())
        return false;
    if (!mech->takes_torso_input())
        return false;
    constexpr int kLegsCentring = 2; // the legs turn under the torso, which turns back on them
    if (mech->torso->mode != 1 || mech->torso->centring == kLegsCentring)
        return false;
    // The gyro's motion can't be read before its step takes it, so a frame that
    // left it out would jump at every step.
    const bool gyro_turns_the_torso = zfix::gyro_aim_on() && mech->controls->view != kPointerView;
    return !gyro_turns_the_torso && !dedicated_drive_is_resting();
}

// The reticle zoomed in, which slows the torso (mech_part_update.cpp's slow_turn).
bool is_zoomed_in(Mech &mech) {
    void *screen = heat_calls().screen ? heat_calls().screen(mech) : nullptr;
    return screen && part_calls().screen_flags && !(part_calls().screen_flags(screen) & 0x10);
}

bool is_held(int command) {
    const uint32_t state =
        controls_calls().command ? controls_calls().command(command) : zin::command(command);
    return (state & 3) != 0;
}

// A stick's twist and pitch, as read_axes (0x00427870) takes them.
LookInputs stick_targets(int32_t view) {
    const AxisBinding *axes = axis_bindings();
    const ControlsCalls &calls = controls_calls();
    const auto *stick = static_cast<const platform::JoyState *>(calls.joy_state ? calls.joy_state()
                                                                                : zin::joy_state());
    const bool has_stick = calls.joy_present ? calls.joy_present() : zin::joy_present();
    const bool ignores_stick = zfix::options().fixed && !has_stick;
    const auto read = [&](const AxisBinding &axis) {
        const bool is_bound = axis.source != 0 && !(ignores_stick && axis.source <= 8);
        return is_bound ? std::clamp(axis.value(stick, zin::mouse_info()), -1.0f, 1.0f) : 0.0f;
    };
    const float yaw = read(axes[1]), pitch = read(axes[2]);
    LookInputs targets;
    if (view == 1)
        targets.look_yaw = yaw, targets.look_pitch = pitch;
    else
        targets.twist = yaw, targets.pitch = pitch;
    return targets;
}

// What the next step's controls ease toward if the mouse moves by `motion`.
LookInputs next_targets(int32_t view, const zin::MouseInfo &motion) {
    const AxisBinding *axes = axis_bindings();
    const bool is_on_mouse = axes[1].source >= 9 && axes[2].source >= 9;
    LookInputs targets;
    if (is_on_mouse) {
        const float yaw_motion = axes[1].delta(nullptr, &motion),
                    pitch_motion = axes[2].delta(nullptr, &motion);
        mouse_look_targets(view, yaw_motion, pitch_motion, kStepSeconds, &targets);
    } else {
        targets = stick_targets(view);
    }
    if (is_held(kTwistLeft))
        targets.twist = kTwistKey;
    else if (is_held(kTwistRight))
        targets.twist = -kTwistKey;
    if (is_held(kPitchUp))
        targets.pitch = 1.0f;
    else if (is_held(kPitchDown))
        targets.pitch = -1.0f;
    return targets;
}

// The player's cockpit camera when it sits at the pilot's eye, else null. The
// outside cameras trail the mech by design and keep the blend.
const CockpitCamera *eye_camera(const PlayerView &view) {
    if (!view.mode || view.mode->id != kCockpitCamera || view.dist != 0.0f)
        return nullptr;
    const auto *camera = dynamic_cast<const CockpitCamera *>(view.mode);
    return camera && !camera->fixed && camera->torso_look ? camera : nullptr;
}

AimedView aimed_view(const Mech &mech, const CockpitCamera *camera, const TorsoLimits &limits) {
    AimedView view;
    view.camera = camera;
    view.look_rate = camera->look_rate;
    view.is_free_look = mech.torso->view_aim;
    view.limits = limits;
    view.has_head_bob = view_hooks().head_bob();
    if (view.has_head_bob)
        view.head_bob_scale = view_hooks().head_bob_scale();
    return view;
}

bool is_same(const TorsoAngles &a, const TorsoAngles &b) {
    return a.yaw == b.yaw && a.pitch == b.pitch && a.look_yaw == b.look_yaw &&
           a.look_pitch == b.look_pitch;
}

} // namespace

LookState newest_look(Mech &mech) {
    const MechControls &controls = *mech.controls;
    const Torso &torso = *mech.torso;
    LookState state;
    state.inputs = {controls.pitch, controls.twist, controls.axis_2c, controls.axis_30};
    state.angles = {torso.yaw, torso.pitch, torso.look_yaw_angle, torso.look_pitch_angle};
    state.pitch_lock = torso.pitch_lock;
    state.slow = is_zoomed_in(mech);
    state.absolute = torso.absolute;
    state.is_centring = torso.centring != 0;
    if (const auto *player = dynamic_cast<const PlayerControls *>(mech.controls)) {
        state.mouse_yaw = player->mouse_yaw;
        state.mouse_pitch = player->mouse_pitch;
    }
    const MechDfn *dfn =
        update_calls().dfn ? update_calls().dfn(mech) : mech_dfn(mech.pilot->roster);
    state.torso = {dfn->get<float>(0x174), dfn->get<float>(0x178), dfn->get<float>(0x17c)};
    state.look = state.torso;
    if (part_calls().look_limits)
        part_calls().look_limits(mech, &state.look.max_yaw, &state.look.max_pitch,
                                 &state.look.min_pitch);
    return state;
}

LookStep look_after_motion(const Mech &mech, const LookState &state, const zin::MouseInfo &motion) {
    const int32_t view = mech.controls->view;
    const auto *controls = dynamic_cast<const PlayerControls *>(mech.controls);
    const bool is_turned_by_mouse = controls && controls->is_turned_by_mouse();
    const bool is_pitch_key_held = is_held(kPitchUp) || is_held(kPitchDown);
    const bool is_twist_key_held = is_held(kTwistLeft) || is_held(kTwistRight);
    const LookEase ease =
        controls_look_ease(view, is_pitch_key_held, is_twist_key_held, is_turned_by_mouse);
    const LookInputs targets = next_targets(view, motion);
    MouseTurn turn;
    if (is_turned_by_mouse) {
        const AxisBinding *axes = axis_bindings();
        turn = controls->mouse_turn(kStepSeconds, axes[1].delta(nullptr, &motion),
                                    axes[2].delta(nullptr, &motion), targets, state.is_centring);
    }
    return next_look(state, targets, ease, turn, kStepSeconds);
}

void live_view_set_enabled(bool on) { g_enabled = on; }
bool live_view_enabled() { return g_enabled; }
uint64_t live_view_frames_placed() { return g_frames_placed; }

void live_view_reset() {
    g_previous = {};
    g_newest = {};
}

void live_view_after_step() {
    if (!g_enabled)
        return;
    g_previous = g_newest;
    g_newest = {};
    Mech *mech = world().player;
    const PlayerView *view = program_view();
    if (!mech || !mech->torso || !mech->transform || !mech->controls || !mech->pilot)
        return;
    if (!view || view->target != mech)
        return;
    const Torso &torso = *mech->torso;
    g_newest.mech = mech;
    g_newest.yaw = torso.yaw;
    g_newest.pitch = torso.pitch;
    g_newest.torso_node = torso.node;
    g_newest.position = {mech->transform[9], mech->transform[10], mech->transform[11]};
    const CockpitCamera *camera = eye_camera(*view);
    if (!camera)
        return;
    const LookState state = newest_look(*mech);
    const LookStep look{state.angles,
                        {torso.twist_in, torso.pitch_in, torso.look_yaw, torso.look_pitch}};
    g_newest.view = aimed_view(*mech, camera, state.look);
    const bool has_look_before = g_previous.mech == mech && g_previous.view.camera == camera;
    if (!has_look_before) {
        aimed_look_target(g_newest.view, look, g_newest.aimed_look); // a new view: taken as settled
        return;
    }
    ease_aimed_look(g_newest.view, look, kStepSeconds, g_previous.aimed_look, g_newest.aimed_look);
    float foreseen[4];
    ease_aimed_look(g_previous.view, look, kStepSeconds, g_previous.aimed_look, foreseen);
    turn_between(g_newest.aimed_look, foreseen, g_newest.unforeseen);
}

void live_view_place(float alpha) {
    if (!g_enabled)
        return;
    Mech *player = world().player;
    const PlayerView *view = program_view();
    if (!can_place(player, view))
        return;
    // Right after a change of camera the torso and the view can't both be drawn
    // ahead, and the cockpit would turn away from the eye in it.
    const CockpitCamera *camera = eye_camera(*view);
    if (g_previous.view.camera != camera || g_newest.view.camera != camera)
        return;
    Mech &mech = *player;
    const Torso &torso = *mech.torso;

    const zin::MouseInfo no_motion{};
    zin::MouseInfo motion{};
    // --no-aim-preview: the mouse shows only once a step has read it.
    const bool has_motion = fclock::state().preview && zin::mouse_preview(&motion);
    LookState state = newest_look(mech);
    const LookStep moved = look_after_motion(mech, state, has_motion ? motion : no_motion);
    // The motion ends CENTER TORSO; without this, the centring it calls off would count as its own.
    if (moved.has_ended_centring)
        state.is_centring = false;
    const LookStep still = look_after_motion(mech, state, no_motion);

    // The torso, from where the blend has it. Its pose, recoil and shake stay the blend's.
    const float yaw = live_angle(state.angles.yaw, still.angles.yaw, moved.angles.yaw, alpha,
                                 -state.torso.max_yaw, state.torso.max_yaw);
    const float pitch = live_angle(state.angles.pitch, still.angles.pitch, moved.angles.pitch,
                                   alpha, state.torso.min_pitch, state.torso.max_pitch);
    float blended[4], live[4], torso_turn[4];
    torso_yaw_pitch(lerp(g_previous.yaw, g_newest.yaw, alpha),
                    lerp(g_previous.pitch, g_newest.pitch, alpha), blended);
    torso_yaw_pitch(yaw, pitch, live);
    turn_between(blended, live, torso_turn);
    if (!program_turn_drawn_torso(mech, torso_turn))
        return;
    ++g_frames_placed;
    if (!is_same(still.angles, moved.angles))
        ++fclock::state().previewed;

    // The view: only the player's own aiming is drawn ahead, by the difference
    // between that part of the look now and as blended. How the view follows the
    // mech's turning, recoil and shake is in the blended camera already.
    if (!camera)
        return;
    AimedLooks looks;
    copy4(looks.previous, g_previous.aimed_look);
    copy4(looks.newest, g_newest.aimed_look);
    copy4(looks.unforeseen, g_newest.unforeseen);
    ease_aimed_look(g_newest.view, still, kStepSeconds, g_newest.aimed_look, looks.next_still);
    ease_aimed_look(g_newest.view, moved, kStepSeconds, g_newest.aimed_look, looks.next_moved);
    float look_turn[4];
    aimed_look_lead(looks, alpha, look_turn);
    program_turn_drawn_camera(mech, torso_turn, look_turn);
}

} // namespace mech3
