#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "check.h"
#include "frontend/sdl/net_enet.h"
#include "gamez/znetwork/znet_session.h"
#include "server/match.h"
#include "server/round_host.h"

namespace {

using mw3server::HostResult;
using mw3server::Match;
using mw3server::Phase;
using mw3server::RoundHost;
using sdlfe::EnetTransport;
using sdlfe::NetOptions;

NetOptions loopback_options() {
  NetOptions options;
  options.bind = "127.0.0.1";
  options.port = 0;
  options.discovery_port = -1;
  return options;
}

std::string loopback_address(const EnetTransport& transport) {
  return "127.0.0.1:" + std::to_string(transport.port());
}

struct LoopbackNode {
  std::unique_ptr<EnetTransport> transport;
  std::vector<znet::Packet> packets;

  explicit LoopbackNode(NetOptions options = loopback_options())
      : transport(std::make_unique<EnetTransport>(options)) {}

  void drain() {
    znet::Packet packet;
    while (transport->receive(&packet)) {
      packets.push_back(std::move(packet));
    }
  }
};

NetOptions dedicated_client_options(LoopbackNode* server) {
  NetOptions options = loopback_options();
  options.dedicated_client = true;
  options.while_waiting = [server] {
    server->transport->service(1);
    server->drain();
  };
  return options;
}

bool pump_until(std::vector<LoopbackNode*> nodes, const std::function<bool()>& done) {
  for (int i = 0; i < 300; ++i) {
    for (LoopbackNode* node : nodes) {
      node->transport->service(1);
      node->drain();
    }
    if (done()) {
      return true;
    }
  }
  return false;
}

znet::SessionDesc dedicated_desc(uint32_t max_players, const std::string& name = "Round Host") {
  znet::SessionDesc desc;
  desc.name = name;
  desc.max_players = max_players;
  desc.user[0] = 1;
  desc.user[3] = 1;
  return desc;
}

size_t roster_count(EnetTransport& transport) {
  std::vector<znet::Transport::Member> roster;
  if (!transport.players(&roster)) {
    return 0;
  }
  return roster.size();
}

}  // namespace

TEST(round_host_requires_dedicated_two_slot_explicit_request_with_pending_and_full_peers) {
  static_assert(!std::is_copy_constructible_v<RoundHost>,
                "RoundHost must not be copy-constructible");
  static_assert(!std::is_copy_assignable_v<RoundHost>, "RoundHost must not be copy-assignable");
  static_assert(!std::is_move_constructible_v<RoundHost>,
                "RoundHost must not be move-constructible");
  static_assert(!std::is_move_assignable_v<RoundHost>, "RoundHost must not be move-assignable");

  RoundHost host;
  const RoundHost::TimePoint t0 = RoundHost::Clock::now();

  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 0);
  EXPECT(!host.has_load_deadline());

  // Closed transport is rejected.
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kNotDedicatedSession);
  EXPECT(host.match().high_water_generation() == 0);

  // Legacy peer-hosted session is rejected even with two players.
  EXPECT(server.transport->host(dedicated_desc(2, "Legacy")));
  EXPECT(server.transport->create_player("HostPilot", "HostPilot") != 0);
  NetOptions legacy_client_opts = loopback_options();
  legacy_client_opts.while_waiting = [&] {
    server.transport->service(1);
    server.drain();
  };
  LoopbackNode legacy_client(legacy_client_opts);
  EXPECT(legacy_client.transport->join(loopback_address(*server.transport)));
  EXPECT(legacy_client.transport->create_player("GuestPilot", "GuestPilot") != 0);
  EXPECT(pump_until({&server, &legacy_client},
                    [&] { return roster_count(*server.transport) == 2; }));
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kNotDedicatedSession);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 0);
  legacy_client.transport->close();
  server.transport->close();

  // More places than a round has.
  EXPECT(server.transport->host_dedicated(dedicated_desc(znet::kDedicatedPlaces + 1, "Crowd")));
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kInvalidSlotCount);
  server.transport->close();

  // One pilot is not enough, however many places there are.
  EXPECT(server.transport->host_dedicated(dedicated_desc(4, "Four Slot")));
  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  EXPECT(alpha.transport->create_player("Alpha", "Alpha") != 0);
  EXPECT(pump_until({&server, &alpha}, [&] { return roster_count(*server.transport) == 1; }));
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kInvalidRoster);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 0);
  alpha.transport->close();
  server.transport->close();

  // Two-slot dedicated session: empty, one admitted + one pending peer, then two admitted + full
  // peer rejection, then explicit load request.
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Two Slot")));
  EXPECT(host.sync_session(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kInvalidRoster);

  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  const uint32_t alpha_id = alpha.transport->create_player("Alpha", "Alpha");
  EXPECT(alpha_id != 0);

  // Beta joins (welcomed pending peer) but has not registered a pilot yet.
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 1; }));
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kInvalidRoster);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 0);

  const uint32_t beta_id = beta.transport->create_player("Beta", "Beta");
  EXPECT(beta_id != 0 && beta_id != alpha_id);
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  // Third peer is refused as full and does not disturb the two-pilot lobby.
  LoopbackNode extra(dedicated_client_options(&server));
  EXPECT(!extra.transport->join(loopback_address(*server.transport)));
  EXPECT(extra.transport->last_refusal() == znet::RefusalReason::kFull);

  // The post-service check never auto-starts loading without an explicit operator request.
  EXPECT(host.sync_session(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 0);

  // Explicit operator request starts loading generation 1 bound to the two admitted IDs.
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLoading);
  EXPECT(host.match().generation() == 1);
  EXPECT(host.match().high_water_generation() == 1);
  EXPECT(host.has_load_deadline());
  EXPECT(host.match().is_bound_pilot(alpha_id));
  EXPECT(host.match().is_bound_pilot(beta_id));

  // Repeated request_load while loading is refused without changing state.
  EXPECT(host.request_load(*server.transport, t0 + std::chrono::seconds(1)) ==
         HostResult::kInvalidPhase);
  EXPECT(host.match().generation() == 1);
  EXPECT(host.match().high_water_generation() == 1);

  host.reset_host();
  alpha.transport->close();
  beta.transport->close();
  server.transport->close();
}

