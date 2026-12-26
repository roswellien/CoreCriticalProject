#include <array>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "server/round_world.h"
#include "server/world_protocol.h"

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_stop_signal(int /*signal_number*/) {
  g_stop_requested = 1;
}

void install_signal_handlers() {
#if defined(_WIN32)
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);
#ifdef SIGBREAK
  std::signal(SIGBREAK, handle_stop_signal);
#endif
#else
  std::signal(SIGPIPE, SIG_IGN);
  struct sigaction action = {};
  action.sa_handler = handle_stop_signal;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;  // Omit SA_RESTART so blocking stdin reads unwind on stop signals.
  ::sigaction(SIGINT, &action, nullptr);
  ::sigaction(SIGTERM, &action, nullptr);
#endif
}

class OwnedFd {
 public:
  explicit OwnedFd(int fd = -1) : fd_(fd) {}
  ~OwnedFd() { close(); }

  OwnedFd(const OwnedFd&) = delete;
  OwnedFd& operator=(const OwnedFd&) = delete;

  int get() const { return fd_; }

  int release() {
    const int released = fd_;
    fd_ = -1;
    return released;
  }

  void reset(int new_fd = -1) {
    close();
    fd_ = new_fd;
  }

  void close() {
    if (fd_ < 0) return;
#if defined(_WIN32)
    ::_close(fd_);
#else
    ::close(fd_);
#endif
    fd_ = -1;
  }

 private:
  int fd_ = -1;
};

// Saves a private duplicate of inherited stdout for binary replies and
// redirects stdout to stderr before engine startup so diagnostics cannot
// contaminate the reply pipe.
bool prepare_pipe_descriptors(int* stdin_fd, OwnedFd* reply_fd) {
  std::fflush(stdout);
  std::fflush(stderr);

#if defined(_WIN32)
  if (::_setmode(0, _O_BINARY) == -1 || ::_setmode(1, _O_BINARY) == -1) {
    return false;
  }
  const int duplicated_stdout = ::_dup(1);
  if (duplicated_stdout < 0) {
    return false;
  }
  OwnedFd saved_reply(duplicated_stdout);
  if (::_setmode(saved_reply.get(), _O_BINARY) == -1) {
    return false;
  }
  if (::_dup2(2, 1) != 0) {
    return false;
  }
  const HANDLE stderr_handle = ::GetStdHandle(STD_ERROR_HANDLE);
  if (stderr_handle != nullptr && stderr_handle != INVALID_HANDLE_VALUE) {
    ::SetStdHandle(STD_OUTPUT_HANDLE, stderr_handle);
  }
  *stdin_fd = 0;
  reply_fd->reset(saved_reply.release());
  return true;
#else
  const int duplicated_stdout = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
  if (duplicated_stdout < 0) {
    return false;
  }
  OwnedFd saved_reply(duplicated_stdout);
  if (::dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
    return false;
  }
  *stdin_fd = STDIN_FILENO;
  reply_fd->reset(saved_reply.release());
  return true;
#endif
}

bool read_exact(int fd, uint8_t* buffer, size_t count) {
  size_t total_read = 0;
  while (total_read < count) {
#if defined(_WIN32)
    const int n = ::_read(fd, buffer + total_read, static_cast<unsigned int>(count - total_read));
    if (n <= 0) return false;
    total_read += static_cast<size_t>(n);
#else
    const ssize_t n = ::read(fd, buffer + total_read, count - total_read);
    if (n < 0) {
      if (errno == EINTR && g_stop_requested == 0) continue;
      return false;
    }
    if (n == 0) return false;
    total_read += static_cast<size_t>(n);
#endif
  }
  return true;
}

