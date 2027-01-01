#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gamez/znetwork/wire_bytes.h"

// How a dedicated server's lobby comes to a round, and who has loaded it (ours,
// development servers only). The server settles all of it; its pilots show it.
namespace znet {

// The end of the start timer, shown more noticeably.
constexpr uint32_t kDedicatedStartWarningMs = 5000;

// What a pilot in the lobby does, as it is sent.
enum class DedicatedLobbyActivity : uint8_t { kNotReady = 0, kReady = 1, kInMechLab = 2 };
inline bool is_known_activity(uint8_t value) {
  return value <= static_cast<uint8_t>(DedicatedLobbyActivity::kInMechLab);
}

struct DedicatedLobbyPlayer {
  uint32_t pilot_id = 0;
  DedicatedLobbyActivity activity = DedicatedLobbyActivity::kNotReady;

  bool is_ready() const { return activity == DedicatedLobbyActivity::kReady; }
  bool operator==(const DedicatedLobbyPlayer& other) const {
    return pilot_id == other.pilot_id && activity == other.activity;
  }
};

struct DedicatedLobbyState {
  // The timer runs with at least this many. 0: the server has no timer, or nothing is
  // known yet.
  uint8_t min_players = 0;
  bool is_timer_running = false;
  // The pilot who gets this waits in the lobby until the round that runs is over.
  bool is_round_running = false;
  uint32_t ms_left = 0;  // when it was sent, or asked for on the client
  uint32_t next_map_key = 0;  // a StockMpMap's world_key; 0: not known yet
  std::vector<DedicatedLobbyPlayer> players;
};

enum class DedicatedLoadStage : uint8_t {
  kLoading = 0,
  kLoaded = 1,
  kNotAwaited = 2,  // lost, failed or stuck: the round starts without this pilot
};

struct DedicatedPilotLoad {
  uint32_t pilot_id = 0;
  DedicatedLoadStage stage = DedicatedLoadStage::kLoading;
  uint8_t percent = 0;

  bool operator==(const DedicatedPilotLoad& other) const {
    return pilot_id == other.pilot_id && stage == other.stage && percent == other.percent;
  }
};

// What a pilot says about its own load that is still going on.
struct DedicatedLoadProgress {
  uint32_t pilot_id = 0;  // from the connection, never from the message
  uint64_t generation = 0;
  uint8_t percent = 0;
};

constexpr size_t kDedicatedMaxListedPilots = 64;

inline void write_lobby_state(WireWriter* out, const DedicatedLobbyState& state) {
  out->u8(state.min_players);
  out->u8(state.is_timer_running ? 1 : 0);
  out->u8(state.is_round_running ? 1 : 0);
  out->u32(state.ms_left);
  out->u32(state.next_map_key);
  out->u8(static_cast<uint8_t>(state.players.size()));
  for (const DedicatedLobbyPlayer& player : state.players) {
    out->u32(player.pilot_id);
    out->u8(static_cast<uint8_t>(player.activity));
  }
}

// These two take exactly what is left in the message.
inline bool read_lobby_state(WireReader* in, DedicatedLobbyState* out) {
  constexpr size_t kPlayerBytes = 5;
  out->min_players = in->u8();
  const uint8_t timer_running = in->u8();
  out->is_timer_running = timer_running != 0;
  const uint8_t round_running = in->u8();
  out->is_round_running = round_running != 0;
  out->ms_left = in->u32();
  out->next_map_key = in->u32();
  const size_t count = in->u8();
  const bool is_valid = !in->bad && timer_running <= 1 && round_running <= 1 &&
                        count <= kDedicatedMaxListedPilots &&
                        in->remaining() == count * kPlayerBytes;
  if (!is_valid) return false;
  out->players.resize(count);
  for (DedicatedLobbyPlayer& player : out->players) {
    player.pilot_id = in->u32();
    const uint8_t activity = in->u8();
    if (player.pilot_id == 0 || !is_known_activity(activity)) return false;
    player.activity = static_cast<DedicatedLobbyActivity>(activity);
  }
  return true;
}

inline void write_pilot_loads(WireWriter* out, const std::vector<DedicatedPilotLoad>& loads) {
  out->u8(static_cast<uint8_t>(loads.size()));
  for (const DedicatedPilotLoad& load : loads) {
    out->u32(load.pilot_id);
    out->u8(static_cast<uint8_t>(load.stage));
    out->u8(load.percent);
  }
}

inline bool read_pilot_loads(WireReader* in, std::vector<DedicatedPilotLoad>* out) {
  constexpr size_t kLoadBytes = 6;
  const size_t count = in->u8();
  const bool is_valid = !in->bad && count <= kDedicatedMaxListedPilots &&
                        in->remaining() == count * kLoadBytes;
  if (!is_valid) return false;
  out->resize(count);
  for (DedicatedPilotLoad& load : *out) {
    load.pilot_id = in->u32();
    const uint8_t stage = in->u8();
    load.stage = static_cast<DedicatedLoadStage>(stage);
    load.percent = in->u8();
    const bool is_known_stage = stage <= static_cast<uint8_t>(DedicatedLoadStage::kNotAwaited);
    if (load.pilot_id == 0 || !is_known_stage || load.percent > 100) return false;
  }
  return true;
}

}  // namespace znet
