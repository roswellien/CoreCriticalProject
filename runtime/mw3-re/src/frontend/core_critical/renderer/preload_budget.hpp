#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace mw34::vkscene {

// Optional mission and first-world preload must leave enough device-local VRAM
// for lazy draws, swapchain/render-target recreation, and concurrent local
// processes (such as a local model server occupying ~6.9 GiB on a 16 GiB GPU).
// We reserve max(25% of the current process heapBudget, 1536 MiB) per
// device-local heap. All quantities below are in bytes and owned by the
// renderer instance on the producer/worker thread that serializes Vulkan calls.
inline constexpr std::uint64_t kMinimumPreloadHeadroomBytes =
    1536ULL * 1024ULL * 1024ULL;

constexpr std::uint64_t
preload_headroom_bytes(std::uint64_t heap_budget_bytes) noexcept {
  const std::uint64_t quarter_budget_bytes = heap_budget_bytes / 4ULL;
  return quarter_budget_bytes > kMinimumPreloadHeadroomBytes
             ? quarter_budget_bytes
             : kMinimumPreloadHeadroomBytes;
}

constexpr std::uint64_t
preload_usable_bytes(std::uint64_t heap_budget_bytes) noexcept {
  const std::uint64_t headroom_bytes = preload_headroom_bytes(heap_budget_bytes);
  return heap_budget_bytes > headroom_bytes
             ? (heap_budget_bytes - headroom_bytes)
             : 0ULL;
}

struct PreloadBudgetDecision {
  bool admitted{};
  std::uint64_t heap_budget_bytes{};
  std::uint64_t heap_usage_bytes{};
  std::uint64_t headroom_bytes{};
  std::uint64_t usable_bytes{};
  std::uint64_t requested_bytes{};
};

constexpr PreloadBudgetDecision
evaluate_preload_budget(std::uint64_t heap_budget_bytes,
                        std::uint64_t heap_usage_bytes,
                        std::uint64_t requested_bytes) noexcept {
  const std::uint64_t headroom_bytes = preload_headroom_bytes(heap_budget_bytes);
  const std::uint64_t usable_bytes =
      heap_budget_bytes > headroom_bytes ? (heap_budget_bytes - headroom_bytes)
                                         : 0ULL;
  const bool admitted = heap_usage_bytes <= usable_bytes &&
                        requested_bytes <= (usable_bytes - heap_usage_bytes);
  return {admitted,        heap_budget_bytes, heap_usage_bytes,
          headroom_bytes,  usable_bytes,      requested_bytes};
}

// Vulkan defines VK_MAX_MEMORY_HEAPS as 16; keep a local constant so
// platform users of frame_renderer.hpp do not acquire a Vulkan SDK dependency.
inline constexpr std::size_t kMaxDeviceLocalHeaps = 16;

constexpr std::uint64_t saturating_add_bytes(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
  return lhs > ~std::uint64_t{} - rhs ? ~std::uint64_t{} : lhs + rhs;
}

constexpr std::uint64_t
effective_heap_budget_bytes(std::uint64_t heap_size_bytes,
                            std::uint64_t driver_budget_bytes,
                            bool has_driver_figures) noexcept {
  return has_driver_figures ? std::min(heap_size_bytes, driver_budget_bytes)
                            : heap_size_bytes;
}

constexpr std::uint64_t
conservative_heap_usage_bytes(std::uint64_t tracked_bytes,
                              std::uint64_t driver_usage_bytes,
                              bool has_driver_figures) noexcept {
  return has_driver_figures ? std::max(tracked_bytes, driver_usage_bytes)
                            : tracked_bytes;
}

// Safe subtraction fit predicate: returns true iff base_usage + pending +
// requested <= budget without integer overflow.
constexpr bool
heap_allocation_fits_budget(std::uint64_t budget_bytes,
                            std::uint64_t base_usage_bytes,
                            std::uint64_t pending_bytes,
                            std::uint64_t requested_bytes) noexcept {
  if (base_usage_bytes > budget_bytes)
    return false;
  const std::uint64_t after_base = budget_bytes - base_usage_bytes;
  if (pending_bytes > after_base)
    return false;
  return requested_bytes <= (after_base - pending_bytes);
}

