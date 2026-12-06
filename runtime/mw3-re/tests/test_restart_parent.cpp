// Checks for restart_wait_parent (restart_parent.h) with real processes, on Windows: a restarted start
// closes the process it comes from when that process is stuck in its exit (playtest, 2026-12-04: two
// games running side by side after a MODS restart), waits for one that ends by itself, and leaves alone
// a process id that now names another program.
//
// The roles, all this program: the check starts an "old" run, the old run starts a "new" run (so the
// old one is the new one's parent and was started first, as with restart_into), and the new run calls
// restart_wait_parent on the old one and writes the outcome to a file the check reads.
#include "frontend/sdl/log_start.h"
#include "frontend/sdl/restart_parent.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {
std::string own_path() {
  char buf[32768];
  const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
  return std::string(buf, n);
}

// Starts `line` and returns its process (the caller closes it); null when it could not start.
HANDLE start(std::string line) {
  STARTUPINFOA si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return nullptr;
  CloseHandle(pi.hThread);
  return pi.hProcess;
}

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

int outcome_in(const std::string& file) {
  std::ifstream in(file);
  int outcome = -1;
  in >> outcome;
  return outcome;
}

// The old run: starts the new run on itself, then stays (stuck) or ends soon after.
int old_run(const std::string& file, bool stuck) {
  const std::string line = quoted(own_path()) + " --new " + std::to_string(GetCurrentProcessId()) + " " + quoted(file);
  const HANDLE child = start(line);
  if (!child) return 2;
  CloseHandle(child);
  if (stuck) Sleep(30000);  // far past the new run's wait: only being closed ends it early
  else Sleep(150);  // past the start, inside the new run's 300 ms wait: it usually sees the end
  return 0;
}

// The new run: waits for the given process as a restarted game does, and says what happened.
int new_run(unsigned long parent, const std::string& file) {
  const sdlfe::RestartParent r = sdlfe::restart_wait_parent(parent, 300);
  std::ofstream(file) << static_cast<int>(r.outcome) << "\n" << r.words() << "\n";
  return 0;
}

// One old run, stuck or not: the outcome the new run saw and the old run's exit code.
bool check_old(const std::string& dir, bool stuck, int want_outcome, int also_fine, DWORD want_exit) {
  const std::string file = dir + (stuck ? "\\stuck.txt" : "\\quick.txt");
  DeleteFileA(file.c_str());
  const HANDLE old = start(quoted(own_path()) + (stuck ? " --old-stuck " : " --old-quick ") + quoted(file));
  if (!old) return std::printf("could not start the old run\n"), false;
  const bool ended = WaitForSingleObject(old, 10000) == WAIT_OBJECT_0;
  DWORD exit = 0;
  GetExitCodeProcess(old, &exit);
  if (!ended) TerminateProcess(old, 1);
  CloseHandle(old);
  int outcome = -1;
  for (int i = 0; i < 100 && (outcome = outcome_in(file)) < 0; ++i) Sleep(50);
  const char* name = stuck ? "stuck old run" : "old run that ends";
  if (!ended) return std::printf("%s: still running after 10 s\n", name), false;
  if (exit != want_exit) return std::printf("%s: exit %lu, want %lu\n", name, exit, want_exit), false;
  if (outcome != want_outcome && outcome != also_fine) return std::printf("%s: outcome %d, want %d\n", name, outcome, want_outcome), false;
  return true;
}

// The checker run of check_later: waits for the id the check writes into `id_file`, then looks at it.
int new_run_later(const std::string& id_file, const std::string& file) {
  unsigned long id = 0;
  for (int i = 0; i < 200 && id == 0; ++i) {
    std::ifstream in(id_file);
    in >> id;
    if (id == 0) Sleep(50);
  }
  return id == 0 ? 2 : new_run(id, file);
}

