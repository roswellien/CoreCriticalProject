#include <algorithm>
#include <array>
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
#include "server/server_settings.h"
#ifdef MW3_DEDICATED_WORLD_DEV
#include "server/world_check.h"
#endif

namespace {

using mw3server::is_valid_unicast_ipv4;
using mw3server::kMaxMaxPlayers;
using mw3server::kMinMaxPlayers;
using mw3server::parse_strict_uint;
using mw3server::ServerSettings;

constexpr uint32_t kServiceTimeoutMs = 10;
constexpr int kMaxPacketsPerTick = 64;

volatile std::sig_atomic_t stop_requested = 0;

void handle_stop_signal(int /*signal_number*/) {
  stop_requested = 1;
}

void print_usage(std::ostream& out, const char* program_name) {
  const ServerSettings defaults;
  out << "Usage:\n"
      << "  " << program_name
      << " [--config FILE] [--bind IPV4] [--port PORT] [--max-players LIMIT]\n"
      << "  " << program_name << " --check-config FILE\n"
      << "  " << program_name << " --check-content DIR\n"
      << "Options:\n"
      << "  --config FILE        Settings file (TOML); other options here take precedence\n"
      << "  --check-config FILE  Only check a settings file (exclusive)\n"
      << "  --bind IPV4          Unicast IPv4 address (default: " << defaults.address << ")\n"
      << "  --port PORT          UDP port 1..65535 (default: " << defaults.port << ")\n"
      << "  --max-players LIMIT  Player limit " << kMinMaxPlayers << ".." << kMaxMaxPlayers
      << " (default: " << defaults.max_players << ")\n"
      << "  --check-content DIR  Offline stock reader presence check (exclusive)\n"
      << "  --help               Show this help text\n";
#ifdef MW3_DEDICATED_WORLD_DEV
  out << "Rounds, for development on this computer only:\n"
      << "  --world-check DIR    Rounds with the game files in DIR; needs --bind 127.0.0.1\n"
      << "                       and --max-players 2. Commands on stdin: load, unload,\n"
      << "                       maps (shows the rotation), map ID (the next one)\n"
      << "  --test-pilots        Allows --max-players up to " << kMaxMaxPlayers
      << ", for test programs: the\n"
      << "                       game itself can only play rounds with 2 yet\n"
      << "  --kill-limit KILLS   1, 5, 10, 20, 40 or unlimited (default: 5)\n"
      << "  --time-limit MINUTES 5, 10, 20, 30 or unlimited (default: 10)\n"
      << "  --no-respawn         A destroyed mech stays a wreck\n"
      << "  --manual-start       No start timer: only the command load starts a round\n";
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

struct ServerConfig {
  ServerSettings settings;
  bool show_help = false;
  bool check_content = false;
  std::string check_content_dir;
  bool check_config = false;
#ifdef MW3_DEDICATED_WORLD_DEV
  bool world_check = false;
  std::string world_check_root;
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

// What cannot be said of the file or the command line alone.
bool check_final_settings(const ServerSettings& settings, bool has_test_pilots,
                          std::string* error) {
  if (settings.has_round_settings) {
#ifdef MW3_DEDICATED_WORLD_DEV
    const bool has_too_many_players = settings.max_players != 2 && !has_test_pilots;
    if (settings.address != "127.0.0.1" || has_too_many_players) {
      *error = "Rounds, and so [start], [rules], [mechs] and [maps], only work with address "
               "127.0.0.1 and max_players 2 yet";
      return false;
    }
#else
    static_cast<void>(has_test_pilots);
    *error = "This server cannot run rounds, so [start], [rules], [mechs] and [maps] have no "
             "effect";
    return false;
#endif
  }
  if (settings.start.min_players > settings.max_players) {
    *error = "min_players must not be above max_players";
    return false;
  }
  return true;
}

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

  // The file first, so that every other option takes precedence over it.
  const std::string_view first_option = argc >= 2 ? argv[1] : "";
  const bool only_checks_config = first_option == "--check-config";
  if (only_checks_config && argc != 3) {
    *error = "--check-config needs a file and cannot be combined with other options";
    return false;
  }
  int first_other_option = 1;
  if (only_checks_config || first_option == "--config") {
    if (argc < 3) {
      *error = "Missing value for option: --config";
      return false;
    }
    if (!mw3server::read_settings_file(argv[2], &config->settings, error)) return false;
    config->check_config = only_checks_config;
    if (only_checks_config) return check_final_settings(config->settings, false, error);
    first_other_option = 3;
  }

  bool bind_set = false;
  bool port_set = false;
  bool max_players_set = false;
#ifdef MW3_DEDICATED_WORLD_DEV
  bool world_check_set = false;
  bool kill_limit_set = false;
  bool time_limit_set = false;
  bool no_respawn_set = false;
  bool manual_start_set = false;
#endif
  bool test_pilots_set = false;

  for (int i = first_other_option; i < argc; i += 2) {
    const std::string_view option(argv[i]);
#ifdef MW3_DEDICATED_WORLD_DEV
    bool* valueless_option = nullptr;
    if (option == "--no-respawn") valueless_option = &no_respawn_set;
    if (option == "--manual-start") valueless_option = &manual_start_set;
    if (option == "--test-pilots") valueless_option = &test_pilots_set;
    if (valueless_option != nullptr) {
      if (*valueless_option) {
        *error = "Duplicate option: " + std::string(option);
        return false;
      }
      *valueless_option = true;
      --i;
      continue;
    }
#endif
    if (option == "--help") {
      *error = "--help cannot be combined with other options";
      return false;
    }
    if (option == "--config") {
      *error = "--config must be the first option";
      return false;
    }
    if (option == "--check-content" || option == "--check-config") {
      *error = std::string(option) + " cannot be combined with other options";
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
      config->settings.address = std::string(value);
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
      config->settings.port = static_cast<uint16_t>(parsed_port);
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
      config->settings.max_players = parsed_limit;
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
      if (!parse_stock_limit(value, mech3::kStockKillsLimits, &config->settings.rules.kill_limit)) {
        *error = "Invalid kill limit (1, 5, 10, 20, 40 or unlimited): " + std::string(value);
        return false;
      }
      kill_limit_set = true;
    } else if (option == "--time-limit") {
      if (time_limit_set) {
        *error = "Duplicate option: --time-limit";
        return false;
      }
      if (!parse_stock_limit(value, mech3::kStockTimeLimitsMinutes,
                             &config->settings.rules.minutes)) {
        *error = "Invalid time limit in minutes (5, 10, 20, 30 or unlimited): " +
                 std::string(value);
        return false;
      }
      time_limit_set = true;
    }
#endif
  }

  const ServerSettings& settings = config->settings;
#ifdef MW3_DEDICATED_WORLD_DEV
  if (no_respawn_set) config->settings.rules.has_respawn = false;
  if (manual_start_set) config->settings.starts_automatically = false;
  const bool has_round_options =
      kill_limit_set || time_limit_set || no_respawn_set || manual_start_set || test_pilots_set;
  if (has_round_options && !config->world_check) {
    *error = "--kill-limit, --time-limit, --no-respawn, --manual-start and --test-pilots require "
             "--world-check";
    return false;
  }
  if (settings.has_round_settings && !config->world_check) {
    *error = "[start], [rules], [mechs] and [maps] in the settings file require --world-check";
    return false;
  }
  if (config->world_check) {
    const bool names_address = bind_set || settings.has_address;
    if (!names_address || settings.address != "127.0.0.1") {
      *error = "--world-check requires explicit --bind 127.0.0.1";
      return false;
    }
    const bool names_max_players = max_players_set || settings.has_max_players;
    if (!names_max_players || (settings.max_players != 2 && !test_pilots_set)) {
      *error = "--world-check requires explicit --max-players 2";
      return false;
    }
  }
#endif
  return check_final_settings(settings, test_pilots_set, error);
}

}  // namespace

int main(int argc, char* argv[]) {
  ServerConfig config;
  const ServerSettings& settings = config.settings;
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
  if (config.check_config) {
    std::cout << "Settings OK\n" << std::flush;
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
    world_check =
        mw3server::WorldCheckSupervisor::create(config.world_check_root, settings, &error);
    if (!world_check) {
      std::cerr << error << "\n";
      return 1;
    }
    const std::string warning =
        mw3server::crowded_maps_warning(settings.rotation, settings.max_players);
    if (!warning.empty()) std::cerr << "Warning: " << warning << "\n";
  }
#endif

  // Ordinary hosting requires no local content root and reports simulation
  // unavailable (an unconfigured host has no evidence that files are missing).
  mw3server::MatchEligibilityInput host_eligibility_input;
  host_eligibility_input.map_world_key = mech3::kStockMpMaps[0].world_key;
  host_eligibility_input.max_players = settings.max_players;
  host_eligibility_input.requirements_compatible = true;
  host_eligibility_input.stock_inputs_present = true;
  const mw3server::MatchEligibilityDecision host_decision =
      mw3server::evaluate_match_eligibility(host_eligibility_input);

  sdlfe::NetOptions options;
  options.bind = settings.address;
  options.port = settings.port;
  options.discovery_port = -1;
  options.dedicated_match_reason = map_eligibility_to_wire_reason(host_decision.cause);
#ifdef MW3_DEDICATED_WORLD_DEV
  options.dedicated_rounds = config.world_check;
  options.dedicated_mech_rules = settings.mech_rules;
  options.dedicated_late_join = settings.has_late_join;
#endif

  sdlfe::EnetTransport server(options);
  if (!server.ok() || server.port() != settings.port) {
    std::cerr << "Failed to bind " << settings.address << ":" << settings.port << "\n";
    return 1;
  }

  znet::SessionDesc desc;
  desc.name = settings.name;
  desc.max_players = settings.max_players;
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

  std::cout << "Listening " << settings.address << ":" << settings.port << " 0/"
            << settings.max_players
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
        std::cout << "Players " << occupancy << "/" << settings.max_players << "\n" << std::flush;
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
