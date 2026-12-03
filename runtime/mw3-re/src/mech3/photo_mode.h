#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mech3/photo_camera.h"

// Ours (#781): the mission owns the photo session, its held game clock and
// borrowed sound/view state. The optional frontend calls enter() to acquire a session;
// exit() restores play; teardown() retires without playback.
// All calls are synchronous on the game thread and write no files.
namespace mech3 {

class CoreState;
class GameEngine;

// Ours (#781): value-only eligibility facts and target snapshots are testable
// without SDL. No target retains a mission handle beyond its entry snapshot.
struct PhotoEligibility {
    bool core_state = false, mission = false, player = false, view = false, camera = false;
    int game_type = -1;
    bool multiplayer = false, network_active = false, session_open = false, excluded_launch = false;
};
bool photo_eligible(const PhotoEligibility &facts);
bool photo_mission_eligible(GameEngine &engine);
struct PhotoTarget {
    photo::Target position;
    std::string name;
};
std::vector<PhotoTarget> photo_targets(GameEngine &engine);
std::vector<PhotoTarget> photo_target_snapshot(GameEngine &engine, uint32_t player,
                                              const std::vector<uint32_t> &objects);

class PhotoMode {
  public:
    enum class State { kInactive, kFrozen, kResumeTransition };

    PhotoMode();
    ~PhotoMode();
    PhotoMode(const PhotoMode &) = delete;
    PhotoMode &operator=(const PhotoMode &) = delete;

    bool enter(GameEngine &engine, CoreState &mission);
    void exit();
    void teardown();
    // True: this timer pass was held, including the zero-delta resume frame.
    // False while inactive, without sampling or changing any game state.
    bool update_clock();

    State state() const { return state_; }
    bool frozen() const { return state_ == State::kFrozen; }
    float entry_alpha() const;
    uint32_t entry_step() const;
    // Ours (#781): displayed entry camera pose and draw-time camera/HUD controls.
    photo::Pose entry_pose() const;
    photo::Pose pose() const;
    void set_pose(const photo::Pose &pose, float aspect);
    bool has_custom_pose() const;
    float draw_aspect() const;
    bool entry_fov_radians(float *horizontal_radians, float *vertical_radians) const;
    bool hud_shown() const;
    void set_hud_shown(bool shown);
    bool toggle_hud_shown();

  private:
    struct Snapshot;
    void hold_clock();
    void restore_view();
    void release_audio(bool resume);
    void detach();

    // The engine unregisters us before its destruction; our destruction does
    // the same when the mission state goes first. Neither pointer owns the other.
    GameEngine *engine_ = nullptr;
    CoreState *mission_ = nullptr;
    std::unique_ptr<Snapshot> snapshot_;
    State state_ = State::kInactive;
    bool resume_sampled_ = false;
};

} // namespace mech3
