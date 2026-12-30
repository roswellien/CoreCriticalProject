// Portable offline GPU-to-host timestamp calibration and wrap conversion math (C++17).
// Never assumes host and GPU clock epochs coincide; refuses ambiguous wraps, drift,
// missing calibration, and unsupported domains.
enum class ClockDomain : std::uint32_t {
    Unknown = 0u,
    Device = 1u,
    HostQpc = 2u,
    Unsupported = 3u,
};

enum class GpuTimeStatus : std::uint16_t {
    Ok = 0u,
    InvalidParameters = 1u,
    MissingCalibration = 2u,
    UnsupportedDomain = 3u,
    NonMonotonicHost = 4u,
    AmbiguousWrap = 5u,
    ExcessiveDrift = 6u,
    OutOfBracket = 7u,
};

struct CalibratedClockSample {
    std::uint64_t device_tick = 0u;
    std::uint64_t host_tick = 0u;
    std::uint64_t max_deviation_ns = 0u;
    ClockDomain device_domain = ClockDomain::Unknown;
    ClockDomain host_domain = ClockDomain::Unknown;
    bool valid = false;
};

struct GpuTimestampConfig {
    std::uint32_t timestamp_valid_bits = 0u;
    double timestamp_period_ns = 0.0;
    std::uint64_t host_frequency_hz = 0u;
    double max_relative_drift = 0.05;
};

struct GpuIntervalConversion {
    GpuTimeStatus status = GpuTimeStatus::InvalidParameters;
    bool valid = false;
    bool wrapped = false;
    std::uint64_t gpu_delta_ticks = 0u;
    double gpu_duration_ns = 0.0;
    double begin_host_ns_offset = 0.0;
    double end_host_ns_offset = 0.0;
    double alignment_residual_ns = 0.0;
    double uncertainty_bound_ns = 0.0;
};

inline constexpr std::uint64_t gpu_timestamp_mask(std::uint32_t valid_bits) noexcept {
    if (valid_bits == 0u || valid_bits > 64u) {
        return 0u;
    }
    if (valid_bits == 64u) {
        return ~std::uint64_t{0};
    }
    return (std::uint64_t{1} << valid_bits) - 1u;
}

inline bool gpu_tick_delta_masked(std::uint64_t begin_raw, std::uint64_t end_raw,
                                  std::uint32_t valid_bits, std::uint64_t *out_delta,
                                  bool *out_wrapped = nullptr) noexcept {
    if (out_delta == nullptr || valid_bits == 0u || valid_bits > 64u) {
        return false;
    }
    const std::uint64_t mask = gpu_timestamp_mask(valid_bits);
    const std::uint64_t b = begin_raw & mask;
    const std::uint64_t e = end_raw & mask;
    const bool wrapped = e < b;
    *out_delta = (e - b) & mask;
    if (out_wrapped != nullptr) {
        *out_wrapped = wrapped;
    }
    return true;
}

