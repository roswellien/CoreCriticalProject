#include "server/round_supervisor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <limits>
#include <ostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "frontend/sdl/net_enet.h"
#include "mech3/mp_stock.h"
#include "server/preflight.h"
#include "server/stock_variants.h"

namespace mw3server {
namespace {

// The lobby and the loads are sent again after this time although nothing has
// changed: a client may have come only after the last message.
constexpr std::chrono::seconds kRepeatInterval{1};
// Changes are not sent faster than this, however often a pilot presses READY.
constexpr std::chrono::milliseconds kChangeInterval{100};
// The same for the server's own output, which someone keeps in a log.
constexpr std::chrono::milliseconds kTimerReportInterval{250};
// A game that cannot take part in rounds is sent away after this time, in which its player
// can read in the lobby that the versions differ.
constexpr std::chrono::seconds kUnsupportedStay{15};

void emit_line(std::ostream& out, std::string_view line) {
  out << line << "\n" << std::flush;
}

// Who can take part in the next round. Without the clients of other versions, and those who
// have just joined and not said yet; they must not hold up the others.
std::vector<znet::DedicatedLobbyPlayer> players_for_a_round(
    const sdlfe::EnetTransport& transport) {
  std::vector<znet::DedicatedLobbyPlayer> players = transport.lobby_players();
  const std::vector<uint32_t> left_out = transport.pilots_without_rounds();
  const auto is_left_out = [&left_out](const znet::DedicatedLobbyPlayer& player) {
    return std::find(left_out.begin(), left_out.end(), player.pilot_id) != left_out.end();
  };
  players.erase(std::remove_if(players.begin(), players.end(), is_left_out), players.end());
  return players;
}

const char* abort_reason_text(HostResult result) {
  switch (result) {
    case HostResult::kLoadDeadlineExpired:
      return "deadline_expired";
    case HostResult::kAbortedSessionLost:
    case HostResult::kRosterEnumerationFailed:
      return "session_lost";
    default:
      return "aborted";
  }
}

znet::DedicatedRoundEnd abort_round_end(HostResult result) {
  switch (result) {
    case HostResult::kLoadDeadlineExpired:
      return znet::DedicatedRoundEnd::kDeadline;
    default:
      return znet::DedicatedRoundEnd::kServerWorldFailed;
  }
}

const char* reject_reason_text(HostResult result) {
  switch (result) {
    case HostResult::kInvalidPhase:
      return "busy";
    case HostResult::kInvalidRoster:
      return "invalid_roster";
    case HostResult::kInvalidSlotCount:
      return "invalid_slot_count";
    case HostResult::kNotDedicatedSession:
      return "not_dedicated";
    case HostResult::kRosterEnumerationFailed:
      return "roster_error";
    case HostResult::kGenerationExhausted:
      return "generation_exhausted";
    default:
      return "rejected";
  }
}

std::string format_ready_line(const WorldReadyReply& reply) {
  std::string line = "World Ready " + std::to_string(reply.generation);
  for (const auto& pilot : reply.pilots) {
    if (pilot.pilot_id == 0) continue;
    char buffer[128] = {};
    std::snprintf(buffer, sizeof(buffer), " %u %.6f %.6f %.6f",
                  static_cast<unsigned>(pilot.pilot_id),
                  static_cast<double>(pilot.spawn_position[0]),
                  static_cast<double>(pilot.spawn_position[1]),
                  static_cast<double>(pilot.spawn_position[2]));
    line += buffer;
  }
  return line;
}

}  // namespace

bool PipeCommandReader::init(std::string* error) {
#if defined(_WIN32)
  const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
  if (stdin_handle == nullptr || stdin_handle == INVALID_HANDLE_VALUE ||
      ::GetFileType(stdin_handle) != FILE_TYPE_PIPE) {
    return true;
  }
#else
  struct stat st {};
  if (::fstat(STDIN_FILENO, &st) != 0 || !S_ISFIFO(st.st_mode)) return true;
  const int flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
  if (flags < 0 || ::fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) != 0) {
    if (error != nullptr) {
      *error = "Failed to configure nonblocking stdin pipe";
    }
    return false;
  }
#endif
  initialized_ = true;
  return true;
}

void PipeCommandReader::begin_tick() {
  tick_bytes_read_ = 0;
}

bool PipeCommandReader::refill_buffer() {
  if (!initialized_ || pipe_eof_) {
    return false;
  }
  if (tick_bytes_read_ >= kMaxBytesPerTick) {
    return false;
  }

  const size_t budget = kMaxBytesPerTick - tick_bytes_read_;
  const size_t max_read = std::min(sizeof(pending_), budget);
  if (max_read == 0) {
    return false;
  }

#if defined(_WIN32)
  const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
  if (stdin_handle == nullptr || stdin_handle == INVALID_HANDLE_VALUE) {
    pipe_eof_ = true;
    return false;
  }

  DWORD available = 0;
  if (!::PeekNamedPipe(stdin_handle, nullptr, 0, nullptr, &available, nullptr)) {
    pipe_eof_ = true;
    return false;
  }
  if (available == 0) {
    return false;
  }

  const DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, max_read));
  DWORD actual = 0;
  if (!::ReadFile(stdin_handle, pending_, to_read, &actual, nullptr) || actual == 0) {
    pipe_eof_ = true;
    return false;
  }
  pending_pos_ = 0;
  pending_len_ = static_cast<size_t>(actual);
  tick_bytes_read_ += pending_len_;
  return true;
