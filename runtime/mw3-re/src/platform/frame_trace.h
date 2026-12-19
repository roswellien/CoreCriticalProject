#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>

namespace cc_mw3_re::frame_trace {

// Fixed storage and serialization limits (64 MiB cap across RAM and output).
inline constexpr std::size_t kMaxTraceBytes = 64u * 1024u * 1024u;
inline constexpr std::size_t kFileHeaderBytes = 128u;
inline constexpr std::size_t kFileFooterBytes = 64u;
inline constexpr std::size_t kWriterScratchBytes = 64u * 1024u;
inline constexpr std::size_t kMetadataReserveBytes = 4096u;
inline constexpr std::size_t kInvalidSlot = ~std::size_t{0};

enum class ThreadRole : std::uint16_t {
    Unknown = 0,
    Main = 1,
    RenderWorker = 2,
    VulkanHelper = 3,
    Aux = 4,
};

enum class EventKind : std::uint16_t {
    Unknown = 0,
    Scope = 1,
    Frame = 2,
    Simulation = 3,
    DrawPrep = 4,
    ModelAggregate = 5,
    WorkerEnqueue = 6,
    WorkerDequeue = 7,
    WorkerExecute = 8,
    WorkerWait = 9,
    WorkerIdle = 10,
    VulkanRecord = 11,
    VulkanSubmit = 12,
    VulkanWait = 13,
    VulkanPresent = 14,
    VulkanAcquire = 15,
    ThreadCpuBoundary = 16,
    ClockCalibration = 17,
    Marker = 18,
};

enum class EventStatus : std::uint16_t {
    Ok = 0,
    Uncertain = 1,
    Failed = 2,
    Cancelled = 3,
    TimedOut = 4,
    Skipped = 5,
    Invalid = 6,
};

enum class TickUnit : std::uint16_t {
    Unknown = 0,
    HostTicks = 1,
    Thread100NsTicks = 2,
    Nanoseconds = 3,
    GpuTicks = 4,
    Count = 5,
};

enum class SampleFlags : std::uint32_t {
    None = 0u,
    Uncertain = 1u << 0,
    CoarseGranularity = 1u << 1,
    ZeroResolution = 1u << 2,
    UnsupportedClock = 1u << 3,
    ClockReadFailed = 1u << 4,
    WrappedOrNonMonotonic = 1u << 5,
    ThreadTimeSampled = 1u << 6,
    GpuTimestampUnavailable = 1u << 7,
    CalibrationMissing = 1u << 8,
    CalibrationDrift = 1u << 9,
    CoverageGap = 1u << 10,
    DeviceLost = 1u << 11,
    QueryPoolExhausted = 1u << 12,
    Suboptimal = 1u << 13,
};

enum class SessionFlags : std::uint32_t {
    None = 0u,
    Invalid = 1u << 0,
    Overflow = 1u << 1,
    AllocationFailed = 1u << 2,
    Finalized = 1u << 3,
    UnjoinedWriters = 1u << 4,
    IncompleteRecords = 1u << 5,
    ClockUnavailable = 1u << 6,
};

enum class CoverageFlags : std::uint32_t {
    None = 0u,
    CpuOnly = 1u << 0,
    WorkerWired = 1u << 1,
    GpuTimestamps = 1u << 2,
    CompleteDiagnosis = 1u << 3,
};

inline constexpr std::uint32_t to_mask(SampleFlags f) noexcept {
    return static_cast<std::uint32_t>(f);
}
inline constexpr std::uint32_t to_mask(SessionFlags f) noexcept {
    return static_cast<std::uint32_t>(f);
}
inline constexpr std::uint32_t to_mask(CoverageFlags f) noexcept {
    return static_cast<std::uint32_t>(f);
}

struct ThreadTimeSample {
    std::uint64_t kernel_ticks = 0;
    std::uint64_t user_ticks = 0;
    std::uint32_t flags = 0;
    std::uint32_t reserved = 0;
};

using HostNowFn = bool (*)(void *context, std::uint64_t *out_ticks) noexcept;
using ThreadTimeFn = bool (*)(void *context, ThreadTimeSample *out_sample) noexcept;

struct ClockSource {
    void *context = nullptr;
    HostNowFn host_now = nullptr;
    ThreadTimeFn thread_time = nullptr;
    std::uint64_t host_frequency_hz = 0;
    std::uint64_t thread_time_frequency_hz = 0;
    std::uint32_t host_flags = 0;
    std::uint32_t thread_time_flags = 0;
};

// Fixed-layout, padding-free record identical under all target macros and C++17/C++20 builds.
struct TraceRecord {
    std::uint64_t event_id;
    std::uint64_t parent_id;
    std::uint64_t frame_id;
    std::uint64_t job_id;
    std::uint64_t submission_id;
    std::uint64_t begin_tick;
    std::uint64_t end_tick;
    std::uint64_t thread_kernel_delta;
    std::uint64_t thread_user_delta;
    std::uint32_t thread_index;
    std::uint32_t flags;
    std::uint32_t aux0;
    std::uint32_t aux1;
    std::uint16_t kind;
    std::uint16_t thread_role;
    std::uint16_t status;
    std::uint16_t unit;
};

static_assert(sizeof(TraceRecord) == 96, "TraceRecord must remain 96 bytes with no padding");
static_assert(alignof(TraceRecord) == 8, "TraceRecord alignment must be 8 bytes");
static_assert(std::is_trivially_copyable<TraceRecord>::value,
              "TraceRecord must be trivially copyable");
static_assert(std::is_standard_layout<TraceRecord>::value,
              "TraceRecord must have standard layout");

inline constexpr std::size_t kRecordBytes = sizeof(TraceRecord);
inline constexpr std::size_t kMaxRecordCapacity =
    (kMaxTraceBytes - kWriterScratchBytes - kMetadataReserveBytes) / kRecordBytes;

static_assert(kFileHeaderBytes + kMaxRecordCapacity * kRecordBytes + kFileFooterBytes <=
                  kMaxTraceBytes,
              "Serialized output capacity must stay within 64 MiB");
static_assert(kMetadataReserveBytes + kMaxRecordCapacity * kRecordBytes + kWriterScratchBytes <=
                  kMaxTraceBytes,
              "In-memory storage plus writer scratch must stay within 64 MiB");

struct ThreadContext {
    std::uint64_t frame_id = 0;
    std::uint64_t job_id = 0;
    std::uint64_t submission_id = 0;
    std::uint64_t current_event_id = 0;
    std::uint32_t thread_index = 0;
    std::uint16_t thread_role = static_cast<std::uint16_t>(ThreadRole::Unknown);
    std::uint16_t reserved = 0;
};

inline std::uint32_t allocate_thread_index() noexcept {
    static std::atomic<std::uint32_t> next_index{1u};
    return next_index.fetch_add(1u, std::memory_order_relaxed);
}

inline ThreadContext &current_thread_context() noexcept {
    thread_local ThreadContext ctx{};
    if (ctx.thread_index == 0u) {
        ctx.thread_index = allocate_thread_index();
    }
    return ctx;
}

class ScopedContext {
  public:
    ScopedContext(std::uint64_t frame_id, std::uint64_t job_id, std::uint64_t submission_id,
                  ThreadRole role) noexcept
        : previous_(current_thread_context()) {
        ThreadContext &ctx = current_thread_context();
        ctx.frame_id = frame_id;
        ctx.job_id = job_id;
        ctx.submission_id = submission_id;
        ctx.thread_role = static_cast<std::uint16_t>(role);
    }

