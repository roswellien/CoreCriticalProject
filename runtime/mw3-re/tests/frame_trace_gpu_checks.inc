void frame_trace_inline_aggregation_and_disabled_parity() {
    FakeClockState fake{};
    ft::Recorder recorder(64u, make_fake_clock(fake));
    {
        ft::ScopedActiveRecorder active(&recorder);
        ft::ScopedContext ctx(401u, 0u, 0u, ft::ThreadRole::Main);
        {
            ft::ScopedEvent inline_ev(ft::EventKind::Scope, false, ft::active_recorder(),
                                      ft::kScopeInlineRender, 0u);
            ft::ScopedModelAggregateSample sel(ft::prepared_model_aggregators().selection);
            ft::ScopedModelAggregateSample ret(ft::prepared_model_aggregators().retarget);
        }
        ft::prepared_model_aggregators().flush();
    }
    recorder.finalize();
    require(!recorder.is_invalid() && recorder.published_record_count() == 3u,
            "Inline + model aggregation record count mismatch");
    bool saw_inline = false, saw_sel = false, saw_ret = false;
    for (std::size_t i = 0u; i < recorder.published_record_count(); ++i) {
        const auto &r = recorder.records()[i];
        require(r.job_id == 0u, "Inline work must not invent worker job numbers");
        const auto kind = static_cast<ft::EventKind>(r.kind);
        require(kind != ft::EventKind::WorkerEnqueue && kind != ft::EventKind::WorkerExecute,
                "Inline work must not emit worker job events");
        if (kind == ft::EventKind::Scope && r.aux0 == ft::kScopeInlineRender && r.frame_id == 401u)
            saw_inline = true;
        if (kind == ft::EventKind::ModelAggregate && r.aux1 == ft::kModelAggregateSelection &&
            r.aux0 == 1u)
            saw_sel = true;
        if (kind == ft::EventKind::ModelAggregate && r.aux1 == ft::kModelAggregateRetarget &&
            r.aux0 == 1u)
            saw_ret = true;
    }
    require(saw_inline && saw_sel && saw_ret, "Inline or model aggregation records missing");

    // Disabled parity: no active recorder -> worker and model aggregator perform zero trace calls.
    const std::uint64_t calls_before = fake.host_calls.load(std::memory_order_relaxed);
    require(!ft::is_enabled(), "Recorder should be inactive for disabled parity check");
    {
        RenderWorker worker;
        const auto n = worker.post_numbered([] {});
        worker.wait_for_job(n);
        const int v = worker.call([] { return 42; });
        worker.drain();
        const auto stats = worker.statistics();
        worker.stop();
        require(v == 42 && stats.submitted == 2u && stats.completed == 2u,
                "Disabled worker parity behavior mismatch");
        ft::ScopedModelAggregateSample sel(ft::prepared_model_aggregators().selection);
        require(ft::prepared_model_aggregators().selection.call_count() == 0u,
                "Disabled model aggregator should not accumulate samples");
    }
    require(fake.host_calls.load(std::memory_order_relaxed) == calls_before,
            "Disabled path should not invoke trace clocks");
}

