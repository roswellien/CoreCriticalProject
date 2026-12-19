#pragma once

#include <algorithm>
#include <cfenv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include "platform/frame_trace.h"
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define CC_RENDER_WORKER_SSE 1
#endif

namespace cc_mw3_re {
namespace frame_trace {

inline constexpr std::uint32_t kWorkerWaitCapacity = 1u;
inline constexpr std::uint32_t kWorkerWaitSyncCall = 2u;
inline constexpr std::uint32_t kWorkerWaitDrain = 3u;
inline constexpr std::uint32_t kWorkerWaitNumbered = 4u;
inline constexpr std::uint32_t kWorkerWaitTimed = 5u;

inline constexpr std::uint32_t kModelAggregateSelection = 1u;
inline constexpr std::uint32_t kModelAggregateRetarget = 2u;

inline constexpr std::uint32_t kDrawPrepFlushWorld = 1u;
inline constexpr std::uint32_t kDrawPrepFlushHud = 2u;
inline constexpr std::uint32_t kDrawPrepFlushLocalStage = 3u;
inline constexpr std::uint32_t kDrawPrepLocalPacketSubmit = 4u;
inline constexpr std::uint32_t kDrawPrepSceneBegin = 5u;
inline constexpr std::uint32_t kDrawPrepSceneEnd = 6u;

inline constexpr std::uint32_t kScopePresent = 1u;
inline constexpr std::uint32_t kScopeInlineRender = 2u;
inline constexpr std::uint32_t kScopeInlinePresent = 3u;
inline constexpr std::uint32_t kScopePreload = 4u;
inline constexpr std::uint32_t kScopeReadback = 5u;
inline constexpr std::uint32_t kScopeReadbackPng = 6u;
inline constexpr std::uint32_t kScopeTerminalTeardown = 7u;

inline constexpr std::uint32_t kPresentLaunchPath = 1u;
inline constexpr std::uint32_t kPresentMenuPath = 2u;
inline constexpr std::uint32_t kPresentCoreBit = 1u << 4;
inline constexpr std::uint32_t kPresentFrameTimeBit = 1u << 5;

enum class TraceAdmissionAction : std::uint8_t {
    Disabled = 0,
    Enable = 1,
    WarnAndDisable = 2,
    RejectBenchmark = 3,
};

struct TraceAdmissionInput {
    const char *env_value = nullptr;
    bool benchmark_run = false;
    bool windows_platform =
#ifdef _WIN32
        true;
#else
        false;
#endif
    bool diagnostic_vulkan_wsi = false;
    bool write_dir_explicit = false;
    const char *write_dir = nullptr;
    bool local_drive_verified = true;
};

struct TraceAdmissionDecision {
    TraceAdmissionAction action = TraceAdmissionAction::Disabled;
    const char *reason = nullptr;
};

inline bool apply_explicit_write_dir(std::string &write_dir, bool &write_dir_explicit,
                                     const char *arg_value) {
    write_dir = (arg_value != nullptr) ? arg_value : "";
    write_dir_explicit = !write_dir.empty();
    return write_dir_explicit;
}

inline bool is_local_windows_drive_path(const char *path) noexcept {
    if (path == nullptr || path[0] == '\0') return false;
    if ((path[0] == '\\' && path[1] == '\\') || (path[0] == '/' && path[1] == '/')) return false;
    const char drive = path[0];
    const bool ascii_alpha = (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
    return ascii_alpha && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

inline TraceAdmissionDecision evaluate_trace_admission(const TraceAdmissionInput &in) noexcept {
    if (in.env_value == nullptr || in.env_value[0] == '\0' || std::strcmp(in.env_value, "0") == 0) {
        return {TraceAdmissionAction::Disabled, nullptr};
    }
    if (in.benchmark_run) {
        return {TraceAdmissionAction::RejectBenchmark,
                "MW3_CC_FRAME_TRACE is incompatible with benchmark runs"};
    }
    if (std::strcmp(in.env_value, "1") != 0) {
        return {TraceAdmissionAction::WarnAndDisable,
                "MW3_CC_FRAME_TRACE must be 0 or 1; running without frame trace"};
    }
    if (!in.windows_platform) {
        return {TraceAdmissionAction::WarnAndDisable,
                "MW3_CC_FRAME_TRACE is only supported on Windows; running without frame trace"};
    }
    if (!in.diagnostic_vulkan_wsi) {
        return {TraceAdmissionAction::WarnAndDisable,
                "MW3_CC_FRAME_TRACE requires --cc-vulkan-wsi; running without frame trace"};
    }
    if (!in.write_dir_explicit || in.write_dir == nullptr || in.write_dir[0] == '\0') {
        return {TraceAdmissionAction::WarnAndDisable,
                "MW3_CC_FRAME_TRACE requires an explicit local --write-dir; running without frame trace"};
    }
    if (!is_local_windows_drive_path(in.write_dir) || !in.local_drive_verified) {
        return {TraceAdmissionAction::WarnAndDisable,
                "MW3_CC_FRAME_TRACE requires a local absolute drive --write-dir (remote/mapped paths rejected); running without frame trace"};
    }
    return {TraceAdmissionAction::Enable, nullptr};
}

struct PreparedModelTraceAggregators {
    FrameModelAggregator selection;
    FrameModelAggregator retarget;

    void flush(Recorder *rec = active_recorder()) noexcept {
        selection.flush(rec, kModelAggregateSelection);
        retarget.flush(rec, kModelAggregateRetarget);
    }
    void reset() noexcept {
        selection.reset();
        retarget.reset();
    }
};

inline PreparedModelTraceAggregators &prepared_model_aggregators() noexcept {
    thread_local PreparedModelTraceAggregators agg{};
    return agg;
}

class ScopedModelAggregateSample {
  public:
    explicit ScopedModelAggregateSample(FrameModelAggregator &agg,
                                        Recorder *rec = active_recorder()) noexcept
        : agg_(&agg), rec_(rec) {
        if (rec_ != nullptr && rec_->is_accepting()) {
            begin_tick_ = rec_->sample_host_tick(flags_);
        } else {
            rec_ = nullptr;
        }
    }
    ~ScopedModelAggregateSample() noexcept {
        if (rec_ != nullptr) {
            const std::uint64_t end_tick = rec_->sample_host_tick(flags_);
            agg_->add_sample(begin_tick_, end_tick, flags_);
        }
    }
    ScopedModelAggregateSample(const ScopedModelAggregateSample &) = delete;
    ScopedModelAggregateSample &operator=(const ScopedModelAggregateSample &) = delete;

  private:
    FrameModelAggregator *agg_;
    Recorder *rec_;
    std::uint64_t begin_tick_ = 0u;
    std::uint32_t flags_ = 0u;
};

inline bool record_clock_calibration(Recorder *rec, std::uint64_t sdl_counter,
                                     std::uint64_t sdl_frequency) noexcept {
    if (rec == nullptr || !rec->is_accepting()) return false;
    const std::size_t slot = rec->reserve_slot();
    if (slot == kInvalidSlot) return false;
    const ThreadContext &ctx = current_thread_context();
    std::uint32_t flags = 0u;
    const std::uint64_t host_tick = rec->sample_host_tick(flags);
    EventStatus status = (flags & to_mask(SampleFlags::Uncertain)) != 0u
                             ? EventStatus::Uncertain
                             : EventStatus::Ok;
    TraceRecord record{};
    record.event_id = static_cast<std::uint64_t>(slot) + 1u;
    record.parent_id = ctx.current_event_id;
    record.frame_id = ctx.frame_id;
    record.job_id = ctx.job_id;
    record.submission_id = ctx.submission_id;
    record.begin_tick = host_tick;
    record.end_tick = sdl_counter;
    record.thread_index = ctx.thread_index;
    record.flags = flags;
    record.aux0 = static_cast<std::uint32_t>(sdl_frequency & 0xFFFFFFFFu);
    record.aux1 = static_cast<std::uint32_t>(sdl_frequency >> 32u);
    record.kind = static_cast<std::uint16_t>(EventKind::ClockCalibration);
    record.thread_role = ctx.thread_role;
    record.status = static_cast<std::uint16_t>(status);
    record.unit = static_cast<std::uint16_t>(TickUnit::HostTicks);
    rec->commit_slot(slot, record);
    return true;
}

} // namespace frame_trace
// A single ordered submission owner. Callers transfer owned packets to post();
// call()/drain() are explicit barriers. Failure permanently closes the queue.
class RenderWorker {
  public:
    struct Statistics {
        std::size_t submitted{}, completed{}, peak_jobs{}, peak_bytes{}, waits{};
    };
    explicit RenderWorker(std::size_t maximum_jobs = 8,
                          std::size_t maximum_bytes = 128 * 1024 * 1024,
                          std::function<void()> wait_pump = {})
        : maximum_jobs_(maximum_jobs), maximum_bytes_(maximum_bytes),
          wait_pump_(std::move(wait_pump)) {
        if (!maximum_jobs_ || !maximum_bytes_)
            throw std::invalid_argument("Render worker limits must be positive");
        thread_ = std::thread([this] { run(); });
    }
    ~RenderWorker() { stop(); }
    RenderWorker(const RenderWorker &) = delete;
    RenderWorker &operator=(const RenderWorker &) = delete;

    // Returns the job's 1-based submission number, taken under the same lock that queues it.
    std::size_t post(std::function<void()> function, std::size_t bytes = 0) {
        if (std::this_thread::get_id() == thread_.get_id())
            throw std::logic_error("Render worker cannot enqueue onto itself");
        Job job{std::move(function), bytes, {}};
        if (auto *rec = frame_trace::active_recorder(); rec != nullptr && rec->is_accepting()) {
            const auto &ctx = frame_trace::current_thread_context();
            job.origin.frame_id = ctx.frame_id;
            job.origin.submission_id = ctx.submission_id;
            job.origin.enqueue_event_id = ctx.current_event_id;
            job.origin.origin_thread_index = ctx.thread_index;
        }
#ifdef CC_RENDER_WORKER_SSE
        job.mxcsr = _mm_getcsr();
#endif
        if (std::fegetenv(&job.environment) != 0)
            throw std::runtime_error("Cannot snapshot render packet FP state");
        std::unique_lock<std::mutex> lock(mutex_);
        const auto room = [&] {
            // One oversized packet is allowed only with no outstanding work.
            return outstanding_ == 0 || (outstanding_ < maximum_jobs_ && bytes <= maximum_bytes_ &&
                                         outstanding_bytes_ <= maximum_bytes_ - bytes);
        };
        const bool will_wait = !room() && !closed_ && !failure_;
        if (will_wait)
            ++statistics_.waits;
        {
            frame_trace::ScopedEvent wait_ev(
                frame_trace::EventKind::WorkerWait, false,
                will_wait ? frame_trace::active_recorder() : nullptr,
                frame_trace::kWorkerWaitCapacity,
                static_cast<std::uint32_t>((std::min)(outstanding_, std::size_t{0xFFFFFFFFu})));
            wait(lock, [&] { return closed_ || failure_ || room(); });
            if (failure_) wait_ev.set_status(frame_trace::EventStatus::Failed);
            else if (closed_) wait_ev.set_status(frame_trace::EventStatus::Cancelled);
        }
        check_failure();
        if (closed_)
            throw std::runtime_error("Render worker is closed");
        const std::size_t job_number = statistics_.submitted + 1;
        job.origin.job_number = static_cast<std::uint64_t>(job_number);
        record_enqueue(job.origin, bytes, outstanding_ + 1);
        jobs_.push_back(std::move(job));
        ++outstanding_;
        outstanding_bytes_ += bytes;
        ++statistics_.submitted;
        statistics_.peak_jobs = std::max(statistics_.peak_jobs, outstanding_);
        statistics_.peak_bytes = std::max(statistics_.peak_bytes, outstanding_bytes_);
        changed_.notify_all();
        return statistics_.submitted;
    }

    template <class Function> auto call(Function function) -> decltype(function()) {
        frame_trace::ScopedEvent call_ev(frame_trace::EventKind::WorkerWait, false,
                                         frame_trace::active_recorder(),
                                         frame_trace::kWorkerWaitSyncCall, 0u);
        try {
            using Result = decltype(function());
            auto completion = std::make_shared<std::promise<Result>>();
            auto future = completion->get_future();
            auto owned = std::make_shared<Function>(std::move(function));
            post([completion, owned] {
                try {
                    if constexpr (std::is_void<Result>::value) {
                        (*owned)();
                        completion->set_value();
                    } else {
                        completion->set_value((*owned)());
                    }
                } catch (...) {
                    completion->set_exception(std::current_exception());
                    throw;
                }
            });
            // A failed earlier job can cancel this callback. Waiting on the promise
            // alone would deadlock while this caller still owns its promise.
            drain();
            return future.get();
        } catch (...) {
            call_ev.set_status(frame_trace::EventStatus::Failed);
            throw;
        }
    }
    // Jobs run in submission order, so a job is finished once the completed count reaches its
    // 1-based submission number. post_numbered() returns that number; wait_for_job() blocks until
    // the job has run (or the worker has failed, which rethrows like drain()).
    std::size_t post_numbered(std::function<void()> function, std::size_t bytes = 0) {
        return post(std::move(function), bytes);
    }
    void wait_for_job(std::size_t job_number) {
        if (std::this_thread::get_id() == thread_.get_id())
            throw std::logic_error("Render worker cannot wait on itself");
        frame_trace::ScopedEvent wait_ev(
            frame_trace::EventKind::WorkerWait, false, frame_trace::active_recorder(),
            frame_trace::kWorkerWaitNumbered,
            static_cast<std::uint32_t>((std::min)(job_number, std::size_t{0xFFFFFFFFu})));
        std::unique_lock<std::mutex> lock(mutex_);
        wait(lock, [&] { return failure_ || statistics_.completed >= job_number; });
        if (failure_) wait_ev.set_status(frame_trace::EventStatus::Failed);
        check_failure();
    }
    bool wait_for_job_until(std::size_t job_number,
                            std::chrono::steady_clock::time_point deadline) {
        if (std::this_thread::get_id() == thread_.get_id())
            throw std::logic_error("Render worker cannot wait on itself");
        frame_trace::ScopedEvent wait_ev(
            frame_trace::EventKind::WorkerWait, false, frame_trace::active_recorder(),
            frame_trace::kWorkerWaitTimed,
            static_cast<std::uint32_t>((std::min)(job_number, std::size_t{0xFFFFFFFFu})));
        std::unique_lock<std::mutex> lock(mutex_);
        while (!failure_ && statistics_.completed < job_number) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                wait_ev.set_status(frame_trace::EventStatus::TimedOut);
                return false;
            }
            const auto wake =
                wait_pump_ ? std::min(deadline, now + std::chrono::milliseconds(1)) : deadline;
            changed_.wait_until(lock, wake);
            if (wait_pump_) {
                lock.unlock();
                wait_pump_();
                lock.lock();
            }
        }
        if (failure_) wait_ev.set_status(frame_trace::EventStatus::Failed);
        check_failure();
        return true;
    }
    void drain() {
        if (std::this_thread::get_id() == thread_.get_id())
            throw std::logic_error("Render worker cannot wait on itself");
        std::unique_lock<std::mutex> lock(mutex_);
        frame_trace::ScopedEvent wait_ev(
            frame_trace::EventKind::WorkerWait, false, frame_trace::active_recorder(),
            frame_trace::kWorkerWaitDrain,
            static_cast<std::uint32_t>((std::min)(outstanding_, std::size_t{0xFFFFFFFFu})));
        wait(lock, [&] { return failure_ || outstanding_ == 0; });
        if (failure_) wait_ev.set_status(frame_trace::EventStatus::Failed);
        check_failure();
    }
    void require_running() const {
      std::lock_guard<std::mutex> lock(mutex_);
      check_failure();
      if (closed_) {
        throw std::runtime_error("Render worker is closed");
      }
    }