inline GpuIntervalConversion convert_gpu_interval_offline(const GpuTimestampConfig &cfg,
                                                          const CalibratedClockSample &cal_before,
                                                          const CalibratedClockSample &cal_after,
                                                          std::uint64_t gpu_begin_raw,
                                                          std::uint64_t gpu_end_raw) noexcept {
    GpuIntervalConversion out{};
    if (cfg.timestamp_valid_bits == 0u || cfg.timestamp_valid_bits > 64u ||
        !std::isfinite(cfg.timestamp_period_ns) || !(cfg.timestamp_period_ns > 0.0) ||
        cfg.host_frequency_hz == 0u || !std::isfinite(cfg.max_relative_drift) ||
        cfg.max_relative_drift < 0.0) {
        out.status = GpuTimeStatus::InvalidParameters;
        return out;
    }
    if (!cal_before.valid || !cal_after.valid) {
        out.status = GpuTimeStatus::MissingCalibration;
        return out;
    }
    if (cal_before.device_domain != ClockDomain::Device ||
        cal_after.device_domain != ClockDomain::Device ||
        cal_before.host_domain != ClockDomain::HostQpc ||
        cal_after.host_domain != ClockDomain::HostQpc) {
        out.status = GpuTimeStatus::UnsupportedDomain;
        return out;
    }
    if (cal_after.host_tick <= cal_before.host_tick) {
        out.status = GpuTimeStatus::NonMonotonicHost;
        return out;
    }

    const std::uint64_t host_window_ticks = cal_after.host_tick - cal_before.host_tick;
    const double host_tick_ns = 1e9 / static_cast<double>(cfg.host_frequency_hz);
    const double host_window_ns = static_cast<double>(host_window_ticks) * host_tick_ns;
    const double cal_dev_ns = static_cast<double>(cal_before.max_deviation_ns) +
                              static_cast<double>(cal_after.max_deviation_ns);
    const double counter_period_ns =
        std::ldexp(1.0, static_cast<int>(cfg.timestamp_valid_bits)) * cfg.timestamp_period_ns;

    // Refuse windows that reach half a counter wrap period (ambiguous wrap count).
    if (!std::isfinite(host_window_ns) || !std::isfinite(counter_period_ns) ||
        host_window_ns + cal_dev_ns >= 0.5 * counter_period_ns) {
        out.status = GpuTimeStatus::AmbiguousWrap;
        return out;
    }

    const std::uint64_t mask = gpu_timestamp_mask(cfg.timestamp_valid_bits);
    const std::uint64_t half_range =
        cfg.timestamp_valid_bits == 64u ? (std::uint64_t{1} << 63)
                                        : (std::uint64_t{1} << (cfg.timestamp_valid_bits - 1u));
    const std::uint64_t dev0 = cal_before.device_tick & mask;
    const std::uint64_t dev1 = cal_after.device_tick & mask;
    const bool window_wrapped = dev1 < dev0;
    const std::uint64_t dev_window_ticks = (dev1 - dev0) & mask;
    const double dev_window_ns = static_cast<double>(dev_window_ticks) * cfg.timestamp_period_ns;

    const double residual_ns = dev_window_ns - host_window_ns;
    const double abs_residual_ns = residual_ns < 0.0 ? -residual_ns : residual_ns;
    const double allowed_slack_ns = cal_dev_ns + cfg.max_relative_drift * host_window_ns +
                                    cfg.timestamp_period_ns + host_tick_ns;
    out.alignment_residual_ns = residual_ns;
    out.uncertainty_bound_ns = cal_dev_ns + abs_residual_ns + cfg.timestamp_period_ns + host_tick_ns;

    if (dev_window_ticks == 0u || dev_window_ticks >= half_range ||
        abs_residual_ns > allowed_slack_ns) {
        out.status = GpuTimeStatus::ExcessiveDrift;
        return out;
    }

    const auto locate_in_bracket = [&](std::uint64_t raw, double &out_signed_ns) noexcept -> bool {
        const std::uint64_t t = raw & mask;
        const std::uint64_t fwd = (t - dev0) & mask;
        if (fwd <= dev_window_ticks) {
            out_signed_ns = static_cast<double>(fwd) * cfg.timestamp_period_ns;
            return true;
        }
        const std::uint64_t bwd = (dev0 - t) & mask;
        if (bwd < half_range &&
            static_cast<double>(bwd) * cfg.timestamp_period_ns <=
                static_cast<double>(cal_before.max_deviation_ns) + cfg.timestamp_period_ns) {
            out_signed_ns = -static_cast<double>(bwd) * cfg.timestamp_period_ns;
            return true;
        }
        if (fwd < half_range &&
            static_cast<double>(fwd - dev_window_ticks) * cfg.timestamp_period_ns <=
                static_cast<double>(cal_after.max_deviation_ns) + cfg.timestamp_period_ns) {
            out_signed_ns = static_cast<double>(fwd) * cfg.timestamp_period_ns;
            return true;
        }
        return false;
    };

    double begin_dev_ns = 0.0;
    double end_dev_ns = 0.0;
    if (!locate_in_bracket(gpu_begin_raw, begin_dev_ns) ||
        !locate_in_bracket(gpu_end_raw, end_dev_ns)) {
        out.status = GpuTimeStatus::OutOfBracket;
        return out;
    }

    std::uint64_t interval_ticks = 0u;
    bool interval_wrapped = false;
    gpu_tick_delta_masked(gpu_begin_raw, gpu_end_raw, cfg.timestamp_valid_bits, &interval_ticks,
                          &interval_wrapped);
    if (interval_ticks >= half_range || end_dev_ns < begin_dev_ns) {
        out.status = GpuTimeStatus::AmbiguousWrap;
        return out;
    }

    const double scale = host_window_ns / dev_window_ns;
    out.wrapped = window_wrapped || interval_wrapped;
    out.gpu_delta_ticks = interval_ticks;
    out.gpu_duration_ns = static_cast<double>(interval_ticks) * cfg.timestamp_period_ns;
    out.begin_host_ns_offset = begin_dev_ns * scale;
    out.end_host_ns_offset = end_dev_ns * scale;
    out.status = GpuTimeStatus::Ok;
    out.valid = true;
    return out;
}

