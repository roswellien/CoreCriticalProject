// Included inside mw34::vkscene::Renderer. Owns the device-local GPU compute
// simulation and rasterization of cockpit canopy droplets (#1148). All
// dispatches record into the active scene command buffer before the glass draw
// with no extra queue submits or fence waits in the live path.
VkDescriptorSetLayout canopy_set_layout_{};
VkPipelineLayout canopy_layout_{};
VkPipeline canopy_film_pipeline_{};
VkPipeline canopy_sim_pipeline_{};
VkPipeline canopy_render_pipeline_{};
VkDescriptorPool canopy_pool_{};
VkDescriptorSet canopy_set_{};
Buffer canopy_drops_a_{}, canopy_drops_b_{}, canopy_scratch_{}, canopy_film_{};
Tex canopy_field_tex_{};
VkImageLayout canopy_field_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
std::uint32_t canopy_field_height_{};
bool canopy_initialized_{};
bool canopy_descriptor_valid_{};
std::uint64_t canopy_compute_dispatches_{};

struct CanopyPrepared {
  bool dispatch{};
  bool need_reset{};
  bool need_step{};
  std::uint32_t field_h{};
};

void init_canopy() {
  if (canopy_film_pipeline_)
    return;
  unsigned count = 0;
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
  VkPhysicalDeviceProperties p{};
  f.vkGetPhysicalDeviceProperties(gpu, &p);
  const VkDeviceSize film_bytes =
      VkDeviceSize(mw34::world_rain::kCanopyWidth) * mw34::world_rain::kCanopyMaxHeight *
      sizeof(std::uint32_t);
  VkFormatProperties field_format_props{};
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8G8B8A8_UNORM, &field_format_props);
  constexpr VkFormatFeatureFlags field_features =
      VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  if (!(families.at(family).queueFlags & VK_QUEUE_COMPUTE_BIT) ||
      p.limits.maxComputeWorkGroupInvocations < 256 ||
      p.limits.maxComputeWorkGroupSize[0] < 64 ||
      p.limits.maxComputeWorkGroupSize[1] < 16 ||
      p.limits.maxComputeWorkGroupCount[0] < 128 ||
      p.limits.maxComputeWorkGroupCount[1] < 128 ||
      p.limits.maxStorageBufferRange < film_bytes ||
      p.limits.maxPerStageDescriptorStorageBuffers < 4 ||
      p.limits.maxPerStageDescriptorStorageImages < 1 ||
      p.limits.maxPushConstantsSize < sizeof(mw34::world_rain::CanopyPush) ||
      (field_format_props.optimalTilingFeatures & field_features) != field_features)
    throw std::runtime_error("GPU canopy droplets compute device contract unavailable");

  try {
    const std::array<VkDescriptorSetLayoutBinding, 5> bindings{{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = unsigned(bindings.size());
    sl.pBindings = bindings.data();
    check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &canopy_set_layout_),
          "canopy descriptor set layout");

    const VkPushConstantRange push_range{VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                         sizeof(mw34::world_rain::CanopyPush)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &canopy_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push_range;
    check(f.vkCreatePipelineLayout(device, &pl, nullptr, &canopy_layout_),
          "canopy pipeline layout");

    const auto make_compute = [&](const std::uint32_t *code, size_t bytes, const char *what,
                                  VkPipeline &out) {
      VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      sm.codeSize = bytes;
      sm.pCode = code;
      VkShaderModule module{};
      check(f.vkCreateShaderModule(device, &sm, nullptr, &module), what);
      VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      cp.stage.module = module;
      cp.stage.pName = "main";
      cp.layout = canopy_layout_;
      const VkResult r =
          f.vkCreateComputePipelines(device, pipelineCache, 1, &cp, nullptr, &out);
      f.vkDestroyShaderModule(device, module, nullptr);
      check(r, what);
    };
    make_compute(canopy_film_comp_spv, sizeof(canopy_film_comp_spv), "canopy film pipeline",
                 canopy_film_pipeline_);
    make_compute(canopy_sim_comp_spv, sizeof(canopy_sim_comp_spv), "canopy sim pipeline",
                 canopy_sim_pipeline_);
    make_compute(canopy_render_comp_spv, sizeof(canopy_render_comp_spv), "canopy render pipeline",
                 canopy_render_pipeline_);

    const std::array<VkDescriptorPoolSize, 2> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1},
    }};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = unsigned(pool_sizes.size());
    pi.pPoolSizes = pool_sizes.data();
    check(f.vkCreateDescriptorPool(device, &pi, nullptr, &canopy_pool_),
          "canopy descriptor pool");

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = canopy_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &canopy_set_layout_;
    check(f.vkAllocateDescriptorSets(device, &ai, &canopy_set_), "canopy descriptor set");
  } catch (...) {
    destroy_canopy();
    throw;
  }
}

