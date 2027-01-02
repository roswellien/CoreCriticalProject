#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gamez/znetwork/znet_session.h"
#include "server/control_limiter.h"
#include "server/lobby_start.h"
#include "server/map_rotation.h"
#include "server/round_host.h"
#include "server/server_settings.h"
#include "server/world_process.h"

namespace sdlfe {
class EnetTransport;
}  // namespace sdlfe

namespace mw3server {

enum class CommandPollResult : uint8_t {
  kNone = 0,
  kLoad,
  kUnload,
  kShowMaps,
  kNextMap,  // with argument()
  kShowPlayers,
  kKick,  // with argument()
  kInvalid,
  kEof,
};

// Nonblocking line reader for a redirected stdin pipe. Accepts only exact
// "load", "unload", "maps", "map ID", "players" and "kick PILOT" lines (LF or CRLF), caps work per
// tick, discards oversized lines without unbounded allocation, and reports EOF without stalling
// ENet.
class PipeCommandReader {
 public:
  static constexpr size_t kMaxLineBytes = 64;
  static constexpr size_t kMaxBytesPerTick = 512;
  static constexpr int kMaxCommandsPerTick = 8;

  PipeCommandReader() = default;

  PipeCommandReader(const PipeCommandReader&) = delete;
  PipeCommandReader& operator=(const PipeCommandReader&) = delete;

  // Prepares nonblocking reads if stdin is a redirected pipe. Without one, as for a
  // system service, no commands ever come, and that is no error.
  bool init(std::string* error);

  // Resets the per-tick byte budget before polling commands for this tick.
  void begin_tick();

  // Returns the next parsed command, kNone if no full line is ready within this
  // tick's budget, or kEof when the pipe closes or errors.
  CommandPollResult poll();

  // What came after the last command that has one.
  const std::string& argument() const { return argument_; }

  bool eof() const { return eof_; }
  bool budget_exhausted() const { return tick_bytes_read_ >= kMaxBytesPerTick; }

 private:
  bool refill_buffer();
  CommandPollResult parse_line();

  char pending_[256] = {};
  size_t pending_pos_ = 0;
  size_t pending_len_ = 0;
  size_t tick_bytes_read_ = 0;
  std::string line_buf_;
  std::string argument_;
  bool discarding_oversized_ = false;
  bool pipe_eof_ = false;
  bool eof_ = false;
  bool initialized_ = false;
};

// Coordinates one long-lived RoundHost and WorldProcess inside mw3server's ENet
// service loop.
class RoundSupervisor {
 public:
  RoundSupervisor(const RoundSupervisor&) = delete;
  RoundSupervisor& operator=(const RoundSupervisor&) = delete;

  // Validates the game's files (via inspect_stock_content) before the server binds
  // its UDP socket. The settings' rules, start and load limits hold for all its rounds.
  static std::unique_ptr<RoundSupervisor> create(const ServerSettings& settings,
                                                 std::string* error);

  // Runs one nonblocking supervision tick after EnetTransport::service():
  // checks the session, follows pilots that go and come, polls the child, takes
  // the pilots' load results, tells the pilots when the round is active or
  // over, carries controls to the world and its state to the pilots, runs the
  // lobby's start timer, and polls bounded stdin commands. Returns false when
  // stdin reaches EOF.
  bool tick(sdlfe::EnetTransport& transport, std::ostream& out);

  // Bounded synchronous cleanup for server shutdown: tells the pilots of a
  // running round, terminates/reaps any active child and resets RoundHost.
  // Call before EnetTransport::close().
  void shutdown(sdlfe::EnetTransport& transport);

 private:
  explicit RoundSupervisor(const ServerSettings& settings);

  // One tick's steps, in order.
  void take_load_progress(sdlfe::EnetTransport& transport);
  void check_session(sdlfe::EnetTransport& transport, std::ostream& out);
  void take_place_changes(sdlfe::EnetTransport& transport, std::ostream& out);
  void check_world(sdlfe::EnetTransport& transport, std::ostream& out);
  void take_load_results(sdlfe::EnetTransport& transport, std::ostream& out);
  void send_pilot_loads(sdlfe::EnetTransport& transport);
  void announce_active_round(sdlfe::EnetTransport& transport, std::ostream& out);
  void send_place_mechs(sdlfe::EnetTransport& transport, std::ostream& out);
  void pass_controls_to_world(sdlfe::EnetTransport& transport);
  void send_world_state(sdlfe::EnetTransport& transport);
  void finish_round_at_limit(sdlfe::EnetTransport& transport, std::ostream& out);
  // A round that everybody has left goes on, because anybody may come. But those who wait
  // for the next round, and could not come into this one, would wait for nothing.
  void end_deserted_round(sdlfe::EnetTransport& transport, std::ostream& out);
  void run_lobby(sdlfe::EnetTransport& transport, std::ostream& out);
  bool handle_commands(sdlfe::EnetTransport& transport, std::ostream& out);