#else
  const ssize_t n = ::read(STDIN_FILENO, pending_, max_read);
  if (n > 0) {
    pending_pos_ = 0;
    pending_len_ = static_cast<size_t>(n);
    tick_bytes_read_ += pending_len_;
    return true;
  }
  if (n == 0) {
    pipe_eof_ = true;
    return false;
  }
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
    return false;
  }
  pipe_eof_ = true;
  return false;
#endif
}

CommandPollResult PipeCommandReader::parse_line() {
  constexpr std::string_view kMapCommand = "map ";
  constexpr std::string_view kKickCommand = "kick ";
  if (line_buf_ == "load") return CommandPollResult::kLoad;
  if (line_buf_ == "unload") return CommandPollResult::kUnload;
  if (line_buf_ == "maps") return CommandPollResult::kShowMaps;
  if (line_buf_.rfind(kMapCommand, 0) == 0) {
    argument_ = line_buf_.substr(kMapCommand.size());
    return CommandPollResult::kNextMap;
  }
  if (line_buf_ == "players") return CommandPollResult::kShowPlayers;
  if (line_buf_.rfind(kKickCommand, 0) == 0) {
    argument_ = line_buf_.substr(kKickCommand.size());
    return CommandPollResult::kKick;
  }
  return CommandPollResult::kInvalid;
}

CommandPollResult PipeCommandReader::poll() {
  if (eof_) {
    return CommandPollResult::kEof;
  }

  for (;;) {
    while (pending_pos_ < pending_len_) {
      const char ch = pending_[pending_pos_++];
      if (ch == '\n') {
        if (discarding_oversized_) {
          discarding_oversized_ = false;
          line_buf_.clear();
          return CommandPollResult::kInvalid;
        }
        if (!line_buf_.empty() && line_buf_.back() == '\r') {
          line_buf_.pop_back();
        }
        const CommandPollResult command = parse_line();
        line_buf_.clear();
        return command;
      }

      if (discarding_oversized_) {
        continue;
      }

      if (line_buf_.size() >= kMaxLineBytes) {
        discarding_oversized_ = true;
        line_buf_.clear();
        continue;
      }
      line_buf_.push_back(ch);
    }

    if (pipe_eof_) {
      line_buf_.clear();
      discarding_oversized_ = false;
      eof_ = true;
      return CommandPollResult::kEof;
    }

    if (!refill_buffer()) {
      if (pipe_eof_) {
        line_buf_.clear();
        discarding_oversized_ = false;
        eof_ = true;
        return CommandPollResult::kEof;
      }
      return CommandPollResult::kNone;
    }
  }
}

RoundSupervisor::RoundSupervisor(const ServerSettings& settings)
    : settings_(settings),
      round_host_(settings.load_patience),
      lobby_start_(settings.start),
      rotation_(settings.rotation, std::random_device{}()),
      reported_map_(&rotation_.next()) {}

std::unique_ptr<RoundSupervisor> RoundSupervisor::create(
    const ServerSettings& settings, std::string* error) {
  const std::string& root_dir = settings.game_dir;
  std::unique_ptr<RoundSupervisor> supervisor(new RoundSupervisor(settings));

  if (!supervisor->command_reader_.init(error)) {
    return nullptr;
  }

  const ContentInspectionResult inspection = inspect_stock_content(root_dir);
  if (!inspection.root_valid) {
    if (error != nullptr) {
      *error = "This is no folder with the game's files: " + root_dir;
    }
    return nullptr;
  }
  if (!has_common_game_files(root_dir)) {
    if (error != nullptr) {
      *error = "Mech3Msg.dll or zbd/reader.zbd is not in " + root_dir +
               ". Copy them from an installed game.";
    }
    return nullptr;
  }
  for (const mech3::DedicatedMap* map : settings.rotation.maps) {
    if (has_map_files(root_dir, map->map)) continue;
    if (error != nullptr) {
      *error = std::string("The files of the map ") + map->map.id + " are not in " + root_dir +
               ". Add them, or name the maps to play as rotation in [maps] of the settings file.";
    }
    return nullptr;
  }

  std::error_code ec;
  const std::filesystem::path utf8_root = std::filesystem::u8path(root_dir);
  const std::filesystem::path absolute_root =
      std::filesystem::absolute(utf8_root, ec).lexically_normal();
  if (ec || absolute_root.empty() || !absolute_root.is_absolute()) {
    if (error != nullptr) {
      *error = "Cannot find the full path of the folder " + root_dir;
    }
    return nullptr;
  }

  supervisor->game_root_ = absolute_root;
  return supervisor;
}

