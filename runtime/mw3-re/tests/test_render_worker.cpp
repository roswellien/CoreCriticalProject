#include "frontend/core_critical/native_staging_budget.hpp"
#include "frontend/core_critical/recording_helper.hpp"
#include "frontend/core_critical/render_worker.hpp"
#include "frontend/sdl/frame_trace_output.h"
#include "platform/frame_trace.h"

#include <atomic>
#include <cfenv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {
using cc_mw3_re::RenderWorker;
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

void native_staging_bounds() {
    using cc_mw3_re::staging::fits;
    constexpr auto limit = cc_mw3_re::staging::native_budget_bytes;
    constexpr auto largest = std::numeric_limits<std::size_t>::max();
    struct Case {
        std::size_t current, pending, maximum;
        bool allowed;
    };
    const Case cases[] = {
        {0, 0, limit, true},
        {limit, 0, limit, true},
        {limit + 1, 0, limit, false},
        {1, limit - 1, limit, true},
        {2, limit - 1, limit, false},
        {0, limit, limit, true},
        {0, limit + 1, limit, false},
        {largest, 0, limit, false},
        {1, largest, limit, false},
        {largest, largest, largest, false},
        {largest, 0, largest, true},
        {0, largest, largest, true},
        {1, largest, largest, false},
        {0, 0, 0, true},
        {1, 0, 0, false},
        {344029601, 0, limit, true},
        {128u * 1024u * 1024u + 1, 0, limit, true},
    };
    for (const auto &test : cases)
        require(fits(test.current, test.pending, test.maximum) == test.allowed,
                "Native local-light staging admission boundary changed");
    require(limit == std::size_t{1024} * 1024 * 1024 && fits(344029601, 0),
            "Native default staging allowance does not admit the measured enhanced packet");
}

void recording_helper_runs_beside_its_owner() {
    cc_mw3_re::RecordingHelper helper;
    helper.finish(); // nothing started yet
    std::atomic<bool> owner_arrived{false};
    std::thread::id first_thread{}, second_thread{};
    helper.start([&] {
        first_thread = std::this_thread::get_id();
        // Ends only if the owner goes on while the job runs.
        while (!owner_arrived)
            std::this_thread::yield();
    });
    bool refused = false;
    try {
        helper.start([] {});
    } catch (const std::logic_error &) {
        refused = true;
    }
    owner_arrived = true;
    helper.finish();
    require(refused, "Recording helper took a second job before the first was waited for");
    helper.start([&] { second_thread = std::this_thread::get_id(); });
    helper.finish();
    require(first_thread != std::this_thread::get_id() && first_thread == second_thread,
            "Recording helper did not keep one thread of its own");
}

void recording_helper_reports_failures() {
    cc_mw3_re::RecordingHelper helper;
    const auto fails = [&] {
        try {
            helper.finish();
        } catch (const std::runtime_error &error) {
            return std::string(error.what()) == "job failed";
        }
        return false;
    };
    helper.start([] { throw std::runtime_error("job failed"); });
    require(fails(), "Recording helper hid a failed job");
    require(!fails(), "Recording helper reported one failure twice");

    // An owner that leaves by its own exception must first wait for the job using its variables.
    bool job_finished = false, finished_first = false;
    try {
        bool owner_variable = false;
        const struct CheckAfterJoin {
            bool &finished, &first;
            ~CheckAfterJoin() { first = finished; }
        } check_after_join{job_finished, finished_first};
        const cc_mw3_re::RecordingHelper::Joined joined(helper);
        helper.start([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            owner_variable = true;
            job_finished = owner_variable;
            throw std::runtime_error("unread failure");
        });
        throw std::logic_error("owner failed");
    } catch (const std::logic_error &) {
    }
    require(finished_first, "Recording helper's job outlived its owner's variables");

    helper.finish(); // must not report the failure of the job its owner gave up on
    int result = 0;
    helper.start([&] { result = 7; });
    helper.finish();
    require(result == 7, "Recording helper did not work after a failure");
}

void recording_helper_rounds_like_its_owner() {
    cc_mw3_re::RecordingHelper helper;
    const int original = std::fegetround();
    for (const int mode : {FE_UPWARD, FE_DOWNWARD, FE_TONEAREST}) {
        int seen = -1;
        require(std::fesetround(mode) == 0, "Cannot change the rounding mode");
        try {
            helper.start([&] { seen = std::fegetround(); });
            helper.finish();
        } catch (...) {
            std::fesetround(original);
            throw;
        }
        std::fesetround(original);
        require(seen == mode, "Recording helper rounded differently from its owner");
    }
}

void ordered_ownership() {
    RenderWorker worker;
    const auto caller = std::this_thread::get_id();
    require(worker.call([] { return std::this_thread::get_id(); }) != caller,
            "Submission still executes on the producer");
    std::vector<int> order;
    auto packet = std::make_shared<std::vector<int>>(std::initializer_list<int>{7});
    std::weak_ptr<std::vector<int>> lifetime = packet;
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    worker.post([packet, gate, &entered, &order] {
        entered.set_value();
        gate.wait();
        order.push_back(packet->at(0));
    });
    entered.get_future().get();
    packet.reset();
    require(!lifetime.expired(), "Queued packet lost its resource ownership");
    worker.post([&] { order.push_back(8); });
    release.set_value();
    const auto size = worker.call([&] { return order.size(); });
    require(size == 2 && order == std::vector<int>{7, 8}, "Submission order or barrier changed");
    require(lifetime.expired(), "Completed packet retains its resource ownership");
    bool rejected = false;
    worker.call([&] {
        try {
            worker.drain();
        } catch (const std::logic_error &) {
            rejected = true;
        }
    });
    require(rejected, "Worker can deadlock waiting on itself");
    worker.stop();
    try {
        worker.post([] {});
    } catch (const std::runtime_error &) {
        return;
    }
    throw std::runtime_error("Closed worker accepted new work");
}

