// Included inside mw34::vkscene::Renderer. Works out, once per frame, what the
// wet ground passes would otherwise repeat for every pixel (#1338):
// shaders/wet_prepare.comp writes the buffer that d3d_scene.frag reads as
// binding 3 of the soft edge set.
using WetLightTiles = mw34::world_rain::WetLightTiles;
static constexpr VkDeviceSize kWetSkyBytes = 2 * 4 * sizeof(float); // the two average colours
static constexpr VkDeviceSize kWetFrameBytes = kWetSkyBytes + sizeof(WetLightTiles::Words);
// The most vkCmdUpdateBuffer can write at once.
static_assert(sizeof(WetLightTiles::Words) <= 65536);
struct WetPreparePush {
  float near_plane;
  float sky_start;
  std::uint32_t effects;
};
Buffer wet_frame_{};
VkPipelineLayout wet_prepare_layout_{};
VkPipeline wet_prepare_pipeline_{};

void create_wet_prepare() {
  const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(WetPreparePush)};
  VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout.setLayoutCount = 1;
  layout.pSetLayouts = &softDepthSetLayout;
  layout.pushConstantRangeCount = 1;
  layout.pPushConstantRanges = &range;
  check(f.vkCreatePipelineLayout(device, &layout, nullptr, &wet_prepare_layout_),
        "wet ground prepare layout");
  VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  code.codeSize = sizeof(wet_prepare_comp_spv);
  code.pCode = wet_prepare_comp_spv;
  VkShaderModule module{};
  check(f.vkCreateShaderModule(device, &code, nullptr, &module), "wet ground prepare shader");
  VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  info.stage.module = module;
  info.stage.pName = "main";
  info.layout = wet_prepare_layout_;
  const VkResult result =
      f.vkCreateComputePipelines(device, pipelineCache, 1, &info, nullptr, &wet_prepare_pipeline_);
  f.vkDestroyShaderModule(device, module, nullptr);
  check(result, "wet ground prepare pipeline");
}

void destroy_wet_prepare() noexcept {
  if (wet_prepare_pipeline_)
    f.vkDestroyPipeline(device, std::exchange(wet_prepare_pipeline_, VK_NULL_HANDLE), nullptr);
  if (wet_prepare_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(wet_prepare_layout_, VK_NULL_HANDLE), nullptr);
  destroy_buffer(wet_frame_);
}

// Records the work before the wet pass (no tiles) or the effects
// reflection pass, which also needs the tiles that hold light. Call it outside
// a render pass, once the depth and colour copies that pass reads are ready for
// fragment shaders.
void record_wet_prepare(float near_plane, const WetLightTiles *effect_tiles) {
  const bool effects = effect_tiles != nullptr;
  VkMemoryBarrier barrier_info{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  // The image copies' own barriers end at the fragment shader stage; starting
  // from that stage carries them on to this shader. It also waits for earlier
  // frames' draws that still read the buffer.
  if (effects) {
    f.vkCmdPipelineBarrier(cmd,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
    f.vkCmdUpdateBuffer(cmd, wet_frame_.buffer, kWetSkyBytes, sizeof(WetLightTiles::Words),
                        effect_tiles->words().data());
  }
  // Both the image copies and the tile upload are transfer writes.
  barrier_info.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier_info.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  f.vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 1, &barrier_info, 0, nullptr, 0, nullptr);

  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, wet_prepare_pipeline_);
  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, wet_prepare_layout_, 0, 1,
                            &softDepthSet, 0, nullptr);
  const WetPreparePush push{near_plane, wet_sky_start(), effects ? 1u : 0u};
  f.vkCmdPushConstants(cmd, wet_prepare_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push),
                       &push);
  f.vkCmdDispatch(cmd, 1, 1, 1);

  barrier_info.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  barrier_info.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier_info, 0, nullptr, 0,
                         nullptr);
}

// Marks where a light sprite's triangles lie, in render pixels.
void mark_wet_light(WetLightTiles &tiles, const Scene &s, unsigned first, unsigned count,
                    const Push &push) const {
  // The inverse of what d3d_scene.vert does with a vertex's screen position.
  const float scale_x = float(rw) / push.target[0], scale_y = float(rh) / push.target[1];
  std::array<std::array<float, 2>, 3> corners{};
  for (unsigned i = 0; i < count; ++i) {
    std::array<float, 2> position{};
    std::memcpy(position.data(), s.vertices.data() + size_t(first + i) * 32, sizeof(position));
    corners[i % 3] = {(position[0] + push.target[2]) * scale_x,
                      (position[1] + push.target[2]) * scale_y};
    if (i % 3 == 2)
      tiles.mark_triangle(corners);
  }
}

// Where the sky dome begins, as a view distance: just past the draw distance.
float wet_sky_start() const {
  return float(std::max(bridge_config.draw_distance, 400u)) * 1.1f;
}
