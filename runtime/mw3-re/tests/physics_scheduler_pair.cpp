#include "physics_scheduler_pair.h"

#include <array>
#include <memory>
#include <vector>

#include "check.h"
#include "crt/msvc_rand.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/list.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/fixed_step.h"
#include "physics_scheduler.h"
#include "platform/platform.h"

namespace physics_scheduler_pair {
namespace {

using physics_scheduler::Dependency;
using physics_scheduler::Halt;
using physics_scheduler::kActionListCount;
using physics_scheduler::Limits;
using physics_scheduler::Phase;
using physics_scheduler::Scheduler;
using physics_scheduler::WorkKey;

constexpr uint32_t kNodeActive = 4;  // run_actions calls only nodes with this flag

// The game's action lists and frame-update hook, put back however a scenario ends.
class ActionListScope {
 public:
  ActionListScope(void* context, void (*frame_update)(void*)) : saved_hooks_(zcls::update_hooks()) {
    zcls::reset_lists();
    zcls::update_hooks().ctx = context;
    zcls::update_hooks().frame_update = frame_update;
  }
  ~ActionListScope() {
    zcls::update_hooks() = saved_hooks_;
    zcls::reset_lists();
    zcls::free_items();
  }
  ActionListScope(const ActionListScope&) = delete;
  ActionListScope& operator=(const ActionListScope&) = delete;

 private:
  zcls::UpdateHooks saved_hooks_;
};

void set_active_action(zcls::Node& node, zcls::NodeAction action) {
  node.action = reinterpret_cast<void*>(action);
  node.set_flags(kNodeActive);
}

// One list as zcls::run_action_lists runs it, the emptiness check at entry
// included, so an object added earlier in the sample still runs.
void run_one_action_list(int priority) {
  zcls::ListItem* head = zcls::list_head(priority);
  if (!head) return;
  zcls::run_actions(head);
  zcls::update_hooks().frame_update(zcls::update_hooks().ctx);
}

// --- Live order: objects that change the lists while the lists run ---

// The mission samples with something to see. Every object below does nothing
// on any other sample, which is what lets the candidate leave those out.
constexpr std::array<uint32_t, 2> kObservedSamples = {2, 3};

enum ObjectId { kA, kB, kC, kD, kE, kG, kObjectCount };

class LiveOrder;
LiveOrder* g_live_order = nullptr;  // the actions are plain functions with only their node

class LiveOrder {
 public:
  LiveOrder(bool is_candidate, const Record& record)
      : is_candidate_(is_candidate),
        record_(record),
        lists_(this, [](void* self) { static_cast<LiveOrder*>(self)->barrier(); }),
        scheduler_(Limits{kActionListCount + 1}, [this](const WorkKey& key) { visit(key); }) {
    g_live_order = this;
    for (zcls::Node& node : objects_) set_active_action(node, run_object);
    zcls::push_back(2, &objects_[kA]);
    zcls::push_back(2, &objects_[kB]);
    if (!is_candidate_) return;
    for (Dependency& list : list_dependencies_) list = add_dependency();
    observer_dependency_ = add_dependency();
    request_observation(kObservedSamples.front());
  }
  ~LiveOrder() { g_live_order = nullptr; }

  void admit(int steps) {
    if (is_candidate_) {
      admitted_samples_ += static_cast<uint32_t>(steps);
      scheduler_.advance(admitted_samples_);
      return;
    }
    for (int step = 0; step < steps; ++step) {
      sample_ = ++admitted_samples_;
      zcls::run_action_lists();
      observe();
    }
  }

  void finish() {
    if (is_candidate_) check_scheduler_work();
    EXPECT(admitted_samples_ == kObservedSamples.back());
    EXPECT(observation_ == kObservedSamples.size());
    EXPECT(scheduler_.halt() == Halt::kNone);
    EXPECT(scheduler_.pending() == 0);
    const uint32_t last = static_cast<uint32_t>(kObservedSamples.size()) - 1;
    static const char* const kLists[kActionListCount] = {"list_0", "list_1", "list_2",
                                                         "list_3", "list_4", "list_5"};
    for (int priority = 0; priority < kActionListCount; ++priority)
      record_(last, "final", kLists[priority], "count_u32",
              static_cast<uint32_t>(zcls::list_count(priority)));
    record_(last, "final", "rng", "state_u32", crt::msvc_rand_state());
  }

 private:
  static void run_object(zcls::Node* node) { g_live_order->act(node); }

  // Asked for the last observation once more, the scheduler runs nothing again:
  // one visit for each list and the observers per observation, and one retry
  // for the request A's change made stale.
  void check_scheduler_work() {
    request_observation(kObservedSamples.back());
    scheduler_.advance(admitted_samples_);
    constexpr uint32_t kVisitsPerObservation = kActionListCount + 1;
    EXPECT(scheduler_.counts().visits == kVisitsPerObservation * kObservedSamples.size());
    EXPECT(scheduler_.counts().retries == 1);
  }

