#include "server/world_process.h"

#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>

#include <cerrno>
#endif

#include "check.h"

namespace {

using mw3server::WorldLoadRequest;
using mw3server::WorldProcess;
using mw3server::WorldProcessState;
using mw3server::WorldReadyReply;
using mw3server::WorldReplyAccumulator;
using mw3server::WorldReplyStatus;

std::filesystem::path make_test_dir(const char* name) {
  std::error_code ec;
  const std::filesystem::path dir =
      std::filesystem::absolute(std::filesystem::path(MW3_TEST_TMP) / name, ec);
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

bool have_local_mw3() {
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(MW3_GAME_DIR) / "Mech3Msg.dll",
                                          ec);
}

WorldLoadRequest make_valid_request(uint64_t generation,
                                    const mw3server::WorldPilotIds& pilot_ids) {
  WorldLoadRequest request;
  request.generation = generation;
  request.pilot_ids = pilot_ids;
  request.map_name = "c1mp1";
#if defined(_WIN32)
  request.game_root = "C:\\mw3\\game";
  request.scratch_dir = "C:\\temp\\mw3world-scratch";
#else
  request.game_root = "/opt/mw3/game";
  request.scratch_dir = "/tmp/mw3world-scratch";
#endif
  return request;
}

WorldReadyReply make_valid_reply(uint64_t generation,
                                 const mw3server::WorldPilotIds& pilot_ids) {
  WorldReadyReply reply;
  reply.generation = generation;
  for (size_t place = 0; place < pilot_ids.size(); ++place) {
    if (pilot_ids[place] == 0) continue;
    mw3server::WorldReadyPilot& pilot = reply.pilots[place];
    pilot.pilot_id = pilot_ids[place];
    const float distance = static_cast<float>(place);
    pilot.spawn_position = {10.0f + 100.0f * distance, 20.0f, 30.0f - 75.0f * distance};
    pilot.mech.pilot_id = pilot.pilot_id;
  }
  return reply;
}

WorldProcessState poll_until_not_in(WorldProcess& proc, WorldProcessState wait_state,
                                    std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  WorldProcessState current = proc.poll();
  while (current == wait_state && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    current = proc.poll();
  }
  return current;
}

bool poll_until_stopped(WorldProcess& proc, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (proc.running() && std::chrono::steady_clock::now() < deadline) {
    proc.poll();
    if (!proc.running()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return !proc.running();
}

// Stands in for an operating system that holds a process start, for example
// while a virus scanner checks the file. Shared, because a start that its owner
// has given up on can outlive the test's WorldProcess.
class SlowStart {
 public:
  // Longer than any call below may take, but it ends, so that a start on the
  // caller's own thread fails the test instead of hanging it.
  static constexpr std::chrono::seconds kLongestHold{8};

  // The slow version of spawn_world_child: waits for release(), then starts.
  mw3server::detail::PlatformChildPtr spawn(const std::filesystem::path& exe_path,
                                            const std::filesystem::path& scratch_dir,
                                            const uint8_t* initial_request, size_t request_size) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      scratch_dir_ = scratch_dir;
      changed_.notify_all();
      changed_.wait_for(lock, kLongestHold, [this] { return is_released_; });
    }
    return mw3server::detail::spawn_world_child(exe_path, scratch_dir, initial_request,
                                                request_size);
  }

  // The other slow version: the child runs, but the start does not return yet.
  // The child gets only the length of its request, so it waits for the rest and
  // never ends by itself.
  mw3server::detail::PlatformChildPtr spawn_then_hold(const std::filesystem::path& exe_path,
                                                      const std::filesystem::path& scratch_dir,
                                                      const uint8_t* initial_request) {
    mw3server::detail::PlatformChildPtr child = mw3server::detail::spawn_world_child(
        exe_path, scratch_dir, initial_request, mw3server::kWorldRequestPrefixBytes);
    std::unique_lock<std::mutex> lock(mutex_);
    scratch_dir_ = scratch_dir;
    changed_.notify_all();
    changed_.wait_for(lock, kLongestHold, [this] { return is_released_; });
    return child;
  }

  void release() {
    const std::lock_guard<std::mutex> lock(mutex_);
    is_released_ = true;
    changed_.notify_all();
  }

  // Waits until the start is being held, and returns its scratch folder.
  std::filesystem::path wait_until_held() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait_for(lock, std::chrono::seconds(5), [this] { return !scratch_dir_.empty(); });
    return scratch_dir_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::filesystem::path scratch_dir_;
  bool is_released_ = false;
};

mw3server::detail::SpawnWorldChild spawn_with(const std::shared_ptr<SlowStart>& slow_start) {
  return [slow_start](const std::filesystem::path& exe_path,
                      const std::filesystem::path& scratch_dir, const uint8_t* initial_request,
                      size_t request_size) {
    return slow_start->spawn(exe_path, scratch_dir, initial_request, request_size);
  };
}

template <typename Call>
std::chrono::milliseconds time_call(Call call) {
  const auto started = std::chrono::steady_clock::now();
  call();
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                               started);
}

