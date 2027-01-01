#include "server/control_queue.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#include "check.h"
#include "server/control_limiter.h"
#include "server/world_protocol.h"

using mw3server::ControlQueue;
using znet::DedicatedControls;
using znet::DedicatedMechState;

namespace {

// Controls that tell which step they came from.
DedicatedControls controls_of(uint32_t step) {
  DedicatedControls controls;
  controls.throttle = static_cast<int16_t>(step);
  return controls;
}

// One world step for each number in `arrivals`; 0 stands for a lost message.
// The throttles that the world used.
std::vector<int> run_steps(ControlQueue* queue, const std::vector<uint32_t>& arrivals) {
  std::vector<int> used;
  for (uint32_t step : arrivals) {
    if (step != 0) queue->add(step, controls_of(step));
    used.push_back(queue->take_step().throttle);
  }
  return used;
}

// A pilot that has steered steadily up to and including `last_step`.
void steer_until(ControlQueue* queue, uint32_t last_step) {
  for (uint32_t step = 1; step <= last_step; ++step) {
    queue->add(step, controls_of(step));
    queue->take_step();
  }
}

}  // namespace

TEST(control_queue_knows_whether_it_hears_the_pilot) {
  ControlQueue queue;
  EXPECT(!queue.is_hearing_pilot());
  steer_until(&queue, 10);
  for (int i = 0; i < ControlQueue::kMaxStepsWithoutNews - 1; ++i) queue.take_step();
  EXPECT(queue.is_hearing_pilot());
  queue.take_step();
  EXPECT(!queue.is_hearing_pilot());
  queue.add(11, controls_of(11));
  EXPECT(queue.is_hearing_pilot());
  queue.reset();
  EXPECT(!queue.is_hearing_pilot());
}

TEST(control_queue_uses_each_step_once_and_in_order) {
  ControlQueue queue;
  EXPECT(queue.take_step() == DedicatedControls{});
  EXPECT(queue.current_step() == 0);

  const std::vector<int> used = run_steps(&queue, {1, 2, 3, 4, 5, 6});
  EXPECT((used == std::vector<int>{0, 1, 2, 3, 4, 5}));
  EXPECT(queue.current_step() == 5);
}

TEST(control_queue_keeps_the_last_controls_for_a_lost_step) {
  ControlQueue queue;
  steer_until(&queue, 10);
  const std::vector<int> used = run_steps(&queue, {11, 0, 13, 14, 15});
  EXPECT((used == std::vector<int>{10, 11, 11, 13, 14}));
  EXPECT(queue.current_step() == 14);  // the count goes on over the lost step
}

TEST(control_queue_ignores_old_and_repeated_steps) {
  ControlQueue queue;
  steer_until(&queue, 10);
  DedicatedControls changed;
  changed.throttle = -1;
  for (uint32_t step : {0u, 1u, 8u, 9u, 10u}) queue.add(step, changed);
  EXPECT(queue.take_step().throttle == 10);
}

TEST(control_queue_gives_a_flood_no_extra_steps) {
  ControlQueue queue;
  steer_until(&queue, 10);
  // Ten times as many steps as the world makes. Each call still gives one, and
  // the numbers of the steps that are used stay close to the newest.
  uint32_t step = 10;
  for (int i = 0; i < 100; ++i) {
    for (int k = 0; k < 10; ++k) {
      ++step;
      queue.add(step, controls_of(step));
    }
    queue.take_step();
    EXPECT(queue.current_step() <= step);
    EXPECT(step - queue.current_step() <= static_cast<uint32_t>(ControlQueue::kMaxStepsAhead));
  }
}

