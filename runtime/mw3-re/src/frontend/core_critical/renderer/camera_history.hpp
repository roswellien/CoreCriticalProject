#pragma once
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace mw34::temporal {
inline bool enabled(bool configured = false) { return configured; }
enum class Reset {
  first,
  none,
  missing,
  changed,
  ambiguous,
  external_write,
  transition,
  non_flip,
  wrong_target,
  invalid,
  capacity,
  sequence
};
inline const char *name(Reset reason) {
  switch (reason) {
  case Reset::first:
    return "first";
  case Reset::none:
    return "none";
  case Reset::missing:
    return "missing";
  case Reset::changed:
    return "changed";
  case Reset::ambiguous:
    return "ambiguous";
  case Reset::external_write:
    return "guest-write";
  case Reset::transition:
    return "transition";
  case Reset::non_flip:
    return "non-flip";
  case Reset::wrong_target:
    return "wrong-target";
  case Reset::invalid:
    return "invalid";
  case Reset::capacity:
    return "capacity";
  case Reset::sequence:
    return "sequence";
  }
  throw std::runtime_error("Unknown camera history reset");
}
struct View {
  std::uintptr_t context{}, node{}, data{};
  std::uint32_t role{};
  auto operator<=>(const View &) const = default;
};
// Values only: no retained guest-memory reads or callbacks. Projection is in
// guest screen coordinates after host aspect/zoom adaptation, before jitter.
struct Snapshot {
  View view;
  std::uint64_t frame{}, load_epoch{}, reset_epoch{}, camera_epoch{};
  std::uintptr_t target{}, attachment{}, viewport{}, controller{};
  std::uint32_t mode{};
  std::array<std::uint32_t, 12> camera{}, inverse{};
  std::array<float, 6> projection{};
  float far_clip{};
  std::array<unsigned, 4> viewport_rect{};
  std::array<unsigned, 4> canvas_rect{};
  std::array<unsigned, 6> sizes{}; // guest, output, configured internal world
  // Applied render-only Halton jitter in internal pixel units for this frame
  // (0, 0 when jitter is off). Excluded from compatible() because jitter
  // advances each frame while continuous camera history stays valid.
  std::array<float, 2> jitter{};
  std::uint32_t jitter_phase{};
  std::uint32_t jitter_phase_count{};
  bool operator==(const Snapshot &) const = default;
  bool finite(bool require_sizes = false) const {
    if (!view.context || !view.node || !view.data || !target || !attachment ||
        !viewport)
      return false;
    for (auto word : camera)
      if (!std::isfinite(std::bit_cast<float>(word)))
        return false;
    for (auto word : inverse)
      if (!std::isfinite(std::bit_cast<float>(word)))
        return false;
    // A missing matrix full of zeroes is finite but cannot describe a camera.
    for (const auto* matrix : {&camera, &inverse}) {
      const auto value = [&](unsigned i) { return std::bit_cast<float>((*matrix)[i]); };
      const double determinant =
          double(value(0)) * (double(value(4)) * value(8) - double(value(5)) * value(7)) -
          double(value(1)) * (double(value(3)) * value(8) - double(value(5)) * value(6)) +
          double(value(2)) * (double(value(3)) * value(7) - double(value(4)) * value(6));
      if (!std::isfinite(determinant) || std::abs(determinant) < 1e-8)
        return false;
    }
    for (float value : projection)
      if (!std::isfinite(value))
        return false;
    if (!std::isfinite(far_clip) || far_clip <= projection[0])
      return false;
    if (require_sizes)
      for (unsigned size : sizes)
        if (!size)
          return false;
    return projection[0] > 0 && projection[1] != 0 && projection[2] != 0 &&
           projection[5] > projection[0] && viewport_rect[2] && viewport_rect[3];
  }
  bool compatible(const Snapshot &previous) const {
    // Camera pose is deliberately absent: continuous movement needs the
    // prior pose. Identity, reset provenance and effective projection agree.
    return view == previous.view && load_epoch == previous.load_epoch &&
           reset_epoch == previous.reset_epoch &&
           camera_epoch == previous.camera_epoch && target == previous.target &&
           attachment == previous.attachment && viewport == previous.viewport &&
           controller == previous.controller && mode == previous.mode &&
           projection == previous.projection &&
           viewport_rect == previous.viewport_rect &&
           canvas_rect == previous.canvas_rect &&
           far_clip == previous.far_clip && sizes == previous.sizes &&
           jitter_phase_count == previous.jitter_phase_count;
  }
  bool cut_from(const Snapshot& previous) const {
    // The fixed-step producer also supplies a cut epoch. This conservative
    // fallback covers unblended/replay cameras without interpolation records,
    // using the same 50 m / quarter-turn limits as native camera blending.
    double distance_squared = 0, rotation_trace = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
      const double delta = double(std::bit_cast<float>(camera[9 + axis])) -
                           std::bit_cast<float>(previous.camera[9 + axis]);
      distance_squared += delta * delta;
    }
    for (unsigned element = 0; element < 9; ++element)
      rotation_trace += double(std::bit_cast<float>(camera[element])) *
                        std::bit_cast<float>(previous.camera[element]);
    return distance_squared > 2500 || rotation_trace <= 1;
  }
};
struct Pair {
  std::shared_ptr<const Snapshot> current, previous;
  Reset reset{Reset::first};
  bool valid() const { return current && previous && reset == Reset::none; }
};
#ifndef MW3_PACKAGE_BUILD
namespace detail {
inline std::size_t &pair_alloc_fail_countdown() noexcept {
  thread_local std::size_t countdown = 0;
  return countdown;
}
struct ScopedPairAllocFail {
  std::size_t previous{};
  explicit ScopedPairAllocFail(std::size_t fail_on_allocation) noexcept
      : previous(pair_alloc_fail_countdown()) {
    pair_alloc_fail_countdown() = fail_on_allocation;
  }
  ~ScopedPairAllocFail() { pair_alloc_fail_countdown() = previous; }
  ScopedPairAllocFail(const ScopedPairAllocFail &) = delete;
  ScopedPairAllocFail &operator=(const ScopedPairAllocFail &) = delete;
};
} // namespace detail
#endif
template <class T> struct PairAllocator {
  using value_type = T;
  using is_always_equal = std::true_type;
  PairAllocator() noexcept = default;
  template <class U> PairAllocator(const PairAllocator<U> &) noexcept {}
  T *allocate(std::size_t count) {
#ifndef MW3_PACKAGE_BUILD
    auto &countdown = detail::pair_alloc_fail_countdown();
    if (countdown > 0 && --countdown == 0)
      throw std::bad_alloc();
#endif
    return std::allocator<T>{}.allocate(count);
  }
  void deallocate(T *pointer, std::size_t count) noexcept {
    std::allocator<T>{}.deallocate(pointer, count);
  }
  template <class U>
  bool operator==(const PairAllocator<U> &) const noexcept {
    return true;
  }
  template <class U>
  bool operator!=(const PairAllocator<U> &) const noexcept {
    return false;
  }
};
class History {
  using PairMap =
      std::map<View, Pair, std::less<View>, PairAllocator<std::pair<const View, Pair>>>;
  std::map<View, std::shared_ptr<const Snapshot>> pending_, completed_;
  PairMap pairs_;
  std::uint64_t last_frame_{};
  Reset pending_reset_{Reset::none}, next_reset_{Reset::first},
      last_reset_{Reset::first};
  const char *disagreement_{"none"};

public:
  History() = default;
  explicit History(std::uint64_t completed_frame) : last_frame_(completed_frame) {}
  static constexpr unsigned capacity = 8;
  const auto &pairs() const { return pairs_; }
  std::uint64_t completed_frame() const { return last_frame_; }
  bool pending() const { return !pending_.empty(); }
  Reset last_reset() const { return last_reset_; }
  const char *disagreement() const { return disagreement_; }
  void discard() {
    // An aborted draw ends its poison scope without consuming a drawn frame.
    *this = History{last_frame_};
    invalidate(Reset::transition);
  }
  void invalidate(Reset reason) {
    completed_.clear();
    pairs_.clear();
    pending_.clear();
    // A lifecycle fence rejects the old pair, while the new camera seeds recovery.
    // It must never forgive corruption already observed in the same draw.
    if (reason == Reset::transition) {
      if (pending_reset_ == Reset::none) {
        next_reset_ = reason;
        last_reset_ = reason;
      }
      return;
    }
    // Keep a bad draw poisoned even if a later submission has valid data.
    pending_reset_ = reason;
    next_reset_ = reason;
  }
  // Keep the current snapshots for diagnostic dumps, but do not let a frame
  // without captured world depth seed the next frame's reprojection history.
  void reject_completed_frame(Reset reason) noexcept {
    completed_.clear();
    for (auto &[view, pair] : pairs_) {
      pair.previous.reset();
      pair.reset = reason;
    }
    next_reset_ = reason;
    last_reset_ = reason;
  }
  void observe(std::shared_ptr<const Snapshot> snapshot) {
    if (pending_reset_ != Reset::none)
      return;
    if (pending_.empty())
      disagreement_ = "none";
    if (!snapshot || !snapshot->finite(true)) {
      invalidate(Reset::invalid);
      return;
    }
    if (snapshot->frame != last_frame_ + 1) {
      invalidate(Reset::sequence);
      return;
    }
    const auto existing = pending_.find(snapshot->view);
    if (existing != pending_.end()) {
      if (*existing->second != *snapshot) {
        const auto &before = *existing->second;
        disagreement_ =
            before.camera != snapshot->camera               ? "pose"
            : before.inverse != snapshot->inverse           ? "inverse"
            : before.projection != snapshot->projection     ? "projection"
            : before.camera_epoch != snapshot->camera_epoch ? "camera-epoch"
            : before.reset_epoch != snapshot->reset_epoch   ? "reset-epoch"
            : before.sizes != snapshot->sizes               ? "sizes"
                                                            : "identity";
        invalidate(Reset::ambiguous);
      }
      return;
    }
    if (pending_.size() == capacity) {
      invalidate(Reset::capacity);
      return;
    }
    pending_.emplace(snapshot->view, std::move(snapshot));
  }
  void complete(std::uint64_t frame, std::uintptr_t flipped_target) {
    // Reject a duplicate without replacing an already completed pair.
    if (frame <= last_frame_)
      throw std::runtime_error(
          "Camera history completion is duplicate or out of order");
    const bool sequence_gap = frame != last_frame_ + 1;
    const bool non_flip = !flipped_target;
    bool wrong_target = false;
    if (!sequence_gap && !non_flip) {
      for (const auto &[view, snapshot] : pending_)
        wrong_target |= snapshot->target != flipped_target;
    }
    if (sequence_gap || non_flip || wrong_target ||
        pending_reset_ != Reset::none || pending_.empty()) {
      if (sequence_gap)
        invalidate(Reset::sequence);
      if (non_flip)
        invalidate(Reset::non_flip);
      if (wrong_target)
        invalidate(Reset::wrong_target);
      last_frame_ = frame;
      pairs_.clear();
      completed_.clear();
      next_reset_ =
          pending_reset_ == Reset::none ? Reset::missing : pending_reset_;
      last_reset_ = next_reset_;
      pending_.clear();
      pending_reset_ = Reset::none;
      return;
    }
    // Stage all throwing pair-map insertions before mutating existing state.
    PairMap next_pairs;
    Reset next_last_reset = Reset::none;
    for (const auto &[view, snapshot] : pending_) {
      Pair pair{snapshot, {}, next_reset_};
      const auto previous = completed_.find(view);
      if (previous != completed_.end()) {
        if (previous->second->frame + 1 == frame &&
            snapshot->compatible(*previous->second) &&
            !snapshot->cut_from(*previous->second)) {
          pair.previous = previous->second;
          pair.reset = Reset::none;
        } else {
          pair.reset = Reset::changed;
        }
      } else if (!completed_.empty()) {
        pair.reset = Reset::missing;
      }
      if (next_last_reset == Reset::none && !pair.valid())
        next_last_reset = pair.reset;
      next_pairs.emplace(view, std::move(pair));
    }
    last_frame_ = frame;
    pairs_.swap(next_pairs);
    completed_.swap(pending_);
    pending_.clear();
    next_reset_ = Reset::first;
    last_reset_ = next_last_reset;
    pending_reset_ = Reset::none;
  }
};
} // namespace mw34::temporal
