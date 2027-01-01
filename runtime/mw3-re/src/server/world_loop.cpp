#include "server/world_loop.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>

#include <timeapi.h>  // needs windows.h before it
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mw3server {
namespace {

using Clock = std::chrono::steady_clock;

constexpr Clock::duration kStepTime =
    std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) /
    znet::kDedicatedStepsPerSecond;
// After a longer hold-up than this (the computer slept, say) the world goes on
// from there. It does not run after the lost time.
constexpr Clock::duration kMostToCatchUp = kStepTime * 5;

#if defined(_WIN32)
// Windows wakes a sleeping thread only every 15.6 ms by default, half a step.
class PreciseSleep {
 public:
  PreciseSleep() { ::timeBeginPeriod(1); }
  ~PreciseSleep() { ::timeEndPeriod(1); }
  PreciseSleep(const PreciseSleep&) = delete;
  PreciseSleep& operator=(const PreciseSleep&) = delete;
};

HANDLE handle_of(int fd) { return reinterpret_cast<HANDLE>(::_get_osfhandle(fd)); }

bool make_nonblocking(int fd) {
  DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
  return ::SetNamedPipeHandleState(handle_of(fd), &mode, nullptr, nullptr) != FALSE;
}
#else
class PreciseSleep {};

bool make_nonblocking(int fd) {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

}  // namespace

WorldLoop::WorldLoop(RoundWorld* world, const znet::DedicatedRules& rules, int orders_fd,
                     int states_fd)
    : world_(world), orders_fd_(orders_fd), states_fd_(states_fd), rules_(rules) {}

bool WorldLoop::run(const volatile std::sig_atomic_t* stop_requested) {
  [[maybe_unused]] const PreciseSleep precise_sleep;

  Clock::time_point next_step = Clock::now();
  while (*stop_requested == 0) {
    const PipeResult orders = take_orders();
    if (orders != PipeResult::kOk) return orders == PipeResult::kClosed;

    if (is_started_ && !step()) return false;
    const bool has_mech_news =
        std::find(has_new_mech_.begin(), has_new_mech_.end(), true) != has_new_mech_.end();
    if (is_started_ || has_mech_news || !unsent_report_.empty()) {
      const PipeResult sent = send_report();
      // Closed means that mw3server is gone. The orders pipe says so too.
      if (sent != PipeResult::kOk) return sent == PipeResult::kClosed;
    }

    next_step += kStepTime;
    const Clock::time_point now = Clock::now();
    if (now - next_step > kMostToCatchUp) next_step = now;
    std::this_thread::sleep_until(next_step);
  }
  return true;
}

WorldLoop::PipeResult WorldLoop::take_orders() {
  // More than all pilots can send in a step, but bounded: a flood of orders
  // must not hold up the simulation.
  constexpr int kMaxReadsPerStep = 8;
  for (int i = 0; i < kMaxReadsPerStep; ++i) {
    uint8_t buffer[kWorldOrderFrameBytes * 32];
    size_t bytes_read = 0;
    const PipeResult result = read_available(buffer, sizeof(buffer), &bytes_read);
    if (result != PipeResult::kOk) return result;
    if (bytes_read == 0) return PipeResult::kOk;

    unread_order_.insert(unread_order_.end(), buffer, buffer + bytes_read);
    size_t used = 0;
    while (used < unread_order_.size()) {
      const size_t frame_bytes = world_order_frame_bytes(unread_order_[used]);
      if (unread_order_.size() - used < frame_bytes) break;
      WorldOrder order;
      if (!decode_world_order(unread_order_.data() + used, frame_bytes, &order)) {
        return PipeResult::kFailed;
      }
      if (!obey(order)) return PipeResult::kFailed;
      used += frame_bytes;
    }
    unread_order_.erase(unread_order_.begin(),
                        unread_order_.begin() + static_cast<std::ptrdiff_t>(used));
  }
  return PipeResult::kOk;
}

bool WorldLoop::obey(const WorldOrder& order) {
  switch (order.kind) {
    case WorldOrderKind::kStart:
      if (is_started_) return false;
      is_started_ = true;
      return true;
    case WorldOrderKind::kPilot:
      if (world_->pilots()[order.place].pilot_id != order.number) return false;
      world_->set_pilot(order.place, order.number);
      queues_[order.place].reset();
      return true;
    case WorldOrderKind::kNewPilot:
      if (!world_->set_new_pilot(order.place, order.number, order.choice, is_started_)) {
        std::fprintf(stderr, "mw3world: a new pilot's mech could not be made\n");
        return false;
      }
      rules_.forget_score(order.place);
      queues_[order.place].reset();
      has_new_mech_[order.place] = true;
      return true;
    case WorldOrderKind::kPilotLeft:
      if (world_->pilots()[order.place].pilot_id != order.number) return false;
      world_->remove_pilot(order.place);
      rules_.forget_score(order.place);
      queues_[order.place].reset();
      // A pilot who quits at once may leave before anybody was told of the new mech.
      has_new_mech_[order.place] = false;
      return true;
    case WorldOrderKind::kControls:
      queues_[order.place].add(order.number, order.controls);
      return true;
  }
  return false;
}

bool WorldLoop::step() {
  std::array<znet::DedicatedControls, znet::kDedicatedPlaces> controls;
  for (size_t i = 0; i < controls.size(); ++i) controls[i] = queues_[i].take_step();
  world_->step(controls);

  const znet::DedicatedWorldState state = world_->state();
  std::array<RoundRules::MechFate, znet::kDedicatedPlaces> fates;
  for (size_t i = 0; i < fates.size(); ++i) {
    fates[i] = {state.mechs[i].destroyed_by, world_->is_wreck_at_rest(i)};
  }
  rules_.finish_step(fates);
  for (size_t i = 0; i < queues_.size(); ++i) {
    // Without a pilot the mech would only stand there to be destroyed again.
    if (!queues_[i].is_hearing_pilot() || !rules_.may_respawn(i)) continue;
    if (!world_->respawn(i)) {
      std::fprintf(stderr, "mw3world: a destroyed mech could not be made again\n");
      return false;
    }
    rules_.note_respawn(i);
  }
  return true;
}

// If mw3server is not reading, the reports that do not fit are left out: only
// the newest state matters, and the next step makes another. A crater or mech that
// was left out with its report goes into the next one.
WorldLoop::PipeResult WorldLoop::send_report() {
  const bool is_new_report = unsent_report_.empty();
  bool has_crater = false;
  const auto new_mech = std::find(has_new_mech_.begin(), has_new_mech_.end(), true);
  if (is_new_report) {
    WorldReport report;
    report.state = world_->state();
    for (size_t i = 0; i < report.state.mechs.size(); ++i) {
      report.state.mechs[i].controls_step = queues_[i].current_step();
      report.state.mechs[i].respawns = rules_.respawns(i);
    }
    report.state.board = rules_.board();
    const std::vector<znet::DedicatedCrater>& craters = world_->craters();
    has_crater = craters_sent_ < craters.size();
    if (has_crater) {
      report.crater = craters[craters_sent_];
      report.crater_number = craters_sent_ + 1;
    }
    if (new_mech != has_new_mech_.end()) {
      report.mech_place = static_cast<uint8_t>(new_mech - has_new_mech_.begin());
      report.mech = place_mech_of(world_->pilots()[report.mech_place]);
    }
    unsent_report_ = encode_world_report(report);
  }
  size_t bytes_written = 0;
  const PipeResult result =
      write_available(unsent_report_.data(), unsent_report_.size(), &bytes_written);
  const bool was_left_out = is_new_report && bytes_written == 0;
  if (was_left_out) {
    unsent_report_.clear();
    return result;
  }
  // What the pipe has begun to take, it will get whole.
  if (has_crater) ++craters_sent_;
  if (is_new_report && new_mech != has_new_mech_.end()) *new_mech = false;
  unsent_report_.erase(unsent_report_.begin(),
                       unsent_report_.begin() + static_cast<std::ptrdiff_t>(bytes_written));
  return result;
}

bool WorldLoop::make_pipes_nonblocking() {
#if defined(_WIN32)
  // The orders are only read after a look at how many bytes have come.
  return make_nonblocking(states_fd_);
#else
  return make_nonblocking(orders_fd_) && make_nonblocking(states_fd_);
#endif
}

#if defined(_WIN32)

WorldLoop::PipeResult WorldLoop::read_available(uint8_t* buffer, size_t size, size_t* bytes_read) {
  *bytes_read = 0;
  DWORD available = 0;
  if (!::PeekNamedPipe(handle_of(orders_fd_), nullptr, 0, nullptr, &available, nullptr)) {
    return ::GetLastError() == ERROR_BROKEN_PIPE ? PipeResult::kClosed : PipeResult::kFailed;
  }
  if (available == 0) return PipeResult::kOk;

  const DWORD wanted = static_cast<DWORD>(std::min<size_t>(available, size));
  DWORD count = 0;
  if (!::ReadFile(handle_of(orders_fd_), buffer, wanted, &count, nullptr)) {
    return ::GetLastError() == ERROR_BROKEN_PIPE ? PipeResult::kClosed : PipeResult::kFailed;
  }
  *bytes_read = count;
  return PipeResult::kOk;
}

WorldLoop::PipeResult WorldLoop::write_available(const uint8_t* data, size_t size,
                                                 size_t* bytes_written) {
  DWORD count = 0;
  const BOOL is_ok =
      ::WriteFile(handle_of(states_fd_), data, static_cast<DWORD>(size), &count, nullptr);
  *bytes_written = count;
  if (is_ok) return PipeResult::kOk;
  const DWORD error = ::GetLastError();
  const bool is_closed = error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE;
  return is_closed ? PipeResult::kClosed : PipeResult::kFailed;
}

#else

WorldLoop::PipeResult WorldLoop::read_available(uint8_t* buffer, size_t size, size_t* bytes_read) {
  *bytes_read = 0;
  const ssize_t count = ::read(orders_fd_, buffer, size);
  if (count > 0) {
    *bytes_read = static_cast<size_t>(count);
    return PipeResult::kOk;
  }
  if (count == 0) return PipeResult::kClosed;
  const bool is_empty = errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  return is_empty ? PipeResult::kOk : PipeResult::kFailed;
}

WorldLoop::PipeResult WorldLoop::write_available(const uint8_t* data, size_t size,
                                                 size_t* bytes_written) {
  *bytes_written = 0;
  const ssize_t count = ::write(states_fd_, data, size);
  if (count >= 0) {
    *bytes_written = static_cast<size_t>(count);
    return PipeResult::kOk;
  }
  if (errno == EPIPE) return PipeResult::kClosed;
  const bool is_full = errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  return is_full ? PipeResult::kOk : PipeResult::kFailed;
}

#endif

}  // namespace mw3server
