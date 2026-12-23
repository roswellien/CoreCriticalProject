// Included inside mw34::vkscene::Renderer. Owns conservative GPU visibility
// compute and indirect command buffers for static native indexed draws (#1150).
// Shares the scene queue, command buffer and fence; no runtime CPU readback.
static constexpr std::uint32_t kVisibilityWorkgroupSize = 64u;
static constexpr std::uint32_t kVisibilityMinDraws = 4u;
static constexpr std::uint32_t kVisibilityMaxDraws = 65536u;
static constexpr std::uint32_t kInvalidVisibilityIndex = 0xffffffffu;

struct VisibilityCandidate {
  std::array<float, 4> bounds_min{}; // xyz = local AABB min, w = geometry_near
  std::array<float, 4> bounds_max{}; // xyz = local AABB max, w = 0
  std::array<float, 4> camera0{};
  std::array<float, 4> camera1{};
  std::array<float, 4> camera2{};
  std::array<float, 4> projection{};
  std::array<float, 4> target{};
  std::uint32_t index_count{};
  std::uint32_t first_index{};
  std::uint32_t flags{}; // bit 0: bounds_valid
  std::uint32_t reserved{};
};
static_assert(sizeof(VisibilityCandidate) == 128);
static_assert(sizeof(VkDrawIndexedIndirectCommand) == 20);

struct VisibilityPrepared {
  std::uint32_t count{};
  std::vector<std::uint32_t> order_to_command;
  std::vector<ModelPush> order_model_push;
};

VkDescriptorSetLayout visibility_set_layout_{};
VkPipelineLayout visibility_layout_{};
VkPipeline visibility_pipeline_{};
VkDescriptorPool visibility_pool_{};
VkDescriptorSet visibility_set_{};
Buffer visibility_input_{}, visibility_indirect_{};
bool visibility_descriptor_valid_{};
bool visibility_unsupported_{};
bool visibility_hw_multi_draw_{};
std::uint32_t visibility_hw_max_indirect_count_{1u};
std::uint32_t visibility_max_draws_{};
std::uint32_t visibility_last_count_{};
bool visibility_enabled_for_test_{true};
bool visibility_multi_draw_enabled_for_test_{true};

static bool is_subnormal_float(float value) noexcept {
  std::uint32_t bits{};
  std::memcpy(&bits, &value, sizeof(bits));
  return (bits & 0x7f800000u) == 0u && (bits & 0x007fffffu) != 0u;
}

static bool cache_geometry_bounds(const ModelGeometry &g, std::array<float, 3> &out_min,
                                  std::array<float, 3> &out_max) noexcept {
  if (const auto src = g.source.lock()) {
    if (!src->source_bounds_valid)
      return false;
    for (unsigned axis = 0; axis < 3; ++axis) {
      const float lo = src->source_min[axis];
      const float hi = src->source_max[axis];
      if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi)
        return false;
    }
    out_min = src->source_min;
    out_max = src->source_max;
    return true;
  }
  if (g.vertices.empty())
    return false;
  std::array<float, 3> lo{std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::infinity()};
  std::array<float, 3> hi{-std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()};
  for (const auto &v : g.vertices) {
    const float coords[3]{v.x, v.y, v.z};
    for (unsigned axis = 0; axis < 3; ++axis) {
      if (!std::isfinite(coords[axis]) || is_subnormal_float(coords[axis]))
        return false;
      lo[axis] = std::min(lo[axis], coords[axis]);
      hi[axis] = std::max(hi[axis], coords[axis]);
    }
  }
  out_min = lo;
  out_max = hi;
  return true;
}

ModelPush make_model_push(const Draw &d, unsigned radial_far, unsigned vis_flags) const {
  const auto &i = *d.model;
  ModelPush mp{};
  mp.base = d.push;
  // mode.x low bits keep the legacy material flags. ModelPush already
  // occupies Vulkan's guaranteed 128 bytes; its upper half-word carries metres.
  mp.base.mode[0] |= radial_far << 16;
  mp.base.mode[0] |= vis_flags;
  mp.camera = i.camera;
  mp.base.target[2] = i.projection[0];
  mp.base.target[3] = i.projection[5];
  mp.projection = {i.projection[1], i.projection[2], i.projection[3], i.projection[4]};
  if (!i.world) {
    mp.base.factor[0] = float((i.color >> 16) & 255) / 255.f;
    mp.base.factor[1] = float((i.color >> 8) & 255) / 255.f;
    mp.base.factor[2] = float(i.color & 255) / 255.f;
    mp.base.factor[3] = i.gpu_vertices ? i.geometry_near : i.diagnostic_fog_factor;
  }
  return mp;
}