TEST(control_queue_stops_the_mech_when_the_pilot_is_silent) {
  ControlQueue queue;
  DedicatedControls running;
  running.throttle = DedicatedControls::kFull;
  running.is_crouched = true;
  running.twist = 100;
  running.torso_is_absolute = true;
  for (uint32_t step = 1; step <= 10; ++step) {
    queue.add(step, running);
    queue.take_step();
  }

  int steps_until_stop = 0;
  while (queue.take_step().throttle != 0 && steps_until_stop < 100) ++steps_until_stop;
  EXPECT(steps_until_stop == ControlQueue::kMaxStepsWithoutNews - 1);
  EXPECT(queue.current_step() == 0);
  // It stops as it is: an absolute torso would turn back to the middle.
  EXPECT(queue.take_step().is_crouched && !queue.take_step().torso_is_absolute);

  // Old steps do not wake it, new ones do.
  queue.add(10, running);
  EXPECT(queue.take_step().throttle == 0);
  for (uint32_t step : {40u, 41u}) {
    queue.add(step, running);
    queue.take_step();
  }
  EXPECT(queue.take_step().throttle == DedicatedControls::kFull);
}

TEST(control_queue_starts_anew_for_another_pilot) {
  ControlQueue queue;
  steer_until(&queue, 500);
  queue.reset();
  EXPECT(queue.take_step() == DedicatedControls{});
  EXPECT(queue.current_step() == 0);
  const std::vector<int> used = run_steps(&queue, {1, 2, 3});
  EXPECT((used == std::vector<int>{0, 1, 2}));
}

TEST(control_queue_survives_the_largest_step_numbers) {
  ControlQueue queue;
  const uint32_t largest = std::numeric_limits<uint32_t>::max();
  queue.add(1, controls_of(1));
  queue.add(largest, controls_of(7));
  for (int i = 0; i < 3; ++i) queue.take_step();
  EXPECT(queue.take_step().throttle == 7);
  for (int i = 0; i < 100; ++i) queue.take_step();
  EXPECT(queue.current_step() == 0);
}

TEST(control_queue_works_off_a_backlog) {
  ControlQueue queue;
  steer_until(&queue, 10);
  // Six steps arrive at once after a hold-up, then one per step as before.
  for (uint32_t step = 11; step <= 16; ++step) queue.add(step, controls_of(step));
  for (uint32_t step = 17; step <= 400; ++step) {
    queue.add(step, controls_of(step));
    queue.take_step();
  }
  EXPECT(400 - queue.current_step() <= static_cast<uint32_t>(ControlQueue::kStartDelaySteps));
}

// A pilot's game stands still and leaves these steps out for good.
TEST(control_queue_waits_for_a_pilot_that_lost_steps) {
  for (int lost_steps = 1; lost_steps <= 12; ++lost_steps) {
    ControlQueue queue;
    steer_until(&queue, 100);
    for (int i = 0; i < lost_steps; ++i) queue.take_step();
    int used = 0;
    for (uint32_t step = 101; step <= 500; ++step) {
      queue.add(step, controls_of(step));
      used = queue.take_step().throttle;
    }
    EXPECT(queue.current_step() < 500);  // a step of reserve for late messages
    EXPECT(500 - queue.current_step() <= static_cast<uint32_t>(ControlQueue::kStartDelaySteps));
    EXPECT(used == static_cast<int>(queue.current_step()));
  }
}

TEST(control_limiter_passes_on_a_game_and_stops_a_flood) {
  mw3server::ControlLimiter game;
  size_t passed_on = 0;
  for (uint32_t step = 1; step <= 300; ++step) {
    const double now = 1000.0 + step / 30.0;
    passed_on += game.count_to_pass_on(step, std::min<size_t>(step, 4), now);
    EXPECT(game.count_to_pass_on(step, 4, now) == 0);  // the same message again
  }
  EXPECT(passed_on == 300);
  EXPECT(game.count_to_pass_on(303, 4, 1010.1) == 3);  // makes up for two lost messages

  mw3server::ControlLimiter flood;
  passed_on = 0;
  for (uint32_t i = 1; i <= 10000; ++i) {
    if (i % 1000 == 0) flood.reset();  // a new connection does not help
    passed_on += flood.count_to_pass_on(i * 4, 4, 1000.0 + i / 10000.0);
  }
  EXPECT(passed_on >= 60 && passed_on <= 75);
}

