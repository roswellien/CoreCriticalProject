#include "server/world_check.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ostream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "frontend/sdl/net_enet.h"
#include "server/preflight.h"

namespace mw3server {
namespace {

void emit_line(std::ostream& out, std::string_view line) {
  out << line << "\n" << std::flush;
}

const char* abort_reason_text(HostResult result) {
  switch (result) {
    case HostResult::kAbortedRosterChanged:
      return "roster_changed";
    case HostResult::kLoadDeadlineExpired:
      return "deadline_expired";
    case HostResult::kAbortedSessionLost:
    case HostResult::kRosterEnumerationFailed:
      return "session_lost";
    default:
      return "aborted";
  }
}

const char* reject_reason_text(HostResult result) {
  switch (result) {
    case HostResult::kInvalidPhase:
      return "busy";
    case HostResult::kInvalidRoster:
      return "invalid_roster";
    case HostResult::kInvalidSlotCount:
      return "invalid_slot_count";
    case HostResult::kNotDedicatedSession:
      return "not_dedicated";
    case HostResult::kRosterEnumerationFailed:
      return "roster_error";
    case HostResult::kGenerationExhausted:
      return "generation_exhausted";
    default:
      return "rejected";
  }
}

std::string format_ready_line(const WorldReadyReply& reply) {
  char buffer[256] = {};
  std::snprintf(buffer, sizeof(buffer),
                "World Ready %llu %u %.6f %.6f %.6f %u %.6f %.6f %.6f",
                static_cast<unsigned long long>(reply.generation),
                static_cast<unsigned>(reply.pilots[0].pilot_id),
                static_cast<double>(reply.pilots[0].spawn_position[0]),
                static_cast<double>(reply.pilots[0].spawn_position[1]),
                static_cast<double>(reply.pilots[0].spawn_position[2]),
                static_cast<unsigned>(reply.pilots[1].pilot_id),
                static_cast<double>(reply.pilots[1].spawn_position[0]),
                static_cast<double>(reply.pilots[1].spawn_position[1]),
                static_cast<double>(reply.pilots[1].spawn_position[2]));
  return std::string(buffer);
}

}  // namespace

bool PipeCommandReader::init(std::string* error) {
#if defined(_WIN32)
  const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
  if (stdin_handle == nullptr || stdin_handle == INVALID_HANDLE_VALUE ||
      ::GetFileType(stdin_handle) != FILE_TYPE_PIPE) {
    if (error != nullptr) {
      *error = "--world-check requires a redirected pipe on stdin";
    }
    return false;
  }
#else
  struct stat st {};
  if (::fstat(STDIN_FILENO, &st) != 0 || !S_ISFIFO(st.st_mode)) {
    if (error != nullptr) {
      *error = "--world-check requires a redirected pipe on stdin";
    }
    return false;
  }
  const int flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
  if (flags < 0 || ::fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) != 0) {
    if (error != nullptr) {
      *error = "Failed to configure nonblocking stdin pipe";
    }
    return false;
  }
#endif
  initialized_ = true;
  return true;
}

void PipeCommandReader::begin_tick() {
  tick_bytes_read_ = 0;
}

bool PipeCommandReader::refill_buffer() {
  if (!initialized_ || pipe_eof_) {
    return false;
  }
  if (tick_bytes_read_ >= kMaxBytesPerTick) {
    return false;
  }

  const size_t budget = kMaxBytesPerTick - tick_bytes_read_;
  const size_t max_read = std::min(sizeof(pending_), budget);
  if (max_read == 0) {
    return false;
  }

#if defined(_WIN32)
  const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
  if (stdin_handle == nullptr || stdin_handle == INVALID_HANDLE_VALUE) {
    pipe_eof_ = true;
    return false;
  }

  DWORD available = 0;
  if (!::PeekNamedPipe(stdin_handle, nullptr, 0, nullptr, &available, nullptr)) {
    pipe_eof_ = true;
    return false;
  }
  if (available == 0) {
    return false;
  }

  const DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, max_read));
  DWORD actual = 0;
  if (!::ReadFile(stdin_handle, pending_, to_read, &actual, nullptr) || actual == 0) {
    pipe_eof_ = true;
    return false;
  }
  pending_pos_ = 0;
  pending_len_ = static_cast<size_t>(actual);
  tick_bytes_read_ += pending_len_;
  return true;
#else
  const ssize_t n = ::read(STDIN_FILENO, pending_, max_read);
  if (n > 0) {
    pending_pos_ = 0;
    pending_len_ = static_cast<size_t>(n);
    tick_bytes_read_ += pending_len_;
    return true;
  }
  if (n == 0) {
    pipe_eof_ = true;
    return false;
  }
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
    return false;
  }
  pipe_eof_ = true;
  return false;
