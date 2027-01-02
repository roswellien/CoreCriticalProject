#pragma once

#include <array>
#include <cstdint>

namespace mw34::vkscene {

// The scene pipelines a mission needs, built while it loads (#1327). Each value is the
// key Renderer::pipeline() uses: PipelineKey::packed() with the shader choice in bits
// 57 to 63.
//
// Collected by playing c1m1, c1m2, c1m3, c2m1, c3m2, c4m2 and t1m3 with lasers, machine
// guns and missiles. A pipeline missing here is still built when first drawn, at the cost
// of a pause in play. To find one, play with MW3_CC_RESOURCE_TIMING=1 and look for
// "[PIPELINE] not warmed" in the log.
inline constexpr std::array<std::uint64_t, 15> kWarmScenePipelines{
    // Unlit: effects, weapon fire, sprites and screen overlays.
    0x0001000701020200, 0x0001000701020201, 0x0001000701060500, 0x0001000701060501,
    0x0001000801020201, 0x0001000801060500, 0x0001000801060501, 0x0001010701030101,
    0x0001010801060501,
    // Lit by the scene's lights; the last one uses the world vertex layout.
    0x0801000701060501, 0x0801010701060500, 0x0801010701060501, 0x0e01010701060500,
    // Sorted blended model polygons shaded on the GPU, unlit and lit (#598).
    0x8001000701060501, 0x8801000701060501,
};

} // namespace mw34::vkscene