    ~ScopedContext() noexcept {
        ThreadContext &ctx = current_thread_context();
        ctx.frame_id = previous_.frame_id;
        ctx.job_id = previous_.job_id;
        ctx.submission_id = previous_.submission_id;
        ctx.thread_role = previous_.thread_role;
    }

    ScopedContext(const ScopedContext &) = delete;
    ScopedContext &operator=(const ScopedContext &) = delete;

  private:
    ThreadContext previous_;
};

class ScopedThreadRole {
  public:
    explicit ScopedThreadRole(ThreadRole role) noexcept
        : previous_(current_thread_context().thread_role) {
        current_thread_context().thread_role = static_cast<std::uint16_t>(role);
    }

    ~ScopedThreadRole() noexcept { current_thread_context().thread_role = previous_; }

    ScopedThreadRole(const ScopedThreadRole &) = delete;
    ScopedThreadRole &operator=(const ScopedThreadRole &) = delete;

  private:
    std::uint16_t previous_;
};

class Recorder {
  public:
    explicit Recorder(std::size_t requested_capacity = kMaxRecordCapacity,
                      ClockSource clocks = {},
                      std::uint32_t coverage_mask = to_mask(CoverageFlags::CpuOnly)) noexcept
        : clocks_(clocks),
          capacity_((std::min)(requested_capacity, kMaxRecordCapacity)),
          coverage_mask_(coverage_mask) {
        if (!clocks_.host_now || clocks_.host_frequency_hz == 0u) {
            clocks_.host_flags |=
                to_mask(SampleFlags::UnsupportedClock) | to_mask(SampleFlags::Uncertain);
            session_flags_.fetch_or(to_mask(SessionFlags::ClockUnavailable),
                                    std::memory_order_relaxed);
        }
        if (!clocks_.thread_time || clocks_.thread_time_frequency_hz == 0u) {
            clocks_.thread_time_flags |=
                to_mask(SampleFlags::UnsupportedClock) | to_mask(SampleFlags::Uncertain);
        }

        if (capacity_ > 0u) {
            records_ = new (std::nothrow) TraceRecord[capacity_]{};
            if (!records_) {
                capacity_ = 0u;
                session_flags_.fetch_or(
                    to_mask(SessionFlags::AllocationFailed) | to_mask(SessionFlags::Invalid),
                    std::memory_order_relaxed);
                accepting_.store(false, std::memory_order_release);
                return;
            }
        }

        std::uint32_t start_flags = 0u;
        session_begin_tick_ = sample_host_tick(start_flags);
        accepting_.store(true, std::memory_order_release);
    }

