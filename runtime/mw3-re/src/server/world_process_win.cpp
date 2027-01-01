#include "server/world_process.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <random>
#include <string>
#include <vector>

namespace mw3server::detail {
namespace {

constexpr DWORD kPipeBufferBytes = kWorldPipeBytes;

class ScopedHandle {
 public:
  explicit ScopedHandle(HANDLE handle = nullptr) : handle_(handle) {}
  ~ScopedHandle() { close(); }

  ScopedHandle(const ScopedHandle&) = delete;
  ScopedHandle& operator=(const ScopedHandle&) = delete;

  HANDLE get() const { return handle_; }
  bool valid() const { return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE; }

  HANDLE release() {
    HANDLE released = handle_;
    handle_ = nullptr;
    return released;
  }

  void reset(HANDLE handle = nullptr) {
    close();
    handle_ = handle;
  }

  void close() {
    if (valid()) {
      ::CloseHandle(handle_);
    }
    handle_ = nullptr;
  }

 private:
  HANDLE handle_ = nullptr;
};

class ScopedAttributeList {
 public:
  ~ScopedAttributeList() {
    if (initialized_) {
      ::DeleteProcThreadAttributeList(list());
    }
  }

  bool init(HANDLE* handles, size_t count, HANDLE* job) {
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    if (size == 0) {
      return false;
    }
    storage_.resize(size);
    if (!::InitializeProcThreadAttributeList(list(), 2, 0, &size)) {
      return false;
    }
    initialized_ = true;
    return ::UpdateProcThreadAttribute(list(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                       count * sizeof(HANDLE), nullptr, nullptr) != FALSE &&
           ::UpdateProcThreadAttribute(list(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, job,
                                       sizeof(HANDLE), nullptr, nullptr) != FALSE;
  }

  LPPROC_THREAD_ATTRIBUTE_LIST list() {
    return reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
  }

 private:
  std::vector<uint8_t> storage_;
  bool initialized_ = false;
};

std::wstring random_hex_suffix() {
  static std::atomic<uint64_t> counter{0};
  std::random_device rd;
  const uint64_t rand_hi = static_cast<uint64_t>(rd());
  const uint64_t rand_lo = static_cast<uint64_t>(rd());
  const uint64_t seq = ++counter;
  const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());

  wchar_t buf[64] = {};
  std::swprintf(buf, sizeof(buf) / sizeof(buf[0]), L"mw3world-%lu-%llx-%08llx%08llx", pid,
                static_cast<unsigned long long>(seq),
                static_cast<unsigned long long>(rand_hi & 0xffffffffull),
                static_cast<unsigned long long>(rand_lo & 0xffffffffull));
  return std::wstring(buf);
}

}  // namespace

struct PlatformChild {
  ScopedHandle process;
  ScopedHandle job;
  ScopedHandle stdin_write;
  ScopedHandle stdout_read;
};

void PlatformChildDeleter::operator()(PlatformChild* child) const noexcept {
  delete child;
}

bool resolve_sibling_world_executable(std::filesystem::path* out_path) {
  if (out_path == nullptr) return false;

  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return false;
    }
    if (length < buffer.size()) {
      buffer.resize(length);
      break;
    }
    if (buffer.size() >= 32768) {
      return false;
    }
    buffer.resize(buffer.size() * 2, L'\0');
  }

  const std::filesystem::path candidate =
      std::filesystem::path(buffer).parent_path() / L"mw3world.exe";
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

  for (int attempt = 0; attempt < 64; ++attempt) {
    const std::filesystem::path candidate = temp_root / random_hex_suffix();
    if (::CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
      *out_dir = candidate;
      return true;
    }
    if (::GetLastError() != ERROR_ALREADY_EXISTS) {
      return false;
    }
  }
  return false;
}