TEST(round_host_world_ready_stale_completions_failure_and_cancel) {
  mw3server::LoadPatience patience;
  patience.stall = std::chrono::seconds(60);  // this test is about the world alone
  RoundHost host(patience);
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Ready And Stale")));

  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  EXPECT(alpha.transport->create_player("Alpha", "Alpha") != 0);
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  EXPECT(beta.transport->create_player("Beta", "Beta") != 0);
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  const RoundHost::TimePoint t0 = RoundHost::Clock::now();
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.match().generation() == 1);

  // Wrong and zero generations are rejected without mutating the active load.
  EXPECT(host.mark_world_ready(*server.transport, 0, t0 + std::chrono::seconds(1)) ==
         HostResult::kStaleGeneration);
  EXPECT(host.mark_world_ready(*server.transport, 2, t0 + std::chrono::seconds(1)) ==
         HostResult::kStaleGeneration);
  EXPECT(!host.match().world_ready());

  // Matching generation strictly before the 60-second deadline is accepted. The
  // pilots have not loaded, so the round waits.
  EXPECT(host.mark_world_ready(*server.transport, 1, t0 + std::chrono::seconds(59)) ==
         HostResult::kOk);
  EXPECT(host.match().world_ready());
  EXPECT(host.match().phase() == Phase::kLoading);

  // Duplicate world-ready for the same generation is rejected.
  EXPECT(host.mark_world_ready(*server.transport, 1, t0 + std::chrono::seconds(59)) ==
         HostResult::kAlreadyAcknowledged);

  // Cancel returns to lobby and retains generation history.
  EXPECT(host.cancel_round(2) == HostResult::kStaleGeneration);
  EXPECT(host.cancel_round(1) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 1);
  EXPECT(!host.has_load_deadline());

  // Delayed world-ready after cancel is rejected.
  EXPECT(host.mark_world_ready(*server.transport, 1, t0 + std::chrono::seconds(59)) ==
         HostResult::kInvalidPhase);

  // Start generation 2, verify stale generation 1 signals cannot touch it, then fail loading.
  const RoundHost::TimePoint t2 = t0 + std::chrono::seconds(65);
  EXPECT(host.request_load(*server.transport, t2) == HostResult::kOk);
  EXPECT(host.match().generation() == 2);
  EXPECT(host.mark_world_ready(*server.transport, 1, t2 + std::chrono::seconds(1)) ==
         HostResult::kStaleGeneration);
  EXPECT(host.fail_loading(1) == HostResult::kStaleGeneration);
  EXPECT(host.cancel_round(1) == HostResult::kStaleGeneration);
  EXPECT(host.match().phase() == Phase::kLoading);
  EXPECT(!host.match().world_ready());

  // Server load failure aborts back to lobby with no automatic retry.
  EXPECT(host.fail_loading(2) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 2);
  EXPECT(!host.has_load_deadline());

  EXPECT(host.sync_session(*server.transport, t2 + std::chrono::seconds(2)) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 2);

  host.reset_host();
  alpha.transport->close();
  beta.transport->close();
  server.transport->close();
}

TEST(round_host_loading_deadline_expires_with_supplied_time_and_no_retry) {
  RoundHost host;
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Deadline")));

  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  EXPECT(alpha.transport->create_player("Alpha", "Alpha") != 0);
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  EXPECT(beta.transport->create_player("Beta", "Beta") != 0);
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  const RoundHost::TimePoint t0 = RoundHost::Clock::now();

  // Expiry detected during post-service session check at exactly 60 seconds.
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.sync_session(*server.transport, t0 + std::chrono::seconds(59)) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLoading);

  EXPECT(host.sync_session(*server.transport, t0 + std::chrono::seconds(60)) ==
         HostResult::kLoadDeadlineExpired);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 1);
  EXPECT(!host.has_load_deadline());

  // No automatic retry on subsequent ticks.
  EXPECT(host.sync_session(*server.transport, t0 + std::chrono::seconds(61)) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);

  // Expiry detected when mark_world_ready arrives at or after the 60-second deadline.
  const RoundHost::TimePoint t2 = t0 + std::chrono::seconds(70);
  EXPECT(host.request_load(*server.transport, t2) == HostResult::kOk);
  EXPECT(host.match().generation() == 2);
  EXPECT(host.mark_world_ready(*server.transport, 2, t2 + std::chrono::seconds(60)) ==
         HostResult::kLoadDeadlineExpired);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(!host.match().world_ready());
  EXPECT(host.match().high_water_generation() == 2);
  EXPECT(!host.has_load_deadline());

  host.reset_host();
  alpha.transport->close();
  beta.transport->close();
  server.transport->close();
}

TEST(round_host_goes_on_whoever_is_connected) {
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(4, "Departures")));
  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  const uint32_t alpha_id = alpha.transport->create_player("Alpha", "Alpha");
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  const uint32_t beta_id = beta.transport->create_player("Beta", "Beta");
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  RoundHost host;
  const RoundHost::TimePoint start = RoundHost::Clock::now();
  const RoundHost::TimePoint soon = start + std::chrono::seconds(1);
  EXPECT(host.request_load(*server.transport, start) == HostResult::kOk);
  const uint64_t round = host.match().generation();

  // Both connections go while everything is still loading.
  alpha.transport->close();
  beta.transport->close();
  EXPECT(pump_until({&server}, [&] { return roster_count(*server.transport) == 0; }));
  EXPECT(host.sync_session(*server.transport, soon) == HostResult::kOk);
  EXPECT(host.pilot_departed(round, alpha_id, soon) == HostResult::kOk);
  EXPECT(host.pilot_departed(round, alpha_id, soon) == HostResult::kPilotAway);
  EXPECT(host.pilot_departed(round, beta_id, soon) == HostResult::kOk);
  EXPECT(host.mark_world_ready(*server.transport, round, soon) == HostResult::kOk);
  const auto just_before = soon + RoundHost::kReturnGrace - std::chrono::milliseconds(1);
  EXPECT(host.sync_session(*server.transport, just_before) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLoading && host.has_load_deadline());

  // They do not come back at once. The round starts, and waits for its pilots.
  EXPECT(host.sync_session(*server.transport, soon + RoundHost::kReturnGrace) == HostResult::kOk);
  EXPECT(host.take_stuck_pilot() == 0);
  EXPECT(host.match().phase() == Phase::kActive && !host.has_load_deadline());
  EXPECT(host.match().generation() == round);

  // Much later one pilot is back and another one takes the second place.
  const RoundHost::TimePoint later = start + std::chrono::hours(1);
  const uint32_t new_id = beta_id + 1;
  const auto acknowledge = [&](uint32_t pilot_id) {
    return host.acknowledge_pilot_loaded(*server.transport, round, pilot_id, later);
  };
  EXPECT(acknowledge(alpha_id) == HostResult::kPilotAway);
  EXPECT(host.pilot_returned(round, alpha_id, later) == HostResult::kOk);
  EXPECT(acknowledge(alpha_id) == HostResult::kOk);
  EXPECT(host.pilot_left(round, beta_id) == HostResult::kOk);
  EXPECT(host.pilot_joined(round, new_id, later) == HostResult::kOk);
  EXPECT(acknowledge(beta_id) == HostResult::kInvalidRoster);
  EXPECT(acknowledge(new_id) == HostResult::kOk);
  EXPECT(host.match().loaded_pilot_count() == 2);
  EXPECT(host.cancel_round(round) == HostResult::kOk);
}

