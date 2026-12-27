#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app.h"
#include "mech3/app_states.h"
#include "mech3/fixed_step.h"
#include "physics_scheduler.h"
#include "platform/platform.h"
#include "upgrades/clock/fixed_clock.h"

// #1155: the order and times the demanded work must keep (physics_scheduler_clock_*,
// through the mission's own frame) and the test-only scheduler's rules
// (physics_scheduler_queue_*). tests/physics_scheduler_pair.cpp runs the
// scheduler against the original's action lists.

namespace {

uint32_t float_bits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

struct MillisecondClock : platform::Clock {
  uint32_t now_ms = 1000;
  uint32_t ticks_ms() override { return now_ms; }
};

// A mission whose engine writes down the calls each step makes, in order.
struct StepRecorder : mech3::Engine {
  std::vector<std::string> calls;
  uint32_t unported(const char*, std::initializer_list<zgame::Arg>) override { return 0; }
  void input_poll(uint8_t) override { calls.push_back("input"); }
  void lists_update() override { calls.push_back("lists"); }
  void sensors_update() override { calls.push_back("sensors"); }
  void missions_update(uint32_t, float) override { calls.push_back("missions"); }
  void pilot_update(zgame::Handle, float) override { calls.push_back("pilot"); }
  void camera_update() override { calls.push_back("camera"); }
  void spectator_camera() override { calls.push_back("spectator"); }
  void arena_tick() override { calls.push_back("arena"); }
  void hud_step() override { calls.push_back("hud"); }
  void aim_step() override { calls.push_back("aim"); }
};

// fclock's step hooks are plain functions, so they reach the recorder this way.
StepRecorder* g_recorder = nullptr;

struct MissionClockFixture {
  const ztimer::State saved_timer = ztimer::state();
  const mech3::FixedStep saved_step = mech3::mission_fixed_step();
  const std::function<void()> saved_after_step = mech3::after_each_step();
  const fclock::State saved_counts = fclock::state();
  const fclock::StepHook saved_step_hook = fclock::step_hook();
  const fclock::StepHook saved_step_end_hook = fclock::step_end_hook();
  mech3::Mech3App* const saved_app = mech3::app_if_any();
  MillisecondClock clock;
  StepRecorder engine;
  mech3::Mech3App app{&engine};
  mech3::CoreState mission;

  MissionClockFixture() {
    mech3::set_app(&app);
    ztimer::state() = ztimer::State{};
    ztimer::set_clock(&clock);
    ztimer::init();
    mission.resume(0);
    engine.calls.clear();
    g_recorder = &engine;
  }
  ~MissionClockFixture() {
    g_recorder = nullptr;
    mech3::set_app(saved_app);
    ztimer::set_clock(nullptr);
    ztimer::state() = saved_timer;
    mech3::mission_fixed_step() = saved_step;
    mech3::after_each_step() = saved_after_step;
    fclock::state() = saved_counts;
    fclock::step_hook() = saved_step_hook;
    fclock::step_end_hook() = saved_step_end_hook;
  }
  void draw_frame_after(uint32_t milliseconds) {
    clock.now_ms += milliseconds;
    ztimer::update();
    mission.frame();
  }
};

}  // namespace

// Demanded work has to land at these points of the step. Only engine calls and
// hooks show here: the screen tint and the interpolation's cameras, caches and
// record are plain functions between them, and their places are not checked.
TEST(physics_scheduler_clock_step_calls_keep_their_order) {
  if (!mech3::fixed_step_enabled()) return;
  MissionClockFixture fixture;
  std::vector<std::string>& calls = fixture.engine.calls;
  fclock::step_hook() = [](uint64_t) { g_recorder->calls.push_back("step begins"); };
  fclock::step_end_hook() = [](uint64_t) { g_recorder->calls.push_back("step ends"); };
  mech3::after_each_step() = [&] { calls.push_back("after step"); };

  const std::vector<std::string> one_step = {"step begins", "input",      "lists",
                                             "sensors",     "missions",   "pilot",
                                             "camera",      "spectator",  "arena",
                                             "hud",         "after step", "aim",
                                             "step ends"};
  fixture.draw_frame_after(34);
  EXPECT(calls == one_step);

  // A frame too short for a step draws without any of them.
  calls.clear();
  fixture.draw_frame_after(10);
  EXPECT(calls.empty());

  // Two steps in one frame: the whole first step, then the whole second.
  std::vector<std::string> two_steps = one_step;
  two_steps.insert(two_steps.end(), one_step.begin(), one_step.end());
  fixture.draw_frame_after(60);
  EXPECT(calls == two_steps);
}

