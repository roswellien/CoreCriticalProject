#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <string>

#include "server/round_host.h"
#include "server/world_process.h"

namespace sdlfe {
class EnetTransport;
}  // namespace sdlfe

namespace mw3server {

enum class CommandPollResult : uint8_t {
  kNone = 0,
  kLoad,
  kInvalid,
  kEof,
};

// Nonblocking line reader for a redirected stdin pipe. Accepts only exact
// "load\n" or "load\r\n" commands, caps work per tick, discards oversized lines
// without unbounded allocation, and reports EOF without stalling ENet.
class PipeCommandReader {
 public:
  static constexpr size_t kMaxLineBytes = 64;
  static constexpr size_t kMaxBytesPerTick = 512;
  static constexpr int kMaxCommandsPerTick = 8;

  PipeCommandReader() = default;

  PipeCommandReader(const PipeCommandReader&) = delete;
  PipeCommandReader& operator=(const PipeCommandReader&) = delete;

  // Verifies that stdin is a redirected pipe and prepares nonblocking reads.
  bool init(std::string* error);

  // Resets the per-tick byte budget before polling commands for this tick.
  void begin_tick();

  // Returns the next parsed command, kNone if no full line is ready within this
  // tick's budget, or kEof when the pipe closes or errors.
  CommandPollResult poll();

  bool eof() const { return eof_; }
  bool budget_exhausted() const { return tick_bytes_read_ >= kMaxBytesPerTick; }

 private:
  bool refill_buffer();

  char pending_[256] = {};
  size_t pending_pos_ = 0;
  size_t pending_len_ = 0;
  size_t tick_bytes_read_ = 0;
  std::string line_buf_;
  bool discarding_oversized_ = false;
  bool pipe_eof_ = false;
  bool eof_ = false;
  bool initialized_ = false;
};

// Coordinates one long-lived RoundHost and WorldProcess for dev-only
// --world-check supervision inside mw3server's real ENet service loop.
class WorldCheckSupervisor {
 public:
  WorldCheckSupervisor(const WorldCheckSupervisor&) = delete;
  WorldCheckSupervisor& operator=(const WorldCheckSupervisor&) = delete;

  // Validates the private operator data root (via inspect_stock_content) and
  // redirected pipe stdin before the server binds its UDP socket.
  static std::unique_ptr<WorldCheckSupervisor> create(const std::string& root_dir,
                                                      std::string* error);

  // Runs one nonblocking supervision tick after EnetTransport::service():
  // syncs membership, polls the child, handles verified readiness/abort/fail,
  // and polls bounded stdin commands. Returns false when stdin reaches EOF.
  bool tick(sdlfe::EnetTransport& transport, std::ostream& out);

  // Bounded synchronous cleanup for server shutdown: terminates/reaps any
  // active child and resets RoundHost before EnetTransport::close().
  void shutdown();

 private:
  WorldCheckSupervisor() = default;

  void handle_load_command(sdlfe::EnetTransport& transport, std::ostream& out);
  void emit_idle_if_ready(std::ostream& out);

  std::filesystem::path game_root_;
  RoundHost round_host_;
  WorldProcess world_process_;
  PipeCommandReader command_reader_;
  bool awaiting_idle_ = false;
  bool draining_burst_ = false;
};

}  // namespace mw3server
