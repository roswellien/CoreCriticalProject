#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

#include "server/world_protocol.h"

namespace mw3server {

// Explicit lifecycle states for the supervised mw3world child process.
enum class WorldProcessState : uint8_t {
  kIdle = 0,
  kLoading,
  kReady,
  kFailed,
  kStopping,
};

// Incremental decode/validation status for the fixed-size stdout reply stream.
enum class WorldReplyStatus : uint8_t {
  kNeedMore = 0,
  kReady,
  kMalformed,
  kPartial,
  kSurplus,
  kMismatch,
};

// Bounded accumulator for the child's single fixed-size ready frame + EOF.
// Used directly by WorldProcess::poll() and unit-tested without fake hooks.
class WorldReplyAccumulator {
 public:
  void reset(const WorldLoadRequest& expected_request);

  WorldReplyStatus feed(const uint8_t* data, size_t size);
  WorldReplyStatus finish_eof();

  WorldReplyStatus status() const { return status_; }
  size_t bytes_received() const { return bytes_received_; }
  const WorldReadyReply& reply() const { return reply_; }

 private:
  WorldLoadRequest expected_request_;
  std::array<uint8_t, kWorldReadyFrameBytes> buffer_ = {};
  size_t bytes_received_ = 0;
  WorldReplyStatus status_ = WorldReplyStatus::kNeedMore;
  WorldReadyReply reply_;
};

namespace detail {

struct PlatformChild;

struct PlatformChildDeleter {
  void operator()(PlatformChild* child) const noexcept;
};

using PlatformChildPtr = std::unique_ptr<PlatformChild, PlatformChildDeleter>;

bool resolve_sibling_world_executable(std::filesystem::path* out_path);
bool create_private_scratch_dir(std::filesystem::path* out_dir);
PlatformChildPtr spawn_world_child(const std::filesystem::path& exe_path,
                                   const std::filesystem::path& scratch_dir,
                                   const uint8_t* initial_request, size_t request_size);
bool read_child_reply_nonblocking(PlatformChild* child, uint8_t* buffer, size_t max_bytes,
                                  size_t* bytes_read, bool* eof);
void close_child_stdin(PlatformChild* child);
void close_child_reply(PlatformChild* child);
bool try_reap_child_nonblocking(PlatformChild* child);
void force_terminate_child(PlatformChild* child);
bool wait_for_child_exit_bounded(PlatformChild* child, std::chrono::milliseconds timeout);

}  // namespace detail

// Single-owner RAII supervisor for one mw3world --pipe-v1 child process.
// Parent owns match state and loading deadlines; WorldProcess never retries.
class WorldProcess {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;

  static constexpr std::chrono::milliseconds kDefaultCancelGrace{2000};
  static constexpr std::chrono::milliseconds kForceKillReapWait{2000};

  WorldProcess() = default;
  ~WorldProcess();

  WorldProcess(const WorldProcess&) = delete;
  WorldProcess& operator=(const WorldProcess&) = delete;
  WorldProcess(WorldProcess&&) = delete;
  WorldProcess& operator=(WorldProcess&&) = delete;

  // Starts sibling mw3world --pipe-v1 with a fresh private scratch directory
  // outside game_root and writes the bounded v1 load request to stdin.
  // Fails closed if another child is still running or inputs are invalid.
  bool start(const std::filesystem::path& game_root, uint64_t generation,
             const std::array<uint32_t, 2>& pilot_ids);

  // Bounded nonblocking per-tick poll. Never waits or sleeps.
  WorldProcessState poll();

  // Initiates bounded nonblocking cancellation: clears any ready reply, closes
  // stdin to request graceful child exit, and transitions to kStopping (or
  // kIdle if already reaped). Safe to call in any state.
  void cancel();

  // Bounded synchronous teardown for server shutdown and RAII destruction.
  // Closes stdin, waits up to the cancel grace period, force-terminates on
  // deadline, and removes the owned scratch directory only after verified reap.
  void cleanup();

  WorldProcessState state() const { return state_; }
  bool running() const { return child_ != nullptr; }
  uint64_t generation() const {
    return (state_ == WorldProcessState::kLoading || state_ == WorldProcessState::kReady)
               ? active_request_.generation
               : 0;
  }
  const WorldReadyReply* ready_reply() const {
    return (state_ == WorldProcessState::kReady && has_ready_reply_) ? &ready_reply_ : nullptr;
  }

 private:
  void begin_child_teardown();
  void finish_reaped_child();
  void remove_owned_scratch();
  void clear_ready_state();

  WorldProcessState state_ = WorldProcessState::kIdle;
  detail::PlatformChildPtr child_;
  std::filesystem::path owned_scratch_dir_;
  WorldLoadRequest active_request_;
  WorldReplyAccumulator reply_stream_;
  WorldReadyReply ready_reply_;
  bool has_ready_reply_ = false;
  bool stop_deadline_set_ = false;
  bool force_terminated_ = false;
  TimePoint stop_deadline_{};
};

}  // namespace mw3server
