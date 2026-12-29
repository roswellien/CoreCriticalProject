#include <algorithm>
#include <array>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

#include "frontend/sdl/net_enet.h"
#include "mech3/mp_stock.h"
#include "mech3/mp_version.h"
#include "server/preflight.h"
#ifdef MW3_DEDICATED_WORLD_DEV
#include "server/world_check.h"
#endif

namespace {

constexpr const char* kDefaultBind = "127.0.0.1";
constexpr uint16_t kDefaultPort = sdlfe::kDefaultPort;
constexpr uint32_t kDefaultMaxPlayers = 2;
constexpr uint32_t kMinMaxPlayers = 2;
constexpr uint32_t kMaxMaxPlayers = 8;
constexpr uint32_t kServiceTimeoutMs = 10;
constexpr int kMaxPacketsPerTick = 64;

volatile std::sig_atomic_t stop_requested = 0;

void handle_stop_signal(int /*signal_number*/) {
  stop_requested = 1;
}

void print_usage(std::ostream& out, const char* program_name) {
  out << "Usage:\n"
      << "  " << program_name << " [--bind IPV4] [--port PORT] [--max-players LIMIT]\n"
      << "  " << program_name << " --check-content DIR\n"
      << "Options:\n"
      << "  --bind IPV4          Unicast IPv4 address (default: " << kDefaultBind << ")\n"
      << "  --port PORT          UDP port 1..65535 (default: " << kDefaultPort << ")\n"
      << "  --max-players LIMIT  Player limit " << kMinMaxPlayers << ".." << kMaxMaxPlayers
      << " (default: " << kDefaultMaxPlayers << ")\n"
      << "  --check-content DIR  Offline stock reader presence check (exclusive)\n"
      << "  --help               Show this help text\n";
#ifdef MW3_DEDICATED_WORLD_DEV
  out << "Rounds, for development on this computer only:\n"
      << "  --world-check DIR    Rounds with the game files in DIR; needs --bind 127.0.0.1\n"
      << "                       and --max-players 2. Commands on stdin: load, unload\n"
      << "  --kill-limit KILLS   1, 5, 10, 20, 40 or unlimited (default: 5)\n"
      << "  --time-limit MINUTES 5, 10, 20, 30 or unlimited (default: 10)\n"
      << "  --no-respawn         A destroyed mech stays a wreck\n";
#endif
}

znet::MatchAvailabilityReason map_eligibility_to_wire_reason(
    mw3server::MatchEligibilityCause cause) {
  switch (cause) {
    case mw3server::MatchEligibilityCause::kMissingInputs:
      return znet::MatchAvailabilityReason::kMissingInputs;
    case mw3server::MatchEligibilityCause::kIncompatibleRequirements:
      return znet::MatchAvailabilityReason::kIncompatibleProtocol;
    case mw3server::MatchEligibilityCause::kSimulationUnavailable:
      return znet::MatchAvailabilityReason::kSimulationUnavailable;
  }
  return znet::MatchAvailabilityReason::kSimulationUnavailable;
}

bool parse_strict_uint(std::string_view text, uint32_t low, uint32_t high, uint32_t* out) {
  if (text.empty()) return false;
  if (text.size() > 1 && text[0] == '0') return false;
  for (char ch : text) {
    if (ch < '0' || ch > '9') return false;
  }

  uint32_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end) return false;
  if (value < low || value > high) return false;

  *out = value;
  return true;
}

// Accepts dotted-decimal unicast IPv4 (including loopback and private LAN
// ranges) and rejects wildcard/0-network, multicast, reserved/broadcast, DNS
// names, and leading zeros.
bool is_valid_unicast_ipv4(std::string_view text) {
  uint32_t octets[4] = {};
  size_t start = 0;
  for (int i = 0; i < 4; ++i) {
    std::string_view part;
    if (i < 3) {
      const size_t dot = text.find('.', start);
      if (dot == std::string_view::npos) return false;
      part = text.substr(start, dot - start);
      start = dot + 1;
    } else {
      part = text.substr(start);
    }
    if (!parse_strict_uint(part, 0, 255, &octets[i])) return false;
  }

  const uint32_t first_octet = octets[0];
  if (first_octet == 0 || first_octet >= 224) return false;
  return true;
}

struct ServerConfig {
  std::string bind_ip = kDefaultBind;
  uint16_t port = kDefaultPort;
  uint32_t max_players = kDefaultMaxPlayers;
  bool show_help = false;
  bool check_content = false;
  std::string check_content_dir;
#ifdef MW3_DEDICATED_WORLD_DEV
  bool world_check = false;
  std::string world_check_root;
  znet::DedicatedRules rules;
#endif
};