void destroy_canopy_state() noexcept {
  if (!device)
    return;
  if (canopy_field_tex_.image || canopy_field_tex_.view || canopy_field_tex_.memory)
    destroy(canopy_field_tex_);
  canopy_field_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  canopy_field_height_ = 0;
  canopy_initialized_ = false;
  canopy_descriptor_valid_ = false;
  for (Buffer *b : {&canopy_drops_a_, &canopy_drops_b_, &canopy_scratch_, &canopy_film_})
    destroy_buffer(*b);
}

void destroy_canopy() noexcept {
  if (!device)
    return;
  destroy_canopy_state();
  if (canopy_pool_)
    f.vkDestroyDescriptorPool(device, std::exchange(canopy_pool_, VK_NULL_HANDLE), nullptr);
  canopy_set_ = VK_NULL_HANDLE;
  for (VkPipeline *p : {&canopy_film_pipeline_, &canopy_sim_pipeline_, &canopy_render_pipeline_})
    if (*p)
      f.vkDestroyPipeline(device, std::exchange(*p, VK_NULL_HANDLE), nullptr);
  if (canopy_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(canopy_layout_, VK_NULL_HANDLE), nullptr);
  if (canopy_set_layout_)
    f.vkDestroyDescriptorSetLayout(device, std::exchange(canopy_set_layout_, VK_NULL_HANDLE),
                                   nullptr);
}

