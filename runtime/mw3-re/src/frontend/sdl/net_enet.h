#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "gamez/znetwork/znet_session.h"

// The multiplayer transport over ENet (FIX (A): DirectPlay 4 is gone;
// docs/multiplayer-port.md section 2). One ENet host per machine, used to
// listen and to connect; a full mesh of players as DirectPlay's peer to
// peer was. Channel 0 is reliable and ordered (the guaranteed messages and
// ours), channel 1 unreliable. The session's host answers joiners (the
// session's description, its players, teams and data) and gives out player
// ids; teams and data changes go from whoever makes them to everyone.
namespace sdlfe {

constexpr uint16_t kDiscoveryPort = 27931;  // the LAN search's broadcast

struct NetOptions {
  std::string bind = "0.0.0.0";  // 127.0.0.1 in the tests (no firewall prompt)
  uint16_t port = 0;             // 0: the system picks (the tests); a host's default kDefaultPort
  // The loss and lag shim (ours, for the tests): a share of the unreliable
  // messages dropped, every message held this long (MW3_NET_LOSS, MW3_NET_DELAY).
  double loss = 0;
  uint32_t delay_ms = 0;
  // Called each round while a join or a player's creation waits for the
  // host (ours: the tests run their other machines in the same process).
  std::function<void()> while_waiting;
  // A host answers the LAN's search on this UDP port (0: the system picks,
  // -1: none); a search sent to an address asks its game port itself.
  int32_t discovery_port = kDiscoveryPort;
  // Opt in to joining a dedicated server: appends the dedicated capability
  // tag/version to kHello (legacy hosts ignore the trailing bytes).
  bool dedicated_client = false;
  // Pending connection expiry for dedicated hosting (default 5 s from connect).
  uint32_t dedicated_pending_timeout_ms = 5000;
  // From a connection's first round on, an end that hears nothing from the
  // other for this long gives it up. Clients answer even while loading, with
  // gaps of about a second at most.
  uint32_t dedicated_silence_timeout_ms = 15000;
  // A client on its way back into a round: how long one attempt may take, and
  // the pause before the next. The pause also lets late packets of the last
  // attempt run out: one of them could end the next attempt.
  uint32_t dedicated_return_attempt_ms = 5000;
  uint32_t dedicated_return_pause_ms = 2000;
  // How long a dedicated host keeps a round's place for a pilot whose
  // connection was lost, before a new pilot may take it.
  uint32_t dedicated_place_hold_ms = 120000;
  // Whether a dedicated host lets a new pilot into a round that is already running.
  // Otherwise it waits in the lobby for the next one.
  bool dedicated_late_join = true;
  // Dedicated host match availability refusal reason (safe lobby-only default).
  znet::MatchAvailabilityReason dedicated_match_reason =
      znet::MatchAvailabilityReason::kSimulationUnavailable;
  // Offer (client) or accept (dedicated host) the match protocol with round
  // messages. Off everywhere except development servers and their clients.
  bool dedicated_rounds = false;
  // Dedicated host: what the pilots may choose from.
  znet::DedicatedMechRules dedicated_mech_rules;
};
constexpr uint16_t kDefaultPort = 27930;

class EnetTransport : public znet::Transport {
 public:
  explicit EnetTransport(NetOptions o = {});
  ~EnetTransport() override;
  bool ok() const { return host_ != nullptr; }  // the ENet host made (its port bound)
  uint16_t port() const;                       // the bound port

