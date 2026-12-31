// Included inside Renderer. All resources share its scene fence and device owner.
VkDescriptorSetLayout tiledSetLayout{};
VkPipelineLayout tiledLayout{};
VkPipeline tiledPipeline{};
VkDescriptorPool tiledPool{};
Buffer tiledViews, tiledLists, tiledReadback;
VkDeviceSize tiledViewStride{}, tiledListAlignment{}, tiledRange{};
std::vector<VkDescriptorSet> tiledSets;
std::array<std::array<VkDescriptorBufferInfo, 3>, mw34::tiled::max_views> tiledDescriptorInfo{};
std::vector<uint32_t> tiledOffsets;
std::vector<VkDeviceSize> tiledLengths;
bool tiledOverflowReported{};
bool tiledAffineFallbackReported{};
// A vk::Renderer data member like the flags above (this file is included inside the
// class body, vk_scene.hpp), so each renderer warns once about a draw whose projection
// the tiled stage cannot use; a new renderer (device reset, another test) warns again.
bool tiledProjectionFallbackReported{};

// Each scene slot has its own sets: the views and lists they name differ.
void init_tiled_sets() {
  if (tiledPool)
    return;
  const unsigned n = unsigned(mw34::tiled::max_views);
  const VkDescriptorPoolSize sizes[2]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n * 2},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, n}};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = n;
  pi.poolSizeCount = 2;
  pi.pPoolSizes = sizes;
  check(f.vkCreateDescriptorPool(device, &pi, nullptr, &tiledPool), "tiled descriptor pool");
  std::vector<VkDescriptorSetLayout> layouts(n, tiledSetLayout);
  tiledSets.resize(n);
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = tiledPool;
  ai.descriptorSetCount = n;
  ai.pSetLayouts = layouts.data();
  const VkResult allocated = f.vkAllocateDescriptorSets(device, &ai, tiledSets.data());
  if (allocated != VK_SUCCESS) {
    // Without its sets the pool must not look ready to the next scene.
    f.vkDestroyDescriptorPool(device, tiledPool, nullptr);
    tiledPool = {};
  }
  check(allocated, "tiled descriptor sets");
}
void init_tiled() {
  if (tiledPipeline) {
    init_tiled_sets();
    return;
  }
  unsigned count = 0;
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
  VkPhysicalDeviceProperties p{};
  f.vkGetPhysicalDeviceProperties(gpu, &p);
  // The largest view needs this many work groups per axis. Vulkan guarantees at least
  // 65535, far above these.
  const auto most_groups_across = mw34::tiled::groups_for(std::uint32_t(
      (mw34::tiled::max_width + mw34::tiled::tile_size - 1) / mw34::tiled::tile_size));
  const auto most_groups_down = mw34::tiled::groups_for(std::uint32_t(
      (mw34::tiled::max_height + mw34::tiled::tile_size - 1) / mw34::tiled::tile_size));
  constexpr auto group_side = mw34::tiled::group_tiles;
  // 11232000 bytes is the light list of one 5120x2160 view; a device must hold at least
  // that. Larger views are admitted against the real range by ViewBudget.
  if (!(families.at(family).queueFlags & VK_QUEUE_COMPUTE_BIT) ||
      p.limits.maxComputeWorkGroupInvocations < group_side * group_side ||
      p.limits.maxComputeWorkGroupSize[0] < group_side ||
      p.limits.maxComputeWorkGroupSize[1] < group_side ||
      p.limits.maxComputeWorkGroupCount[0] < most_groups_across ||
      p.limits.maxComputeWorkGroupCount[1] < most_groups_down ||
      p.limits.maxStorageBufferRange < 11232000)
    throw std::runtime_error("Tiled light compute device limits unavailable");
  const auto alignment = p.limits.minUniformBufferOffsetAlignment;
  tiledViewStride = (sizeof(mw34::tiled::View) + alignment - 1) / alignment * alignment;
  tiledListAlignment = p.limits.minStorageBufferOffsetAlignment;
  tiledRange = std::min<VkDeviceSize>(p.limits.maxStorageBufferRange, 1024ULL * 1024 * 1024);
  try {
    const VkDescriptorSetLayoutBinding bindings[3]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 3;
    sl.pBindings = bindings;
    check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &tiledSetLayout), "tiled set layout");
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &tiledSetLayout;
    check(f.vkCreatePipelineLayout(device, &pl, nullptr, &tiledLayout), "tiled pipeline layout");
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = sizeof(light_cull_tiled_comp_spv);
    sm.pCode = light_cull_tiled_comp_spv;
    VkShaderModule module{};
    check(f.vkCreateShaderModule(device, &sm, nullptr, &module), "tiled shader module");
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = module;
    cp.stage.pName = "main";
    cp.layout = tiledLayout;
    const auto result =
        f.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &tiledPipeline);
    f.vkDestroyShaderModule(device, module, nullptr);
    check(result, "tiled compute pipeline");
    init_tiled_sets();
  } catch (...) {
    destroy_tiled();
    throw;
  }
}
void destroy_tiled() {
  // A failed first setup gets here while earlier scenes may still use the shared list.
  wait_spare_slots_before_destroy();
  if (tiledPool)
    f.vkDestroyDescriptorPool(device, tiledPool, nullptr);
  if (tiledPipeline)
    f.vkDestroyPipeline(device, tiledPipeline, nullptr);
  if (tiledLayout)
    f.vkDestroyPipelineLayout(device, tiledLayout, nullptr);
  if (tiledSetLayout)
    f.vkDestroyDescriptorSetLayout(device, tiledSetLayout, nullptr);
  tiledPool = {};
  tiledSets.clear();
  tiledDescriptorInfo = {};
  tiledPipeline = {};
  tiledLayout = {};
  tiledSetLayout = {};
  for (auto *b : {&tiledViews, &tiledLists, &tiledReadback}) {
    if (b->buffer)
      f.vkDestroyBuffer(device, b->buffer, nullptr);
    if (b->memory)
      release_memory(device, b->memory, nullptr);
    *b = {};
  }
}

