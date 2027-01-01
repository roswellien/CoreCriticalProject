#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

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

namespace {

constexpr uint32_t kServiceTimeoutMs = 10;
constexpr int kMaxPacketsPerTick = 64;
constexpr std::chrono::seconds kMaxPeerLifetime{400};
constexpr std::chrono::seconds kMaxAnswerWait{5};
constexpr std::chrono::seconds kMaxStallLifetime{90};
constexpr size_t kMaxCommandLineBytes = 1024;  // the largest mech takes 932
constexpr size_t kMaxCommandReadBytesPerTick = 256;

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_stop_signal(int /*signal_number*/) {
  g_stop_requested = 1;
}

void install_signal_handlers() {
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);
#ifdef SIGBREAK
  std::signal(SIGBREAK, handle_stop_signal);
#endif
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif
}

bool parse_strict_port(std::string_view text, uint16_t* out) {
  if (text.empty()) return false;
  if (text.size() > 1 && text[0] == '0') return false;
  for (char ch : text) {
    if (ch < '0' || ch > '9') return false;
  }
  uint32_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end || value < 1 || value > 65535) return false;
  *out = static_cast<uint16_t>(value);
  return true;
}

// Writes the current process ID to a new regular file in the current working
// directory without following links or overwriting an existing file.
void write_pid_file_if_safe(const char* filename) {
  char pid_text[32] = {};
#if defined(_WIN32)
  const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());
  const int len = std::snprintf(pid_text, sizeof(pid_text), "%lu\n", pid);
  if (len <= 0) return;

  const HANDLE handle =
      ::CreateFileA(filename, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  ::WriteFile(handle, pid_text, static_cast<DWORD>(len), &written, nullptr);
  ::CloseHandle(handle);
#else
  const unsigned long pid = static_cast<unsigned long>(::getpid());
  const int len = std::snprintf(pid_text, sizeof(pid_text), "%lu\n", pid);
  if (len <= 0) return;

  const int fd = ::open(filename, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  const ssize_t written = ::write(fd, pid_text, static_cast<size_t>(len));
  (void)written;
  ::close(fd);
#endif
}

// Substitute sibling fixture for isolated tests: holds loading with zero stdout
// output and ignores stdin EOF so the parent must exercise forced termination.
// Strictly bounded in duration and never reports success.
int run_stall_fixture() {
  write_pid_file_if_safe("stall_child.pid");
  const auto deadline = std::chrono::steady_clock::now() + kMaxStallLifetime;
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return 1;
}

class OptionalPipeCommandReader {
 public:
  void init() {
#if defined(_WIN32)
    const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
    if (stdin_handle != nullptr && stdin_handle != INVALID_HANDLE_VALUE &&
        ::GetFileType(stdin_handle) == FILE_TYPE_PIPE) {
      active_ = true;
    }
#else
    struct stat st {};
    if (::fstat(STDIN_FILENO, &st) == 0 && S_ISFIFO(st.st_mode)) {
      const int flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
      if (flags >= 0 && ::fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) == 0) {
        active_ = true;
      }
    }
#endif
  }

  // Reads what the harness has written. False once the pipe is closed, which
  // also means leave.
  bool read_commands(std::deque<std::string>* commands) {
    if (!active_) return true;

    char buf[kMaxCommandReadBytesPerTick] = {};
    size_t bytes_read = 0;
#if defined(_WIN32)
    const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD available = 0;
    if (!::PeekNamedPipe(stdin_handle, nullptr, 0, nullptr, &available, nullptr)) {
      return false;
    }
    if (available == 0) {
      return true;
    }
    const DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, sizeof(buf)));
    DWORD actual = 0;
    if (!::ReadFile(stdin_handle, buf, to_read, &actual, nullptr) || actual == 0) {
      return false;
    }
    bytes_read = static_cast<size_t>(actual);
#else
    const ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
    if (n == 0) {
      return false;
    }
    if (n < 0) {
      return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
    bytes_read = static_cast<size_t>(n);
#endif

    for (size_t i = 0; i < bytes_read; ++i) {
      const char ch = buf[i];
      if (ch == '\n') {
        if (!discarding_) {
          if (!line_.empty() && line_.back() == '\r') {
            line_.pop_back();
          }
          commands->push_back(line_);
        }
        line_.clear();
        discarding_ = false;
        continue;
      }
      if (discarding_) continue;
      if (line_.size() >= kMaxCommandLineBytes) {
        discarding_ = true;
        line_.clear();
        continue;
      }
      line_.push_back(ch);
    }
    return true;
  }

 private:
  bool active_ = false;
  bool discarding_ = false;
  std::string line_;
};