    ~Recorder() noexcept {
        delete[] records_;
        records_ = nullptr;
    }

    Recorder(const Recorder &) = delete;
    Recorder &operator=(const Recorder &) = delete;

    bool is_accepting() const noexcept { return accepting_.load(std::memory_order_acquire); }
    bool is_finalized() const noexcept {
        return (session_flags_.load(std::memory_order_acquire) & to_mask(SessionFlags::Finalized)) !=
               0u;
    }
    bool is_invalid() const noexcept {
        return (session_flags_.load(std::memory_order_acquire) & to_mask(SessionFlags::Invalid)) !=
               0u;
    }
    bool has_overflow() const noexcept {
        return (session_flags_.load(std::memory_order_acquire) & to_mask(SessionFlags::Overflow)) !=
               0u;
    }

    std::size_t capacity() const noexcept { return capacity_; }
    std::uint32_t session_flags() const noexcept {
        return session_flags_.load(std::memory_order_acquire);
    }
    std::uint32_t coverage_mask() const noexcept {
        return coverage_mask_.load(std::memory_order_acquire);
    }
    void add_coverage_flags(std::uint32_t mask) noexcept {
        coverage_mask_.fetch_or(mask, std::memory_order_release);
    }
    void add_coverage(CoverageFlags flag) noexcept { add_coverage_flags(to_mask(flag)); }
    const ClockSource &clock_source() const noexcept { return clocks_; }
    std::uint64_t session_begin_tick() const noexcept { return session_begin_tick_; }
    std::uint64_t session_end_tick() const noexcept { return session_end_tick_; }
    std::uint64_t dropped_count() const noexcept {
        return dropped_count_.load(std::memory_order_acquire);
    }

    // Only valid to read after finalize() has published.
    std::size_t published_record_count() const noexcept {
        return published_count_.load(std::memory_order_acquire);
    }
    const TraceRecord *records() const noexcept { return records_; }

