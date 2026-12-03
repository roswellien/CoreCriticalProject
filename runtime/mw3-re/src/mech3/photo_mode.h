#pragma once
#include <cstdint>
#include <memory>

// Ours (#781): the mission owns the photo session, its held game clock and
// borrowed sound/view state. No frontend attaches or enters it yet. enter()
// acquires a session; exit() restores play; teardown() retires without playback.
// All calls are synchronous on the game thread and write no files.
namespace mech3 {

class CoreState;
class GameEngine;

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