CanopyPrepared prepare_canopy(const Scene &s) {
  if (recording_backdrop)
    return {};
  const bool has_glass_draw = std::any_of(
      s.draws.begin(), s.draws.end(), [](const Draw &d) { return d.canopy_glass; });
  if (!s.canopy_update.active && !has_glass_draw)
    return {};

  init_canopy();

  const std::uint32_t field_h =
      s.canopy_update.active
          ? mw34::world_rain::canopy_field_height(s.canopy_update.aspect)
          : (canopy_field_height_ ? canopy_field_height_
                                  : mw34::world_rain::canopy_field_height(2.4f));

  const VkDeviceSize drops_bytes =
      VkDeviceSize(mw34::world_rain::kCanopyDropCapacity) * sizeof(mw34::world_rain::CanopyDropGpu);
  const VkDeviceSize scratch_bytes = sizeof(mw34::world_rain::CanopyScratchGpu);
  const VkDeviceSize film_bytes =
      VkDeviceSize(mw34::world_rain::kCanopyWidth) * mw34::world_rain::kCanopyMaxHeight *
      sizeof(std::uint32_t);
  constexpr VkBufferUsageFlags storage_usage =
      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

  const bool buffers_recreated = !canopy_drops_a_.buffer || !canopy_drops_b_.buffer ||
                                 !canopy_scratch_.buffer || !canopy_film_.buffer;
  // Every scene shares this state. Earlier ones may still be drawing with it, so they
  // finish before any of it is replaced or its descriptors are rewritten.
  if (buffers_recreated || !canopy_field_tex_.image || canopy_field_height_ != field_h ||
      !canopy_descriptor_valid_)
    wait_spare_slots();
  ensure_device_buffer(canopy_drops_a_, drops_bytes, storage_usage, false);
  ensure_device_buffer(canopy_drops_b_, drops_bytes, storage_usage, false);
  ensure_device_buffer(canopy_scratch_, scratch_bytes, storage_usage, false);
  ensure_device_buffer(canopy_film_, film_bytes, storage_usage, false);
  if (buffers_recreated) {
    canopy_initialized_ = false;
    canopy_descriptor_valid_ = false;
  }

  if (!canopy_field_tex_.image || canopy_field_height_ != field_h) {
    if (canopy_field_tex_.image || canopy_field_tex_.view || canopy_field_tex_.memory)
      destroy(canopy_field_tex_);
    const unsigned render_w = mw34::world_rain::kCanopyWidth * mw34::world_rain::kCanopyRenderScale;
    const unsigned render_h = field_h * mw34::world_rain::kCanopyRenderScale;
    image(canopy_field_tex_.image, canopy_field_tex_.memory, canopy_field_tex_.view, render_w,
          render_h, VK_FORMAT_R8G8B8A8_UNORM,
          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    canopy_field_tex_.width = render_w;
    canopy_field_tex_.height = render_h;
    canopy_field_tex_.levels = 1;
    canopy_field_tex_.valid = true;
    canopy_field_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
    canopy_field_height_ = field_h;
    canopy_initialized_ = false;
    canopy_descriptor_valid_ = false;
  }

  if (!canopy_descriptor_valid_) {
    const std::array<VkDescriptorBufferInfo, 4> buf_infos{{
        {canopy_drops_a_.buffer, 0, drops_bytes},
        {canopy_drops_b_.buffer, 0, drops_bytes},
        {canopy_scratch_.buffer, 0, scratch_bytes},
        {canopy_film_.buffer, 0, film_bytes},
    }};
    const VkDescriptorImageInfo img_info{VK_NULL_HANDLE, canopy_field_tex_.view,
                                         VK_IMAGE_LAYOUT_GENERAL};
    std::array<VkWriteDescriptorSet, 5> writes{};
    for (unsigned b = 0; b < 4; ++b) {
      writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[b].dstSet = canopy_set_;
      writes[b].dstBinding = b;
      writes[b].descriptorCount = 1;
      writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[b].pBufferInfo = &buf_infos[b];
    }
    writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[4].dstSet = canopy_set_;
    writes[4].dstBinding = 4;
    writes[4].descriptorCount = 1;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[4].pImageInfo = &img_info;
    f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
    canopy_descriptor_valid_ = true;
  }

  const bool need_reset =
      !canopy_initialized_ || (s.canopy_update.active && s.canopy_update.reset != 0u);
  const bool need_step = s.canopy_update.active && s.canopy_update.dt > 0.0f;
  return {need_reset || need_step, need_reset, need_step, field_h};
}

void record_canopy(const Scene &s, const CanopyPrepared &prep) {
  if (!prep.dispatch)
    return;

  const auto compute_barrier = [&] {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0,
                           nullptr);
  };

  const std::uint32_t field_w = mw34::world_rain::kCanopyWidth;
  const std::uint32_t field_h = prep.field_h;
  const std::uint32_t grid_cols = mw34::world_rain::kCanopyGridCols;
  const std::uint32_t grid_rows =
      (field_h + mw34::world_rain::kCanopyCellSize - 1u) / mw34::world_rain::kCanopyCellSize;
  const std::uint32_t grid_cells = grid_cols * grid_rows;

  mw34::world_rain::CanopyPush push{};
  push.dt = prep.need_step ? s.canopy_update.dt : 0.0f;
  push.rain = s.canopy_update.active ? s.canopy_update.intensity : 0.0f;
  push.speed = s.canopy_update.active ? s.canopy_update.forward : 0.0f;
  push.turn = s.canopy_update.active ? s.canopy_update.turn : 0.0f;
  push.field_w = field_w;
  push.field_h = field_h;
  push.grid_cols = grid_cols;
  push.grid_rows = grid_rows;
  push.seed = s.canopy_update.active ? s.canopy_update.seed : 0x9e3779b9U;
  push.step_index = s.canopy_update.active ? s.canopy_update.step_index : 0u;
  push.reset = prep.need_reset ? 1u : 0u;
  push.pass_mode = 0u;

  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, canopy_layout_, 0, 1,
                            &canopy_set_, 0, nullptr);

  // 1. Film fade or full state reset.
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, canopy_film_pipeline_);
  f.vkCmdPushConstants(cmd, canopy_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
  f.vkCmdDispatch(cmd, (field_w + 15u) / 16u, (field_h + 15u) / 16u, 1u);
  compute_barrier();

  // 2. Simulation sub-passes.
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, canopy_sim_pipeline_);
  const auto dispatch_sim = [&](std::uint32_t mode, std::uint32_t groups) {
    push.pass_mode = mode;
    f.vkCmdPushConstants(cmd, canopy_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    f.vkCmdDispatch(cmd, groups, 1u, 1u);
    compute_barrier();
  };

  dispatch_sim(mw34::world_rain::kCanopyPassClearGrid, (grid_cells + 63u) / 64u);
  if (prep.need_step) {
    if (push.rain > 0.0f) {
      // Mist count <= 181 and drop count <= 9 at dt <= 0.1s; 256 invocations cover both.
      dispatch_sim(mw34::world_rain::kCanopyPassSpawn, 4u);
    }
    const std::uint32_t cap_groups = (mw34::world_rain::kCanopyDropCapacity + 63u) / 64u;
    const std::uint32_t max_groups = (mw34::world_rain::kCanopyMaxDrops + 63u) / 64u;
    dispatch_sim(mw34::world_rain::kCanopyPassBinCenter, cap_groups);
    dispatch_sim(mw34::world_rain::kCanopyPassMergeFind, cap_groups);
    dispatch_sim(mw34::world_rain::kCanopyPassMergeApply, cap_groups);
    dispatch_sim(mw34::world_rain::kCanopyPassMove, cap_groups);
    dispatch_sim(mw34::world_rain::kCanopyPassPrepRenderGrid, (grid_cells + 63u) / 64u);
    dispatch_sim(mw34::world_rain::kCanopyPassCapAndBinRender, cap_groups);
    dispatch_sim(mw34::world_rain::kCanopyPassCopyBack, max_groups);
  }

  // 3. Per-texel rasterization into the persistent RGBA8 field texture.
  const bool was_undefined = canopy_field_layout_ == VK_IMAGE_LAYOUT_UNDEFINED;
  barrier(canopy_field_tex_.image, canopy_field_layout_, VK_IMAGE_LAYOUT_GENERAL,
          was_undefined ? 0u : VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
          was_undefined ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, canopy_render_pipeline_);
  push.pass_mode = 0u;
  f.vkCmdPushConstants(cmd, canopy_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
  f.vkCmdDispatch(cmd, (canopy_field_tex_.width + 15u) / 16u,
                  (canopy_field_tex_.height + 15u) / 16u, 1u);
  barrier(canopy_field_tex_.image, VK_IMAGE_LAYOUT_GENERAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  canopy_field_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  canopy_initialized_ = true;
  ++canopy_compute_dispatches_;
}

public:
struct CanopyGpuProbe {
  std::uint64_t compute_dispatches{};
  std::uint32_t drop_count{};
  std::uint32_t field_width{};
  std::uint32_t field_height{};
  std::uint32_t render_width{};
  std::uint32_t render_height{};
  std::uint64_t bead_texels{};
  std::uint64_t film_texels{};
  std::uint64_t film_sum{};
  bool device_local{};
};

// Diagnostic-only readback for adapter checks; never called by live rendering.
CanopyGpuProbe probe_canopy_for_test() {
  settle();
  CanopyGpuProbe out{};
  out.compute_dispatches = canopy_compute_dispatches_;
  out.field_width = mw34::world_rain::kCanopyWidth;
  out.field_height = canopy_field_height_;
  out.render_width = canopy_field_tex_.width;
  out.render_height = canopy_field_tex_.height;
  out.device_local = canopy_drops_a_.device_local && canopy_drops_b_.device_local &&
                     canopy_scratch_.device_local && canopy_film_.device_local;
  if (!device || !canopy_initialized_ || !canopy_field_tex_.image || !canopy_scratch_.buffer)
    return out;

  const VkDeviceSize image_bytes =
      VkDeviceSize(canopy_field_tex_.width) * canopy_field_tex_.height * 4;
  const VkDeviceSize count_offset = (image_bytes + 15u) & ~VkDeviceSize(15u);
  ensure(readback, count_offset + sizeof(std::uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT);

  check(f.vkResetCommandPool(device, commandPool, 0), "reset canopy probe pool");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &bi), "begin canopy probe");

  barrier(canopy_field_tex_.image, canopy_field_layout_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT);
  VkBufferImageCopy img_copy{};
  img_copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  img_copy.imageExtent = {canopy_field_tex_.width, canopy_field_tex_.height, 1};
  f.vkCmdCopyImageToBuffer(cmd, canopy_field_tex_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &img_copy);
  barrier(canopy_field_tex_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  canopy_field_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  const VkBufferCopy count_copy{0, count_offset, sizeof(std::uint32_t)};
  f.vkCmdCopyBuffer(cmd, canopy_scratch_.buffer, readback.buffer, 1, &count_copy);

  VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &hb, 0, nullptr, 0, nullptr);
  check(f.vkEndCommandBuffer(cmd), "end canopy probe");
  check(f.vkResetFences(device, 1, &fence), "reset canopy probe fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &si, fence), "submit canopy probe");
  check(f.vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ULL), "wait canopy probe");

  const auto *bytes = static_cast<const std::uint8_t *>(readback.mapped);
  std::memcpy(&out.drop_count, bytes + count_offset, sizeof(std::uint32_t));
  const std::size_t texels = std::size_t(canopy_field_tex_.width) * canopy_field_tex_.height;
  for (std::size_t i = 0; i < texels; ++i) {
    const std::uint8_t film = bytes[i * 4 + 2];
    const std::uint8_t alpha = bytes[i * 4 + 3];
    if (alpha > 0)
      ++out.bead_texels;
    if (film > 0) {
      ++out.film_texels;
      out.film_sum += film;
    }
  }
  return out;
}

private:
