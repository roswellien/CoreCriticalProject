#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "gamez/znetwork/znet_session.h"
#include "mech3/dedicated_loadout.h"

constexpr uint32_t kC1mp1 = 0x100;
constexpr uint32_t kNoSuchMap = 0x501;

// A server's side of a dedicated session, driven by the test.
struct FakeRoundServer : znet::Transport {
  znet::DedicatedRoundStatus status;
  znet::MatchAvailability availability{true, znet::kDedicatedRoundProtocol,
                                       znet::MatchAvailabilityReason::kUnknown};
  std::vector<znet::DedicatedLoadOutcome> answers;
  std::function<void()> on_answer;  // the moment an answer is sent, unset: nothing
  int game_messages_sent = 0;
  int answers_while_loading = 0;
  // The way back after lose_server(): the test decides how it goes.
  bool can_return = true;
  znet::DedicatedReturnState way_back = znet::DedicatedReturnState::kNone;
  znet::DedicatedReturnTicket ticket;     // what the client asked with
  znet::DedicatedReturnKey joined_with{};  // the key of the last join, if any
  znet::RefusalReason refusal = znet::RefusalReason::kNone;
  uint32_t client_id = 2;
  std::vector<Member> roster;  // empty: the client only knows itself
  znet::DedicatedRules rules;  // of the rounds that begin
  // The arena: what the client sent, one per step, and the state it gets next.
  std::vector<znet::DedicatedControls> controls_sent;
  std::function<void()> on_controls;  // before a step's controls are taken
  std::function<void()> after_controls;  // once controls_sent has them
  std::optional<znet::DedicatedWorldState> next_world_state;
  std::vector<znet::DedicatedCrater> next_craters;  // the client gets them in this order
  znet::DedicatedLobbyState lobby;
  std::vector<bool> ready_presses;  // what the client sent, in order
  bool takes_ready = true;          // else a press never reaches the server
  std::optional<znet::DedicatedMechRules> rules_for_mechs = znet::DedicatedMechRules{};
  std::vector<znet::DedicatedLoadout> mech_choices;  // what the client sent, in order
  // The mechs of the round's places. A place without one has the Mad Cat.
  std::array<std::optional<znet::DedicatedLoadout>, znet::kDedicatedPlaces> place_mechs;
  bool has_told_mechs = true;
  bool gave_client_another_mech = false;
  std::array<uint32_t, znet::kDedicatedPlaces> pilots_by_place = {};  // of the last state
  bool is_following = true;  // else it no longer hears the client's controls

  void begin(uint64_t generation, uint32_t map_key = kC1mp1) {
    status = znet::DedicatedRoundStatus{};
    status.phase = znet::DedicatedRoundPhase::kLoading;
    status.load.generation = generation;
    status.load.map_key = map_key;
    status.load.rules = rules;
    status.load.return_key = {static_cast<uint8_t>(generation), 0xab};
  }
  void end(znet::DedicatedRoundEnd reason) {
    if (status.phase == znet::DedicatedRoundPhase::kActive) status.has_begun = true;
    status.phase = znet::DedicatedRoundPhase::kEnded;
    status.end_reason = reason;
  }
  // As EnetTransport does it: the round and the protocol are gone at once.
  void lose_server() {
    status = znet::DedicatedRoundStatus{};
    availability = znet::MatchAvailability{};
    znet::session().session_lost = true;
  }
  // The network is back, and the client is in its round again.
  void take_back(uint64_t generation) {
    begin(generation);
    availability = {true, znet::kDedicatedRoundProtocol,
                    znet::MatchAvailabilityReason::kUnknown};
    way_back = znet::DedicatedReturnState::kReturned;
  }
  // The same, but the client is a new pilot and not part of any round.
  void take_as_newcomer(uint32_t new_client_id) {
    client_id = new_client_id;
    status = znet::DedicatedRoundStatus{};
    availability = {true, znet::kDedicatedRoundProtocol,
                    znet::MatchAvailabilityReason::kUnknown};
    way_back = znet::DedicatedReturnState::kNewcomer;
  }