void prepare_tiled(const std::vector<mw34::tiled::View> &views) {
  if (views.size() > mw34::tiled::max_views)
    throw std::runtime_error("Too many tiled camera views");
  tiledOffsets.clear();
  tiledLengths.clear();
  VkDeviceSize total = 260;
  if (!views.empty()) {
    init_tiled();
    mw34::tiled::ViewBudget budget{tiledRange, tiledListAlignment};
    for (const auto &v : views) {
      const auto checked = mw34::tiled::make_view(v.camera, v.projection, v.depth[0], v.depth[1],
                                                  v.extent[0], v.extent[1]);
      if (checked.extent != v.extent)
        throw std::runtime_error("Tiled view extent mismatch");
      const auto length = mw34::tiled::bytes(v);
      const auto offset = budget.reserve(length);
      if (!offset)
        throw std::runtime_error("Tiled view storage exceeds bounded capacity");
      tiledOffsets.push_back(uint32_t(*offset / 4));
      tiledLengths.push_back(length);
    }
    total = budget.used;
  }
  // A driver may recycle a destroyed buffer handle. Its old descriptors are
  // invalid even when the replacement gets the same handle, offset and range.
  if (!tiledLists.buffer || tiledLists.size < total) {
    // Every scene set describes the one shared list.
    tiledDescriptorInfo = {};
    for (auto &slot : spare_slots_)
      slot.tiled_info = {};
  }
  if (!views.empty() &&
      (!tiledViews.buffer || tiledViews.size < tiledViewStride * views.size()))
    tiledDescriptorInfo = {};
  ensure_device_buffer(tiledLists, total,
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                       false);
  if (views.empty())
    return;
  ensure(tiledViews, tiledViewStride * views.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, false);
  for (size_t i = 0; i < views.size(); ++i)
    std::memcpy(static_cast<char *>(tiledViews.mapped) + tiledViewStride * i, &views[i],
                sizeof(views[i]));
  const unsigned n = unsigned(views.size());
  for (unsigned i = 0; i < n; ++i) {
    const VkDescriptorBufferInfo info[3]{
        {effectBuffer.buffer, 0, sizeof(mw34::effects::Uniform)},
        {tiledViews.buffer, tiledViewStride * i, sizeof(mw34::tiled::View)},
        {tiledLists.buffer, VkDeviceSize(tiledOffsets[i]) * 4, tiledLengths[i]}};
    bool changed = false;
    for (unsigned binding = 0; binding < 3; ++binding) {
      const auto &prior = tiledDescriptorInfo[i][binding];
      changed |= prior.buffer != info[binding].buffer || prior.offset != info[binding].offset ||
                 prior.range != info[binding].range;
    }
    if (!changed)
      continue;
    VkWriteDescriptorSet writes[3]{};
    for (unsigned b = 0; b < 3; ++b) {
      writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[b].dstSet = tiledSets[i];
      writes[b].dstBinding = b;
      writes[b].descriptorCount = 1;
      writes[b].descriptorType =
          b == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[b].pBufferInfo = &info[b];
    }
    f.vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
    std::copy_n(info, 3, tiledDescriptorInfo[i].begin());
  }
}
void record_tiled(const std::vector<mw34::tiled::View> &views) {
  if (views.empty())
    return;
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tiledPipeline);
  for (size_t i = 0; i < views.size(); ++i) {
    f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tiledLayout, 0, 1, &tiledSets[i],
                              0, nullptr);
    f.vkCmdDispatch(cmd, mw34::tiled::groups_for(views[i].extent[2]),
                    mw34::tiled::groups_for(views[i].extent[3]), 1);
  }
  VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.buffer = tiledLists.buffer;
  barrier.size = VK_WHOLE_SIZE;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         nullptr, 1, &barrier, 0, nullptr);
}