// This same program, started after the run that looks at it (a reused id): left running. The checker
// starts first and waits; the target starts second, so it was created later.
bool check_later(const std::string& dir) {
  const std::string file = dir + "\\later.txt", id_file = dir + "\\later-id.txt";
  DeleteFileA(file.c_str()), DeleteFileA(id_file.c_str());
  const HANDLE checker = start(quoted(own_path()) + " --new-later " + quoted(id_file) + " " + quoted(file));
  if (!checker) return std::printf("could not start the checker\n"), false;
  Sleep(200);  // the checker's creation time strictly before the target's
  const HANDLE target = start(quoted(own_path()) + " --linger");
  bool ok = target != nullptr;
  if (target) std::ofstream(id_file) << GetProcessId(target) << "\n";
  WaitForSingleObject(checker, 10000);
  CloseHandle(checker);
  const int outcome = outcome_in(file);
  const bool still_running = target && WaitForSingleObject(target, 0) == WAIT_TIMEOUT;
  if (target) TerminateProcess(target, 0), CloseHandle(target);
  if (outcome != sdlfe::RestartParent::kNotOurs) ok = false, std::printf("later start: outcome %d, want %d\n", outcome, int{sdlfe::RestartParent::kNotOurs});
  if (!still_running) ok = false, std::printf("later start: it was closed\n");
  return ok;
}

// A process id that names another program (here ping.exe, started directly so only it runs): left
// running, whatever its age.
bool check_not_ours(const std::string& dir) {
  const std::string file = dir + "\\other.txt";
  DeleteFileA(file.c_str());
  const HANDLE other = start("ping.exe -n 30 127.0.0.1");
  if (!other) return std::printf("could not start ping.exe\n"), false;
  const unsigned long id = GetProcessId(other);
  const HANDLE checker = start(quoted(own_path()) + " --new " + std::to_string(id) + " " + quoted(file));
  bool ok = checker != nullptr;
  if (checker) WaitForSingleObject(checker, 10000), CloseHandle(checker);
  const int outcome = outcome_in(file);
  const bool still_running = WaitForSingleObject(other, 0) == WAIT_TIMEOUT;
  TerminateProcess(other, 0);
  CloseHandle(other);
  if (outcome != sdlfe::RestartParent::kNotOurs) ok = false, std::printf("other program: outcome %d, want %d\n", outcome, int{sdlfe::RestartParent::kNotOurs});
  if (!still_running) ok = false, std::printf("other program: it was closed\n");
  return ok;
}
}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "--old-stuck" && argc == 3) return old_run(argv[2], true);
  if (mode == "--old-quick" && argc == 3) return old_run(argv[2], false);
  if (mode == "--new" && argc == 4) return new_run(std::strtoul(argv[2], nullptr, 10), argv[3]);
  if (mode == "--new-later" && argc == 4) return new_run_later(argv[2], argv[3]);
  if (mode == "--linger") {
    Sleep(30000);  // the check closes it long before
    return 0;
  }
  const std::string dir = std::string(MW3_TEST_TMP) + "\\restart_parent";
  CreateDirectoryA(MW3_TEST_TMP, nullptr);
  CreateDirectoryA(dir.c_str(), nullptr);
  bool ok = check_old(dir, true, sdlfe::RestartParent::kClosed, sdlfe::RestartParent::kClosed,
                      static_cast<DWORD>(sdlfe::kStartedAgainExit));
  // The quick old run stays about 150 ms after starting the new run (which waits 300 ms),
  // so the new run usually sees it end within the wait; it can still be gone before the new
  // one looks, so either outcome is right. Its exit code is its own.
  if (!check_old(dir, false, sdlfe::RestartParent::kEnded, sdlfe::RestartParent::kGone, 0)) ok = false;
  // A malformed MW3_RESTARTED_FROM (pid 0, or this process's own id) is answered without
  // opening anything.
  const sdlfe::RestartParent zero = sdlfe::restart_wait_parent(0, 0);
  if (zero.outcome != sdlfe::RestartParent::kGone) {
    std::printf("pid 0: outcome %d, want %d\n", int{zero.outcome}, int{sdlfe::RestartParent::kGone});
    ok = false;
  }
  const sdlfe::RestartParent self = sdlfe::restart_wait_parent(GetCurrentProcessId(), 0);
  if (self.outcome != sdlfe::RestartParent::kNotOurs) {
    std::printf("own pid: outcome %d, want %d\n", int{self.outcome}, int{sdlfe::RestartParent::kNotOurs});
    ok = false;
  }
  if (!check_not_ours(dir)) ok = false;
  if (!check_later(dir)) ok = false;
  std::puts(ok ? "restart parent checks passed" : "restart parent checks failed");
  return ok ? 0 : 1;
}
#else
int main() {
  std::puts("restart parent checks: Windows only (elsewhere the restart is an exec)");
  return 0;
}
#endif
