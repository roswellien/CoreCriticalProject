#pragma once

#include <cfenv>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define CC_RECORDING_HELPER_SSE 1
#endif

namespace cc_mw3_re {

// Runs one job at a time beside the thread that owns the renderer, for work that thread would
// otherwise do one after the other. Unlike RenderWorker it has no queue, and a failed job does
// not close it: finish() hands the failure to the owner, which decides what to do.
//
// start(), wait() and finish() belong to the owning thread. A job may use the owner's local
// variables, so the owner must wait for it before they go away, also when it leaves by an
// exception; Joined does that. A failure nobody asked for by then is dropped, because the owner
// is already leaving with its own and a later finish() must not report this one.
class RecordingHelper {
public:
  class Joined {
  public:
    explicit Joined(RecordingHelper &helper) : helper_(helper) {}
    ~Joined() {
      helper_.wait();
      helper_.failure_ = nullptr;
    }
    Joined(const Joined &) = delete;
    Joined &operator=(const Joined &) = delete;

  private:
    RecordingHelper &helper_;
  };

  RecordingHelper() = default;
  ~RecordingHelper() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closing_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable())
      thread_.join();
  }
  RecordingHelper(const RecordingHelper &) = delete;
  RecordingHelper &operator=(const RecordingHelper &) = delete;

  // The thread is made by the first job, so a renderer that needs no helper has none.
  void start(std::function<void()> job) {
    std::fenv_t environment{};
    if (std::fegetenv(&environment) != 0)
      throw std::runtime_error("Recording helper: cannot read the caller's floating-point state");
    if (!thread_.joinable())
      thread_ = std::thread([this] { run(); });
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (busy_)
        throw std::logic_error("Recording helper: the previous job has not been waited for");
      job_ = std::move(job);
      environment_ = environment;
#ifdef CC_RECORDING_HELPER_SSE
      mxcsr_ = _mm_getcsr();
#endif
      failure_ = nullptr;
      busy_ = true;
    }
    changed_.notify_all();
  }

  // Waits until no job runs. Its failure, if any, stays for finish().
  void wait() noexcept {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this] { return !busy_; });
  }

  // Waits for the job and throws what it threw.
  void finish() {
    wait();
    if (const auto failure = std::exchange(failure_, nullptr))
      std::rethrow_exception(failure);
  }

private:
  void run() noexcept {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [this] { return closing_ || busy_; });
      if (!busy_)
        return;
      std::function<void()> job = std::move(job_);
      lock.unlock();
      std::exception_ptr failure;
      try {
        // Both threads must round alike, or the job's numbers could differ from the owner's.
        if (std::fesetenv(&environment_) != 0)
          throw std::runtime_error("Recording helper: cannot set the floating-point state");
#ifdef CC_RECORDING_HELPER_SSE
        _mm_setcsr(mxcsr_);
#endif
        job();
      } catch (...) {
        failure = std::current_exception();
      }
      job = {}; // It may refer to the owner's variables, which can go away once busy_ is false.
      lock.lock();
      failure_ = failure;
      busy_ = false;
      changed_.notify_all();
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::function<void()> job_;
  std::fenv_t environment_{};
#ifdef CC_RECORDING_HELPER_SSE
  unsigned mxcsr_{};
#endif
  std::exception_ptr failure_;
  bool busy_{}, closing_{};
  std::thread thread_;
};

} // namespace cc_mw3_re
#undef CC_RECORDING_HELPER_SSE