bool init_visibility() {
  if (visibility_pipeline_)
    return true;
  if (visibility_unsupported_ || !device || !use_native_geometry || !lighting_settings.enabled)
    return false;

  unsigned queue_count = 0;
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queue_count, nullptr);
  std::vector<VkQueueFamilyProperties> families(queue_count);
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queue_count, families.data());
  VkPhysicalDeviceProperties p{};
  f.vkGetPhysicalDeviceProperties(gpu, &p);

  if (family >= families.size() || !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) ||
      p.limits.maxComputeWorkGroupInvocations < kVisibilityWorkgroupSize ||
      p.limits.maxComputeWorkGroupSize[0] < kVisibilityWorkgroupSize ||
      p.limits.maxComputeWorkGroupCount[0] < 1u ||
      p.limits.maxPerStageDescriptorStorageBuffers < 2u ||
      p.limits.maxDescriptorSetStorageBuffers < 2u ||
      p.limits.maxPushConstantsSize < sizeof(std::uint32_t)) {
    visibility_unsupported_ = true;
    return false;
  }

  const std::uint64_t range_cap_in = p.limits.maxStorageBufferRange / sizeof(VisibilityCandidate);
  const std::uint64_t range_cap_out =
      p.limits.maxStorageBufferRange / sizeof(VkDrawIndexedIndirectCommand);
  const std::uint64_t dispatch_cap =
      std::min<std::uint64_t>(p.limits.maxComputeWorkGroupCount[0],
                              kVisibilityMaxDraws / kVisibilityWorkgroupSize) *
      kVisibilityWorkgroupSize;
  const std::uint64_t bounded_cap =
      std::min({std::uint64_t(kVisibilityMaxDraws), range_cap_in, range_cap_out, dispatch_cap});
  if (bounded_cap < kVisibilityMinDraws) {
    visibility_unsupported_ = true;
    return false;
  }
  visibility_max_draws_ = std::uint32_t(bounded_cap);
  visibility_hw_multi_draw_ = (enabled_device_features_.multiDrawIndirect == VK_TRUE) &&
                              (p.limits.maxDrawIndirectCount > 1u);
  visibility_hw_max_indirect_count_ =
      visibility_hw_multi_draw_ ? p.limits.maxDrawIndirectCount : 1u;

  try {
    const std::array<VkDescriptorSetLayoutBinding, 2> bindings{{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = unsigned(bindings.size());
    sl.pBindings = bindings.data();
    check_allocation(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &visibility_set_layout_),
                     "visibility descriptor set layout");

    const VkPushConstantRange push_range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &visibility_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push_range;
    check_allocation(f.vkCreatePipelineLayout(device, &pl, nullptr, &visibility_layout_),
                     "visibility pipeline layout");

    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = sizeof(visibility_comp_spv);
    sm.pCode = visibility_comp_spv;
    VkShaderModule module{};
    check_allocation(f.vkCreateShaderModule(device, &sm, nullptr, &module),
                     "visibility shader module");
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = module;
    cp.stage.pName = "main";
    cp.layout = visibility_layout_;
    const VkResult r =
        f.vkCreateComputePipelines(device, pipelineCache, 1, &cp, nullptr, &visibility_pipeline_);
    f.vkDestroyShaderModule(device, module, nullptr);
    check_allocation(r, "visibility compute pipeline");

    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &pool_size;
    check_allocation(f.vkCreateDescriptorPool(device, &pi, nullptr, &visibility_pool_),
                     "visibility descriptor pool");

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = visibility_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &visibility_set_layout_;
    check_allocation(f.vkAllocateDescriptorSets(device, &ai, &visibility_set_),
                     "visibility descriptor set");
    return true;
  } catch (const PreloadAllocationFailure &) {
    destroy_visibility();
    visibility_unsupported_ = true;
    return false;
  }
}

void destroy_visibility() noexcept {
  if (!device)
    return;
  if (visibility_pool_)
    f.vkDestroyDescriptorPool(device, std::exchange(visibility_pool_, VK_NULL_HANDLE), nullptr);
  visibility_set_ = VK_NULL_HANDLE;
  if (visibility_pipeline_)
    f.vkDestroyPipeline(device, std::exchange(visibility_pipeline_, VK_NULL_HANDLE), nullptr);
  if (visibility_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(visibility_layout_, VK_NULL_HANDLE), nullptr);
  if (visibility_set_layout_)
    f.vkDestroyDescriptorSetLayout(device, std::exchange(visibility_set_layout_, VK_NULL_HANDLE),
                                   nullptr);
  destroy_buffer(visibility_input_);
  destroy_buffer(visibility_indirect_);
  visibility_descriptor_valid_ = false;
  visibility_last_count_ = 0;
}