#endif
}

CommandPollResult PipeCommandReader::poll() {
  if (eof_) {
    return CommandPollResult::kEof;
  }

  for (;;) {
    while (pending_pos_ < pending_len_) {
      const char ch = pending_[pending_pos_++];
      if (ch == '\n') {
        if (discarding_oversized_) {
          discarding_oversized_ = false;
          line_buf_.clear();
          return CommandPollResult::kInvalid;
        }
        if (!line_buf_.empty() && line_buf_.back() == '\r') {
          line_buf_.pop_back();
        }
        const bool is_load = (line_buf_ == "load");
        line_buf_.clear();
        return is_load ? CommandPollResult::kLoad : CommandPollResult::kInvalid;
      }

      if (discarding_oversized_) {
        continue;
      }

      if (line_buf_.size() >= kMaxLineBytes) {
        discarding_oversized_ = true;
        line_buf_.clear();
        continue;
      }
      line_buf_.push_back(ch);
    }

    if (pipe_eof_) {
      line_buf_.clear();
      discarding_oversized_ = false;
      eof_ = true;
      return CommandPollResult::kEof;
    }

    if (!refill_buffer()) {
      if (pipe_eof_) {
        line_buf_.clear();
        discarding_oversized_ = false;
        eof_ = true;
        return CommandPollResult::kEof;
      }
      return CommandPollResult::kNone;
    }
  }
}

std::unique_ptr<WorldCheckSupervisor> WorldCheckSupervisor::create(const std::string& root_dir,
                                                                   std::string* error) {
  std::unique_ptr<WorldCheckSupervisor> supervisor(new WorldCheckSupervisor());

  if (!supervisor->command_reader_.init(error)) {
    return nullptr;
  }

  const ContentInspectionResult inspection = inspect_stock_content(root_dir);
  if (!inspection.root_valid || !inspection.complete) {
    if (error != nullptr) {
      *error = "Invalid or incomplete stock content root for --world-check";
    }
    return nullptr;
  }

  std::error_code ec;
  const std::filesystem::path utf8_root = std::filesystem::u8path(root_dir);
  const std::filesystem::path absolute_root =
      std::filesystem::absolute(utf8_root, ec).lexically_normal();
  if (ec || absolute_root.empty() || !absolute_root.is_absolute()) {
    if (error != nullptr) {
      *error = "Failed to resolve absolute content root for --world-check";
    }
    return nullptr;
  }

  supervisor->game_root_ = absolute_root;
  return supervisor;
}