// Far less than the silence after which a player gives up on the server, and
// far more than a call that does not wait needs on a busy PC.
constexpr std::chrono::milliseconds kPromptCall{1000};

bool wait_until_removed(const std::filesystem::path& dir, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  std::error_code ec;
  while (std::filesystem::exists(dir, ec) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return !std::filesystem::exists(dir, ec);
}

}  // namespace

TEST(world_process_type_and_idle_invariants) {
  static_assert(!std::is_copy_constructible_v<WorldProcess>,
                "WorldProcess must not be copy-constructible");
  static_assert(!std::is_copy_assignable_v<WorldProcess>,
                "WorldProcess must not be copy-assignable");
  static_assert(!std::is_move_constructible_v<WorldProcess>,
                "WorldProcess must not be move-constructible");
  static_assert(!std::is_move_assignable_v<WorldProcess>,
                "WorldProcess must not be move-assignable");

  WorldProcess proc;
  EXPECT(proc.state() == WorldProcessState::kIdle);
  EXPECT(!proc.running());
  EXPECT(proc.generation() == 0);
  EXPECT(proc.ready_reply() == nullptr);

  EXPECT(proc.poll() == WorldProcessState::kIdle);
  proc.cancel();
  EXPECT(proc.state() == WorldProcessState::kIdle);
  EXPECT(!proc.running());
  proc.cleanup();
  EXPECT(proc.state() == WorldProcessState::kIdle);
  EXPECT(!proc.running());
}

TEST(world_process_reply_stream_valid_single_and_chunked_reads) {
  const WorldLoadRequest request = make_valid_request(7, {101, 202});
  const WorldReadyReply expected = make_valid_reply(7, {101, 202});
  std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
  EXPECT(mw3server::encode_world_ready(expected, &frame));

  // The whole frame in one read.
  WorldReplyAccumulator single;
  single.reset(request);
  EXPECT(single.feed(frame.data(), frame.size()) == WorldReplyStatus::kReady);
  EXPECT(single.reply().generation == 7);
  EXPECT(single.reply().pilots[0].pilot_id == 101);
  EXPECT(single.reply().pilots[1].pilot_id == 202);

  // Byte by byte.
  WorldReplyAccumulator chunked;
  chunked.reset(request);
  for (size_t i = 0; i < frame.size(); ++i) {
    const bool is_last = i + 1 == frame.size();
    const WorldReplyStatus expected_status =
        is_last ? WorldReplyStatus::kReady : WorldReplyStatus::kNeedMore;
    EXPECT(chunked.feed(&frame[i], 1) == expected_status);
  }
  EXPECT(chunked.bytes_received() == mw3server::kWorldReadyFrameBytes);
  EXPECT(chunked.reply().generation == 7);
  EXPECT(chunked.reply().pilots[0].spawn_position[0] == 10.0f);
  EXPECT(chunked.reply().pilots[1].spawn_position[2] == -45.0f);
}