PlatformChildPtr spawn_world_child(const std::filesystem::path& exe_path,
                                   const std::filesystem::path& scratch_dir,
                                   const uint8_t* initial_request, size_t request_size) {
  if (initial_request == nullptr || request_size == 0 ||
      request_size > kMaxWorldRequestFrameBytes) {
    return nullptr;
  }

  SECURITY_ATTRIBUTES inheritable = {};
  inheritable.nLength = sizeof(inheritable);
  inheritable.bInheritHandle = TRUE;

  HANDLE raw_stdin_read = nullptr;
  HANDLE raw_stdin_write = nullptr;
  if (!::CreatePipe(&raw_stdin_read, &raw_stdin_write, &inheritable, kPipeBufferBytes)) {
    return nullptr;
  }
  ScopedHandle stdin_read(raw_stdin_read);
  ScopedHandle stdin_write(raw_stdin_write);

  HANDLE raw_stdout_read = nullptr;
  HANDLE raw_stdout_write = nullptr;
  if (!::CreatePipe(&raw_stdout_read, &raw_stdout_write, &inheritable, kPipeBufferBytes)) {
    return nullptr;
  }
  ScopedHandle stdout_read(raw_stdout_read);
  ScopedHandle stdout_write(raw_stdout_write);

  // Parent pipe ends must never be inherited by the child.
  if (!::SetHandleInformation(stdin_write.get(), HANDLE_FLAG_INHERIT, 0) ||
      !::SetHandleInformation(stdout_read.get(), HANDLE_FLAG_INHERIT, 0)) {
    return nullptr;
  }

  // The server never waits for the child to read. This must be set now: Windows
  // refuses it (ERROR_PIPE_BUSY) while the pipe holds anything unread.
  DWORD order_pipe_mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
  if (!::SetNamedPipeHandleState(stdin_write.get(), &order_pipe_mode, nullptr, nullptr)) {
    return nullptr;
  }

  // Give the child an isolated NUL stderr handle so world_main can redirect
  // stdout -> stderr without leaking parent handles or diagnostics.
  ScopedHandle nul_stderr(::CreateFileW(L"NUL", GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!nul_stderr.valid()) {
    return nullptr;
  }

  // Assign the job at creation. Even abrupt parent death during startup must
  // not strand a child between CreateProcess and job assignment.
  PlatformChildPtr result(new PlatformChild());
  result->job.reset(::CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!result->job.valid() ||
      !::SetInformationJobObject(result->job.get(), JobObjectExtendedLimitInformation,
                                 &limits, sizeof(limits))) {
    return nullptr;
  }
  HANDLE job = result->job.get();
  HANDLE explicit_handles[3] = {stdin_read.get(), stdout_write.get(), nul_stderr.get()};
  ScopedAttributeList attr_list;
  if (!attr_list.init(explicit_handles, 3, &job)) {
    return nullptr;
  }

  STARTUPINFOEXW startup = {};
  startup.StartupInfo.cb = sizeof(STARTUPINFOEXW);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = stdin_read.get();
  startup.StartupInfo.hStdOutput = stdout_write.get();
  startup.StartupInfo.hStdError = nul_stderr.get();
  startup.lpAttributeList = attr_list.list();

  std::wstring command_line = L"\"" + exe_path.native() + L"\" " +
                              std::filesystem::path(kWorldPipeFlag).native();
  PROCESS_INFORMATION proc_info = {};

  const DWORD creation_flags =
      EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW;
  if (!::CreateProcessW(exe_path.c_str(), command_line.data(), nullptr, nullptr, TRUE,
                        creation_flags, nullptr, scratch_dir.c_str(), &startup.StartupInfo,
                        &proc_info)) {
    return nullptr;
  }

  result->process.reset(proc_info.hProcess);
  ::CloseHandle(proc_info.hThread);
  stdin_read.close();
  stdout_write.close();
  nul_stderr.close();
  // The initial request fits in the fresh pipe (kMaxWorldRequestFrameBytes).
  DWORD written = 0;
  if (!::WriteFile(stdin_write.get(), initial_request, static_cast<DWORD>(request_size), &written,
                   nullptr) ||
      written != static_cast<DWORD>(request_size)) {
    // No reply pipe means poll() fails closed. Keep ownership until reap.
    force_terminate_child(result.get());
    return result;
  }
  result->stdin_write.reset(stdin_write.release());
  result->stdout_read.reset(stdout_read.release());
  return result;
}

void interrupt_held_spawn(std::thread::native_handle_type spawning_thread) {
  // Windows can't end a process while one of its threads is inside a held
  // CreateProcessW, so without this a stopping server would stay until then.
  ::CancelSynchronousIo(spawning_thread);
}

bool read_child_reply_nonblocking(PlatformChild* child, uint8_t* buffer, size_t max_bytes,
                                  size_t* bytes_read, bool* eof) {
  if (bytes_read != nullptr) *bytes_read = 0;
  if (eof != nullptr) *eof = false;
  if (child == nullptr || !child->stdout_read.valid() || buffer == nullptr || max_bytes == 0 ||
      bytes_read == nullptr || eof == nullptr) {
    return false;
  }

  DWORD available = 0;
  if (!::PeekNamedPipe(child->stdout_read.get(), nullptr, 0, nullptr, &available, nullptr)) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_BROKEN_PIPE) {
      *eof = true;
      return true;
    }
    return false;
  }

  if (available == 0) {
    return true;
  }

  const DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, max_bytes));
  DWORD actual = 0;
  if (!::ReadFile(child->stdout_read.get(), buffer, to_read, &actual, nullptr)) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_BROKEN_PIPE) {
      *eof = true;
      return true;
    }
    return false;
  }
  if (actual == 0) {
    *eof = true;
    return true;
  }

  *bytes_read = static_cast<size_t>(actual);
  return true;
}

bool write_child_orders_nonblocking(PlatformChild* child, const uint8_t* data, size_t size,
                                    size_t* bytes_written) {
  *bytes_written = 0;
  if (child == nullptr || !child->stdin_write.valid()) return false;
  // A full pipe in this mode takes only a part, or nothing. It takes nothing of
  // a write larger than itself, so the orders go in small pieces.
  constexpr size_t kPieceBytes = 1024;
  while (*bytes_written < size) {
    const DWORD piece = static_cast<DWORD>(std::min(size - *bytes_written, kPieceBytes));
    DWORD count = 0;
    if (!::WriteFile(child->stdin_write.get(), data + *bytes_written, piece, &count, nullptr)) {
      return false;
    }
    *bytes_written += count;
    if (count < piece) break;
  }
  return true;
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
  if (child == nullptr || !child->process.valid()) {
    return true;
  }
  const DWORD wait = ::WaitForSingleObject(child->process.get(), 0);
  if (wait == WAIT_OBJECT_0) {
    child->stdin_write.close();
    child->stdout_read.close();
    child->process.close();
    child->job.close();
    return true;
  }
  return false;
}

void force_terminate_child(PlatformChild* child) {
  if (child == nullptr) {
    return;
  }
  if (child->job.valid()) {
    ::TerminateJobObject(child->job.get(), 1);
  }
  if (child->process.valid()) {
    ::TerminateProcess(child->process.get(), 1);
  }
}

bool wait_for_child_exit_bounded(PlatformChild* child, std::chrono::milliseconds timeout) {
  if (child == nullptr || !child->process.valid()) {
    return true;
  }
  const long long clamped_ms = std::min<long long>(timeout.count(), 60000);
  const DWORD wait_ms = clamped_ms > 0 ? static_cast<DWORD>(clamped_ms) : 0u;
  const DWORD wait = ::WaitForSingleObject(child->process.get(), wait_ms);
  if (wait == WAIT_OBJECT_0) {
    child->stdin_write.close();
    child->stdout_read.close();
    child->process.close();
    child->job.close();
    return true;
  }
  return false;
}

}  // namespace mw3server::detail