// Prints each change of the round once. The transport keeps only the latest
// status, so a load that ends within one tick shows as both lines.
class RoundReporter {
 public:
  void report(const znet::DedicatedRoundStatus& status) {
    // No round yet, or a lost session, which forgets the round.
    if (status.phase == znet::DedicatedRoundPhase::kNone) return;
    const znet::DedicatedRoundLoad& load = status.load;
    if (load.generation != generation_) {
      generation_ = load.generation;
      phase_ = znet::DedicatedRoundPhase::kLoading;
      std::cout << "Round Load " << generation_ << " " << load.map_key;
      for (uint32_t pilot_id : load.pilot_ids) {
        if (pilot_id != 0) std::cout << " " << pilot_id;
      }
      std::cout << "\n" << std::flush;
    }
    if (status.phase == phase_) return;
    phase_ = status.phase;
    if (phase_ == znet::DedicatedRoundPhase::kActive) {
      std::cout << "Round Active " << generation_ << "\n" << std::flush;
    } else if (phase_ == znet::DedicatedRoundPhase::kEnded) {
      std::cout << "Round Ended " << generation_ << " "
                << static_cast<unsigned>(status.end_reason) << "\n"
                << std::flush;
    }
  }

 private:
  uint64_t generation_ = 0;
  znet::DedicatedRoundPhase phase_ = znet::DedicatedRoundPhase::kNone;
};

// Steers the pilot's mech as the harness says, one step after the other, as the
// game's simulation would.
class ScriptedPilot {
 public:
  using Clock = std::chrono::steady_clock;

  // "drive THROTTLE TURN [CROUCH]", each from -1 to 1
  void drive(const std::string& arguments) {
    float throttle = 0.0f, turn = 0.0f;
    int crouch = 0;
    std::istringstream words(arguments);
    words >> throttle >> turn >> crouch;
    controls_.throttle = znet::DedicatedControls::axis_from(throttle);
    controls_.turn = znet::DedicatedControls::axis_from(turn);
    controls_.is_crouched = crouch != 0;
    is_driving_ = true;
  }
  // The first weapon of the mech, again and again, from now on. All of them at once
  // would make it so hot that it shuts itself down.
  void fire() {
    controls_.is_trigger_down = true;
    controls_.fire_mode = znet::FireMode::kGroup;
    controls_.selected_weapons = 1;
    is_driving_ = true;
  }
  // The power key, once
  void toggle_power() {
    ++controls_.presses[static_cast<size_t>(znet::PilotCommand::kTogglePower)];
    is_driving_ = true;
  }
  // Walks to the nearest other mech, however far away it is, and shoots at it until told
  // otherwise. With the walls of the map in between it may never arrive.
  void hunt() { is_hunting_ = is_driving_ = true; }
  // Fires everything on and on, and overrides each shutdown until the heat destroys
  // the mech.
  void overheat() { is_overheating_ = is_driving_ = true; }
  // A cheater's game: this many steps in the time of one.
  void hurry(int factor) { steps_at_once_ = std::clamp(factor, 1, 1000); }
  // Sends nothing more, on a connection that still works.
  void let_go() { is_driving_ = false; }