void bounded_queue(std::size_t maximum_jobs, std::size_t maximum_bytes) {
    RenderWorker worker(maximum_jobs, maximum_bytes);
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    worker.post(
        [&] {
            entered.set_value();
            gate.wait();
        },
        7);
    entered.get_future().get();
    std::promise<void> submitting;
    auto producer = std::async(std::launch::async, [&] {
        submitting.set_value();
        worker.post([] {}, 4);
    });
    submitting.get_future().get();
    // Wait for actual backpressure, independent of thread scheduling speed.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!worker.statistics().waits && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool blocked =
        worker.statistics().waits == 1 &&
        producer.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
    release.set_value();
    producer.get();
    worker.drain();
    require(blocked && worker.statistics().peak_bytes <= maximum_bytes &&
                worker.statistics().peak_jobs <= maximum_jobs,
            "Packet job/byte budget is not enforced");
    worker.post([] {}, maximum_bytes * 2); // An oversize packet must not deadlock admission.
    worker.drain();
    require(worker.statistics().peak_bytes == maximum_bytes * 2 &&
                worker.statistics().peak_jobs == 1,
            "Oversize packet was not admitted exclusively");
}

void floating_point() {
    RenderWorker worker;
    std::fenv_t saved{};
    std::fegetenv(&saved);
    std::fesetround(FE_DOWNWARD);
    const int rounding = worker.call([] { return std::fegetround(); });
    std::fesetenv(&saved);
    require(rounding == FE_DOWNWARD, "Packet did not snapshot producer FP rounding");
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    const auto original = _mm_getcsr();
    _mm_setcsr(original ^ (1U << 15));
    const auto expected = _mm_getcsr();
    const auto observed = worker.call([] { return _mm_getcsr(); });
    _mm_setcsr(original);
    require((observed & (1U << 15)) == (expected & (1U << 15)),
            "Packet did not snapshot producer flush-to-zero state");
#endif
}

void failure_cancels_barrier() {
    RenderWorker worker;
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    worker.post([&] {
        entered.set_value();
        gate.wait();
        throw std::runtime_error("intentional worker failure");
    });
    entered.get_future().get();
    std::atomic<bool> executed{false};
    auto barrier = std::async(std::launch::async, [&] {
        try {
            worker.call([&] { executed = true; });
        } catch (const std::runtime_error &error) {
            return std::string(error.what());
        }
        return std::string{};
    });
    while (worker.statistics().submitted != 2)
        std::this_thread::yield();
    release.set_value();
    require(barrier.get() == "intentional worker failure" && !executed,
            "Failure did not cancel and wake a pending barrier");
    try {
        worker.drain();
    } catch (const std::runtime_error &error) {
        require(std::string(error.what()) == "intentional worker failure", "Failure identity lost");
        return;
    }
    throw std::runtime_error("Failure silently recovered");
}
} // namespace

// The presenter keeps one frame in flight by waiting for the previous present's submission number.
// wait_for_job must return only after that job (and every earlier one) has run, and must not wait
// for jobs submitted after it.
void numbered_wait() {
    RenderWorker worker(8, 1024);
    std::atomic<bool> release_first{false};
    std::atomic<int> finished{0};
    const auto first = worker.post_numbered([&] {
        while (!release_first.load()) std::this_thread::yield();
        finished.fetch_add(1);
    });
    const auto second = worker.post_numbered([&] { finished.fetch_add(1); });
    require(second == first + 1, "Submission numbers are not consecutive");
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        release_first.store(true);
    });
    worker.wait_for_job(first);
    require(finished.load() >= 1, "wait_for_job returned before its job ran");
    releaser.join();
    worker.wait_for_job(second);
    require(finished.load() == 2, "wait_for_job did not cover the later job");
    worker.wait_for_job(first); // an already-finished job returns at once
}

void timed_present_wait() {
    using Clock = std::chrono::steady_clock;
    RenderWorker worker;
    std::promise<void> release;
    const auto gate = release.get_future().share();
    const auto job = worker.post_numbered([gate] { gate.wait(); });
    const bool completed_while_blocked =
        worker.wait_for_job_until(job, Clock::now() + std::chrono::milliseconds(10));
    release.set_value();
    require(!completed_while_blocked, "Timed worker wait accepted a missing completion");
    require(worker.wait_for_job_until(job, Clock::now() + std::chrono::seconds(2)),
            "Timed worker wait missed a released job");
}

namespace {
namespace ft = cc_mw3_re::frame_trace;

struct FakeClockState {
    std::atomic<std::uint64_t> host_ticks{1000u};
    std::uint64_t host_step = 10u;
    std::atomic<std::uint64_t> kernel_ticks{500u};
    std::atomic<std::uint64_t> user_ticks{800u};
    std::uint64_t kernel_step = 20u;
    std::uint64_t user_step = 30u;
    std::atomic<std::uint64_t> host_calls{0u};
    std::atomic<std::uint64_t> thread_calls{0u};
    bool fail_host = false;
    bool fail_thread = false;
    bool backwards_host = false;
};

bool fake_host_now(void *ctx, std::uint64_t *out_ticks) noexcept {
    auto *state = static_cast<FakeClockState *>(ctx);
    state->host_calls.fetch_add(1u, std::memory_order_relaxed);
    if (state->fail_host) {
        return false;
    }
    if (state->backwards_host) {
        *out_ticks = state->host_ticks.fetch_sub(state->host_step, std::memory_order_relaxed);
        return true;
    }
    *out_ticks = state->host_ticks.fetch_add(state->host_step, std::memory_order_relaxed);
    return true;
}

bool fake_thread_time(void *ctx, ft::ThreadTimeSample *out) noexcept {
    auto *state = static_cast<FakeClockState *>(ctx);
    state->thread_calls.fetch_add(1u, std::memory_order_relaxed);
    if (state->fail_thread) {
        return false;
    }
    out->kernel_ticks =
        state->kernel_ticks.fetch_add(state->kernel_step, std::memory_order_relaxed);
    out->user_ticks = state->user_ticks.fetch_add(state->user_step, std::memory_order_relaxed);
    out->flags = ft::to_mask(ft::SampleFlags::CoarseGranularity);
    return true;
}

ft::ClockSource make_fake_clock(FakeClockState &state) noexcept {
    ft::ClockSource cs{};
    cs.context = &state;
    cs.host_now = &fake_host_now;
    cs.thread_time = &fake_thread_time;
    cs.host_frequency_hz = 10000000ULL;
    cs.thread_time_frequency_hz = 10000000ULL;
    cs.host_flags = 0u;
    cs.thread_time_flags = ft::to_mask(ft::SampleFlags::CoarseGranularity);
    return cs;
}

struct VectorSink {
    std::vector<std::uint8_t> bytes;
    std::size_t max_bytes = ~std::size_t{0};
    bool fail_on_limit = false;
};

bool vector_write_sink(void *ctx, const std::uint8_t *data, std::size_t size,
                       std::size_t *out_written) noexcept {
    auto *sink = static_cast<VectorSink *>(ctx);
    const std::size_t room =
        sink->bytes.size() < sink->max_bytes ? (sink->max_bytes - sink->bytes.size()) : 0u;
    const std::size_t to_copy = size < room ? size : room;
    try {
        sink->bytes.insert(sink->bytes.end(), data, data + to_copy);
    } catch (...) {
        *out_written = 0u;
        return false;
    }
    *out_written = to_copy;
    if (to_copy < size && sink->fail_on_limit) {
        return false;
    }
    return to_copy == size;
}

void frame_trace_disabled_and_fp_state() {
    require(!ft::is_enabled(), "Frame trace should be disabled by default");
    {
        ft::ScopedEvent disabled_scope(ft::EventKind::Frame, true);
        require(!disabled_scope.active() && disabled_scope.event_id() == 0u,
                "Disabled ScopedEvent should not activate");
    }

    FakeClockState fake{};
    ft::Recorder recorder(16u, make_fake_clock(fake));
    std::fenv_t saved{};
    std::fegetenv(&saved);
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    const unsigned original_mxcsr = _mm_getcsr();
#endif
    std::fesetround(FE_DOWNWARD);
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    const unsigned current_mxcsr = _mm_getcsr();
    _mm_setcsr(current_mxcsr ^ (1U << 15));
    const unsigned expected_mxcsr = _mm_getcsr();
#endif
    {
        ft::ScopedEvent ev(ft::EventKind::Scope, true, &recorder);
        ft::FrameModelAggregator agg;
        agg.add_sample(100u, 125u);
        agg.add_sample(130u, 170u);
        agg.flush(&recorder, 42u);
    }
    const int rounding_after = std::fegetround();
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    const unsigned mxcsr_after = _mm_getcsr();
#endif
    std::fesetenv(&saved);
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    _mm_setcsr(original_mxcsr);
    require((mxcsr_after & (1U << 15)) == (expected_mxcsr & (1U << 15)),
            "Frame trace altered SSE MXCSR state");
#endif
    require(rounding_after == FE_DOWNWARD, "Frame trace altered FP rounding state");
    recorder.finalize();
    require(!recorder.is_invalid() && recorder.published_record_count() == 2u,
            "FP preservation trace run did not record expected events");
}

void frame_trace_fake_clocks_and_nested_scopes() {
    FakeClockState fake{};
    ft::Recorder recorder(32u, make_fake_clock(fake));
    {
        ft::ScopedActiveRecorder active(&recorder);
        require(ft::is_enabled() && active.is_published(), "Active recorder failed to publish");
        ft::ScopedContext ctx(10u, 3u, 7u, ft::ThreadRole::Main);
        {
            ft::ScopedEvent outer(ft::EventKind::Frame, true);
            require(outer.event_id() == 1u, "Outer scope event_id mismatch");
            {
                ft::ScopedEvent inner(ft::EventKind::DrawPrep, false);
                require(inner.event_id() == 2u, "Inner scope event_id mismatch");
                inner.set_aux(99u, 11u);
            }
            ft::FrameModelAggregator agg;
            for (std::uint64_t i = 0u; i < 5u; ++i) {
                agg.add_sample(1000u + i * 10u, 1005u + i * 10u);
            }
            require(agg.flush(), "Model aggregator failed to flush");
        }
        require(ft::current_thread_context().current_event_id == 0u,
                "Per-thread current_event_id was not restored");
    }
    require(!ft::is_enabled(), "ScopedActiveRecorder did not unpublish");
    recorder.finalize();

    require(!recorder.is_invalid() && recorder.published_record_count() == 3u,
            "Unexpected record count for nested scopes");
    const ft::TraceRecord *recs = recorder.records();
    require(recs[0].event_id == 1u && recs[0].parent_id == 0u &&
                recs[0].frame_id == 10u && recs[0].job_id == 3u && recs[0].submission_id == 7u &&
                recs[0].thread_role == static_cast<std::uint16_t>(ft::ThreadRole::Main) &&
                recs[0].thread_kernel_delta == 20u && recs[0].thread_user_delta == 30u &&
                recs[0].end_tick > recs[0].begin_tick,
            "Outer nested record fields mismatch");
    require(recs[1].event_id == 2u && recs[1].parent_id == 1u &&
                recs[1].kind == static_cast<std::uint16_t>(ft::EventKind::DrawPrep) &&
                recs[1].aux0 == 99u && recs[1].aux1 == 11u &&
                recs[1].thread_kernel_delta == 0u && recs[1].thread_user_delta == 0u,
            "Inner nested record fields mismatch");
    require(recs[2].event_id == 3u && recs[2].parent_id == 1u &&
                recs[2].kind == static_cast<std::uint16_t>(ft::EventKind::ModelAggregate) &&
                recs[2].aux0 == 5u && recs[2].end_tick == 25u,
            "Aggregated model call record mismatch");

    // Zero-resolution and non-monotonic fake clocks must be flagged as uncertain.
    FakeClockState zero_state{};
    zero_state.host_step = 0u;
    zero_state.kernel_step = 0u;
    zero_state.user_step = 0u;
    ft::Recorder zero_rec(8u, make_fake_clock(zero_state));
    { ft::ScopedEvent ev(ft::EventKind::Scope, true, &zero_rec); }
    zero_rec.finalize();
    require(zero_rec.published_record_count() == 1u &&
                (zero_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::ZeroResolution)) != 0u &&
                (zero_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::Uncertain)) != 0u &&
                zero_rec.records()[0].status ==
                    static_cast<std::uint16_t>(ft::EventStatus::Uncertain),
            "Zero-resolution sample was not flagged uncertain");

    FakeClockState backwards_state{};
    backwards_state.backwards_host = true;
    ft::Recorder backwards_rec(8u, make_fake_clock(backwards_state));
    { ft::ScopedEvent ev(ft::EventKind::Scope, false, &backwards_rec); }
    backwards_rec.finalize();
    require(backwards_rec.published_record_count() == 1u &&
                (backwards_rec.records()[0].flags &
                 ft::to_mask(ft::SampleFlags::WrappedOrNonMonotonic)) != 0u &&
                (backwards_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::Uncertain)) != 0u,
            "Non-monotonic clock sample was not flagged uncertain");
}