TEST(dedicated_controls_turn_bad_numbers_into_valid_ones) {
  EXPECT(DedicatedControls::axis_from(1.0f) == DedicatedControls::kFull);
  EXPECT(DedicatedControls::axis_from(-9.0f) == -DedicatedControls::kFull);
  EXPECT(DedicatedControls::axis_from(std::numeric_limits<float>::quiet_NaN()) == 0);
  EXPECT(DedicatedControls::axis_from(std::numeric_limits<float>::infinity()) == 0);
  EXPECT(DedicatedControls::axis_to_float(DedicatedControls::kFull) == 1.0f);
  EXPECT(DedicatedControls::torso_to_float(DedicatedControls::torso_from(1.5f)) == 1.5f);
}

namespace {

bool read_world_report(const std::vector<uint8_t>& frame, mw3server::WorldReport* out) {
  constexpr size_t kPrefix = mw3server::kWorldReportPrefixBytes;
  size_t payload_bytes = 0;
  return frame.size() >= kPrefix &&
         mw3server::read_world_report_prefix(frame.data(), &payload_bytes) &&
         frame.size() == kPrefix + payload_bytes &&
         mw3server::decode_world_report_payload(frame.data() + kPrefix, payload_bytes, out);
}

}  // namespace

TEST(world_orders_and_states_survive_the_pipe) {
  using mw3server::WorldOrder;
  using mw3server::WorldOrderKind;
  WorldOrder order;
  order.kind = WorldOrderKind::kControls;
  order.place = 1;
  order.number = 77;
  order.controls.throttle = -32767;
  order.controls.pitch = 123;
  order.controls.is_crouched = true;
  order.controls.torso_is_absolute = true;
  order.controls.centring = znet::TorsoCentring::kLegs;
  order.controls.is_trigger_down = true;
  order.controls.has_aim = true;
  order.controls.aim = {1.0f, -2.5f, 99999.0f};
  order.controls.target_place = 15;
  order.controls.has_lock = true;
  order.controls.fire_mode = znet::FireMode::kGroup;
  order.controls.arm_limit = znet::ArmLimit::kRightOnly;
  order.controls.selected_weapons = 0x8421;
  order.controls.current_weapon = 15;
  order.controls.presses = {1, 2, 3, 4, 5, 6, 7, 255};
  std::vector<uint8_t> frame;
  mw3server::append_world_order(order, &frame);
  EXPECT(frame.size() == mw3server::kWorldOrderFrameBytes);
  WorldOrder decoded;
  EXPECT(mw3server::decode_world_order(frame.data(), frame.size(), &decoded));
  EXPECT(decoded.kind == order.kind && decoded.place == 1 && decoded.number == 77);
  EXPECT(decoded.controls == order.controls);

  const auto is_refused = [&](size_t at, uint8_t value) {
    std::vector<uint8_t> bad = frame;
    bad.at(at) = value;
    return !mw3server::decode_world_order(bad.data(), bad.size(), &decoded);
  };
  EXPECT(is_refused(0, 0) && is_refused(0, 6));  // an unknown kind
  EXPECT(is_refused(1, znet::kDedicatedPlaces));
  EXPECT(is_refused(2, 0));                      // step 0
  constexpr size_t kFlags = 6 + 7 * 2;
  EXPECT(is_refused(kFlags, 3 << 5));      // an unknown centring
  EXPECT(is_refused(kFlags, 1 << 7));      // an unknown fire mode, with the next byte
  EXPECT(is_refused(kFlags + 1, 3 << 1));  // an unknown arm
  EXPECT(is_refused(kFlags + 1, 1 << 3));  // an unknown flag
  EXPECT(is_refused(kFlags + 2, znet::kDedicatedPlaces));  // a target in no place
  // An aim that is not a number, infinite or farther away than any map
  const float bad_places[] = {std::numeric_limits<float>::quiet_NaN(),
                              -std::numeric_limits<float>::infinity(), 1.1e5f};
  for (float bad_place : bad_places) {
    WorldOrder far_order = order;
    far_order.controls.aim[2] = bad_place;
    std::vector<uint8_t> bad;
    mw3server::append_world_order(far_order, &bad);
    EXPECT(!mw3server::decode_world_order(bad.data(), bad.size(), &decoded));
  }
  EXPECT(!mw3server::decode_world_order(frame.data(), frame.size() - 1, &decoded));

  mw3server::WorldReport report;
  znet::DedicatedWorldState& state = report.state;
  state.step = 9;
  state.mechs[0].pilot_id = 1;
  state.mechs[1].pilot_id = 2;
  state.mechs[1].position = {1.5f, -2.0f, 3.25f};
  state.mechs[0].damage.armour = {255, 254, 3, 2, 1, 0, 7, 8, 9, 10, 11};
  state.mechs[0].damage.structure = {1, 2, 3, 4, 5, 6, 7, 8};
  state.mechs[0].limping_leg = 1;
  state.mechs[0].has_narc = true;
  state.mechs[0].destroyed_by = 1;
  state.mechs[0].action = znet::kMechActions;
  state.mechs[0].stride = 0.25f;
  state.mechs[0].top_speed = 18.5f;
  state.mechs[1].is_powered_down = true;
  state.mechs[1].lost_weapons = 0x8001;
  state.mechs[1].shots[15] = 200;
  state.cockpits[0].heat = 0.5f;
  state.cockpits[1].ammo[2] = -1;
  std::vector<uint8_t> bytes = mw3server::encode_world_report(report);
  mw3server::WorldReport copy;
  const auto is_accepted = [&] { return read_world_report(bytes, &copy); };
  EXPECT(is_accepted() && copy.crater_number == 0);
  EXPECT(copy.state.step == 9 && copy.state.mechs[1].position == state.mechs[1].position);
  EXPECT(mw3server::encode_world_report(copy) == bytes);  // every field
  bytes[0] ^= 1;
  EXPECT(!is_accepted());

  // An empty crater is no crater.
  report.crater_number = 1;
  bytes = mw3server::encode_world_report(report);
  EXPECT(!is_accepted());
  report.crater = {7, {10.0f, 2.0f, -300.0f}, 20.0f};
  bytes = mw3server::encode_world_report(report);
  EXPECT(is_accepted() && copy.crater_number == 1 && copy.crater.material == 7);
  EXPECT(copy.crater.position == report.crater.position && copy.crater.radius == 20.0f);

  const DedicatedMechState good = state.mechs[0];
  const auto is_refused_with = [&](const std::function<void(DedicatedMechState*)>& spoil) {
    state.mechs[0] = good;
    spoil(&state.mechs[0]);
    bytes = mw3server::encode_world_report(report);
    return !is_accepted();
  };
  const float not_a_number = std::numeric_limits<float>::quiet_NaN();
  EXPECT(!is_refused_with([](DedicatedMechState*) {}));
  EXPECT(is_refused_with([&](DedicatedMechState* mech) { mech->velocity[1] = not_a_number; }));
  EXPECT(is_refused_with([](DedicatedMechState* mech) { mech->action = 10; }));
  EXPECT(is_refused_with([](DedicatedMechState* mech) { mech->stride = 1.01f; }));
  EXPECT(is_refused_with([](DedicatedMechState* mech) { mech->stride = -0.01f; }));
  EXPECT(is_refused_with([&](DedicatedMechState* mech) { mech->stride = not_a_number; }));
  EXPECT(is_refused_with([](DedicatedMechState* mech) { mech->top_speed = -1; }));
  EXPECT(is_refused_with([&](DedicatedMechState* mech) { mech->top_speed = not_a_number; }));
}