  bool host(const znet::SessionDesc& desc) override;
  bool host_dedicated(const znet::SessionDesc& desc);
  bool join(const std::string& address) override;  // "host[:port]"
  // Joins a dedicated server as a pilot of its running round again. The key is
  // the one that came with that round's load (round_status). If the server no
  // longer knows it, this is an ordinary join.
  bool rejoin(const std::string& address, const znet::DedicatedReturnKey& return_key) override;
  bool start_return(const znet::DedicatedReturnTicket& ticket) override;
  znet::DedicatedReturnState return_state() const override;
  uint32_t local_player_id() const override;
  uint32_t create_player(const std::string& short_name, const std::string& long_name) override;
  znet::SessionDesc session_desc() const override;
  bool set_session_desc(const znet::SessionDesc& desc) override;
  void close() override;
  bool send(uint32_t to, const void* data, size_t size, bool guaranteed, uint32_t* id) override;
  bool receive(znet::Packet* out) override;
  bool async_sends() const override { return true; }
  bool is_host(uint32_t id) const override;
  znet::SessionMode session_mode() const override;
  znet::RefusalReason last_refusal() const override;
  znet::MatchAvailability match_availability() const override;

  // Dedicated rounds, the host's side. The host decides when a round starts,
  // is active and ends; these only carry it to the pilots and back.
  bool all_players_support_rounds() const;
  // The ids of the pilots whose game cannot take part in rounds, or has not said yet.
  std::vector<uint32_t> pilots_without_rounds() const;
  // Disconnects those of them who have been here this long, and returns their ids.
  std::vector<uint32_t> disconnect_pilots_without_rounds(std::chrono::milliseconds stay);
  // A connected pilot has not answered its last load yet, even if that round
  // is over: it may still be loading and cannot take another.
  bool load_result_owed() const;
  // Disconnects every pilot that still owes a load result, and returns their ids.
  // Nothing else ends that debt: such a client cannot take a new load yet.
  std::vector<uint32_t> disconnect_owing_pilots();
  // The operator wants this pilot gone: it loses its place in the round, and its game does
  // not come back by itself. The player can join again by hand. If the connection is lost at
  // the moment, only the place is taken away: the game may then still join as a newcomer.
  // False if there is no such pilot.
  bool send_pilot_away(uint32_t pilot_id);
  // Sends the load to both named pilots, or to neither. From then until
  // send_round_ended, a pilot that returns or takes an open place is sent it
  // too, with its own return key.
  bool send_round_load(const znet::DedicatedRoundLoad& load);
  // The next change to the running round's places, false when none.
  bool receive_place_change(znet::DedicatedPlaceChange* out);
  // To every pilot of the round. One that has not loaded yet ignores it, so it
  // must be sent again after a later result.
  void send_round_active(uint64_t generation);
  void send_round_ended(uint64_t generation, znet::DedicatedRoundEnd reason,
                        const znet::DedicatedFinalScores& final_scores = {});
  // The next pilot's result, false when none. A result for a round that is
  // already over is returned too; the caller must compare the generation.
  bool receive_load_result(znet::DedicatedLoadResult* out);
  // The next message of a pilot's controls for the running round, false when
  // none. Messages can be lost, repeated or late; the numbers tell.
  bool receive_controls(znet::DedicatedPilotControls* out);
  // To every pilot of the round that has loaded, what that pilot may see of it.
  // Not repeated if it is lost: the next one replaces it.
  void send_world_state(uint64_t generation, const znet::DedicatedWorldState& state);
  // Takes all craters of the round so far. Each pilot that has loaded gets those
  // that it has not been sent yet, reliably and in order.
  void send_new_craters(uint64_t generation, const std::vector<znet::DedicatedCrater>& craters);

  // What this pilot last said it wants to have.
  znet::DedicatedLoadoutChoice mech_choice(uint32_t pilot_id) const;
  // To every pilot of the round that has not been told of this mech since its load.
  void send_place_mech(uint64_t generation, uint8_t place, const znet::DedicatedPlaceMech& mech);

  // The lobby before a round: who is ready, and what the pilots shall see of it.
  std::vector<znet::DedicatedLobbyPlayer> lobby_players() const;
  void clear_ready();
  void send_lobby_state(const znet::DedicatedLobbyState& state);
  // The latest that a pilot said about its load, false when there is no news.
  bool receive_load_progress(znet::DedicatedLoadProgress* out);
  // To every pilot of the round, how far all of them are.
  void send_pilot_loads(uint64_t generation, const std::vector<znet::DedicatedPilotLoad>& loads);