// Development-only bounded optional-upload cap (#1077). Never persisted to
// settings and never active in package builds.
inline constexpr std::uint64_t kMinZoomCapMiB = 1ULL;
inline constexpr std::uint64_t kMaxZoomCapMiB = 1048576ULL; // 1 TiB

struct ZoomCapParseResult {
  bool present{};
  bool valid{};
  std::uint64_t mib{};
  std::uint64_t bytes{};
};

constexpr ZoomCapParseResult parse_zoom_cap_mib(const char *text) noexcept {
  if (!text)
    return {false, true, 0ULL, 0ULL};
  if (*text == '\0')
    return {true, false, 0ULL, 0ULL};
  std::uint64_t mib = 0ULL;
  for (const char *p = text; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9')
      return {true, false, 0ULL, 0ULL};
    const std::uint64_t digit = static_cast<std::uint64_t>(*p - '0');
    if (mib > (kMaxZoomCapMiB - digit) / 10ULL)
      return {true, false, 0ULL, 0ULL};
    mib = mib * 10ULL + digit;
  }
  if (mib < kMinZoomCapMiB || mib > kMaxZoomCapMiB)
    return {true, false, 0ULL, 0ULL};
  return {true, true, mib, mib * 1024ULL * 1024ULL};
}

// Preflights an optional device-local upload separately against a development
// cap using incremental tracked + pending + requested heap bytes without
// integer overflow. A zero cap is inactive.
constexpr bool
optional_upload_fits_cap(std::uint64_t cap_bytes, std::uint64_t tracked_bytes,
                         std::uint64_t pending_bytes,
                         std::uint64_t requested_bytes) noexcept {
  return cap_bytes == 0ULL ||
         heap_allocation_fits_budget(cap_bytes, tracked_bytes, pending_bytes,
                                     requested_bytes);
}

// Per-heap accounting of pending device-local view bytes reserved ahead of
// allocation. Tracks actual aligned VkMemoryRequirements::size bytes; later
// stages convert pending bytes to tracked allocations via consume() on
// allocation success or release them via cancel(). Optional uploads only read
// pending bytes without mutating this ledger.
class HeapReservationLedger {
public:
  static constexpr std::size_t kMaxHeaps = kMaxDeviceLocalHeaps;

  constexpr std::uint64_t pending_bytes(unsigned heap_index) const noexcept {
    return heap_index < kMaxHeaps ? pending_[heap_index] : 0ULL;
  }

  constexpr bool reserve(unsigned heap_index,
                         std::uint64_t bytes) noexcept {
    if (heap_index >= kMaxHeaps || bytes > ~std::uint64_t{} - pending_[heap_index])
      return false;
    pending_[heap_index] += bytes;
    return true;
  }

  constexpr bool consume(unsigned heap_index,
                         std::uint64_t bytes) noexcept {
    if (heap_index >= kMaxHeaps || bytes > pending_[heap_index])
      return false;
    pending_[heap_index] -= bytes;
    return true;
  }

  constexpr bool cancel(unsigned heap_index,
                        std::uint64_t bytes) noexcept {
    if (heap_index >= kMaxHeaps || bytes > pending_[heap_index])
      return false;
    pending_[heap_index] -= bytes;
    return true;
  }

  constexpr bool fits_budget(unsigned heap_index,
                             std::uint64_t heap_size_bytes,
                             std::uint64_t tracked_bytes,
                             std::uint64_t driver_usage_bytes,
                             std::uint64_t driver_budget_bytes,
                             bool has_driver_figures,
                             std::uint64_t requested_bytes) const noexcept {
    const std::uint64_t budget = effective_heap_budget_bytes(
        heap_size_bytes, driver_budget_bytes, has_driver_figures);
    const std::uint64_t base_usage = conservative_heap_usage_bytes(
        tracked_bytes, driver_usage_bytes, has_driver_figures);
    return heap_allocation_fits_budget(budget, base_usage,
                                       pending_bytes(heap_index),
                                       requested_bytes);
  }

