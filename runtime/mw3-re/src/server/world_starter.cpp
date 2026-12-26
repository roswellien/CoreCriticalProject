#include "server/world_starter.h"

#include <condition_variable>
#include <cwctype>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace mw3server::detail {
namespace {

bool path_component_equal(const std::filesystem::path& a, const std::filesystem::path& b) {
#if defined(_WIN32)
  const std::wstring wa = a.native();
  const std::wstring wb = b.native();
  if (wa.size() != wb.size()) return false;
  for (size_t i = 0; i < wa.size(); ++i) {
    if (std::towlower(static_cast<std::wint_t>(wa[i])) !=
        std::towlower(static_cast<std::wint_t>(wb[i]))) {
      return false;
    }
  }
  return true;
#else
  return a == b;
#endif
}

// Returns true if candidate is equal to or nested inside root (or if either path
// cannot be safely normalized). Checks existing ancestors with equivalent() so
// symlinks, junctions, and case aliases cannot place scratch inside game_root.
bool is_same_or_inside(const std::filesystem::path& candidate, const std::filesystem::path& root) {
  std::error_code ec;
  const std::filesystem::path candidate_canon = std::filesystem::weakly_canonical(candidate, ec);
  if (ec) return true;
  const std::filesystem::path root_canon = std::filesystem::weakly_canonical(root, ec);
  if (ec) return true;

  for (std::filesystem::path cur = candidate_canon; !cur.empty();) {
    std::error_code exist_ec;
    if (std::filesystem::exists(cur, exist_ec) && !exist_ec) {
      std::error_code eq_ec;
      if (std::filesystem::equivalent(cur, root_canon, eq_ec) && !eq_ec) {
        return true;
      }
    }
    const std::filesystem::path parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }

  auto root_it = root_canon.begin();
  auto cand_it = candidate_canon.begin();
  for (; root_it != root_canon.end(); ++root_it) {
    if (root_it->empty()) continue;
    while (cand_it != candidate_canon.end() && cand_it->empty()) ++cand_it;
    if (cand_it == candidate_canon.end()) return false;
    if (!path_component_equal(*root_it, *cand_it)) return false;
    ++cand_it;
  }
  return true;
}

void remove_scratch(const std::filesystem::path& scratch_dir) {
  if (scratch_dir.empty()) return;
  std::error_code ec;
  std::filesystem::remove_all(scratch_dir, ec);
}

// Ends a child that nobody wants any more. Its scratch folder stays if the child
// does not end, because it may still be using it.
void discard(FinishedWorldStart start) {
  if (start.child) {
    force_terminate_child(start.child.get());
    if (!wait_for_child_exit_bounded(start.child.get(), WorldProcess::kForceKillReapWait)) return;
  }
  remove_scratch(start.scratch_dir);
}

}  // namespace

struct WorldStarter::Shared {
  SpawnWorldChild spawn_child;  // used by the thread only

  std::mutex mutex;
  std::condition_variable changed;
  // All below are guarded by the mutex.
  std::optional<WorldLoadRequest> wanted;
  std::optional<FinishedWorldStart> finished;
  std::filesystem::path scratch_dir_in_use;  // of a start that has not finished
  bool is_closed = false;

  FinishedWorldStart start_world(WorldLoadRequest request);
};

FinishedWorldStart WorldStarter::Shared::start_world(WorldLoadRequest request) {
  FinishedWorldStart failed;

  std::filesystem::path exe_path;
  if (!resolve_sibling_world_executable(&exe_path)) return failed;

  std::filesystem::path scratch_dir;
  if (!create_private_scratch_dir(&scratch_dir)) return failed;
  bool is_wanted = false;
  {
    const std::lock_guard<std::mutex> lock(mutex);
    scratch_dir_in_use = scratch_dir;
    is_wanted = !is_closed;
  }

  request.scratch_dir = scratch_dir.u8string();
  std::vector<uint8_t> encoded_request;
  const bool is_startable =
      is_wanted && !is_same_or_inside(scratch_dir, std::filesystem::u8path(request.game_root)) &&
      encode_world_request(request, &encoded_request);
  PlatformChildPtr child;
  if (is_startable) {
    child = spawn_child(exe_path, scratch_dir, encoded_request.data(), encoded_request.size());
  }
  if (!child) {
    remove_scratch(scratch_dir);
    return failed;
  }
  return FinishedWorldStart{std::move(child), std::move(scratch_dir), std::move(request)};
}

WorldStarter::WorldStarter(SpawnWorldChild spawn_child) : shared_(std::make_shared<Shared>()) {
  shared_->spawn_child = std::move(spawn_child);
}

WorldStarter::~WorldStarter() {
  if (!thread_.joinable()) return;

  std::optional<FinishedWorldStart> unclaimed;
  std::filesystem::path held_scratch_dir;
  bool is_held = false;
  {
    const std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->is_closed = true;
    unclaimed = std::move(shared_->finished);
    shared_->finished.reset();
    is_held = is_starting_ && !unclaimed;
    if (is_held) held_scratch_dir = shared_->scratch_dir_in_use;
  }
  shared_->changed.notify_all();

  if (is_held) {
    interrupt_held_spawn(thread_.native_handle());
    thread_.detach();
    // The server is about to exit, which also ends the held start, so this may
    // be the last chance to remove the folder. The world cannot need it: the
    // thread ends a world that starts from here on.
    remove_scratch(held_scratch_dir);
    return;
  }
  if (unclaimed) discard(std::move(*unclaimed));
  thread_.join();
}

bool WorldStarter::begin(const WorldLoadRequest& request) {
  if (is_starting_) return false;
  if (!thread_.joinable()) {
    try {
      thread_ = std::thread([shared = shared_] { run(shared); });
    } catch (const std::system_error&) {
      return false;
    }
  }
  {
    const std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->wanted = request;
  }
  shared_->changed.notify_all();
  is_starting_ = true;
  return true;
}

bool WorldStarter::take_finished(FinishedWorldStart* out) {
  const std::lock_guard<std::mutex> lock(shared_->mutex);
  if (!shared_->finished) return false;
  *out = std::move(*shared_->finished);
  shared_->finished.reset();
  is_starting_ = false;
  return true;
}

bool WorldStarter::wait_until_finished(TimePoint deadline) {
  std::unique_lock<std::mutex> lock(shared_->mutex);
  return shared_->changed.wait_until(lock, deadline,
                                     [this] { return shared_->finished.has_value(); });
}

void WorldStarter::run(const std::shared_ptr<Shared>& shared) {
  std::unique_lock<std::mutex> lock(shared->mutex);
  for (;;) {
    shared->changed.wait(lock, [&] { return shared->is_closed || shared->wanted; });
    if (shared->is_closed) return;
    WorldLoadRequest request = std::move(*shared->wanted);
    shared->wanted.reset();

    lock.unlock();
    FinishedWorldStart start = shared->start_world(std::move(request));
    lock.lock();

    shared->scratch_dir_in_use.clear();
    if (shared->is_closed) {
      lock.unlock();
      discard(std::move(start));
      return;
    }
    shared->finished = std::move(start);
    shared->changed.notify_all();
  }
}

}  // namespace mw3server::detail
