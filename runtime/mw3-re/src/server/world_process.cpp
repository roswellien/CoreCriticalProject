#include "server/world_process.h"

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace mw3server {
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
bool is_same_or_inside(const std::filesystem::path& candidate,
                       const std::filesystem::path& root) {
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

}  // namespace

void WorldReplyAccumulator::reset(const WorldLoadRequest& expected_request) {
  expected_request_ = expected_request;
  buffer_.fill(0);
  bytes_received_ = 0;
  status_ = WorldReplyStatus::kNeedMore;
  reply_ = WorldReadyReply{};
}

WorldReplyStatus WorldReplyAccumulator::feed(const uint8_t* data, size_t size) {
  if (status_ != WorldReplyStatus::kNeedMore) {
    return status_;
  }
  if (size == 0) {
    return status_;
  }
  if (data == nullptr) {
    status_ = WorldReplyStatus::kMalformed;
    return status_;
  }
  if (size > kWorldReadyFrameBytes - bytes_received_) {
    status_ = WorldReplyStatus::kSurplus;
    return status_;
  }
  std::memcpy(buffer_.data() + bytes_received_, data, size);
  bytes_received_ += size;
  return status_;
}

WorldReplyStatus WorldReplyAccumulator::finish_eof() {
  if (status_ != WorldReplyStatus::kNeedMore) {
    return status_;
  }
  if (bytes_received_ < kWorldReadyFrameBytes) {
    status_ = WorldReplyStatus::kPartial;
    return status_;
  }

  WorldReadyReply decoded;
  if (!decode_world_ready(buffer_.data(), bytes_received_, &decoded)) {
    status_ = WorldReplyStatus::kMalformed;
    return status_;
  }
  if (!world_ready_matches_request(expected_request_, decoded)) {
    status_ = WorldReplyStatus::kMismatch;
    return status_;
  }

  reply_ = decoded;
  status_ = WorldReplyStatus::kReady;
  return status_;
}

WorldProcess::~WorldProcess() {
  cleanup();
}

bool WorldProcess::start(const std::filesystem::path& game_root, uint64_t generation,
                         const std::array<uint32_t, 2>& pilot_ids) {
  if (running()) {
    return false;
  }

  clear_ready_state();
  remove_owned_scratch();
  stop_deadline_set_ = false;
  force_terminated_ = false;
  state_ = WorldProcessState::kFailed;

  if (generation == 0 || game_root.empty() || !game_root.is_absolute()) {
    return false;
  }

  std::filesystem::path exe_path;
  if (!detail::resolve_sibling_world_executable(&exe_path)) {
    return false;
  }

  std::filesystem::path scratch_dir;
  if (!detail::create_private_scratch_dir(&scratch_dir)) {
    return false;
  }
  owned_scratch_dir_ = scratch_dir;

  if (is_same_or_inside(owned_scratch_dir_, game_root)) {
    remove_owned_scratch();
    return false;
  }

  WorldLoadRequest request;
  request.generation = generation;
  request.pilot_ids = pilot_ids;
  request.map_name = std::string(kFixedWorldMap);
  request.game_root = game_root.u8string();
  request.scratch_dir = owned_scratch_dir_.u8string();

  std::vector<uint8_t> encoded_request;
  if (!encode_world_request(request, &encoded_request)) {
    remove_owned_scratch();
    return false;
  }

  detail::PlatformChildPtr spawned = detail::spawn_world_child(
      exe_path, owned_scratch_dir_, encoded_request.data(), encoded_request.size());
  if (!spawned) {
    remove_owned_scratch();
    return false;
  }

  child_ = std::move(spawned);
  active_request_ = std::move(request);
  reply_stream_.reset(active_request_);
  state_ = WorldProcessState::kLoading;
  return true;
}

WorldProcessState WorldProcess::poll() {
  if (state_ == WorldProcessState::kIdle) {
    return state_;
  }

  if (state_ == WorldProcessState::kStopping || state_ == WorldProcessState::kFailed) {
    if (child_) {
      if (detail::try_reap_child_nonblocking(child_.get())) {
        finish_reaped_child();
        if (state_ == WorldProcessState::kStopping) {
          state_ = WorldProcessState::kIdle;
        }
      } else if (stop_deadline_set_ && !force_terminated_ && Clock::now() >= stop_deadline_) {
        detail::force_terminate_child(child_.get());
        force_terminated_ = true;
        if (detail::try_reap_child_nonblocking(child_.get())) {
          finish_reaped_child();
          if (state_ == WorldProcessState::kStopping) {
            state_ = WorldProcessState::kIdle;
          }
        }
      }
    } else if (state_ == WorldProcessState::kStopping) {
      remove_owned_scratch();
      state_ = WorldProcessState::kIdle;
    }
    return state_;
  }

  if (state_ == WorldProcessState::kReady) {
    if (!child_ || detail::try_reap_child_nonblocking(child_.get())) {
      finish_reaped_child();
      clear_ready_state();
      state_ = WorldProcessState::kFailed;
    }
    return state_;
  }

  // kLoading: drain at most kWorldReadyFrameBytes + 1 bytes without blocking.
  bool reply_eof = false;
  bool read_error = false;
  constexpr size_t kMaxPollReadIterations = kWorldReadyFrameBytes + 2;
  for (size_t iter = 0; iter < kMaxPollReadIterations; ++iter) {
    const size_t remaining_with_surplus =
        (kWorldReadyFrameBytes + 1) -
        std::min(reply_stream_.bytes_received(), kWorldReadyFrameBytes);
    uint8_t chunk[kWorldReadyFrameBytes + 1] = {};
    size_t bytes_read = 0;
    bool chunk_eof = false;
    if (!detail::read_child_reply_nonblocking(child_.get(), chunk, remaining_with_surplus,
                                              &bytes_read, &chunk_eof)) {
      read_error = true;
      break;
    }
    if (bytes_read > 0) {
      const WorldReplyStatus feed_status = reply_stream_.feed(chunk, bytes_read);
      if (feed_status != WorldReplyStatus::kNeedMore) {
        break;
      }
    }
    if (chunk_eof) {
      reply_eof = true;
      break;
    }
    if (bytes_read == 0) {
      break;
    }
  }

  // A child that has already exited can never become ready.
  if (detail::try_reap_child_nonblocking(child_.get())) {
    finish_reaped_child();
    clear_ready_state();
    state_ = WorldProcessState::kFailed;
    return state_;
  }

  if (read_error || reply_stream_.status() != WorldReplyStatus::kNeedMore) {
    clear_ready_state();
    state_ = WorldProcessState::kFailed;
    begin_child_teardown();
    return state_;
  }

  if (!reply_eof) {
    return state_;
  }

  const WorldReplyStatus final_status = reply_stream_.finish_eof();
  if (final_status != WorldReplyStatus::kReady) {
    clear_ready_state();
    state_ = WorldProcessState::kFailed;
    begin_child_teardown();
    return state_;
  }

  // Re-verify child liveness immediately before reporting readiness.
  if (detail::try_reap_child_nonblocking(child_.get())) {
    finish_reaped_child();
    clear_ready_state();
    state_ = WorldProcessState::kFailed;
    return state_;
  }

  detail::close_child_reply(child_.get());
  ready_reply_ = reply_stream_.reply();
  has_ready_reply_ = true;
  state_ = WorldProcessState::kReady;
  return state_;
}

void WorldProcess::cancel() {
  clear_ready_state();
  active_request_ = WorldLoadRequest{};

  if (!child_) {
    remove_owned_scratch();
    stop_deadline_set_ = false;
    force_terminated_ = false;
    state_ = WorldProcessState::kIdle;
    return;
  }

  state_ = WorldProcessState::kStopping;
  begin_child_teardown();
  if (!child_) {
    state_ = WorldProcessState::kIdle;
  }
}

void WorldProcess::cleanup() {
  cancel();
  if (!child_) {
    return;
  }

  const TimePoint now = Clock::now();
  if (stop_deadline_set_ && now < stop_deadline_) {
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(stop_deadline_ - now);
    if (detail::wait_for_child_exit_bounded(child_.get(), remaining)) {
      finish_reaped_child();
      state_ = WorldProcessState::kIdle;
      return;
    }
  }

  if (!detail::try_reap_child_nonblocking(child_.get())) {
    if (!force_terminated_) {
      detail::force_terminate_child(child_.get());
      force_terminated_ = true;
    }
    if (detail::wait_for_child_exit_bounded(child_.get(), kForceKillReapWait)) {
      finish_reaped_child();
      state_ = WorldProcessState::kIdle;
      return;
    }
  } else {
    finish_reaped_child();
    state_ = WorldProcessState::kIdle;
    return;
  }

  // Keep ownership of the child handle, scratch directory, and kStopping state
  // until a later poll() or cleanup() verifies reap; this prevents a second
  // start() or premature scratch deletion while the process may still be alive.
  // In ~WorldProcess(), member destruction still releases the handle without
  // blocking or deleting the un-reaped scratch directory.
}

void WorldProcess::begin_child_teardown() {
  if (!child_) {
    return;
  }
  detail::close_child_stdin(child_.get());
  detail::close_child_reply(child_.get());
  if (detail::try_reap_child_nonblocking(child_.get())) {
    finish_reaped_child();
    return;
  }
  if (!stop_deadline_set_) {
    stop_deadline_ = Clock::now() + kDefaultCancelGrace;
    stop_deadline_set_ = true;
  }
}

void WorldProcess::finish_reaped_child() {
  child_.reset();
  stop_deadline_set_ = false;
  force_terminated_ = false;
  remove_owned_scratch();
}

void WorldProcess::remove_owned_scratch() {
  if (owned_scratch_dir_.empty()) {
    return;
  }
  std::error_code ec;
  std::filesystem::remove_all(owned_scratch_dir_, ec);
  owned_scratch_dir_.clear();
}

void WorldProcess::clear_ready_state() {
  ready_reply_ = WorldReadyReply{};
  has_ready_reply_ = false;
}

}  // namespace mw3server
