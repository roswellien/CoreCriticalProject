#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

#include "server/match.h"

namespace sdlfe {
class EnetTransport;
}  // namespace sdlfe

namespace mw3server {

// Typed outcomes for dedicated host-side round coordination.
enum class HostResult : uint8_t {
  kOk = 0,
  kNotDedicatedSession,
  kInvalidSlotCount,
  kRosterEnumerationFailed,
  kInvalidRoster,
  kInvalidPhase,
  kStaleGeneration,
  kAlreadyAcknowledged,
  kGenerationExhausted,
  kLoadDeadlineExpired,
  kAbortedSessionLost,
  kPilotAway,
};

// Dedicated server host adapter that owns one persistent Match for the host
// lifetime across session close/open cycles. Binds round start to a fresh
// server-side EnetTransport roster snapshot and gives the server's world 60
// seconds to load. Pilots may come and go: only the session, the world or the
// operator can end a round.
class RoundHost {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;
  static constexpr std::chrono::seconds kLoadTimeout{60};

  RoundHost() = default;
  // Allows tests to start near the 64-bit generation ceiling without exposing
  // any way to lower or recycle the high-water mark on an existing instance.
  explicit RoundHost(uint64_t initial_high_water_generation);

  RoundHost(const RoundHost&) = delete;
  RoundHost& operator=(const RoundHost&) = delete;
  RoundHost(RoundHost&&) = delete;
  RoundHost& operator=(RoundHost&&) = delete;

  // Starts loading a new round only on an explicit operator request when the
  // transport hosts a two-slot dedicated session with exactly two admitted,
  // distinct nonzero pilot IDs. Never retries automatically.
  HostResult request_load(sdlfe::EnetTransport& transport, TimePoint now);

  // Server-thread post-service session and deadline check. Call after
  // EnetTransport::service() and before processing readiness or advancing
  // simulation. Aborts a loading or active round when the session is gone or
  // the server's world has not loaded in time. If only the pilots have not, the
  // round starts without them. Completed results remain frozen per Match rules.
  HostResult sync_session(sdlfe::EnetTransport& transport, TimePoint now);

  // Records the server world-ready signal for the matching loading generation
  // after checking the session and that now is strictly before the 60-second
  // monotonic loading deadline.
  HostResult mark_world_ready(sdlfe::EnetTransport& transport, uint64_t generation,
                              TimePoint now);

  // Records that a pilot finished loading the matching generation, before or
  // after the round became active. The caller must have taken pilot_id from the
  // pilot's own connection. The round becomes active once the server world and
  // the first pilot are ready, in any order.
  HostResult acknowledge_pilot_loaded(sdlfe::EnetTransport& transport, uint64_t generation,
                                      uint32_t pilot_id, TimePoint now);

  // What the transport reports about a round's places (Match has the rules).
  HostResult pilot_departed(uint64_t generation, uint32_t pilot_id);
  HostResult pilot_returned(uint64_t generation, uint32_t pilot_id);
  HostResult pilot_replaced(uint64_t generation, uint32_t departed_id, uint32_t new_id);

  // Aborts a loading round back to lobby on server load failure for the
  // matching generation without automatic retry.
  HostResult fail_loading(uint64_t generation);

  // Explicitly cancels a loading or active round back to lobby for the
  // matching generation. Refused once a round has completed so the frozen
  // result is preserved.
  HostResult cancel_round(uint64_t generation);

  // Ends the active round with its result: the winner, or 0 for a draw. Match keeps
  // the result until return_to_lobby().
  HostResult finish_round(uint64_t generation, uint32_t winner_pilot_id);
  HostResult return_to_lobby(uint64_t generation);

  // Clears all transient round and deadline state while retaining Match
  // generation history. Call before closing/reopening EnetTransport.
  void reset_host();

  const Match& match() const { return match_; }
  bool has_load_deadline() const { return has_load_started_at_; }

 private:
  struct RosterSnapshot {
    HostResult status = HostResult::kOk;
    std::vector<uint32_t> pilot_ids;
  };

  RosterSnapshot take_roster_snapshot(sdlfe::EnetTransport& transport) const;
  HostResult finish_loading_signal(Result match_result);
  void stop_load_deadline();
  bool is_load_deadline_expired(TimePoint now) const;
  void clear_host_round_state();
  static HostResult map_match_result(Result result);

  Match match_;
  const sdlfe::EnetTransport* bound_transport_ = nullptr;
  bool has_load_started_at_ = false;
  TimePoint load_started_at_{};
};

}  // namespace mw3server