void frame_trace_portable_gpu_clock_math_and_wraps() {
    // Distinct host and GPU epochs (host ~50e9 ticks @ 10 MHz; GPU ~0xFFFFFF00 wrapping 32-bit @ 10 ns/tick).
    ft::GpuTimestampConfig cfg{};
    cfg.timestamp_valid_bits = 32u;
    cfg.timestamp_period_ns = 10.0; // 10 ns per GPU tick (100 MHz GPU clock; 32-bit wraps in ~42.95 s)
    cfg.host_frequency_hz = 10000000ULL; // 100 ns per QPC tick (10 MHz)
    cfg.max_relative_drift = 0.05;

    ft::CalibratedClockSample before{};
    before.device_tick = 0xFFFFFF00ULL; // 256 ticks before 32-bit wrap
    before.host_tick = 50000000000ULL;  // Unrelated host epoch
    before.max_deviation_ns = 500u;
    before.device_domain = ft::ClockDomain::Device;
    before.host_domain = ft::ClockDomain::HostQpc;
    before.valid = true;

    // 1 ms window = 10,000 QPC ticks = 100,000 GPU ticks (wraps across 2^32!).
    ft::CalibratedClockSample after{};
    after.device_tick = (before.device_tick + 100000ULL) & 0xFFFFFFFFULL;
    after.host_tick = before.host_tick + 10000ULL;
    after.max_deviation_ns = 600u;
    after.device_domain = ft::ClockDomain::Device;
    after.host_domain = ft::ClockDomain::HostQpc;
    after.valid = true;

    // GPU interval straddles the 32-bit wrap: begin = 0xFFFFFF80, end = 0x00000080 (256 ticks = 2560 ns).
    const std::uint64_t gpu_begin = 0xFFFFFF80ULL;
    const std::uint64_t gpu_end = 0x00000080ULL;
    std::uint64_t raw_delta = 0u;
    bool raw_wrapped = false;
    require(ft::gpu_tick_delta_masked(gpu_begin, gpu_end, 32u, &raw_delta, &raw_wrapped) &&
                raw_delta == 256ULL && raw_wrapped,
            "Masked 32-bit GPU wrap delta mismatch");

    const ft::GpuIntervalConversion conv =
        ft::convert_gpu_interval_offline(cfg, before, after, gpu_begin, gpu_end);
    require(conv.valid && conv.status == ft::GpuTimeStatus::Ok && conv.wrapped &&
                conv.gpu_delta_ticks == 256ULL && conv.gpu_duration_ns > 2559.0 &&
                conv.gpu_duration_ns < 2561.0 && conv.begin_host_ns_offset > 1279.0 &&
                conv.begin_host_ns_offset < 1281.0 && conv.end_host_ns_offset > 3839.0 &&
                conv.end_host_ns_offset < 3841.0 &&
                conv.uncertainty_bound_ns >= 1100.0,
            "Valid wrapped GPU interval conversion failed");

    // Refuse missing calibration.
    {
        ft::CalibratedClockSample missing = before;
        missing.valid = false;
        const auto res = ft::convert_gpu_interval_offline(cfg, missing, after, gpu_begin, gpu_end);
        require(!res.valid && res.status == ft::GpuTimeStatus::MissingCalibration,
                "Missing calibration was not refused");
    }

    // Refuse unsupported domains.
    {
        ft::CalibratedClockSample bad_domain = after;
        bad_domain.host_domain = ft::ClockDomain::Unsupported;
        const auto res = ft::convert_gpu_interval_offline(cfg, before, bad_domain, gpu_begin, gpu_end);
        require(!res.valid && res.status == ft::GpuTimeStatus::UnsupportedDomain,
                "Unsupported clock domain was not refused");
    }

    // Refuse non-monotonic host clock.
    {
        ft::CalibratedClockSample bad_host = after;
        bad_host.host_tick = before.host_tick;
        const auto res = ft::convert_gpu_interval_offline(cfg, before, bad_host, gpu_begin, gpu_end);
        require(!res.valid && res.status == ft::GpuTimeStatus::NonMonotonicHost,
                "Non-monotonic host calibration window was not refused");
    }

    // Refuse ambiguous wrap (narrow 16-bit counter: wraps in 65536 * 10 ns = 655.36 us; 1 ms window is ambiguous).
    {
        ft::GpuTimestampConfig narrow = cfg;
        narrow.timestamp_valid_bits = 16u;
        const auto res = ft::convert_gpu_interval_offline(narrow, before, after, gpu_begin, gpu_end);
        require(!res.valid && res.status == ft::GpuTimeStatus::AmbiguousWrap,
                "Ambiguous wrap window was not refused");
    }

    // Refuse excessive clock drift (device moved 2x host window).
    {
        ft::CalibratedClockSample drifted = after;
        drifted.device_tick = (before.device_tick + 200000ULL) & 0xFFFFFFFFULL;
        const auto res = ft::convert_gpu_interval_offline(cfg, before, drifted, gpu_begin, gpu_end);
        require(!res.valid && res.status == ft::GpuTimeStatus::ExcessiveDrift &&
                    res.alignment_residual_ns > 500000.0,
                "Excessive clock drift was not refused");
    }

    // Refuse out-of-bracket GPU timestamps.
    {
        const std::uint64_t far_outside = (after.device_tick + 500000ULL) & 0xFFFFFFFFULL;
        const auto res = ft::convert_gpu_interval_offline(cfg, before, after, far_outside,
                                                          (far_outside + 100ULL) & 0xFFFFFFFFULL);
        require(!res.valid && res.status == ft::GpuTimeStatus::OutOfBracket,
                "Out-of-bracket GPU timestamp was not refused");
    }

    // Refuse invalid parameters (0 valid bits, >64 valid bits, non-positive period, 0 host freq).
    {
        ft::GpuTimestampConfig bad = cfg;
        bad.timestamp_valid_bits = 0u;
        require(ft::convert_gpu_interval_offline(bad, before, after, gpu_begin, gpu_end).status ==
                    ft::GpuTimeStatus::InvalidParameters,
                "Zero timestamp_valid_bits was not refused");
        bad = cfg;
        bad.timestamp_valid_bits = 65u;
        require(ft::convert_gpu_interval_offline(bad, before, after, gpu_begin, gpu_end).status ==
                    ft::GpuTimeStatus::InvalidParameters,
                "Over-64 timestamp_valid_bits was not refused");
        bad = cfg;
        bad.timestamp_period_ns = 0.0;
        require(ft::convert_gpu_interval_offline(bad, before, after, gpu_begin, gpu_end).status ==
                    ft::GpuTimeStatus::InvalidParameters,
                "Zero timestamp_period_ns was not refused");
        bad = cfg;
        bad.host_frequency_hz = 0u;
        require(ft::convert_gpu_interval_offline(bad, before, after, gpu_begin, gpu_end).status ==
                    ft::GpuTimeStatus::InvalidParameters,
                "Zero host_frequency_hz was not refused");
    }
}