bool RoundSupervisor::tick(sdlfe::EnetTransport& transport, std::ostream& out) {
  take_load_progress(transport);
  check_session(transport, out);
  take_place_changes(transport, out);
  check_world(transport, out);
  send_place_mechs(transport, out);
  take_load_results(transport, out);
  send_pilot_loads(transport);
  announce_active_round(transport, out);
  pass_controls_to_world(transport);
  send_world_state(transport);
  finish_round_at_limit(transport, out);
  emit_idle_if_ready(out);
  drop_pilots_stuck_in_past_load(transport, out);
  end_deserted_round(transport, out);
  run_lobby(transport, out);
  return handle_commands(transport, out);
}

bool RoundSupervisor::is_round_running() const {
  const Phase phase = round_host_.match().phase();
  return phase == Phase::kLoading || phase == Phase::kActive;
}

bool RoundSupervisor::is_world_stepping() const {
  const Match& match = round_host_.match();
  return match.phase() == Phase::kActive && match.generation() == announced_generation_;
}

// Before check_session(), which gives up on pilots without news.
void RoundSupervisor::take_load_progress(sdlfe::EnetTransport& transport) {
  znet::DedicatedLoadProgress progress;
  while (transport.receive_load_progress(&progress)) {
    if (progress.generation != round_host_.match().generation()) continue;
    round_host_.note_load_progress(progress.generation, progress.pilot_id,
                                   RoundHost::Clock::now());
    load_percents_[progress.pilot_id] = progress.percent;
  }
}

// Session loss, a world that did not load within 60 seconds, or stuck pilots.
void RoundSupervisor::check_session(sdlfe::EnetTransport& transport, std::ostream& out) {
  const bool was_running = is_round_running();
  const uint64_t generation = round_host_.match().generation();
  const HostResult sync_result = round_host_.sync_session(transport, RoundHost::Clock::now());
  if (was_running && sync_result != HostResult::kOk) {
    end_aborted_round(transport, out, generation, sync_result);
  }
  while (const uint32_t pilot_id = round_host_.take_stuck_pilot()) {
    emit_line(out, "Pilot Load Stuck " + std::to_string(generation) + " " +
                       std::to_string(pilot_id));
  }
}

// Lost, returning and new pilots. None of this ends the round.
void RoundSupervisor::take_place_changes(sdlfe::EnetTransport& transport,
                                              std::ostream& out) {
  znet::DedicatedPlaceChange change;
  while (transport.receive_place_change(&change)) {
    // Refused, harmlessly, if the round has ended in the meantime.
    HostResult result = HostResult::kOk;
    std::string line;
    const std::string round_and_pilot =
        std::to_string(change.generation) + " " + std::to_string(change.pilot_id);
    switch (change.event) {
      case znet::DedicatedPlaceEvent::kPilotAway:
        result = round_host_.pilot_departed(change.generation, change.pilot_id,
                                            RoundHost::Clock::now());
        if (result == HostResult::kOk) restart_place(change.place, change.pilot_id);
        line = "Pilot Away " + round_and_pilot;
        break;
      case znet::DedicatedPlaceEvent::kPilotReturned:
        result = round_host_.pilot_returned(change.generation, change.pilot_id,
                                            RoundHost::Clock::now());
        if (result == HostResult::kOk) restart_place(change.place, change.pilot_id);
        line = "Pilot Returned " + round_and_pilot;
        break;
      case znet::DedicatedPlaceEvent::kPilotLeft:
        result = round_host_.pilot_left(change.generation, change.pilot_id);
        if (result == HostResult::kOk) set_place_pilot(change.place, 0, std::nullopt);
        line = "Pilot Left " + round_and_pilot;
        break;
      case znet::DedicatedPlaceEvent::kPilotJoined:
        result = round_host_.pilot_joined(change.generation, change.pilot_id,
                                          RoundHost::Clock::now());
        if (result == HostResult::kOk) {
          set_place_pilot(change.place, change.pilot_id, change.mech_choice);
        }
        line = "Pilot Joined " + round_and_pilot;
        break;
    }
    if (result == HostResult::kOk) emit_line(out, line);

    // Tells a pilot who still loads that the server's world is running: if it fails now,
    // that is not because the map could not be loaded.
    const bool has_joined = change.event == znet::DedicatedPlaceEvent::kPilotReturned ||
                            change.event == znet::DedicatedPlaceEvent::kPilotJoined;
    if (has_joined && result == HostResult::kOk && change.generation == announced_generation_) {
      transport.send_round_active(change.generation);
    }
  }
}

void RoundSupervisor::restart_place(uint8_t place, uint32_t pilot_id) {
  load_percents_.erase(pilot_id);
  control_limiters_[place].reset();
  // Before the world steps there were no controls yet.
  if (is_world_stepping()) world_process_.restart_controls(place, pilot_id);
}

void RoundSupervisor::set_place_pilot(uint8_t place, uint32_t pilot_id,
                                           const znet::DedicatedLoadoutChoice& choice) {
  load_percents_.erase(place_pilots_[place]);
  board_.scores[place] = {};
  place_pilots_[place] = pilot_id;
  place_choices_[place] = choice;
  control_limiters_[place].reset();
  pass_pilots_to_world();
}