    void mark_invalid(SessionFlags reason = SessionFlags::Invalid) noexcept {
        session_flags_.fetch_or(to_mask(SessionFlags::Invalid) | to_mask(reason),
                                std::memory_order_release);
    }

    std::uint64_t sample_host_tick(std::uint32_t &out_flags) const noexcept {
        out_flags |= clocks_.host_flags;
        if (!clocks_.host_now || clocks_.host_frequency_hz == 0u) {
            out_flags |= to_mask(SampleFlags::UnsupportedClock) | to_mask(SampleFlags::Uncertain);
            return 0u;
        }
        std::uint64_t ticks = 0u;
        if (!clocks_.host_now(clocks_.context, &ticks)) {
            out_flags |= to_mask(SampleFlags::ClockReadFailed) | to_mask(SampleFlags::Uncertain);
            return 0u;
        }
        return ticks;
    }

    bool sample_thread_time(ThreadTimeSample &out_sample, std::uint32_t &out_flags) const noexcept {
        out_flags |= clocks_.thread_time_flags;
        if (!clocks_.thread_time || clocks_.thread_time_frequency_hz == 0u) {
            out_flags |= to_mask(SampleFlags::UnsupportedClock) | to_mask(SampleFlags::Uncertain);
            return false;
        }
        ThreadTimeSample sample{};
        if (!clocks_.thread_time(clocks_.context, &sample)) {
            out_flags |= sample.flags | to_mask(SampleFlags::ClockReadFailed) |
                         to_mask(SampleFlags::Uncertain);
            return false;
        }
        out_flags |= sample.flags;
        out_sample = sample;
        return true;
    }

    // Lock-free slot reservation. Returns kInvalidSlot if disabled or overflowed.
    std::size_t reserve_slot() noexcept {
        if (!accepting_.load(std::memory_order_acquire)) {
            return kInvalidSlot;
        }
        active_writers_.fetch_add(1u, std::memory_order_acq_rel);
        if (!accepting_.load(std::memory_order_acquire)) {
            active_writers_.fetch_sub(1u, std::memory_order_release);
            return kInvalidSlot;
        }
        const std::size_t slot = write_cursor_.fetch_add(1u, std::memory_order_relaxed);
        if (slot >= capacity_) {
            dropped_count_.fetch_add(1u, std::memory_order_relaxed);
            session_flags_.fetch_or(to_mask(SessionFlags::Overflow) | to_mask(SessionFlags::Invalid),
                                    std::memory_order_relaxed);
            active_writers_.fetch_sub(1u, std::memory_order_release);
            return kInvalidSlot;
        }
        return slot;
    }

    void commit_slot(std::size_t slot, const TraceRecord &record) noexcept {
        if (slot < capacity_ && records_ != nullptr) {
            records_[slot] = record;
            committed_count_.fetch_add(1u, std::memory_order_release);
        }
        active_writers_.fetch_sub(1u, std::memory_order_release);
    }

    bool record_instant(EventKind kind, EventStatus status = EventStatus::Ok,
                        std::uint32_t aux0 = 0u, std::uint32_t aux1 = 0u,
                        TickUnit unit = TickUnit::HostTicks) noexcept {
        const std::size_t slot = reserve_slot();
        if (slot == kInvalidSlot) {
            return false;
        }
        const ThreadContext &ctx = current_thread_context();
        std::uint32_t flags = 0u;
        const std::uint64_t tick = sample_host_tick(flags);
        EventStatus final_status = status;
        if (final_status == EventStatus::Ok && (flags & to_mask(SampleFlags::Uncertain)) != 0u) {
            final_status = EventStatus::Uncertain;
        }
        TraceRecord rec{};
        rec.event_id = static_cast<std::uint64_t>(slot) + 1u;
        rec.parent_id = ctx.current_event_id;
        rec.frame_id = ctx.frame_id;
        rec.job_id = ctx.job_id;
        rec.submission_id = ctx.submission_id;
        rec.begin_tick = tick;
        rec.end_tick = tick;
        rec.thread_kernel_delta = 0u;
        rec.thread_user_delta = 0u;
        rec.thread_index = ctx.thread_index;
        rec.flags = flags;
        rec.aux0 = aux0;
        rec.aux1 = aux1;
        rec.kind = static_cast<std::uint16_t>(kind);
        rec.thread_role = ctx.thread_role;
        rec.status = static_cast<std::uint16_t>(final_status);
        rec.unit = static_cast<std::uint16_t>(unit);
        commit_slot(slot, rec);
        return true;
    }