bool visibility_draw_eligible(const Scene &s, const Draw &d) const {
  if (recording_backdrop || s.hud || s.frontend_canvas || s.guest_surface_write)
    return false;
  if (!use_native_geometry || !lighting_settings.enabled)
    return false;
  if (!d.model || !d.model->gpu_vertices || d.model->world || d.model->skin)
    return false;
  if (!d.model->geometry || d.model->geometry->indices.empty() ||
      !d.model->geometry->bone_indices.empty())
    return false;
  if (!sun_lit(d) || model_skipped_this_frame(d))
    return false;
  if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height)
    return false;
  if (d.key.blend || d.key.points || d.sky || d.native_sky || d.condition_schematic ||
      d.depth_only || d.scene_color || d.canopy_glass || d.wet_pass || d.effects_color)
    return false;
  if ((d.push.mode[0] & mw34::soft_edges::kSoftEdgeFlag) != 0u)
    return false;
  const auto it = model_buffers.find(d.model->geometry->key);
  if (it == model_buffers.end())
    return false;
  const auto &b = it->second;
  if (d.first > b.index_count || d.count > b.index_count - d.first)
    return false;
  return true;
}

VisibilityPrepared prepare_visibility(const Scene &s,
                                      const std::vector<unsigned> &visibility_flags) {
  VisibilityPrepared out{};
  visibility_last_count_ = 0;
  if (recording_backdrop || !use_native_geometry || !lighting_settings.enabled || s.order.empty())
    return out;

  std::vector<VisibilityCandidate> candidates;
  std::vector<std::size_t> candidate_orders;
  for (std::size_t order_at = 0; order_at < s.order.size(); ++order_at) {
    const auto &o = s.order[order_at];
    if (o.clear)
      continue;
    const auto &d = s.draws[o.index];
    if (!visibility_draw_eligible(s, d))
      continue;
    if (candidates.empty()) {
      out.order_to_command.assign(s.order.size(), kInvalidVisibilityIndex);
      out.order_model_push.resize(s.order.size());
    }
    const unsigned radial_far = uses_world_range(s, d) ? bridge_config.draw_distance : 0u;
    const ModelPush mp = make_model_push(d, radial_far, visibility_flags[o.index]);
    const auto &b = model_buffers.at(d.model->geometry->key);

    VisibilityCandidate c{};
    c.bounds_min = {b.bounds_min[0], b.bounds_min[1], b.bounds_min[2], mp.base.factor[3]};
    c.bounds_max = {b.bounds_max[0], b.bounds_max[1], b.bounds_max[2], 0.0f};
    c.camera0 = {mp.camera[0], mp.camera[1], mp.camera[2], mp.camera[3]};
    c.camera1 = {mp.camera[4], mp.camera[5], mp.camera[6], mp.camera[7]};
    c.camera2 = {mp.camera[8], mp.camera[9], mp.camera[10], mp.camera[11]};
    c.projection = mp.projection;
    c.target = {mp.base.target[0], mp.base.target[1], mp.base.target[2], mp.base.target[3]};
    c.index_count = d.count;
    c.first_index = d.first;
    c.flags = b.bounds_valid ? 1u : 0u;

    out.order_to_command[order_at] = std::uint32_t(candidates.size());
    out.order_model_push[order_at] = mp;
    candidates.push_back(c);
    candidate_orders.push_back(order_at);
  }

  if (candidates.empty())
    return {};

  if (!visibility_enabled_for_test_ || candidates.size() < kVisibilityMinDraws ||
      !init_visibility()) {
    indirect_visibility_counters.direct_fallbacks += candidates.size();
    return {};
  }

  if (candidates.size() > visibility_max_draws_) {
    const std::size_t overflow = candidates.size() - visibility_max_draws_;
    for (std::size_t idx = visibility_max_draws_; idx < candidate_orders.size(); ++idx)
      out.order_to_command[candidate_orders[idx]] = kInvalidVisibilityIndex;
    candidates.resize(visibility_max_draws_);
    indirect_visibility_counters.direct_fallbacks += overflow;
  }

  const VkDeviceSize input_bytes = VkDeviceSize(candidates.size()) * sizeof(VisibilityCandidate);
  const VkDeviceSize indirect_bytes =
      VkDeviceSize(candidates.size()) * sizeof(VkDrawIndexedIndirectCommand);
  try {
    if (!visibility_input_.buffer || visibility_input_.size < input_bytes ||
        !visibility_indirect_.buffer || visibility_indirect_.size < indirect_bytes)
      visibility_descriptor_valid_ = false;
    ensure(visibility_input_, input_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    ensure_device_buffer(visibility_indirect_, indirect_bytes,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         false);
  } catch (const PreloadAllocationFailure &) {
    visibility_descriptor_valid_ = false;
    indirect_visibility_counters.direct_fallbacks += candidates.size();
    return {};
  }

  std::memcpy(visibility_input_.mapped, candidates.data(), size_t(input_bytes));

  if (!visibility_descriptor_valid_) {
    const std::array<VkDescriptorBufferInfo, 2> infos{{
        {visibility_input_.buffer, 0, visibility_input_.size},
        {visibility_indirect_.buffer, 0, visibility_indirect_.size},
    }};
    std::array<VkWriteDescriptorSet, 2> writes{};
    for (unsigned b = 0; b < 2; ++b) {
      writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[b].dstSet = visibility_set_;
      writes[b].dstBinding = b;
      writes[b].descriptorCount = 1;
      writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[b].pBufferInfo = &infos[b];
    }
    f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
    visibility_descriptor_valid_ = true;
  }

  out.count = std::uint32_t(candidates.size());
  visibility_last_count_ = out.count;
  return out;
}

void record_visibility(const VisibilityPrepared &prep) {
  if (!prep.count)
    return;
  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, visibility_pipeline_);
  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, visibility_layout_, 0, 1,
                            &visibility_set_, 0, nullptr);
  f.vkCmdPushConstants(cmd, visibility_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       sizeof(prep.count), &prep.count);
  const std::uint32_t groups =
      (prep.count + kVisibilityWorkgroupSize - 1u) / kVisibilityWorkgroupSize;
  f.vkCmdDispatch(cmd, groups, 1u, 1u);

  VkBufferMemoryBarrier mb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
  mb.srcQueueFamilyIndex = mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  mb.buffer = visibility_indirect_.buffer;
  mb.offset = 0;
  mb.size = VkDeviceSize(prep.count) * sizeof(VkDrawIndexedIndirectCommand);
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 0, nullptr, 1, &mb, 0, nullptr);

  ++indirect_visibility_counters.dispatches;
  indirect_visibility_counters.admitted_draws += prep.count;
}