void RoundSupervisor::pass_pilots_to_world() {
  // One that is still loading is told as soon as it is ready.
  if (!is_round_running() || !round_host_.match().world_ready()) return;
  for (uint8_t place = 0; place < place_pilots_.size(); ++place) {
    const uint32_t pilot_id = place_pilots_[place];
    if (known_pilots_[place] == pilot_id) continue;
    if (pilot_id == 0) {
      world_process_.remove_pilot(place, known_pilots_[place]);
    } else {
      world_process_.set_new_pilot(place, pilot_id, place_choices_[place]);
    }
    known_pilots_[place] = pilot_id;
  }
}

// Every pilot learns which mech each place really has.
void RoundSupervisor::send_place_mechs(sdlfe::EnetTransport& transport, std::ostream& out) {
  if (!is_round_running() || !round_host_.match().world_ready()) return;
  const uint64_t generation = round_host_.match().generation();
  for (uint8_t place = 0; place < place_pilots_.size(); ++place) {
    const znet::DedicatedPlaceMech& mech = world_process_.place_mechs()[place];
    // Else the place is empty, or it is still the mech of its last pilot.
    if (mech.pilot_id == 0 || mech.pilot_id != place_pilots_[place]) continue;
    transport.send_place_mech(generation, place, mech);
    if (reported_mechs_[place] == mech.pilot_id) continue;
    reported_mechs_[place] = mech.pilot_id;
    emit_line(out, "Pilot Mech " + std::to_string(generation) + " " +
                       std::to_string(mech.pilot_id) + " " +
                       (mech.is_own_choice ? "chosen " : "replaced ") +
                       chassis_name(mech.loadout.roster));
  }
}

// Polls the supervised child without blocking. It stays loaded once ready, so
// this also notices a world that dies during an active round.
void RoundSupervisor::check_world(sdlfe::EnetTransport& transport, std::ostream& out) {
  const WorldProcessState state = world_process_.poll();
  const bool has_failed = state == WorldProcessState::kFailed;
  const bool is_ready = state == WorldProcessState::kReady;
  if (!has_failed && !is_ready) {
    return;
  }

  if (!is_round_running()) {
    world_process_.cancel();
    awaiting_idle_ = true;
    return;
  }

  const Match& match = round_host_.match();
  const uint64_t generation = match.generation();
  if (has_failed) {
    const char* detail = world_process_.start_failed() ? "start_failed" : "child_failed";
    end_failed_round(transport, out, generation, detail);
    return;
  }
  if (match.world_ready()) {
    return;
  }

  const WorldReadyReply* reply = world_process_.ready_reply();
  if (reply == nullptr || reply->generation != generation) {
    end_failed_round(transport, out, generation, "ready_mismatch");
    return;
  }
  // Not the round's present pilots: one may have been replaced since the start.
  const bool pilots_match =
      std::equal(known_pilots_.begin(), known_pilots_.end(), reply->pilots.begin(),
                 reply->pilots.end(),
                 [](uint32_t pilot_id, const auto& pilot) { return pilot.pilot_id == pilot_id; });
  if (!pilots_match) {
    end_failed_round(transport, out, generation, "ready_rejected");
    return;
  }
  const HostResult ready_result =
      round_host_.mark_world_ready(transport, generation, RoundHost::Clock::now());
  if (ready_result != HostResult::kOk) {
    end_aborted_round(transport, out, generation, ready_result);
    return;
  }
  emit_line(out, format_ready_line(*reply));
  pass_pilots_to_world();
}

void RoundSupervisor::take_load_results(sdlfe::EnetTransport& transport, std::ostream& out) {
  znet::DedicatedLoadResult result;
  while (transport.receive_load_result(&result)) {
    // A late result for a round that is over only means that its pilot has
    // finished loading; the transport has already noted that.
    const bool is_current =
        is_round_running() && result.generation == round_host_.match().generation();
    if (!is_current) {
      continue;
    }
    if (result.outcome != znet::DedicatedLoadOutcome::kLoaded) {
      // That pilot stays in the lobby. The round is for the others. Refused,
      // harmlessly, if the round is in play already.
      round_host_.pilot_failed_to_load(result.generation, result.pilot_id);
      emit_line(out, "Pilot Load Failed " + std::to_string(result.generation) + " " +
                         std::to_string(result.pilot_id));
      continue;
    }
    const HostResult load_result = round_host_.acknowledge_pilot_loaded(
        transport, result.generation, result.pilot_id, RoundHost::Clock::now());
    if (!is_round_running()) {
      end_aborted_round(transport, out, result.generation, load_result);
      continue;
    }
    const bool joins_active_round =
        load_result == HostResult::kOk && result.generation == announced_generation_;
    if (joins_active_round) {
      transport.send_round_active(result.generation);
    }
  }
}

