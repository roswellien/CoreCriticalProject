#pragma once

#include "platform/frame_trace.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vulkan/vulkan_core.h>

namespace mw34::vkscene::trace {

// ============================================================================
// Vulkan Frame Trace Event Encodings (cc_mw3_re::frame_trace::TraceRecord)
// ============================================================================
// All records use the fixed 96-byte cc_mw3_re::frame_trace::TraceRecord layout.
// No dynamic allocations occur on hot recording, submit, acquire, wait, or
// present paths. No extra Vulkan waits or drains are ever introduced.
//
// 1. EventKind::VulkanRecord (TickUnit::HostTicks)
//    CPU span around command buffer recording (begin..end).
//    - submission_id: monotonic process-wide ID (unique across renderer
//      instances/resets within a trace) assigned BEFORE recording.
//    - aux0: bits 0..15  = SubmissionKind
//            bits 16..23 = Stream (0 = Scene/Quality/Aux, 1 = Present)
//            bits 24..31 = query slot index (0xFF if no GPU query slot)
//    - aux1: static_cast<uint32_t>(VkResult) from begin/end.
//    - status: Ok, Failed, or Cancelled (abandoned before submit).
//
// 2. EventKind::VulkanSubmit (TickUnit::HostTicks)
//    CPU span around vkQueueSubmit (or editor_submit).
//    - submission_id: submission ID assigned before recording.
//    - aux0: bits 0..15  = SubmissionKind
//            bits 16..23 = Stream (0 = Scene/Quality/Aux, 1 = Present)
//            bit  24     = 1 if editor_frame submission
//            bit  25     = 1 if bundled inline quality (FXAA) was recorded
//    - aux1: static_cast<uint32_t>(VkResult) returned by vkQueueSubmit.
//
// 3. EventKind::VulkanSubmit (TickUnit::GpuTicks)
//    Deferred GPU execution timestamp range collected AFTER the matching
//    existing successful fence wait or successful vkDeviceWaitIdle.
//    - frame_id, job_id, submission_id, parent_id, thread_index, thread_role:
//      retained from the originating submission context (not the waiter).
//    - begin_tick / end_tick: raw GPU timestamps from vkGetQueryPoolResults
//      read with VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT.
//    - aux0: bits 0..15  = GpuRangeKind (Scene=1, InlineQuality=2,
//                          SeparateQuality=3, PresentResident=4,
//                          PresentUpload=5, Aux=6)
//            bits 16..31 = queue timestampValidBits (1..64)
//    - aux1: IEEE-754 uint32_t bit representation of timestampPeriod (ns/tick).
//    - flags: GpuTimestampUnavailable|Uncertain if availability==0 or read
//      failed; CalibrationMissing if calibrated timestamps are unavailable.
//
// 4. EventKind::VulkanWait (TickUnit::HostTicks)
//    CPU span around ONLY the actual wait call (vkWaitForFences,
//    vkDeviceWaitIdle, editor_wait_present), distinct from query collection
//    and cleanup.
//    - submission_id: prior submission ID that owns this wait.
//    - aux0: WaitKind (see enum below).
//    - aux1: static_cast<uint32_t>(VkResult) returned by the wait call.
//
// 5. EventKind::VulkanAcquire (TickUnit::HostTicks)
//    CPU span around each vkAcquireNextImageKHR attempt (including retries).
//    - aux0: bits 0..7   = attempt index (0 = initial, 1 = retry)
//            bits 8..15  = PresentPath (1 = UploadWsi, 2 = ResidentWsi)
//            bits 16..31 = acquired swapchain image index
//    - aux1: static_cast<uint32_t>(VkResult).
//    - flags: Suboptimal set when VkResult == VK_SUBOPTIMAL_KHR.
//
// 6. EventKind::VulkanPresent (TickUnit::HostTicks)
//    CPU span around vkQueuePresentKHR or dxgi.present().
//    - submission_id: present submission ID just submitted.
//    - aux0: bits 0..15  = PresentPath (1 = UploadWsi, 2 = ResidentWsi,
//                          3 = UploadDxgi, 4 = ResidentDxgi)
//            bits 16..31 = swapchain image index (0 for DXGI)
//    - aux1: static_cast<uint32_t>(VkResult) (0/1 for DXGI bool).
//
// 7. EventKind::ClockCalibration (TickUnit::GpuTicks)
//    Calibrated host QPC + GPU device timestamp pair bracketing GPU windows.
//    - submission_id: associated submission ID (0 for session boundary).
//    - begin_tick: raw host QPC tick.
//    - end_tick: raw GPU device tick.
//    - thread_kernel_delta: maxDeviation in nanoseconds (uint64_t).
//    - aux0: bits 0..15  = queue timestampValidBits
//            bits 16..31 = CalibrationPhase (1=BeforeWindow, 2=AfterWindow,
//                          3=SessionStart, 4=SessionEnd)
//    - aux1: IEEE-754 uint32_t bit representation of timestampPeriod (ns/tick).
//
// 8. EventKind::Scope (TickUnit::HostTicks)
//    Auxiliary renderer scopes (aux0 >= 0x1000 to avoid render_worker.hpp tags):
//    - 0x1001: prepare_canvas_textures() (includes settle sync stall)
//    - 0x1002: query collection (post-wait, separate from VulkanWait)
//    - 0x1003..0x1009: auxiliary GPU work (preload, readback, capture, dump,
//      init upload, tiled probe, texture readback).
//
// 9. EventKind::Marker (TickUnit::HostTicks)
//    Diagnostic markers for capability disablement, pool allocation failure,
//    calibration unavailability, failed waits/submits, and coverage gaps.
//    - aux0: MarkerReason
//    - aux1: static_cast<uint32_t>(VkResult) or detail code.
// ============================================================================

enum class Stream : std::uint8_t {
    Scene = 0u,
    Present = 1u,
    SceneBatch = 2u,
};

enum class SubmissionKind : std::uint16_t {
    Unknown = 0u,
    Scene = 1u,
    SceneInlineQuality = 2u,
    SeparateQuality = 3u,
    PresentResident = 4u,
    PresentUpload = 5u,
    AuxInit = 6u,
    AuxPreload = 7u,
    AuxReadback = 8u,
    AuxCaptureRgb = 9u,
    AuxCaptureBgra = 10u,
    AuxDumpFullres = 11u,
    AuxTiledProbe = 12u,
    AuxTextureReadback = 13u,
    AuxReconstruction = 14u,
    AuxWorldTransfer = 15u,
    AuxZoomDepthCopy = 16u,
    AuxLensFlare = 17u,
    AuxSkinProbe = 18u,
    AuxZoomBackdropCopy = 19u,
    AuxMenuRipple = 20u,
};

enum class GpuRangeKind : std::uint16_t {
    Unknown = 0u,
    Scene = 1u,
    InlineQuality = 2u,
    SeparateQuality = 3u,
    PresentResident = 4u,
    PresentUpload = 5u,
    Aux = 6u,
};

enum class WaitKind : std::uint32_t {
    SceneFenceSettle = 1u,
    SceneFenceReadback = 2u,
    PresentFence = 3u,
    PresentFenceSuboptimal = 4u,
    PresentFenceStrictReadback = 5u,
    EditorPresentWait = 6u,
    DeviceWaitIdleShutdown = 7u,
    DeviceWaitIdleDropSwapchain = 8u,
    DeviceWaitIdleTargetResize = 9u,
    DeviceWaitIdlePresentSource = 10u,
    AuxFenceWait = 11u,
};

enum class PresentPath : std::uint16_t {
    UploadWsi = 1u,
    ResidentWsi = 2u,
    UploadDxgi = 3u,
    ResidentDxgi = 4u,
};

enum class CalibrationPhase : std::uint16_t {
    BeforeWindow = 1u,
    AfterWindow = 2u,
    SessionStart = 3u,
    SessionEnd = 4u,
};

enum class MarkerReason : std::uint32_t {
    GpuTimestampsDisabledCapability = 1u,
    GpuTimestampsDisabledPoolAlloc = 2u,
    CalibrationUnavailable = 3u,
    CalibrationReadFailed = 4u,
    WaitFailedInvalidated = 5u,
    SubmitFailedInvalidated = 6u,
    QueryPoolExhausted = 7u,
    DeviceIdleFailedInvalidated = 8u,
    CalibratedExtRetryDropped = 9u,
};

inline constexpr std::uint32_t kVkScopePrepareCanvasTextures = 0x1001u;
inline constexpr std::uint32_t kVkScopeQueryCollect = 0x1002u;
inline constexpr std::uint32_t kVkScopeAuxPreload = 0x1003u;
inline constexpr std::uint32_t kVkScopeAuxReadback = 0x1004u;
inline constexpr std::uint32_t kVkScopeAuxCapture = 0x1005u;
inline constexpr std::uint32_t kVkScopeAuxDump = 0x1006u;
inline constexpr std::uint32_t kVkScopeAuxInit = 0x1007u;
inline constexpr std::uint32_t kVkScopeAuxTiledProbe = 0x1008u;
inline constexpr std::uint32_t kVkScopeAuxTextureReadback = 0x1009u;

inline constexpr GpuRangeKind gpu_range_for_submission(SubmissionKind kind) noexcept {
    switch (kind) {
    case SubmissionKind::Scene:
    case SubmissionKind::SceneInlineQuality:
        return GpuRangeKind::Scene;
    case SubmissionKind::SeparateQuality:
        return GpuRangeKind::SeparateQuality;
    case SubmissionKind::PresentResident:
        return GpuRangeKind::PresentResident;
    case SubmissionKind::PresentUpload:
        return GpuRangeKind::PresentUpload;
    case SubmissionKind::AuxInit:
    case SubmissionKind::AuxPreload:
    case SubmissionKind::AuxReadback:
    case SubmissionKind::AuxCaptureRgb:
    case SubmissionKind::AuxCaptureBgra:
    case SubmissionKind::AuxDumpFullres:
    case SubmissionKind::AuxTiledProbe:
    case SubmissionKind::AuxTextureReadback:
    case SubmissionKind::AuxReconstruction:
    case SubmissionKind::AuxWorldTransfer:
    case SubmissionKind::AuxZoomDepthCopy:
    case SubmissionKind::AuxLensFlare:
    case SubmissionKind::AuxSkinProbe:
    case SubmissionKind::AuxZoomBackdropCopy:
    case SubmissionKind::AuxMenuRipple:
        return GpuRangeKind::Aux;
    default:
        return GpuRangeKind::Unknown;
    }
}

inline std::uint32_t float_to_u32_bits(float v) noexcept {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

class VkFrameTrace {
  public:
    static constexpr std::size_t kStreams = 3u;
    static constexpr std::size_t kSlotsPerStream = 4u;
    static constexpr std::size_t kQueriesPerSlot = 4u;
    using Tracker = cc_mw3_re::frame_trace::BoundedQueryTracker<kStreams, kSlotsPerStream,
                                                                kQueriesPerSlot>;

    struct Dispatch {
        PFN_vkCreateQueryPool create_query_pool{};
        PFN_vkDestroyQueryPool destroy_query_pool{};
        PFN_vkGetQueryPoolResults get_query_pool_results{};
        PFN_vkCmdResetQueryPool cmd_reset_query_pool{};
        PFN_vkCmdWriteTimestamp cmd_write_timestamp{};
    };

    enum class CalibratedVariant : std::uint8_t {
        None = 0u,
        Khr = 1u,
        Ext = 2u,
    };

    VkFrameTrace() noexcept = default;
    ~VkFrameTrace() noexcept = default;
    VkFrameTrace(const VkFrameTrace &) = delete;
    VkFrameTrace &operator=(const VkFrameTrace &) = delete;

#include "vk_frame_trace_recording.inc"

    // Wrap ONLY the actual vkWaitForFences call. Never reads queries on failure,
    // never recycles failed slots, and never swallows the VkResult.
    template <typename WaitFn>
    VkResult wait_fence(Stream stream, WaitKind kind, WaitFn &&wait_fn) noexcept {
        auto *rec = active_accepting_recorder();
        const std::uint64_t owner_sub =
            tracker_.pending_submission_id(static_cast<std::size_t>(stream));
        std::size_t trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t flags = 0u;
        std::uint64_t begin_tick = 0u;
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (rec != nullptr) {
            trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                begin_tick = rec->sample_host_tick(flags);
            }
        }

        const VkResult r = wait_fn();

        if (rec != nullptr && trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            if (r == VK_ERROR_DEVICE_LOST) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::DeviceLost);
            }
            if (kind == WaitKind::SceneFenceSettle && owner_sub == 0u) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                             cc_mw3_re::frame_trace::SampleFlags::CoverageGap) |
                         cc_mw3_re::frame_trace::to_mask(
                             cc_mw3_re::frame_trace::SampleFlags::Uncertain);
            }
            const auto status = r == VK_SUCCESS
                                    ? cc_mw3_re::frame_trace::EventStatus::Ok
                                    : (r == VK_TIMEOUT
                                           ? cc_mw3_re::frame_trace::EventStatus::TimedOut
                                           : cc_mw3_re::frame_trace::EventStatus::Failed);
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanWait,
                               ctx.current_event_id, ctx.frame_id, ctx.job_id, owner_sub,
                               begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags,
                               static_cast<std::uint32_t>(kind), static_cast<std::uint32_t>(r),
                               status);
        }

        if (r != VK_SUCCESS) {
            invalidate_stream(stream, r, MarkerReason::WaitFailedInvalidated);
        }
        return r;
    }

    // Collect GPU timestamps for a stream ONLY after a proven successful fence wait.
    void collect_completed(Stream stream) noexcept {
        const std::size_t s = static_cast<std::size_t>(stream);
        const bool has_gpu = gpu_timestamps_enabled() && tracker_.has_submitted_gpu_queries(s);
        if (has_gpu && has_calibrated_timestamps()) {
            sample_calibration(tracker_.pending_submission_id(s), CalibrationPhase::AfterWindow);
        }
        auto *rec = active_accepting_recorder();
        tracker_.retire_stream_on_success(s, [&](const cc_mw3_re::frame_trace::PendingQuerySlot &slot) noexcept {
            if (!slot.has_gpu_queries || !slot.begin_written || !slot.end_written ||
                !gpu_timestamps_enabled() || rec == nullptr) {
                return;
            }
            const bool read_inline =
                slot.has_inline_quality && slot.inline_begin_written && slot.inline_end_written;
            const std::uint32_t query_count = read_inline ? 4u : 2u;
            std::uint64_t results[4 * 2]{};
            const VkResult qr = dispatch_.get_query_pool_results(
                device_, query_pool_, slot.base_query, query_count, sizeof(results), results,
                2u * sizeof(std::uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

            const std::uint32_t base_flags =
                has_calibrated_timestamps()
                    ? 0u
                    : cc_mw3_re::frame_trace::to_mask(
                          cc_mw3_re::frame_trace::SampleFlags::CalibrationMissing);

            const auto emit_range = [&](GpuRangeKind range_kind, std::uint32_t idx0,
                                        std::uint32_t idx1) noexcept {
                const bool avail = (qr == VK_SUCCESS) && (results[idx0 * 2u + 1u] != 0u) &&
                                   (results[idx1 * 2u + 1u] != 0u);
                std::uint32_t rflags = base_flags;
                auto status = cc_mw3_re::frame_trace::EventStatus::Ok;
                if (!avail) {
                    rflags |= cc_mw3_re::frame_trace::to_mask(
                                  cc_mw3_re::frame_trace::SampleFlags::GpuTimestampUnavailable) |
                              cc_mw3_re::frame_trace::to_mask(
                                  cc_mw3_re::frame_trace::SampleFlags::Uncertain);
                    status = cc_mw3_re::frame_trace::EventStatus::Uncertain;
                }
                const std::size_t out_slot = rec->reserve_slot();
                if (out_slot == cc_mw3_re::frame_trace::kInvalidSlot) {
                    return;
                }
                cc_mw3_re::frame_trace::TraceRecord tr{};
                tr.event_id = static_cast<std::uint64_t>(out_slot) + 1u;
                tr.parent_id = slot.parent_event_id;
                tr.frame_id = slot.frame_id;
                tr.job_id = slot.job_id;
                tr.submission_id = slot.submission_id;
                tr.begin_tick = avail ? results[idx0 * 2u] : 0u;
                tr.end_tick = avail ? results[idx1 * 2u] : 0u;
                tr.thread_index = slot.origin_thread_index;
                tr.flags = rflags;
                tr.aux0 = static_cast<std::uint32_t>(range_kind) |
                          (static_cast<std::uint32_t>(timestamp_valid_bits_) << 16u);
                tr.aux1 = timestamp_period_bits_;
                tr.kind = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::EventKind::VulkanSubmit);
                tr.thread_role = slot.origin_thread_role;
                tr.status = static_cast<std::uint16_t>(status);
                tr.unit = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::TickUnit::GpuTicks);
                rec->commit_slot(out_slot, tr);
            };

            emit_range(gpu_range_for_submission(static_cast<SubmissionKind>(slot.sub_kind)), 0u,
                       1u);
            if (read_inline) {
                emit_range(GpuRangeKind::InlineQuality, 2u, 3u);
            }
        });
    }

    void invalidate_stream(Stream stream, VkResult error,
                           MarkerReason reason = MarkerReason::WaitFailedInvalidated) noexcept {
        const std::size_t s = static_cast<std::size_t>(stream);
        auto *rec = active_accepting_recorder();
        const std::uint32_t err_flags =
            cc_mw3_re::frame_trace::to_mask(
                cc_mw3_re::frame_trace::SampleFlags::GpuTimestampUnavailable) |
            (error == VK_ERROR_DEVICE_LOST
                 ? cc_mw3_re::frame_trace::to_mask(cc_mw3_re::frame_trace::SampleFlags::DeviceLost)
                 : 0u);
        const std::size_t poisoned = tracker_.poison_stream_on_failure(
            s, [&](const cc_mw3_re::frame_trace::PendingQuerySlot &slot) noexcept {
                if (rec == nullptr) {
                    return;
                }
                const std::size_t out_slot = rec->reserve_slot();
                if (out_slot == cc_mw3_re::frame_trace::kInvalidSlot) {
                    return;
                }
                cc_mw3_re::frame_trace::TraceRecord tr{};
                tr.event_id = static_cast<std::uint64_t>(out_slot) + 1u;
                tr.parent_id = slot.parent_event_id;
                tr.frame_id = slot.frame_id;
                tr.job_id = slot.job_id;
                tr.submission_id = slot.submission_id;
                tr.thread_index = slot.origin_thread_index;
                tr.flags = err_flags;
                tr.aux0 = static_cast<std::uint32_t>(
                              gpu_range_for_submission(static_cast<SubmissionKind>(slot.sub_kind))) |
                          (static_cast<std::uint32_t>(timestamp_valid_bits_) << 16u);
                tr.aux1 = static_cast<std::uint32_t>(error);
                tr.kind = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::EventKind::VulkanSubmit);
                tr.thread_role = slot.origin_thread_role;
                tr.status = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::EventStatus::Invalid);
                tr.unit = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::TickUnit::GpuTicks);
                rec->commit_slot(out_slot, tr);
            });
        if (poisoned > 0u) {
            emit_marker(reason, static_cast<std::uint32_t>(error), err_flags,
                        cc_mw3_re::frame_trace::EventStatus::Failed);
        }
    }

    // Retain the result of existing vkDeviceWaitIdle calls for trace retirement.
    // A discarded or failed result is NEVER treated as proof of completion.
    template <typename IdleFn>
    VkResult wait_device_idle(WaitKind kind, IdleFn &&idle_fn) noexcept {
        auto *rec = active_accepting_recorder();
        const std::uint64_t owner_sub = tracker_.latest_pending_submission_id();
        std::size_t trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t flags = 0u;
        std::uint64_t begin_tick = 0u;
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (rec != nullptr) {
            trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                begin_tick = rec->sample_host_tick(flags);
            }
        }

        const VkResult r = idle_fn();

        if (rec != nullptr && trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            if (r == VK_ERROR_DEVICE_LOST) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::DeviceLost);
            }
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanWait,
                               ctx.current_event_id, ctx.frame_id, ctx.job_id, owner_sub,
                               begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags,
                               static_cast<std::uint32_t>(kind), static_cast<std::uint32_t>(r),
                               r == VK_SUCCESS ? cc_mw3_re::frame_trace::EventStatus::Ok
                                               : cc_mw3_re::frame_trace::EventStatus::Failed);
        }

        if (r == VK_SUCCESS) {
            collect_completed(Stream::Scene);
            collect_completed(Stream::SceneBatch);
            collect_completed(Stream::Present);
        } else {
            invalidate_stream(Stream::Scene, r, MarkerReason::DeviceIdleFailedInvalidated);
            invalidate_stream(Stream::SceneBatch, r, MarkerReason::DeviceIdleFailedInvalidated);
            invalidate_stream(Stream::Present, r, MarkerReason::DeviceIdleFailedInvalidated);
        }
        return r;
    }

    template <typename AcquireFn>
    VkResult acquire_next_image(PresentPath path, std::uint32_t attempt_index,
                                unsigned *out_image_index, AcquireFn &&acquire_fn) noexcept {
        auto *rec = active_accepting_recorder();
        std::size_t trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t flags = 0u;
        std::uint64_t begin_tick = 0u;
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (rec != nullptr) {
            trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                begin_tick = rec->sample_host_tick(flags);
            }
        }

        const VkResult r = acquire_fn();

        if (rec != nullptr && trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            if (r == VK_SUBOPTIMAL_KHR) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::Suboptimal);
            } else if (r == VK_ERROR_DEVICE_LOST) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::DeviceLost);
            }
            const auto status =
                (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
                    ? cc_mw3_re::frame_trace::EventStatus::Ok
                    : (r == VK_TIMEOUT ? cc_mw3_re::frame_trace::EventStatus::TimedOut
                                       : cc_mw3_re::frame_trace::EventStatus::Failed);
            const std::uint32_t img_idx =
                out_image_index != nullptr ? static_cast<std::uint32_t>(*out_image_index) : 0u;
            const std::uint32_t aux0 = (attempt_index & 0xFFu) |
                                       ((static_cast<std::uint32_t>(path) & 0xFFu) << 8u) |
                                       ((img_idx & 0xFFFFu) << 16u);
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanAcquire,
                               ctx.current_event_id, ctx.frame_id, ctx.job_id, ctx.submission_id,
                               begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags, aux0,
                               static_cast<std::uint32_t>(r), status);
        }
        return r;
    }

    template <typename PresentFn>
    VkResult queue_present(PresentPath path, std::uint64_t submission_id, unsigned image_index,
                           PresentFn &&present_fn) noexcept {
        auto *rec = active_accepting_recorder();
        std::size_t trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        std::uint32_t flags = 0u;
        std::uint64_t begin_tick = 0u;
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (rec != nullptr) {
            trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                begin_tick = rec->sample_host_tick(flags);
            }
        }

        const VkResult r = present_fn();

        if (rec != nullptr && trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            if (r == VK_SUBOPTIMAL_KHR) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::Suboptimal);
            } else if (r == VK_ERROR_DEVICE_LOST) {
                flags |= cc_mw3_re::frame_trace::to_mask(
                    cc_mw3_re::frame_trace::SampleFlags::DeviceLost);
            }
            const auto status = (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
                                    ? cc_mw3_re::frame_trace::EventStatus::Ok
                                    : cc_mw3_re::frame_trace::EventStatus::Failed;
            const std::uint32_t aux0 =
                static_cast<std::uint32_t>(path) | ((static_cast<std::uint32_t>(image_index) & 0xFFFFu) << 16u);
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanPresent,
                               ctx.current_event_id, ctx.frame_id, ctx.job_id, submission_id,
                               begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags, aux0,
                               static_cast<std::uint32_t>(r), status);
        }
        return r;
    }

    template <typename DxgiPresentFn>
    bool dxgi_present(PresentPath path, std::uint64_t submission_id,
                      DxgiPresentFn &&present_fn) {
        auto *rec = active_accepting_recorder();
        if (rec == nullptr) {
            return present_fn();
        }
        const std::size_t trace_slot = rec->reserve_slot();
        if (trace_slot == cc_mw3_re::frame_trace::kInvalidSlot) {
            return present_fn();
        }
        std::uint32_t flags = 0u;
        const std::uint64_t begin_tick = rec->sample_host_tick(flags);
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        const auto finish = [&](bool ok) noexcept {
            const std::uint64_t end_tick = rec->sample_host_tick(flags);
            commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanPresent,
                               ctx.current_event_id, ctx.frame_id, ctx.job_id, submission_id,
                               begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags,
                               static_cast<std::uint32_t>(path), ok ? 0u : 1u,
                               ok ? cc_mw3_re::frame_trace::EventStatus::Ok
                                  : cc_mw3_re::frame_trace::EventStatus::Failed);
        };
        try {
            const bool ok = present_fn();
            finish(ok);
            return ok;
        } catch (...) {
            finish(false);
            throw;
        }
    }

    // Record an external wait (such as editor_wait_present) that throws on failure.
    void note_external_wait_completed(Stream stream, WaitKind kind, std::uint64_t begin_tick,
                                      std::uint32_t flags, bool ok) noexcept {
        auto *rec = active_accepting_recorder();
        const std::uint64_t owner_sub =
            tracker_.pending_submission_id(static_cast<std::size_t>(stream));
        if (rec != nullptr) {
            const std::size_t trace_slot = rec->reserve_slot();
            if (trace_slot != cc_mw3_re::frame_trace::kInvalidSlot) {
                const std::uint64_t end_tick = rec->sample_host_tick(flags);
                const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
                commit_host_record(rec, trace_slot, cc_mw3_re::frame_trace::EventKind::VulkanWait,
                                   ctx.current_event_id, ctx.frame_id, ctx.job_id, owner_sub,
                                   begin_tick, end_tick, ctx.thread_index, ctx.thread_role, flags,
                                   static_cast<std::uint32_t>(kind),
                                   ok ? static_cast<std::uint32_t>(VK_SUCCESS)
                                      : static_cast<std::uint32_t>(VK_ERROR_UNKNOWN),
                                   ok ? cc_mw3_re::frame_trace::EventStatus::Ok
                                      : cc_mw3_re::frame_trace::EventStatus::Failed);
            }
        }
        if (ok) {
            collect_completed(stream);
        } else {
            invalidate_stream(stream, VK_ERROR_UNKNOWN, MarkerReason::WaitFailedInvalidated);
        }
    }

    std::uint64_t sample_host_now(std::uint32_t &out_flags) const noexcept {
        if (auto *rec = active_accepting_recorder(); rec != nullptr) {
            return rec->sample_host_tick(out_flags);
        }
        return 0u;
    }

    void emit_marker(MarkerReason reason, std::uint32_t detail, std::uint32_t extra_flags = 0u,
                     cc_mw3_re::frame_trace::EventStatus status =
                         cc_mw3_re::frame_trace::EventStatus::Ok) noexcept {
        auto *rec = active_accepting_recorder();
        if (rec == nullptr) {
            return;
        }
        const std::size_t slot = rec->reserve_slot();
        if (slot == cc_mw3_re::frame_trace::kInvalidSlot) {
            return;
        }
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        std::uint32_t flags = extra_flags;
        const std::uint64_t tick = rec->sample_host_tick(flags);
        commit_host_record(rec, slot, cc_mw3_re::frame_trace::EventKind::Marker,
                           ctx.current_event_id, ctx.frame_id, ctx.job_id, ctx.submission_id, tick,
                           tick, ctx.thread_index, ctx.thread_role, flags,
                           static_cast<std::uint32_t>(reason), detail, status);
    }

  private:
    static cc_mw3_re::frame_trace::Recorder *active_accepting_recorder() noexcept {
        auto *rec = cc_mw3_re::frame_trace::active_recorder();
        return (rec != nullptr && rec->is_accepting()) ? rec : nullptr;
    }

    static void commit_host_record(cc_mw3_re::frame_trace::Recorder *rec, std::size_t slot,
                                   cc_mw3_re::frame_trace::EventKind kind, std::uint64_t parent_id,
                                   std::uint64_t frame_id, std::uint64_t job_id,
                                   std::uint64_t submission_id, std::uint64_t begin_tick,
                                   std::uint64_t end_tick, std::uint32_t thread_index,
                                   std::uint16_t thread_role, std::uint32_t flags,
                                   std::uint32_t aux0, std::uint32_t aux1,
                                   cc_mw3_re::frame_trace::EventStatus status) noexcept {
        if (status == cc_mw3_re::frame_trace::EventStatus::Ok &&
            (flags & cc_mw3_re::frame_trace::to_mask(
                         cc_mw3_re::frame_trace::SampleFlags::Uncertain)) != 0u) {
            status = cc_mw3_re::frame_trace::EventStatus::Uncertain;
        }
        cc_mw3_re::frame_trace::TraceRecord tr{};
        tr.event_id = static_cast<std::uint64_t>(slot) + 1u;
        tr.parent_id = parent_id;
        tr.frame_id = frame_id;
        tr.job_id = job_id;
        tr.submission_id = submission_id;
        tr.begin_tick = begin_tick;
        tr.end_tick = end_tick;
        tr.thread_index = thread_index;
        tr.flags = flags;
        tr.aux0 = aux0;
        tr.aux1 = aux1;
        tr.kind = static_cast<std::uint16_t>(kind);
        tr.thread_role = thread_role;
        tr.status = static_cast<std::uint16_t>(status);
        tr.unit = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::TickUnit::HostTicks);
        rec->commit_slot(slot, tr);
    }

    void finish_record_event(RecordHandle &h, VkResult result,
                             cc_mw3_re::frame_trace::EventStatus status) noexcept {
        auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (h.record_event_id != 0u && ctx.current_event_id == h.record_event_id) {
            ctx.current_event_id = h.record_parent_id;
        }
        auto *rec = h.record_recorder;
        if (rec == nullptr || h.record_trace_slot == cc_mw3_re::frame_trace::kInvalidSlot) {
            return;
        }
        const std::uint64_t end_tick = rec->sample_host_tick(h.record_flags);
        const std::uint32_t slot_byte =
            h.slot_index == Tracker::kNoSlot ? 0xFFu : static_cast<std::uint32_t>(h.slot_index & 0xFFu);
        const std::uint32_t aux0 = static_cast<std::uint32_t>(h.kind) |
                                   (static_cast<std::uint32_t>(h.stream) << 16u) |
                                   (slot_byte << 24u);
        commit_host_record(rec, h.record_trace_slot,
                           cc_mw3_re::frame_trace::EventKind::VulkanRecord, h.record_parent_id,
                           h.record_frame_id, h.record_job_id, h.submission_id, h.record_begin_tick,
                           end_tick, h.record_thread_index, h.record_thread_role, h.record_flags,
                           aux0, static_cast<std::uint32_t>(result), status);
        h.record_trace_slot = cc_mw3_re::frame_trace::kInvalidSlot;
        h.record_recorder = nullptr;
    }

    static void restore_thread_submission_context(RecordHandle &h) noexcept {
        auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        if (ctx.submission_id == h.submission_id) {
            ctx.submission_id = h.saved_thread_sub_id;
        }
    }

    void sample_calibration(std::uint64_t submission_id, CalibrationPhase phase) noexcept {
        auto *rec = active_accepting_recorder();
        if (rec == nullptr || device_ == VK_NULL_HANDLE || !has_calibrated_timestamps()) {
            return;
        }
        std::uint64_t timestamps[2]{};
        std::uint64_t max_deviation = 0u;
        VkResult r = VK_ERROR_EXTENSION_NOT_PRESENT;
#if defined(_WIN32)
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (calibrated_variant_ == CalibratedVariant::Khr && get_calibrated_khr_ != nullptr) {
            VkCalibratedTimestampInfoKHR infos[2]{};
            infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
            infos[0].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
            infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
            infos[1].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
            r = get_calibrated_khr_(device_, 2u, infos, timestamps, &max_deviation);
        }
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        if (r != VK_SUCCESS && calibrated_variant_ == CalibratedVariant::Ext &&
            get_calibrated_ext_ != nullptr) {
            VkCalibratedTimestampInfoEXT infos[2]{};
            infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
            infos[0].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT;
            infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
            infos[1].timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
            r = get_calibrated_ext_(device_, 2u, infos, timestamps, &max_deviation);
        }
#endif
#endif
        if (r != VK_SUCCESS) {
            emit_marker(MarkerReason::CalibrationReadFailed, static_cast<std::uint32_t>(r),
                        cc_mw3_re::frame_trace::to_mask(
                            cc_mw3_re::frame_trace::SampleFlags::ClockReadFailed) |
                            cc_mw3_re::frame_trace::to_mask(
                                cc_mw3_re::frame_trace::SampleFlags::CalibrationMissing),
                        cc_mw3_re::frame_trace::EventStatus::Uncertain);
            return;
        }
        const std::size_t slot = rec->reserve_slot();
        if (slot == cc_mw3_re::frame_trace::kInvalidSlot) {
            return;
        }
        const auto &ctx = cc_mw3_re::frame_trace::current_thread_context();
        cc_mw3_re::frame_trace::TraceRecord tr{};
        tr.event_id = static_cast<std::uint64_t>(slot) + 1u;
        tr.parent_id = ctx.current_event_id;
        tr.frame_id = ctx.frame_id;
        tr.job_id = ctx.job_id;
        tr.submission_id = submission_id;
        tr.begin_tick = timestamps[0];
        tr.end_tick = timestamps[1];
        tr.thread_kernel_delta = max_deviation;
        tr.thread_index = ctx.thread_index;
        tr.aux0 = (timestamp_valid_bits_ & 0xFFFFu) |
                  (static_cast<std::uint32_t>(phase) << 16u);
        tr.aux1 = timestamp_period_bits_;
        tr.kind = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::EventKind::ClockCalibration);
        tr.thread_role = ctx.thread_role;
        tr.status = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::EventStatus::Ok);
        tr.unit = static_cast<std::uint16_t>(cc_mw3_re::frame_trace::TickUnit::GpuTicks);
        rec->commit_slot(slot, tr);
    }

    VkDevice device_{};
    Dispatch dispatch_{};
    VkQueryPool query_pool_{};
    std::uint32_t timestamp_valid_bits_{};
    float timestamp_period_ns_{};
    std::uint32_t timestamp_period_bits_{};
    bool gpu_timestamps_enabled_{};
    CalibratedVariant calibrated_variant_{CalibratedVariant::None};
#if defined(_WIN32)
#if defined(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
    PFN_vkGetCalibratedTimestampsKHR get_calibrated_khr_{};
#endif
#if defined(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
    PFN_vkGetCalibratedTimestampsEXT get_calibrated_ext_{};
#endif
#endif
    inline static std::atomic<std::uint64_t> next_submission_id_{1u};
    Tracker tracker_{};
};

} // namespace mw34::vkscene::trace
