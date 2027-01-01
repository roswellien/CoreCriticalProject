#pragma once

#include <chrono>
#include <cstdint>
#include <map>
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

// For how long a round waits for pilots that are still loading.
struct LoadPatience {
  std::chrono::seconds stall{30};  // without any message about a pilot's load
  // In total. Only there so that nobody can hold up a round for ever by reporting
  // progress that is not true.
  std::chrono::seconds limit{300};
};

// Dedicated server host adapter that owns one persistent Match for the host
// lifetime across session close/open cycles. Binds round start to a fresh
// server-side EnetTransport roster snapshot and gives the server's world 60
// seconds to load. The round starts for everybody at once, when all pilots have
// loaded; it does not wait for one that is away or whose load is stuck. Pilots
// may come and go: only the session, the world or the operator can end a round.
class RoundHost {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;
  // A pilot whose game reconnects is away for a moment. The start waits for that.
  static constexpr std::chrono::seconds kReturnGrace{2};
  static constexpr std::chrono::seconds kLoadTimeout{60};

  RoundHost() = default;
  explicit RoundHost(const LoadPatience& patience) : patience_(patience) {}
  // Allows tests to start near the 64-bit generation ceiling without exposing
  // any way to lower or recycle the high-water mark on an existing instance.
  explicit RoundHost(uint64_t initial_high_water_generation);

  RoundHost(const RoundHost&) = delete;
  RoundHost& operator=(const RoundHost&) = delete;
  RoundHost(RoundHost&&) = delete;
  RoundHost& operator=(RoundHost&&) = delete;

  // Starts loading a new round only on an explicit operator request when the
  // transport hosts a dedicated session with at least two admitted, distinct
  // nonzero pilot IDs. Never retries automatically.
  // The round begins without the pilots named as left out, who do not count either.
  HostResult request_load(sdlfe::EnetTransport& transport, TimePoint now,
                          const std::vector<uint32_t>& left_out = {});

  // Server-thread post-service session and deadline check. Call after
  // EnetTransport::service() and before processing readiness or advancing
  // simulation. Aborts a loading or active round when the session is gone or
  // the server's world has not loaded in time. Gives up on pilots whose load is
  // stuck, and starts the round if there is nobody else to wait for. Completed
  // results remain frozen per Match rules.
  HostResult sync_session(sdlfe::EnetTransport& transport, TimePoint now);

  // Records the server world-ready signal for the matching loading generation
  // after checking the session and that now is strictly before the 60-second
  // monotonic loading deadline.
  HostResult mark_world_ready(sdlfe::EnetTransport& transport, uint64_t generation,
                              TimePoint now);

  // Records that a pilot finished loading the matching generation, before or
  // after the round became active. The caller must have taken pilot_id from the
  // pilot's own connection. The round becomes active once the server world and
  // all pilots are ready, in any order.
  HostResult acknowledge_pilot_loaded(sdlfe::EnetTransport& transport, uint64_t generation,
                                      uint32_t pilot_id, TimePoint now);

  // A pilot's load gets on. The caller must have taken pilot_id from the pilot's
  // own connection, and what is not about the present load must not count.
  void note_load_progress(uint64_t generation, uint32_t pilot_id, TimePoint now);
  // The pilot said that it cannot load the round: do not wait for it.
  HostResult pilot_failed_to_load(uint64_t generation, uint32_t pilot_id);
  // The next pilot whose load was taken as stuck, 0 when none.
  uint32_t take_stuck_pilot();

  // What the transport reports about a round's places (Match has the rules).
  HostResult pilot_departed(uint64_t generation, uint32_t pilot_id, TimePoint now);
  HostResult pilot_returned(uint64_t generation, uint32_t pilot_id, TimePoint now);
  HostResult pilot_left(uint64_t generation, uint32_t pilot_id);  // after its departure
  HostResult pilot_joined(uint64_t generation, uint32_t pilot_id, TimePoint now);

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
  void give_up_absent_pilots(TimePoint now);
  void clear_host_round_state();
  static HostResult map_match_result(Result result);

  Match match_;
  LoadPatience patience_;
  // By pilot: the start of its load, the latest news of it, or its departure.
  std::map<uint32_t, TimePoint> load_news_at_;
  std::vector<uint32_t> stuck_pilots_;  // not taken yet
  const sdlfe::EnetTransport* bound_transport_ = nullptr;
  bool has_load_started_at_ = false;
  TimePoint load_started_at_{};
};

}  // namespace mw3server
