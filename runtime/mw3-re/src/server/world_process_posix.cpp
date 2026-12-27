#include "server/world_process.h"

#include <cerrno>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace mw3server::detail {
namespace {

class ScopedFd {
 public:
  explicit ScopedFd(int fd = -1) : fd_(fd) {}
  ~ScopedFd() { close(); }

  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;

  int get() const { return fd_; }
  bool valid() const { return fd_ >= 0; }

  int release() {
    const int released = fd_;
    fd_ = -1;
    return released;
  }

  void reset(int fd = -1) {
    close();
    fd_ = fd;
  }

  void close() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

 private:
  int fd_ = -1;
};

// Blocks SIGPIPE on the calling thread for a pipe write and drains any pending
// SIGPIPE generated during the scope without mutating process-wide handlers.
class ScopedSigpipeBlock {
 public:
  ScopedSigpipeBlock() {
    sigset_t pipe_mask;
    sigemptyset(&pipe_mask);
    sigaddset(&pipe_mask, SIGPIPE);
    sigset_t pending;
    sigemptyset(&pending);
    if (::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
      was_pending_ = true;
    }
    if (::pthread_sigmask(SIG_BLOCK, &pipe_mask, &old_mask_) == 0) {
      blocked_ = true;
    }
  }

  ~ScopedSigpipeBlock() {
    if (!blocked_) {
      return;
    }
    if (!was_pending_) {
      sigset_t pipe_mask;
      sigemptyset(&pipe_mask);
      sigaddset(&pipe_mask, SIGPIPE);
#if defined(__linux__)
      struct timespec zero_wait = {0, 0};
      while (::sigtimedwait(&pipe_mask, nullptr, &zero_wait) < 0 && errno == EINTR) {
      }
#else
      sigset_t pending;
      sigemptyset(&pending);
      if (::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
        int sig = 0;
        ::sigwait(&pipe_mask, &sig);
      }
#endif
    }
    ::pthread_sigmask(SIG_SETMASK, &old_mask_, nullptr);
  }

  ScopedSigpipeBlock(const ScopedSigpipeBlock&) = delete;
  ScopedSigpipeBlock& operator=(const ScopedSigpipeBlock&) = delete;

 private:
  sigset_t old_mask_ = {};
  bool blocked_ = false;
  bool was_pending_ = false;
};

bool create_cloexec_pipe(ScopedFd* read_end, ScopedFd* write_end) {
  int fds[2] = {-1, -1};
#if defined(__linux__)
  if (::pipe2(fds, O_CLOEXEC) != 0) {
    return false;
  }
#else
  if (::pipe(fds) != 0) {
    return false;
  }
  if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    ::close(fds[0]);
    ::close(fds[1]);
    return false;
  }
#endif
  read_end->reset(fds[0]);
  write_end->reset(fds[1]);
  return true;
}

bool set_nonblocking(int fd) {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0) return false;
  return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

void close_fds_from_three(long max_fd) {
#if defined(__linux__) && defined(SYS_close_range)
  if (::syscall(SYS_close_range, 3u, ~0u, 0u) == 0) {
    return;
  }
#endif
  for (long fd = 3; fd < max_fd; ++fd) {
    ::close(static_cast<int>(fd));
  }
}

