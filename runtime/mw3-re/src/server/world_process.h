#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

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
// spawn_world_child, or a test's own version of it that is slow or fails.
using SpawnWorldChild = std::function<PlatformChildPtr(
    const std::filesystem::path& exe_path, const std::filesystem::path& scratch_dir,
    const uint8_t* initial_request, size_t request_size)>;
bool read_child_reply_nonblocking(PlatformChild* child, uint8_t* buffer, size_t max_bytes,
                                  size_t* bytes_read, bool* eof);
// Asks the system to give up a spawn_world_child() that it is holding on that
// thread, which then fails. Best effort, and harmless if nothing is held.
void interrupt_held_spawn(std::thread::native_handle_type spawning_thread);

class WorldStarter;

// Writes as much as the child's order pipe takes at once; never waits. False if
// the pipe is broken.
bool write_child_orders_nonblocking(PlatformChild* child, const uint8_t* data, size_t size,
                                    size_t* bytes_written);

void close_child_stdin(PlatformChild* child);
void close_child_reply(PlatformChild* child);
bool try_reap_child_nonblocking(PlatformChild* child);
void force_terminate_child(PlatformChild* child);
bool wait_for_child_exit_bounded(PlatformChild* child, std::chrono::milliseconds timeout);

}  // namespace detail

// Single-owner RAII supervisor for one mw3world child process.
// Parent owns match state and loading deadlines; WorldProcess never retries.
class WorldProcess {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;
  using PlaceMechs = std::array<znet::DedicatedPlaceMech, znet::kDedicatedPlaces>;

  static constexpr std::chrono::milliseconds kDefaultCancelGrace{2000};
  static constexpr std::chrono::milliseconds kForceKillReapWait{2000};

  explicit WorldProcess(detail::SpawnWorldChild spawn_child = detail::spawn_world_child);
  ~WorldProcess();

  WorldProcess(const WorldProcess&) = delete;
  WorldProcess& operator=(const WorldProcess&) = delete;
  WorldProcess(WorldProcess&&) = delete;
  WorldProcess& operator=(WorldProcess&&) = delete;

  // Begins to start sibling mw3world (kWorldPipeFlag) with a fresh private scratch
  // directory outside game_root and the bounded load request on stdin.
  // Returns at once, in kLoading: the system can hold a process start for many
  // seconds, so it happens on another thread and poll() takes over its outcome.
  // Fails closed if another child is still running or inputs are invalid.
  bool start(const std::filesystem::path& game_root, uint64_t generation,
             const WorldPilotIds& pilot_ids,
             const mech3::DedicatedMap& map = mech3::kDedicatedMaps[0],
             const znet::DedicatedRules& rules = {}, const znet::DedicatedMechWishes& mechs = {});

  // Bounded nonblocking per-tick poll. Never waits or sleeps.
  WorldProcessState poll();

  // Initiates bounded nonblocking cancellation: clears any ready reply, closes
  // stdin to request graceful child exit, and transitions to kStopping (or
  // kIdle if already reaped). Safe to call in any state. A start that is still
  // under way goes on: poll() stops its child once there is one.
  void cancel();

  // A world that steps reports many times a second. One that says nothing for so long has
  // hung, and has failed. Far longer than a busy computer holds up a program.
  static constexpr std::chrono::seconds kMostSilence{20};

  // In kReady: the world begins to step. Once per round.
  void start_steps();
  // The place's pilot went away or came back: its mech stops, and its step numbers
  // begin again. It must be the pilot that the world knows.
  void restart_controls(uint8_t place, uint32_t pilot_id);
  // The place belongs to this new pilot now, who gets a mech of their own.
  void set_new_pilot(uint8_t place, uint32_t pilot_id, const znet::DedicatedLoadoutChoice& choice);
  // The place's pilot has left for good, and the mech leaves the round.
  void remove_pilot(uint8_t place, uint32_t pilot_id);
  // One numbered step of the place's pilot. Of several that arrived together,
  // the newest must come first. Dropped if the world has stopped reading.
  void send_controls(uint8_t place, uint32_t step, const znet::DedicatedControls& controls);
  // Hands the waiting orders to the world now. poll() does it as well, and
  // notices a broken pipe.
  void flush_orders();
  // The newest state of the world, once. False if there is none since the last.
  bool take_state(znet::DedicatedWorldState* out);
  // Each place's mech as the world last reported it, with pilot id 0 before that.
  const PlaceMechs& place_mechs() const { return place_mechs_; }
  // All craters of the round so far, in order.
  const std::vector<znet::DedicatedCrater>& craters() const { return craters_; }

  // Bounded synchronous teardown for server shutdown and RAII destruction.
  // Closes stdin, waits up to the cancel grace period, force-terminates on
  // deadline, and removes the owned scratch directory only after verified reap.
  // A start still held after the grace period is left to the destructor.
  void cleanup();

  WorldProcessState state() const { return state_; }
  // True from start() until the child is reaped, or its start has failed.
  bool running() const;
  // In kFailed: there never was a child.
  bool start_failed() const { return start_failed_; }
  uint64_t generation() const {
    return (state_ == WorldProcessState::kLoading || state_ == WorldProcessState::kReady)
               ? active_request_.generation
               : 0;
  }
  const WorldReadyReply* ready_reply() const {
    return (state_ == WorldProcessState::kReady && has_ready_reply_) ? &ready_reply_ : nullptr;
  }

 private:
  bool take_finished_start();
  void begin_child_teardown();
  void finish_reaped_child();
  void remove_owned_scratch();
  void clear_ready_state();
  bool send_waiting_orders();
  bool read_reports();
  bool has_hung() const;

  std::unique_ptr<detail::WorldStarter> starter_;
  WorldProcessState state_ = WorldProcessState::kIdle;
  detail::PlatformChildPtr child_;
  std::filesystem::path owned_scratch_dir_;
  WorldLoadRequest active_request_;
  WorldReplyAccumulator reply_stream_;
  WorldReadyReply ready_reply_;
  bool has_ready_reply_ = false;
  std::vector<uint8_t> waiting_orders_;  // what the pipe has not taken yet
  std::vector<uint8_t> unread_report_;   // the beginning of a frame that is still coming
  znet::DedicatedWorldState newest_state_;
  std::vector<znet::DedicatedCrater> craters_;
  PlaceMechs place_mechs_;
  bool has_new_state_ = false;
  bool start_failed_ = false;
  bool stop_deadline_set_ = false;
  bool force_terminated_ = false;
  bool is_stepping_ = false;
  TimePoint last_report_at_{};  // or the start of the steps
  TimePoint stop_deadline_{};
};

}  // namespace mw3server
