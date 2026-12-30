    // Negotiate at most one advertised calibrated timestamps extension (KHR preferred
    // over EXT) ONLY when tracing is active and ONLY after confirming both device and
    // Windows QPC time domains via instance-level domain queries.
    const char *probe_calibrated_extension(VkInstance instance, VkPhysicalDevice gpu,
                                           PFN_vkGetInstanceProcAddr get_instance_proc,
                                           const VkExtensionProperties *ext_props,
                                           std::size_t ext_count) noexcept {
        calibrated_variant_ = CalibratedVariant::None;
        auto *rec = active_accepting_recorder();
        if (rec == nullptr || instance == VK_NULL_HANDLE || gpu == VK_NULL_HANDLE ||
            get_instance_proc == nullptr || ext_props == nullptr) {
            return nullptr;
        }
#if defined(_WIN32)
        const auto has_ext = [&](const char *name) noexcept -> bool {
            for (std::size_t i = 0u; i < ext_count; ++i) {
                if (std::strcmp(ext_props[i].extensionName, name) == 0) {
                    return true;
                }
            }
            return false;
        };
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (has_ext(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            const auto get_domains =
                reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR>(
                    get_instance_proc(instance,
                                      "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR"));
            if (get_domains != nullptr) {
                std::uint32_t count = 0u;
                if (get_domains(gpu, &count, nullptr) == VK_SUCCESS && count > 0u) {
                    VkTimeDomainKHR domains[16]{};
                    std::uint32_t read_count = count < 16u ? count : 16u;
                    if (get_domains(gpu, &read_count, domains) == VK_SUCCESS) {
                        bool has_device = false;
                        bool has_qpc = false;
                        for (std::uint32_t i = 0u; i < read_count; ++i) {
                            if (domains[i] == VK_TIME_DOMAIN_DEVICE_KHR) {
                                has_device = true;
                            } else if (domains[i] == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) {
                                has_qpc = true;
                            }
                        }
                        if (has_device && has_qpc) {
                            calibrated_variant_ = CalibratedVariant::Khr;
                            return VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
                        }
                    }
                }
            }
        }
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (has_ext(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            const auto get_domains =
                reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(
                    get_instance_proc(instance,
                                      "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
            if (get_domains != nullptr) {
                std::uint32_t count = 0u;
                if (get_domains(gpu, &count, nullptr) == VK_SUCCESS && count > 0u) {
                    VkTimeDomainEXT domains[16]{};
                    std::uint32_t read_count = count < 16u ? count : 16u;
                    if (get_domains(gpu, &read_count, domains) == VK_SUCCESS) {
                        bool has_device = false;
                        bool has_qpc = false;
                        for (std::uint32_t i = 0u; i < read_count; ++i) {
                            if (domains[i] == VK_TIME_DOMAIN_DEVICE_EXT) {
                                has_device = true;
                            } else if (domains[i] == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT) {
                                has_qpc = true;
                            }
                        }
                        if (has_device && has_qpc) {
                            calibrated_variant_ = CalibratedVariant::Ext;
                            return VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
                        }
                    }
                }
            }
        }
#endif
#else
        (void)ext_count;
#endif
        return nullptr;
    }

    void on_calibrated_extension_rejected() noexcept {
        calibrated_variant_ = CalibratedVariant::None;
        emit_marker(MarkerReason::CalibratedExtRetryDropped,
                    static_cast<std::uint32_t>(VK_ERROR_EXTENSION_NOT_PRESENT),
                    cc_mw3_re::frame_trace::to_mask(
                        cc_mw3_re::frame_trace::SampleFlags::CalibrationMissing),
                    cc_mw3_re::frame_trace::EventStatus::Uncertain);
    }

    // Initialize per-device trace query pool and optional device-scope calibrated
    // timestamp entry point. Never throws; on capability or allocation failure
    // disables GPU timestamp collection visibly and retains normal rendering.
    void init_device(VkDevice device, PFN_vkGetDeviceProcAddr get_device_proc,
                     const Dispatch &dispatch, std::uint32_t timestamp_valid_bits,
                     float timestamp_period_ns) noexcept {
        // Device creation already negotiated the clock extension for this device.
        const auto selected_variant = calibrated_variant_;
        destroy_device();
        calibrated_variant_ = selected_variant;
        device_ = device;
        dispatch_ = dispatch;
        timestamp_valid_bits_ = timestamp_valid_bits;
        timestamp_period_ns_ = timestamp_period_ns;
        timestamp_period_bits_ = float_to_u32_bits(timestamp_period_ns);
        tracker_.reset_all();

        auto *rec = active_accepting_recorder();
        if (rec == nullptr || device_ == VK_NULL_HANDLE) {
            return;
        }
        if (timestamp_valid_bits_ == 0u || timestamp_valid_bits_ > 64u ||
            !std::isfinite(timestamp_period_ns_) || !(timestamp_period_ns_ > 0.0f) ||
            !dispatch_.create_query_pool || !dispatch_.destroy_query_pool ||
            !dispatch_.get_query_pool_results || !dispatch_.cmd_reset_query_pool ||
            !dispatch_.cmd_write_timestamp) {
            gpu_timestamps_enabled_ = false;
            emit_marker(MarkerReason::GpuTimestampsDisabledCapability, timestamp_valid_bits_,
                        cc_mw3_re::frame_trace::to_mask(
                            cc_mw3_re::frame_trace::SampleFlags::GpuTimestampUnavailable) |
                            cc_mw3_re::frame_trace::to_mask(
                                cc_mw3_re::frame_trace::SampleFlags::CoverageGap),
                        cc_mw3_re::frame_trace::EventStatus::Uncertain);
            return;
        }

        VkQueryPoolCreateInfo qpi{};
        qpi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpi.queryCount = static_cast<std::uint32_t>(Tracker::kTotalQueries);
        const VkResult qr = dispatch_.create_query_pool(device_, &qpi, nullptr, &query_pool_);
        if (qr != VK_SUCCESS || query_pool_ == VK_NULL_HANDLE) {
            query_pool_ = VK_NULL_HANDLE;
            gpu_timestamps_enabled_ = false;
            emit_marker(MarkerReason::GpuTimestampsDisabledPoolAlloc,
                        static_cast<std::uint32_t>(qr),
                        cc_mw3_re::frame_trace::to_mask(
                            cc_mw3_re::frame_trace::SampleFlags::GpuTimestampUnavailable) |
                            cc_mw3_re::frame_trace::to_mask(
                                cc_mw3_re::frame_trace::SampleFlags::CoverageGap),
                        cc_mw3_re::frame_trace::EventStatus::Failed);
            return;
        }

        gpu_timestamps_enabled_ = true;
        // Mark actual GPU timestamp coverage atomically; never set CompleteDiagnosis.
        rec->add_coverage(cc_mw3_re::frame_trace::CoverageFlags::GpuTimestamps);

#if defined(_WIN32)
        if (get_device_proc != nullptr) {
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
            if (calibrated_variant_ == CalibratedVariant::Khr) {
                get_calibrated_khr_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
                    get_device_proc(device_, "vkGetCalibratedTimestampsKHR"));
            }
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
            if (calibrated_variant_ == CalibratedVariant::Ext) {
                get_calibrated_ext_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
                    get_device_proc(device_, "vkGetCalibratedTimestampsEXT"));
            }
#endif
        }
#else
        (void)get_device_proc;
#endif
        if (!has_calibrated_timestamps()) {
            emit_marker(MarkerReason::CalibrationUnavailable,
                        static_cast<std::uint32_t>(calibrated_variant_),
                        cc_mw3_re::frame_trace::to_mask(
                            cc_mw3_re::frame_trace::SampleFlags::CalibrationMissing),
                        cc_mw3_re::frame_trace::EventStatus::Uncertain);
        } else {
            sample_calibration(0u, CalibrationPhase::SessionStart);
        }
    }

    // Must be called BEFORE vkDestroyDevice so owned pools are destroyed first.
    void destroy_device() noexcept {
        if (has_calibrated_timestamps() && active_accepting_recorder() != nullptr) {
            sample_calibration(0u, CalibrationPhase::SessionEnd);
        }
        if (device_ != VK_NULL_HANDLE && query_pool_ != VK_NULL_HANDLE &&
            dispatch_.destroy_query_pool != nullptr) {
            dispatch_.destroy_query_pool(device_, query_pool_, nullptr);
        }
        query_pool_ = VK_NULL_HANDLE;
        device_ = VK_NULL_HANDLE;
        dispatch_ = {};
        gpu_timestamps_enabled_ = false;
        calibrated_variant_ = CalibratedVariant::None;
#if defined(_WIN32)
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        get_calibrated_khr_ = nullptr;
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        get_calibrated_ext_ = nullptr;
#endif
#endif
        tracker_.reset_all();
    }

    bool gpu_timestamps_enabled() const noexcept {
        return gpu_timestamps_enabled_ && query_pool_ != VK_NULL_HANDLE;
    }

    bool has_calibrated_timestamps() const noexcept {
#if defined(_WIN32)
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (calibrated_variant_ == CalibratedVariant::Khr && get_calibrated_khr_ != nullptr) {
            return true;
        }
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (calibrated_variant_ == CalibratedVariant::Ext && get_calibrated_ext_ != nullptr) {
            return true;
        }
#endif
#endif
        return false;
    }

    std::uint64_t next_submission_id() noexcept {
        return next_submission_id_.fetch_add(1u, std::memory_order_relaxed);
    }

    // Manual record handle for multi-call command buffers (e.g. preload batches).
    struct RecordHandle {
        cc_mw3_re::frame_trace::Recorder *record_recorder = nullptr;
        Stream stream = Stream::Scene;
        SubmissionKind kind = SubmissionKind::Unknown;
        std::size_t slot_index = Tracker::kNoSlot;
        std::uint64_t submission_id = 0u;
        std::uint64_t saved_thread_sub_id = 0u;
        std::uint64_t record_event_id = 0u;
        std::uint64_t record_begin_tick = 0u;
        std::size_t record_trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t record_flags = 0u;
        std::uint64_t record_parent_id = 0u;
        std::uint64_t record_frame_id = 0u;
        std::uint64_t record_job_id = 0u;
        std::uint32_t record_thread_index = 0u;
        std::uint16_t record_thread_role = 0u;
        bool active = false;
        bool record_ended = false;
        bool submitted = false;
        bool inline_quality = false;
    };

    RecordHandle begin_record(Stream stream, SubmissionKind kind) noexcept {
        RecordHandle h{};
        auto *rec = active_accepting_recorder();
        if (rec == nullptr) {
            return h;
        }
        h.active = true;
        h.stream = stream;
        h.kind = kind;
        h.submission_id = next_submission_id();

        auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        h.saved_thread_sub_id = ctx.submission_id;
        h.record_parent_id = ctx.current_event_id;
        h.record_frame_id = ctx.frame_id;
        h.record_job_id = ctx.job_id;
        h.record_thread_index = ctx.thread_index;
        h.record_thread_role = ctx.thread_role;
        ctx.submission_id = h.submission_id;

        h.record_trace_slot = rec->reserve_slot();
        if (h.record_trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            h.record_recorder = rec;
            h.record_event_id = static_cast<std::uint64_t>(h.record_trace_slot) + 1u;
            h.record_begin_tick = rec->sample_host_tick(h.record_flags);
            ctx.current_event_id = h.record_event_id;
        }

        const bool want_gpu = gpu_timestamps_enabled();
        h.slot_index = tracker_.acquire_free_slot(
            static_cast<std::size_t>(stream), h.submission_id, h.record_frame_id, h.record_job_id,
            h.record_event_id != 0u ? h.record_event_id : h.record_parent_id, h.record_thread_index,
            h.record_thread_role, static_cast<std::uint16_t>(kind), want_gpu);
        if (want_gpu && h.slot_index == Tracker::kNoSlot) {
            h.record_flags |=
                cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::QueryPoolExhausted) |
                cc_mw3_re::frame_trace::to_mask(cc_mw3_re::frame_trace::SampleFlags::CoverageGap);
            emit_marker(MarkerReason::QueryPoolExhausted, static_cast<std::uint32_t>(stream),
                        h.record_flags, cc_mw3_re::frame_trace::EventStatus::Uncertain);
        }
        return h;
    }

    void on_cmd_began(RecordHandle &h, VkCommandBuffer cb) noexcept {
        if (!h.active || !gpu_timestamps_enabled() || h.slot_index == Tracker::kNoSlot ||
            cb == VK_NULL_HANDLE) {
            return;
        }
        auto *slot = tracker_.slot_at(static_cast<std::size_t>(h.stream), h.slot_index);
        if (slot == nullptr || !slot->has_gpu_queries) {
            return;
        }
        dispatch_.cmd_reset_query_pool(cb, query_pool_, slot->base_query,
                                       static_cast<std::uint32_t>(kQueriesPerSlot));
        dispatch_.cmd_write_timestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, query_pool_,
                                      slot->base_query + 0u);
        slot->begin_written = true;
    }

    void on_inline_quality_begin(RecordHandle &h, VkCommandBuffer cb) noexcept {
        if (!h.active) {
            return;
        }
        h.inline_quality = true;
        if (h.kind == SubmissionKind::Scene) {
            h.kind = SubmissionKind::SceneInlineQuality;
        }
        if (!gpu_timestamps_enabled() || h.slot_index == Tracker::kNoSlot || cb == VK_NULL_HANDLE) {
            return;
        }
        auto *slot = tracker_.slot_at(static_cast<std::size_t>(h.stream), h.slot_index);
        if (slot == nullptr || !slot->has_gpu_queries || !slot->begin_written) {
            return;
        }
        dispatch_.cmd_write_timestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, query_pool_,
                                      slot->base_query + 2u);
        slot->inline_begin_written = true;
        slot->sub_kind = static_cast<std::uint16_t>(h.kind);
    }

    void on_inline_quality_end(RecordHandle &h, VkCommandBuffer cb) noexcept {
        if (!h.active || !gpu_timestamps_enabled() || h.slot_index == Tracker::kNoSlot ||
            cb == VK_NULL_HANDLE) {
            return;
        }
        auto *slot = tracker_.slot_at(static_cast<std::size_t>(h.stream), h.slot_index);
        if (slot == nullptr || !slot->has_gpu_queries || !slot->inline_begin_written) {
            return;
        }
        dispatch_.cmd_write_timestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query_pool_,
                                      slot->base_query + 3u);
        slot->inline_end_written = true;
        slot->has_inline_quality = true;
    }

    void on_before_cmd_end(RecordHandle &h, VkCommandBuffer cb) noexcept {
        if (!h.active || !gpu_timestamps_enabled() || h.slot_index == Tracker::kNoSlot ||
            cb == VK_NULL_HANDLE) {
            return;
        }
        auto *slot = tracker_.slot_at(static_cast<std::size_t>(h.stream), h.slot_index);
        if (slot == nullptr || !slot->has_gpu_queries || !slot->begin_written) {
            return;
        }
        dispatch_.cmd_write_timestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query_pool_,
                                      slot->base_query + 1u);
        slot->end_written = true;
    }

    void on_cmd_ended(RecordHandle &h, VkResult result) noexcept {
        if (!h.active || h.record_ended) {
            return;
        }
        h.record_ended = true;
        finish_record_event(h, result,
                            result == VK_SUCCESS ? cc_mw3_re::frame_trace::EventStatus::Ok
                                                 : cc_mw3_re::frame_trace::EventStatus::Failed);
    }

    template <typename SubmitFn>
    VkResult submit(RecordHandle &h, SubmitFn &&submit_fn, bool editor_frame = false) noexcept {
        if (!h.active) {
            return submit_fn();
        }
        if (!h.record_ended) {
            on_cmd_ended(h, VK_SUCCESS);
        }
        if (gpu_timestamps_enabled() && h.slot_index != Tracker::kNoSlot &&
            has_calibrated_timestamps()) {
            sample_calibration(h.submission_id, CalibrationPhase::BeforeWindow);
        }

        auto *rec = active_accepting_recorder();
        std::size_t trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t flags = 0u;
        std::uint64_t begin_tick = 0u;
        if (rec != nullptr) {
            trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                begin_tick = rec->sample_host_tick(flags);
            }
        }

        const VkResult r = submit_fn();

        if (rec != nullptr && trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            if (r == VK_ERROR_DEVICE_LOST) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::DeviceLost);
            }
            const auto status = r == VK_SUCCESS ? cc_mw3_re::frame_trace::EventStatus::Ok
                                                : cc_mw3_re::frame_trace::EventStatus::Failed;
            const std::uint32_t aux0 =
                static_cast<std::uint32_t>(h.kind) |
                (static_cast<std::uint32_t>(h.stream) << 16u) |
                (editor_frame ? (1u << 24u) : 0u) |
                (h.inline_quality ? (1u << 25u) : 0u);
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanSubmit,
                               h.record_parent_id, h.record_frame_id, h.record_job_id,
                               h.submission_id, begin_tick, end_tick, h.record_thread_index,
                               h.record_thread_role, flags, aux0, static_cast<std::uint32_t>(r),
                               status);
        }

        h.submitted = true;
        if (h.slot_index != Tracker::kNoSlot) {
            tracker_.mark_submitted(static_cast<std::size_t>(h.stream), h.slot_index,
                                    r == VK_SUCCESS);
        }
        if (r != VK_SUCCESS) {
            emit_marker(MarkerReason::SubmitFailedInvalidated, static_cast<std::uint32_t>(r),
                        r == VK_ERROR_DEVICE_LOST
                            ? cc_mw3_re::frame_trace::to_mask(
                                  cc_mw3_re::frame_trace::SampleFlags::DeviceLost)
                            : 0u,
                        cc_mw3_re::frame_trace::EventStatus::Failed);
        }
        restore_thread_submission_context(h);
        return r;
    }

    // For external throw-on-error submit helpers (e.g. editor_submit).
    void on_external_submit_result(RecordHandle &h, VkResult result, bool editor_frame) noexcept {
        if (!h.active) {
            return;
        }
        if (!h.record_ended) {
            on_cmd_ended(h, VK_SUCCESS);
        }
        if (auto *rec = active_accepting_recorder(); rec != nullptr) {
            const std::size_t trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                std::uint32_t flags = 0u;
                const std::uint64_t tick = rec->sample_host_tick(flags);
                const std::uint32_t aux0 = static_cast<std::uint32_t>(h.kind) |
                                           (static_cast<std::uint32_t>(h.stream) << 16u) |
                                           (editor_frame ? (1u << 24u) : 0u) |
                                           (h.inline_quality ? (1u << 25u) : 0u);
                commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanSubmit,
                                   h.record_parent_id, h.record_frame_id, h.record_job_id,
                                   h.submission_id, tick, tick, h.record_thread_index,
                                   h.record_thread_role, flags, aux0,
                                   static_cast<std::uint32_t>(result),
                                   result == VK_SUCCESS
                                       ? cc_mw3_re::frame_trace::EventStatus::Ok
                                       : cc_mw3_re::frame_trace::EventStatus::Failed);
            }
        }
        h.submitted = true;
        if (h.slot_index != Tracker::kNoSlot) {
            tracker_.mark_submitted(static_cast<std::size_t>(h.stream), h.slot_index,
                                    result == VK_SUCCESS);
        }
        restore_thread_submission_context(h);
    }

    void abandon_record(RecordHandle &h) noexcept {
        if (!h.active) {
            return;
        }
        if (!h.record_ended) {
            h.record_ended = true;
            finish_record_event(h, VK_NOT_READY, cc_mw3_re::frame_trace::EventStatus::Cancelled);
        }
        if (!h.submitted && h.slot_index != Tracker::kNoSlot) {
            tracker_.abandon_recording(static_cast<std::size_t>(h.stream), h.slot_index);
            h.slot_index = Tracker::kNoSlot;
        }
        restore_thread_submission_context(h);
        h.active = false;
    }

    class ScopedRecord {
      public:
        ScopedRecord(VkFrameTrace &owner, Stream stream, SubmissionKind kind) noexcept
            : owner_(&owner), handle_(owner.begin_record(stream, kind)) {}

        ~ScopedRecord() noexcept {
            if (owner_ != nullptr && handle_.active && !handle_.submitted) {
                owner_->abandon_record(handle_);
            }
        }

        ScopedRecord(const ScopedRecord &) = delete;
        ScopedRecord &operator=(const ScopedRecord &) = delete;

        void on_cmd_began(VkCommandBuffer cb) noexcept { owner_->on_cmd_began(handle_, cb); }
        void on_inline_quality_begin(VkCommandBuffer cb) noexcept {
            owner_->on_inline_quality_begin(handle_, cb);
        }
        void on_inline_quality_end(VkCommandBuffer cb) noexcept {
            owner_->on_inline_quality_end(handle_, cb);
        }
        void on_before_cmd_end(VkCommandBuffer cb) noexcept {
            owner_->on_before_cmd_end(handle_, cb);
        }
        void on_cmd_ended(VkResult r) noexcept { owner_->on_cmd_ended(handle_, r); }

        template <typename SubmitFn>
        VkResult submit(SubmitFn &&fn, bool editor_frame = false) noexcept {
            return owner_->submit(handle_, static_cast<SubmitFn &&>(fn), editor_frame);
        }

        void on_external_submit_result(VkResult r, bool editor_frame) noexcept {
            owner_->on_external_submit_result(handle_, r, editor_frame);
        }

        std::uint64_t submission_id() const noexcept { return handle_.submission_id; }

      private:
        VkFrameTrace *owner_ = nullptr;
        RecordHandle handle_{};
    };