TEST(world_process_reply_stream_rejects_malformed_and_partial) {
  const WorldLoadRequest request = make_valid_request(9, {11, 22});
  const WorldReadyReply valid = make_valid_reply(9, {11, 22});
  std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
  EXPECT(mw3server::encode_world_ready(valid, &frame));

  // Closed stdout with zero bytes.
  {
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kPartial);
  }

  // Truncated partial frame (43 bytes) + EOF.
  {
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size() - 1) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kPartial);
  }

  // Bad magic header.
  {
    auto bad_magic = frame;
    bad_magic[0] = 'X';
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(bad_magic.data(), bad_magic.size()) == WorldReplyStatus::kMalformed);
  }

  // Non-finite spawn coordinate (NaN).
  {
    auto bad_nan = frame;
    mw3server::detail::write_f32_le(bad_nan.data() + 16, std::numeric_limits<float>::quiet_NaN());
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(bad_nan.data(), bad_nan.size()) == WorldReplyStatus::kMalformed);
  }

  // Identical spawn positions for both pilots.
  {
    auto same_spawn = frame;
    // The second pilot's: after the first one's whole part, and its own id.
    uint8_t* const spawn = same_spawn.data() + 32 + znet::kDedicatedPlaceMechBytes;
    mw3server::detail::write_f32_le(spawn, 10.0f);
    mw3server::detail::write_f32_le(spawn + 4, 20.0f);
    mw3server::detail::write_f32_le(spawn + 8, 30.0f);
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(same_spawn.data(), same_spawn.size()) == WorldReplyStatus::kMalformed);
  }
}

TEST(world_process_reply_stream_rejects_duplicate_and_surplus) {
  const WorldLoadRequest request = make_valid_request(12, {31, 32});
  const WorldReadyReply valid = make_valid_reply(12, {31, 32});
  std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
  EXPECT(mw3server::encode_world_ready(valid, &frame));

  // One byte more than the frame, before the world was told to start.
  {
    std::vector<uint8_t> longer(frame.begin(), frame.end());
    longer.push_back(0x0a);
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(longer.data(), longer.size()) == WorldReplyStatus::kSurplus);
  }

  // Duplicate ready frames concatenated in one read.
  {
    std::vector<uint8_t> doubled;
    doubled.insert(doubled.end(), frame.begin(), frame.end());
    doubled.insert(doubled.end(), frame.begin(), frame.end());
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(doubled.data(), doubled.size()) == WorldReplyStatus::kSurplus);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kSurplus);
  }
}

TEST(world_process_reply_stream_rejects_mismatched_generation_and_pilots) {
  const WorldLoadRequest request = make_valid_request(50, {100, 200});

  // Wrong generation.
  {
    const WorldReadyReply wrong_gen = make_valid_reply(49, {100, 200});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(wrong_gen, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kMismatch);
  }

  // Swapped pilot IDs.
  {
    const WorldReadyReply swapped = make_valid_reply(50, {200, 100});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(swapped, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kMismatch);
  }

  // A pilot in another place.
  {
    const WorldReadyReply moved = make_valid_reply(50, {100, 0, 200});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(moved, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kMismatch);
  }

  // Different pilot ID.
  {
    const WorldReadyReply different = make_valid_reply(50, {100, 300});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(different, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kMismatch);
  }
}

