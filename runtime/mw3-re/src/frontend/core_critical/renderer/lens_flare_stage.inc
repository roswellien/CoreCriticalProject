Buffer flare_sources_, flare_sprites_, flare_history_;
VkDescriptorSetLayout flare_set_layout_{};
VkDescriptorPool flare_pool_{};
VkDescriptorSet flare_set_{};
VkPipelineLayout flare_layout_{};
VkPipeline flare_compute_{}, flare_graphics_{};
VkShaderModule flare_compute_shader_{}, flare_vertex_{}, flare_fragment_{};
bool flare_history_ready_{}, flare_sky_requested_{};
std::uint64_t flare_sky_generation_{};

struct FlareSkyDraw {
  TlPush push;
  VkPipeline pipeline;
  unsigned index, count;
  bool lit;
};
struct FlareSkyTarget {
  RangeBackdrop backdrop;
  Image depth;
  unsigned width{}, height{};
};
std::array<FlareSkyTarget, 2> flare_sky_targets_{};
unsigned flare_sky_target_{};
struct ZoomDepthSnapshot {
  Image depth;
  VkExtent2D extent{};
};
// Index 0 matches the output extent, index 1 the reduced world extent.
// Track main and zoom-pass snapshot indices separately so a mid-frame extent
// promotion between captures still binds each snapshot's captured extent.
std::array<ZoomDepthSnapshot, 2> zoom_main_depths_{}, zoom_pass_depths_{};
unsigned zoom_main_depth_target_{}, zoom_pass_depth_target_{};
std::array<float, 4> flare_zoom_bounds_{};
bool flare_zoom_started_{}, flare_zoom_ready_{};

void ensure_zoom_depth_snapshot(ZoomDepthSnapshot &snapshot, unsigned w, unsigned h,
                                TargetFaultKind fault_kind) {
  if (snapshot.depth.image && snapshot.extent.width == w && snapshot.extent.height == h)
    return;
  destroy_range_image(snapshot.depth);
  snapshot.extent = {};
  image(snapshot.depth.image, snapshot.depth.memory, snapshot.depth.view, w, h,
        VK_FORMAT_D32_SFLOAT,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT,
        VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, fault_kind);
  snapshot.extent = {w, h};
}

bool copy_zoom_flare_depth(std::array<ZoomDepthSnapshot, 2> &snapshots,
                           unsigned &captured_target,
                           TargetFaultKind fault_kind) {
  // There is no depth to snapshot before the output pair's first submission.
  if (!reduced_world_active && output_images_undefined)
    return false;
  // Keep the active raster and depth values that gameplay would use with
  // flares disabled. Visibility can map the copy to a later output raster.
  if (can_overlap_scenes())
    advance_scene_slot();
  else
    settle();
  const unsigned target_index = reduced_world_active ? 1 : 0;
  auto &snapshot = snapshots[target_index];
  ensure_zoom_depth_snapshot(snapshot, rw, rh, fault_kind);
  auto &depth = snapshot.depth;
  check(f.vkResetCommandPool(device, commandPool, 0), "reset zoom depth pool");
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  trace::VkFrameTrace::ScopedRecord aux_trace(
      vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxZoomDepthCopy);
  check(f.vkBeginCommandBuffer(cmd, &begin), "begin zoom depth copy");
  aux_trace.on_cmd_began(cmd);
  record_wait_for_earlier_scenes();

  constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr auto all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  constexpr auto source = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  constexpr auto destination = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  constexpr auto sampled = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  constexpr auto aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
  const auto live_layout = in_attachment_layout ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                                : source;
  barrier(depthImage.image, live_layout, source, VK_ACCESS_MEMORY_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, all, transfer, aspect);
  barrier(depth.image, VK_IMAGE_LAYOUT_UNDEFINED, destination, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT, all, transfer, aspect);
  VkImageCopy copy{};
  copy.srcSubresource = copy.dstSubresource = {aspect, 0, 0, 1};
  copy.extent = {rw, rh, 1};
  f.vkCmdCopyImage(cmd, depthImage.image, source, depth.image, destination, 1, &copy);
  barrier(depthImage.image, source, live_layout, VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, transfer, all, aspect);
  barrier(depth.image, destination, sampled, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, transfer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, aspect);
  aux_trace.on_before_cmd_end(cmd);
  const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
  aux_trace.on_cmd_ended(aux_end_r);
  check(aux_end_r, "end zoom depth copy");
  check(f.vkResetFences(device, 1, &fence), "reset zoom depth fence");
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &cmd;
  check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
        "submit zoom depth copy");
  scene_pending = true;
  captured_target = target_index;
  return true;
}