    bool record_aggregate(EventKind kind, std::uint64_t total_ticks, std::uint32_t count,
                          std::uint32_t detail_code, std::uint32_t flags = 0u,
                          EventStatus status = EventStatus::Ok,
                          TickUnit unit = TickUnit::HostTicks) noexcept {
        const std::size_t slot = reserve_slot();
        if (slot == kInvalidSlot) {
            return false;
        }
        const ThreadContext &ctx = current_thread_context();
        EventStatus final_status = status;
        if (final_status == EventStatus::Ok && (flags & to_mask(SampleFlags::Uncertain)) != 0u) {
            final_status = EventStatus::Uncertain;
        }
        TraceRecord rec{};
        rec.event_id = static_cast<std::uint64_t>(slot) + 1u;
        rec.parent_id = ctx.current_event_id;
        rec.frame_id = ctx.frame_id;
        rec.job_id = ctx.job_id;
        rec.submission_id = ctx.submission_id;
        rec.begin_tick = 0u;
        rec.end_tick = total_ticks;
        rec.thread_kernel_delta = 0u;
        rec.thread_user_delta = 0u;
        rec.thread_index = ctx.thread_index;
        rec.flags = flags;
        rec.aux0 = count;
        rec.aux1 = detail_code;
        rec.kind = static_cast<std::uint16_t>(kind);
        rec.thread_role = ctx.thread_role;
        rec.status = static_cast<std::uint16_t>(final_status);
        rec.unit = static_cast<std::uint16_t>(unit);
        commit_slot(slot, rec);
        return true;
    }

    // Call only after all writer threads have joined. Atomically publishes completed records.
    void finalize() noexcept {
        if (is_finalized()) {
            return;
        }
        accepting_.store(false, std::memory_order_release);
        std::uint32_t end_flags = 0u;
        session_end_tick_ = sample_host_tick(end_flags);

        const std::size_t remaining_writers = active_writers_.load(std::memory_order_acquire);
        const std::size_t reserved =
            (std::min)(write_cursor_.load(std::memory_order_acquire), capacity_);
        const std::size_t committed = committed_count_.load(std::memory_order_acquire);

        if (remaining_writers != 0u) {
            session_flags_.fetch_or(
                to_mask(SessionFlags::UnjoinedWriters) | to_mask(SessionFlags::Invalid),
                std::memory_order_release);
        }
        if (committed != reserved) {
            session_flags_.fetch_or(
                to_mask(SessionFlags::IncompleteRecords) | to_mask(SessionFlags::Invalid),
                std::memory_order_release);
        }

        const std::size_t safe_count =
            (remaining_writers == 0u && committed == reserved) ? reserved : 0u;
        published_count_.store(safe_count, std::memory_order_release);
        session_flags_.fetch_or(to_mask(SessionFlags::Finalized), std::memory_order_release);
    }

  private:
    ClockSource clocks_{};
    std::size_t capacity_ = 0u;
    std::atomic<std::uint32_t> coverage_mask_{0u};
    [[maybe_unused]] std::uint32_t reserved_pad_ = 0u;
    TraceRecord *records_ = nullptr;
    std::uint64_t session_begin_tick_ = 0u;
    std::uint64_t session_end_tick_ = 0u;
    std::atomic<bool> accepting_{false};
    std::atomic<std::size_t> write_cursor_{0u};
    std::atomic<std::size_t> committed_count_{0u};
    std::atomic<std::size_t> active_writers_{0u};
    std::atomic<std::size_t> published_count_{0u};
    std::atomic<std::uint64_t> dropped_count_{0u};
    std::atomic<std::uint32_t> session_flags_{0u};
};

static_assert(sizeof(Recorder) <= kMetadataReserveBytes,
              "Recorder metadata must fit within reserved metadata budget");

struct TraceCompleteness {
    bool clock_unavailable = false;
    bool missing_gpu_timestamps = false;
    bool gpu_timestamp_unavailable = false;
    bool calibration_missing = false;
    bool coverage_gap = false;