void frame_trace_multiple_writers() {
    FakeClockState fake{};
    constexpr std::size_t kThreads = 4u;
    constexpr std::size_t kPairsPerThread = 32u;
    constexpr std::size_t kExpected = kThreads * kPairsPerThread * 2u;

    ft::Recorder recorder(kExpected + 16u, make_fake_clock(fake));
    std::vector<std::thread> writers;
    writers.reserve(kThreads);
    for (std::size_t t = 0u; t < kThreads; ++t) {
        writers.emplace_back([&, t] {
            ft::ScopedContext ctx(t + 1u, 0u, 0u,
                                  t == 0u ? ft::ThreadRole::Main : ft::ThreadRole::RenderWorker);
            for (std::size_t i = 0u; i < kPairsPerThread; ++i) {
                ft::ScopedEvent outer(ft::EventKind::WorkerExecute, false, &recorder);
                ft::ScopedEvent inner(ft::EventKind::Scope, false, &recorder);
            }
        });
    }
    for (auto &w : writers) {
        w.join();
    }
    recorder.finalize();

    require(!recorder.is_invalid() && recorder.published_record_count() == kExpected,
            "Multi-writer record count mismatch");
    std::vector<bool> seen(kExpected + 1u, false);
    const ft::TraceRecord *recs = recorder.records();
    for (std::size_t i = 0u; i < kExpected; ++i) {
        const auto id = recs[i].event_id;
        require(id >= 1u && id <= kExpected && !seen[static_cast<std::size_t>(id)],
                "Duplicate or out-of-range event_id across multiple writers");
        seen[static_cast<std::size_t>(id)] = true;
        require(recs[i].thread_index != 0u, "Writer thread_index was zero");
    }
}

void frame_trace_overflow_and_unavailable_clocks() {
    FakeClockState fake{};
    ft::Recorder overflow_rec(4u, make_fake_clock(fake));
    for (int i = 0; i < 10; ++i) {
        ft::ScopedEvent ev(ft::EventKind::Scope, false, &overflow_rec);
    }
    overflow_rec.finalize();
    require(overflow_rec.has_overflow() && overflow_rec.is_invalid() &&
                overflow_rec.published_record_count() == 4u && overflow_rec.dropped_count() == 6u,
            "Overflow did not set sticky invalid flag and drop excess records");

    VectorSink sink{};
    const ft::OutputResult out = ft::serialize_trace(overflow_rec, &vector_write_sink, &sink);
    require(!out.ok && out.status == ft::OutputStatus::RecorderInvalid &&
                out.bytes_written == ft::kFileHeaderBytes + 4u * ft::kRecordBytes + ft::kFileFooterBytes,
            "Overflowed trace serialization did not report invalid status");

    ft::DecodedTrace decoded{};
    require(ft::decode_trace_bytes(sink.bytes.data(), sink.bytes.size(), decoded) ==
                    ft::DecodeStatus::Ok &&
                !decoded.trace_valid &&
                decoded.footer.completion_state == ft::kCompletionInvalidMagic &&
                decoded.footer.dropped_count == 6u &&
                (decoded.footer.session_flags & ft::to_mask(ft::SessionFlags::Overflow)) != 0u &&
                (decoded.footer.session_flags & ft::to_mask(ft::SessionFlags::Invalid)) != 0u,
            "Decoded overflow trace was not unmistakably marked invalid");

    // Unavailable clocks (null callbacks / zero frequency).
    ft::Recorder no_clock_rec(4u, ft::ClockSource{});
    { ft::ScopedEvent ev(ft::EventKind::Scope, true, &no_clock_rec); }
    no_clock_rec.finalize();
    require((no_clock_rec.session_flags() & ft::to_mask(ft::SessionFlags::ClockUnavailable)) != 0u &&
                no_clock_rec.published_record_count() == 1u &&
                (no_clock_rec.records()[0].flags &
                 ft::to_mask(ft::SampleFlags::UnsupportedClock)) != 0u &&
                (no_clock_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::Uncertain)) != 0u,
            "Unavailable clock was not reported as unsupported and uncertain");

    // Failing clock read callbacks.
    FakeClockState failing{};
    failing.fail_host = true;
    failing.fail_thread = true;
    ft::Recorder failing_rec(4u, make_fake_clock(failing));
    { ft::ScopedEvent ev(ft::EventKind::Scope, true, &failing_rec); }
    failing_rec.finalize();
    require(failing_rec.published_record_count() == 1u &&
                (failing_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::ClockReadFailed)) !=
                    0u &&
                (failing_rec.records()[0].flags & ft::to_mask(ft::SampleFlags::Uncertain)) != 0u,
            "Failing clock callback was not flagged as uncertain");
}

