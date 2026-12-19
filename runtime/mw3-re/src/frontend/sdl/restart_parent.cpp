#include "frontend/sdl/restart_parent.h"

#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "frontend/sdl/log_start.h"
#endif

namespace sdlfe {

std::string RestartParent::words() const {
  switch (outcome) {
    case kGone: return "already gone";
    case kEnded: return "waited for its end";
    case kClosed: return "still running after the wait: closed";
    case kNotOurs: return "the id is now another program's: left alone";
    case kCouldNotClose:
      if (error == 0) return "still running after the wait: closed, but still there";
      return "still running after the wait: could not be closed (error " + std::to_string(error) + ")";
    case kCouldNotOpen: return "could not be opened (error " + std::to_string(error) + "): not waited for";
  }
  return "?";
}

#if defined(_WIN32)
namespace {
// A process's file, whatever its length ("" when it cannot be told).
std::wstring image_of(HANDLE process) {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    DWORD n = static_cast<DWORD>(buf.size());
    if (QueryFullProcessImageNameW(process, 0, buf.data(), &n)) return buf.substr(0, n);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32768) return {};
    buf.assign(buf.size() * 2, L'\0');
  }
}

ULONGLONG created(HANDLE process) {
  FILETIME made{}, ended{}, kernel{}, user{};
  if (!GetProcessTimes(process, &made, &ended, &kernel, &user)) return 0;
  return (static_cast<ULONGLONG>(made.dwHighDateTime) << 32) | made.dwLowDateTime;
}
}  // namespace

RestartParent restart_wait_parent(unsigned long pid, unsigned long wait_ms) {
  RestartParent r;
  // A malformed MW3_RESTARTED_FROM must never make this process wait on or close
  // itself: those ids are answered without opening anything.
  if (pid == 0) return r;  // kGone: no such process
  if (pid == GetCurrentProcessId()) {
    r.outcome = RestartParent::kNotOurs;
    return r;
  }
  const HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (!p) {
    // An id no process has answers ERROR_INVALID_PARAMETER: it had ended. Anything else (access denied) is a
    // process still there that this one can't touch, and the log says so instead of "already gone".
    const DWORD why = GetLastError();
    if (why != ERROR_INVALID_PARAMETER) {
      r.outcome = RestartParent::kCouldNotOpen;
      r.error = why;
    }
    return r;
  }
  // The id may have been given to another process since: only this program's file, started before this
  // process, is the one that started it.
  const std::wstring theirs = image_of(p), ours = image_of(GetCurrentProcess());
  const ULONGLONG theirs_made = created(p), ours_made = created(GetCurrentProcess());
  const bool same_file = !theirs.empty() && CompareStringOrdinal(theirs.c_str(), static_cast<int>(theirs.size()), ours.c_str(),
                                                                 static_cast<int>(ours.size()), TRUE) == CSTR_EQUAL;
  if (!same_file || theirs_made == 0 || ours_made == 0 || theirs_made > ours_made) {
    // A process that has ended still answers for its image; one that ended is gone either way.
    r.outcome = WaitForSingleObject(p, 0) == WAIT_OBJECT_0 ? RestartParent::kGone : RestartParent::kNotOurs;
    CloseHandle(p);
    return r;
  }
  const ULONGLONG t0 = GetTickCount64();
  const DWORD waited = WaitForSingleObject(p, static_cast<DWORD>(wait_ms));
  if (waited == WAIT_OBJECT_0) {
    r.outcome = RestartParent::kEnded;
  } else if (!TerminateProcess(p, static_cast<UINT>(kStartedAgainExit))) {
    const DWORD why = GetLastError();
    // It may have been ending already when the close failed: wait briefly for that
    // end before calling it a failure. (A close can also fail because it ended between
    // the wait and the close.)
    if (WaitForSingleObject(p, 500) == WAIT_OBJECT_0) {
      r.outcome = RestartParent::kEnded;
    } else {
      r.outcome = RestartParent::kCouldNotClose;
      r.error = why;
    }
  } else {
    // TerminateProcess returns before the process is gone: its window and handles go with it.
    const bool gone = WaitForSingleObject(p, 2000) == WAIT_OBJECT_0;
    r.outcome = gone ? RestartParent::kClosed : RestartParent::kCouldNotClose;
  }
  r.waited_ms = static_cast<unsigned long>(GetTickCount64() - t0);
  CloseHandle(p);
  return r;
}
#else
RestartParent restart_wait_parent(unsigned long, unsigned long) { return {}; }
#endif

}  // namespace sdlfe