  void update(sdlfe::EnetTransport* client, const znet::DedicatedWorldState& newest_state) {
    const Clock::time_point now = Clock::now();
    if (!is_driving_ || now < next_step_) return;
    if (is_overheating_) {
      controls_.is_trigger_down = true;
      controls_.fire_mode = znet::FireMode::kGroup;
      controls_.selected_weapons = 0xffff;
      ++controls_.presses[static_cast<size_t>(znet::PilotCommand::kOverrideShutdown)];
    }
    if (is_hunting_) steer_to_nearest_mech(newest_state, client->local_player_id());
    for (int i = 0; i < steps_at_once_; ++i) client->send_controls(controls_);
    constexpr Clock::duration kStepTime =
        std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) /
        znet::kDedicatedStepsPerSecond;
    const bool is_far_behind = now - next_step_ > kStepTime * 5;
    next_step_ = (is_far_behind ? now : next_step_) + kStepTime;
  }

 private:
  static float distance_between(const znet::DedicatedMechState& one,
                                const znet::DedicatedMechState& other) {
    return std::hypot(other.position[0] - one.position[0], other.position[2] - one.position[2]);
  }

  void steer_to_nearest_mech(const znet::DedicatedWorldState& state, uint32_t own_id) {
    const auto is_own = [own_id](const znet::DedicatedMechState& mech) {
      return mech.pilot_id == own_id;
    };
    const auto own_mech = std::find_if(state.mechs.begin(), state.mechs.end(), is_own);
    if (own_mech == state.mechs.end() || state.step == 0) return;  // nothing heard yet
    const znet::DedicatedMechState& own = *own_mech;
    const size_t own_place = static_cast<size_t>(own_mech - state.mechs.begin());
    const znet::DedicatedMechState* nearest = nullptr;
    for (const znet::DedicatedMechState& mech : state.mechs) {
      if (mech.pilot_id == 0 || is_own(mech) || mech.destroyed_by != znet::kNoPlace) continue;
      const bool is_nearer =
          nearest == nullptr || distance_between(own, mech) < distance_between(own, *nearest);
      if (is_nearer) nearest = &mech;
    }
    if (nearest == nullptr) {
      controls_.throttle = controls_.turn = 0;
      controls_.is_trigger_down = false;
      return;
    }
    const znet::DedicatedMechState& other = *nearest;
    controls_.target_place = static_cast<uint8_t>(nearest - state.mechs.data());

    const float to_x = other.position[0] - own.position[0];
    const float to_z = other.position[2] - own.position[2];
    const float distance = distance_between(own, other);
    // At yaw 0 a mech looks along -z, and it turns left as the yaw grows.
    const float yaw = 2.0f * std::atan2(own.facing_y, own.facing_w);
    const float wanted_yaw = std::atan2(-to_x, -to_z);
    const float to_turn = std::remainder(wanted_yaw - yaw, 6.2831853f);

    constexpr float kFightingDistance = 60.0f;   // metres
    constexpr float kShootingDistance = 250.0f;  // the reach of a medium laser
    constexpr float kTorsoHeight = 7.0f;
    controls_.throttle = znet::DedicatedControls::axis_from(
        distance > kFightingDistance && std::fabs(to_turn) < 1.0f ? 1.0f : 0.0f);
    controls_.turn =
        znet::DedicatedControls::axis_from(std::clamp(2.0f * to_turn, -1.0f, 1.0f));
    controls_.has_aim = true;
    controls_.aim = {other.position[0], other.position[1] + kTorsoHeight, other.position[2]};
    controls_.fire_mode = znet::FireMode::kGroup;
    controls_.selected_weapons = 0xffff;
    // All weapons at once, so it has to cool down in between or it blows itself up.
    const bool is_cool = state.cockpits[own_place].heat < 0.4f;
    controls_.is_trigger_down = is_cool && distance < kShootingDistance;
  }

  znet::DedicatedControls controls_;
  bool is_driving_ = false;
  bool is_hunting_ = false;
  bool is_overheating_ = false;
  int steps_at_once_ = 1;
  Clock::time_point next_step_{};
};

// "State STEP", then for each mech: pilot, controls step, x, y, z, facing w, facing y,
// torso yaw, crouched. Enough digits to compare floats exactly.
void print_state(const znet::DedicatedWorldState& state) {
  std::printf("State %u", static_cast<unsigned>(state.step));
  for (const znet::DedicatedMechState& mech : state.mechs) {
    if (mech.pilot_id == 0) continue;
    std::printf(" %u %u", static_cast<unsigned>(mech.pilot_id),
                static_cast<unsigned>(mech.controls_step));
    for (float value : {mech.position[0], mech.position[1], mech.position[2], mech.facing_w,
                        mech.facing_y, mech.torso_yaw}) {
      std::printf(" %.9g", static_cast<double>(value));
    }
    std::printf(" %d", mech.is_crouched ? 1 : 0);
  }
  std::printf("\n");
  std::fflush(stdout);
}