  bool is_round_running() const;
  bool is_world_stepping() const;
  // A place's pilot has gone or come back: its mech stops, and its controls are
  // counted anew.
  void restart_place(uint8_t place, uint32_t pilot_id);
  // The place belongs to this new pilot now, or to nobody with pilot id 0.
  void set_place_pilot(uint8_t place, uint32_t pilot_id,
                       const znet::DedicatedLoadoutChoice& choice);
  // Tells a ready world of the places' changes that it does not know yet.
  void pass_pilots_to_world();
  // Every end of a started round goes through here: cancels the round and the
  // child, tells the pilots and prints "World <event> <generation> <detail>".
  void end_round(sdlfe::EnetTransport& transport, std::ostream& out, uint64_t generation,
                 std::string_view event, std::string_view detail, znet::DedicatedRoundEnd reason);
  void end_aborted_round(sdlfe::EnetTransport& transport, std::ostream& out, uint64_t generation,
                         HostResult result);
  void drop_pilots_stuck_in_past_load(sdlfe::EnetTransport& transport, std::ostream& out);
  // Nothing of the last round is left, and every pilot could take a new load.
  bool can_start_round(const sdlfe::EnetTransport& transport) const;
  void report_timer(std::ostream& out, LobbyStart::TimePoint now);
  void send_lobby_state(sdlfe::EnetTransport& transport, LobbyStart::TimePoint now);
  void start_round(sdlfe::EnetTransport& transport, std::ostream& out);
  void handle_unload_command(sdlfe::EnetTransport& transport, std::ostream& out);
  void choose_next_map(std::ostream& out, const std::string& id);
  void show_maps(std::ostream& out) const;
  void show_players(sdlfe::EnetTransport& transport, std::ostream& out) const;
  void kick_pilot(sdlfe::EnetTransport& transport, std::ostream& out, const std::string& pilot);
  // Tells the operator when another map is next, and when none is left that can be loaded.
  void report_rotation(std::ostream& out);
  // The round's world could not be loaded, so another map gets its turn. Not for a world
  // that fails when the round has begun.
  void end_failed_round(sdlfe::EnetTransport& transport, std::ostream& out, uint64_t generation,
                        std::string_view detail);
  void emit_idle_if_ready(std::ostream& out);

  // Whoever has the places now, with the scores of the world's last state.
  znet::DedicatedFinalScores final_scores() const;

  std::filesystem::path game_root_;
  ServerSettings settings_;
  RoundHost round_host_;
  LobbyStart lobby_start_;
  MapRotation rotation_;
  const mech3::DedicatedMap* round_map_ = nullptr;  // of the latest round
  const mech3::DedicatedMap* reported_map_ = nullptr;
  bool was_given_up_ = false;
  // Since when a load of a round that is over holds up the next one.
  std::optional<RoundHost::TimePoint> past_load_since_;
  // Since when somebody is in the lobby whose game cannot take part in rounds.
  // What the operator and the pilots were last told of the lobby, and when.
  bool was_timer_running_ = false;
  bool was_shortened_ = false;
  LobbyStart::TimePoint timer_reported_at_{};
  znet::DedicatedLobbyState sent_lobby_;
  LobbyStart::TimePoint lobby_sent_at_{};
  std::map<uint32_t, uint8_t> load_percents_;  // by pilot, of the loading round
  std::vector<znet::DedicatedPilotLoad> sent_pilot_loads_;
  RoundHost::TimePoint pilot_loads_sent_at_{};
  WorldProcess world_process_;
  PipeCommandReader command_reader_;
  znet::DedicatedPilotIds place_pilots_ = {};  // whose places, and mechs, they are now
  znet::DedicatedLoadoutChoices place_choices_;   // what they wanted when they got the places
  znet::DedicatedPilotIds known_pilots_ = {};  // the places' pilots as the world was told
  znet::DedicatedPilotIds reported_mechs_ = {};  // the pilots whose mechs the operator knows
  std::array<ControlLimiter, znet::kDedicatedPlaces> control_limiters_;  // of the places
  uint64_t announced_generation_ = 0;  // the last round reported active
  znet::DedicatedScoreboard board_;    // of the running round's world
  bool awaiting_idle_ = false;
  bool draining_burst_ = false;
};

}  // namespace mw3server
