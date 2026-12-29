#pragma once
#include <array>
#include <cstdint>
#include <type_traits>
#include "platform/producer_view.h"

namespace platform {
// Captured synchronously after the native camera setup, never dereferenced by
// a render worker. Identities are full-width opaque values, not guest handles.
struct DrawnCamera {
  ProducerView view;
  std::uintptr_t context{}, node{}, data{}, window{};
  std::array<std::uint32_t, 12> inverse{};
  std::uint64_t cut_epoch{};
};
static_assert(std::is_trivially_copyable<DrawnCamera>::value);
}  // namespace platform