bool WorldCheckSupervisor::tick(sdlfe::EnetTransport& transport, std::ostream& out) {
  const RoundHost::TimePoint now = RoundHost::Clock::now();

  // 1. Sync membership after EnetTransport::service() and abort promptly on
  // session loss, roster change, or 60-second loading deadline expiry.
  const Phase phase_before_sync = round_host_.match().phase();
  const uint64_t generation_before_sync = round_host_.match().generation();
  const HostResult sync_result = round_host_.sync_membership(transport, now);
  if (phase_before_sync == Phase::kLoading && sync_result != HostResult::kOk) {
    world_process_.cancel();
    awaiting_idle_ = true;
    emit_line(out, "World Aborted " + std::to_string(generation_before_sync) + " " +
                       abort_reason_text(sync_result));
  }

  // 2. Poll the supervised child nonblockingly.
  const WorldProcessState proc_state = world_process_.poll();
  if (proc_state == WorldProcessState::kFailed) {
    const uint64_t failed_gen = round_host_.match().phase() == Phase::kLoading
                                    ? round_host_.match().generation()
                                    : 0;
    if (failed_gen != 0) {
      round_host_.fail_loading(failed_gen);
      emit_line(out, "World Failed " + std::to_string(failed_gen) + " child_failed");
    }
    world_process_.cancel();
    awaiting_idle_ = true;
  } else if (proc_state == WorldProcessState::kReady) {
    const WorldReadyReply* reply = world_process_.ready_reply();
    const uint64_t expected_gen = round_host_.match().generation();
    if (reply == nullptr || round_host_.match().phase() != Phase::kLoading ||
        reply->generation != expected_gen) {
      if (round_host_.match().phase() == Phase::kLoading) {
        round_host_.fail_loading(expected_gen);
        emit_line(out, "World Failed " + std::to_string(expected_gen) + " ready_mismatch");
      }
      world_process_.cancel();
      awaiting_idle_ = true;
    } else {
      const RoundHost::TimePoint ready_now = RoundHost::Clock::now();
      const HostResult pre_ready_sync = round_host_.sync_membership(transport, ready_now);
      if (pre_ready_sync != HostResult::kOk) {
        world_process_.cancel();
        awaiting_idle_ = true;
        emit_line(out, "World Aborted " + std::to_string(expected_gen) + " " +
                           abort_reason_text(pre_ready_sync));
      } else {
        const std::array<uint32_t, 2> bound = round_host_.match().bound_pilots();
        const bool pilots_match =
            reply->pilots[0].pilot_id == bound[0] && reply->pilots[1].pilot_id == bound[1];
        const HostResult ready_result =
            pilots_match ? round_host_.mark_world_ready(transport, reply->generation, ready_now)
                         : HostResult::kInvalidRoster;
        if (ready_result == HostResult::kOk) {
          // Print verified ready result, then immediately cancel and return to
          // lobby with no real pilot acks or wire activation.
          emit_line(out, format_ready_line(*reply));
          round_host_.cancel_round(reply->generation);
          world_process_.cancel();
          awaiting_idle_ = true;
        } else if (ready_result == HostResult::kAbortedRosterChanged ||
                   ready_result == HostResult::kAbortedSessionLost ||
                   ready_result == HostResult::kRosterEnumerationFailed ||
                   ready_result == HostResult::kLoadDeadlineExpired) {
          world_process_.cancel();
          awaiting_idle_ = true;
          emit_line(out, "World Aborted " + std::to_string(expected_gen) + " " +
                             abort_reason_text(ready_result));
        } else {
          if (round_host_.match().phase() == Phase::kLoading) {
            round_host_.fail_loading(expected_gen);
          }
          world_process_.cancel();
          awaiting_idle_ = true;
          emit_line(out, "World Failed " + std::to_string(expected_gen) + " ready_rejected");
        }
      }
    }
  }

  emit_idle_if_ready(out);

  // Drain all complete lines already read. Never let excess commands become
  // eligible after another service tick changes the roster or reaps a child.
  // The reader bounds total work even while discarding a multi-tick burst.
  command_reader_.begin_tick();
  int handled = 0;
  for (;;) {
    const CommandPollResult cmd = command_reader_.poll();
    if (cmd == CommandPollResult::kNone) {
      if (command_reader_.budget_exhausted()) {
        draining_burst_ = true;
      } else if (draining_burst_) {
        draining_burst_ = false;
        emit_line(out, "World Rejected command_limit");
      }
      break;
    }
    if (cmd == CommandPollResult::kEof) {
      return false;
    }
    if (draining_burst_ || handled >= PipeCommandReader::kMaxCommandsPerTick) {
      draining_burst_ = true;
      continue;
    }
    ++handled;
    if (cmd == CommandPollResult::kInvalid) {
      emit_line(out, "World Rejected invalid_command");
      continue;
    }
    if (cmd == CommandPollResult::kLoad) {
      handle_load_command(transport, out);
    }
  }

  return !command_reader_.eof();
}

void WorldCheckSupervisor::handle_load_command(sdlfe::EnetTransport& transport,
                                               std::ostream& out) {
  if (world_process_.running() || world_process_.state() != WorldProcessState::kIdle ||
      awaiting_idle_ || round_host_.match().phase() != Phase::kLobby) {
    emit_line(out, "World Rejected busy");
    return;
  }

  const HostResult load_result = round_host_.request_load(transport, RoundHost::Clock::now());
  if (load_result != HostResult::kOk) {
    emit_line(out, std::string("World Rejected ") + reject_reason_text(load_result));
    return;
  }

  const uint64_t generation = round_host_.match().generation();
  const std::array<uint32_t, 2> pilots = round_host_.match().bound_pilots();
  if (!world_process_.start(game_root_, generation, pilots)) {
    round_host_.fail_loading(generation);
    world_process_.cancel();
    emit_line(out, "World Failed " + std::to_string(generation) + " start_failed");
    emit_line(out, "World Idle");
    return;
  }

  awaiting_idle_ = true;
  emit_line(out, "World Loading " + std::to_string(generation) + " " + std::to_string(pilots[0]) +
                     " " + std::to_string(pilots[1]));
}

void WorldCheckSupervisor::emit_idle_if_ready(std::ostream& out) {
  if (awaiting_idle_ && !world_process_.running() &&
      world_process_.state() == WorldProcessState::kIdle &&
      round_host_.match().phase() == Phase::kLobby) {
    awaiting_idle_ = false;
    emit_line(out, "World Idle");
  }
}

void WorldCheckSupervisor::shutdown() {
  world_process_.cleanup();
  round_host_.reset_host();
  awaiting_idle_ = false;
}

}  // namespace mw3server