    constexpr bool is_incomplete() const noexcept {
        return clock_unavailable || missing_gpu_timestamps || gpu_timestamp_unavailable ||
               calibration_missing || coverage_gap;
    }
};

inline TraceCompleteness inspect_trace_completeness(const Recorder &recorder) noexcept {
    TraceCompleteness out{};
    out.clock_unavailable =
        (recorder.session_flags() & to_mask(SessionFlags::ClockUnavailable)) != 0u;
    out.missing_gpu_timestamps =
        (recorder.coverage_mask() & to_mask(CoverageFlags::GpuTimestamps)) == 0u;
    if (recorder.is_finalized() && recorder.records() != nullptr) {
        const TraceRecord *recs = recorder.records();
        const std::size_t count = recorder.published_record_count();
        for (std::size_t i = 0u; i < count; ++i) {
            const std::uint32_t flags = recs[i].flags;
            if ((flags & to_mask(SampleFlags::CoverageGap)) != 0u) {
                out.coverage_gap = true;
            }
            if ((flags & to_mask(SampleFlags::CalibrationMissing)) != 0u) {
                out.calibration_missing = true;
            }
            if ((flags & to_mask(SampleFlags::GpuTimestampUnavailable)) != 0u) {
                out.gpu_timestamp_unavailable = true;
            }
        }
    }
    return out;
}

// Single inline shared active-recorder slot across all translation units (C++17).
inline std::atomic<Recorder *> &active_recorder_slot() noexcept {
    static std::atomic<Recorder *> slot{nullptr};
    return slot;
}

inline Recorder *active_recorder() noexcept {
    return active_recorder_slot().load(std::memory_order_acquire);
}

inline bool is_enabled() noexcept { return active_recorder() != nullptr; }

inline bool publish_active_recorder(Recorder *recorder) noexcept {
    Recorder *expected = nullptr;
    return active_recorder_slot().compare_exchange_strong(expected, recorder,
                                                          std::memory_order_acq_rel,
                                                          std::memory_order_acquire);
}

inline bool unpublish_active_recorder(Recorder *recorder) noexcept {
    Recorder *expected = recorder;
    return active_recorder_slot().compare_exchange_strong(expected, nullptr,
                                                          std::memory_order_acq_rel,
                                                          std::memory_order_acquire);
}

// Scoped RAII session registration. Unpublishes on destruction; caller joins writers before
// calling finalize().
class ScopedActiveRecorder {
  public:
    explicit ScopedActiveRecorder(Recorder *recorder) noexcept : recorder_(recorder) {
        if (recorder_ != nullptr) {
            published_ = publish_active_recorder(recorder_);
        }
    }

    ~ScopedActiveRecorder() noexcept {
        if (published_ && recorder_ != nullptr) {
            unpublish_active_recorder(recorder_);
        }
    }

    bool is_published() const noexcept { return published_; }

    ScopedActiveRecorder(const ScopedActiveRecorder &) = delete;
    ScopedActiveRecorder &operator=(const ScopedActiveRecorder &) = delete;

