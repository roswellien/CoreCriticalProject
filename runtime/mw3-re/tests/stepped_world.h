#pragma once
// The dedicated server's own world in a process of its own (stepped_world_main.cpp),
// which takes a step only when the test asks for one. A process can hold only one
// world, and the test's own holds the client's, so this is how both go on side by
// side. mw3world itself runs by the clock, which no test could repeat.
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_motion.h"
#include "gamez/znetwork/wire_bytes.h"
#include "mech3/dedicated_maps.h"
#include "mech_misfortunes.h"
#include "server/world_process.h"

// The client knows its own mech and one other.
inline constexpr size_t kSteppedMechs = 2;

struct SteppedWorldStart {
  std::string game_dir;
  std::string scratch_dir;
  uint32_t map_key = static_cast<uint32_t>(mech3::kDedicatedMaps[0].map.world_key);
  std::array<uint32_t, kSteppedMechs> pilot_ids = {};
  std::array<znet::DedicatedLoadout, kSteppedMechs> mechs;
  // Of the map's 16: the first mech stands there, and the second one at the one after next.
  // Without it, they stand where a round begins.
  std::optional<uint8_t> start_point;
  // Above 0, the mechs stand this far apart, face to face: at the start point, or without
  // one on dry ground of the first map.
  float duel_distance = 0;
  // With them, mechs come back and the round is scored as in mw3world.
  bool has_rules = false;
  znet::DedicatedRules rules;
  uint32_t random_seed = 1;  // for what the game leaves to chance
};

struct SteppedWorldOrder {
  struct Blow {
    uint8_t place = 0;
    Misfortune misfortune = Misfortune::kLimp;
  };
  std::array<znet::DedicatedControls, znet::kDedicatedPlaces> controls;
  // The second pilot aims at the first one's torso, wherever that is.
  bool second_aims_by_itself = false;
  std::vector<Blow> blows;  // before the step
};

struct SteppedWorldAnswer {
  znet::DedicatedWorldState state;
  std::vector<znet::DedicatedCrater> new_craters;
  std::array<float, kSteppedMechs> jet_fuel = {};  // not in the state so far
};

// The messages between the two processes, each with its length before it.
void write_start(znet::WireWriter* out, const SteppedWorldStart& start);
bool read_start(znet::WireReader* in, SteppedWorldStart* out);
void write_order(znet::WireWriter* out, const SteppedWorldOrder& order);
bool read_order(znet::WireReader* in, SteppedWorldOrder* out);
void write_answer(znet::WireWriter* out, const SteppedWorldAnswer& answer);
bool read_answer(znet::WireReader* in, SteppedWorldAnswer* out);
std::vector<uint8_t> with_length(const std::vector<uint8_t>& message);

// The test's side of it. The process ends with this object.
class SteppedWorld {
 public:
  ~SteppedWorld();
  // The state before the first step. False if the world could not be loaded.
  bool start(SteppedWorldStart start, znet::DedicatedWorldState* first_state);
  bool step(const SteppedWorldOrder& order, SteppedWorldAnswer* answer);

 private:
  bool send(const std::vector<uint8_t>& message);
  bool receive(SteppedWorldAnswer* answer);

  mw3server::detail::PlatformChildPtr child_;
  std::filesystem::path scratch_dir_;
};