void frame_trace_schema_round_trip_and_partial_output() {
    auto verify_schema = [](const auto &schema, std::size_t expected_total) {
        std::size_t cursor = 0u;
        for (const auto &field : schema) {
            require(field.name != nullptr && field.unit != nullptr && field.offset == cursor,
                    "Schema descriptor offset discontinuity");
            cursor += field.size;
        }
        require(cursor == expected_total, "Schema descriptor size mismatch");
    };
    verify_schema(ft::kHeaderSchema, ft::kFileHeaderBytes);
    verify_schema(ft::kRecordSchema, ft::kRecordBytes);
    verify_schema(ft::kFooterSchema, ft::kFileFooterBytes);

    FakeClockState fake{};
    ft::Recorder recorder(16u, make_fake_clock(fake));
    {
        ft::ScopedContext ctx(77u, 12u, 34u, ft::ThreadRole::RenderWorker);
        ft::ScopedEvent e1(ft::EventKind::WorkerExecute, true, &recorder, 5u, 6u);
        ft::ScopedEvent e2(ft::EventKind::VulkanSubmit, false, &recorder, 7u, 8u);
    }
    recorder.finalize();

    VectorSink full_sink{};
    const ft::OutputResult full_res = ft::serialize_trace(recorder, &vector_write_sink, &full_sink);
    require(full_res.ok && full_res.status == ft::OutputStatus::Ok,
            "Valid trace serialization failed");

    ft::DecodedTrace decoded{};
    require(ft::decode_trace_bytes(full_sink.bytes.data(), full_sink.bytes.size(), decoded) ==
                ft::DecodeStatus::Ok,
            "Round-trip decode failed");
    require(decoded.trace_valid && decoded.header.schema_version == ft::kSchemaVersion &&
                decoded.header.byte_order == ft::kLittleEndianMarker &&
                decoded.header.host_frequency_hz == 10000000ULL &&
                decoded.header.coverage_mask == ft::to_mask(ft::CoverageFlags::CpuOnly) &&
                decoded.footer.record_count == 2u && decoded.footer.dropped_count == 0u &&
                decoded.footer.completion_state == ft::kCompletionValidMagic &&
                decoded.records.size() == 2u,
            "Round-trip header/footer mismatch");
    for (std::size_t i = 0u; i < 2u; ++i) {
        require(std::memcmp(&decoded.records[i], &recorder.records()[i], sizeof(ft::TraceRecord)) ==
                    0,
                "Round-trip record payload mismatch");
    }

    // Partial write / truncation must fail unmistakably.
    VectorSink partial_sink{};
    partial_sink.max_bytes = ft::kFileHeaderBytes + ft::kRecordBytes / 2u;
    partial_sink.fail_on_limit = true;
    const ft::OutputResult partial_res =
        ft::serialize_trace(recorder, &vector_write_sink, &partial_sink);
    require(!partial_res.ok && partial_res.status == ft::OutputStatus::PartialWrite &&
                partial_res.diagnostic != nullptr,
            "Partial write did not report PartialWrite status");
    ft::DecodedTrace partial_decoded{};
    const ft::DecodeStatus partial_status = ft::decode_trace_bytes(
        partial_sink.bytes.data(), partial_sink.bytes.size(), partial_decoded);
    require(partial_status != ft::DecodeStatus::Ok && !partial_decoded.trace_valid,
            "Truncated partial output was not rejected by decoder");

    // Single-byte truncation of a valid file must also fail decoding.
    ft::DecodedTrace truncated_decoded{};
    require(ft::decode_trace_bytes(full_sink.bytes.data(), full_sink.bytes.size() - 1u,
                                   truncated_decoded) == ft::DecodeStatus::MissingOrCorruptFooter,
            "Single-byte truncated trace was not rejected");
}