// The step's running totals are repeated float additions; the step count times
// the step rounds differently from the sixth step on. The bits were worked out apart from this code,
// in Python with each operation rounded to float.
TEST(physics_scheduler_clock_totals_across_a_pause) {
  if (!mech3::fixed_step_enabled()) return;
  MissionClockFixture fixture;
  std::vector<uint32_t> scaled_totals;
  std::vector<uint32_t> raw_totals;
  mech3::after_each_step() = [&] {
    scaled_totals.push_back(float_bits(ztimer::state().total_scaled));
    raw_totals.push_back(float_bits(ztimer::state().total_raw));
  };
  for (int frame = 0; frame < 6; ++frame) fixture.draw_frame_after(34);
  const std::vector<uint32_t> before_pause = {0x3d088889u, 0x3d888889u, 0x3dccccceu,
                                              0x3e088889u, 0x3e2aaaabu, 0x3e4ccccdu};
  EXPECT(scaled_totals == before_pause);
  EXPECT(raw_totals == before_pause);

  // Five seconds in the pause menu: the timer runs on, the mission does not.
  fixture.clock.now_ms += 5000;
  ztimer::update();
  EXPECT(float_bits(ztimer::state().total_scaled) == 0x3ea872b3u);
  EXPECT(float_bits(ztimer::state().total_raw) == 0x40a6872bu);
  scaled_totals.clear();
  raw_totals.clear();
  fixture.mission.resume(0);

  // Nothing is caught up, and the totals go on from the timer's.
  fixture.draw_frame_after(10);
  EXPECT(scaled_totals.empty());
  fixture.draw_frame_after(24);
  EXPECT(scaled_totals == std::vector<uint32_t>{0x3eb983c4u});
  EXPECT(raw_totals == std::vector<uint32_t>{0x40a7983cu});
}

namespace {

using physics_scheduler::Dependency;
using physics_scheduler::Halt;
using physics_scheduler::Limits;
using physics_scheduler::Phase;
using physics_scheduler::Scheduler;
using physics_scheduler::WorkKey;

WorkKey list_key(uint64_t sample, int priority) {
  return WorkKey{sample, Phase::kActionLists, priority};
}
WorkKey observer_key(uint64_t sample) { return WorkKey{sample, Phase::kObservers, 0}; }

// A scheduler that writes down its visits; `during_visit` adds a test's own work.
struct QueueFixture {
  std::vector<WorkKey> visits;
  std::function<void(const WorkKey&)> during_visit;
  Scheduler scheduler;

  explicit QueueFixture(Limits limits = Limits{8})
      : scheduler(limits, [this](const WorkKey& key) {
          visits.push_back(key);
          if (during_visit) during_visit(key);
        }) {}
  Dependency add() { return scheduler.add_dependency().value_or(Dependency{}); }
};

}  // namespace

TEST(physics_scheduler_queue_time_alone_runs_nothing) {
  QueueFixture fixture;
  const Dependency object = fixture.add();
  for (uint64_t horizon = 1; horizon <= 300; ++horizon) fixture.scheduler.advance(horizon);
  EXPECT(fixture.visits.empty());
  EXPECT(fixture.scheduler.counts().queue_inserts == 0);
  EXPECT(fixture.scheduler.counts().queue_erases == 0);
  // The object can still be asked about at the present.
  fixture.scheduler.request(object, list_key(300, 2));
  fixture.scheduler.advance(300);
  EXPECT(fixture.visits == std::vector<WorkKey>{list_key(300, 2)});
  EXPECT(fixture.scheduler.halt() == Halt::kNone);
}

TEST(physics_scheduler_queue_runs_in_step_order_not_request_order) {
  const std::vector<WorkKey> expected = {list_key(2, 0), list_key(2, 4), observer_key(2),
                                         list_key(3, 1)};
  // The same requests, each way round and over one or several advances.
  for (const bool reversed : {false, true}) {
    for (const std::vector<uint64_t>& horizons :
         {std::vector<uint64_t>{3}, std::vector<uint64_t>{1, 2, 2, 3}}) {
      QueueFixture fixture;
      for (size_t i = 0; i < expected.size(); ++i) {
        const size_t pick = reversed ? expected.size() - 1 - i : i;
        fixture.scheduler.request(fixture.add(), expected[pick]);
      }
      for (const uint64_t horizon : horizons) fixture.scheduler.advance(horizon);
      EXPECT(fixture.visits == expected);
      EXPECT(fixture.scheduler.pending() == 0);
      EXPECT(fixture.scheduler.halt() == Halt::kNone);
    }
  }
}