TEST(round_host_persists_across_close_reopen_reused_ids_and_empty_lobby) {
  RoundHost host;
  LoopbackNode server;
  EXPECT(server.transport->ok());

  const RoundHost::TimePoint t0 = RoundHost::Clock::now();

  // Session 1: admit IDs 1 and 2, start loading generation 1, then reset before close.
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Session One")));
  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  const uint32_t session1_a = alpha.transport->create_player("Alpha", "Alpha");
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  const uint32_t session1_b = beta.transport->create_player("Beta", "Beta");
  EXPECT(session1_a == 1 && session1_b == 2);
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  EXPECT(host.request_load(*server.transport, t0) == HostResult::kOk);
  EXPECT(host.match().generation() == 1);

  host.reset_host();
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 1);
  EXPECT(!host.has_load_deadline());

  alpha.transport->close();
  beta.transport->close();
  server.transport->close();

  // Session 2 on the same RoundHost: empty lobby persists and retains generation history.
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Session Two")));
  EXPECT(host.sync_session(*server.transport, t0 + std::chrono::seconds(5)) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 1);
  EXPECT(host.request_load(*server.transport, t0 + std::chrono::seconds(5)) ==
         HostResult::kInvalidRoster);

  // Reopen resets DedicatedSession::next_id_ to 1, so new pilots reuse IDs 1 and 2.
  LoopbackNode charlie(dedicated_client_options(&server));
  LoopbackNode delta(dedicated_client_options(&server));
  EXPECT(charlie.transport->join(loopback_address(*server.transport)));
  const uint32_t session2_c = charlie.transport->create_player("Charlie", "Charlie");
  EXPECT(delta.transport->join(loopback_address(*server.transport)));
  const uint32_t session2_d = delta.transport->create_player("Delta", "Delta");
  EXPECT(session2_c == 1 && session2_d == 2);
  EXPECT(pump_until({&server, &charlie, &delta},
                    [&] { return roster_count(*server.transport) == 2; }));

  const RoundHost::TimePoint t2 = t0 + std::chrono::seconds(10);
  EXPECT(host.request_load(*server.transport, t2) == HostResult::kOk);
  EXPECT(host.match().generation() == 2);
  EXPECT(host.match().high_water_generation() == 2);

  // Stale generation 1 world-ready must be rejected even though pilot IDs 1 and 2 were reused.
  EXPECT(host.mark_world_ready(*server.transport, 1, t2 + std::chrono::seconds(1)) ==
         HostResult::kStaleGeneration);
  EXPECT(!host.match().world_ready());
  EXPECT(host.mark_world_ready(*server.transport, 2, t2 + std::chrono::seconds(1)) ==
         HostResult::kOk);
  EXPECT(host.match().world_ready());

  // Unannounced transport close is caught by post-service session check and aborts cleanly.
  server.transport->close();
  EXPECT(host.sync_session(*server.transport, t2 + std::chrono::seconds(2)) ==
         HostResult::kAbortedSessionLost);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == 2);
  EXPECT(!host.has_load_deadline());

  // Reopen again empty and verify persistence with zero clients.
  charlie.transport->close();
  delta.transport->close();
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Session Three")));
  EXPECT(host.sync_session(*server.transport, t2 + std::chrono::seconds(3)) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().high_water_generation() == 2);
  server.transport->close();
}