  private:
    Recorder *recorder_ = nullptr;
    bool published_ = false;
};

// Cheap disabled fast-path scoped event recorder. Zero clock or atomic work when disabled.
class ScopedEvent {
  public:
    explicit ScopedEvent(EventKind kind, bool sample_thread_time = false,
                         Recorder *recorder = active_recorder(), std::uint32_t aux0 = 0u,
                         std::uint32_t aux1 = 0u) noexcept
        : recorder_(recorder),
          aux0_(aux0),
          aux1_(aux1),
          kind_(kind),
          sample_thread_time_(sample_thread_time) {
        if (recorder_ == nullptr || !recorder_->is_accepting()) {
            recorder_ = nullptr;
            return;
        }
        slot_ = recorder_->reserve_slot();
        if (slot_ == kInvalidSlot) {
            recorder_ = nullptr;
            return;
        }

        ThreadContext &ctx = current_thread_context();
        event_id_ = static_cast<std::uint64_t>(slot_) + 1u;
        parent_id_ = ctx.current_event_id;
        frame_id_ = ctx.frame_id;
        job_id_ = ctx.job_id;
        submission_id_ = ctx.submission_id;
        thread_index_ = ctx.thread_index;
        thread_role_ = ctx.thread_role;
        ctx.current_event_id = event_id_;

        begin_tick_ = recorder_->sample_host_tick(flags_);
        if (sample_thread_time_) {
            flags_ |= to_mask(SampleFlags::ThreadTimeSampled);
            has_begin_thread_ = recorder_->sample_thread_time(begin_thread_, flags_);
        }
    }

    ~ScopedEvent() noexcept { finish(); }

    ScopedEvent(const ScopedEvent &) = delete;
    ScopedEvent &operator=(const ScopedEvent &) = delete;

    std::uint64_t event_id() const noexcept { return event_id_; }
    bool active() const noexcept { return recorder_ != nullptr && !finished_; }

    void set_status(EventStatus status) noexcept { status_ = status; }
    void set_aux(std::uint32_t aux0, std::uint32_t aux1 = 0u) noexcept {
        aux0_ = aux0;
        aux1_ = aux1;
    }
    void add_flags(std::uint32_t extra_flags) noexcept { flags_ |= extra_flags; }

    void finish() noexcept {
        if (finished_ || recorder_ == nullptr) {
            return;
        }
        finished_ = true;

        const std::uint64_t end_tick = recorder_->sample_host_tick(flags_);
        if ((flags_ & (to_mask(SampleFlags::UnsupportedClock) |
                       to_mask(SampleFlags::ClockReadFailed))) == 0u) {
            if (end_tick < begin_tick_) {
                flags_ |=
                    to_mask(SampleFlags::WrappedOrNonMonotonic) | to_mask(SampleFlags::Uncertain);
            } else if (end_tick == begin_tick_) {
                flags_ |= to_mask(SampleFlags::ZeroResolution) | to_mask(SampleFlags::Uncertain);
            }
        }

        std::uint64_t kernel_delta = 0u;
        std::uint64_t user_delta = 0u;
        if (sample_thread_time_ && has_begin_thread_) {
            ThreadTimeSample end_thread{};
            if (recorder_->sample_thread_time(end_thread, flags_)) {
                if (end_thread.kernel_ticks < begin_thread_.kernel_ticks ||
                    end_thread.user_ticks < begin_thread_.user_ticks) {
                    flags_ |= to_mask(SampleFlags::WrappedOrNonMonotonic) |
                              to_mask(SampleFlags::Uncertain);
                }
                if (end_thread.kernel_ticks >= begin_thread_.kernel_ticks) {
                    kernel_delta = end_thread.kernel_ticks - begin_thread_.kernel_ticks;
                }
                if (end_thread.user_ticks >= begin_thread_.user_ticks) {
                    user_delta = end_thread.user_ticks - begin_thread_.user_ticks;
                }
                if (kernel_delta == 0u && user_delta == 0u) {
                    flags_ |=
                        to_mask(SampleFlags::ZeroResolution) | to_mask(SampleFlags::Uncertain);
                }
            }
        }

        current_thread_context().current_event_id = parent_id_;

        EventStatus final_status = status_;
        if (final_status == EventStatus::Ok &&
            (flags_ & to_mask(SampleFlags::Uncertain)) != 0u) {
            final_status = EventStatus::Uncertain;
        }

        TraceRecord rec{};
        rec.event_id = event_id_;
        rec.parent_id = parent_id_;
        rec.frame_id = frame_id_;
        rec.job_id = job_id_;
        rec.submission_id = submission_id_;
        rec.begin_tick = begin_tick_;
        rec.end_tick = end_tick;
        rec.thread_kernel_delta = kernel_delta;
        rec.thread_user_delta = user_delta;
        rec.thread_index = thread_index_;
        rec.flags = flags_;
        rec.aux0 = aux0_;
        rec.aux1 = aux1_;
        rec.kind = static_cast<std::uint16_t>(kind_);
        rec.thread_role = thread_role_;
        rec.status = static_cast<std::uint16_t>(final_status);
        rec.unit = static_cast<std::uint16_t>(TickUnit::HostTicks);

        recorder_->commit_slot(slot_, rec);
    }