#ifdef _WIN32
void frame_trace_windows_desktop_output() {
    const ft::ClockSource win_clocks = ft::make_windows_clock_source();
    require(win_clocks.host_now != nullptr && win_clocks.host_frequency_hz > 0u &&
                win_clocks.thread_time != nullptr &&
                win_clocks.thread_time_frequency_hz == 10000000ULL &&
                (win_clocks.thread_time_flags & ft::to_mask(ft::SampleFlags::CoarseGranularity)) !=
                    0u &&
                (win_clocks.thread_time_flags & ft::to_mask(ft::SampleFlags::Uncertain)) != 0u,
            "Windows clock source did not initialize QPC and coarse thread time");

    wchar_t temp_root[MAX_PATH]{};
    const DWORD temp_len = GetTempPathW(MAX_PATH, temp_root);
    require(temp_len > 0u && temp_len < MAX_PATH, "GetTempPathW failed");
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    std::wstring unique_dir(temp_root);
    if (!unique_dir.empty() && unique_dir.back() != L'\\') {
        unique_dir.push_back(L'\\');
    }
    unique_dir += L"mw3_ft_test_";
    unique_dir += std::to_wstring(GetCurrentProcessId());
    unique_dir += L"_";
    unique_dir += std::to_wstring(static_cast<unsigned long long>(qpc.QuadPart));
    require(CreateDirectoryW(unique_dir.c_str(), nullptr) != 0,
            "Failed to create fresh local temp directory for trace test");

    const std::wstring trace_file_path = unique_dir + L"\\" + ft::kFixedTraceFileNameWide;
    struct TempCleanup {
        std::wstring file;
        std::wstring dir;
        ~TempCleanup() {
            DeleteFileW(file.c_str());
            RemoveDirectoryW(dir.c_str());
        }
    } cleanup{trace_file_path, unique_dir};

    require(ft::win32_detail::is_allowed_local_drive_type(DRIVE_FIXED) &&
                ft::win32_detail::is_allowed_local_drive_type(DRIVE_REMOVABLE) &&
                ft::win32_detail::is_allowed_local_drive_type(DRIVE_RAMDISK) &&
                !ft::win32_detail::is_allowed_local_drive_type(DRIVE_REMOTE) &&
                !ft::win32_detail::is_allowed_local_drive_type(DRIVE_UNKNOWN) &&
                !ft::win32_detail::is_allowed_local_drive_type(DRIVE_NO_ROOT_DIR) &&
                !ft::win32_detail::is_allowed_local_drive_type(DRIVE_CDROM),
            "Local drive type acceptance policy mismatch");

    {
        auto fake_remote = [](const wchar_t *) noexcept -> UINT { return DRIVE_REMOTE; };
        ft::TraceOutputFile remote_out;
        const ft::OutputResult rem =
            remote_out.preflight_with_drive_type(unique_dir.c_str(), fake_remote);
        require(!rem.ok && rem.status == ft::OutputStatus::InvalidDirectory && !remote_out.is_open() &&
                    GetFileAttributesW(trace_file_path.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Fake DRIVE_REMOTE was not rejected without creating output");

        const wchar_t *bad_paths[] = {
            nullptr,          L"",           L"C:",           L"C:rel",
            L"rel",           L"\\root",     L"/root",        L"\\\\srv\\sh",
            L"//srv/sh",      L"\\/srv/sh",  L"/\\srv\\sh",   L"\\\\?\\C:\\",
            L"\\\\.\\C:\\",   L"C:\\\\a",    L"C:\\a\\\\b",   L"C:\\a\\..",
            L"C:\\a\\.",      L"C:\\a.",     L"C:\\a ",       L"C:\\a:s",
            L"C:\\a*b",
        };
        for (const wchar_t *bad : bad_paths) {
            ft::TraceOutputFile bad_out;
            const ft::OutputResult res = bad_out.preflight(bad);
            require(!res.ok && res.status == ft::OutputStatus::InvalidDirectory && !bad_out.is_open(),
                    "Unsafe or ambiguous Windows trace directory path was not rejected");
        }
    }

    ft::TraceOutputFile out_file;
    const ft::OutputResult preflight = out_file.preflight(unique_dir.c_str());
    require(preflight.ok && preflight.status == ft::OutputStatus::Ok && out_file.is_open(),
            "Windows trace preflight failed in fresh directory");

    // Collision while exclusive handle is open must fail and not overwrite.
    ft::TraceOutputFile colliding_open;
    const ft::OutputResult collide1 = colliding_open.preflight(unique_dir.c_str());
    require(!collide1.ok && collide1.status == ft::OutputStatus::Collision,
            "Open-file collision was not rejected");

    ft::Recorder recorder(16u, win_clocks);
    {
        ft::ScopedContext ctx(1u, 1u, 0u, ft::ThreadRole::Main);
        ft::ScopedEvent ev(ft::EventKind::Frame, true, &recorder);
        std::atomic<std::uint64_t> spin{0u};
        for (std::uint64_t i = 0u; i < 10000u; ++i) {
            spin.fetch_add(i, std::memory_order_relaxed);
        }
    }
    recorder.finalize();

    const ft::OutputResult write_res = out_file.write_and_close(recorder);
    require(write_res.ok && write_res.status == ft::OutputStatus::Ok && !out_file.is_open(),
            "Windows trace write_and_close failed");

    // Collision after close must still fail and never overwrite.
    ft::TraceOutputFile colliding_closed;
    const ft::OutputResult collide2 = colliding_closed.preflight(unique_dir.c_str());
    require(!collide2.ok && collide2.status == ft::OutputStatus::Collision,
            "Existing-file collision was not rejected");

    // Read back from disk and round-trip decode.
    HANDLE reader = CreateFileW(trace_file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(reader != INVALID_HANDLE_VALUE, "Failed to reopen written trace file");
    LARGE_INTEGER file_size{};
    const BOOL got_size = GetFileSizeEx(reader, &file_size);
    std::vector<std::uint8_t> disk_bytes;
    if (got_size && file_size.QuadPart > 0) {
        disk_bytes.resize(static_cast<std::size_t>(file_size.QuadPart));
        DWORD bytes_read = 0u;
        const BOOL read_ok =
            ReadFile(reader, disk_bytes.data(), static_cast<DWORD>(disk_bytes.size()), &bytes_read,
                     nullptr);
        CloseHandle(reader);
        require(read_ok && bytes_read == disk_bytes.size(), "Failed to read trace file bytes");
    } else {
        CloseHandle(reader);
        throw std::runtime_error("Written trace file was empty");
    }

    ft::DecodedTrace decoded{};
    require(ft::decode_trace_bytes(disk_bytes.data(), disk_bytes.size(), decoded) ==
                    ft::DecodeStatus::Ok &&
                decoded.trace_valid && decoded.header.host_frequency_hz == win_clocks.host_frequency_hz &&
                decoded.records.size() == 1u,
            "Windows disk round-trip decode failed");

    {
        ft::TraceOutputFile file_as_dir;
        const ft::OutputResult not_dir = file_as_dir.preflight(trace_file_path.c_str());
        require(!not_dir.ok && not_dir.status == ft::OutputStatus::InvalidDirectory &&
                    !file_as_dir.is_open(),
                "Regular file path was not rejected as write directory");

        const std::wstring sub_dir = unique_dir + L"\\slash_sub";
        require(CreateDirectoryW(sub_dir.c_str(), nullptr) != 0,
                "Failed to create subdir for slash separator test");
        const std::wstring sub_trace = sub_dir + L"\\" + ft::kFixedTraceFileNameWide;
        TempCleanup sub_cleanup{sub_trace, sub_dir};
        std::wstring slash_path = sub_dir;
        for (wchar_t &ch : slash_path) {
            if (ch == L'\\') {
                ch = L'/';
            }
        }
        slash_path.push_back(L'/');
        ft::TraceOutputFile slash_out;
        const ft::OutputResult slash_res = slash_out.preflight(slash_path.c_str());
        require(slash_res.ok && slash_res.status == ft::OutputStatus::Ok && slash_out.is_open(),
                "Legitimate absolute path with forward and trailing slashes failed preflight");
        slash_out.close();
    }
}
#endif

void frame_trace_admission_policy() {
    auto base = [] {
        ft::TraceAdmissionInput in{};
        in.env_value = "1";
        in.benchmark_run = false;
        in.windows_platform = true;
        in.diagnostic_vulkan_wsi = true;
        in.write_dir_explicit = true;
        in.write_dir = "C:\\trace_out";
        in.local_drive_verified = true;
        return in;
    };

    // Disabled when unset or 0 (with or without scored benchmark run).
    for (const char *off : {static_cast<const char *>(nullptr), "", "0"}) {
        for (bool bench : {false, true}) {
            auto in = base();
            in.env_value = off;
            in.benchmark_run = bench;
            const auto d = ft::evaluate_trace_admission(in);
            require(d.action == ft::TraceAdmissionAction::Disabled,
                    "Unset or zero MW3_CC_FRAME_TRACE should stay disabled");
        }
    }

    // Scored benchmark run must refuse trace request before opening output.
    {
        auto in = base();
        in.benchmark_run = true;
        const auto d = ft::evaluate_trace_admission(in);
        require(d.action == ft::TraceAdmissionAction::RejectBenchmark && d.reason != nullptr,
                "Scored benchmark run did not refuse MW3_CC_FRAME_TRACE");
    }

    // Valid Windows WSI + explicit local drive path enables tracing.
    {
        auto in = base();
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::Enable,
                "Valid local backslash path should enable tracing");
        in.write_dir = "D:/trace_out";
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::Enable,
                "Valid local forward-slash path should enable tracing");
    }

    // Invalid/unsupported requests warn and run without tracing.
    {
        auto in = base();
        in.env_value = "2";
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Invalid env value should warn and disable");
    }
    {
        auto in = base();
        in.windows_platform = false;
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Non-Windows platform should warn and disable");
    }
    {
        auto in = base();
        in.diagnostic_vulkan_wsi = false;
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Non-WSI backend should warn and disable");
    }
    {
        auto in = base();
        in.write_dir_explicit = false;
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Implicit write-dir should warn and disable");
    }
    for (const char *bad : {"relative\\dir", "\\\\server\\share", "\\\\?\\C:\\dir", "C:rel"}) {
        auto in = base();
        in.write_dir = bad;
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Non-local or non-absolute write-dir should warn and disable");
    }
    {
        auto in = base();
        in.local_drive_verified = false;
        require(ft::evaluate_trace_admission(in).action == ft::TraceAdmissionAction::WarnAndDisable,
                "Mapped/remote drive should warn and disable");
    }
}

void frame_trace_worker_fifo_and_blocked_producer() {
    FakeClockState fake{};
    ft::Recorder recorder(128u, make_fake_clock(fake));
    {
        ft::ScopedActiveRecorder active(&recorder);
        ft::ScopedContext main_ctx(101u, 0u, 0u, ft::ThreadRole::Main);
        RenderWorker worker(1u, 64u);
        std::promise<void> entered, release;
        auto gate = release.get_future().share();
        const auto job1 = worker.post_numbered(
            [&] {
                entered.set_value();
                gate.wait();
            },
            16u);
        entered.get_future().get();

        std::promise<void> submitting;
        std::size_t job2 = 0u;
        auto producer = std::async(std::launch::async, [&] {
            ft::ScopedContext pctx(102u, 0u, 0u, ft::ThreadRole::Main);
            submitting.set_value();
            job2 = worker.post_numbered([] {}, 16u);
        });
        submitting.get_future().get();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!worker.statistics().waits && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        release.set_value();
        producer.get();
        worker.drain();
        worker.stop();
        require(job1 == 1u && job2 == 2u, "FIFO job numbers mismatch");
    }
    recorder.finalize();
    require(!recorder.is_invalid() && recorder.published_record_count() > 0u,
            "Worker FIFO trace recorder invalid");

    bool saw_enq1 = false, saw_enq2 = false, saw_deq1 = false, saw_deq2 = false;
    bool saw_exec1 = false, saw_exec2 = false, saw_cap_wait = false, saw_drain_wait = false;
    std::vector<std::uint64_t> exec_order;
    const ft::TraceRecord *recs = recorder.records();
    for (std::size_t i = 0u; i < recorder.published_record_count(); ++i) {
        const auto &r = recs[i];
        const auto kind = static_cast<ft::EventKind>(r.kind);
        if (kind == ft::EventKind::WorkerEnqueue && r.job_id == 1u && r.frame_id == 101u) saw_enq1 = true;
        if (kind == ft::EventKind::WorkerEnqueue && r.job_id == 2u && r.frame_id == 102u) saw_enq2 = true;
        if (kind == ft::EventKind::WorkerDequeue && r.job_id == 1u && r.frame_id == 101u) saw_deq1 = true;
        if (kind == ft::EventKind::WorkerDequeue && r.job_id == 2u && r.frame_id == 102u) saw_deq2 = true;
        if (kind == ft::EventKind::WorkerExecute &&
            r.status == static_cast<std::uint16_t>(ft::EventStatus::Ok)) {
            require(r.thread_role == static_cast<std::uint16_t>(ft::ThreadRole::RenderWorker),
                    "WorkerExecute missing RenderWorker role");
            exec_order.push_back(r.job_id);
            if (r.job_id == 1u && r.frame_id == 101u) saw_exec1 = true;
            if (r.job_id == 2u && r.frame_id == 102u) saw_exec2 = true;
        }
        if (kind == ft::EventKind::WorkerWait && r.aux0 == ft::kWorkerWaitCapacity) saw_cap_wait = true;
        if (kind == ft::EventKind::WorkerWait && r.aux0 == ft::kWorkerWaitDrain) saw_drain_wait = true;
    }
    require(saw_enq1 && saw_enq2 && saw_deq1 && saw_deq2 && saw_exec1 && saw_exec2 &&
                saw_cap_wait && saw_drain_wait && exec_order == std::vector<std::uint64_t>{1u, 2u},
            "Worker FIFO / blocked-producer trace records incomplete");
}

void frame_trace_worker_failure_timeout_and_late_completion() {
    FakeClockState fake{};
    ft::Recorder recorder(128u, make_fake_clock(fake));
    {
        ft::ScopedActiveRecorder active(&recorder);
        // Subtest A: timeout + late completion across frames.
        {
            RenderWorker worker;
            std::promise<void> release;
            auto gate = release.get_future().share();
            std::size_t job1 = 0u;
            {
                ft::ScopedContext f1(201u, 0u, 0u, ft::ThreadRole::Main);
                job1 = worker.post_numbered([gate] { gate.wait(); });
            }
            {
                ft::ScopedContext f2(202u, 0u, 0u, ft::ThreadRole::Main);
                const bool done = worker.wait_for_job_until(
                    job1, std::chrono::steady_clock::now() + std::chrono::milliseconds(5));
                require(!done, "Expected timed wait to time out");
                release.set_value();
                worker.wait_for_job(job1);
            }
            worker.stop();
        }
        // Subtest B: failure cancels queued job and propagates failure.
        {
            RenderWorker worker;
            std::promise<void> entered, release;
            auto gate = release.get_future().share();
            {
                ft::ScopedContext f1(301u, 0u, 0u, ft::ThreadRole::Main);
                worker.post([&] {
                    entered.set_value();
                    gate.wait();
                    throw std::runtime_error("trace worker boom");
                });
            }
            entered.get_future().get();
            {
                ft::ScopedContext f2(302u, 0u, 0u, ft::ThreadRole::Main);
                worker.post([] {});
            }
            release.set_value();
            bool caught = false;
            try {
                worker.drain();
            } catch (const std::runtime_error &) {
                caught = true;
            }
            require(caught, "Worker failure was not propagated");
            worker.stop();
        }
    }
    recorder.finalize();
    require(!recorder.is_invalid(), "Failure/timeout trace recorder invalid");

    bool saw_timed_out = false, saw_numbered_ok = false, saw_late_exec = false;
    bool saw_failed = false, saw_cancelled = false;
    const ft::TraceRecord *recs = recorder.records();
    for (std::size_t i = 0u; i < recorder.published_record_count(); ++i) {
        const auto &r = recs[i];
        const auto kind = static_cast<ft::EventKind>(r.kind);
        const auto status = static_cast<ft::EventStatus>(r.status);
        if (kind == ft::EventKind::WorkerWait && r.aux0 == ft::kWorkerWaitTimed &&
            status == ft::EventStatus::TimedOut && r.frame_id == 202u)
            saw_timed_out = true;
        if (kind == ft::EventKind::WorkerWait && r.aux0 == ft::kWorkerWaitNumbered &&
            status == ft::EventStatus::Ok && r.frame_id == 202u)
            saw_numbered_ok = true;
        if (kind == ft::EventKind::WorkerExecute && status == ft::EventStatus::Ok &&
            r.frame_id == 201u && r.job_id == 1u)
            saw_late_exec = true;
        if (kind == ft::EventKind::WorkerExecute && status == ft::EventStatus::Failed &&
            r.frame_id == 301u && r.job_id == 1u)
            saw_failed = true;
        if (kind == ft::EventKind::WorkerExecute && status == ft::EventStatus::Cancelled &&
            r.frame_id == 302u && r.job_id == 2u)
            saw_cancelled = true;
    }
    require(saw_timed_out && saw_numbered_ok && saw_late_exec && saw_failed && saw_cancelled,
            "Failure, cancellation, timeout or late-completion trace records missing");
}

#include "frame_trace_gpu_checks.inc"
} // namespace

int main() {
    try {
        native_staging_bounds();
        recording_helper_runs_beside_its_owner();
        recording_helper_reports_failures();
        recording_helper_rounds_like_its_owner();
        ordered_ownership();
        bounded_queue(2, 10);  // Byte budget binds first.
        bounded_queue(1, 100); // Job limit binds even when bytes would fit.
        floating_point();
        failure_cancels_barrier();
        numbered_wait();
        timed_present_wait();
        frame_trace_disabled_and_fp_state();
        frame_trace_fake_clocks_and_nested_scopes();
        frame_trace_multiple_writers();
        frame_trace_overflow_and_unavailable_clocks();
        frame_trace_schema_round_trip_and_partial_output();
#ifdef _WIN32
        frame_trace_windows_desktop_output();
#endif
        frame_trace_admission_policy();
        frame_trace_worker_fifo_and_blocked_producer();
        frame_trace_worker_failure_timeout_and_late_completion();
        frame_trace_inline_aggregation_and_disabled_parity();
        frame_trace_portable_gpu_clock_math_and_wraps();
        frame_trace_gpu_slot_tracker_and_failed_idle();
        std::puts("Render worker ownership, bounds, FP and failure checks passed");
        std::puts("Frame trace portable and desktop output checks passed");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