// Portable bounded disjoint GPU timestamp slot tracker (C++17, zero dynamic allocation).
// Shared by vk_frame_trace.hpp and tested directly in test_render_worker.cpp.
enum class QuerySlotState : std::uint8_t {
    Free = 0u,
    Recording = 1u,
    Submitted = 2u,
    Poisoned = 3u,
};

struct PendingQuerySlot {
    QuerySlotState state = QuerySlotState::Free;
    std::uint32_t base_query = 0u;
    std::uint32_t fence_generation = 0u;
    std::uint64_t submission_id = 0u;
    std::uint64_t frame_id = 0u;
    std::uint64_t job_id = 0u;
    std::uint64_t parent_event_id = 0u;
    std::uint32_t origin_thread_index = 0u;
    std::uint16_t origin_thread_role = 0u;
    std::uint16_t sub_kind = 0u;
    bool has_gpu_queries = false;
    bool has_inline_quality = false;
    bool begin_written = false;
    bool end_written = false;
    bool inline_begin_written = false;
    bool inline_end_written = false;
};

template <std::size_t Streams, std::size_t SlotsPerStream, std::size_t QueriesPerSlot>
class BoundedQueryTracker {
  public:
    static constexpr std::size_t kStreams = Streams;
    static constexpr std::size_t kSlotsPerStream = SlotsPerStream;
    static constexpr std::size_t kQueriesPerSlot = QueriesPerSlot;
    static constexpr std::size_t kTotalQueries = Streams * SlotsPerStream * QueriesPerSlot;
    static constexpr std::size_t kNoSlot = ~std::size_t{0};

    BoundedQueryTracker() noexcept { reset_all(); }