// "Combat", then for each mech: pilot, shots of all weapons, shut down, rounds and
// charges left in all its weapons. Those are known only of the pilot's own mech.
void print_combat(const znet::DedicatedWorldState& state) {
  std::printf("Combat");
  for (size_t i = 0; i < state.mechs.size(); ++i) {
    const znet::DedicatedMechState& mech = state.mechs[i];
    if (mech.pilot_id == 0) continue;
    int shots = 0;
    for (const uint8_t count : mech.shots) shots += count;
    int ammunition = 0;
    for (const int16_t left : state.cockpits[i].ammo) ammunition += left;
    std::printf(" %u %d %d %d", static_cast<unsigned>(mech.pilot_id), shots,
                mech.is_powered_down ? 1 : 0, ammunition);
  }
  std::printf("\n");
  std::fflush(stdout);
}

// "Score LIMIT STEPS_LEFT", then for each mech: pilot, kills, suicides, how often it
// has come back, destroyed.
void print_score(const znet::DedicatedWorldState& state) {
  const znet::DedicatedScoreboard& board = state.board;
  std::printf("Score %u %u", static_cast<unsigned>(board.limit_reached),
              static_cast<unsigned>(board.steps_left));
  for (size_t i = 0; i < state.mechs.size(); ++i) {
    const znet::DedicatedMechState& mech = state.mechs[i];
    if (mech.pilot_id == 0) continue;
    std::printf(" %u %u %u %u %d", static_cast<unsigned>(mech.pilot_id),
                static_cast<unsigned>(board.scores[i].kills),
                static_cast<unsigned>(board.scores[i].suicides),
                static_cast<unsigned>(mech.respawns), mech.destroyed_by != znet::kNoPlace ? 1 : 0);
  }
  std::printf("\n");
  std::fflush(stdout);
}

// "Final", then pilot, kills and suicides of each pilot
void print_final_scores(const znet::DedicatedFinalScores& scores) {
  std::printf("Final");
  for (const znet::DedicatedFinalScore& line : scores) {
    if (line.pilot_id == 0) continue;
    std::printf(" %u %u %u", static_cast<unsigned>(line.pilot_id),
                static_cast<unsigned>(line.score.kills),
                static_cast<unsigned>(line.score.suicides));
  }
  std::printf("\n");
  std::fflush(stdout);
}

// "Lobby MIN_PLAYERS TIMER_RUNS MS_LEFT", then pilot and activity of each player
void print_lobby(const znet::DedicatedLobbyState& lobby) {
  std::printf("Lobby %u %d %u", static_cast<unsigned>(lobby.min_players),
              lobby.is_timer_running ? 1 : 0, static_cast<unsigned>(lobby.ms_left));
  for (const znet::DedicatedLobbyPlayer& player : lobby.players) {
    std::printf(" %u %d", static_cast<unsigned>(player.pilot_id),
                static_cast<int>(player.activity));
  }
  std::printf("\n");
  std::fflush(stdout);
}

// "Loads", then pilot, stage and percent of each pilot's load
void print_pilot_loads(const std::vector<znet::DedicatedPilotLoad>& loads) {
  std::printf("Loads");
  for (const znet::DedicatedPilotLoad& load : loads) {
    std::printf(" %u %u %u", static_cast<unsigned>(load.pilot_id),
                static_cast<unsigned>(load.stage), static_cast<unsigned>(load.percent));
  }
  std::printf("\n");
  std::fflush(stdout);
}

template <typename Bytes>
std::string to_hex(const Bytes& bytes) {
  std::string text;
  for (const uint8_t byte : bytes) {
    char digits[3] = {};
    std::snprintf(digits, sizeof(digits), "%02x", static_cast<unsigned>(byte));
    text += digits;
  }
  return text;
}

bool parse_hex(std::string_view text, uint8_t* out, size_t size) {
  if (text.size() != size * 2) return false;
  for (size_t i = 0; i < size; ++i) {
    const char* begin = text.data() + i * 2;
    const auto [end, error] = std::from_chars(begin, begin + 2, out[i], 16);
    if (error != std::errc() || end != begin + 2) return false;
  }
  return true;
}

bool parse_loadout(std::string_view text, znet::DedicatedLoadout* out) {
  std::vector<uint8_t> bytes(text.size() / 2);
  if (!parse_hex(text, bytes.data(), bytes.size())) return false;
  znet::WireReader reader(bytes.data(), bytes.size());
  return znet::read_loadout(&reader, out) && reader.remaining() == 0;
}

