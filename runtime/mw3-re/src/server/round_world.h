#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/dedicated_maps.h"
#include "mech3/dedicated_mech_choice.h"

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
  uint32_t pilot_id = 0;  // 0: the place has no pilot
  // What the pilot's mech is made of. After set_new_pilot() that is the coming one.
  znet::DedicatedLoadout loadout;
  bool is_own_choice = false;
  std::array<float, 3> spawn_position = {0.0f, 0.0f, 0.0f};
  float spawn_yaw = 0.0f;
  // Null until the place has its first pilot. After that it stays the same one, which
  // is made again in its own memory for every new life and every new pilot.
  mech3::Mech* mech = nullptr;
};

inline znet::DedicatedPlaceMech place_mech_of(const SpawnedPilot& pilot) {
  return {pilot.pilot_id, pilot.is_own_choice, pilot.loadout};
}

struct RoundWorldConfig {
  const mech3::DedicatedMap* map = &mech3::kDedicatedMaps[0];
  std::filesystem::path game_dir;
  std::filesystem::path scratch_dir;
  // By place, 0 for one without a pilot; the places after the last one have none either.
  std::vector<uint32_t> pilot_ids;
  // What the pilots want to have, by place, and what they may have.
  std::optional<znet::DedicatedMechWishes> wishes;
  // For tests, without wishes: these. One that the game does not have fails the load.
  std::array<mech3::DedicatedMechChoice, znet::kDedicatedPlaces> stock_mechs;
  // Narrow test seam: invoked immediately after the first mech spawns. Returning
  // false aborts the load before the second spawn so partial-spawn teardown can
  // be verified without invasive engine hooks.
  std::function<bool()> after_first_spawn_hook;
};

// RAII owner of one headless native MW3 1.2 free-for-all world
// holding locally simulated, colliding, independently controlled mechs.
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
  // One for each of the kDedicatedPlaces places while loaded, otherwise none.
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
  // The place belongs to a new pilot, who gets a mech of their own. It is there at once
  // before the round begins, and in a place that never had one. Else the old one is
  // destroyed if it still stands, which is nobody's kill, and the new one comes with
  // respawn(). False if there is no mech.
  bool set_new_pilot(size_t place, uint32_t pilot_id,
                     const std::optional<znet::DedicatedLoadout>& choice, bool is_round_begun);
  // The place's pilot has left for good. The mech is destroyed, which is nobody's kill,
  // and when its wreck is at rest the place is empty.
  void remove_pilot(size_t place);
  // The place's mech starts again, whole and loaded, where the original would let
  // a destroyed player start. Not before RoundRules::may_respawn(). False if the game
  // could not make it.
  bool respawn(size_t place);
  // Whether the place's mech is destroyed and has finished its fall.
  bool is_wreck_at_rest(size_t place) const;

  const std::string& last_error() const;

 private:
  WorldResult spawn_mech(size_t place, const float position[3], float yaw);
  bool remake_mech(size_t place, const float position[3]);

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mw3server
