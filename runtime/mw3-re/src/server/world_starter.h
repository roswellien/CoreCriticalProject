#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

#include "server/world_process.h"

namespace mw3server::detail {

// What one start came to. Without a child it failed, and left nothing behind.
struct FinishedWorldStart {
  PlatformChildPtr child;
  std::filesystem::path scratch_dir;  // owned by whoever takes this over
  WorldLoadRequest request;           // as the child got it, with its scratch folder
};

// Starts world processes on a thread of its own. The operating system can hold a
// process start for many seconds, for example while a virus scanner checks the
// file, and the server must keep answering its players meanwhile.
//
// The thread lives as long as this object, not only for one start: Linux kills
// the world when the thread that started it ends (PR_SET_PDEATHSIG).
//
// Every member function belongs to the one thread that owns this object.
class WorldStarter {
 public:
  using TimePoint = WorldProcess::TimePoint;

  explicit WorldStarter(SpawnWorldChild spawn_child);
  // Never waits for a start that is still held. The held start then ends its
  // late child and removes the scratch folder by itself.
  ~WorldStarter();

  WorldStarter(const WorldStarter&) = delete;
  WorldStarter& operator=(const WorldStarter&) = delete;

  // Begins one start and returns at once. The request needs no scratch folder
  // yet. False if a start is under way or there is no thread to do it.
  bool begin(const WorldLoadRequest& request);

  // From begin() until take_finished() has handed the outcome over.
  bool is_starting() const { return is_starting_; }

  // Hands over the outcome of the start if there is one yet. Never waits.
  bool take_finished(FinishedWorldStart* out);

  // Waits for the outcome, at most until the deadline. False if there is none.
  bool wait_until_finished(TimePoint deadline);

 private:
  struct Shared;

  static void run(const std::shared_ptr<Shared>& shared);

  // Shared with the thread, which can outlive this object during a held start.
  std::shared_ptr<Shared> shared_;
  std::thread thread_;
  bool is_starting_ = false;
};

}  // namespace mw3server::detail