  private:
    Recorder *recorder_ = nullptr;
    std::size_t slot_ = kInvalidSlot;
    std::uint64_t event_id_ = 0u;
    std::uint64_t parent_id_ = 0u;
    std::uint64_t frame_id_ = 0u;
    std::uint64_t job_id_ = 0u;
    std::uint64_t submission_id_ = 0u;
    std::uint64_t begin_tick_ = 0u;
    ThreadTimeSample begin_thread_{};
    std::uint32_t thread_index_ = 0u;
    std::uint32_t flags_ = 0u;
    std::uint32_t aux0_ = 0u;
    std::uint32_t aux1_ = 0u;
    EventKind kind_ = EventKind::Unknown;
    std::uint16_t thread_role_ = static_cast<std::uint16_t>(ThreadRole::Unknown);
    EventStatus status_ = EventStatus::Ok;
    bool sample_thread_time_ = false;
    bool has_begin_thread_ = false;
    bool finished_ = false;
};

// Aggregates hot model calls per frame into one record rather than recording every draw.
class FrameModelAggregator {
  public:
    void add_sample(std::uint64_t begin_tick, std::uint64_t end_tick,
                    std::uint32_t sample_flags = 0u) noexcept {
        flags_ |= sample_flags;
        if (call_count_ < ~std::uint32_t{0}) {
            ++call_count_;
        }
        if ((sample_flags & (to_mask(SampleFlags::UnsupportedClock) |
                             to_mask(SampleFlags::ClockReadFailed))) != 0u) {
            return;
        }
        if (end_tick < begin_tick) {
            flags_ |= to_mask(SampleFlags::WrappedOrNonMonotonic) | to_mask(SampleFlags::Uncertain);
            return;
        }
        const std::uint64_t delta = end_tick - begin_tick;
        if (delta == 0u) {
            flags_ |= to_mask(SampleFlags::ZeroResolution) | to_mask(SampleFlags::Uncertain);
        }
        const std::uint64_t max_u64 = ~std::uint64_t{0};
        total_ticks_ = (delta > max_u64 - total_ticks_) ? max_u64 : (total_ticks_ + delta);
        if (delta > max_ticks_) {
            max_ticks_ = delta;
        }
    }

    std::uint32_t call_count() const noexcept { return call_count_; }
    std::uint64_t total_ticks() const noexcept { return total_ticks_; }
    std::uint64_t max_ticks() const noexcept { return max_ticks_; }
    std::uint32_t flags() const noexcept { return flags_; }

    bool flush(Recorder *recorder = active_recorder(), std::uint32_t detail_code = 0u) noexcept {
        if (call_count_ == 0u) {
            return false;
        }
        const bool written =
            (recorder != nullptr && recorder->is_accepting())
                ? recorder->record_aggregate(EventKind::ModelAggregate, total_ticks_, call_count_,
                                             detail_code, flags_, EventStatus::Ok,
                                             TickUnit::HostTicks)
                : false;
        reset();
        return written;
    }

    void reset() noexcept {
        total_ticks_ = 0u;
        max_ticks_ = 0u;
        call_count_ = 0u;
        flags_ = 0u;
    }

  private:
    std::uint64_t total_ticks_ = 0u;
    std::uint64_t max_ticks_ = 0u;
    std::uint32_t call_count_ = 0u;
    std::uint32_t flags_ = 0u;
};

#include "frame_trace_gpu.inc"

} // namespace cc_mw3_re::frame_trace
