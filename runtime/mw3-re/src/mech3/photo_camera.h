#pragma once

// Ours (#781): detached photo-camera math, independent of SDL, engine handles and rendering.
// begin() takes the displayed entry pose; update() consumes camera input and real seconds.
// Targets are owned position copies. Nothing here reads game state or writes files.
//
// As in arena_camera.h, y is up and forward is
// (cos(pitch) * sin(yaw), -sin(pitch), cos(pitch) * cos(yaw)). Positive pitch looks
// down; screen-right is (-cos(yaw), 0, sin(yaw)). The scene adapter will use
// (-pitch, yaw + pi, roll), because the scene camera looks along its own -z.
// Roll changes framing, while flying sideways stays horizontal and Q/E stays world-vertical.

#include <cstddef>
#include <vector>

namespace mech3::photo {

enum class Mode { Free, Orbit };

struct Pose {
    float eye[3] = {};
    float yaw = 0;   // radians
    float pitch = 0; // radians, positive down
    float roll = 0;  // radians, passed unchanged to the scene adapter
    float vertical_fov_degrees = 60;
};

struct Target {
    float centre[3] = {}; // world metres; no mission handles or borrowed storage
};

struct Input {
    float forward = 0;     // held -1..1: W minus S; changes radius in orbit
    float right = 0;       // held -1..1: D minus A; free mode only
    float up = 0;          // held -1..1: E minus Q; free mode only
    float look_right = 0;  // held -1..1: right arrow minus left arrow
    float look_down = 0;   // held -1..1: down arrow minus up arrow
    float roll = 0;        // held -1..1: X minus Z
    float fov = 0;         // held -1..1: widen minus narrow (PgDn minus PgUp)
    float look_dx = 0;     // mouse displacement right, in counts, not counts/second
    float look_dy = 0;     // mouse displacement down, in counts
    float fov_steps = 0;   // wheel notches, positive narrows the vertical FOV
    float speed_steps = 0; // +/- presses, positive increases metres/second
    bool fast = false;
    bool slow = false;
};

constexpr float kLookRadiansPerCount = 0.004f;
constexpr float kArrowLookRadiansPerSecond = 1.5f;
constexpr float kRollRadiansPerSecond = 1.0f;
constexpr float kMaxPitch = 1.5f; // stops the free view just short of its vertical singularity
constexpr float kDefaultSpeed = 40.0f;
constexpr float kMinimumSpeed = 1.0f;
constexpr float kMaximumSpeed = 1000.0f;
constexpr float kFastFactor = 4.0f;
constexpr float kSlowFactor = 0.25f; // both modifiers held cancel each other
constexpr float kSpeedStepFactor = 1.25f;
constexpr float kMinimumVerticalFov = 10.0f;
constexpr float kMaximumVerticalFov = 120.0f;
constexpr float kFovDegreesPerSecond = 45.0f;
constexpr float kFovDegreesPerStep = 5.0f;
constexpr float kMinimumOrbitRadius = 1.0f; // metres; prevents crossing the target and flipping
constexpr float kTargetFrameRadius = 40.0f; // metres; clear the player mech when framing its centre

// Returns degrees. A nonpositive/non-finite drawable aspect uses a square (1:1) fallback;
// non-finite vertical FOV uses 60 degrees, and finite FOV is clamped to the photo limits.
float horizontal_fov_degrees(float vertical_fov_degrees, float aspect);

class Camera {
  public:
    Camera();
    // Starts free, restores default speed and clears the previous session's targets.
    // Non-finite position/angles use zero; FOV uses the helper's finite/clamped policy.
    void begin(const Pose &entry_pose);
    // Invalid positions are omitted, preserving the remaining order. Replacing targets
    // selects the first target and preserves the current pose, including in orbit.
    void set_targets(const std::vector<Target> &targets);
    // Switching preserves eye AND orientation. Orbit keeps the initial angular offset
    // from the target, so a target initially off-centre stays off-centre. Empty targets,
    // an eye closer than the minimum radius, or an unrepresentable float radius refuse
    // orbit rather than jump outward.
    void set_mode(Mode mode);
    void toggle_mode();
    // Centre the selected subject from outside the mech, with an elevated view along this heading.
    void frame_target();
    // Signed steps wrap in both directions. Selection preserves the pose and, while
    // orbiting, derives the new radius/angles from that pose. Empty lists stay free.
    void cycle_target(int direction);
    // R restores only roll and the entry FOV, preserving framing position, look and speed.
    void reset();
    // Held controls use seconds; mouse/wheel/speed displacements act even at zero time.
    // Negative/non-finite time is zero; stalls are capped at 0.25 s. Non-finite inputs
    // are neutral, held axes clamp to [-1,1], and extreme event counts are bounded.
    Pose update(const Input &input, float elapsed_seconds);

    const Pose &pose() const { return pose_; }
    Mode mode() const { return mode_; }
    float movement_speed() const { return movement_speed_; }
    float entry_fov_degrees() const { return entry_fov_degrees_; }
    std::size_t target_index() const { return target_index_; }
    std::size_t target_count() const { return targets_.size(); }
    float orbit_radius() const { return static_cast<float>(orbit_radius_); }

  private:
    bool establish_orbit();
    void publish_pose();
    void place_orbit_eye();
    void fly(float forward, float right, float up, double speed, double yaw_rate, double pitch_rate,
             double elapsed_seconds);

    Pose pose_;
    Mode mode_ = Mode::Free;
    std::vector<Target> targets_;
    std::size_t target_index_ = 0;
    float movement_speed_ = kDefaultSpeed;
    float entry_fov_degrees_ = 60.0f;
    // Doubles retain sub-frame travel and trigonometric integration precision. The
    // public pose remains floats, matching the scene camera and the arena math.
    double eye_[3] = {};
    double yaw_ = 0;
    double pitch_ = 0;
    double roll_ = 0;
    double orbit_yaw_ = 0;
    double orbit_pitch_ = 0;
    double orbit_radius_ = kMinimumOrbitRadius;
    double orbit_yaw_offset_ = 0;
    double orbit_pitch_offset_ = 0;
};

} // namespace mech3::photo