TEST(world_state_shows_each_pilot_only_its_own_cockpit) {
  znet::DedicatedWorldState state;
  state.step = 9;
  state.mechs[0].pilot_id = 11;
  state.mechs[1].pilot_id = 22;
  state.cockpits[0].heat = 1.25f;
  state.cockpits[1].heat = 0.75f;
  for (uint32_t pilot_id : {11u, 22u}) {
    znet::WireWriter writer;
    EXPECT(znet::write_pilot_view(&writer, state, pilot_id));
    EXPECT(writer.b.size() == znet::dedicated_pilot_view_bytes(2));
    znet::WireReader reader(writer.b.data(), writer.b.size());
    znet::DedicatedWorldState seen;
    EXPECT(znet::read_pilot_view(&reader, pilot_id, &seen) && reader.remaining() == 0);
    EXPECT(seen.cockpits[0].heat == (pilot_id == 11 ? 1.25f : 0.0f));
    EXPECT(seen.cockpits[1].heat == (pilot_id == 22 ? 0.75f : 0.0f));
  }
  znet::WireWriter writer;
  EXPECT(!znet::write_pilot_view(&writer, state, 33) && writer.b.empty());
}

TEST(world_state_keeps_places_apart_with_empty_ones_between) {
  znet::DedicatedWorldState state;
  state.step = 9;
  for (size_t place : {size_t{1}, size_t{6}, znet::kDedicatedPlaces - 1}) {
    state.mechs[place].pilot_id = 100 + static_cast<uint32_t>(place);
    state.mechs[place].position[0] = static_cast<float>(place);
    state.cockpits[place].heat = 0.5f;
    state.board.scores[place].kills = static_cast<uint16_t>(place);
  }
  znet::WireWriter writer;
  EXPECT(znet::write_pilot_view(&writer, state, 106));
  EXPECT(writer.b.size() == znet::dedicated_pilot_view_bytes(3));
  znet::WireReader reader(writer.b.data(), writer.b.size());
  znet::DedicatedWorldState seen;
  EXPECT(znet::read_pilot_view(&reader, 106, &seen) && reader.remaining() == 0);
  for (size_t place = 0; place < znet::kDedicatedPlaces; ++place) {
    EXPECT(seen.mechs[place].pilot_id == state.mechs[place].pilot_id);
    EXPECT(seen.mechs[place].position == state.mechs[place].position);
    EXPECT(seen.board.scores[place].kills == state.board.scores[place].kills);
    EXPECT(seen.cockpits[place].heat == (place == 6 ? 0.5f : 0.0f));
  }
  // Not for somebody who has no place, and not with a mech missing at the end.
  znet::WireReader for_another(writer.b.data(), writer.b.size());
  EXPECT(!znet::read_pilot_view(&for_another, 107, &seen));
  znet::WireReader too_short(writer.b.data(), writer.b.size() - 1);
  EXPECT(!znet::read_pilot_view(&too_short, 106, &seen));
}

