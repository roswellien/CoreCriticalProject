#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "frontend/sdl/net_enet.h"
#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_rules.h"
#include "server/lobby_start.h"
#include "server/map_rotation.h"
#include "server/round_host.h"

namespace mw3server {

constexpr uint32_t kMinMaxPlayers = 2;
constexpr uint32_t kMaxMaxPlayers = 8;

// What an operator can set, in a TOML file or on the command line. The defaults
// are those of a server without either.
struct ServerSettings {
  std::string address = "127.0.0.1";
  uint16_t port = sdlfe::kDefaultPort;
  std::string name = "MW3 Server";
  uint32_t max_players = 2;

  // Off: only the operator's "load" starts a round.
  bool starts_automatically = true;
  // Whether a new player gets into a running round at once, or waits for the next one.
  bool has_late_join = true;
  StartSettings start;
  LoadPatience load_patience;
  znet::DedicatedRules rules;
  znet::DedicatedMechRules mech_rules;
  RotationSettings rotation;
  // Leaves out the maps that are recommended for fewer players than are there.
  bool fits_maps_to_players = false;

  // What was named and not left at its default.
  bool has_address = false;
  bool has_max_players = false;
  bool has_round_settings = false;  // anything in [start], [rules], [mechs] or [maps]
};

// Reads a settings file's text. What it does not name keeps its value. Anything
// wrong or unknown is an error, with its line if it is about one setting: one that
// has no effect must not go unnoticed. The caller compares min_players with
// max_players, which the command line may still change. On an error, `settings` is unchanged.
bool parse_settings(std::string_view toml_text, ServerSettings* settings, std::string* error);
bool read_settings_file(const std::string& path, ServerSettings* settings, std::string* error);

// Digits only, without a leading zero.
bool parse_strict_uint(std::string_view text, uint32_t low, uint32_t high, uint32_t* out);
// Accepts dotted-decimal unicast IPv4 (including loopback and private LAN
// ranges) and rejects wildcard/0-network, multicast, reserved/broadcast, DNS
// names, and leading zeros.
bool is_valid_unicast_ipv4(std::string_view text);

}  // namespace mw3server