  // Dedicated rounds, the client's side.
  znet::DedicatedRoundStatus round_status() const override;
  // Answers the current load, once. Allowed after the round has ended, so the
  // server learns that this client has finished loading.
  bool send_load_result(uint64_t generation, znet::DedicatedLoadOutcome outcome) override;
  void answer_while_loading_round(int percent) override;
  znet::DedicatedLobbyState lobby_state() const override;
  bool set_ready(bool is_ready) override;
  bool set_in_mech_lab(bool is_there) override;
  void set_mech_choice(const znet::DedicatedLoadoutChoice& choice) override;
  std::optional<znet::DedicatedMechRules> mech_rules() const override;
  std::optional<znet::DedicatedPlaceMech> place_mech(size_t place) const override;
  uint32_t send_controls(const znet::DedicatedControls& controls) override;
  bool receive_world_state(znet::DedicatedWorldState* out) override;
  bool receive_crater(znet::DedicatedCrater* out) override;
  bool is_following_controls() const override;
  uint32_t create_group(const std::string& name) override;
  bool destroy_group(uint32_t group) override;
  bool add_to_group(uint32_t group, uint32_t player) override;
  bool delete_from_group(uint32_t group, uint32_t player) override;
  bool destroy_player(uint32_t player) override;
  bool players(std::vector<Member>* out) override;
  bool groups(std::vector<Member>* out) override;
  bool group_players(uint32_t group, std::vector<uint32_t>* out) override;
  bool set_data(bool group, uint32_t id, const void* data, uint32_t size) override;
  bool get_data(bool group, uint32_t id, void* data, uint32_t* size) override;
  // The game list's search: the LAN's broadcast (to `search_port`, the
  // discovery port) or a probe to "ip[:port]" (its game port, 27930 by
  // default), sent again each second; the answers checked (a peer's packet
  // is untrusted: the name's size and its NULs, the counts).
  int32_t find_sessions(const std::string& address, std::vector<znet::FoundGame>* out) override;
  void stop_search() override;
  uint16_t search_port = kDiscoveryPort;  // where the LAN's broadcast goes (the tests: the host's)
  std::string lan_address;                // the LAN's probe to this address, not the broadcast (the tests: loopback)
  uint16_t discovery_port() const;        // the host's LAN answer's bound port, 0 none

  // Ours: the network's work between polls (receive() does it too); waits
  // up to `ms` for something to arrive.
  void service(uint32_t ms = 0);

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
  void* host_ = nullptr;  // ENetHost*
};

// LAN discovery (ours): a host answers probes on a UDP port with its
// session; a browser asks every machine on the LAN (and any address given)
// and collects the answers.
struct FoundSession {
  std::string name, address;  // address "ip:port" to join
  uint32_t players = 0, max_players = 0;
  uint32_t user[4] = {};
};
class DiscoveryAnswer {  // the host's side, polled each frame
 public:
  DiscoveryAnswer(uint16_t port, const std::string& bind = "0.0.0.0");
  ~DiscoveryAnswer();
  bool ok() const { return socket_ >= 0; }
  uint16_t port() const { return port_; }
  void poll(const znet::SessionDesc& desc, uint32_t players, uint16_t game_port);

 private:
  intptr_t socket_ = -1;
  uint16_t port_ = 0;
  std::shared_ptr<struct AnswerLimit> limit_;
};
// Probes for `ms` milliseconds: the LAN's broadcast on `port`, and each of
// `direct` ("ip:port" of a discovery port).
std::vector<FoundSession> browse(uint32_t ms, uint16_t port = kDiscoveryPort,
                                 const std::vector<std::string>& direct = {});

}  // namespace sdlfe