TEST(damage_reaches_zero_only_when_nothing_is_left) {
  using znet::DedicatedDamage;
  EXPECT(DedicatedDamage::from_fraction(1.0f) == 255);
  EXPECT(DedicatedDamage::from_fraction(1.5f) == 255);
  EXPECT(DedicatedDamage::from_fraction(0.0001f) == 1);
  EXPECT(DedicatedDamage::from_fraction(0.0f) == 0);
  EXPECT(DedicatedDamage::from_fraction(-0.1f) == 0);
  EXPECT(DedicatedDamage::from_fraction(std::numeric_limits<float>::quiet_NaN()) == 0);
}

// Nobody is there to let go of the trigger. The presses must not begin at zero
// again, or they would all count as new ones when the pilot is back.
TEST(control_queue_releases_the_trigger_of_a_silent_pilot) {
  ControlQueue queue;
  DedicatedControls firing;
  firing.is_trigger_down = true;
  firing.has_aim = true;
  firing.target_place = 1;
  firing.has_lock = true;
  firing.selected_weapons = 6;
  firing.current_weapon = 1;
  firing.presses[3] = 9;
  for (uint32_t step = 1; step <= 10; ++step) queue.add(step, firing), queue.take_step();
  EXPECT(queue.take_step() == firing);
  for (int i = 0; i <= ControlQueue::kMaxStepsWithoutNews; ++i) queue.take_step();
  const DedicatedControls at_rest = queue.take_step();
  EXPECT(!at_rest.is_trigger_down && !at_rest.has_aim && !at_rest.has_lock);
  EXPECT(at_rest.target_place == znet::kNoPlace);
  EXPECT(at_rest.presses == firing.presses && at_rest.selected_weapons == 6);

  queue.reset();  // another connection, which counts anew
  EXPECT(queue.take_step() == DedicatedControls{});
}
