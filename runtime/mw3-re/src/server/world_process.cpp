#include "server/world_process.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

#include "server/world_starter.h"

namespace mw3server {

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
  if (bytes_received_ < kWorldReadyFrameBytes) {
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

WorldReplyStatus WorldReplyAccumulator::finish_eof() {
  if (status_ == WorldReplyStatus::kNeedMore) {
    status_ = WorldReplyStatus::kPartial;
  }
  return status_;
}

WorldProcess::WorldProcess(detail::SpawnWorldChild spawn_child)
    : starter_(std::make_unique<detail::WorldStarter>(std::move(spawn_child))) {}

WorldProcess::~WorldProcess() {
  cleanup();
}

bool WorldProcess::running() const {
  return child_ != nullptr || starter_->is_starting();
}

bool WorldProcess::start(const std::filesystem::path& game_root, uint64_t generation,
                         const WorldPilotIds& pilot_ids,
                         const mech3::DedicatedMap& map, const znet::DedicatedRules& rules,
                         const znet::DedicatedMechWishes& mechs) {
  if (running()) {
    return false;
  }

  clear_ready_state();
  remove_owned_scratch();
  stop_deadline_set_ = false;
  force_terminated_ = false;
  start_failed_ = false;
  state_ = WorldProcessState::kFailed;

  WorldLoadRequest request;
  request.generation = generation;
  request.pilot_ids = pilot_ids;
  request.map_name = map.map.id;
  request.game_root = game_root.u8string();
  request.rules = rules;
  request.mechs = mechs;
  const bool is_valid = generation != 0 && detail::has_distinct_valid_pilots(pilot_ids) &&
                        game_root.is_absolute() && detail::is_valid_wire_path(request.game_root);
  if (!is_valid || !starter_->begin(request)) {
    return false;
  }

  active_request_ = std::move(request);
  state_ = WorldProcessState::kLoading;
  return true;
}

// Takes over the outcome of a start, in kLoading or in kStopping. False while
// the start is still under way.
bool WorldProcess::take_finished_start() {
  detail::FinishedWorldStart start;
  if (!starter_->take_finished(&start)) {
    return false;
  }
  child_ = std::move(start.child);
  owned_scratch_dir_ = std::move(start.scratch_dir);
  // The time to wait for the start is over; a child gets its own to exit.
  stop_deadline_set_ = false;

  if (state_ == WorldProcessState::kStopping) {
    begin_child_teardown();
  } else if (child_) {
    active_request_ = std::move(start.request);
    reply_stream_.reset(active_request_);
  } else {
    start_failed_ = true;
    state_ = WorldProcessState::kFailed;
  }
  return true;
}

WorldProcessState WorldProcess::poll() {
  if (state_ == WorldProcessState::kIdle) {
    return state_;
  }
  if (starter_->is_starting() && !take_finished_start()) {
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
    } else if (!send_waiting_orders() || !read_reports() || has_hung()) {
      clear_ready_state();
      state_ = WorldProcessState::kFailed;
      begin_child_teardown();
    }
    return state_;
  }

  // kLoading: drain at most kWorldReadyFrameBytes + 1 bytes without blocking.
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
      reply_stream_.finish_eof();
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

  const WorldReplyStatus reply_status = reply_stream_.status();
  if (!read_error && reply_status == WorldReplyStatus::kNeedMore) {
    return state_;
  }
  if (read_error || reply_status != WorldReplyStatus::kReady) {
    clear_ready_state();
    state_ = WorldProcessState::kFailed;
    begin_child_teardown();
    return state_;
  }

  ready_reply_ = reply_stream_.reply();
  has_ready_reply_ = true;
  for (size_t i = 0; i < place_mechs_.size(); ++i) place_mechs_[i] = ready_reply_.pilots[i].mech;
  state_ = WorldProcessState::kReady;
  return state_;
}

void WorldProcess::cancel() {
  clear_ready_state();
  active_request_ = WorldLoadRequest{};
  start_failed_ = false;

  if (starter_->is_starting()) {
    state_ = WorldProcessState::kStopping;
    if (!take_finished_start()) {
      if (!stop_deadline_set_) {
        stop_deadline_ = Clock::now() + kDefaultCancelGrace;
        stop_deadline_set_ = true;
      }
      return;
    }
  }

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
  if (starter_->is_starting() && starter_->wait_until_finished(stop_deadline_)) {
    cancel();  // now there is a child to stop, or the start has failed
  }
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
  waiting_orders_.clear();
  unread_report_.clear();
  has_new_state_ = false;
  craters_.clear();
  place_mechs_ = {};
  is_stepping_ = false;
}

bool WorldProcess::has_hung() const {
  return is_stepping_ && Clock::now() - last_report_at_ >= kMostSilence;
}

void WorldProcess::start_steps() {
  if (state_ != WorldProcessState::kReady) return;
  is_stepping_ = true;
  last_report_at_ = Clock::now();
  append_world_order(WorldOrder{WorldOrderKind::kStart, 0, 0, {}, {}}, &waiting_orders_);
}

void WorldProcess::restart_controls(uint8_t place, uint32_t pilot_id) {
  if (state_ != WorldProcessState::kReady) return;
  append_world_order(WorldOrder{WorldOrderKind::kPilot, place, pilot_id, {}, {}},
                     &waiting_orders_);
}

void WorldProcess::set_new_pilot(uint8_t place, uint32_t pilot_id,
                                 const znet::DedicatedLoadoutChoice& choice) {
  if (state_ != WorldProcessState::kReady) return;
  append_world_order(WorldOrder{WorldOrderKind::kNewPilot, place, pilot_id, {}, choice},
                     &waiting_orders_);
}

void WorldProcess::remove_pilot(uint8_t place, uint32_t pilot_id) {
  if (state_ != WorldProcessState::kReady) return;
  append_world_order(WorldOrder{WorldOrderKind::kPilotLeft, place, pilot_id, {}, {}},
                     &waiting_orders_);
}

void WorldProcess::send_controls(uint8_t place, uint32_t step,
                                 const znet::DedicatedControls& controls) {
  // Some three seconds of all pilots' controls. Later ones replace them.
  constexpr size_t kMaxWaitingBytes =
      3 * znet::kDedicatedStepsPerSecond * znet::kDedicatedPlaces * kWorldOrderFrameBytes;
  const bool is_stuck = waiting_orders_.size() >= kMaxWaitingBytes;
  if (state_ != WorldProcessState::kReady || is_stuck) return;
  append_world_order(WorldOrder{WorldOrderKind::kControls, place, step, controls, {}},
                     &waiting_orders_);
}

void WorldProcess::flush_orders() {
  if (state_ == WorldProcessState::kReady) send_waiting_orders();
}

bool WorldProcess::take_state(znet::DedicatedWorldState* out) {
  if (!has_new_state_) return false;
  *out = newest_state_;
  has_new_state_ = false;
  return true;
}

bool WorldProcess::send_waiting_orders() {
  if (waiting_orders_.empty()) return true;
  size_t bytes_written = 0;
  if (!detail::write_child_orders_nonblocking(child_.get(), waiting_orders_.data(),
                                              waiting_orders_.size(), &bytes_written)) {
    return false;
  }
  waiting_orders_.erase(waiting_orders_.begin(),
                        waiting_orders_.begin() + static_cast<std::ptrdiff_t>(bytes_written));
  return true;
}

// Takes what the world has sent and keeps the newest state and every crater.
// False if the pipe is closed or broken, or holds anything but reports in order.
bool WorldProcess::read_reports() {
  // More than a pipe holds after a long pause of this server, but bounded.
  constexpr int kMaxReads = 128;
  for (int i = 0; i < kMaxReads; ++i) {
    uint8_t buffer[8192];
    size_t bytes_read = 0;
    bool is_closed = false;
    if (!detail::read_child_reply_nonblocking(child_.get(), buffer, sizeof(buffer), &bytes_read,
                                              &is_closed)) {
      return false;
    }
    if (is_closed) return false;
    if (bytes_read == 0) return true;
    last_report_at_ = Clock::now();

    unread_report_.insert(unread_report_.end(), buffer, buffer + bytes_read);
    size_t used = 0;
    while (unread_report_.size() - used >= kWorldReportPrefixBytes) {
      const uint8_t* frame = unread_report_.data() + used;
      size_t payload_bytes = 0;
      if (!read_world_report_prefix(frame, &payload_bytes)) return false;
      const size_t frame_bytes = kWorldReportPrefixBytes + payload_bytes;
      if (unread_report_.size() - used < frame_bytes) break;
      WorldReport report;
      const uint8_t* payload = frame + kWorldReportPrefixBytes;
      if (!decode_world_report_payload(payload, payload_bytes, &report)) return false;
      used += frame_bytes;
      if (report.mech_place != znet::kNoPlace) place_mechs_[report.mech_place] = report.mech;
      const bool has_started = report.state.step != 0;
      if (!has_started) continue;
      newest_state_ = report.state;
      has_new_state_ = true;
      if (report.crater_number == 0) continue;
      const bool is_next = report.crater_number == craters_.size() + 1 &&
                           craters_.size() < znet::kDedicatedMaxCraters;
      if (!is_next) return false;
      craters_.push_back(report.crater);
    }
    unread_report_.erase(unread_report_.begin(),
                        unread_report_.begin() + static_cast<std::ptrdiff_t>(used));
  }
  return true;
}

}  // namespace mw3server
