#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gamez/znetwork/dedicated_rules.h"

namespace mw3server {

// Authoritative lifecycle phase for a dedicated round.
enum class Phase : uint8_t {
  kLobby = 0,
  kLoading = 1,
  kActive = 2,
  kCompleted = 3,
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
  kInvalidSequence,
  kDuplicateSequence,
  kOutOfOrderSequence,
  kSequenceExhausted,
  kTickExhausted,
  kAlreadyDeparted,
  kNotDeparted,
};

// Authoritative outcome of a completed round.
// A draw is represented explicitly rather than as a zero winner ID.
enum class Outcome : uint8_t {
  kNone = 0,
  kWinner = 1,
  kDraw = 2,
};

// Frozen authoritative result captured when a round finishes.
struct RoundResult {
  uint64_t generation = 0;
  uint64_t final_tick = 0;
  Outcome outcome = Outcome::kNone;
  uint32_t winner_pilot_id = 0;
};

// Advances an authoritative tick by one without wrapping on 64-bit overflow.
// Writes current_tick + 1 to next_tick on success, or returns kTickExhausted
// without modifying next_tick when current_tick is already at UINT64_MAX.
Result checked_increment_tick(uint64_t current_tick, uint64_t& next_tick);

// Server-owned dedicated round controller, one plain non-global instance per
// host lifetime. Keeps pilot membership and peer authentication in
// DedicatedSession; this object only stores trusted copied pilot IDs for the
// active round and enforces monotonically increasing round generations.
class Match {
 public:
  static constexpr size_t kFewestPilots = 2;  // to start with; later some may leave
  static constexpr size_t kMostPilots = znet::kDedicatedPlaces;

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

  // Starts loading a new round from lobby for two or more distinct nonzero
  // pilot IDs copied from the trusted server roster. Allocates a new nonzero
  // monotonically increasing generation and refuses exhaustion without mutating
  // state.
  Result begin_loading(const std::vector<uint32_t>& pilot_ids);

  // Records a bound pilot's load acknowledgment for the current generation,
  // also from one that joins a round already in play. Duplicate
  // acknowledgments are rejected and never count twice.
  Result acknowledge_pilot_loaded(uint64_t generation, uint32_t pilot_id);

  // Records the independent server world-ready signal for the current
  // generation. The round becomes active once its world is ready and every pilot
  // that it waits for has loaded.
  Result mark_world_ready(uint64_t generation);

  // The round no longer waits for this pilot, for example because it is gone or
  // its load is stuck. It can still join when it has loaded.
  Result stop_waiting_for(uint64_t generation, uint32_t pilot_id);

  // Aborts a loading round back to lobby on server load failure, retaining the
  // generation high-water mark.
  Result fail_loading(uint64_t generation);

  // Explicitly cancels a loading or active round back to lobby for the current
  // generation, retaining the generation high-water mark. Refused once a round
  // has completed so the frozen result cannot be cleared by a cancel.
  Result cancel_round(uint64_t generation);

  // Validates input admission for the current active round without mutating
  // state. Callers with payloads should validate payloads before calling
  // admit_input so rejected payloads never commit a pilot's sequence.
  Result validate_input(uint64_t generation, uint32_t pilot_id, uint64_t sequence) const;

  // Admits a positive, strictly increasing 64-bit input sequence for a bound
  // pilot during active play. Rejects invalid, stale, duplicate, out-of-order,
  // or exhausted sequences without mutating accepted state.
  Result admit_input(uint64_t generation, uint32_t pilot_id, uint64_t sequence);

  // Advances the server-owned simulation tick by one step during active play
  // for the current generation, checking for 64-bit exhaustion.
  Result advance_tick(uint64_t generation);

  // Finishes an active round once with a participating pilot as the winner and
  // freezes the result until explicit return, last departure, or host reset.
  Result finish_with_winner(uint64_t generation, uint32_t winner_pilot_id);

  // Finishes an active round once as an explicit draw and freezes the result
  // until explicit return, last departure, or host reset.
  Result finish_draw(uint64_t generation);

  // Explicitly returns a completed round to lobby for the current generation,
  // clearing all transient state while retaining generation history.
  Result return_to_lobby(uint64_t generation);

  // Records a pilot departure for the current generation. Unrelated pilots are
  // ignored with kUnknownPilot. A round that is loading or in play goes on,
  // even with nobody left: a lost connection never ends it. The pilot counts as
  // not loaded until it is back, and a start waits for it until the host calls
  // stop_waiting_for(). After completion the frozen result is retained until
  // the last bound pilot departs (or return_to_lobby / reset_host).
  Result record_pilot_departure(uint64_t generation, uint32_t pilot_id);

  // Takes a departed pilot back into its own place of a round that is loading
  // or in play. It has to load again; its input sequence starts over.
  Result record_pilot_return(uint64_t generation, uint32_t pilot_id);

  // A departed pilot will not come back. The round that is loading or in play goes
  // on without it, even if nobody is left.
  Result remove_departed_pilot(uint64_t generation, uint32_t pilot_id);

  // A new pilot joins the round that is loading or in play. It still has to load.
  Result add_pilot(uint64_t generation, uint32_t pilot_id);

  // Unconditional host-level reset (for example on session close/reopen or host
  // teardown). Clears all transient round state while retaining generation
  // history so delayed events from prior rounds can never match future ones.
  void reset_host();

  Phase phase() const { return phase_; }
  uint64_t generation() const { return current_generation_; }
  uint64_t high_water_generation() const { return high_water_generation_; }
  bool world_ready() const { return world_ready_; }
  uint64_t tick() const { return tick_; }
  bool has_result() const { return result_.outcome != Outcome::kNone; }
  const RoundResult& result() const { return result_; }

  size_t bound_pilot_count() const;
  size_t loaded_pilot_count() const;
  size_t departed_pilot_count() const;
  bool is_bound_pilot(uint32_t pilot_id) const;
  bool is_pilot_loaded(uint32_t pilot_id) const;
  bool is_pilot_departed(uint32_t pilot_id) const;
  // Whether a loading round does not become active before this pilot has loaded.
  bool is_pilot_awaited(uint32_t pilot_id) const;
  uint64_t last_input_sequence(uint32_t pilot_id) const;
  std::vector<uint32_t> bound_pilots() const;

 private:
  struct PilotSlot {
    uint32_t id = 0;  // 0: nobody
    bool loaded = false;
    bool departed = false;
    bool is_given_up = false;  // a start no longer waits for it
    uint64_t last_input_sequence = 0;
  };

  bool is_current_generation(uint64_t generation) const;
  bool is_loading_or_active() const;
  PilotSlot* find_pilot_slot(uint32_t pilot_id);
  const PilotSlot* find_pilot_slot(uint32_t pilot_id) const;
  // Whether this is a pilot of the present round that has departed.
  Result check_departed_pilot(uint64_t generation, uint32_t pilot_id) const;
  bool all_pilots_departed() const;
  static bool is_awaited(const PilotSlot& slot);
  void maybe_activate();
  void clear_transient_state();

  Phase phase_ = Phase::kLobby;
  uint64_t current_generation_ = 0;
  uint64_t high_water_generation_ = 0;
  bool world_ready_ = false;
  uint64_t tick_ = 0;
  RoundResult result_{};
  std::array<PilotSlot, kMostPilots> pilots_{};
};

}  // namespace mw3server