    void reset_all() noexcept {
        for (std::size_t s = 0u; s < Streams; ++s) {
            fence_generation_[s] = 0u;
            last_pending_submission_[s] = 0u;
            for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
                slots_[s][i] = PendingQuerySlot{};
                slots_[s][i].base_query =
                    static_cast<std::uint32_t>((s * SlotsPerStream + i) * QueriesPerSlot);
            }
        }
    }

    std::size_t acquire_free_slot(std::size_t stream, std::uint64_t submission_id,
                                  std::uint64_t frame_id, std::uint64_t job_id,
                                  std::uint64_t parent_event_id, std::uint32_t thread_index,
                                  std::uint16_t thread_role, std::uint16_t sub_kind,
                                  bool enable_gpu_queries) noexcept {
        if (stream >= Streams) {
            return kNoSlot;
        }
        for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
            PendingQuerySlot &slot = slots_[stream][i];
            if (slot.state == QuerySlotState::Free) {
                const std::uint32_t base = slot.base_query;
                slot = PendingQuerySlot{};
                slot.base_query = base;
                slot.state = QuerySlotState::Recording;
                slot.fence_generation = ++fence_generation_[stream];
                slot.submission_id = submission_id;
                slot.frame_id = frame_id;
                slot.job_id = job_id;
                slot.parent_event_id = parent_event_id;
                slot.origin_thread_index = thread_index;
                slot.origin_thread_role = thread_role;
                slot.sub_kind = sub_kind;
                slot.has_gpu_queries = enable_gpu_queries;
                return i;
            }
        }
        return kNoSlot;
    }

    PendingQuerySlot *slot_at(std::size_t stream, std::size_t index) noexcept {
        if (stream >= Streams || index >= SlotsPerStream) {
            return nullptr;
        }
        return &slots_[stream][index];
    }

    const PendingQuerySlot *slot_at(std::size_t stream, std::size_t index) const noexcept {
        if (stream >= Streams || index >= SlotsPerStream) {
            return nullptr;
        }
        return &slots_[stream][index];
    }

    void abandon_recording(std::size_t stream, std::size_t index) noexcept {
        PendingQuerySlot *slot = slot_at(stream, index);
        if (slot != nullptr && slot->state == QuerySlotState::Recording) {
            const std::uint32_t base = slot->base_query;
            *slot = PendingQuerySlot{};
            slot->base_query = base;
            slot->state = QuerySlotState::Free;
        }
    }

    void mark_submitted(std::size_t stream, std::size_t index, bool submit_ok) noexcept {
        PendingQuerySlot *slot = slot_at(stream, index);
        if (slot == nullptr || slot->state != QuerySlotState::Recording) {
            return;
        }
        if (submit_ok) {
            slot->state = QuerySlotState::Submitted;
            last_pending_submission_[stream] = slot->submission_id;
        } else {
            // Failed submit: GPU consumption state is unknown, never read or recycle.
            slot->state = QuerySlotState::Poisoned;
        }
    }

    std::uint64_t pending_submission_id(std::size_t stream) const noexcept {
        if (stream >= Streams) {
            return 0u;
        }
        return last_pending_submission_[stream];
    }

    std::uint64_t latest_pending_submission_id() const noexcept {
        std::uint64_t latest = 0u;
        for (std::size_t s = 0u; s < Streams; ++s) {
            if (last_pending_submission_[s] > latest) {
                latest = last_pending_submission_[s];
            }
        }
        return latest;
    }

    bool has_submitted_gpu_queries(std::size_t stream) const noexcept {
        if (stream >= Streams) {
            return false;
        }
        for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
            const PendingQuerySlot &slot = slots_[stream][i];
            if (slot.state == QuerySlotState::Submitted && slot.has_gpu_queries &&
                slot.begin_written && slot.end_written) {
                return true;
            }
        }
        return false;
    }

    // Retire submitted slots on a stream ONLY after a proven successful wait or idle.
    // Invokes consumer(const PendingQuerySlot&) for each retired slot before marking it Free.
    template <typename ConsumerFn>
    std::size_t retire_stream_on_success(std::size_t stream, ConsumerFn &&consumer) noexcept {
        if (stream >= Streams) {
            return 0u;
        }
        std::size_t retired = 0u;
        for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
            PendingQuerySlot &slot = slots_[stream][i];
            if (slot.state == QuerySlotState::Submitted) {
                consumer(slot);
                const std::uint32_t base = slot.base_query;
                slot = PendingQuerySlot{};
                slot.base_query = base;
                slot.state = QuerySlotState::Free;
                ++retired;
            }
        }
        last_pending_submission_[stream] = 0u;
        return retired;
    }

    // Invalidate submitted slots on a failed wait or failed device idle.
    // Never reads queries and never recycles the slots (marks them Poisoned).
    template <typename InvalidatorFn>
    std::size_t poison_stream_on_failure(std::size_t stream, InvalidatorFn &&invalidator) noexcept {
        if (stream >= Streams) {
            return 0u;
        }
        std::size_t poisoned = 0u;
        for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
            PendingQuerySlot &slot = slots_[stream][i];
            if (slot.state == QuerySlotState::Submitted) {
                invalidator(slot);
                slot.state = QuerySlotState::Poisoned;
                ++poisoned;
            }
        }
        last_pending_submission_[stream] = 0u;
        return poisoned;
    }

    std::size_t count_state(std::size_t stream, QuerySlotState state) const noexcept {
        if (stream >= Streams) {
            return 0u;
        }
        std::size_t count = 0u;
        for (std::size_t i = 0u; i < SlotsPerStream; ++i) {
            if (slots_[stream][i].state == state) {
                ++count;
            }
        }
        return count;
    }

  private:
    PendingQuerySlot slots_[Streams][SlotsPerStream]{};
    std::uint32_t fence_generation_[Streams]{};
    std::uint64_t last_pending_submission_[Streams]{};
};