TEST(world_process_messages_carry_the_mechs) {
  znet::DedicatedLoadout loadout;
  loadout.roster = 17;
  loadout.items.resize(znet::DedicatedLoadout::kMostItems);
  for (znet::DedicatedLoadoutItem& item : loadout.items) item.place = 3;

  WorldLoadRequest request = make_valid_request(7, {1, 2});
  request.mechs.rules.max_tons = 70;
  request.mechs.rules.stock_variants = {{9, 0}, {17, 4}};
  request.mechs.choices[1] = loadout;
  std::vector<uint8_t> frame;
  EXPECT(mw3server::encode_world_request(request, &frame));
  WorldLoadRequest decoded;
  EXPECT(mw3server::decode_world_request_frame(frame.data(), frame.size(), &decoded));
  EXPECT(decoded.mechs.rules == request.mechs.rules && !decoded.mechs.choices[0]);
  EXPECT(decoded.mechs.choices[1] == loadout);
  request.mechs.rules.max_tons = 71;
  EXPECT(!mw3server::encode_world_request(request, &frame));

  // The largest request that there can be, apart from the paths.
  request.mechs.rules.max_tons = 70;
  request.mechs.rules.stock_variants.resize(znet::DedicatedMechRules::kMostVariants);
  request.mechs.choices.fill(loadout);
  EXPECT(mw3server::encode_world_request(request, &frame));
  EXPECT(frame.size() + 2 * 1024 < mw3server::kMaxWorldRequestFrameBytes);

  using mw3server::WorldOrder;
  using mw3server::WorldOrderKind;
  WorldOrder order;
  order.kind = WorldOrderKind::kNewPilot;
  order.place = 1;
  order.number = 5;
  WorldOrder order_copy;
  for (const znet::DedicatedLoadoutChoice& choice :
       {znet::DedicatedLoadoutChoice{}, znet::DedicatedLoadoutChoice{loadout}}) {
    order.choice = choice;
    std::vector<uint8_t> bytes;
    mw3server::append_world_order(order, &bytes);
    EXPECT(bytes.size() == mw3server::world_order_frame_bytes(bytes[0]));
    EXPECT(mw3server::decode_world_order(bytes.data(), bytes.size(), &order_copy));
    EXPECT(order_copy.number == 5 && order_copy.place == 1 && order_copy.choice == choice);
    EXPECT(!mw3server::decode_world_order(bytes.data(), bytes.size() - 1, &order_copy));
  }

  mw3server::WorldReport report;
  report.state.mechs[0].pilot_id = 1;
  report.state.mechs[1].pilot_id = 5;
  report.mech_place = 1;
  report.mech = {5, true, loadout};
  std::vector<uint8_t> bytes = mw3server::encode_world_report(report);
  constexpr size_t kPrefix = mw3server::kWorldReportPrefixBytes;
  size_t payload_bytes = 0;
  EXPECT(mw3server::read_world_report_prefix(bytes.data(), &payload_bytes));
  EXPECT(bytes.size() == kPrefix + payload_bytes);
  mw3server::WorldReport report_copy;
  const auto is_accepted = [&] {
    return mw3server::decode_world_report_payload(bytes.data() + kPrefix, payload_bytes,
                                                  &report_copy);
  };
  EXPECT(is_accepted() && report_copy.mech_place == 1 && report_copy.mech.pilot_id == 5);
  EXPECT(report_copy.mech.is_own_choice && report_copy.mech.loadout == loadout);
  bytes[bytes.size() - znet::kDedicatedPlaceMechBytes - 1] = znet::kDedicatedPlaces;
  EXPECT(!is_accepted());
}

TEST(world_process_rejects_invalid_start_arguments) {
  const std::filesystem::path valid_dir = make_test_dir("wp_invalid_args");
  WorldProcess proc;

  EXPECT(!proc.start(valid_dir, 0, {1, 2}));
  EXPECT(proc.state() == WorldProcessState::kFailed);
  EXPECT(!proc.running());
  EXPECT(proc.ready_reply() == nullptr);

  EXPECT(!proc.start(valid_dir, 1, {}));  // nobody
  EXPECT(!proc.running());

  EXPECT(!proc.start(valid_dir, 1, {5, 5}));
  EXPECT(!proc.running());

  EXPECT(!proc.start(std::filesystem::path(), 1, {1, 2}));
  EXPECT(!proc.running());

  EXPECT(!proc.start(std::filesystem::path("relative/game/dir"), 1, {1, 2}));
  EXPECT(!proc.running());

  proc.cancel();
  EXPECT(proc.state() == WorldProcessState::kIdle);
}

TEST(world_process_handles_loading_failure_early_exit_and_cleanup) {
  const std::filesystem::path empty_game = make_test_dir("wp_missing_content");

  WorldProcess proc;
  EXPECT(proc.start(empty_game, 1, {10, 20}));
  EXPECT(proc.state() == WorldProcessState::kLoading);
  EXPECT(proc.running());
  EXPECT(proc.generation() == 1);
  EXPECT(proc.ready_reply() == nullptr);

  // Starting a second load while one is already running must be refused.
  EXPECT(!proc.start(empty_game, 2, {10, 20}));
  EXPECT(proc.state() == WorldProcessState::kLoading);
  EXPECT(proc.generation() == 1);

  const WorldProcessState final_state =
      poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(10));
  EXPECT(final_state == WorldProcessState::kFailed);
  // EOF can report kFailed slightly before the OS finishes process exit; poll
  // until the child is reaped before asserting stopped state or restarting.
  EXPECT(poll_until_stopped(proc, std::chrono::seconds(5)));
  EXPECT(!proc.running());
  EXPECT(proc.state() == WorldProcessState::kFailed);
  EXPECT(proc.generation() == 0);
  EXPECT(proc.ready_reply() == nullptr);

  // Operator game_root must remain completely untouched (no scratch inside it).
  std::error_code ec;
  EXPECT(std::filesystem::is_empty(empty_game, ec) && !ec);

  // Cancel returns to idle, and a fresh subsequent start works cleanly.
  proc.cancel();
  EXPECT(proc.state() == WorldProcessState::kIdle);
  EXPECT(proc.start(empty_game, 2, {30, 40}));
  const WorldProcessState second_state =
      poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(10));
  EXPECT(second_state == WorldProcessState::kFailed);
  EXPECT(poll_until_stopped(proc, std::chrono::seconds(5)));
  EXPECT(!proc.running());
  EXPECT(proc.state() == WorldProcessState::kFailed);
}

TEST(world_process_cancel_and_raii_cleanup) {
  const std::filesystem::path empty_game = make_test_dir("wp_cancel_cleanup");

  // Explicit cancel immediately after start must clear state and reach kIdle.
  {
    WorldProcess proc;
    EXPECT(proc.start(empty_game, 3, {100, 200}));
    proc.cancel();
    EXPECT(proc.ready_reply() == nullptr);
    EXPECT(proc.generation() == 0);
    EXPECT(proc.state() == WorldProcessState::kStopping ||
           proc.state() == WorldProcessState::kIdle);

    const WorldProcessState stopped =
        poll_until_not_in(proc, WorldProcessState::kStopping, std::chrono::seconds(5));
    EXPECT(stopped == WorldProcessState::kIdle);
    EXPECT(!proc.running());
    EXPECT(proc.ready_reply() == nullptr);
  }

  // RAII destruction while loading performs bounded cleanup cleanly.
  {
    WorldProcess proc;
    EXPECT(proc.start(empty_game, 4, {100, 200}));
  }

  std::error_code ec;
  EXPECT(std::filesystem::is_empty(empty_game, ec) && !ec);
}

TEST(world_process_slow_start_does_not_hold_its_caller) {
  const std::filesystem::path empty_game = make_test_dir("wp_slow_start");
  const auto slow_start = std::make_shared<SlowStart>();
  WorldProcess proc(spawn_with(slow_start));

  bool is_started = false;
  const auto start_time = time_call([&] { is_started = proc.start(empty_game, 5, {10, 20}); });
  EXPECT(is_started);
  EXPECT(start_time < kPromptCall);
  const std::filesystem::path scratch_dir = slow_start->wait_until_held();
  EXPECT(!scratch_dir.empty());

  const auto poll_time = time_call([&] { proc.poll(); });
  EXPECT(poll_time < kPromptCall);
  EXPECT(proc.state() == WorldProcessState::kLoading);
  EXPECT(proc.running());
  EXPECT(proc.generation() == 5);
  EXPECT(proc.ready_reply() == nullptr);

  // One start at a time, also while the first one is still held.
  EXPECT(!proc.start(empty_game, 6, {10, 20}));
  EXPECT(proc.generation() == 5);

  // The finished child is taken over: it runs, and fails on the empty game folder.
  slow_start->release();
  EXPECT(poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(10)) ==
         WorldProcessState::kFailed);
  EXPECT(!proc.start_failed());
  EXPECT(poll_until_stopped(proc, std::chrono::seconds(5)));
  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(1)));
}

TEST(world_process_cancel_during_slow_start) {
  const std::filesystem::path empty_game = make_test_dir("wp_slow_cancel");
  const auto slow_start = std::make_shared<SlowStart>();
  WorldProcess proc(spawn_with(slow_start));

  bool is_started = false;
  const auto start_time =
      time_call([&] { is_started = proc.start(empty_game, 7, {10, 20}); });
  EXPECT(is_started);
  EXPECT(start_time < kPromptCall);
  const std::filesystem::path scratch_dir = slow_start->wait_until_held();
  const auto cancel_time = time_call([&] { proc.cancel(); });
  EXPECT(cancel_time < kPromptCall);
  EXPECT(proc.state() == WorldProcessState::kStopping);
  EXPECT(proc.generation() == 0);

  // Not idle, and no second start, before the first one is out of the way.
  EXPECT(proc.poll() == WorldProcessState::kStopping);
  EXPECT(proc.running());
  EXPECT(!proc.start(empty_game, 8, {10, 20}));

  slow_start->release();
  EXPECT(poll_until_not_in(proc, WorldProcessState::kStopping, std::chrono::seconds(10)) ==
         WorldProcessState::kIdle);
  EXPECT(!proc.running());
  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(1)));

  EXPECT(proc.start(empty_game, 8, {10, 20}));
  EXPECT(proc.generation() == 8);
}

