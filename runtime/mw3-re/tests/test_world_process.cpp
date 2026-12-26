#include "server/world_process.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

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

WorldLoadRequest make_valid_request(uint64_t generation, std::array<uint32_t, 2> pilot_ids) {
  WorldLoadRequest request;
  request.generation = generation;
  request.pilot_ids = pilot_ids;
  request.map_name = std::string(mw3server::kFixedWorldMap);
#if defined(_WIN32)
  request.game_root = "C:\\mw3\\game";
  request.scratch_dir = "C:\\temp\\mw3world-scratch";
#else
  request.game_root = "/opt/mw3/game";
  request.scratch_dir = "/tmp/mw3world-scratch";
#endif
  return request;
}

WorldReadyReply make_valid_reply(uint64_t generation, std::array<uint32_t, 2> pilot_ids) {
  WorldReadyReply reply;
  reply.generation = generation;
  reply.pilots[0].pilot_id = pilot_ids[0];
  reply.pilots[0].spawn_position = {10.0f, 20.0f, 30.0f};
  reply.pilots[1].pilot_id = pilot_ids[1];
  reply.pilots[1].spawn_position = {110.0f, 20.0f, -45.0f};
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

  // Single-chunk frame followed by EOF.
  WorldReplyAccumulator single;
  single.reset(request);
  EXPECT(single.feed(frame.data(), frame.size()) == WorldReplyStatus::kNeedMore);
  EXPECT(single.finish_eof() == WorldReplyStatus::kReady);
  EXPECT(single.reply().generation == 7);
  EXPECT(single.reply().pilots[0].pilot_id == 101);
  EXPECT(single.reply().pilots[1].pilot_id == 202);

  // Byte-by-byte chunked delivery followed by EOF.
  WorldReplyAccumulator chunked;
  chunked.reset(request);
  for (size_t i = 0; i < frame.size(); ++i) {
    EXPECT(chunked.feed(&frame[i], 1) == WorldReplyStatus::kNeedMore);
  }
  EXPECT(chunked.bytes_received() == mw3server::kWorldReadyFrameBytes);
  EXPECT(chunked.finish_eof() == WorldReplyStatus::kReady);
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
    EXPECT(acc.feed(bad_magic.data(), bad_magic.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMalformed);
  }

  // Non-finite spawn coordinate (NaN).
  {
    auto bad_nan = frame;
    mw3server::detail::write_f32_le(bad_nan.data() + 16, std::numeric_limits<float>::quiet_NaN());
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(bad_nan.data(), bad_nan.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMalformed);
  }

  // Identical spawn positions for both pilots.
  {
    auto same_spawn = frame;
    mw3server::detail::write_f32_le(same_spawn.data() + 32, 10.0f);
    mw3server::detail::write_f32_le(same_spawn.data() + 36, 20.0f);
    mw3server::detail::write_f32_le(same_spawn.data() + 40, 30.0f);
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(same_spawn.data(), same_spawn.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMalformed);
  }
}

TEST(world_process_reply_stream_rejects_duplicate_and_surplus) {
  const WorldLoadRequest request = make_valid_request(12, {31, 32});
  const WorldReadyReply valid = make_valid_reply(12, {31, 32});
  std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
  EXPECT(mw3server::encode_world_ready(valid, &frame));

  // Single trailing surplus byte after a valid frame.
  {
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kNeedMore);
    const uint8_t extra = 0x0a;
    EXPECT(acc.feed(&extra, 1) == WorldReplyStatus::kSurplus);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kSurplus);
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
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMismatch);
  }

  // Swapped pilot IDs.
  {
    const WorldReadyReply swapped = make_valid_reply(50, {200, 100});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(swapped, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMismatch);
  }

  // Different pilot ID.
  {
    const WorldReadyReply different = make_valid_reply(50, {100, 300});
    std::array<uint8_t, mw3server::kWorldReadyFrameBytes> frame = {};
    EXPECT(mw3server::encode_world_ready(different, &frame));
    WorldReplyAccumulator acc;
    acc.reset(request);
    EXPECT(acc.feed(frame.data(), frame.size()) == WorldReplyStatus::kNeedMore);
    EXPECT(acc.finish_eof() == WorldReplyStatus::kMismatch);
  }
}

TEST(world_process_rejects_invalid_start_arguments) {
  const std::filesystem::path valid_dir = make_test_dir("wp_invalid_args");
  WorldProcess proc;

  EXPECT(!proc.start(valid_dir, 0, {1, 2}));
  EXPECT(proc.state() == WorldProcessState::kFailed);
  EXPECT(!proc.running());
  EXPECT(proc.ready_reply() == nullptr);

  EXPECT(!proc.start(valid_dir, 1, {0, 2}));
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