bool write_initial_request_nonblocking(int fd, const uint8_t* data, size_t size) {
  ScopedSigpipeBlock sigpipe_guard;
  size_t total = 0;
  while (total < size) {
    const ssize_t n = ::write(fd, data + total, size - total);
    if (n > 0) {
      total += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
  return true;
}

}  // namespace

struct PlatformChild {
  pid_t pid = -1;
  ScopedFd stdin_write;
  ScopedFd stdout_read;
};

void PlatformChildDeleter::operator()(PlatformChild* child) const noexcept {
  delete child;
}

bool resolve_sibling_world_executable(std::filesystem::path* out_path) {
  if (out_path == nullptr) return false;

  std::filesystem::path self_path;
#if defined(__linux__)
  std::vector<char> buffer(4096, '\0');
  for (;;) {
    const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (length < 0) {
      return false;
    }
    if (static_cast<size_t>(length) < buffer.size()) {
      self_path = std::filesystem::path(std::string(buffer.data(), static_cast<size_t>(length)));
      break;
    }
    if (buffer.size() >= 65536) {
      return false;
    }
    buffer.resize(buffer.size() * 2, '\0');
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  ::_NSGetExecutablePath(nullptr, &size);
  if (size == 0) return false;
  std::string buffer(size, '\0');
  if (::_NSGetExecutablePath(buffer.data(), &size) != 0) {
    return false;
  }
  std::error_code ec;
  self_path = std::filesystem::weakly_canonical(std::filesystem::path(buffer.c_str()), ec);
  if (ec) return false;
#else
  return false;
#endif

  const std::filesystem::path candidate = self_path.parent_path() / "mw3world";
  std::error_code ec;
  if (!candidate.is_absolute() || !std::filesystem::is_regular_file(candidate, ec) || ec) {
    return false;
  }

  *out_path = candidate;
  return true;
}

bool create_private_scratch_dir(std::filesystem::path* out_dir) {
  if (out_dir == nullptr) return false;

  std::error_code ec;
  const std::filesystem::path temp_root = std::filesystem::temp_directory_path(ec);
  if (ec || temp_root.empty() || !temp_root.is_absolute()) {
    return false;
  }

  std::string tmpl = (temp_root / "mw3world-XXXXXX").string();
  std::vector<char> mutable_tmpl(tmpl.begin(), tmpl.end());
  mutable_tmpl.push_back('\0');
  if (::mkdtemp(mutable_tmpl.data()) == nullptr) {
    return false;
  }

  *out_dir = std::filesystem::path(mutable_tmpl.data());
  return true;
}

PlatformChildPtr spawn_world_child(const std::filesystem::path& exe_path,
                                   const std::filesystem::path& scratch_dir,
                                   const uint8_t* initial_request, size_t request_size) {
  if (initial_request == nullptr || request_size == 0 ||
      request_size > kMaxWorldRequestFrameBytes) {
    return nullptr;
  }

  ScopedFd stdin_read;
  ScopedFd stdin_write;
  if (!create_cloexec_pipe(&stdin_read, &stdin_write)) {
    return nullptr;
  }

  ScopedFd stdout_read;
  ScopedFd stdout_write;
  if (!create_cloexec_pipe(&stdout_read, &stdout_write)) {
    return nullptr;
  }

  if (!set_nonblocking(stdin_write.get()) || !set_nonblocking(stdout_read.get())) {
    return nullptr;
  }
#if defined(F_SETPIPE_SZ)
  // As small as on Windows: only the world's newest state is of use, and the
  // default holds 17 seconds of old ones. A refusal does no harm.
  constexpr int kStatePipeBytes = 8192;
  ::fcntl(stdout_read.get(), F_SETPIPE_SZ, kStatePipeBytes);
#endif

  // Prepare strings and argv before fork() so the child performs only
  // async-signal-safe operations between fork() and execv().
  const std::string exe_str = exe_path.string();
  const std::string scratch_str = scratch_dir.string();
  std::string flag_str = kWorldPipeFlag;
  std::vector<char> exe_buf(exe_str.begin(), exe_str.end());
  exe_buf.push_back('\0');
  std::vector<char> flag_buf(flag_str.begin(), flag_str.end());
  flag_buf.push_back('\0');
  char* const child_argv[3] = {exe_buf.data(), flag_buf.data(), nullptr};

  long max_fd = ::sysconf(_SC_OPEN_MAX);
  if (max_fd < 1024) {
    max_fd = 1024;
  }

  PlatformChildPtr result(new PlatformChild());
  const pid_t parent_pid = ::getpid();
  const pid_t pid = ::fork();
  if (pid < 0) {
    return nullptr;
  }

  if (pid == 0) {
#if defined(__linux__)
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != parent_pid) {
      ::_exit(127);
    }
#else
    (void)parent_pid;
#endif

    if (::chdir(scratch_str.c_str()) != 0) {
      ::_exit(127);
    }

    if (::dup2(stdin_read.get(), STDIN_FILENO) < 0 ||
        ::dup2(stdout_write.get(), STDOUT_FILENO) < 0) {
      ::_exit(127);
    }

    const int dev_null = ::open("/dev/null", O_WRONLY);
    if (dev_null < 0 || ::dup2(dev_null, STDERR_FILENO) < 0) {
      ::_exit(127);
    }

    close_fds_from_three(max_fd);
    ::execv(child_argv[0], child_argv);
    ::_exit(127);
  }

  // Parent: close child-side pipe ends immediately so EOF detection works.
  stdin_read.close();
  stdout_write.close();

  result->pid = pid;
  if (!write_initial_request_nonblocking(stdin_write.get(), initial_request, request_size)) {
    // No reply pipe means poll() fails closed. Never wait on the server thread.
    force_terminate_child(result.get());
    return result;
  }
  result->stdin_write.reset(stdin_write.release());
  result->stdout_read.reset(stdout_read.release());
  return result;
}

void interrupt_held_spawn(std::thread::native_handle_type /*spawning_thread*/) {
  // Nothing to do: fork() returns at once, and only the child waits in execv(),
  // where SIGKILL still ends it.
}

bool read_child_reply_nonblocking(PlatformChild* child, uint8_t* buffer, size_t max_bytes,
                                  size_t* bytes_read, bool* eof) {
  if (bytes_read != nullptr) *bytes_read = 0;
  if (eof != nullptr) *eof = false;
  if (child == nullptr || !child->stdout_read.valid() || buffer == nullptr || max_bytes == 0 ||
      bytes_read == nullptr || eof == nullptr) {
    return false;
  }

  const ssize_t n = ::read(child->stdout_read.get(), buffer, max_bytes);
  if (n > 0) {
    *bytes_read = static_cast<size_t>(n);
    return true;
  }
  if (n == 0) {
    *eof = true;
    return true;
  }
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
    return true;
  }
  return false;
}

