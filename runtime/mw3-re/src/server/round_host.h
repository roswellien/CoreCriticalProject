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
  kAbortedRosterChanged,
  kAbortedSessionLost,
};

// Dedicated server host adapter that owns one persistent Match for the host
// lifetime across session close/open cycles. Binds round start, readiness, and
// abort checks to fresh server-side EnetTransport roster snapshots and a
// 60-second monotonic loading deadline.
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

  // Server-thread post-service membership and deadline check. Call after
  // EnetTransport::service() and before processing readiness or advancing
  // simulation. Takes a fresh roster snapshot and aborts loading or active
  // rounds on session loss, failed enumeration, roster loss/replacement, or
  // loading deadline expiry. Completed results remain frozen per Match rules.
  HostResult sync_membership(sdlfe::EnetTransport& transport, TimePoint now);

  // Records the server world-ready signal for the matching loading generation
  // after verifying a fresh roster snapshot and checking that now is strictly
  // before the 60-second monotonic loading deadline.
  HostResult mark_world_ready(sdlfe::EnetTransport& transport, uint64_t generation,
                              TimePoint now);

  // Records that a pilot finished loading the matching generation, under the
  // same fresh roster and deadline checks. The caller must have taken pilot_id
  // from the pilot's own connection. The round becomes active once both pilots
  // and the server world are ready, in any order.
  HostResult acknowledge_pilot_loaded(sdlfe::EnetTransport& transport, uint64_t generation,
                                      uint32_t pilot_id, TimePoint now);

  // Aborts a loading round back to lobby on server load failure for the
  // matching generation without automatic retry.
  HostResult fail_loading(uint64_t generation);

  // Explicitly cancels a loading or active round back to lobby for the
  // matching generation. Refused once a round has completed so the frozen
  // result is preserved.
  HostResult cancel_round(uint64_t generation);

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
  HostResult check_loading_signal(sdlfe::EnetTransport& transport, uint64_t generation,
                                  TimePoint now);
  HostResult finish_loading_signal(Result match_result);
  bool is_load_deadline_expired(TimePoint now) const;
  void clear_host_round_state();
  static HostResult map_match_result(Result result);

  Match match_;
  const sdlfe::EnetTransport* bound_transport_ = nullptr;
  bool has_load_started_at_ = false;
  TimePoint load_started_at_{};
};

}  // namespace mw3server