  bool host(const znet::SessionDesc&) override { return false; }
  bool join(const std::string&) override {
    joined_with = {};
    return true;
  }
  bool rejoin(const std::string&, const znet::DedicatedReturnKey& key) override {
    joined_with = key;
    return true;
  }
  bool start_return(const znet::DedicatedReturnTicket& wanted) override {
    if (!can_return) return false;
    ticket = wanted;
    way_back = znet::DedicatedReturnState::kTrying;
    return true;
  }
  znet::DedicatedReturnState return_state() const override { return way_back; }
  uint32_t local_player_id() const override { return client_id; }
  znet::RefusalReason last_refusal() const override { return refusal; }
  uint32_t create_player(const std::string&, const std::string&) override { return 2; }
  void close() override {}
  bool send(uint32_t, const void*, size_t, bool, uint32_t*) override {
    ++game_messages_sent;
    return false;
  }
  bool receive(znet::Packet*) override { return false; }
  void answer_while_loading_round(int) override { ++answers_while_loading; }
  znet::SessionMode session_mode() const override { return znet::SessionMode::kDedicatedServer; }
  znet::MatchAvailability match_availability() const override { return availability; }
  znet::DedicatedRoundStatus round_status() const override { return status; }
  znet::DedicatedLobbyState lobby_state() const override { return lobby; }
  bool set_ready(bool is_ready) override {
    ready_presses.push_back(is_ready);
    for (znet::DedicatedLobbyPlayer& player : lobby.players) {
      if (!takes_ready || player.pilot_id != client_id) continue;
      player.activity = is_ready ? znet::DedicatedLobbyActivity::kReady
                                 : znet::DedicatedLobbyActivity::kNotReady;
    }
    return true;
  }
  bool set_in_mech_lab(bool is_there) override {
    for (znet::DedicatedLobbyPlayer& player : lobby.players) {
      if (player.pilot_id != client_id) continue;
      player.activity = is_there ? znet::DedicatedLobbyActivity::kInMechLab
                                 : znet::DedicatedLobbyActivity::kNotReady;
    }
    return true;
  }
  bool players(std::vector<Member>* out) override {
    *out = roster;
    return !roster.empty();
  }
  uint32_t send_controls(const znet::DedicatedControls& controls) override {
    if (status.phase != znet::DedicatedRoundPhase::kActive) return 0;
    if (on_controls) on_controls();
    controls_sent.push_back(controls);
    if (after_controls) after_controls();
    return static_cast<uint32_t>(controls_sent.size());
  }
  bool receive_world_state(znet::DedicatedWorldState* out) override {
    if (!next_world_state) return false;
    *out = *next_world_state;
    for (size_t i = 0; i < pilots_by_place.size(); ++i) {
      pilots_by_place[i] = next_world_state->mechs[i].pilot_id;
    }
    next_world_state.reset();
    return true;
  }
  std::optional<znet::DedicatedMechRules> mech_rules() const override { return rules_for_mechs; }
  void set_mech_choice(const znet::DedicatedLoadoutChoice& choice) override {
    if (choice.has_value()) mech_choices.push_back(*choice);
  }
  std::optional<znet::DedicatedPlaceMech> place_mech(size_t place) const override {
    constexpr int32_t kMadCat = 9;
    if (!has_told_mechs || place >= place_mechs.size()) return std::nullopt;
    const auto loadout =
        place_mechs[place].has_value() ? place_mechs[place] : mech3::stock_loadout(kMadCat, 0);
    if (!loadout.has_value()) return std::nullopt;
    const uint32_t pilot_id = pilots_by_place[place];
    const bool is_own_choice = pilot_id != client_id || !gave_client_another_mech;
    return znet::DedicatedPlaceMech{pilot_id, is_own_choice, *loadout};
  }
  bool receive_crater(znet::DedicatedCrater* out) override {
    if (next_craters.empty()) return false;
    *out = next_craters.front();
    next_craters.erase(next_craters.begin());
    return true;
  }
  bool is_following_controls() const override { return is_following; }
  bool send_load_result(uint64_t generation, znet::DedicatedLoadOutcome outcome) override {
    const bool is_answered = status.result != znet::DedicatedLoadOutcome::kNone;
    if (generation != status.load.generation || is_answered) {
      return false;
    }
    status.result = outcome;
    answers.push_back(outcome);
    if (on_answer) on_answer();
    return true;
  }
};
