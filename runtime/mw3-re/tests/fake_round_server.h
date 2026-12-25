#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "gamez/znetwork/znet_session.h"

constexpr uint32_t kC1mp1 = 0x100;
constexpr uint32_t kC2mp1 = 0x101;

// A server's side of a dedicated session, driven by the test.
struct FakeRoundServer : znet::Transport {
  znet::DedicatedRoundStatus status;
  znet::MatchAvailability availability{true, 2, znet::MatchAvailabilityReason::kUnknown};
  std::vector<znet::DedicatedLoadOutcome> answers;
  std::function<void()> on_answer;  // the moment an answer is sent, unset: nothing
  int game_messages_sent = 0;
  int answers_while_loading = 0;

  void begin(uint64_t generation, uint32_t map_key = kC1mp1) {
    status = znet::DedicatedRoundStatus{};
    status.phase = znet::DedicatedRoundPhase::kLoading;
    status.load.generation = generation;
    status.load.map_key = map_key;
  }
  void end(znet::DedicatedRoundEnd reason) {
    status.phase = znet::DedicatedRoundPhase::kEnded;
    status.end_reason = reason;
  }
  // As EnetTransport does it: the round and the protocol are gone at once.
  void lose_server() {
    status = znet::DedicatedRoundStatus{};
    availability = znet::MatchAvailability{};
    znet::session().session_lost = true;
  }

  bool host(const znet::SessionDesc&) override { return false; }
  bool join(const std::string&) override { return true; }
  uint32_t create_player(const std::string&, const std::string&) override { return 2; }
  void close() override {}
  bool send(uint32_t, const void*, size_t, bool, uint32_t*) override {
    ++game_messages_sent;
    return false;
  }
  bool receive(znet::Packet*) override { return false; }
  void answer_while_loading_round() override { ++answers_while_loading; }
  znet::SessionMode session_mode() const override { return znet::SessionMode::kDedicatedServer; }
  znet::MatchAvailability match_availability() const override { return availability; }
  znet::DedicatedRoundStatus round_status() const override { return status; }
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