void RoundSupervisor::send_pilot_loads(sdlfe::EnetTransport& transport) {
  const Match& match = round_host_.match();
  if (match.phase() != Phase::kLoading) return;
  std::vector<znet::DedicatedPilotLoad> loads;
  for (uint32_t pilot_id : place_pilots_) {
    if (pilot_id == 0) continue;
    znet::DedicatedPilotLoad load;
    load.pilot_id = pilot_id;
    if (match.is_pilot_loaded(pilot_id)) {
      load.stage = znet::DedicatedLoadStage::kLoaded;
    } else if (!match.is_pilot_awaited(pilot_id)) {
      load.stage = znet::DedicatedLoadStage::kNotAwaited;
    }
    const auto percent = load_percents_.find(pilot_id);
    if (percent != load_percents_.end()) load.percent = percent->second;
    loads.push_back(load);
  }
  const RoundHost::TimePoint now = RoundHost::Clock::now();
  const auto interval = loads == sent_pilot_loads_
                            ? std::chrono::milliseconds(kRepeatInterval)
                            : kChangeInterval;
  if (now - pilot_loads_sent_at_ < interval) return;
  transport.send_pilot_loads(match.generation(), loads);
  sent_pilot_loads_ = loads;
  pilot_loads_sent_at_ = now;
}

void RoundSupervisor::announce_active_round(sdlfe::EnetTransport& transport,
                                                 std::ostream& out) {
  const uint64_t generation = round_host_.match().generation();
  const bool is_newly_active =
      round_host_.match().phase() == Phase::kActive && generation != announced_generation_;
  if (!is_newly_active) {
    return;
  }
  announced_generation_ = generation;
  rotation_.note_played(*round_map_);
  world_process_.start_steps();
  transport.send_round_active(generation);
  emit_line(out, "Round Active " + std::to_string(generation));
}

void RoundSupervisor::pass_controls_to_world(sdlfe::EnetTransport& transport) {
  using Seconds = std::chrono::duration<double>;
  const auto since_start = std::chrono::steady_clock::now().time_since_epoch();
  const double now = std::chrono::duration_cast<Seconds>(since_start).count();
  std::vector<znet::DedicatedPilotControls> messages;
  znet::DedicatedPilotControls received;
  while (transport.receive_controls(&received)) messages.push_back(received);

  // The latest message first. After a hold-up in the network many arrive at
  // once, and then the limit must not be used up by the oldest ones.
  for (auto message = messages.rbegin(); message != messages.rend(); ++message) {
    const bool is_current =
        is_world_stepping() && message->generation == round_host_.match().generation();
    const auto pilot = std::find(place_pilots_.begin(), place_pilots_.end(), message->pilot_id);
    if (!is_current || pilot == place_pilots_.end()) continue;
    const auto place = static_cast<uint8_t>(pilot - place_pilots_.begin());
    const size_t passed_on =
        control_limiters_[place].count_to_pass_on(message->newest_step, message->count, now);
    for (size_t i = 0; i < passed_on; ++i) {
      world_process_.send_controls(place, message->newest_step - static_cast<uint32_t>(i),
                                   message->steps[i]);
    }
  }
  world_process_.flush_orders();
}

void RoundSupervisor::send_world_state(sdlfe::EnetTransport& transport) {
  znet::DedicatedWorldState state;
  if (!is_world_stepping() || !world_process_.take_state(&state)) return;
  board_ = state.board;
  for (size_t i = 0; i < place_pilots_.size(); ++i) {
    // This state is from before the place's new pilot, and so is the score.
    if (state.mechs[i].pilot_id != place_pilots_[i]) board_.scores[i] = {};
  }
  const uint64_t generation = round_host_.match().generation();
  transport.send_new_craters(generation, world_process_.craters());
  transport.send_world_state(generation, state);
}

znet::DedicatedFinalScores RoundSupervisor::final_scores() const {
  znet::DedicatedFinalScores lines;
  for (size_t i = 0; i < lines.size(); ++i) lines[i] = {place_pilots_[i], board_.scores[i]};
  return lines;
}

void RoundSupervisor::finish_round_at_limit(sdlfe::EnetTransport& transport,
                                                 std::ostream& out) {
  if (!is_world_stepping() || board_.steps_left != 0) return;
  const uint64_t generation = round_host_.match().generation();
  const znet::DedicatedFinalScores scores = final_scores();
  const uint32_t winner = winner_of(scores);
  round_host_.finish_round(generation, winner);

  std::string line = "Round Result " + std::to_string(generation);
  line += winner == 0 ? " draw" : " winner " + std::to_string(winner);
  for (const znet::DedicatedFinalScore& score : scores) {
    if (score.pilot_id == 0) continue;
    line += " " + std::to_string(score.pilot_id) + " " + std::to_string(score.score.kills) + " " +
            std::to_string(score.score.suicides);
  }
  emit_line(out, line);

  const bool is_time_up = board_.limit_reached == znet::DedicatedLimit::kTime;
  end_round(transport, out, generation, "Ended", is_time_up ? "time_limit" : "kill_limit",
            is_time_up ? znet::DedicatedRoundEnd::kTimeLimit : znet::DedicatedRoundEnd::kKillLimit);
}