TEST(world_process_shutdown_during_slow_start_is_bounded) {
  const std::filesystem::path empty_game = make_test_dir("wp_slow_shutdown");
  const auto slow_start = std::make_shared<SlowStart>();
  std::filesystem::path scratch_dir;
  auto proc = std::make_unique<WorldProcess>(spawn_with(slow_start));

  bool is_started = false;
  const auto start_time =
      time_call([&] { is_started = proc->start(empty_game, 9, {10, 20}); });
  EXPECT(is_started);
  EXPECT(start_time < kPromptCall);
  scratch_dir = slow_start->wait_until_held();
  const auto shutdown_time = time_call([&] {
    proc->cleanup();
    proc.reset();
  });
  EXPECT(shutdown_time < WorldProcess::kDefaultCancelGrace + kPromptCall);

  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(1)));
  slow_start->release();
}

TEST(world_process_late_child_ends_after_shutdown) {
  const std::filesystem::path empty_game = make_test_dir("wp_late_child");
  const auto slow_start = std::make_shared<SlowStart>();
  std::filesystem::path scratch_dir;
  {
    WorldProcess proc([slow_start](const std::filesystem::path& exe_path,
                                   const std::filesystem::path& used_scratch_dir,
                                   const uint8_t* initial_request, size_t) {
      return slow_start->spawn_then_hold(exe_path, used_scratch_dir, initial_request);
    });
    EXPECT(proc.start(empty_game, 10, {10, 20}));
    scratch_dir = slow_start->wait_until_held();
    EXPECT(!scratch_dir.empty());
  }

  // Nobody owns the child any more, so the start itself has to end it.
  slow_start->release();
#if defined(_WIN32)
  // Windows keeps the folder for as long as the child runs in it.
  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(5)));
#else
  // No child is left, neither running nor waiting to be reaped.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  siginfo_t info = {};
  bool has_child = true;
  while (has_child && std::chrono::steady_clock::now() < deadline) {
    has_child = ::waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) == 0 || errno != ECHILD;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT(!has_child);
  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(1)));
#endif
}

TEST(world_process_reports_a_start_that_failed) {
  const std::filesystem::path empty_game = make_test_dir("wp_failed_start");
  std::filesystem::path scratch_dir;
  WorldProcess proc([&scratch_dir](const std::filesystem::path&,
                                   const std::filesystem::path& used_scratch_dir, const uint8_t*,
                                   size_t) {
    scratch_dir = used_scratch_dir;
    return mw3server::detail::PlatformChildPtr();
  });

  EXPECT(proc.start(empty_game, 11, {10, 20}));
  EXPECT(poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(10)) ==
         WorldProcessState::kFailed);
  EXPECT(proc.start_failed());
  EXPECT(!proc.running());
  EXPECT(!scratch_dir.empty());
  EXPECT(wait_until_removed(scratch_dir, std::chrono::seconds(1)));

  proc.cancel();
  EXPECT(proc.state() == WorldProcessState::kIdle);
  EXPECT(!proc.start_failed());
}

TEST(world_process_real_load_and_cancel_when_assets_present) {
  EXPECT(have_local_mw3());
  if (!have_local_mw3()) {
    return;
  }

  const std::filesystem::path game_dir = std::filesystem::weakly_canonical(MW3_GAME_DIR);
  WorldProcess proc;
  EXPECT(proc.start(game_dir, 42, {701, 702}));
  EXPECT(proc.state() == WorldProcessState::kLoading);
  EXPECT(proc.running());

  const WorldProcessState loaded =
      poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(60));
  EXPECT(loaded == WorldProcessState::kReady);
  EXPECT(proc.running());
  EXPECT(proc.generation() == 42);

  const WorldReadyReply* reply = proc.ready_reply();
  EXPECT(reply != nullptr);
  if (reply != nullptr) {
    EXPECT(reply->generation == 42);
    EXPECT(reply->pilots[0].pilot_id == 701);
    EXPECT(reply->pilots[1].pilot_id == 702);
    EXPECT(mw3server::validate_world_ready(*reply));
  }

  // Server cancels immediately after ready; no stale reply may remain visible.
  proc.cancel();
  EXPECT(proc.ready_reply() == nullptr);
  EXPECT(proc.generation() == 0);
  const WorldProcessState stopped =
      poll_until_not_in(proc, WorldProcessState::kStopping, std::chrono::seconds(5));
  EXPECT(stopped == WorldProcessState::kIdle);
  EXPECT(!proc.running());
}