#ifdef MW3_DEDICATED_WORLD_DEV
// One of the values in the original's lobby, or "unlimited".
template <size_t kCount>
bool parse_stock_limit(std::string_view text, const std::array<int32_t, kCount>& stock_limits,
                       uint8_t* out) {
  static_assert(znet::kDedicatedNoLimit == mech3::kStockUnlimitedLimit);
  if (text == "unlimited") {
    *out = znet::kDedicatedNoLimit;
    return true;
  }
  uint32_t value = 0;
  if (!parse_strict_uint(text, 1, znet::kDedicatedNoLimit - 1, &value)) return false;
  const bool is_stock = std::find(stock_limits.begin(), stock_limits.end(),
                                  static_cast<int32_t>(value)) != stock_limits.end();
  if (is_stock) *out = static_cast<uint8_t>(value);
  return is_stock;
}
#endif

bool parse_args(int argc, char* argv[], ServerConfig* config, std::string* error) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    config->show_help = true;
    return true;
  }
  if (argc >= 2 && std::string_view(argv[1]) == "--check-content") {
    if (argc == 2) {
      *error = "Missing value for option: --check-content";
      return false;
    }
    if (argc > 3) {
      *error = "--check-content cannot be combined with other options";
      return false;
    }
    const std::string_view dir(argv[2]);
    if (dir.empty()) {
      *error = "Empty directory for option: --check-content";
      return false;
    }
    config->check_content = true;
    config->check_content_dir = std::string(dir);
    return true;
  }

  bool bind_set = false;
  bool port_set = false;
  bool max_players_set = false;
#ifdef MW3_DEDICATED_WORLD_DEV
  bool world_check_set = false;
  bool kill_limit_set = false;
  bool time_limit_set = false;
#endif

  for (int i = 1; i < argc; i += 2) {
    const std::string_view option(argv[i]);
#ifdef MW3_DEDICATED_WORLD_DEV
    if (option == "--no-respawn") {
      if (!config->rules.has_respawn) {
        *error = "Duplicate option: --no-respawn";
        return false;
      }
      config->rules.has_respawn = false;
      --i;  // the only option without a value
      continue;
    }
#endif
    if (option == "--help") {
      *error = "--help cannot be combined with other options";
      return false;
    }
    if (option == "--check-content") {
      *error = "--check-content cannot be combined with other options";
      return false;
    }

    const bool is_known = option == "--bind" || option == "--port" || option == "--max-players"
#ifdef MW3_DEDICATED_WORLD_DEV
                          || option == "--world-check" || option == "--kill-limit" ||
                          option == "--time-limit"
#endif
        ;
    if (!is_known) {
      *error = "Unknown option: " + std::string(option);
      return false;
    }
    if (i + 1 >= argc) {
      *error = "Missing value for option: " + std::string(option);
      return false;
    }

    const std::string_view value(argv[i + 1]);
    if (option == "--bind") {
      if (bind_set) {
        *error = "Duplicate option: --bind";
        return false;
      }
      if (!is_valid_unicast_ipv4(value)) {
        *error = "Invalid IPv4 bind address: " + std::string(value);
        return false;
      }
      config->bind_ip = std::string(value);
      bind_set = true;
    } else if (option == "--port") {
      if (port_set) {
        *error = "Duplicate option: --port";
        return false;
      }
      uint32_t parsed_port = 0;
      if (!parse_strict_uint(value, 1, 65535, &parsed_port)) {
        *error = "Invalid UDP port: " + std::string(value);
        return false;
      }
      config->port = static_cast<uint16_t>(parsed_port);
      port_set = true;
    } else if (option == "--max-players") {
      if (max_players_set) {
        *error = "Duplicate option: --max-players";
        return false;
      }
      uint32_t parsed_limit = 0;
      if (!parse_strict_uint(value, kMinMaxPlayers, kMaxMaxPlayers, &parsed_limit)) {
        *error = "Invalid max-players limit: " + std::string(value);
        return false;
      }
      config->max_players = parsed_limit;
      max_players_set = true;
    }
#ifdef MW3_DEDICATED_WORLD_DEV
    else if (option == "--world-check") {
      if (world_check_set) {
        *error = "Duplicate option: --world-check";
        return false;
      }
      if (value.empty()) {
        *error = "Empty directory for option: --world-check";
        return false;
      }
      config->world_check = true;
      config->world_check_root = std::string(value);
      world_check_set = true;
    } else if (option == "--kill-limit") {
      if (kill_limit_set) {
        *error = "Duplicate option: --kill-limit";
        return false;
      }
      if (!parse_stock_limit(value, mech3::kStockKillsLimits, &config->rules.kill_limit)) {
        *error = "Invalid kill limit (1, 5, 10, 20, 40 or unlimited): " + std::string(value);
        return false;
      }
      kill_limit_set = true;
    } else if (option == "--time-limit") {
      if (time_limit_set) {
        *error = "Duplicate option: --time-limit";
        return false;
      }
      if (!parse_stock_limit(value, mech3::kStockTimeLimitsMinutes, &config->rules.minutes)) {
        *error = "Invalid time limit in minutes (5, 10, 20, 30 or unlimited): " +
                 std::string(value);
        return false;
      }
      time_limit_set = true;
    }
#endif
  }

