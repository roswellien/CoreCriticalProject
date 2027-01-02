#pragma once

#include "gamez/zinput/zinput.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/player_view.h"

// Ours (#751): the live view's math (live_view.h), kept apart from the engine's
// state so tests can compare it with the step's own result.
//
// For each angle, `newest` is the newest step's, `next_still` the next step's
// with no new mouse motion, `next_moved` the next step's with the motion so far:
//     drawn = newest + alpha * (next_still - newest) + (next_moved - next_still)
// Keys, a stick and what the torso is already doing come in over the step; what
// the step will make of the mouse's motion counts at once. At alpha = 1 this is the next step's own value, so the
// picture does not jump when that step comes.
namespace mech3 {

// The player's look as a step leaves it, and what the next step reads with it.
struct LookState {
    LookInputs inputs; // the controls' eased inputs
    TorsoAngles angles;
    bool pitch_lock = false;
    bool slow = false;        // zoomed in: the torso turns at 0.3 of its rate
    bool absolute = false;    // the inputs are positions, not rates
    bool is_centring = false; // CENTER TORSO: until the player turns it again
    TorsoLimits torso, look;
    MouseTorsoAxis mouse_yaw, mouse_pitch; // PRECISE MOUSE: the turn the torso still owes the hand
};

struct LookStep {
    TorsoAngles angles;
    TorsoInputs inputs;              // as the torso's update leaves them
    bool has_ended_centring = false; // the inputs called CENTER TORSO off
};

// The look after the next step, as PlayerControls::update (0x00427d60) and
// Torso::update (0x00464e80, mode 1) work it out. Not while the legs centre
// under the torso. `mouse_turn` counts only with ease.is_turned_by_mouse.
LookStep next_look(const LookState &state, const LookInputs &targets, const LookEase &ease,
                   const MouseTurn &mouse_turn, float dt);
// The player's look now, and after the next step if the mouse moves by `motion`
// until then. The player's controls, torso and held keys are read as they are.
LookState newest_look(Mech &mech);
LookStep look_after_motion(const Mech &mech, const LookState &state, const zin::MouseInfo &motion);

// What of the cockpit camera's look comes from the player's aiming alone, in
// the mech's frame: the original's easing (CockpitCamera::update,
// PlayerView::place_look) after the torso, as if the mech stood still, nothing
// shook it and no look key were held. The blended camera has all of that.
struct AimedView {
    const CockpitCamera *camera = nullptr;
    float look_rate = 0;       // the camera's, a second
    bool is_free_look = false; // the torso's view_aim: the view is off the torso's aim
    TorsoLimits limits;        // the free look's
    bool has_head_bob = false;
    float head_bob_scale = 0;
};
// Where that look eases to after a step that left the torso at `look`.
void aimed_look_target(const AimedView &view, const LookStep &look, float out[4]);
// The look after that step; `from` is the one before it.
void ease_aimed_look(const AimedView &view, const LookStep &look, float dt, const float from[4],
                     float out[4]);
// The turn from `from` to `to`.
void turn_between(const float from[4], const float to[4], float out[4]);

// That look as the last two steps left it, and after the next one.
struct AimedLooks {
    float previous[4] = {1, 0, 0, 0}, newest[4] = {1, 0, 0, 0};
    // From `newest` to what the frames before that step took it to be: a switch to
    // or from the free look comes inside a step, so they could not know of it.
    float unforeseen[4] = {1, 0, 0, 0};
    float next_still[4] = {1, 0, 0, 0}, next_moved[4] = {1, 0, 0, 0};
};
// The turn that takes the blended camera to the live one, in the mech's frame.
void aimed_look_lead(const AimedLooks &looks, float alpha, float out[4]);

// The formula above for one angle, kept in low..high unless a step is past them.
float live_angle(float newest, float next_still, float next_moved, float alpha, float low,
                 float high);
// And for a rotation (w, x, y, z).
void live_rotation(const float newest[4], const float next_still[4], const float next_moved[4],
                   float alpha, float out[4]);

} // namespace mech3
