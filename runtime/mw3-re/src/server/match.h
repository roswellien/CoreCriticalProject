#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mw3server {

// Authoritative lifecycle phase for a dedicated round.
// Kept minimal for the initial loading-to-active proof; later steps extend this
// enum with completion and post-round states without changing existing values.
enum class Phase : uint8_t {
  kLobby = 0,
  kLoading = 1,
  kActive = 2,
};

// Typed outcome for round transitions so callers can reject invalid or stale
// events without mutating accepted state.
enum class Result : uint8_t {
  kOk = 0,
  kInvalidPhase,
  kInvalidPilotCount,
  kInvalidPilotId,
  kDuplicatePilotId,
  kGenerationExhausted,
  kStaleGeneration,
  kUnknownPilot,
  kAlreadyAcknowledged,
};

// Server-owned dedicated round controller, one plain non-global instance per
// host lifetime. Keeps pilot membership and peer authentication in
// DedicatedSession; this object only stores trusted copied pilot IDs for the
// active round and enforces monotonically increasing round generations.
class Match {
 public:
  // Fixed two-pilot storage is specific to the first proof.
  static constexpr size_t kRequiredPilotCount = 2;

  Match() = default;
  // Allows tests to start near the 64-bit generation ceiling without exposing
  // any way to lower or recycle the high-water mark on an existing instance.
  explicit Match(uint64_t initial_high_water_generation);

  // Copying or moving a Match would allow resetting or duplicating generation
  // history across a host lifetime, so both are disabled.
  Match(const Match&) = delete;
  Match& operator=(const Match&) = delete;
  Match(Match&&) = delete;
  Match& operator=(Match&&) = delete;

  // Starts loading a new round from lobby for exactly two distinct nonzero
  // pilot IDs copied from the trusted server roster. Allocates a new nonzero
  // monotonically increasing generation and refuses exhaustion without mutating
  // state.
  Result begin_loading(const std::vector<uint32_t>& pilot_ids);

  // Records a bound pilot's load acknowledgment for the current generation.
  // Duplicate acknowledgments are rejected and never count twice.
  Result acknowledge_pilot_loaded(uint64_t generation, uint32_t pilot_id);

  // Records the independent server world-ready signal for the current
  // generation. Activates the round once both bound pilots have also loaded.
  Result mark_world_ready(uint64_t generation);

  // Aborts a loading round back to lobby on server load failure, retaining the
  // generation high-water mark.
  Result fail_loading(uint64_t generation);

  // Explicitly cancels a loading or active round back to lobby for the current
  // generation, retaining the generation high-water mark.
  Result cancel_round(uint64_t generation);

  // Unconditional host-level reset (for example on session close/reopen or host
  // teardown). Clears all transient round state while retaining generation
  // history so delayed events from prior rounds can never match future ones.
  void reset_host();

  Phase phase() const { return phase_; }
  uint64_t generation() const { return current_generation_; }
  uint64_t high_water_generation() const { return high_water_generation_; }
  bool world_ready() const { return world_ready_; }

  size_t bound_pilot_count() const;
  size_t loaded_pilot_count() const;
  bool is_bound_pilot(uint32_t pilot_id) const;
  bool is_pilot_loaded(uint32_t pilot_id) const;
  std::array<uint32_t, kRequiredPilotCount> bound_pilots() const;

 private:
  struct PilotSlot {
    uint32_t id = 0;
    bool loaded = false;
  };

  PilotSlot* find_pilot_slot(uint32_t pilot_id);
  const PilotSlot* find_pilot_slot(uint32_t pilot_id) const;
  bool all_pilots_loaded() const;
  void maybe_activate();
  void clear_transient_state();

  Phase phase_ = Phase::kLobby;
  uint64_t current_generation_ = 0;
  uint64_t high_water_generation_ = 0;
  bool world_ready_ = false;
  std::array<PilotSlot, kRequiredPilotCount> pilots_{};
};

}  // namespace mw3server