    Statistics statistics() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return statistics_;
    }
    std::thread::id thread_id() const { return thread_.get_id(); }
    void stop() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
            changed_.notify_all();
        }
        if (thread_.joinable())
            thread_.join();
    }

  private:
    template <class Predicate> void wait(std::unique_lock<std::mutex> &lock, Predicate ready) {
        if (!wait_pump_) {
            changed_.wait(lock, ready);
            return;
        }
        while (!ready()) {
            changed_.wait_for(lock, std::chrono::milliseconds(1));
            lock.unlock();
            wait_pump_();
            lock.lock();
        }
    }
    struct JobOrigin {
        std::uint64_t frame_id = 0u;
        std::uint64_t submission_id = 0u;
        std::uint64_t enqueue_event_id = 0u;
        std::uint64_t enqueue_tick = 0u;
        std::uint64_t job_number = 0u;
        std::uint32_t origin_thread_index = 0u;
        std::uint32_t enqueue_flags = 0u;
    };
    struct Job {
        std::function<void()> function;
        std::size_t bytes;
        std::fenv_t environment;
#ifdef CC_RENDER_WORKER_SSE
        unsigned mxcsr{};
#endif
        JobOrigin origin{};
    };
    static void record_enqueue(JobOrigin &origin, std::size_t bytes,
                               std::size_t new_outstanding) noexcept {
        auto *rec = frame_trace::active_recorder();
        if (rec == nullptr || !rec->is_accepting()) return;
        const std::size_t slot = rec->reserve_slot();
        if (slot == frame_trace::kInvalidSlot) return;
        const auto &ctx = frame_trace::current_thread_context();
        std::uint32_t flags = 0u;
        const std::uint64_t tick = rec->sample_host_tick(flags);
        origin.enqueue_tick = tick;
        origin.enqueue_flags = flags;
        const auto status = (flags & frame_trace::to_mask(frame_trace::SampleFlags::Uncertain)) != 0u
                                ? frame_trace::EventStatus::Uncertain
                                : frame_trace::EventStatus::Ok;
        frame_trace::TraceRecord tr{};
        tr.event_id = static_cast<std::uint64_t>(slot) + 1u;
        tr.parent_id = origin.enqueue_event_id;
        tr.frame_id = origin.frame_id;
        tr.job_id = origin.job_number;
        tr.submission_id = origin.submission_id;
        tr.begin_tick = tick;
        tr.end_tick = tick;
        tr.thread_index = ctx.thread_index;
        tr.flags = flags;
        tr.aux0 = static_cast<std::uint32_t>((std::min)(bytes, std::size_t{0xFFFFFFFFu}));
        tr.aux1 = static_cast<std::uint32_t>((std::min)(new_outstanding, std::size_t{0xFFFFFFFFu}));
        tr.kind = static_cast<std::uint16_t>(frame_trace::EventKind::WorkerEnqueue);
        tr.thread_role = ctx.thread_role;
        tr.status = static_cast<std::uint16_t>(status);
        tr.unit = static_cast<std::uint16_t>(frame_trace::TickUnit::HostTicks);
        rec->commit_slot(slot, tr);
        origin.enqueue_event_id = tr.event_id;
    }
    static void record_dequeue(const JobOrigin &origin, std::size_t remaining_depth) noexcept {
        auto *rec = frame_trace::active_recorder();
        if (rec == nullptr || !rec->is_accepting()) return;
        const std::size_t slot = rec->reserve_slot();
        if (slot == frame_trace::kInvalidSlot) return;
        const auto &ctx = frame_trace::current_thread_context();
        std::uint32_t flags = origin.enqueue_flags;
        const std::uint64_t dequeue_tick = rec->sample_host_tick(flags);
        const std::uint64_t begin_tick = origin.enqueue_tick != 0u ? origin.enqueue_tick : dequeue_tick;
        if ((flags & (frame_trace::to_mask(frame_trace::SampleFlags::UnsupportedClock) |
                      frame_trace::to_mask(frame_trace::SampleFlags::ClockReadFailed))) == 0u &&
            dequeue_tick < begin_tick) {
            flags |= frame_trace::to_mask(frame_trace::SampleFlags::WrappedOrNonMonotonic) |
                     frame_trace::to_mask(frame_trace::SampleFlags::Uncertain);
        }
        const auto status = (flags & frame_trace::to_mask(frame_trace::SampleFlags::Uncertain)) != 0u
                                ? frame_trace::EventStatus::Uncertain
                                : frame_trace::EventStatus::Ok;
        frame_trace::TraceRecord tr{};
        tr.event_id = static_cast<std::uint64_t>(slot) + 1u;
        tr.parent_id = origin.enqueue_event_id;
        tr.frame_id = origin.frame_id;
        tr.job_id = origin.job_number;
        tr.submission_id = origin.submission_id;
        tr.begin_tick = begin_tick;
        tr.end_tick = dequeue_tick;
        tr.thread_index = ctx.thread_index;
        tr.flags = flags;
        tr.aux0 = static_cast<std::uint32_t>((std::min)(remaining_depth, std::size_t{0xFFFFFFFFu}));
        tr.aux1 = origin.origin_thread_index;
        tr.kind = static_cast<std::uint16_t>(frame_trace::EventKind::WorkerDequeue);
        tr.thread_role = static_cast<std::uint16_t>(frame_trace::ThreadRole::RenderWorker);
        tr.status = static_cast<std::uint16_t>(status);
        tr.unit = static_cast<std::uint16_t>(frame_trace::TickUnit::HostTicks);
        rec->commit_slot(slot, tr);
    }
    static void record_cancelled(const JobOrigin &origin) noexcept {
        auto *rec = frame_trace::active_recorder();
        if (rec == nullptr || !rec->is_accepting()) return;
        const std::size_t slot = rec->reserve_slot();
        if (slot == frame_trace::kInvalidSlot) return;
        const auto &ctx = frame_trace::current_thread_context();
        std::uint32_t flags = origin.enqueue_flags;
        const std::uint64_t tick = rec->sample_host_tick(flags);
        frame_trace::TraceRecord tr{};
        tr.event_id = static_cast<std::uint64_t>(slot) + 1u;
        tr.parent_id = origin.enqueue_event_id;
        tr.frame_id = origin.frame_id;
        tr.job_id = origin.job_number;
        tr.submission_id = origin.submission_id;
        tr.begin_tick = origin.enqueue_tick != 0u ? origin.enqueue_tick : tick;
        tr.end_tick = tick;
        tr.thread_index = ctx.thread_index;
        tr.flags = flags;
        tr.aux1 = origin.origin_thread_index;
        tr.kind = static_cast<std::uint16_t>(frame_trace::EventKind::WorkerExecute);
        tr.thread_role = static_cast<std::uint16_t>(frame_trace::ThreadRole::RenderWorker);
        tr.status = static_cast<std::uint16_t>(frame_trace::EventStatus::Cancelled);
        tr.unit = static_cast<std::uint16_t>(frame_trace::TickUnit::HostTicks);
        rec->commit_slot(slot, tr);
    }
    void check_failure() const {
        if (failure_)
            std::rethrow_exception(failure_);
    }
    void run() noexcept {
        frame_trace::ScopedThreadRole worker_role(frame_trace::ThreadRole::RenderWorker);
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (jobs_.empty() && !closed_) {
                    frame_trace::ScopedEvent idle_ev(frame_trace::EventKind::WorkerIdle, false);
                    changed_.wait(lock, [&] { return closed_ || !jobs_.empty(); });
                } else {
                    changed_.wait(lock, [&] { return closed_ || !jobs_.empty(); });
                }
                if (jobs_.empty())
                    return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
                record_dequeue(job.origin, jobs_.size());
            }
            std::exception_ptr error;
            {
                frame_trace::ScopedContext job_ctx(job.origin.frame_id, job.origin.job_number,
                                                   job.origin.submission_id,
                                                   frame_trace::ThreadRole::RenderWorker);
                auto &tctx = frame_trace::current_thread_context();
                const std::uint64_t saved_parent = tctx.current_event_id;
                tctx.current_event_id = job.origin.enqueue_event_id;
                frame_trace::ScopedEvent exec_ev(
                    frame_trace::EventKind::WorkerExecute, true, frame_trace::active_recorder(),
                    static_cast<std::uint32_t>((std::min)(job.bytes, std::size_t{0xFFFFFFFFu})),
                    job.origin.origin_thread_index);
                std::fenv_t saved{};
                const bool saved_ok = std::fegetenv(&saved) == 0;
#ifdef CC_RENDER_WORKER_SSE
                const auto saved_mxcsr = _mm_getcsr();
#endif
                try {
                    if (!saved_ok || std::fesetenv(&job.environment) != 0)
                        throw std::runtime_error("Cannot establish render worker FP state");
#ifdef CC_RENDER_WORKER_SSE
                    _mm_setcsr(job.mxcsr);
#endif
                    job.function();
                } catch (...) {
                    error = std::current_exception();
                }
                if (saved_ok && std::fesetenv(&saved) != 0 && !error)
                    error =
                        std::make_exception_ptr(std::runtime_error("Cannot restore worker FP state"));
#ifdef CC_RENDER_WORKER_SSE
                _mm_setcsr(saved_mxcsr);
#endif
                job.function = {};
                if (error) exec_ev.set_status(frame_trace::EventStatus::Failed);
                exec_ev.finish();
                tctx.current_event_id = saved_parent;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (error) {
                    for (const auto &cancelled : jobs_)
                        record_cancelled(cancelled.origin);
                    failure_ = error;
                    closed_ = true;
                    jobs_.clear();
                    outstanding_ = outstanding_bytes_ = 0;
                } else {
                    --outstanding_;
                    outstanding_bytes_ -= job.bytes;
                    ++statistics_.completed;
                }
                changed_.notify_all();
            }
            if (error)
                return;
        }
    }
    const std::size_t maximum_jobs_, maximum_bytes_;
    const std::function<void()> wait_pump_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Job> jobs_;
    std::size_t outstanding_{}, outstanding_bytes_{};
    bool closed_{};
    std::exception_ptr failure_;
    Statistics statistics_;
    std::thread thread_;
};
} // namespace cc_mw3_re
#undef CC_RENDER_WORKER_SSE
