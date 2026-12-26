#pragma once
#include <memory>
#include <cstdint>

// Ours (#485, runtime/mw3-re/docs/fixed-step.md): drawing between simulation
// steps. With the fixed 1/30 s step a fast monitor draws several frames per
// step; without blending, everything would move in visible 30 Hz jumps. After
// each step `record` keeps every object3d's transforms (the local 3x4 at data
// +0x30 and, while valid, the cached world 3x4 at +0x60). Before a frame is
// drawn, `apply` writes each moved node's blend between its last two records
// (position and per-row scale in a straight line, rotation by quaternion
// slerp), keeping every node's transform and world cache as it found them;
// `restore` puts those back right after the draw (a cache the draw rebuilt
// from the blended chain too), so the simulation never sees a blended value.
// A node that moved farther than a step allows (spawned, placed, a camera
// cut) is drawn where it is.
namespace zcls {

struct Node;

namespace interp {
// Host-only opt-in for recording-time camera cut detection (defaults off).
// Package builds keep this disabled regardless of caller requests.
void set_camera_history_enabled(bool enabled);
bool camera_history_enabled();
// Observes interpolation provenance without deriving or changing guest FP state.
std::uint64_t camera_history_epoch(const Node* node);

// The farthest a node may move in one step and still be blended, in meters.
// The fastest campaign objects (missiles) move well under this in 1/30 s.
constexpr float kSnapDistance = 50.0f;

// At the end of each step, before `record`: every stale cached world matrix in
// the world tree rebuilt from the exact transforms. The original's draw did so
// after each of its frames, and the game reads a cache stale or not (a
// vehicle's turret turn), so this runs once a step however many frames are
// drawn; `restore` keeps the draws themselves out of the caches.
void settle_world_caches();
// After each step's camera placing (world_tick): camera_prepare for each camera
// the last draw drew, from its exact place, as the original's draw after each
// frame did; `restore` puts each draw's own, from blended places, back.
void prepare_cameras();
// A camera the draw places itself from the drawn (blended) scene, which the
// simulation reads: the reticle's zoom window. The steps place it instead:
// prepare_cameras calls `place` each step, whether or not the last draw drew
// the camera, and prepares it when `place` placed it (a draw would show it),
// where the last draw drew it, else just after the first camera (the player
// view's, which the draw draws just before the zoom pass); `place` runs once
// the cameras before it are prepared. `restore` always puts back what a draw
// did to it.
struct StepCamera {
  Node* (*camera)() = nullptr;  // that camera, shown or not; null with none
  bool (*place)() = nullptr;    // placed from the step's exact scene; false while no draw would show it
};
void set_step_camera(StepCamera step_camera);
void record();
void apply(float alpha);
void restore();
// Ours (#766, from upstream's BT-50 blend_hold): a node the drawing changes
// beyond the blend, the aim preview's torso and cockpit camera. Between apply
// and restore only. `hold` gives the node's own place to change: an object3d's
// local 3x4, or a copy of a posed camera's position and angles (six floats).
// `held` takes the change as part of the drawing (a camera's copy set through
// its setters), so restore puts the step's own transform back. Null from
// `hold`: nothing to change (not kept by apply, or a camera given a matrix).
float* hold(Node* node);
void held(Node* node);
// A node's slot is being freed: its records go, so a node made in the same
// slot starts fresh (node_slot_free).
void forget(const Node* node);
// Everything dropped (a mission start). A return from the pause menu keeps the
// cameras the last mission frame drew, so the steps before the next draw
// prepare the same cameras that frame did.
void clear(bool keep_drawn_cameras = false);

// The blend of two 3x4 transforms (rows right, up, forward, then the position)
// at t in 0..1, as `apply` does it; for the tests.
void blend_matrix(const float from[12], const float to[12], float t, float out[12]);

// Ours (#781): true only while a PhotoDrawScope is active on the game thread.
// Shared render code uses this for photo-only early-outs so inactive play stays identical.
bool photo_drawing();

// Ours (#781): RAII scope for frozen photo-frame drawing. Snapshots scene,
// camera, node, light, zone, view/projection, fog, culling and interpolation
// state BEFORE applying entry_alpha, then strictly restores all borrowed state
// (including transforms moved during drawing) on scope exit or exception.
class PhotoDrawScope {
  public:
    explicit PhotoDrawScope(float entry_alpha);
    ~PhotoDrawScope();
    PhotoDrawScope(const PhotoDrawScope &) = delete;
    PhotoDrawScope &operator=(const PhotoDrawScope &) = delete;

  private:
    struct SavedState;
    void restore_state() noexcept;
    std::unique_ptr<SavedState> saved_;
};

}  // namespace interp
}  // namespace zcls
