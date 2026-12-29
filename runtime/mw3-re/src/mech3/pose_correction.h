#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Ours (#1151): keeps a pilot's own mech where a dedicated server has it. The
// mech moves at once, without waiting for the server, whose answer for a step
// comes only after the message has gone there and back. So each answer is
// compared with where the mech was at that step, not with where it is now.
namespace mech3 {

struct MechPose {
  std::array<float, 3> position = {};  // metres
  float yaw = 0;                       // radians
  // The torso's yaw and pitch against the legs, in radians. The controls only
  // turn it on from where it is, so a difference would stay for good.
  std::array<float, 2> torso = {};
  // What moves the mech on from here. If only the place were corrected, a mech
  // that missed a bump would go on at the wrong speed and be off again at once.
  std::array<float, 2> push = {};  // Mech::push, x and z, in metres a second
  float throttle = 0;              // the present ones, -1 to 1
  float turn = 0;
  // How far the mech is through its two steps, 0 to 1, and in which gait: the
  // strides of two different gaits cannot be compared.
  float stride = 0;
  int gait = 0;
};

class PoseCorrection {
 public:
  // Farther off than this, the mech is moved at once: it would look wrong for
  // too long if it slid there.
  static constexpr float kMaxSmoothDistance = 5.0f;
  static constexpr float kMaxSmoothYaw = 0.5f;  // of the mech, and of its torso
  // The part of the difference that one step removes; half is gone after 7.
  static constexpr float kSmoothPart = 0.1f;

  // What the corrections amounted to, for judging how smooth the game is.
  struct Totals {
    int compared = 0;    // the server's answers
    int noticeable = 0;  // of these, those more than 5 cm off
    int jumps = 0;       // corrections at once
    float largest = 0;   // the largest distance off, in metres
    float moved = 0;     // all corrections together, in metres
  };

  // The steps' numbers start again: a new round, or a restored connection.
  void restart();

  // Where the mech is after a step. Steps are numbered without gaps.
  void remember(uint32_t step, const MechPose& pose);
  // Where the server has it after the same step. It can be ahead of this game,
  // when messages are late; then the comparison waits for that step.
  void compare(uint32_t step, const MechPose& server);

  // How to change the mech before its next step; nothing when it is right. The
  // place, yaw and torso change smoothly, the rest at once: that is not seen.
  MechPose take_change();

  const Totals& totals() const { return totals_; }
  void clear_totals() { totals_ = Totals{}; }

 private:
  struct Entry {
    uint32_t step = 0;
    MechPose pose;
  };
  static constexpr size_t kRememberedSteps = 128;  // 4 seconds
  static constexpr size_t kMaxWaiting = 32;

  const Entry* find(uint32_t step) const;
  void compare_with(const Entry& own, const MechPose& server);

  std::array<Entry, kRememberedSteps> history_ = {};  // at step % size
  std::vector<Entry> waiting_;                        // the server's, ahead of this game
  uint32_t newest_ = 0;
  uint32_t last_compared_ = 0;
  MechPose difference_;  // still to be removed
  Totals totals_;
};

// The shorter way round, within half a turn.
float shortest_turn(float radians);
// The same for strides, of which a whole one is 1.
float shortest_stride(float strides);

}  // namespace mech3
