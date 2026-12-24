#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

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

namespace {

constexpr uint32_t kServiceTimeoutMs = 10;
constexpr int kMaxPacketsPerTick = 64;
constexpr std::chrono::seconds kMaxPeerLifetime{180};
constexpr std::chrono::seconds kMaxStallLifetime{90};
constexpr size_t kMaxCommandLineBytes = 64;
constexpr size_t kMaxCommandReadBytesPerTick = 256;

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_stop_signal(int /*signal_number*/) {
  g_stop_requested = 1;
}

void install_signal_handlers() {
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);
#ifdef SIGBREAK
  std::signal(SIGBREAK, handle_stop_signal);
#endif
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif
}

bool parse_strict_port(std::string_view text, uint16_t* out) {
  if (text.empty()) return false;
  if (text.size() > 1 && text[0] == '0') return false;
  for (char ch : text) {
    if (ch < '0' || ch > '9') return false;
  }
  uint32_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end || value < 1 || value > 65535) return false;
  *out = static_cast<uint16_t>(value);
  return true;
}

// Writes the current process ID to a new regular file in the current working
// directory without following links or overwriting an existing file.
void write_pid_file_if_safe(const char* filename) {
  char pid_text[32] = {};
#if defined(_WIN32)
  const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());
  const int len = std::snprintf(pid_text, sizeof(pid_text), "%lu\n", pid);
  if (len <= 0) return;

  const HANDLE handle =
      ::CreateFileA(filename, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  ::WriteFile(handle, pid_text, static_cast<DWORD>(len), &written, nullptr);
  ::CloseHandle(handle);
#else
  const unsigned long pid = static_cast<unsigned long>(::getpid());
  const int len = std::snprintf(pid_text, sizeof(pid_text), "%lu\n", pid);
  if (len <= 0) return;

  const int fd = ::open(filename, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  const ssize_t written = ::write(fd, pid_text, static_cast<size_t>(len));
  (void)written;
  ::close(fd);
#endif
}

// Substitute sibling fixture for isolated tests: holds loading with zero stdout
// output and ignores stdin EOF so the parent must exercise forced termination.
// Strictly bounded in duration and never reports success.
int run_stall_fixture() {
  write_pid_file_if_safe("stall_child.pid");
  const auto deadline = std::chrono::steady_clock::now() + kMaxStallLifetime;
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return 1;
}

class OptionalPipeLeaveWatcher {
 public:
  void init() {
#if defined(_WIN32)
    const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
    if (stdin_handle != nullptr && stdin_handle != INVALID_HANDLE_VALUE &&
        ::GetFileType(stdin_handle) == FILE_TYPE_PIPE) {
      active_ = true;
    }
#else
    struct stat st {};
    if (::fstat(STDIN_FILENO, &st) == 0 && S_ISFIFO(st.st_mode)) {
      const int flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
      if (flags >= 0 && ::fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) == 0) {
        active_ = true;
      }
    }
#endif
  }

  // Returns true when the test harness requests leave via command or pipe EOF.
  bool should_leave() {
    if (!active_) return false;

    char buf[kMaxCommandReadBytesPerTick] = {};
    size_t bytes_read = 0;
#if defined(_WIN32)
    const HANDLE stdin_handle = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD available = 0;
    if (!::PeekNamedPipe(stdin_handle, nullptr, 0, nullptr, &available, nullptr)) {
      return true;
    }
    if (available == 0) {
      return false;
    }
    const DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, sizeof(buf)));
    DWORD actual = 0;
    if (!::ReadFile(stdin_handle, buf, to_read, &actual, nullptr) || actual == 0) {
      return true;
    }
    bytes_read = static_cast<size_t>(actual);
#else
    const ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
    if (n == 0) {
      return true;
    }
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return false;
      }
      return true;
    }
    bytes_read = static_cast<size_t>(n);
#endif

    for (size_t i = 0; i < bytes_read; ++i) {
      const char ch = buf[i];
      if (ch == '\n') {
        if (!discarding_) {
          if (!line_.empty() && line_.back() == '\r') {
            line_.pop_back();
          }
          if (line_ == "leave" || line_ == "quit") {
            return true;
          }
        }
        line_.clear();
        discarding_ = false;
        continue;
      }
      if (discarding_) continue;
      if (line_.size() >= kMaxCommandLineBytes) {
        discarding_ = true;
        line_.clear();
        continue;
      }
      line_.push_back(ch);
    }
    return false;
  }

 private:
  bool active_ = false;
  bool discarding_ = false;
  std::string line_;
};

}  // namespace

int main(int argc, char* argv[]) {
  if (argc == 2 && argv[1] != nullptr && std::string_view(argv[1]) == "--pipe-v1") {
    return run_stall_fixture();
  }

  if (argc != 3 || argv[1] == nullptr || argv[2] == nullptr) {
    std::cerr << "Usage: server_world_peer PORT NAME\n";
    return 1;
  }

  uint16_t port = 0;
  if (!parse_strict_port(argv[1], &port)) {
    std::cerr << "Invalid port: " << argv[1] << "\n";
    return 1;
  }

  const std::string name(argv[2]);
  if (name.empty() || name.size() > 63) {
    std::cerr << "Invalid player name\n";
    return 1;
  }

  install_signal_handlers();

  sdlfe::NetOptions options;
  options.bind = "127.0.0.1";
  options.port = 0;
  options.discovery_port = -1;
  options.dedicated_client = true;

  sdlfe::EnetTransport client(options);
  if (!client.ok()) {
    std::cerr << "Failed to initialize loopback client transport\n";
    return 1;
  }

  const std::string address = "127.0.0.1:" + std::to_string(port);
  if (!client.join(address)) {
    if (client.last_refusal() == znet::RefusalReason::kFull) {
      std::cout << "Full\n" << std::flush;
      client.close();
      return 0;
    }
    std::cerr << "Failed to join (" << static_cast<unsigned>(client.last_refusal()) << ")\n";
    client.close();
    return 1;
  }

  const uint32_t player_id = client.create_player(name, name);
  if (player_id == 0) {
    if (client.last_refusal() == znet::RefusalReason::kFull) {
      std::cout << "Full\n" << std::flush;
      client.close();
      return 0;
    }
    std::cerr << "Failed to create player (" << static_cast<unsigned>(client.last_refusal())
              << ")\n";
    client.close();
    return 1;
  }

  std::cout << "Joined " << player_id << "\n" << std::flush;

  OptionalPipeLeaveWatcher leave_watcher;
  leave_watcher.init();

  const auto deadline = std::chrono::steady_clock::now() + kMaxPeerLifetime;
  bool session_lost = false;
  while (!g_stop_requested && !session_lost && std::chrono::steady_clock::now() < deadline) {
    client.service(kServiceTimeoutMs);
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
      znet::Packet packet;
      if (!client.receive(&packet)) break;
      if (packet.from == 0 && packet.sys.kind == znet::kSysSessionLost) {
        session_lost = true;
        break;
      }
    }
    if (leave_watcher.should_leave()) {
      break;
    }
  }

  if (!session_lost) {
    client.destroy_player(player_id);
    client.service(20);
  }
  client.close();
  return 0;
}