  constexpr void clear() noexcept { pending_.fill(0ULL); }

private:
  std::array<std::uint64_t, kMaxHeaps> pending_{};
};

enum class PreloadStopReason {
  none,
  budget_denied,
  out_of_device_memory,
  out_of_host_memory,
  allocation_failed,
  oversized_upload
};

constexpr const char *
preload_stop_reason_name(PreloadStopReason reason) noexcept {
  switch (reason) {
  case PreloadStopReason::none:
    return "none";
  case PreloadStopReason::budget_denied:
    return "budget_denied";
  case PreloadStopReason::out_of_device_memory:
    return "out_of_device_memory";
  case PreloadStopReason::out_of_host_memory:
    return "out_of_host_memory";
  case PreloadStopReason::allocation_failed:
    return "allocation_failed";
  case PreloadStopReason::oversized_upload:
    return "oversized_upload";
  }
  return "unknown";
}

struct PreloadStopInfo {
  PreloadStopReason reason{PreloadStopReason::none};
  std::int32_t vk_result{};
  unsigned heap_index{};
  std::uint64_t requested_bytes{};
  std::uint64_t heap_usage_bytes{};
  std::uint64_t heap_budget_bytes{};
  std::uint64_t headroom_bytes{};
  std::uint64_t tracked_heap_bytes{};
};

enum class TargetFaultKind {
  none,
  resize,
  backdrop,
  zoom_main_depth,
  zoom_pass_depth,
  framebuffer,
};

constexpr const char *target_fault_kind_name(TargetFaultKind kind) noexcept {
  switch (kind) {
  case TargetFaultKind::none:
    return "none";
  case TargetFaultKind::resize:
    return "target resize";
  case TargetFaultKind::backdrop:
    return "range backdrop";
  case TargetFaultKind::zoom_main_depth:
    return "zoom main depth";
  case TargetFaultKind::zoom_pass_depth:
    return "zoom pass depth";
  case TargetFaultKind::framebuffer:
    return "target framebuffer";
  }
  return "unknown";
}

// Test-only C++ fault and budget-cap injection configuration. Default-inactive
// in production builds and never driven by owner settings. One test environment
// variable may arm it: MW3_TEST_FAIL_ALLOC sets fail_next_play_texture_allocations
// at the first mission start (#521); nothing else in it is env-driven.
struct PreloadFaultInjection {
  bool override_budget{};
  std::uint64_t synthetic_heap_budget_bytes{};
  std::uint64_t synthetic_base_usage_bytes{};
  std::size_t fail_on_allocation_attempt{};
  // Numeric VkResult is kept here so platform users of frame_renderer.hpp
  // do not acquire a Vulkan SDK dependency. The backend converts at its boundary.
  std::int32_t injected_result{-2};
  // Play-time faults (#496), outside the preload: the next N model buffer
  // allocations, or the next N texture image allocations, fail with
  // injected_result, one after another.
  std::size_t fail_next_play_model_allocations{};
  std::size_t fail_next_play_texture_allocations{};
  std::size_t fail_next_height_staging_allocations{};
  // #1214: the next N parallax height images, or the next N working buffers
  // at their preferred memory, don't fit during play.
  std::size_t fail_next_height_image_allocations{};
  std::size_t fail_next_working_buffer_allocations{};
  // Target/view transaction faults (#1077): fail the next N device-local
  // allocations of the selected resource kind with injected_result.
  TargetFaultKind fail_target_kind{TargetFaultKind::none};
  std::size_t fail_next_target_allocations{};
};

} // namespace mw34::vkscene
