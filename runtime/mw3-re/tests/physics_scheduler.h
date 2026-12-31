#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

// Test only (#1155, PR 2 of 5): decides when demanded physics work runs. The
// game does not use it; missions still run every fixed step (docs/fixed-step.md).
//
// Elapsed time only moves a horizon. Work runs when something asked for it, in
// the order the original's step would have reached it. Anything the scheduler
// cannot place exactly stops the run, because guessing would change gameplay.
namespace physics_scheduler {

// The parts of one 1/30 s sample that can be asked for, in the step's order.
enum class Phase { kActionLists, kObservers };

// The original's action lists, 0 first (zcls::run_action_lists).
constexpr int kActionListCount = 6;

// One place in the original's order. Objects inside an action list have no key
// of their own: the live list decides their order when the visit runs.
struct WorkKey {
  uint64_t sample = 0;  // the mission's admitted 1/30 s steps, the first is 1
  Phase phase = Phase::kActionLists;
  int priority = 0;  // the action list's number; 0 for kObservers
};
bool operator==(const WorkKey& left, const WorkKey& right);
bool operator<(const WorkKey& left, const WorkKey& right);

// Something whose future can be asked for. A slot is reused after removal, so a
// handle also names its generation and the epoch (mission) it belongs to.
struct Dependency {
  size_t slot = 0;
  uint64_t generation = 0;
  uint64_t epoch = 0;
};

enum class Halt {
  kNone,
  kPastEvent,        // work asked for behind what already ran
  kUnsupportedWork,  // a key no phase covers
  kStaleDependency,  // a removed dependency, a reused slot or an earlier epoch
  kCapacity,         // more live dependencies than allowed
  kCounterOverflow,  // a generation or epoch would repeat
  kCycle,            // a visit asked for itself, or advanced the horizon
  kMissedDeadline,   // changed work was reached before it was asked for again
  kHorizonReversed,
};

struct Limits {
  size_t live_dependencies = 0;
  // The last generation and epoch allowed; tests lower it to reach the overflow.
  uint64_t largest_counter = UINT64_MAX;
};

// What the scheduler itself did, kept apart from gameplay results.
struct WorkCounts {
  uint32_t advances = 0;
  uint32_t visits = 0;
  uint32_t queue_inserts = 0;
  uint32_t queue_erases = 0;
  uint32_t retries = 0;  // stale requests asked for again
};

class Scheduler {
 public:
  using Visit = std::function<void(const WorkKey& key)>;

  Scheduler(Limits limits, Visit visit);

  // Nothing when the scheduler has halted, or halts on this call.
  std::optional<Dependency> add_dependency();
  // A deleted object: its request goes with it and nothing waits for it.
  void remove_dependency(const Dependency& dependency);

  // Asks for the dependency's work at `key`, in place of any request it has
  // pending. Requests for one key share a single visit. Asking again for the
  // work it last had done changes nothing, unless invalidate() came between:
  // the result is out of date and too late to redo, so that stops the run.
  void request(const Dependency& dependency, const WorkKey& key);
  void cancel(const Dependency& dependency);
  // What the dependency's work was based on has changed. A pending request keeps
  // its deadline but may not run: ask again or cancel before the horizon reaches
  // it. Work already done no longer answers a repeated request.
  void invalidate(const Dependency& dependency);

  // Runs the requested work up to and including sample `horizon`.
  void advance(uint64_t horizon);
  // A new mission or a loaded game: every handle and request ends here.
  void reset();

  Halt halt() const { return halt_; }
  size_t pending() const { return queue_.size(); }
  const WorkCounts& counts() const { return counts_; }

 private:
  struct Slot {
    uint64_t generation = 0;
    bool live = false;
    std::optional<WorkKey> pending;
    bool pending_is_stale = false;
    std::optional<WorkKey> last_done;
  };
  struct QueuedRequest {
    WorkKey key;
    size_t slot = 0;
    bool operator<(const QueuedRequest& other) const {
      return std::tie(key, slot) < std::tie(other.key, other.slot);
    }
  };

  void stop(Halt reason);
  // Null, after a halt, when the handle no longer names a live dependency.
  Slot* find_live(const Dependency& dependency);
  void erase_pending(size_t slot_index);
  bool is_behind(const WorkKey& key) const;
  void run_next_visit();

  Limits limits_;
  Visit visit_;
  std::vector<Slot> slots_;
  std::vector<size_t> free_slots_;
  std::set<QueuedRequest> queue_;  // at most one request per live dependency
  uint64_t epoch_ = 0;
  uint64_t horizon_ = 0;
  std::optional<WorkKey> last_visit_;
  bool visiting_ = false;
  Halt halt_ = Halt::kNone;
  WorkCounts counts_;
};

}  // namespace physics_scheduler