TEST(round_host_generation_exhaustion_refuses_new_load_without_mutating_state) {
  const uint64_t max_generation = std::numeric_limits<uint64_t>::max();
  RoundHost host(max_generation);
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Exhausted")));

  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  EXPECT(alpha.transport->create_player("Alpha", "Alpha") != 0);
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  EXPECT(beta.transport->create_player("Beta", "Beta") != 0);
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  const RoundHost::TimePoint t0 = RoundHost::Clock::now();
  EXPECT(host.request_load(*server.transport, t0) == HostResult::kGenerationExhausted);
  EXPECT(host.match().phase() == Phase::kLobby);
  EXPECT(host.match().generation() == 0);
  EXPECT(host.match().high_water_generation() == max_generation);
  EXPECT(!host.has_load_deadline());

  alpha.transport->close();
  beta.transport->close();
  server.transport->close();
}

TEST(round_host_activates_only_when_the_world_and_all_pilots_are_ready) {
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Activation")));
  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  const uint32_t alpha_id = alpha.transport->create_player("Alpha", "Alpha");
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  const uint32_t beta_id = beta.transport->create_player("Beta", "Beta");
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  RoundHost host;
  RoundHost::TimePoint start = RoundHost::Clock::now();
  const auto just_in_time = [&] { return start + std::chrono::seconds(29); };
  const auto acknowledge = [&](uint64_t generation, uint32_t pilot_id) {
    return host.acknowledge_pilot_loaded(*server.transport, generation, pilot_id, just_in_time());
  };
  const auto world_ready = [&](uint64_t generation) {
    return host.mark_world_ready(*server.transport, generation, just_in_time());
  };
  EXPECT(acknowledge(1, alpha_id) == HostResult::kInvalidPhase);

  // Every order of the three signals: the round starts with the last one.
  const uint32_t kWorld = 0;
  const std::vector<std::vector<uint32_t>> orders = {
      {kWorld, alpha_id, beta_id}, {alpha_id, kWorld, beta_id}, {beta_id, alpha_id, kWorld}};
  uint64_t generation = 0;
  for (const std::vector<uint32_t>& order : orders) {
    EXPECT(host.request_load(*server.transport, start) == HostResult::kOk);
    ++generation;
    EXPECT(acknowledge(generation + 1, alpha_id) == HostResult::kStaleGeneration);
    EXPECT(acknowledge(generation - 1, alpha_id) == HostResult::kStaleGeneration);
    EXPECT(acknowledge(generation, 0) == HostResult::kInvalidRoster);
    EXPECT(acknowledge(generation, beta_id + 1) == HostResult::kInvalidRoster);
    for (uint32_t signal : order) {
      const bool is_world = signal == kWorld;
      EXPECT((is_world ? world_ready(generation) : acknowledge(generation, signal)) ==
             HostResult::kOk);
      const bool can_start = host.match().world_ready() && host.match().loaded_pilot_count() == 2;
      EXPECT(host.match().phase() == (can_start ? Phase::kActive : Phase::kLoading));
      EXPECT(host.has_load_deadline() == !can_start);
      if (!is_world) {
        EXPECT(acknowledge(generation, signal) == HostResult::kAlreadyAcknowledged);
      }
    }
    EXPECT(host.match().phase() == Phase::kActive && !host.has_load_deadline());

    // The loading deadline does not apply to an active round.
    EXPECT(host.sync_session(*server.transport, start + std::chrono::seconds(600)) ==
           HostResult::kOk);
    EXPECT(host.match().phase() == Phase::kActive);
    EXPECT(host.cancel_round(generation) == HostResult::kOk);
    EXPECT(acknowledge(generation, alpha_id) == HostResult::kInvalidPhase);
  }

  // Without a world the round fails at the deadline, whoever has loaded.
  EXPECT(host.request_load(*server.transport, start) == HostResult::kOk);
  ++generation;
  EXPECT(acknowledge(generation, alpha_id) == HostResult::kOk);
  EXPECT(host.acknowledge_pilot_loaded(*server.transport, generation, beta_id,
                                       start + RoundHost::kLoadTimeout) ==
         HostResult::kLoadDeadlineExpired);
  EXPECT(host.match().phase() == Phase::kLobby);
}