bool write_exact(int fd, const uint8_t* buffer, size_t count) {
  size_t total_written = 0;
  while (total_written < count) {
#if defined(_WIN32)
    const int n =
        ::_write(fd, buffer + total_written, static_cast<unsigned int>(count - total_written));
    if (n <= 0) return false;
    total_written += static_cast<size_t>(n);
#else
    const ssize_t n = ::write(fd, buffer + total_written, count - total_written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    total_written += static_cast<size_t>(n);
#endif
  }
  return true;
}

bool read_request(int stdin_fd, mw3server::WorldLoadRequest* out) {
  uint8_t prefix[mw3server::kWorldRequestPrefixBytes] = {};
  if (!read_exact(stdin_fd, prefix, sizeof(prefix))) {
    return false;
  }

  uint32_t payload_length = 0;
  if (!mw3server::read_world_request_length_prefix(prefix, &payload_length)) {
    return false;
  }

  std::vector<uint8_t> payload(payload_length);
  if (!read_exact(stdin_fd, payload.data(), payload.size())) {
    return false;
  }

  return mw3server::decode_world_request_payload(payload.data(), payload.size(), out);
}

bool build_verified_reply(const mw3server::WorldLoadRequest& request,
                          const mw3server::RoundWorldConfig& config,
                          const mw3server::RoundWorld& world,
                          mw3server::WorldReadyReply* out) {
  if (!world.is_loaded()) return false;

  const std::vector<mw3server::SpawnedPilot>& pilots = world.pilots();
  if (pilots.size() != 2) return false;
  if (pilots[0].mech == nullptr || pilots[1].mech == nullptr) return false;
  if (pilots[0].mech == pilots[1].mech) return false;

  mw3server::WorldReadyReply reply;
  reply.generation = request.generation;
  for (size_t i = 0; i < 2; ++i) {
    if (pilots[i].pilot_id != request.pilot_ids[i]) return false;
    if (pilots[i].mech_roster != config.mech_roster) return false;
    if (!std::isfinite(pilots[i].spawn_yaw)) return false;
    reply.pilots[i].pilot_id = pilots[i].pilot_id;
    reply.pilots[i].spawn_position = pilots[i].spawn_position;
  }

  if (!mw3server::world_ready_matches_request(request, reply)) return false;

  *out = reply;
  return true;
}

// Keeps the loaded world alive until the supervisor closes stdin (EOF).
// Any extra bytes after the single request are rejected as a protocol error.
bool wait_for_stdin_eof(int stdin_fd) {
  uint8_t extra_byte = 0;
  while (g_stop_requested == 0) {
#if defined(_WIN32)
    const int n = ::_read(stdin_fd, &extra_byte, 1);
    if (n == 0) return true;
    return false;
#else
    const ssize_t n = ::read(stdin_fd, &extra_byte, 1);
    if (n == 0) return true;
    if (n < 0) {
      if (errno == EINTR) {
        if (g_stop_requested != 0) return true;
        continue;
      }
      return false;
    }
    return false;
#endif
  }
  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  if (argc != 2 || argv[1] == nullptr || std::string_view(argv[1]) != "--pipe-v1") {
    std::fprintf(stderr, "mw3world: expected exact --pipe-v1 argument\n");
    return 1;
  }

  install_signal_handlers();

  int stdin_fd = -1;
  OwnedFd reply_fd;
  if (!prepare_pipe_descriptors(&stdin_fd, &reply_fd)) {
    std::fprintf(stderr, "mw3world: failed to initialize pipe descriptors\n");
    return 1;
  }

  mw3server::WorldLoadRequest request;
  if (!read_request(stdin_fd, &request)) {
    std::fprintf(stderr, "mw3world: invalid load request\n");
    return 1;
  }

  mw3server::RoundWorldConfig config;
  config.game_dir = std::filesystem::u8path(request.game_root);
  config.scratch_dir = std::filesystem::u8path(request.scratch_dir);
  config.pilot_ids = {request.pilot_ids[0], request.pilot_ids[1]};

  mw3server::RoundWorld world;
  const mw3server::WorldResult load_result = world.load(config);
  if (load_result != mw3server::WorldResult::kOk) {
    std::fprintf(stderr, "mw3world: world load failed (%u)\n",
                 static_cast<unsigned>(load_result));
    return 1;
  }

  mw3server::WorldReadyReply reply;
  std::array<uint8_t, mw3server::kWorldReadyFrameBytes> reply_frame = {};
  if (!build_verified_reply(request, config, world, &reply) ||
      !mw3server::encode_world_ready(reply, &reply_frame)) {
    std::fprintf(stderr, "mw3world: post-load verification failed\n");
    return 1;
  }

  if (!write_exact(reply_fd.get(), reply_frame.data(), reply_frame.size())) {
    std::fprintf(stderr, "mw3world: failed to write reply frame\n");
    return 1;
  }
  reply_fd.close();

  return wait_for_stdin_eof(stdin_fd) ? 0 : 1;
}