TEST(physics_scheduler_queue_shares_a_visit_and_never_repeats_it) {
  QueueFixture fixture;
  const Dependency first = fixture.add();
  const Dependency second = fixture.add();
  fixture.scheduler.request(first, list_key(1, 2));
  fixture.scheduler.request(first, list_key(1, 2));
  fixture.scheduler.request(second, list_key(1, 2));
  EXPECT(fixture.scheduler.pending() == 2);
  fixture.scheduler.advance(1);
  EXPECT(fixture.visits.size() == 1);
  // Asked for again once done, and the horizon given again: still one visit.
  fixture.scheduler.request(first, list_key(1, 2));
  fixture.scheduler.advance(1);
  fixture.scheduler.advance(2);
  EXPECT(fixture.visits.size() == 1);
  EXPECT(fixture.scheduler.halt() == Halt::kNone);
}

TEST(physics_scheduler_queue_replaces_and_cancels_requests) {
  QueueFixture fixture;
  const Dependency moved = fixture.add();
  const Dependency cancelled = fixture.add();
  const Dependency deleted = fixture.add();
  fixture.scheduler.request(moved, list_key(5, 0));
  fixture.scheduler.request(moved, list_key(2, 3));  // one request each: this one counts
  fixture.scheduler.request(cancelled, list_key(1, 0));
  fixture.scheduler.request(deleted, list_key(1, 1));
  EXPECT(fixture.scheduler.pending() == 3);
  fixture.scheduler.cancel(cancelled);
  fixture.scheduler.remove_dependency(deleted);
  fixture.scheduler.advance(9);
  EXPECT(fixture.visits == std::vector<WorkKey>{list_key(2, 3)});
  EXPECT(fixture.scheduler.halt() == Halt::kNone);
}

// A visit changes what a later visit of the same sample was asked for on.
TEST(physics_scheduler_queue_changed_work_is_asked_for_again_or_stops) {
  for (const bool ask_again : {true, false}) {
    QueueFixture fixture;
    const Dependency cause = fixture.add();
    const Dependency affected = fixture.add();
    fixture.scheduler.request(cause, list_key(1, 2));
    fixture.scheduler.request(affected, list_key(1, 4));
    fixture.during_visit = [&](const WorkKey& key) {
      if (key.priority != 2) return;
      fixture.scheduler.invalidate(affected);
      if (ask_again) fixture.scheduler.request(affected, list_key(1, 4));
    };
    fixture.scheduler.advance(1);
    if (ask_again) {
      EXPECT((fixture.visits == std::vector<WorkKey>{list_key(1, 2), list_key(1, 4)}));
      EXPECT(fixture.scheduler.counts().retries == 1);
      EXPECT(fixture.scheduler.halt() == Halt::kNone);
    } else {
      EXPECT((fixture.visits == std::vector<WorkKey>{list_key(1, 2)}));
      EXPECT(fixture.scheduler.halt() == Halt::kMissedDeadline);
    }
  }
}

// Work that has already run cannot take a change to what it was based on, so
// asking for it again stops the run instead of passing the old result on.
TEST(physics_scheduler_queue_changed_after_it_ran_stops) {
  QueueFixture fixture;
  const Dependency early = fixture.add();
  const Dependency late = fixture.add();
  fixture.scheduler.request(early, list_key(5, 2));
  fixture.scheduler.request(late, list_key(5, 4));
  fixture.during_visit = [&](const WorkKey& key) {
    if (key.priority != 4) return;
    fixture.scheduler.invalidate(early);
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    fixture.scheduler.request(early, list_key(5, 2));
  };
  fixture.scheduler.advance(5);
  EXPECT(fixture.scheduler.halt() == Halt::kPastEvent);
}