#ifdef MW3_DEDICATED_WORLD_DEV
  const bool has_rules = kill_limit_set || time_limit_set || !config->rules.has_respawn;
  if (has_rules && !config->world_check) {
    *error = "--kill-limit, --time-limit and --no-respawn require --world-check";
    return false;
  }
  if (config->world_check) {
    if (!bind_set || config->bind_ip != "127.0.0.1") {
      *error = "--world-check requires explicit --bind 127.0.0.1";
      return false;
    }
    if (!max_players_set || config->max_players != 2) {
      *error = "--world-check requires explicit --max-players 2";
      return false;
    }
  }
#endif

  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  ServerConfig config;
  std::string error;
  if (!parse_args(argc, argv, &config, &error)) {
    std::cerr << error << "\n";
    return 1;
  }
  if (config.show_help) {
    const char* program_name = (argc > 0 && argv[0] != nullptr) ? argv[0] : "mw3server";
    print_usage(std::cout, program_name);
    std::cout << std::flush;
    return 0;
  }
  if (config.check_content) {
    const mw3server::ContentInspectionResult inspection =
        mw3server::inspect_stock_content(config.check_content_dir);
    std::cout << mw3server::format_content_inspection_report(inspection) << std::flush;
    return inspection.complete ? 0 : 1;
  }

#ifdef MW3_DEDICATED_WORLD_DEV
  std::unique_ptr<mw3server::WorldCheckSupervisor> world_check;
  if (config.world_check) {
    world_check = mw3server::WorldCheckSupervisor::create(config.world_check_root, config.rules,
                                                          &error);
    if (!world_check) {
      std::cerr << error << "\n";
      return 1;
    }
  }
#endif

  // Ordinary hosting requires no local content root and reports simulation
  // unavailable (an unconfigured host has no evidence that files are missing).
  mw3server::MatchEligibilityInput host_eligibility_input;
  host_eligibility_input.map_world_key = mech3::kStockMpMaps[0].world_key;
  host_eligibility_input.max_players = config.max_players;
  host_eligibility_input.requirements_compatible = true;
  host_eligibility_input.stock_inputs_present = true;
  const mw3server::MatchEligibilityDecision host_decision =
      mw3server::evaluate_match_eligibility(host_eligibility_input);

  sdlfe::NetOptions options;
  options.bind = config.bind_ip;
  options.port = config.port;
  options.discovery_port = -1;
  options.dedicated_match_reason = map_eligibility_to_wire_reason(host_decision.cause);
#ifdef MW3_DEDICATED_WORLD_DEV
  options.dedicated_rounds = config.world_check;
#endif

  sdlfe::EnetTransport server(options);
  if (!server.ok() || server.port() != config.port) {
    std::cerr << "Failed to bind " << config.bind_ip << ":" << config.port << "\n";
    return 1;
  }

  znet::SessionDesc desc;
  desc.name = "MW3 Dedicated Lobby";
  desc.max_players = config.max_players;
  desc.user[0] = 1;
  desc.user[1] = mech3::kGameVersion;
  desc.user[2] = 0;
  desc.user[3] = 1;

  if (!server.host_dedicated(desc)) {
    std::cerr << "Failed to host dedicated session\n";
    return 1;
  }

  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);
#ifdef SIGBREAK
  std::signal(SIGBREAK, handle_stop_signal);
#endif
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif

  std::cout << "Listening " << config.bind_ip << ":" << config.port << " 0/" << config.max_players
            << "\n"
            << std::flush;

  int occupancy = 0;
  while (!stop_requested) {
    server.service(kServiceTimeoutMs);
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
      znet::Packet packet;
      if (!server.receive(&packet)) break;
      if (packet.from != 0 || packet.sys.player_type != 1) continue;

      int next_occupancy = occupancy;
      if (packet.sys.kind == znet::kSysCreatePlayerOrGroup) {
        ++next_occupancy;
      } else if (packet.sys.kind == znet::kSysDestroyPlayerOrGroup) {
        if (next_occupancy > 0) --next_occupancy;
      }

      if (next_occupancy != occupancy) {
        occupancy = next_occupancy;
        std::cout << "Players " << occupancy << "/" << config.max_players << "\n" << std::flush;
      }
    }
#ifdef MW3_DEDICATED_WORLD_DEV
    if (world_check && !world_check->tick(server, std::cout)) {
      break;
    }
#endif
  }

#ifdef MW3_DEDICATED_WORLD_DEV
  if (world_check) {
    world_check->shutdown(server);
  }
#endif
  server.close();
  return 0;
}