// For each place its pilot, whether the mech is the pilot's own choice, and the mech.
void print_mechs(const sdlfe::EnetTransport& client) {
  std::cout << "Mechs";
  for (uint8_t place = 0; place < znet::kDedicatedPlaces; ++place) {
    const auto mech = client.place_mech(place);
    if (!mech) {
      std::cout << " 0 0 -";
      continue;
    }
    znet::WireWriter bytes;
    znet::write_loadout(&bytes, mech->loadout);
    std::cout << " " << mech->pilot_id << " " << mech->is_own_choice << " " << to_hex(bytes.b);
  }
  std::cout << "\n" << std::flush;
}

// Runs one scripted command; false to leave. "loaded" and "failed" are only
// the harness's words: this peer never loads a map.
bool run_command(const std::string& command, sdlfe::EnetTransport* client,
                 const znet::DedicatedWorldState& newest_state, ScriptedPilot* pilot) {
  const uint64_t generation = client->round_status().load.generation;
  if (command == "leave" || command == "quit") return false;
  if (command == "crash") {
    // Like a killed game: the server is told nothing.
    std::_Exit(3);
  } else if (command == "key") {
    std::cout << "Key " << to_hex(client->round_status().load.return_key) << "\n" << std::flush;
  } else if (command == "mechs") {
    print_mechs(*client);
  } else if (command.rfind("choose ", 0) == 0) {
    znet::DedicatedLoadout loadout;
    if (!parse_loadout(command.substr(7), &loadout)) {
      std::cout << "Bad mech\n" << std::flush;
      return true;
    }
    client->set_mech_choice(loadout);
  } else if (command == "state") {
    print_state(newest_state);
  } else if (command == "combat") {
    print_combat(newest_state);
  } else if (command == "score") {
    print_score(newest_state);
  } else if (command == "final") {
    print_final_scores(client->round_status().final_scores);
  } else if (command == "ready" || command == "not ready") {
    client->set_ready(command == "ready");
  } else if (command == "map") {
    std::cout << "Map " << client->lobby_state().next_map_key << "\n" << std::flush;
  } else if (command == "begun") {
    std::cout << "Begun " << client->round_status().has_begun << "\n" << std::flush;
  } else if (command == "lobby") {
    print_lobby(client->lobby_state());
  } else if (command == "loads") {
    print_pilot_loads(client->round_status().pilot_loads);
  } else if (command == "hunt") {
    pilot->hunt();
  } else if (command == "overheat") {
    pilot->overheat();
  } else if (command == "fire") {
    pilot->fire();
  } else if (command == "toggle power") {
    pilot->toggle_power();
  } else if (command.rfind("drive ", 0) == 0) {
    pilot->drive(command.substr(6));
  } else if (command.rfind("hurry ", 0) == 0) {
    pilot->hurry(std::atoi(command.c_str() + 6));
  } else if (command == "let go") {
    pilot->let_go();
  } else if (command == "loaded") {
    client->send_load_result(generation, znet::DedicatedLoadOutcome::kLoaded);
  } else if (command == "failed") {
    client->send_load_result(generation, znet::DedicatedLoadOutcome::kLoadFailed);
  } else if (command.rfind("silent ", 0) == 0) {
    // Like a frozen or dead game: no network at all.
    const int seconds = std::atoi(command.c_str() + 7);
    std::this_thread::sleep_for(std::chrono::seconds(std::clamp(seconds, 1, 60)));
  } else if (command.rfind("loading ", 0) == 0) {
    // Like the game in a long map load: it only answers the network, now and then.
    const int seconds = std::clamp(std::atoi(command.c_str() + 8), 1, 60);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
      client->answer_while_loading_round(50);
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  }
  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  // mw3server starts its world with such an option, whatever the pipe's version is.
  if (argc == 2 && std::string_view(argv[1]).rfind("--pipe-", 0) == 0) {
    return run_stall_fixture();
  }

  // "v1" makes this a released client, which knows no round messages.
  // A return key instead puts the pilot back into the running round, and a mech is the
  // one that the pilot brings.
  const bool is_old_client = argc == 4 && std::string_view(argv[3]) == "v1";
  znet::DedicatedReturnKey return_key = {};
  const bool is_returning = argc == 4 && parse_hex(argv[3], return_key.data(), return_key.size());
  znet::DedicatedLoadout own_mech;
  const bool has_own_mech = argc == 4 && !is_returning && parse_loadout(argv[3], &own_mech);
  const bool has_good_arguments = argc == 3 || is_old_client || is_returning || has_own_mech;
  if (!has_good_arguments || argv[1] == nullptr || argv[2] == nullptr) {
    std::cerr << "Usage: server_world_peer [ADDRESS:]PORT NAME [v1 | RETURN_KEY | MECH]\n";
    return 1;
  }

  const std::string_view server(argv[1]);
  const size_t colon = server.find(':');
  const bool has_address = colon != std::string_view::npos;
  const std::string server_address(has_address ? server.substr(0, colon) : "127.0.0.1");
  uint16_t port = 0;
  if (!parse_strict_port(has_address ? server.substr(colon + 1) : server, &port)) {
    std::cerr << "Invalid port: " << argv[1] << "\n";
    return 1;
  }

  const std::string name(argv[2]);
  if (name.empty() || name.size() > 63) {
    std::cerr << "Invalid player name\n";
    return 1;
  }

  install_signal_handlers();

  sdlfe::NetOptions options;
  options.bind = "127.0.0.1";
  options.port = 0;
  options.discovery_port = -1;
  options.dedicated_client = true;
  options.dedicated_rounds = !is_old_client;

  sdlfe::EnetTransport client(options);
  if (!client.ok()) {
    std::cerr << "Failed to initialize loopback client transport\n";
    return 1;
  }

  if (has_own_mech) client.set_mech_choice(own_mech);

  const std::string address = server_address + ":" + std::to_string(port);
  const bool has_joined = is_returning ? client.rejoin(address, return_key) : client.join(address);
  if (!has_joined) {
    if (client.last_refusal() == znet::RefusalReason::kFull) {
      std::cout << "Full\n" << std::flush;
      client.close();
      return 0;
    }
    std::cerr << "Failed to join (" << static_cast<unsigned>(client.last_refusal()) << ")\n";
    client.close();
    return 1;
  }

  const uint32_t player_id = client.create_player(name, name);
  if (player_id == 0) {
    if (client.last_refusal() == znet::RefusalReason::kFull) {
      std::cout << "Full\n" << std::flush;
      client.close();
      return 0;
    }
    std::cerr << "Failed to create player (" << static_cast<unsigned>(client.last_refusal())
              << ")\n";
    client.close();
    return 1;
  }

  // "Joined" also promises that the server knows this client's match protocol,
  // so a load right after it is judged on the answer.
  const auto answer_deadline = std::chrono::steady_clock::now() + kMaxAnswerWait;
  while (!client.match_availability().answered) {
    if (std::chrono::steady_clock::now() >= answer_deadline) {
      std::cerr << "No match availability answer\n";
      client.close();
      return 1;
    }
    client.service(kServiceTimeoutMs);
  }
  std::cout << "Joined " << player_id << "\n" << std::flush;

  OptionalPipeCommandReader command_reader;
  command_reader.init();

  const auto deadline = std::chrono::steady_clock::now() + kMaxPeerLifetime;
  std::deque<std::string> commands;
  RoundReporter round_reporter;
  ScriptedPilot pilot;
  znet::DedicatedWorldState newest_state;
  bool session_lost = false;
  bool leaving = false;
  while (!g_stop_requested && !session_lost && !leaving &&
         std::chrono::steady_clock::now() < deadline) {
    client.service(kServiceTimeoutMs);
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
      znet::Packet packet;
      if (!client.receive(&packet)) break;
      if (packet.from == 0 && packet.sys.kind == znet::kSysSessionLost) {
        session_lost = true;
        break;
      }
    }
    round_reporter.report(client.round_status());
    pilot.update(&client, newest_state);
    client.receive_world_state(&newest_state);
    leaving = !command_reader.read_commands(&commands);
    while (!leaving && !commands.empty()) {
      leaving = !run_command(commands.front(), &client, newest_state, &pilot);
      commands.pop_front();
    }
  }

  if (!session_lost) {
    client.destroy_player(player_id);
    client.service(20);
  }
  client.close();
  return 0;
}