void frame_trace_gpu_slot_tracker_and_failed_idle() {
    // Verify atomic GPU coverage promotion (starts CpuOnly, never sets CompleteDiagnosis).
    FakeClockState fake{};
    ft::Recorder rec(32u, make_fake_clock(fake));
    require(rec.coverage_mask() == ft::to_mask(ft::CoverageFlags::CpuOnly),
            "Recorder did not start CpuOnly");
    rec.add_coverage(ft::CoverageFlags::GpuTimestamps);
    require((rec.coverage_mask() & ft::to_mask(ft::CoverageFlags::CpuOnly)) != 0u &&
                (rec.coverage_mask() & ft::to_mask(ft::CoverageFlags::GpuTimestamps)) != 0u &&
                (rec.coverage_mask() & ft::to_mask(ft::CoverageFlags::CompleteDiagnosis)) == 0u,
            "Atomic GPU coverage promotion mismatch");
    rec.finalize();

    // Test bounded disjoint slot tracker: failed idle MUST NOT consume or recycle pending queries.
    using Tracker = ft::BoundedQueryTracker<2u, 4u, 4u>;
    Tracker tracker;
    const std::size_t s0 = tracker.acquire_free_slot(0u, 11u, 100u, 5u, 1u, 2u, 2u, 1u, true);
    const std::size_t p0 = tracker.acquire_free_slot(1u, 12u, 100u, 6u, 2u, 2u, 2u, 4u, true);
    require(s0 == 0u && p0 == 0u, "Initial disjoint slot allocation mismatch");
    require(tracker.slot_at(0u, s0)->base_query == 0u &&
                tracker.slot_at(1u, p0)->base_query == 16u,
            "Disjoint query base ranges overlapped across streams");
    tracker.slot_at(0u, s0)->begin_written = true;
    tracker.slot_at(0u, s0)->end_written = true;
    tracker.slot_at(1u, p0)->begin_written = true;
    tracker.slot_at(1u, p0)->end_written = true;
    tracker.mark_submitted(0u, s0, true);
    tracker.mark_submitted(1u, p0, true);
    require(tracker.pending_submission_id(0u) == 11u &&
                tracker.pending_submission_id(1u) == 12u &&
                tracker.latest_pending_submission_id() == 12u,
            "Pending submission ownership tracking mismatch");

    // Simulate failed vkDeviceWaitIdle: poison both streams, verify zero queries consumed.
    std::size_t consumed_on_failed_idle = 0u;
    std::size_t invalidated_on_failed_idle = 0u;
    tracker.poison_stream_on_failure(0u, [&](const ft::PendingQuerySlot &slot) {
        require(slot.frame_id == 100u && slot.job_id == 5u && slot.submission_id == 11u,
                "Originating scene context lost on failed idle");
        ++invalidated_on_failed_idle;
    });
    tracker.poison_stream_on_failure(1u, [&](const ft::PendingQuerySlot &slot) {
        require(slot.frame_id == 100u && slot.job_id == 6u && slot.submission_id == 12u,
                "Originating present context lost on failed idle");
        ++invalidated_on_failed_idle;
    });
    // Subsequent retire after failed idle must consume nothing (slots are Poisoned, not Submitted).
    tracker.retire_stream_on_success(0u, [&](const ft::PendingQuerySlot &) {
        ++consumed_on_failed_idle;
    });
    tracker.retire_stream_on_success(1u, [&](const ft::PendingQuerySlot &) {
        ++consumed_on_failed_idle;
    });
    require(invalidated_on_failed_idle == 2u && consumed_on_failed_idle == 0u &&
                tracker.count_state(0u, ft::QuerySlotState::Poisoned) == 1u &&
                tracker.count_state(1u, ft::QuerySlotState::Poisoned) == 1u,
            "Failed idle consumed or recycled pending query slots");

    // Next allocation on stream 0 must NOT reuse poisoned slot 0.
    const std::size_t s1 = tracker.acquire_free_slot(0u, 13u, 101u, 7u, 3u, 2u, 2u, 1u, true);
    require(s1 == 1u && tracker.slot_at(0u, s1)->base_query == 4u,
            "Poisoned slot was recycled");
    // Abandoned recording returns slot to Free cleanly.
    tracker.abandon_recording(0u, s1);
    require(tracker.count_state(0u, ft::QuerySlotState::Free) == 3u,
            "Abandoned recording did not return slot to Free");

    // Multiple scenes per frame retain distinct originating submission/job IDs until retired.
    const std::size_t s2 = tracker.acquire_free_slot(0u, 14u, 102u, 8u, 4u, 2u, 2u, 1u, true);
    const std::size_t s3 = tracker.acquire_free_slot(0u, 15u, 102u, 9u, 5u, 2u, 2u, 3u, true);
    tracker.mark_submitted(0u, s2, true);
    tracker.mark_submitted(0u, s3, true);
    std::vector<std::uint64_t> retired_subs;
    tracker.retire_stream_on_success(0u, [&](const ft::PendingQuerySlot &slot) {
        require(slot.frame_id == 102u, "Deferred retirement lost originating frame_id");
        retired_subs.push_back(slot.submission_id);
    });
    require(retired_subs == std::vector<std::uint64_t>{14u, 15u} &&
                tracker.count_state(0u, ft::QuerySlotState::Free) == 3u &&
                tracker.count_state(0u, ft::QuerySlotState::Poisoned) == 1u,
            "Successful retirement did not consume submitted slots or keep poisoned slot retired");

    // Failed submit poisons its slot; exhausting remaining free slots returns kNoSlot.
    for (int i = 0; i < 3; ++i) {
        const std::size_t sx = tracker.acquire_free_slot(0u, 20u + i, 103u, 10u + i, 6u, 2u, 2u, 1u, true);
        require(sx != Tracker::kNoSlot, "Expected free slot before exhaustion");
        tracker.mark_submitted(0u, sx, false);
    }
    require(tracker.count_state(0u, ft::QuerySlotState::Poisoned) == 4u &&
                tracker.acquire_free_slot(0u, 99u, 104u, 20u, 7u, 2u, 2u, 1u, true) == Tracker::kNoSlot,
            "Exhausted/poisoned query pool reused an unavailable slot");
}