void reset_zoom_flare_depth() noexcept {
  flare_zoom_started_ = flare_zoom_ready_ = false;
}

VkImageUsageFlags lens_flare_depth_usage() const {
  return bridge_config.lens_flare ? VK_IMAGE_USAGE_SAMPLED_BIT : 0;
}

void destroy_flare_sky_targets() {
  for (auto &target : flare_sky_targets_) {
    destroy_backdrop(target.backdrop);
    destroy_range_image(target.depth);
    target.width = target.height = 0;
  }
  flare_sky_target_ = 0;
  flare_sky_generation_ = 0;
}

void record_flare_sky_depth(const Scene &scene, const std::vector<FlareSkyDraw> &sky_draws,
                           std::uint64_t generation, const std::vector<VkDescriptorSet> &materials,
                           const std::vector<VkDescriptorSet> &normals, VkDescriptorSet sun_set,
                           bool readback_out) {
  // Use the live packet's vertices and material bindings so cutouts and depth
  // match, without submitting another scene or preparing any lighting state.
  const unsigned target_index = reduced_world_active ? 1 : 0;
  auto &target = flare_sky_targets_[target_index];
  auto &sky = target.backdrop;
  if (target.width != rw || target.height != rh) {
    destroy_backdrop(target.backdrop);
    destroy_range_image(target.depth);
    target.width = target.height = 0;
  }
  ensure_backdrop(sky, &target.depth, VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  target.width = rw;
  target.height = rh;

  constexpr auto sampled = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  constexpr auto attachment = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  constexpr auto depth_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  constexpr auto depth_access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  constexpr auto reference_stages = depth_stages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  constexpr auto reference_access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_SHADER_READ_BIT;
  const bool same_view = flare_sky_generation_ == generation;
  if (same_view && flare_sky_target_ != target_index) {
    // Match the live target's nearest depth blit when it changes raster size
    // between packets of the same view.
    const auto &previous = flare_sky_targets_[flare_sky_target_];
    const auto previous_depth = previous.depth.image;
    barrier(previous_depth, sampled, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, reference_access,
            VK_ACCESS_TRANSFER_READ_BIT, reference_stages, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT);
    barrier(target.depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, reference_stages, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT);
    blit_img(previous_depth, previous.width, previous.height, target.depth.image, rw, rh,
             VK_IMAGE_ASPECT_DEPTH_BIT, VK_FILTER_NEAREST);
    barrier(previous_depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sampled, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    barrier(target.depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, attachment,
            VK_ACCESS_TRANSFER_WRITE_BIT, depth_access, VK_PIPELINE_STAGE_TRANSFER_BIT,
            depth_stages, VK_IMAGE_ASPECT_DEPTH_BIT);
  } else {
    barrier(target.depth.image, same_view ? sampled : VK_IMAGE_LAYOUT_UNDEFINED, attachment,
            same_view ? reference_access : 0, depth_access, reference_stages, depth_stages,
            VK_IMAGE_ASPECT_DEPTH_BIT);
  }

  constexpr auto color_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier(sky.color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          color_stage, color_stage, VK_IMAGE_ASPECT_COLOR_BIT);
  VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  pass.renderPass = renderPass;
  pass.framebuffer = sky.framebuffer;
  pass.renderArea = {{0, 0}, {rw, rh}};
  f.vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
  const VkClearAttachment clears[]{{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}},
                                   {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}}};
  const VkClearRect clear_rect{pass.renderArea, 0, 1};
  f.vkCmdClearAttachments(cmd, same_view ? 1 : 2, clears, 1, &clear_rect);
  const VkViewport viewport{0, 0, float(rw), float(rh), 0, 1};
  f.vkCmdSetViewport(cmd, 0, 1, &viewport);
  const VkDeviceSize zero = 0;
  f.vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &zero);
  f.vkCmdBindVertexBuffers(cmd, 2, 1, &fogBuffer.buffer, &zero);
  for (const auto &sky_draw : sky_draws) {
    const auto &draw = scene.draws[sky_draw.index];
    // Only re-set the viewport under jitter, so the default command stream
    // stays exactly as it is on develop.
    if (bridge_config.temporal_jitter) {
      const auto jitter = temporal_jitter_for_draw(scene, draw, readback_out);
      const VkViewport sky_viewport{jitter[0], jitter[1], float(rw), float(rh), 0, 1};
      f.vkCmdSetViewport(cmd, 0, 1, &sky_viewport);
    }
    const auto layout = sky_draw.lit ? modelLayout : pipelineLayout;
    const auto scissor = scaled(draw.scissor);
    f.vkCmdSetScissor(cmd, 0, 1, &scissor);
    f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sky_draw.pipeline);
    f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                              0, 1, &materials[sky_draw.index], 0, nullptr);
    if (layout == pipelineLayout)
      bind_soft_edge_set(); // the unlit shader reads set 1 (#892)
    if (sky_draw.lit) {
      const auto offset = std::uint32_t(sky_draw.index * sunStride);
      f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                1, 1, &sun_set, 1, &offset);
      f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                2, 1, &normals[sky_draw.index], 0, nullptr);
      f.vkCmdBindVertexBuffers(cmd, 1, 1, &normalBuffer.buffer, &zero);
    }
    f.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(sky_draw.push), &sky_draw.push);
    f.vkCmdDraw(cmd, sky_draw.count, 1, draw.first, 0);
  }
  f.vkCmdEndRenderPass(cmd);
  barrier(target.depth.image, attachment, sampled, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, depth_stages, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
  flare_sky_target_ = target_index;
  flare_sky_generation_ = generation;
}

struct FlarePush {
  std::uint32_t count, has_sky;
  float weight;
  std::uint32_t has_zoom;
  alignas(16) std::array<float, 4> zoom_bounds;
};

// Each scene slot has its own set and source buffers.
void init_lens_flare_set() {
  if (flare_pool_)
    return;
  constexpr VkDescriptorPoolSize sizes[] = {
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}};
  VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool.maxSets = 1;
  pool.poolSizeCount = 2;
  pool.pPoolSizes = sizes;
  check(f.vkCreateDescriptorPool(device, &pool, nullptr, &flare_pool_), "lens flare pool");
  VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocation.descriptorPool = flare_pool_;
  allocation.descriptorSetCount = 1;
  allocation.pSetLayouts = &flare_set_layout_;
  const VkResult allocated = f.vkAllocateDescriptorSets(device, &allocation, &flare_set_);
  if (allocated != VK_SUCCESS) {
    // Without its sets the pool must not look ready to the next scene.
    f.vkDestroyDescriptorPool(device, flare_pool_, nullptr);
    flare_pool_ = {};
  }
  check(allocated, "lens flare set");
}

void init_lens_flare() try {
  constexpr VkDescriptorSetLayoutBinding bindings[] = {
      {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
       VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT, nullptr},
      {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
      {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = unsigned(std::size(bindings));
  set_info.pBindings = bindings;
  check(f.vkCreateDescriptorSetLayout(device, &set_info, nullptr, &flare_set_layout_),
        "lens flare set layout");
  init_lens_flare_set();

  const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(FlarePush)};
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &flare_set_layout_;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push;
  check(f.vkCreatePipelineLayout(device, &layout_info, nullptr, &flare_layout_),
        "lens flare pipeline layout");
  const auto shader = [&](VkShaderModule &module, const std::uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = size;
    info.pCode = code;
    check(f.vkCreateShaderModule(device, &info, nullptr, &module), "lens flare shader");
  };
  shader(flare_compute_shader_, lens_flare_visibility_comp_spv, sizeof(lens_flare_visibility_comp_spv));
  shader(flare_vertex_, lens_flare_vert_spv, sizeof(lens_flare_vert_spv));
  shader(flare_fragment_, lens_flare_frag_spv, sizeof(lens_flare_frag_spv));
  const auto stage = [](VkShaderStageFlagBits kind, VkShaderModule module) {
    VkPipelineShaderStageCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage = kind;
    info.module = module;
    info.pName = "main";
    return info;
  };
  VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  compute.stage = stage(VK_SHADER_STAGE_COMPUTE_BIT, flare_compute_shader_);
  compute.layout = flare_layout_;
  check(f.vkCreateComputePipelines(device, pipelineCache, 1, &compute, nullptr, &flare_compute_),
        "lens flare visibility pipeline");

  const VkPipelineShaderStageCreateInfo stages[] = {
      stage(VK_SHADER_STAGE_VERTEX_BIT, flare_vertex_),
      stage(VK_SHADER_STAGE_FRAGMENT_BIT, flare_fragment_)};
  VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  VkPipelineColorBlendAttachmentState color{};
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &color;
  constexpr VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = states;
  VkGraphicsPipelineCreateInfo graphics{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  graphics.stageCount = 2;
  graphics.pStages = stages;
  graphics.pVertexInputState = &vertices;
  graphics.pInputAssemblyState = &assembly;
  graphics.pViewportState = &viewport;
  graphics.pRasterizationState = &raster;
  graphics.pMultisampleState = &samples;
  graphics.pDepthStencilState = &depth;
  graphics.pColorBlendState = &blend;
  graphics.pDynamicState = &dynamic;
  graphics.layout = flare_layout_;
  graphics.renderPass = renderPass;
  check(f.vkCreateGraphicsPipelines(device, pipelineCache, 1, &graphics, nullptr, &flare_graphics_),
        "lens flare draw pipeline");
} catch (...) {
  destroy_lens_flare();
  throw;
}

void destroy_lens_flare() {
  if (flare_graphics_)
    f.vkDestroyPipeline(device, std::exchange(flare_graphics_, VK_NULL_HANDLE), nullptr);
  if (flare_compute_)
    f.vkDestroyPipeline(device, std::exchange(flare_compute_, VK_NULL_HANDLE), nullptr);
  for (auto *shader : {&flare_vertex_, &flare_fragment_, &flare_compute_shader_})
    if (*shader)
      f.vkDestroyShaderModule(device, std::exchange(*shader, VK_NULL_HANDLE), nullptr);
  if (flare_pool_)
    f.vkDestroyDescriptorPool(device, std::exchange(flare_pool_, VK_NULL_HANDLE), nullptr);
  flare_set_ = VK_NULL_HANDLE;
  if (flare_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(flare_layout_, VK_NULL_HANDLE), nullptr);
  if (flare_set_layout_)
    f.vkDestroyDescriptorSetLayout(device, std::exchange(flare_set_layout_, VK_NULL_HANDLE),
                                   nullptr);
  for (auto *buffer : {&flare_sources_, &flare_sprites_, &flare_history_})
    destroy_buffer(*buffer);
  flare_history_ready_ = false;
}

void bind_lens_flare_inputs(VkImageView sky_view, bool has_zoom) {
  constexpr auto sampled = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  const auto nearest = sampler((3U << 4) | (3U << 8));
  const auto main_view =
      has_zoom ? zoom_main_depths_[zoom_main_depth_target_].depth.view : depthImage.view;
  const auto zoom_view =
      has_zoom ? zoom_pass_depths_[zoom_pass_depth_target_].depth.view : depthImage.view;
  const VkDescriptorImageInfo images[] = {{nearest, depthImage.view, sampled},
                                         {nearest, sky_view, sampled},
                                         {nearest, main_view, sampled},
                                         {nearest, zoom_view, sampled}};
  const VkDescriptorBufferInfo buffers[] = {
      {flare_sources_.buffer, 0, VK_WHOLE_SIZE},
      {flare_history_.buffer, 0, VK_WHOLE_SIZE},
      {flare_sprites_.buffer, 0, VK_WHOLE_SIZE}};
  VkWriteDescriptorSet writes[7]{};
  for (unsigned i = 0; i < std::size(writes); ++i) {
    auto &write = writes[i];
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = flare_set_;
    write.dstBinding = i;
    write.descriptorCount = 1;
    if (i < 2 || i >= 5) {
      write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      write.pImageInfo = &images[i < 2 ? i : i - 3];
    } else {
      write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      write.pBufferInfo = &buffers[i - 2];
    }
  }
  f.vkUpdateDescriptorSets(device, unsigned(std::size(writes)), writes, 0, nullptr);
}

void render_lens_flare(const mw34::flare::Frame &frame) {
  if (!bridge_config.lens_flare || frame.sources.empty() || !colorImage.image || target_frontend)
    return;
  // Visibility and blending need a resident scene, including its depth.
  if (!reduced_world_active && output_images_undefined)
    return;
  using namespace mw34::flare;
  // Each history slot can be written by at most one compute invocation.
  // Only slot zero can emit the five extra sun sprites.
  std::bitset<kSourceSlots> slots;
  if (frame.sources.size() > kSourceSlots)
    throw std::runtime_error("Too many lens flare sources");
  for (const auto &source : frame.sources) {
    if (source.slot >= kSourceSlots || slots.test(source.slot))
      throw std::runtime_error("Invalid or duplicate lens flare source slot");
    slots.set(source.slot);
  }

  // Leave FXAA at the normal world/HUD boundary so later 3D HUD draws
  // cannot schedule a second pass over the same world.
  if (can_overlap_scenes())
    advance_scene_slot();
  else
    settle();
  if (!flare_graphics_)
    init_lens_flare();
  init_lens_flare_set();
  const auto grid = sample_grid();
  const float output_w = float(rw) / grid.x, output_h = float(rh) / grid.y;
  const float short_axis = std::min(output_w, output_h);
  const Point units{short_axis / output_w, short_axis / output_h};
  std::vector<SampleSource> samples;
  std::vector<Sprite> sprites;
  samples.reserve(frame.sources.size());
  sprites.reserve(frame.sources.size() + 5);
  for (const auto &source : frame.sources) {
    const float radius = source.slot == 0 ? .018f : .011f;
    samples.push_back({{source.uv.x, source.uv.y, radius * units.x, radius * units.y},
                       source.depth, source.slot, std::uint32_t(source.reset || !flare_history_ready_)});
    append_sprites(sprites, source, units);
  }
  constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  ensure(flare_sources_, sizeof(SampleSource) * kSourceSlots, storage);
  ensure(flare_sprites_, sizeof(Sprite) * (kSourceSlots + 5), storage);
  ensure_device_buffer(flare_history_, sizeof(float) * kSourceSlots, storage);
  std::memcpy(flare_sources_.mapped, samples.data(), sizeof(SampleSource) * samples.size());
  std::memcpy(flare_sprites_.mapped, sprites.data(), sizeof(Sprite) * sprites.size());

  const auto &sky = flare_sky_targets_[flare_sky_target_].depth;
  const bool has_sky = sky.view && frame.world_view && flare_sky_generation_ == frame.world_view;
  const bool has_zoom = flare_zoom_ready_;
  bind_lens_flare_inputs(has_sky ? sky.view : depthImage.view, has_zoom);
  check(f.vkResetCommandPool(device, commandPool, 0), "reset lens flare pool");
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  trace::VkFrameTrace::ScopedRecord aux_trace(
      vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxLensFlare);
  check(f.vkBeginCommandBuffer(cmd, &begin), "begin lens flare");
  aux_trace.on_cmd_began(cmd);
  record_wait_for_earlier_scenes();

  constexpr auto sampled = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  constexpr auto attachment = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  constexpr auto depth_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  const auto previous_depth = in_attachment_layout ? attachment : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier(depthImage.image, previous_depth, sampled,
          in_attachment_layout ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT :
                                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT,
          in_attachment_layout ? depth_stages : VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
  VkMemoryBarrier history{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  history.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  history.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &history, 0, nullptr, 0, nullptr);
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, flare_compute_);
  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, flare_layout_,
                           0, 1, &flare_set_, 0, nullptr);
  const FlarePush push{std::uint32_t(samples.size()), std::uint32_t(has_sky), frame.weight,
                       std::uint32_t(has_zoom), flare_zoom_bounds_};
  f.vkCmdPushConstants(cmd, flare_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
  f.vkCmdDispatch(cmd, (push.count + 31) / 32, 1, 1);
  history.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &history, 0, nullptr, 0, nullptr);
  barrier(depthImage.image, sampled, attachment, VK_ACCESS_SHADER_READ_BIT,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, depth_stages, VK_IMAGE_ASPECT_DEPTH_BIT);

  constexpr auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  barrier(colorImage.image,
          in_attachment_layout ? color_layout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          color_layout, in_attachment_layout ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          in_attachment_layout ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  pass.renderPass = renderPass;
  pass.framebuffer = framebuffer;
  pass.renderArea = {{0, 0}, {rw, rh}};
  f.vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
  const VkViewport viewport{0, 0, float(rw), float(rh), 0, 1};
  f.vkCmdSetViewport(cmd, 0, 1, &viewport);
  f.vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, flare_graphics_);
  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, flare_layout_,
                           0, 1, &flare_set_, 0, nullptr);
  f.vkCmdDraw(cmd, 6, unsigned(sprites.size()), 0, 0);
  f.vkCmdEndRenderPass(cmd);
  aux_trace.on_before_cmd_end(cmd);
  const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
  aux_trace.on_cmd_ended(aux_end_r);
  check(aux_end_r, "end lens flare");
  check(f.vkResetFences(device, 1, &fence), "reset lens flare fence");
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &cmd;
  check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
        "submit lens flare");
  scene_pending = in_attachment_layout = true;
  flare_history_ready_ = true;
  if (gameplay_phase_ == GameplayPhase::world)
    quality_world_dirty = true;
}
