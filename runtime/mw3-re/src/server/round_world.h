#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "gamez/znetwork/dedicated_motion.h"

namespace mech3 {
struct Mech;
}  // namespace mech3

namespace mw3server {

// Typed outcomes for loading a headless dedicated round world.
enum class WorldResult : uint8_t {
  kOk = 0,
  kAlreadyLoaded,
  kInvalidRoster,
  kInvalidGameDir,
  kInvalidScratchDir,
  kMissingContent,
  kEngineInitFailed,
  kMissionLoadFailed,
  kSpawnPointMissing,
  kInvalidMechData,
  kMechSpawnFailed,
  kInvariantViolation,
};

// Verified pilot identity and actual in-world spawn placement for one mech.
struct SpawnedPilot {
  uint32_t pilot_id = 0;
  int32_t mech_roster = -1;
  std::array<float, 3> spawn_position = {0.0f, 0.0f, 0.0f};
  float spawn_yaw = 0.0f;
  mech3::Mech* mech = nullptr;
};

struct RoundWorldConfig {
  std::filesystem::path game_dir;
  std::filesystem::path scratch_dir;
  std::vector<uint32_t> pilot_ids;
  // Stock MW3 roster index (9 = Mad Cat); verified via mech data and config 0.
  int32_t mech_roster = 9;
  // Narrow test seam: invoked immediately after the first mech spawns. Returning
  // false aborts the load before the second spawn so partial-spawn teardown can
  // be verified without invasive engine hooks.
  std::function<bool()> after_first_spawn_hook;
};

// RAII owner of one headless native MW3 1.2 c1mp1 stock free-for-all world
// holding two locally simulated, colliding, independently controlled mechs.
// Uses private scratch writes only and activates no graphics/audio device,
// local pilot mech, AI bots, spectator seat, remote proxies, or network wire.
class RoundWorld {
 public:
  RoundWorld();
  ~RoundWorld();

  RoundWorld(const RoundWorld&) = delete;
  RoundWorld& operator=(const RoundWorld&) = delete;
  RoundWorld(RoundWorld&&) = delete;
  RoundWorld& operator=(RoundWorld&&) = delete;

  WorldResult load(const RoundWorldConfig& config);
  void unload();

  bool is_loaded() const;
  const std::vector<SpawnedPilot>& pilots() const;

  // Runs one fixed step of the game's simulation (1/30 s) with each place's
  // controls, in the order of pilots(). Only while loaded.
  void step(const std::array<znet::DedicatedControls, znet::kDedicatedPlaces>& controls);
  // Where the mechs are after the last step and what is left of them, in the order
  // of pilots(). The pilot's step, the respawns and the scores are the caller's.
  znet::DedicatedWorldState state() const;
  // All that shots have made since the load, in order.
  const std::vector<znet::DedicatedCrater>& craters() const;
  // The place and its mech, in its present state, belong to this pilot from now
  // on. The counts of its presses begin at zero.
  void set_pilot(size_t place, uint32_t pilot_id);
  // The place's mech starts again, whole and loaded, where the original would let
  // a destroyed player start. Not before RoundRules::may_respawn(). False if the game
  // could not make it.
  bool respawn(size_t place);
  // Whether the place's mech is destroyed and has finished its fall.
  bool is_wreck_at_rest(size_t place) const;

  const std::string& last_error() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mw3server
