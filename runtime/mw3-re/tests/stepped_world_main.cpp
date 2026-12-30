// See stepped_world.h.
#include <cmath>
#include <cstdio>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "mech3/mech.h"
#include "mech3/mech_parts.h"
#include "server/round_rules.h"
#include "server/round_world.h"
#include "stepped_world.h"

namespace mech3 {
void node_world_cached(void* node, float out[3]);
}

namespace {

// The messages go to a copy of stdout, because the engine prints to the real one.
FILE* open_answers() {
#if defined(_WIN32)
  ::_setmode(0, _O_BINARY);
  const int answers = ::_dup(1);
  ::_setmode(answers, _O_BINARY);
  ::_dup2(2, 1);
  return ::_fdopen(answers, "wb");
#else
  const int answers = ::dup(1);
  ::dup2(2, 1);
  return ::fdopen(answers, "wb");
#endif
}

bool receive(std::vector<uint8_t>* message) {
  uint8_t prefix[4] = {};
  if (std::fread(prefix, 1, sizeof(prefix), stdin) != sizeof(prefix)) return false;
  const size_t length = znet::WireReader(prefix, sizeof(prefix)).u32();
  constexpr size_t kLongest = 4096;
  if (length > kLongest) return false;
  message->resize(length);
  return std::fread(message->data(), 1, length, stdin) == length;
}

bool send(FILE* answers, const SteppedWorldAnswer& answer) {
  znet::WireWriter message;
  write_answer(&message, answer);
  const std::vector<uint8_t> bytes = with_length(message.b);
  return std::fwrite(bytes.data(), 1, bytes.size(), answers) == bytes.size() &&
         std::fflush(answers) == 0;
}

std::array<float, 3> torso_of(const mech3::Mech& mech) {
  std::array<float, 3> at = {};
  mech3::node_world_cached(mech.torso->node, at.data());
  return at;
}

void put(mech3::Mech& mech, const std::array<float, 3>& at, float yaw) {
  mech.set_place(at.data(), yaw);
  mech.collider.place(mech.transform);
}

void begin_duel(mw3server::RoundWorld* world, float distance) {
  constexpr float kHalfTurn = 3.14159265f;
  // Dry ground that takes craters, which most of the map does not.
  constexpr std::array<float, 3> kDryGround = {-3171.0f, -29.0f, -1461.0f};
  constexpr int kStepsToSettle = 30;
  put(*world->pilots()[0].mech, {kDryGround[0], kDryGround[1], kDryGround[2] + distance}, 0);
  put(*world->pilots()[1].mech, kDryGround, kHalfTurn);
  for (int i = 0; i < kStepsToSettle; ++i) world->step({});
}

// As WorldLoop::step() does it after each step of the world. False if a mech could
// not be made again.
bool follow_rules(mw3server::RoundWorld* world, mw3server::RoundRules* rules) {
  const znet::DedicatedWorldState state = world->state();
  std::array<mw3server::RoundRules::MechFate, znet::kDedicatedPlaces> fates;
  for (size_t i = 0; i < fates.size(); ++i) {
    fates[i] = {state.mechs[i].destroyed_by, world->is_wreck_at_rest(i)};
  }
  rules->finish_step(fates);
  for (size_t i = 0; i < fates.size(); ++i) {
    if (!rules->may_respawn(i)) continue;
    if (!world->respawn(i)) return false;
    rules->note_respawn(i);
  }
  return true;
}

}  // namespace

int main() {
  FILE* const answers = open_answers();
  std::vector<uint8_t> message;
  SteppedWorldStart start;
  if (answers == nullptr || !receive(&message)) return 1;
  znet::WireReader first(message.data(), message.size());
  if (!read_start(&first, &start)) return 1;

  mw3server::RoundWorldConfig config;
  config.game_dir = std::filesystem::u8path(start.game_dir);
  config.scratch_dir = std::filesystem::u8path(start.scratch_dir);
  config.pilot_ids = {start.pilot_ids[0], start.pilot_ids[1]};
  config.wishes = znet::DedicatedMechWishes{};
  for (size_t i = 0; i < start.mechs.size(); ++i) config.wishes->choices[i] = start.mechs[i];
  mw3server::RoundWorld world;
  if (world.load(config) != mw3server::WorldResult::kOk) return 1;
  // Not the replacement for a mech that has a fault.
  for (const mw3server::SpawnedPilot& pilot : world.pilots()) {
    if (!pilot.is_own_choice) return 1;
  }
  if (start.duel_distance > 0) begin_duel(&world, start.duel_distance);

  SteppedWorldAnswer answer;
  answer.state = world.state();
  answer.state.step = 1;
  size_t craters_sent = 0;
  mw3server::RoundRules rules(start.rules);
  while (send(answers, answer) && receive(&message)) {
    SteppedWorldOrder order;
    znet::WireReader in(message.data(), message.size());
    if (!read_order(&in, &order)) return 1;
    for (const SteppedWorldOrder::Blow& blow : order.blows) {
      strike(*world.pilots()[blow.place].mech, blow.misfortune);
    }
    if (order.second_aims_by_itself) {
      order.controls[1].has_aim = true;
      order.controls[1].aim = torso_of(*world.pilots()[0].mech);
    }
    world.step(order.controls);
    if (start.has_rules && !follow_rules(&world, &rules)) return 1;

    const uint32_t step = answer.state.step + 1;
    answer.state = world.state();
    answer.state.step = step;
    if (start.has_rules) {
      answer.state.board = rules.board();
      for (size_t i = 0; i < answer.state.mechs.size(); ++i) {
        answer.state.mechs[i].respawns = rules.respawns(i);
      }
    }
    for (size_t i = 0; i < answer.jet_fuel.size(); ++i) {
      answer.jet_fuel[i] = world.pilots()[i].mech->jet_fuel;
    }
    const std::vector<znet::DedicatedCrater>& craters = world.craters();
    answer.new_craters.assign(craters.begin() + static_cast<std::ptrdiff_t>(craters_sent),
                              craters.end());
    craters_sent = craters.size();
  }
  return 0;
}