void RoundSupervisor::end_deserted_round(sdlfe::EnetTransport& transport,
                                              std::ostream& out) {
  // A pilot who only lost the connection still has the place.
  const bool has_pilots = std::any_of(place_pilots_.begin(), place_pilots_.end(),
                                      [](uint32_t pilot_id) { return pilot_id != 0; });
  if (!is_world_stepping() || has_pilots) return;
  // Who has just connected may still come into the round, until the protocol is agreed on.
  const bool is_somebody_waiting = !players_for_a_round(transport).empty();
  if (!is_somebody_waiting) return;
  end_round(transport, out, round_host_.match().generation(), "Ended", "everybody_left",
            znet::DedicatedRoundEnd::kPilotLeft);
}

void RoundSupervisor::end_round(sdlfe::EnetTransport& transport, std::ostream& out,
                                     uint64_t generation, std::string_view event,
                                     std::string_view detail, znet::DedicatedRoundEnd reason) {
  // Refused, harmlessly, if RoundHost already aborted the round or has its result.
  round_host_.cancel_round(generation);
  world_process_.cancel();
  awaiting_idle_ = true;
  transport.send_round_ended(generation, reason, final_scores());
  std::string line = "World ";
  line.append(event).append(" ").append(std::to_string(generation)).append(" ").append(detail);
  emit_line(out, line);
}

void RoundSupervisor::end_aborted_round(sdlfe::EnetTransport& transport, std::ostream& out,
                                             uint64_t generation, HostResult result) {
  if (result == HostResult::kLoadDeadlineExpired) rotation_.note_failure(*round_map_);
  end_round(transport, out, generation, "Aborted", abort_reason_text(result),
            abort_round_end(result));
}

void RoundSupervisor::end_failed_round(sdlfe::EnetTransport& transport, std::ostream& out,
                                            uint64_t generation, std::string_view detail) {
  const bool has_begun = generation == announced_generation_;
  if (!has_begun) rotation_.note_failure(*round_map_);
  end_round(transport, out, generation, "Failed", detail,
            znet::DedicatedRoundEnd::kServerWorldFailed);
}

bool RoundSupervisor::handle_commands(sdlfe::EnetTransport& transport, std::ostream& out) {
  // Drain all complete lines already read. Never let excess commands become
  // eligible after another service tick changes the roster or reaps a child.
  // The reader bounds total work even while discarding a multi-tick burst.
  command_reader_.begin_tick();
  int handled = 0;
  for (;;) {
    const CommandPollResult cmd = command_reader_.poll();
    if (cmd == CommandPollResult::kNone) {
      if (command_reader_.budget_exhausted()) {
        draining_burst_ = true;
      } else if (draining_burst_) {
        draining_burst_ = false;
        emit_line(out, "World Rejected command_limit");
      }
      break;
    }
    if (cmd == CommandPollResult::kEof) {
      return false;
    }
    if (draining_burst_ || handled >= PipeCommandReader::kMaxCommandsPerTick) {
      draining_burst_ = true;
      continue;
    }
    ++handled;
    if (cmd == CommandPollResult::kInvalid) {
      emit_line(out, "World Rejected invalid_command");
      continue;
    }
    if (cmd == CommandPollResult::kLoad) {
      rotation_.forget_failures();
      start_round(transport, out);
    } else if (cmd == CommandPollResult::kUnload) {
      handle_unload_command(transport, out);
    } else if (cmd == CommandPollResult::kShowMaps) {
      show_maps(out);
    } else if (cmd == CommandPollResult::kNextMap) {
      choose_next_map(out, command_reader_.argument());
    } else if (cmd == CommandPollResult::kShowPlayers) {
      show_players(transport, out);
    } else if (cmd == CommandPollResult::kKick) {
      kick_pilot(transport, out, command_reader_.argument());
    }
  }

  return !command_reader_.eof();
}

bool RoundSupervisor::can_start_round(const sdlfe::EnetTransport& transport) const {
  return !world_process_.running() && world_process_.state() == WorldProcessState::kIdle &&
         !awaiting_idle_ && round_host_.match().phase() == Phase::kLobby &&
         !transport.load_result_owed();
}

// No round can start while a client is still busy with the last one's load. One
// that never finishes must not keep the others in the lobby for ever.
void RoundSupervisor::drop_pilots_stuck_in_past_load(sdlfe::EnetTransport& transport,
                                                          std::ostream& out) {
  if (is_round_running() || !transport.load_result_owed()) {
    past_load_since_.reset();
    return;
  }
  const RoundHost::TimePoint now = RoundHost::Clock::now();
  if (!past_load_since_) past_load_since_ = now;
  if (now - *past_load_since_ < settings_.load_patience.stall) return;
  for (uint32_t pilot_id : transport.disconnect_owing_pilots()) {
    emit_line(out, "Pilot Dropped " + std::to_string(pilot_id) + " still_loading");
  }
}