  Dependency add_dependency() {
    const std::optional<Dependency> added = scheduler_.add_dependency();
    EXPECT(added.has_value());
    return added.value_or(Dependency{});
  }

  bool is_observed() const {
    return observation_ < kObservedSamples.size() && sample_ == kObservedSamples[observation_];
  }

  void event(const char* object) {
    record_(observation_, "event", object, "order_u32", next_order_++);
  }
  void draw(const char* object) {
    record_(observation_, "rng", object, "draw_i32", static_cast<uint32_t>(crt::msvc_rand()));
  }

  void act(zcls::Node* node) {
    if (!is_observed()) return;
    const bool first_observation = observation_ == 0;
    switch (static_cast<ObjectId>(node - objects_.data())) {
      case kA:
        event("a");
        draw("a");
        if (first_observation) change_the_lists();
        break;
      case kB: event("b"); break;
      case kC: event("c"); break;
      case kD:
        event("d_enter");
        // What an action calls runs at once, before the rest of the action.
        event("nested");
        draw("nested");
        event("d_exit");
        break;
      case kE:
        event("e");
        remove(4, kE);  // the last on its list, which still gets its frame update
        break;
      case kG: event("g"); break;
      case kObjectCount: EXPECT(false); break;
    }
  }

  // A's one change: B off its own list before its turn, D after A on the same
  // list, G in front of A (already passed), C on a list already run and E on one
  // still to come.
  void change_the_lists() {
    remove(2, kB);
    zcls::push_back(2, &objects_[kD]);
    zcls::push_front(2, &objects_[kG]);
    zcls::push_back(0, &objects_[kC]);
    zcls::push_back(4, &objects_[kE]);
    // List 4's request was made before E was on it, so it has to be made again.
    // The lists at or behind the cursor have no request left to change.
    if (is_candidate_) {
      scheduler_.invalidate(list_dependencies_[4]);
      scheduler_.request(list_dependencies_[4], WorkKey{sample_, Phase::kActionLists, 4});
    }
  }
  void remove(int priority, ObjectId object) { zcls::list_remove(priority, &objects_[object]); }

  void barrier() {
    if (is_observed()) event("barrier");
  }

  // What reads the world after its lists have run, as a camera or the HUD does.
  void observe() {
    if (!is_observed()) return;
    event("observer");
    draw("observer");
    record_(observation_, "event", "sample", "number_u32", sample_);
    ++observation_;
    next_order_ = 0;
  }

  void request_observation(uint32_t sample) {
    for (int priority = 0; priority < kActionListCount; ++priority)
      scheduler_.request(list_dependencies_[priority], WorkKey{sample, Phase::kActionLists, priority});
    scheduler_.request(observer_dependency_, WorkKey{sample, Phase::kObservers, 0});
  }

  void visit(const WorkKey& key) {
    sample_ = static_cast<uint32_t>(key.sample);
    if (key.phase == Phase::kActionLists) {
      run_one_action_list(key.priority);
      return;
    }
    observe();
    if (observation_ < kObservedSamples.size()) request_observation(kObservedSamples[observation_]);
  }