// A repeated request for finished work leaves the object's next one in place.
TEST(physics_scheduler_queue_repeat_keeps_the_next_request) {
  QueueFixture fixture;
  const Dependency object = fixture.add();
  fixture.scheduler.request(object, list_key(1, 2));
  fixture.scheduler.advance(1);
  fixture.scheduler.request(object, list_key(5, 0));
  fixture.scheduler.request(object, list_key(1, 2));
  fixture.scheduler.advance(5);
  EXPECT((fixture.visits == std::vector<WorkKey>{list_key(1, 2), list_key(5, 0)}));
  EXPECT(fixture.scheduler.halt() == Halt::kNone);
}

TEST(physics_scheduler_queue_stops_on_reused_slots_and_old_missions) {
  {
    QueueFixture fixture;
    const Dependency old_object = fixture.add();
    fixture.scheduler.remove_dependency(old_object);
    const Dependency new_object = fixture.add();
    EXPECT(new_object.slot == old_object.slot);
    EXPECT(new_object.generation != old_object.generation);
    fixture.scheduler.request(new_object, list_key(1, 0));
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    fixture.scheduler.request(old_object, list_key(1, 0));
    EXPECT(fixture.scheduler.halt() == Halt::kStaleDependency);
    // Once stopped, nothing more runs.
    fixture.scheduler.advance(1);
    EXPECT(fixture.visits.empty());
  }
  {
    QueueFixture fixture;
    const Dependency before_restart = fixture.add();
    fixture.scheduler.request(before_restart, list_key(4, 0));
    fixture.scheduler.advance(3);
    fixture.scheduler.reset();
    EXPECT(fixture.scheduler.pending() == 0);
    // The new mission counts its samples from 1 again.
    const Dependency after_restart = fixture.add();
    fixture.scheduler.request(after_restart, list_key(1, 0));
    fixture.scheduler.advance(4);
    EXPECT(fixture.visits == std::vector<WorkKey>{list_key(1, 0)});
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    fixture.scheduler.request(before_restart, list_key(5, 0));
    EXPECT(fixture.scheduler.halt() == Halt::kStaleDependency);
  }
}

TEST(physics_scheduler_queue_stops_on_work_it_cannot_place) {
  const auto halt_after = [](const std::function<void(QueueFixture&, const Dependency&)>& act) {
    QueueFixture fixture;
    const Dependency object = fixture.add();
    act(fixture, object);
    return fixture.scheduler.halt();
  };
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.advance(3);
           f.scheduler.request(object, list_key(2, 0));
         }) == Halt::kPastEvent);
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.request(object, list_key(1, 3));
           f.scheduler.advance(1);
           f.scheduler.request(object, list_key(1, 2));
         }) == Halt::kPastEvent);
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.request(object, list_key(1, 6));
         }) == Halt::kUnsupportedWork);
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.request(object, list_key(0, 0));
         }) == Halt::kUnsupportedWork);
  EXPECT(halt_after([](QueueFixture& f, const Dependency&) {
           f.scheduler.advance(2);
           f.scheduler.advance(1);
         }) == Halt::kHorizonReversed);
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.request(object, list_key(1, 0));
           f.during_visit = [&](const WorkKey& key) { f.scheduler.request(object, key); };
           f.scheduler.advance(1);
         }) == Halt::kCycle);
  EXPECT(halt_after([](QueueFixture& f, const Dependency& object) {
           f.scheduler.request(object, list_key(1, 0));
           f.during_visit = [&](const WorkKey&) { f.scheduler.advance(2); };
           f.scheduler.advance(1);
         }) == Halt::kCycle);
}

TEST(physics_scheduler_queue_stops_at_its_limits) {
  {
    QueueFixture fixture(Limits{2});
    fixture.add();
    fixture.add();
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    EXPECT(!fixture.scheduler.add_dependency());
    EXPECT(fixture.scheduler.halt() == Halt::kCapacity);
  }
  {
    // One slot used over and over runs out of generations rather than repeat one.
    QueueFixture fixture(Limits{1, 2});
    fixture.scheduler.remove_dependency(fixture.add());
    fixture.scheduler.remove_dependency(fixture.add());
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    EXPECT(!fixture.scheduler.add_dependency());
    EXPECT(fixture.scheduler.halt() == Halt::kCounterOverflow);
  }
  {
    QueueFixture fixture(Limits{1, 1});
    fixture.scheduler.reset();
    EXPECT(fixture.scheduler.halt() == Halt::kNone);
    fixture.scheduler.reset();
    EXPECT(fixture.scheduler.halt() == Halt::kCounterOverflow);
  }
}