void RoundSupervisor::run_lobby(sdlfe::EnetTransport& transport, std::ostream& out) {
  const LobbyStart::TimePoint now = LobbyStart::TimePoint::clock::now();
  if (settings_.starts_automatically) {
    for (uint32_t pilot_id : transport.disconnect_pilots_without_rounds(kUnsupportedStay)) {
      emit_line(out, "Pilot Dropped " + std::to_string(pilot_id) + " other_version");
    }
  }
  const std::vector<znet::DedicatedLobbyPlayer> players = players_for_a_round(transport);
  const bool can_run = settings_.starts_automatically && !rotation_.has_given_up() &&
                       can_start_round(transport);
  if (can_run) {
    const bool is_everyone_ready =
        std::all_of(players.begin(), players.end(),
                    [](const znet::DedicatedLobbyPlayer& player) { return player.is_ready(); });
    lobby_start_.update(players.size(), is_everyone_ready, now);
  } else {
    lobby_start_.stop();
  }
  // Not while a round loads: its map is still the rotation's next one until it begins.
  const bool is_loading = round_host_.match().phase() == Phase::kLoading;
  if (settings_.fits_maps_to_players && !is_loading) rotation_.fit_to(players.size());
  report_rotation(out);
  report_timer(out, now);
  if (is_round_running()) {
    send_lobby_state(transport, now);  // to those who wait for the next round
    return;
  }

  if (lobby_start_.is_due(now)) {
    start_round(transport, out);
    // Else a start that fails at once would be tried again every few seconds.
    if (!is_round_running()) transport.clear_ready();
    return;
  }
  send_lobby_state(transport, now);
}

void RoundSupervisor::report_timer(std::ostream& out, LobbyStart::TimePoint now) {
  const bool is_running = lobby_start_.is_timer_running();
  const bool is_shortened = lobby_start_.is_shortened();
  if (is_running == was_timer_running_ && is_shortened == was_shortened_) return;
  if (now - timer_reported_at_ < kTimerReportInterval) return;
  timer_reported_at_ = now;
  was_timer_running_ = is_running;
  was_shortened_ = is_shortened;
  const std::string seconds = std::to_string((lobby_start_.time_left(now).count() + 999) / 1000);
  emit_line(out, is_running ? "Lobby Timer " + seconds : "Lobby Timer Stopped");
}

void RoundSupervisor::send_lobby_state(sdlfe::EnetTransport& transport,
                                            LobbyStart::TimePoint now) {
  znet::DedicatedLobbyState state;
  // Without a timer READY would do nothing, and 0 tells the clients so.
  const bool has_timer = settings_.starts_automatically && !rotation_.has_given_up();
  const size_t min_players = has_timer ? settings_.start.min_players : 0;
  state.min_players = static_cast<uint8_t>(min_players);
  state.is_timer_running = lobby_start_.is_timer_running();
  state.is_round_running = is_round_running();
  state.ms_left = static_cast<uint32_t>(lobby_start_.time_left(now).count());
  state.next_map_key = static_cast<uint32_t>(rotation_.next().map.world_key);
  state.players = transport.lobby_players();
  // The time that passes is no change: the clients count it themselves.
  const bool has_changed = state.is_timer_running != sent_lobby_.is_timer_running ||
                           state.is_round_running != sent_lobby_.is_round_running ||
                           state.next_map_key != sent_lobby_.next_map_key ||
                           state.players != sent_lobby_.players;
  const auto interval =
      has_changed ? kChangeInterval : std::chrono::milliseconds(kRepeatInterval);
  if (now - lobby_sent_at_ < interval) return;
  transport.send_lobby_state(state);
  sent_lobby_ = state;
  lobby_sent_at_ = now;
}

void RoundSupervisor::start_round(sdlfe::EnetTransport& transport, std::ostream& out) {
  if (!can_start_round(transport)) {
    emit_line(out, "World Rejected busy");
    return;
  }
  lobby_start_.stop();
  was_timer_running_ = false;
  was_shortened_ = false;
  const std::vector<uint32_t> left_out = transport.pilots_without_rounds();
  if (!settings_.starts_automatically && !left_out.empty()) {
    emit_line(out, "World Rejected client_unsupported");  // the operator decides what to do
    return;
  }

  const HostResult load_result =
      round_host_.request_load(transport, RoundHost::Clock::now(), left_out);
  if (load_result != HostResult::kOk) {
    emit_line(out, std::string("World Rejected ") + reject_reason_text(load_result));
    return;
  }

  const uint64_t generation = round_host_.match().generation();
  const std::vector<uint32_t> pilot_ids = round_host_.match().bound_pilots();
  znet::DedicatedPilotIds pilots = {};
  std::copy(pilot_ids.begin(), pilot_ids.end(), pilots.begin());
  // Only begins the start. The pilots load meanwhile, and check_world() takes
  // the outcome, so the server answers its players however long the start takes.
  znet::DedicatedMechWishes mechs;
  mechs.rules = settings_.mech_rules;
  for (size_t i = 0; i < pilots.size(); ++i) mechs.choices[i] = transport.mech_choice(pilots[i]);
  round_map_ = &rotation_.next();
  if (!world_process_.start(game_root_, generation, pilots, *round_map_, settings_.rules, mechs)) {
    rotation_.note_failure(*round_map_);
    round_host_.fail_loading(generation);
    world_process_.cancel();
    emit_line(out, "World Failed " + std::to_string(generation) + " start_failed");
    emit_line(out, "World Idle");
    return;
  }

  known_pilots_ = pilots;
  place_pilots_ = pilots;
  place_choices_ = mechs.choices;
  reported_mechs_ = {};
  board_ = {};
  load_percents_.clear();
  sent_pilot_loads_.clear();
  for (ControlLimiter& limiter : control_limiters_) limiter.reset();
  awaiting_idle_ = true;
  std::string line = "World Loading " + std::to_string(generation);
  for (uint32_t pilot_id : pilot_ids) line += " " + std::to_string(pilot_id);
  emit_line(out, line);

  znet::DedicatedRoundLoad load;
  load.generation = generation;
  load.map_key = static_cast<uint32_t>(round_map_->map.world_key);
  load.pilot_ids = pilots;
  load.rules = settings_.rules;
  if (!transport.send_round_load(load)) {
    end_round(transport, out, generation, "Failed", "send_failed",
              znet::DedicatedRoundEnd::kServerWorldFailed);
  }
}