TEST(round_host_waits_for_a_slow_load_and_not_for_a_stuck_one) {
  using std::chrono::seconds;
  LoopbackNode server;
  EXPECT(server.transport->ok());
  EXPECT(server.transport->host_dedicated(dedicated_desc(2, "Patience")));
  LoopbackNode alpha(dedicated_client_options(&server));
  LoopbackNode beta(dedicated_client_options(&server));
  EXPECT(alpha.transport->join(loopback_address(*server.transport)));
  const uint32_t alpha_id = alpha.transport->create_player("Alpha", "Alpha");
  EXPECT(beta.transport->join(loopback_address(*server.transport)));
  const uint32_t beta_id = beta.transport->create_player("Beta", "Beta");
  EXPECT(pump_until({&server, &alpha, &beta},
                    [&] { return roster_count(*server.transport) == 2; }));

  mw3server::LoadPatience patience;
  patience.stall = seconds(30);
  patience.limit = seconds(300);
  RoundHost host(patience);
  const RoundHost::TimePoint start = RoundHost::Clock::now();
  const auto is_loading_after = [&](int elapsed) {
    EXPECT(host.sync_session(*server.transport, start + seconds(elapsed)) == HostResult::kOk);
    return host.match().phase() == Phase::kLoading;
  };
  const auto begin_with_alpha_loaded = [&] {
    EXPECT(host.request_load(*server.transport, start) == HostResult::kOk);
    const uint64_t round = host.match().generation();
    EXPECT(host.mark_world_ready(*server.transport, round, start + seconds(1)) == HostResult::kOk);
    EXPECT(host.acknowledge_pilot_loaded(*server.transport, round, alpha_id, start + seconds(1)) ==
           HostResult::kOk);
    return round;
  };

  // No news at all: stuck after 30 seconds.
  uint64_t round = begin_with_alpha_loaded();
  EXPECT(is_loading_after(29));
  EXPECT(host.take_stuck_pilot() == 0);
  EXPECT(!is_loading_after(30));
  EXPECT(host.take_stuck_pilot() == beta_id && host.take_stuck_pilot() == 0);
  EXPECT(!host.has_load_deadline());
  EXPECT(host.acknowledge_pilot_loaded(*server.transport, round, beta_id, start + seconds(31)) ==
         HostResult::kOk);  // it got through after all, and joins
  EXPECT(host.cancel_round(round) == HostResult::kOk);

  // Slow, but getting on: waited for, up to the limit in total.
  round = begin_with_alpha_loaded();
  for (int elapsed = 20; elapsed < 300; elapsed += 20) {
    host.note_load_progress(round, beta_id, start + seconds(elapsed));
    EXPECT(is_loading_after(elapsed + 19));
  }
  EXPECT(!is_loading_after(300));
  EXPECT(host.take_stuck_pilot() == beta_id);
  EXPECT(host.cancel_round(round) == HostResult::kOk);

  // News about another round, or of another pilot, does not help.
  round = begin_with_alpha_loaded();
  host.note_load_progress(round - 1, beta_id, start + seconds(20));
  host.note_load_progress(round, alpha_id, start + seconds(20));
  host.note_load_progress(round, beta_id + 1, start + seconds(20));
  EXPECT(!is_loading_after(30));
  EXPECT(host.cancel_round(round) == HostResult::kOk);

  // A pilot that cannot load is not waited for, and one that returns is again.
  round = begin_with_alpha_loaded();
  EXPECT(host.pilot_departed(round, beta_id, start + seconds(24)) == HostResult::kOk);
  EXPECT(is_loading_after(25));
  EXPECT(host.pilot_returned(round, beta_id, start + seconds(25)) == HostResult::kOk);
  EXPECT(is_loading_after(54));
  EXPECT(host.pilot_failed_to_load(round, beta_id) == HostResult::kOk);
  EXPECT(host.match().phase() == Phase::kActive && !host.has_load_deadline());
  EXPECT(host.take_stuck_pilot() == 0);
  EXPECT(host.cancel_round(round) == HostResult::kOk);
}