  const bool is_candidate_;
  const Record& record_;
  std::array<zcls::Node, kObjectCount> objects_{};
  ActionListScope lists_;
  Scheduler scheduler_;
  std::array<Dependency, kActionListCount> list_dependencies_{};
  Dependency observer_dependency_;
  uint32_t admitted_samples_ = 0;
  uint32_t sample_ = 0;
  uint32_t observation_ = 0;
  uint32_t next_order_ = 0;
};

struct FakeClock : platform::Clock {
  uint32_t now_ms = 1000;
  uint32_t ticks_ms() override { return now_ms; }
};

// The same three samples, admitted by the real timer over different frames.
void run_live_order(bool is_candidate, const Record& record,
                    const std::vector<uint32_t>& frame_milliseconds) {
  const ztimer::State saved_timer = ztimer::state();
  FakeClock clock;
  ztimer::state() = ztimer::State{};
  ztimer::set_clock(&clock);
  ztimer::init();
  {
    mech3::FixedStep fixed_step;
    const auto live_order = std::make_unique<LiveOrder>(is_candidate, record);
    for (const uint32_t milliseconds : frame_milliseconds) {
      clock.now_ms += milliseconds;
      ztimer::update();
      live_order->admit(fixed_step.feed(ztimer::state().dt));
    }
    live_order->finish();
  }
  ztimer::set_clock(nullptr);
  ztimer::state() = saved_timer;
}

// --- Sparse work: many objects with nothing to do ---

constexpr size_t kDormantObjects = 1000;
constexpr int kDormantList = 2;
constexpr int kTerminalList = 4;
constexpr uint32_t kAdvances = 3;  // the same for every span, so counts can be compared

struct SparseWork {
  uint32_t sample = 0;
  uint32_t terminal_sample = 0;  // 0: nothing ever happens
  uint32_t idle_visits = 0;
  uint32_t frame_updates = 0;
  std::vector<uint32_t> commit_samples;
};
SparseWork* g_sparse_work = nullptr;

void run_dormant_object(zcls::Node*) { ++g_sparse_work->idle_visits; }

void run_terminal_object(zcls::Node*) {
  SparseWork& work = *g_sparse_work;
  if (work.sample != work.terminal_sample) {
    ++work.idle_visits;
    return;
  }
  work.commit_samples.push_back(work.sample);
  crt::msvc_rand();
}

void count_frame_update(void*) { ++g_sparse_work->frame_updates; }

void run_sparse_work(bool is_candidate, const Record& record, uint32_t span, bool has_terminal) {
  SparseWork work;
  work.terminal_sample = has_terminal ? span : 0;
  g_sparse_work = &work;
  std::vector<zcls::Node> dormant(kDormantObjects);
  zcls::Node terminal{};
  const ActionListScope lists(nullptr, count_frame_update);
  for (zcls::Node& node : dormant) {
    set_active_action(node, run_dormant_object);
    zcls::push_back(kDormantList, &node);
  }
  set_active_action(terminal, run_terminal_object);
  zcls::push_back(kTerminalList, &terminal);

  Scheduler scheduler(Limits{kDormantObjects + 1}, [&](const WorkKey& key) {
    work.sample = static_cast<uint32_t>(key.sample);
    run_one_action_list(key.priority);
  });
  if (is_candidate) {
    for (size_t i = 0; i < kDormantObjects; ++i) EXPECT(scheduler.add_dependency().has_value());
    const std::optional<Dependency> terminal_dependency = scheduler.add_dependency();
    EXPECT(terminal_dependency.has_value());
    if (has_terminal && terminal_dependency)
      scheduler.request(*terminal_dependency, WorkKey{span, Phase::kActionLists, kTerminalList});
    for (uint32_t advance = 1; advance <= kAdvances; ++advance)
      scheduler.advance(uint64_t{span} * advance / kAdvances);
  } else {
    for (work.sample = 1; work.sample <= span; ++work.sample) zcls::run_action_lists();
  }
  EXPECT(scheduler.halt() == Halt::kNone);
  EXPECT(scheduler.pending() == 0);

  // The results, the same for both roles.
  record(0, "final", "terminal", "commits_u32", static_cast<uint32_t>(work.commit_samples.size()));
  record(0, "final", "terminal", "sample_u32",
         work.commit_samples.empty() ? 0 : work.commit_samples.back());
  record(0, "final", "rng", "state_u32", crt::msvc_rand_state());
  // What it took, which is meant to differ.
  const physics_scheduler::WorkCounts& counts = scheduler.counts();
  record(0, "work", "objects", "idle_visits_u32", work.idle_visits);
  record(0, "work", "objects", "frame_updates_u32", work.frame_updates);
  record(0, "work", "scheduler", "advances_u32", counts.advances);
  record(0, "work", "scheduler", "visits_u32", counts.visits);
  record(0, "work", "scheduler", "queue_inserts_u32", counts.queue_inserts);
  record(0, "work", "scheduler", "queue_erases_u32", counts.queue_erases);
  record(0, "work", "scheduler", "retries_u32", counts.retries);
  g_sparse_work = nullptr;
}

}  // namespace

bool run_scenario(const std::string& scenario, bool is_candidate, const Record& record) {
  if (scenario == "scheduler_order_one_frame_v1") {
    run_live_order(is_candidate, record, {100});
  } else if (scenario == "scheduler_order_split_v1") {
    run_live_order(is_candidate, record, {34, 34, 34});
  } else if (scenario == "scheduler_order_irregular_v1") {
    run_live_order(is_candidate, record, {17, 17, 60, 10});
  } else if (scenario == "scheduler_idle_30_v1") {
    run_sparse_work(is_candidate, record, 30, false);
  } else if (scenario == "scheduler_idle_300_v1") {
    run_sparse_work(is_candidate, record, 300, false);
  } else if (scenario == "scheduler_idle_3000_v1") {
    run_sparse_work(is_candidate, record, 3000, false);
  } else if (scenario == "scheduler_terminal_30_v1") {
    run_sparse_work(is_candidate, record, 30, true);
  } else if (scenario == "scheduler_terminal_300_v1") {
    run_sparse_work(is_candidate, record, 300, true);
  } else if (scenario == "scheduler_terminal_3000_v1") {
    run_sparse_work(is_candidate, record, 3000, true);
  } else {
    return false;
  }
  return true;
}

}  // namespace physics_scheduler_pair