void RoundSupervisor::handle_unload_command(sdlfe::EnetTransport& transport,
                                                 std::ostream& out) {
  if (!is_round_running()) {
    emit_line(out, "World Rejected no_round");
    return;
  }
  end_round(transport, out, round_host_.match().generation(), "Ended", "operator",
            znet::DedicatedRoundEnd::kOperator);
}

void RoundSupervisor::choose_next_map(std::ostream& out, const std::string& id) {
  const mech3::DedicatedMap* const map = mech3::find_dedicated_map(id);
  if (map == nullptr) {
    emit_line(out, "World Rejected unknown_map");
    return;
  }
  // It need not be in the rotation, whose files were looked for at the start.
  if (!has_map_files(game_root_.u8string(), map->map)) {
    emit_line(out, "World Rejected missing_map");
    return;
  }
  rotation_.choose_next(*map);
  reported_map_ = map;
  emit_line(out, "Next Map " + id);
}

void RoundSupervisor::show_maps(std::ostream& out) const {
  std::string line = rotation_.settings().is_random ? "Maps random" : "Maps sequential";
  for (const mech3::DedicatedMap* map : rotation_.settings().maps) {
    line.append(" ").append(map->map.id);
  }
  emit_line(out, line);
  emit_line(out, std::string("Next Map ") + rotation_.next().map.id);
}

// The name comes last, because it can have spaces in it. The transport lets no control
// characters into names, so a pilot cannot forge a line of this output.
void RoundSupervisor::show_players(sdlfe::EnetTransport& transport, std::ostream& out) const {
  std::vector<znet::Transport::Member> players;
  transport.players(&players);
  for (const znet::Transport::Member& player : players) {
    emit_line(out, "Player " + std::to_string(player.id) + " " + player.short_name);
  }
  emit_line(out, "Players Listed " + std::to_string(players.size()));
}

void RoundSupervisor::kick_pilot(sdlfe::EnetTransport& transport, std::ostream& out,
                                 const std::string& pilot) {
  uint32_t pilot_id = 0;
  const bool is_number =
      parse_strict_uint(pilot, 1, std::numeric_limits<uint32_t>::max(), &pilot_id);
  if (!is_number || !transport.send_pilot_away(pilot_id)) {
    emit_line(out, "World Rejected unknown_pilot");
    return;
  }
  emit_line(out, "Pilot Dropped " + std::to_string(pilot_id) + " operator");
}

void RoundSupervisor::report_rotation(std::ostream& out) {
  const bool has_given_up = rotation_.has_given_up();
  if (has_given_up && !was_given_up_) emit_line(out, "Map Rotation Stopped");
  was_given_up_ = has_given_up;
  if (reported_map_ == &rotation_.next()) return;
  reported_map_ = &rotation_.next();
  emit_line(out, std::string("Next Map ") + reported_map_->map.id);
}

void RoundSupervisor::emit_idle_if_ready(std::ostream& out) {
  const bool is_world_gone =
      !world_process_.running() && world_process_.state() == WorldProcessState::kIdle;
  if (!awaiting_idle_ || !is_world_gone) return;
  if (round_host_.match().phase() == Phase::kCompleted) {
    round_host_.return_to_lobby(round_host_.match().generation());
  }
  if (round_host_.match().phase() == Phase::kLobby) {
    awaiting_idle_ = false;
    emit_line(out, "World Idle");
  }
}

void RoundSupervisor::shutdown(sdlfe::EnetTransport& transport) {
  // Told before the cleanup, which can wait a few seconds for the child.
  if (is_round_running()) {
    transport.send_round_ended(round_host_.match().generation(),
                               znet::DedicatedRoundEnd::kServerStopping, final_scores());
  }
  world_process_.cleanup();
  round_host_.reset_host();
  awaiting_idle_ = false;
}

}  // namespace mw3server