TEST(world_process_steps_with_the_pilots_controls) {
  if (!have_local_mw3()) return;
  const std::filesystem::path game_dir = std::filesystem::weakly_canonical(MW3_GAME_DIR);
  WorldProcess proc;
  znet::DedicatedMechWishes mechs;
  mechs.rules.stock_variants = {{9, 0}};  // Mad Cats, whose first weapon needs ammunition
  EXPECT(proc.start(game_dir, 42, {701, 702}, mech3::kDedicatedMaps[0], {}, mechs));
  EXPECT(poll_until_not_in(proc, WorldProcessState::kLoading, std::chrono::seconds(60)) ==
         WorldProcessState::kReady);
  if (proc.state() != WorldProcessState::kReady) return;
  // The newest state after this many seconds, with a new step of controls 30 times a second.
  uint32_t controls_step = 0;
  znet::DedicatedControls walk;
  walk.throttle = znet::DedicatedControls::kFull;
  const auto run = [&](double seconds) {
    znet::DedicatedWorldState newest;
    const int steps = static_cast<int>(seconds * znet::kDedicatedStepsPerSecond);
    for (int i = 0; i < steps; ++i) {
      proc.send_controls(0, ++controls_step, walk);
      proc.poll();
      proc.take_state(&newest);
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    return newest;
  };

  EXPECT(run(0.5).step == 0);  // nothing moves before the start
  controls_step = 0;
  EXPECT(proc.place_mechs()[0].pilot_id == 701 && proc.place_mechs()[1].pilot_id == 702);
  // A place that changes hands before the start. The mech is known before the round begins.
  proc.set_new_pilot(1, 704, std::nullopt);
  EXPECT(run(1.0).step == 0 && proc.place_mechs()[1].pilot_id == 704);
  proc.set_new_pilot(1, 702, std::nullopt);
  controls_step = 0;
  proc.start_steps();
  const znet::DedicatedWorldState first = run(3.0);
  EXPECT(first.step > 60 && first.mechs[0].pilot_id == 701 && first.mechs[1].pilot_id == 702);
  EXPECT(first.mechs[0].throttle > 0.3f && first.mechs[1].throttle == 0.0f);

  EXPECT(first.mechs[0].shots[0] == 0);
  walk.is_trigger_down = true;
  walk.selected_weapons = 1;
  walk.current_weapon = 0;
  const znet::DedicatedWorldState fired = run(1.0);
  EXPECT(fired.mechs[0].shots[0] > 0 && fired.mechs[1].shots[0] == 0);
  EXPECT(fired.cockpits[0].ammo[0] < first.cockpits[0].ammo[0]);
  walk.is_trigger_down = false;

  // This server stands still for longer than the pipe can take states. The world goes on, and
  // the server then hears of the present and not only of the past.
  std::this_thread::sleep_for(std::chrono::seconds(4));
  const znet::DedicatedWorldState after_pause = run(1.0);
  EXPECT(proc.state() == WorldProcessState::kReady);
  EXPECT(after_pause.step > first.step + 4 * 25);

  proc.restart_controls(1, 702);
  proc.set_new_pilot(0, 703, std::nullopt);
  controls_step = 0;
  const znet::DedicatedWorldState newcomer = run(0.5);
  EXPECT(newcomer.mechs[0].pilot_id == 703 && proc.place_mechs()[0].pilot_id == 703);
  EXPECT(newcomer.mechs[0].destroyed_by == znet::kByServer);
  // Counted anew. The world may be a few steps ahead of a slow sender.
  EXPECT(newcomer.mechs[0].controls_step > 0 && newcomer.mechs[0].controls_step < 40);
  proc.cancel();
  znet::DedicatedWorldState none;
  EXPECT(!proc.take_state(&none));
}