bool write_child_orders_nonblocking(PlatformChild* child, const uint8_t* data, size_t size,
                                    size_t* bytes_written) {
  *bytes_written = 0;
  if (child == nullptr || !child->stdin_write.valid()) return false;
  ScopedSigpipeBlock sigpipe_guard;
  const ssize_t count = ::write(child->stdin_write.get(), data, size);
  if (count >= 0) {
    *bytes_written = static_cast<size_t>(count);
    return true;
  }
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

void close_child_stdin(PlatformChild* child) {
  if (child != nullptr) {
    child->stdin_write.close();
  }
}

void close_child_reply(PlatformChild* child) {
  if (child != nullptr) {
    child->stdout_read.close();
  }
}

bool try_reap_child_nonblocking(PlatformChild* child) {
  if (child == nullptr || child->pid <= 0) {
    return true;
  }
  int status = 0;
  const pid_t r = ::waitpid(child->pid, &status, WNOHANG);
  if (r == child->pid || (r < 0 && errno == ECHILD)) {
    child->pid = -1;
    child->stdin_write.close();
    child->stdout_read.close();
    return true;
  }
  return false;
}

void force_terminate_child(PlatformChild* child) {
  if (child != nullptr && child->pid > 0) {
    ::kill(child->pid, SIGKILL);
  }
}

bool wait_for_child_exit_bounded(PlatformChild* child, std::chrono::milliseconds timeout) {
  if (try_reap_child_nonblocking(child)) {
    return true;
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (try_reap_child_nonblocking(child)) {
      return true;
    }
  }
  return try_reap_child_nonblocking(child);
}

}  // namespace mw3server::detail