std::uint32_t visibility_active_max_indirect_count() const noexcept {
  return (visibility_hw_multi_draw_ && visibility_multi_draw_enabled_for_test_)
             ? visibility_hw_max_indirect_count_
             : 1u;
}

public:
void set_indirect_visibility_enabled_for_test(bool enabled) noexcept {
  visibility_enabled_for_test_ = enabled;
}
void set_multi_draw_indirect_enabled_for_test(bool enabled) noexcept {
  visibility_multi_draw_enabled_for_test_ = enabled;
}
bool multi_draw_indirect_supported_for_test() const noexcept { return visibility_hw_multi_draw_; }
// Diagnostic-only readback of the last scene's GPU-generated indirect commands.
// Never called by live rendering.
std::vector<VkDrawIndexedIndirectCommand> probe_visibility_commands_for_test() {
  settle();
  if (!device || !visibility_indirect_.buffer || !visibility_last_count_)
    return {};
  const VkDeviceSize bytes =
      VkDeviceSize(visibility_last_count_) * sizeof(VkDrawIndexedIndirectCommand);
  ensure(readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

  check(f.vkResetCommandPool(device, commandPool, 0), "reset visibility probe pool");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &bi), "begin visibility probe");
  const VkBufferCopy copy{0, 0, bytes};
  f.vkCmdCopyBuffer(cmd, visibility_indirect_.buffer, readback.buffer, 1, &copy);
  VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &hb, 0, nullptr, 0, nullptr);
  check(f.vkEndCommandBuffer(cmd), "end visibility probe");
  check(f.vkResetFences(device, 1, &fence), "reset visibility probe fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &si, fence), "submit visibility probe");
  check(f.vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ULL), "wait visibility probe");

  std::vector<VkDrawIndexedIndirectCommand> result(visibility_last_count_);
  std::memcpy(result.data(), readback.mapped, size_t(bytes));
  return result;
}

private:
