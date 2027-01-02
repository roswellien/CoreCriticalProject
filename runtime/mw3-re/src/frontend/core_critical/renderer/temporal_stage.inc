// Included inside mw34::vkscene::Renderer. Owns FidelityFX P2b temporal inputs:
// - Render-only Halton(2,3) per-view jitter state (main and zoom views)
// - Internal-resolution sampled depth capture (R32_SFLOAT, reversed near/z)
// - Depth-tested static-scenery ownership mask pass (R8_UNORM)
// - Reactive pass (R8_UNORM): how much of each pixel's colour came from blended draws
// - Motion vector (RG32_SFLOAT) and validity (R8_UNORM) compute pass, which also
//   resolves the FSR motion and reactive inputs with labelled fallbacks
//
// Zero allocations, pipelines, or commands are created when
// bridge_config.temporal_inputs is false.

struct TemporalJitterViewState {
  std::uint32_t phase_index{0};
  std::uint32_t phase_count{8};
  std::array<float, 2> applied_offset{0.f, 0.f};
  std::uint32_t applied_phase{0};
  std::uint32_t applied_phase_count{0};
  bool latched_this_frame{false};
  bool unjittered_readback_this_frame{false};
};

std::array<TemporalJitterViewState, 2> temporal_jitter_{};
bool temporal_world_open_{false};
bool temporal_frame_poisoned_{false};
bool temporal_depth_captured_this_frame_{false};
bool temporal_mask_initialized_this_frame_{false};

VkShaderModule temporal_mask_frag_{};
VkShaderModule temporal_model_vert_{};
VkShaderModule temporal_object_mask_frag_{};
VkRenderPass temporal_mask_render_pass_{};
std::unordered_map<std::uint64_t, VkPipeline> temporal_mask_pipelines_;

// What a blended draw's coverage is measured from. The values are the
// kReactiveMode specialization constant in temporal_mask.frag.
enum class TemporalReactiveMode : std::uint32_t {
  none = 0,        // ownership pass, not a reactive draw
  alpha = 1,       // source-alpha blending
  light = 2,       // added, brightening or subtracted light
  multiply = 3,    // darkens what is behind it
  procedural = 4,  // the colour shader draws the shape; this pass uses vertex alpha
};

// Reactive replay target: coverage of the blended draws, combined with MAX.
VkRenderPass temporal_reactive_render_pass_{};
VkFramebuffer temporal_reactive_framebuffer_{};
Image temporal_reactive_{};
VkImageLayout temporal_reactive_layout_{VK_IMAGE_LAYOUT_UNDEFINED};

// Resolved FSR inputs, written by temporal_motion.comp. fallback_reason says why
// a pixel has no trusted motion (0 = real motion); see the shader for the codes.
Image temporal_fsr_motion_{};
Image temporal_fsr_reactive_{};
Image temporal_fallback_reason_{};
VkImageLayout temporal_fsr_motion_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_fsr_reactive_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_fallback_reason_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
// Per view role: no usable camera pair this frame, so an upscaler must reset.
std::array<bool, 2> temporal_reset_required_{true, true};

struct TemporalObjectUniform {
  std::array<float, 4> prev_world0{};
  std::array<float, 4> prev_world1{};
  std::array<float, 4> prev_world2{};
  std::array<std::uint32_t, 4> skin{}; // currBoneOffset, geomWordOffset, skinned, prevBoneOffset
  std::array<std::uint32_t, 4> meta{}; // x = objectId (>=2 = per-frame moving GPU object ID)
};
static_assert(sizeof(TemporalObjectUniform) == 80);

static constexpr std::uint32_t kMaxTemporalObjectId = 1u << 24;

// The moving objects numbered this frame. Each object's number itself is kept in model_history.
struct TemporalObjectRegistry {
  std::vector<mw34::temporal::ModelObjectKey> keys;
  std::uint64_t frame_numbering{1};
  void clear() noexcept {
    keys.clear();
    ++frame_numbering;
  }
};

struct TemporalObjectPrep {
  std::vector<std::uint8_t> owner_mode; // 0 = none, 3 = main object (64), 4 = zoom object (192)
  std::vector<VkDescriptorSet> sets;
  VkDescriptorSet rigid_zero_set{VK_NULL_HANDLE};
  std::uint32_t rigid_zero_offset{0u};
};

VkDescriptorSetLayout temporal_object_set_layout_{};
VkPipelineLayout temporal_object_layout_{};
VkDeviceSize temporal_object_stride_{0};

// temporal_motion.comp writes five images. Vulkan only guarantees four per stage.
static constexpr std::uint32_t kMotionStorageImages = 5;
VkDescriptorSetLayout temporal_motion_set_layout_{};
VkPipelineLayout temporal_motion_layout_{};
VkPipeline temporal_motion_pipeline_{};
Buffer temporal_depth_transfer_{};
VkDeviceSize temporal_object_validity_max_range_{0};
std::unique_ptr<TemporalObjectRegistry> temporal_object_registry_;
// Records the ownership and reactive replays while the render thread records the picture.
RecordingHelper temporal_replay_helper_;

Image temporal_depth_{};
Image temporal_owner_mask_{};
Image temporal_prev_pos_{};
Image temporal_owner_depth_{};
Image temporal_motion_{};
Image temporal_validity_{};
VkFramebuffer temporal_mask_framebuffer_{};
VkExtent2D temporal_extent_{};
VkImageLayout temporal_depth_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_owner_mask_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_prev_pos_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_owner_depth_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_motion_layout_state_{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout temporal_validity_layout_{VK_IMAGE_LAYOUT_UNDEFINED};
bool temporal_motion_descriptor_valid_{false};
std::uint64_t temporal_allocation_count_{0};
std::unique_ptr<mw34::temporal::TemporalFrameDiagnostics> temporal_frame_diag_;

bool temporal_dump_diagnostics_enabled() const noexcept {
  return bridge_config.temporal_inputs && !bridge_config.temporal_dump_frames.empty();
}

void reset_temporal_frame_diagnostics() noexcept {
  if (temporal_frame_diag_)
    temporal_frame_diag_->reset();
}

void reset_temporal_object_registry() noexcept {
  if (temporal_object_registry_)
    temporal_object_registry_->clear();
}

// Assigns a per-frame exact-float moving GPU object ID in [2, kMaxTemporalObjectId],
// or returns 0u if the exact-float ID space or GPU storage range is exhausted.
// The object must have been observed by model_history this frame.
std::uint32_t register_temporal_object_key(const mw34::temporal::ModelObjectKey &key) {
  if (!temporal_object_registry_)
    temporal_object_registry_ = std::make_unique<TemporalObjectRegistry>();
  auto &reg = *temporal_object_registry_;
  auto *number = model_history.object_number(key);
  if (!number)
    return 0u;
  if (number->frame_numbering == reg.frame_numbering)
    return number->id;
  const std::uint64_t next_id = 2ULL + reg.keys.size();
  const std::uint64_t needed_bytes = (reg.keys.size() + 1ULL) * sizeof(std::uint32_t);
  if (next_id > kMaxTemporalObjectId ||
      (temporal_object_validity_max_range_ && needed_bytes > temporal_object_validity_max_range_))
    return 0u;
  const auto id = std::uint32_t(next_id);
  reg.keys.push_back(key);
  *number = {reg.frame_numbering, id};
  return id;
}

VkExtent2D internal_world_extent() const noexcept {
  if (worldColor.image && !reduced_world_active)
    return {alternate_width, alternate_height};
  return {rw, rh};
}

VkExtent2D output_world_extent() const noexcept {
  const auto samples = sample_grid();
  const unsigned out_w = (reduced_world_active ? alternate_width : rw) / samples.x;
  const unsigned out_h = (reduced_world_active ? alternate_height : rh) / samples.y;
  return {out_w, out_h};
}

void reset_temporal_jitter(int role = -1) noexcept {
  for (int r = 0; r < 2; ++r) {
    if (role >= 0 && role != r)
      continue;
    temporal_jitter_[r].phase_index = 0;
    temporal_jitter_[r].applied_offset = {0.f, 0.f};
    temporal_jitter_[r].applied_phase = 0;
    temporal_jitter_[r].applied_phase_count = 0;
    temporal_jitter_[r].latched_this_frame = false;
    temporal_jitter_[r].unjittered_readback_this_frame = false;
  }
}

void poison_temporal_frame(mw34::temporal::Reset reason) noexcept {
  if (!bridge_config.temporal_inputs)
    return;
  temporal_frame_poisoned_ = true;
  temporal_world_open_ = false;
  temporal_depth_captured_this_frame_ = false;
  temporal_mask_initialized_this_frame_ = false;
  invalidate_camera_history(reason);
}

// The camera history a draw belongs to: 0 main view, 1 zoom view, -1 neither.
static int temporal_view_role(const Draw &d) noexcept {
  if (d.main_camera_pass)
    return 0;
  if (!d.producer_view.present)
    return -1;
  if (d.producer_view.purpose == ::platform::ProducerPurpose::MainWorld)
    return 0;
  if (d.producer_view.purpose == ::platform::ProducerPurpose::WorldZoom)
    return 1;
  return -1;
}

int temporal_jitter_role_for_draw(const Scene &s, const Draw &d) const noexcept {
  if (s.hud || s.frontend_canvas || s.guest_surface_write || d.depth_only || d.wet_pass ||
      d.canopy_glass || d.effects_color)
    return -1;
  return temporal_view_role(d);
}

// Detect per-view mixing of jittered world scenes (readback_out = false) and
// unjittered readback scenes (readback_out = true) before command recording so
// poisoning never happens mid-recording. Returns which views the scene draws.
std::array<bool, 2> check_temporal_jitter_scene_mix(const Scene &s, bool readback_out) noexcept {
  std::array<bool, 2> seen_role{false, false};
  for (const auto &d : s.draws) {
    if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height ||
        model_skipped_this_frame(d))
      continue;
    const int role = temporal_jitter_role_for_draw(s, d);
    if (role >= 0)
      seen_role[std::size_t(role)] = true;
  }
  for (unsigned role = 0; role < 2; ++role) {
    if (!seen_role[role])
      continue;
    auto &state = temporal_jitter_[role];
    if (readback_out) {
      if (state.latched_this_frame) {
        poison_temporal_frame(mw34::temporal::Reset::external_write);
        return {};
      }
      state.unjittered_readback_this_frame = true;
    } else if (state.unjittered_readback_this_frame) {
      poison_temporal_frame(mw34::temporal::Reset::external_write);
      return {};
    }
  }
  return seen_role;
}

std::uint32_t jitter_phase_this_frame(unsigned role, std::uint32_t count) const noexcept {
  // FSR rebuilds the main view and the zoom window in one pass and is told one jitter, the main
  // view's.
  const bool follows_main_view = bridge_config.fsr && role == 1;
  const auto &state = temporal_jitter_[follows_main_view ? 0 : role];
  if (state.latched_this_frame)
    return state.applied_phase;
  return state.phase_count == count ? state.phase_index % count : 0;
}

std::array<float, 2> latch_temporal_jitter_for_role(unsigned role) noexcept {
  if (!bridge_config.temporal_jitter || role >= 2)
    return {0.f, 0.f};
  auto &state = temporal_jitter_[role];
  if (!state.latched_this_frame) {
    const auto internal = internal_world_extent();
    const auto output = output_world_extent();
    const std::uint32_t count =
        mw34::temporal::jitter_phase_count(internal.width, output.width);
    if (state.phase_count != count) {
      state.phase_index = 0;
      state.phase_count = count;
    }
    state.applied_phase = jitter_phase_this_frame(role, count);
    state.applied_phase_count = count;
    state.applied_offset = mw34::temporal::halton_jitter(state.applied_phase, count);
    state.latched_this_frame = true;
  }
  return state.applied_offset;
}

std::array<float, 2> temporal_jitter_for_draw(const Scene &s, const Draw &d,
                                              bool readback_out) noexcept {
  if (!bridge_config.temporal_jitter || !temporal_world_open_ || temporal_frame_poisoned_ ||
      readback_out)
    return {0.f, 0.f};
  const int role = temporal_jitter_role_for_draw(s, d);
  if (role < 0)
    return {0.f, 0.f};
  return latch_temporal_jitter_for_role(unsigned(role));
}

std::array<mw34::temporal::AppliedJitter, 2> current_applied_temporal_jitter() noexcept {
  std::array<mw34::temporal::AppliedJitter, 2> out{};
  if (!bridge_config.temporal_jitter || temporal_frame_poisoned_)
    return out;
  for (unsigned role = 0; role < 2; ++role) {
    if (temporal_jitter_[role].latched_this_frame) {
      out[role] = {temporal_jitter_[role].applied_offset,
                   temporal_jitter_[role].applied_phase,
                   temporal_jitter_[role].applied_phase_count};
    } else if (temporal_jitter_[role].unjittered_readback_this_frame) {
      // Readback-only views rasterized unjittered (0, 0). Record exact zero
      // applied jitter so Snapshot and temporal_motion.comp match rasterization.
      out[role] = {{0.f, 0.f}, 0u, 0u};
    } else {
      const auto internal = internal_world_extent();
      const auto output = output_world_extent();
      const std::uint32_t count =
          mw34::temporal::jitter_phase_count(internal.width, output.width);
      const std::uint32_t phase = jitter_phase_this_frame(role, count);
      out[role] = {mw34::temporal::halton_jitter(phase, count), phase, count};
    }
  }
  return out;
}

void advance_temporal_jitter_after_frame() noexcept {
  if (!bridge_config.temporal_jitter) {
    reset_temporal_jitter();
    return;
  }
  const auto &pairs = camera_history.pairs();
  if (pairs.empty()) {
    reset_temporal_jitter();
    return;
  }
  for (unsigned role = 0; role < 2; ++role) {
    auto &state = temporal_jitter_[role];
    const mw34::temporal::Pair *found = nullptr;
    for (const auto &[view, pair] : pairs) {
      if (view.role == role) {
        found = &pair;
        break;
      }
    }
    if (!found || !found->current) {
      reset_temporal_jitter(int(role));
      continue;
    }
    if (state.unjittered_readback_this_frame && !state.latched_this_frame) {
      if (found->reset == mw34::temporal::Reset::changed)
        state.phase_index = 0;
      state.latched_this_frame = false;
      state.unjittered_readback_this_frame = false;
      continue;
    }
    const std::uint32_t count =
        found->current->jitter_phase_count ? found->current->jitter_phase_count : 8u;
    state.phase_count = count;
    // A mid-flight discontinuity (cut/projection change) resets the next frame
    // back to phase 0; a first/transition frame already rendered at phase 0 so
    // it advances cleanly to phase 1.
    if (found->reset == mw34::temporal::Reset::changed)
      state.phase_index = 0;
    else
      state.phase_index = (found->current->jitter_phase + 1u) % count;
    state.latched_this_frame = false;
    state.unjittered_readback_this_frame = false;
  }
}

void init_temporal() {
  if (!bridge_config.temporal_inputs || temporal_motion_pipeline_)
    return;
  unsigned count = 0;
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
  if (!(families.at(family).queueFlags & VK_QUEUE_COMPUTE_BIT))
    throw std::runtime_error("Temporal inputs require a Vulkan compute queue");

  VkFormatProperties depth_props{}, mask_props{}, motion_props{}, copy_props{}, prev_pos_props{};
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_D32_SFLOAT, &depth_props);
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8_UNORM, &mask_props);
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R32G32_SFLOAT, &motion_props);
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R32G32B32A32_SFLOAT, &prev_pos_props);
  if (!(depth_props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
    throw std::runtime_error("Temporal inputs require sampled D32_SFLOAT depth");
  f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R32_SFLOAT, &copy_props);
  if (!(copy_props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
    throw std::runtime_error("Temporal inputs require sampled R32_SFLOAT depth");
  constexpr VkFormatFeatureFlags mask_need =
      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
      VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
  if ((mask_props.optimalTilingFeatures & mask_need) != mask_need)
    throw std::runtime_error("Temporal inputs require R8_UNORM attachment/sampled/storage support");
  constexpr VkFormatFeatureFlags prev_pos_need =
      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  if ((prev_pos_props.optimalTilingFeatures & prev_pos_need) != prev_pos_need)
    throw std::runtime_error(
        "Temporal inputs require R32G32B32A32_SFLOAT attachment/sampled support");
  constexpr VkFormatFeatureFlags motion_need =
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
  if ((motion_props.optimalTilingFeatures & motion_need) != motion_need)
    throw std::runtime_error("Temporal inputs require R32G32_SFLOAT sampled/storage support");

  try {
    {
      VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      sm.codeSize = sizeof(temporal_mask_frag_spv);
      sm.pCode = temporal_mask_frag_spv;
      check(f.vkCreateShaderModule(device, &sm, nullptr, &temporal_mask_frag_),
            "temporal mask fragment shader");
      if (use_native_geometry) {
        sm.codeSize = sizeof(temporal_model_vert_spv);
        sm.pCode = temporal_model_vert_spv;
        check(f.vkCreateShaderModule(device, &sm, nullptr, &temporal_model_vert_),
              "temporal model vertex shader");
        sm.codeSize = sizeof(temporal_object_mask_frag_spv);
        sm.pCode = temporal_object_mask_frag_spv;
        check(f.vkCreateShaderModule(device, &sm, nullptr, &temporal_object_mask_frag_),
              "temporal object mask fragment shader");
      }
    }
    VkPhysicalDeviceProperties temporal_props{};
    f.vkGetPhysicalDeviceProperties(gpu, &temporal_props);
    temporal_object_validity_max_range_ = temporal_props.limits.maxStorageBufferRange;
    const std::uint32_t limit_for_test = storage_image_limit_for_test.load();
    const std::uint32_t storage_image_limit =
        limit_for_test ? limit_for_test
                       : temporal_props.limits.maxPerStageDescriptorStorageImages;
    if (storage_image_limit < kMotionStorageImages)
      throw std::runtime_error("Temporal inputs require at least 5 compute storage images");
    if (use_native_geometry) {
      if (temporal_props.limits.maxPerStageDescriptorStorageBuffers < 3)
        throw std::runtime_error(
            "Temporal moving GPU models require at least 3 vertex-stage storage buffers");
      const VkDeviceSize align =
          std::max<VkDeviceSize>(1, temporal_props.limits.minUniformBufferOffsetAlignment);
      temporal_object_stride_ =
          ((sizeof(TemporalObjectUniform) + align - 1) / align) * align;

      const std::array<VkDescriptorSetLayoutBinding, 4> obj_bindings{{
          {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
      }};
      VkDescriptorSetLayoutCreateInfo osl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      osl.bindingCount = unsigned(obj_bindings.size());
      osl.pBindings = obj_bindings.data();
      check(f.vkCreateDescriptorSetLayout(device, &osl, nullptr, &temporal_object_set_layout_),
            "temporal object set layout");

      const std::array<VkDescriptorSetLayout, 2> obj_sets{setLayout, temporal_object_set_layout_};
      VkPushConstantRange obj_pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(ModelPush)};
      VkPipelineLayoutCreateInfo opl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      opl.setLayoutCount = unsigned(obj_sets.size());
      opl.pSetLayouts = obj_sets.data();
      opl.pushConstantRangeCount = 1;
      opl.pPushConstantRanges = &obj_pr;
      check(f.vkCreatePipelineLayout(device, &opl, nullptr, &temporal_object_layout_),
            "temporal object pipeline layout");
    }
    {
      std::array<VkAttachmentDescription, 3> at{};
      at[0].format = VK_FORMAT_R8_UNORM;
      at[0].samples = VK_SAMPLE_COUNT_1_BIT;
      at[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      at[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      at[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

      at[1].format = VK_FORMAT_R32G32B32A32_SFLOAT;
      at[1].samples = VK_SAMPLE_COUNT_1_BIT;
      at[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      at[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      at[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      at[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      at[1].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      at[1].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

      at[2].format = VK_FORMAT_D32_SFLOAT;
      at[2].samples = VK_SAMPLE_COUNT_1_BIT;
      at[2].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      at[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      at[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      at[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      at[2].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      at[2].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

      const std::array<VkAttachmentReference, 2> cr{
          {{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
           {1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}}};
      VkAttachmentReference dr{2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
      VkSubpassDescription sp{};
      sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
      sp.colorAttachmentCount = unsigned(cr.size());
      sp.pColorAttachments = cr.data();
      sp.pDepthStencilAttachment = &dr;
      VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
      rpi.attachmentCount = unsigned(at.size());
      rpi.pAttachments = at.data();
      rpi.subpassCount = 1;
      rpi.pSubpasses = &sp;
      check(f.vkCreateRenderPass(device, &rpi, nullptr, &temporal_mask_render_pass_),
            "temporal mask render pass");
      // A single MAX-blended colour target avoids requiring independentBlend.
      std::array<VkAttachmentDescription, 2> reactive_at{at[0], at[2]};
      reactive_at[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      reactive_at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      const VkAttachmentReference reactive_cr{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
      const VkAttachmentReference reactive_dr{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
      sp.colorAttachmentCount = 1;
      sp.pColorAttachments = &reactive_cr;
      sp.pDepthStencilAttachment = &reactive_dr;
      rpi.attachmentCount = unsigned(reactive_at.size());
      rpi.pAttachments = reactive_at.data();
      check(f.vkCreateRenderPass(device, &rpi, nullptr, &temporal_reactive_render_pass_),
            "temporal reactive render pass");
    }
    {
      const std::array<VkDescriptorSetLayoutBinding, 12> bindings{{
          {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {10, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      }};
      VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      sl.bindingCount = unsigned(bindings.size());
      sl.pBindings = bindings.data();
      check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &temporal_motion_set_layout_),
            "temporal motion set layout");

      VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      pl.setLayoutCount = 1;
      pl.pSetLayouts = &temporal_motion_set_layout_;
      check(f.vkCreatePipelineLayout(device, &pl, nullptr, &temporal_motion_layout_),
            "temporal motion pipeline layout");

      VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      sm.codeSize = sizeof(temporal_motion_comp_spv);
      sm.pCode = temporal_motion_comp_spv;
      VkShaderModule comp{};
      check(f.vkCreateShaderModule(device, &sm, nullptr, &comp),
            "temporal motion compute shader");
      VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      cp.stage.module = comp;
      cp.stage.pName = "main";
      cp.layout = temporal_motion_layout_;
      const VkResult r = f.vkCreateComputePipelines(device, pipelineCache, 1, &cp, nullptr,
                                                    &temporal_motion_pipeline_);
      f.vkDestroyShaderModule(device, comp, nullptr);
      check(r, "temporal motion compute pipeline");
    }
  } catch (...) {
    destroy_temporal();
    throw;
  }
}

void destroy_temporal_targets() noexcept {
  if (!device)
    return;
  if (temporal_mask_framebuffer_)
    f.vkDestroyFramebuffer(device, std::exchange(temporal_mask_framebuffer_, VK_NULL_HANDLE),
                           nullptr);
  if (temporal_reactive_framebuffer_)
    f.vkDestroyFramebuffer(device, std::exchange(temporal_reactive_framebuffer_, VK_NULL_HANDLE),
                           nullptr);
  for (Image *img : {&temporal_depth_, &temporal_owner_mask_, &temporal_prev_pos_,
                     &temporal_owner_depth_, &temporal_motion_, &temporal_validity_,
                     &temporal_reactive_, &temporal_fsr_motion_, &temporal_fsr_reactive_,
                     &temporal_fallback_reason_})
    destroy_range_image(*img);
  destroy_buffer(temporal_depth_transfer_);
  temporal_extent_ = {};
  temporal_reactive_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_fsr_motion_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_fsr_reactive_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_fallback_reason_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_reset_required_ = {true, true};
  temporal_depth_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_owner_mask_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_prev_pos_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_owner_depth_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_motion_layout_state_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_validity_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  temporal_motion_descriptor_valid_ = false;
  temporal_depth_captured_this_frame_ = false;
  temporal_mask_initialized_this_frame_ = false;
  model_history.clear();
  reset_temporal_object_registry();
}

void destroy_temporal() noexcept {
  if (!device)
    return;
  destroy_temporal_targets();
  destroy_temporal_slot_data(temporal_slot_);
  temporal_object_registry_.reset();
  temporal_object_validity_max_range_ = 0;
  if (temporal_object_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(temporal_object_layout_, VK_NULL_HANDLE),
                              nullptr);
  if (temporal_object_set_layout_)
    f.vkDestroyDescriptorSetLayout(
        device, std::exchange(temporal_object_set_layout_, VK_NULL_HANDLE), nullptr);
  for (auto &[key, p] : temporal_mask_pipelines_)
    f.vkDestroyPipeline(device, p, nullptr);
  temporal_mask_pipelines_.clear();
  if (temporal_reactive_render_pass_)
    f.vkDestroyRenderPass(device, std::exchange(temporal_reactive_render_pass_, VK_NULL_HANDLE),
                          nullptr);
  if (temporal_mask_render_pass_)
    f.vkDestroyRenderPass(device, std::exchange(temporal_mask_render_pass_, VK_NULL_HANDLE),
                          nullptr);
  if (temporal_mask_frag_)
    f.vkDestroyShaderModule(device, std::exchange(temporal_mask_frag_, VK_NULL_HANDLE), nullptr);
  if (temporal_model_vert_)
    f.vkDestroyShaderModule(device, std::exchange(temporal_model_vert_, VK_NULL_HANDLE), nullptr);
  if (temporal_object_mask_frag_)
    f.vkDestroyShaderModule(device, std::exchange(temporal_object_mask_frag_, VK_NULL_HANDLE),
                            nullptr);
  if (temporal_motion_pipeline_)
    f.vkDestroyPipeline(device, std::exchange(temporal_motion_pipeline_, VK_NULL_HANDLE), nullptr);
  if (temporal_motion_layout_)
    f.vkDestroyPipelineLayout(device, std::exchange(temporal_motion_layout_, VK_NULL_HANDLE),
                              nullptr);
  if (temporal_motion_set_layout_)
    f.vkDestroyDescriptorSetLayout(
        device, std::exchange(temporal_motion_set_layout_, VK_NULL_HANDLE), nullptr);
}

void ensure_temporal_targets(unsigned w, unsigned h) {
  if (!bridge_config.temporal_inputs || !w || !h || target_frontend)
    return;
  init_temporal();
  if (temporal_depth_.image && temporal_extent_.width == w && temporal_extent_.height == h)
    return;
  settle();
  destroy_temporal_targets();
  try {
    // The output attachment is overwritten by HUD at 100% scale, so retain a
    // stable R32 copy for later consumers. D32 transfers carry identical float
    // bits through a buffer; no guest 16-bit conversion or depth remap occurs.
    image(temporal_depth_.image, temporal_depth_.memory, temporal_depth_.view, w, h,
          VK_FORMAT_R32_SFLOAT,
          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    ensure(temporal_depth_transfer_, VkDeviceSize(w) * h * sizeof(float),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    // Diagnostic and authored-test readbacks both inspect ownership bytes.
    const VkImageUsageFlags owner_mask_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT;
    image(temporal_owner_mask_.image, temporal_owner_mask_.memory, temporal_owner_mask_.view, w, h,
          VK_FORMAT_R8_UNORM, owner_mask_usage,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    image(temporal_prev_pos_.image, temporal_prev_pos_.memory, temporal_prev_pos_.view, w, h,
          VK_FORMAT_R32G32B32A32_SFLOAT,
          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    image(temporal_owner_depth_.image, temporal_owner_depth_.memory, temporal_owner_depth_.view, w,
          h, VK_FORMAT_D32_SFLOAT,
          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, TargetFaultKind::none, false);
    image(temporal_motion_.image, temporal_motion_.memory, temporal_motion_.view, w, h,
          VK_FORMAT_R32G32_SFLOAT,
          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    image(temporal_validity_.image, temporal_validity_.memory, temporal_validity_.view, w, h,
          VK_FORMAT_R8_UNORM,
          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    image(temporal_reactive_.image, temporal_reactive_.memory, temporal_reactive_.view, w, h,
          VK_FORMAT_R8_UNORM, owner_mask_usage, VK_IMAGE_ASPECT_COLOR_BIT,
          1, nullptr, TargetFaultKind::none, false);
    for (auto [img, format] : {std::pair{&temporal_fsr_motion_, VK_FORMAT_R32G32_SFLOAT},
                               std::pair{&temporal_fsr_reactive_, VK_FORMAT_R8_UNORM},
                               std::pair{&temporal_fallback_reason_, VK_FORMAT_R8_UNORM}})
      image(img->image, img->memory, img->view, w, h, format,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
    const VkImageView views[]{temporal_owner_mask_.view, temporal_prev_pos_.view,
                              temporal_owner_depth_.view};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = temporal_mask_render_pass_;
    fi.attachmentCount = 3;
    fi.pAttachments = views;
    fi.width = w;
    fi.height = h;
    fi.layers = 1;
    check(f.vkCreateFramebuffer(device, &fi, nullptr, &temporal_mask_framebuffer_),
          "temporal mask framebuffer");
    const VkImageView reactive_views[]{temporal_reactive_.view, temporal_owner_depth_.view};
    fi.renderPass = temporal_reactive_render_pass_;
    fi.attachmentCount = 2;
    fi.pAttachments = reactive_views;
    check(f.vkCreateFramebuffer(device, &fi, nullptr, &temporal_reactive_framebuffer_),
          "temporal reactive framebuffer");
    temporal_extent_ = {w, h};
    temporal_motion_descriptor_valid_ = true;
    ++temporal_allocation_count_;
  } catch (...) {
    destroy_temporal_targets();
    throw;
  }
}

// ensure_temporal_targets() for a frame that is being drawn: FSR may give way when the images do
// not fit in video memory. The frame then goes on as one without a camera.
bool temporal_targets_ready(unsigned w, unsigned h) {
  if (fsr_failed_)
    return false;
  try {
    if (fsr_failure_for_test == FsrFailureForTest::inputs)
      throw std::runtime_error("input image failure asked for by a check");
    ensure_temporal_targets(w, h);
    return true;
  } catch (const std::exception &error) {
    give_up_on_fsr(error);
    poison_temporal_frame(mw34::temporal::Reset::missing);
    return false;
  }
}

VkPipeline temporal_mask_pipeline(const PipelineKey &k, bool model, bool world, bool lit,
                                  bool native_geometry, bool clockwise_front, unsigned owner_mode,
                                  bool native_alpha = false,
                                  TemporalReactiveMode reactive_mode = TemporalReactiveMode::none) {
    const bool reactive = reactive_mode != TemporalReactiveMode::none;
  const bool object_motion = owner_mode == 3u || owner_mode == 4u;
  // Unlit gpu_vertices draws have no valid sunSet at set 1, so route them
  // through temporal_model_vert_ with a zeroed rigid TemporalObjectUniform
  // instead of nativeGeometryVert.
    const bool use_temporal_model_vert = object_motion || (native_geometry && !lit && !world &&
                                                           temporal_model_vert_ != VK_NULL_HANDLE);
  const std::uint64_t key =
      (std::uint64_t(k.zenable) << 0) | (std::uint64_t(k.zfunc) << 8) |
      (std::uint64_t(k.zwrite) << 16) | (std::uint64_t(k.cull) << 24) |
      (std::uint64_t(k.points) << 32) | (model ? (1ULL << 40) : 0ULL) |
      (world ? (1ULL << 41) : 0ULL) | (lit ? (1ULL << 42) : 0ULL) |
      (native_geometry ? (1ULL << 43) : 0ULL) | (clockwise_front ? (1ULL << 44) : 0ULL) |
        (std::uint64_t(owner_mode & 7U) << 45) | (native_alpha ? (1ULL << 48) : 0ULL) |
        (std::uint64_t(reactive_mode) << 49);
  auto it = temporal_mask_pipelines_.find(key);
  if (it != temporal_mask_pipelines_.end())
    return it->second;

  const float owner_val = owner_mode == 1u   ? (128.0f / 255.0f)
                          : owner_mode == 2u ? 1.0f
                          : owner_mode == 3u ? (64.0f / 255.0f)
                          : owner_mode == 4u ? (192.0f / 255.0f)
                            : owner_mode == 5u ? (32.0f / 255.0f)
                                             : 0.0f;
    struct Specialization {
        float owner_value;
        std::uint32_t reactive_mode;
    };
    const Specialization values{owner_val, std::uint32_t(reactive_mode)};
    const std::array<VkSpecializationMapEntry, 2> spec_entries{
        {{0, offsetof(Specialization, owner_value), sizeof(values.owner_value)},
         {1, offsetof(Specialization, reactive_mode), sizeof(values.reactive_mode)}}};
    const VkSpecializationInfo spec_info{unsigned(spec_entries.size()), spec_entries.data(),
                                         sizeof(values), &values};

  std::array<VkPipelineShaderStageCreateInfo, 2> st{};
  st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  st[0].module = lit ? (world ? sunWorldVert : (model ? sunModelVert : sunTlVert))
                     : (world ? worldVert : (model ? modelVert : vert));
  if (native_geometry)
    st[0].module = nativeGeometryVert;
  if (use_temporal_model_vert)
    st[0].module = temporal_model_vert_;
    if (native_alpha)
        st[0].module = nativeAlphaVert;
  st[0].pName = "main";
  st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  st[1].module = object_motion ? temporal_object_mask_frag_ : temporal_mask_frag_;
  st[1].pName = "main";
  st[1].pSpecializationInfo = &spec_info;

  VkVertexInputBindingDescription vb{0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
  const std::array<VkVertexInputAttributeDescription, 4> va{
      {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
       {1, 0, VK_FORMAT_R32_UINT, 16},
       {2, 0, VK_FORMAT_R32_UINT, 20},
       {3, 0, VK_FORMAT_R32G32_SFLOAT, 24}}};
  const std::array<VkVertexInputBindingDescription, 2> fog_bindings{
      {vb, {2, 16, VK_VERTEX_INPUT_RATE_VERTEX}}};
  const std::array<VkVertexInputAttributeDescription, 5> fog_attributes{
      {va[0], va[1], va[2], va[3], {5, 2, VK_FORMAT_R32G32B32A32_SFLOAT, 0}}};
  const std::array<VkVertexInputAttributeDescription, 3> ma{
      {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
       {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
       {2, 0, VK_FORMAT_R32G32_SFLOAT, 24}}};
  const std::array<VkVertexInputBindingDescription, 2> wb{
      {{0, 32, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 32, VK_VERTEX_INPUT_RATE_VERTEX}}};
  const std::array<VkVertexInputAttributeDescription, 5> wa{
      {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
       {1, 1, VK_FORMAT_R32_UINT, 16},
       {2, 1, VK_FORMAT_R32_UINT, 20},
       {3, 1, VK_FORMAT_R32G32_SFLOAT, 24},
       {4, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}}};
  const std::array<VkVertexInputBindingDescription, 3> tb{
      {{0, 32, VK_VERTEX_INPUT_RATE_VERTEX},
       {1, 12, VK_VERTEX_INPUT_RATE_VERTEX},
       {2, 16, VK_VERTEX_INPUT_RATE_VERTEX}}};
  const std::array<VkVertexInputAttributeDescription, 6> ta{
      {va[0], va[1], va[2], va[3], {4, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
       {5, 2, VK_FORMAT_R32G32B32A32_SFLOAT, 0}}};
  const bool lit_tl = lit && !model;
  VkPipelineVertexInputStateCreateInfo vi{
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = world    ? uint32_t(wb.size())
                                     : lit_tl ? uint32_t(tb.size())
                                     : model  ? 1u
                                              : uint32_t(fog_bindings.size());
  vi.pVertexBindingDescriptions = world    ? wb.data()
                                  : lit_tl ? tb.data()
                                  : model  ? &vb
                                           : fog_bindings.data();
  vi.vertexAttributeDescriptionCount = world    ? (lit ? 5u : 4u)
                                       : model  ? 3u
                                       : lit_tl ? uint32_t(ta.size())
                                                : uint32_t(fog_attributes.size());
  vi.pVertexAttributeDescriptions = world    ? wa.data()
                                    : model  ? ma.data()
                                    : lit_tl ? ta.data()
                                             : fog_attributes.data();

    if (native_alpha) {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &vb;
        vi.vertexAttributeDescriptionCount = unsigned(va.size());
        vi.pVertexAttributeDescriptions = va.data();
    }

  VkPipelineInputAssemblyStateCreateInfo ia{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = k.points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = 1;
  vps.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.lineWidth = 1;
  rs.cullMode = k.cull == 1 ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
    rs.frontFace =
        clockwise_front || k.cull == 3 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
  VkPipelineMultisampleStateCreateInfo ms{
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds{
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  ds.depthTestEnable = k.zenable;
    ds.depthWriteEnable = !reactive && k.zenable && k.zwrite;
  ds.depthCompareOp =
      (k.zfunc >= 1 && k.zfunc <= 8) ? VkCompareOp(k.zfunc - 1) : VK_COMPARE_OP_ALWAYS;
  // All attachment blend states must match because independentBlend is not
  // enabled on the baseline Vulkan device (RGBA is harmless for R8_UNORM).
  std::array<VkPipelineColorBlendAttachmentState, 2> cb{};
  for (auto &attachment : cb) {
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        // Overlapping effects keep the strongest coverage; adding them up
        // would mark a stack of faint sprites as fully reactive.
        attachment.blendEnable = reactive;
        attachment.srcColorBlendFactor = attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.srcAlphaBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.colorBlendOp = attachment.alphaBlendOp = VK_BLEND_OP_MAX;
  }
  VkPipelineColorBlendStateCreateInfo bs{
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    bs.attachmentCount = reactive ? 1u : unsigned(cb.size());
  bs.pAttachments = cb.data();
  const std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dy.dynamicStateCount = 2;
  dy.pDynamicStates = dyn.data();

  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  pi.stageCount = 2;
  pi.pStages = st.data();
  pi.pVertexInputState = &vi;
  pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vps;
  pi.pRasterizationState = &rs;
  pi.pMultisampleState = &ms;
  pi.pDepthStencilState = &ds;
  pi.pColorBlendState = &bs;
  pi.pDynamicState = &dy;
    pi.layout = use_temporal_model_vert ? temporal_object_layout_
                  : ((model || lit) ? modelLayout : pipelineLayout);
    pi.renderPass = reactive ? temporal_reactive_render_pass_ : temporal_mask_render_pass_;
  VkPipeline p{};
  check(f.vkCreateGraphicsPipelines(device, pipelineCache, 1, &pi, nullptr, &p),
        "temporal mask pipeline");
  return temporal_mask_pipelines_[key] = p;
}

unsigned temporal_owner_mode_for_draw(const Draw &d) const noexcept {
  if (d.key.blend || !d.static_scenery || !d.key.zenable || !d.key.zwrite || d.depth_only ||
      d.native_sky || d.sky == 1 || d.sky == 2 || d.prepared_model || d.height_binding ||
      d.wet_pass || d.canopy_glass || d.effects_color || d.detail_role || !d.producer_view.present)
    return 0u;
  if (d.producer_view.purpose == ::platform::ProducerPurpose::MainWorld)
    return 1u;
  if (d.producer_view.purpose == ::platform::ProducerPurpose::WorldZoom)
    return 2u;
  return 0u;
}

// Blended draws the reactive pass replays, and how their coverage is measured.
TemporalReactiveMode temporal_reactive_mode_for_draw(const Draw &d) const noexcept {
  const bool sky = d.native_sky || d.sky == 1 || d.sky == 2;
  if (!d.key.blend || d.depth_only || sky)
    return TemporalReactiveMode::none;
  // These passes cover the whole screen and compute their own coverage from
  // copies of the scene. Their vertex alpha would mark every pixel, which would
  // switch temporal accumulation off whenever it rains. Left unmarked for now.
  if (d.wet_pass || d.effects_color || d.canopy_glass)
    return TemporalReactiveMode::none;
  // On model draws bit 8 (the rain flag) means cockpit opacity instead.
  constexpr std::uint32_t kProceduralFlags =
      mw34::missile_exhaust::kExhaustFlag | mw34::world_rain::kRainFlag;
  if (!d.model && (d.push.mode[0] & kProceduralFlags) != 0u)
    return TemporalReactiveMode::procedural;
  // D3DBLEND factors, as frame_renderer.cpp's append_draw sets them.
  constexpr std::uint8_t kBlendZero = 1, kBlendOne = 2, kBlendSourceColor = 3,
                         kBlendDestinationColor = 9;
  if (d.key.src == kBlendZero && d.key.dst == kBlendSourceColor)
    return TemporalReactiveMode::multiply;
  if (d.key.src == kBlendOne || d.key.src == kBlendDestinationColor ||
      d.key.src == kReverseSubtractBlend)
    return TemporalReactiveMode::light;
  return TemporalReactiveMode::alpha;
}

void ensure_temporal_object_pool(unsigned needed_sets) {
  if (temporal_slot_.object_pool && temporal_slot_.object_pool_capacity >= needed_sets)
    return;
  if (temporal_slot_.object_pool)
    f.vkDestroyDescriptorPool(device, std::exchange(temporal_slot_.object_pool, VK_NULL_HANDLE),
                              nullptr);
  const unsigned capacity = std::max(needed_sets, 64u);
  const std::array<VkDescriptorPoolSize, 2> sizes{{
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, capacity},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, capacity * 3u},
  }};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = capacity;
  pi.poolSizeCount = unsigned(sizes.size());
  pi.pPoolSizes = sizes.data();
  check(f.vkCreateDescriptorPool(device, &pi, nullptr, &temporal_slot_.object_pool),
        "temporal object descriptor pool");
  temporal_slot_.object_pool_capacity = capacity;
}

// Makes what record_temporal_replay() fills. Only the render thread may allocate memory, so this
// reserves for every draw and every skinned model, before it is known which ones have a history.
void reserve_temporal_replay(const Scene &s) {
  auto &slot = temporal_slot_;
  if (!slot.replay_commands) {
    if (!slot.replay_pool) {
      VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pool_info.queueFamilyIndex = family;
      check(f.vkCreateCommandPool(device, &pool_info, nullptr, &slot.replay_pool),
            "temporal replay command pool");
    }
    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = slot.replay_pool;
    allocation.commandBufferCount = 1;
    check(f.vkAllocateCommandBuffers(device, &allocation, &slot.replay_commands),
          "temporal replay commands");
  }
  if (!temporal_model_vert_ || !temporal_object_set_layout_ || s.draws.empty())
    return;

  const std::size_t uniform_count = s.draws.size() + 1; // the last one is the unmoved model's
  if (uniform_count > 0xffffffffULL / temporal_object_stride_)
    throw std::runtime_error("Temporal object uniform offsets exceed Vulkan dynamic range");
  ensure(slot.object_ubo, temporal_object_stride_ * uniform_count,
         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

  // A previous pose is used only when it has as many bones as the current one.
  std::size_t bone_count = 1;
  for (const auto &draw : s.draws)
    if (draw.model && draw.model->skin && !model_skipped_this_frame(draw))
      bone_count += draw.model->skin->current.size();
  const VkDeviceSize bone_bytes = bone_count * sizeof(mw34::skinning::Bone);
  if (skinRange && bone_bytes > skinRange)
    throw std::runtime_error("Temporal previous skin palettes exceed GPU storage range");
  ensure(slot.prev_skin, bone_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
}

// Runs on the replay helper; reserve_temporal_replay() made the buffers.
TemporalObjectPrep prepare_temporal_objects(const Scene &s,
                                            const std::vector<std::uint32_t> &skin_offsets) {
  TemporalObjectPrep prep{};
  if (!bridge_config.temporal_inputs || s.draws.empty())
    return prep;

  const bool collect_diag = temporal_dump_diagnostics_enabled();
  const bool can_do_object_motion = temporal_model_vert_ && temporal_object_set_layout_;
  if (!can_do_object_motion && !collect_diag)
    return prep;

  if (collect_diag) {
    if (!temporal_frame_diag_)
      temporal_frame_diag_ = std::make_unique<mw34::temporal::TemporalFrameDiagnostics>();
    ++temporal_frame_diag_->scene_flushes;
  }

  auto infer_diag_path = [](const Draw &d,
                            const mw34::temporal::TemporalDrawDiag *sidecar) noexcept {
    if (sidecar)
      return sidecar->path;
    if (d.producer == DrawProducer::cockpit ||
        (d.model && d.model->temporal_identity && d.model->temporal_identity->kind == 3u))
      return mw34::temporal::TemporalDrawPath::cockpit_original;
    if (!d.model)
      return mw34::temporal::TemporalDrawPath::cpu_tl;
    if (d.model->skin)
      return mw34::temporal::TemporalDrawPath::prepared_gpu_skinned;
    if (d.prepared_model ||
        (d.model->temporal_identity && d.model->temporal_identity->kind == 2u))
      return mw34::temporal::TemporalDrawPath::prepared_gpu_rigid;
    return mw34::temporal::TemporalDrawPath::native_gpu;
  };

  auto infer_draw_gate_reason = [](const Draw &d) noexcept {
    using Reason = mw34::temporal::TemporalKeyReason;
    if (temporal_view_role(d) < 0)
      return Reason::wrong_view;
    if (d.height_binding &&
        (!d.model || !d.model->gpu_vertices || d.model->skin || d.static_scenery))
      return Reason::height;
    if (d.detail_role)
      return Reason::cycling;
    if (d.depth_only || d.wet_pass || d.canopy_glass || d.effects_color ||
        d.geometry_debug_normals)
      return Reason::overlay;
    if (d.key.blend || !d.key.zwrite || !d.key.zenable)
      return Reason::blended;
    return Reason::no_lifetime;
  };

  auto record_diag = [&](std::size_t at, const Draw &d,
                         mw34::temporal::TemporalKeyReason reason) {
    if (!collect_diag)
      return;
    const auto *sidecar = d.temporal_diag.get();
    const int known_role = temporal_view_role(d);
    const unsigned view_role = known_role < 0 ? 2u : unsigned(known_role);
    const auto path = infer_diag_path(d, sidecar);
    const std::uintptr_t model_ptr =
        sidecar && sidecar->model_ptr
            ? sidecar->model_ptr
            : (d.model && d.model->temporal_identity ? d.model->temporal_identity->model_ptr : 0u);
    const std::uintptr_t node_ptr =
        sidecar && sidecar->node_ptr
            ? sidecar->node_ptr
            : (d.model && d.model->temporal_identity ? d.model->temporal_identity->node : 0u);
    const std::uint64_t geometry_key =
        sidecar && sidecar->geometry_key
            ? sidecar->geometry_key
            : (d.model && d.model->geometry ? d.model->geometry->key : 0u);
    const std::string_view node_name =
        sidecar && sidecar->node_name[0] ? std::string_view(sidecar->node_name.data())
                                         : std::string_view{};
    const std::uint32_t logical = sidecar ? sidecar->logical_draws : 1u;
    const auto *object_key = d.model ? d.model->temporal_identity.get() : nullptr;
    const auto *previous_candidate_key =
        object_key && reason == mw34::temporal::TemporalKeyReason::no_previous_pose
            ? model_history.unique_previous_key_for_diagnostics(*object_key)
            : nullptr;
    temporal_frame_diag_->record(view_role, path, reason, model_ptr, node_ptr, geometry_key,
                                 node_name, logical,
                                 sidecar ? std::string_view(sidecar->source_asset.data())
                                         : std::string_view{}, object_key, previous_candidate_key);
  };

  if (can_do_object_motion) {
    prep.owner_mode.assign(s.draws.size(), 0u);
    prep.sets.assign(s.draws.size(), VK_NULL_HANDLE);
  }
  std::vector<TemporalObjectUniform> uniforms(can_do_object_motion ? s.draws.size() : 0u);
  std::vector<mw34::skinning::Bone> prev_skin_bones(1);
  bool any_active = false;
  bool any_unlit_native_gpu = false;
  unsigned skinned_active = 0u;
  const std::uint64_t expected_prev_frame = camera_history.completed_frame();

  for (std::size_t at = 0; at < s.draws.size(); ++at) {
    const auto &d = s.draws[at];
    const auto *sidecar = collect_diag ? d.temporal_diag.get() : nullptr;
    if (can_do_object_motion && d.model && d.model->gpu_vertices && !d.model->world &&
        !model_skipped_this_frame(d) && d.count && d.scissor.extent.width &&
        d.scissor.extent.height && !(!s.hud && sun_lit(d))) {
      any_unlit_native_gpu = true;
    }
    if (d.static_scenery) {
      if (collect_diag) {
        const auto reason = temporal_owner_mode_for_draw(d) != 0u
                                ? mw34::temporal::TemporalKeyReason::static_scenery
                                : infer_draw_gate_reason(d);
        record_diag(at, d, reason);
      }
      continue;
    }
    if (!can_do_object_motion || !d.model || !d.model->gpu_vertices || d.model->world ||
        !d.model->temporal_identity || model_skipped_this_frame(d)) {
      if (collect_diag) {
        const auto reason =
            (sidecar && sidecar->has_producer_reason &&
             sidecar->producer_reason != mw34::temporal::TemporalKeyReason::eligible_key)
                ? sidecar->producer_reason
                : infer_draw_gate_reason(d);
        record_diag(at, d, reason);
      }
      continue;
    }
    if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height) {
      record_diag(at, d, mw34::temporal::TemporalKeyReason::wrong_view);
      continue;
    }
    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // modifies UV sampling and never writes gl_FragDepth, so rigid POM shares
    // exact geometric depth and prevModel * inverse(currModel) * currWorld
    // motion. Skinned POM remains rejected here (P3b) even if manually tagged
    // with temporal_identity. Any future true fragment-depth displacement must
    // not be admitted without matching depth/ownership reconstruction.
    if (!d.key.zenable || !d.key.zwrite || d.key.blend || d.depth_only || d.native_sky ||
        d.sky == 1 || d.sky == 2 || (d.height_binding && d.model->skin) || d.wet_pass ||
        d.canopy_glass || d.effects_color || d.detail_role || d.geometry_debug_normals) {
      record_diag(at, d, infer_draw_gate_reason(d));
      continue;
    }
    const int view_role = temporal_view_role(d);
    if (view_role < 0) {
      record_diag(at, d, mw34::temporal::TemporalKeyReason::wrong_view);
      continue;
    }

    const auto &instance = *d.model;
    mw34::temporal::ModelObjectKey key = *instance.temporal_identity;
    key.view_role = unsigned(view_role);
    key.camera_space = d.main_camera_pass;

    std::span<const mw34::skinning::Bone> curr_bones{};
    if (instance.skin) {
      if (instance.skin->current.empty() || !instance.geometry ||
          instance.geometry->bone_indices.size() != instance.geometry->vertices.size()) {
        record_diag(at, d, mw34::temporal::TemporalKeyReason::no_lifetime);
        continue;
      }
      curr_bones = instance.skin->current;
    }

    mw34::temporal::ModelLookupStatus lookup_status{mw34::temporal::ModelLookupStatus::matched};
    const auto *prev = model_history.observe_and_lookup(
        key, key.camera_space ? instance.camera : instance.sun_world, curr_bones, expected_prev_frame,
        collect_diag ? &lookup_status : nullptr);
    if (!prev) {
      if (collect_diag) {
        using Status = mw34::temporal::ModelLookupStatus;
        using Reason = mw34::temporal::TemporalKeyReason;
        Reason reason = Reason::no_previous_pose;
        if (lookup_status == Status::ambiguous_current || lookup_status == Status::ambiguous_prev)
          reason = Reason::ambiguous;
        else if (lookup_status == Status::frame_mismatch)
          reason = Reason::history_frame_mismatch;
        else if (lookup_status == Status::no_lifetime)
          reason = Reason::no_lifetime;
        record_diag(at, d, reason);
      }
      continue;
    }

    const std::uint32_t object_id = register_temporal_object_key(key);
    if (object_id == 0u) {
      model_history.reject_pending(key);
      record_diag(at, d, mw34::temporal::TemporalKeyReason::ambiguous);
      continue;
    }

    auto &u = uniforms[at];
    for (unsigned i = 0; i < 4; ++i) {
      u.prev_world0[i] = prev->world[i];
      u.prev_world1[i] = prev->world[4 + i];
      u.prev_world2[i] = prev->world[8 + i];
    }
    u.meta = {object_id, 0u, 0u, 0u};
    if (!curr_bones.empty()) {
      if (prev_skin_bones.size() > UINT32_MAX - prev->bones.size()) {
        model_history.reject_pending(key);
        record_diag(at, d, mw34::temporal::TemporalKeyReason::no_previous_pose);
        continue;
      }
      const auto prev_offset = std::uint32_t(prev_skin_bones.size());
      prev_skin_bones.insert(prev_skin_bones.end(), prev->bones.begin(), prev->bones.end());
      u.skin = {skin_offsets[at], std::uint32_t(instance.geometry->vertices.size() * 8), 1u,
                prev_offset};
      ++skinned_active;
    }
    prep.owner_mode[at] = key.view_role == 0u ? 3u : 4u;
    any_active = true;
    record_diag(at, d, mw34::temporal::TemporalKeyReason::eligible_key);
  }

  if (!any_active && !any_unlit_native_gpu)
    return prep;

  for (std::size_t at = 0; at < s.draws.size(); ++at) {
    if (!prep.owner_mode[at])
      continue;
    std::memcpy(static_cast<unsigned char *>(temporal_slot_.object_ubo.mapped) +
                    at * temporal_object_stride_,
                &uniforms[at], sizeof(TemporalObjectUniform));
  }
  if (any_unlit_native_gpu) {
    const TemporalObjectUniform zero_rigid{};
    const std::size_t zero_slot = s.draws.size();
    std::memcpy(static_cast<unsigned char *>(temporal_slot_.object_ubo.mapped) +
                    zero_slot * temporal_object_stride_,
                &zero_rigid, sizeof(TemporalObjectUniform));
    prep.rigid_zero_offset = std::uint32_t(zero_slot * temporal_object_stride_);
  }

  const auto prev_skin_bytes = prev_skin_bones.size() * sizeof(mw34::skinning::Bone);
  if (prev_skin_bytes > temporal_slot_.prev_skin.size)
    throw std::logic_error("Temporal previous skin palettes exceed the space reserved for them");
  std::memcpy(temporal_slot_.prev_skin.mapped, prev_skin_bones.data(), prev_skin_bytes);

  ensure_temporal_object_pool(1u + skinned_active);
  check(f.vkResetDescriptorPool(device, temporal_slot_.object_pool, 0),
        "reset temporal object descriptor pool");

  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = temporal_slot_.object_pool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &temporal_object_set_layout_;
  VkDescriptorSet rigid_set{};
  check(f.vkAllocateDescriptorSets(device, &ai, &rigid_set), "temporal rigid descriptor set");

  const VkDescriptorBufferInfo ubo_info{temporal_slot_.object_ubo.buffer, 0,
                                        sizeof(TemporalObjectUniform)};
  const VkDescriptorBufferInfo curr_skin_info{skinBuffer.buffer, 0, skinBuffer.size};
  const VkDescriptorBufferInfo prev_skin_info{temporal_slot_.prev_skin.buffer, 0,
                                              temporal_slot_.prev_skin.size};
  std::array<VkWriteDescriptorSet, 4> w{};
  for (unsigned b = 0; b < 4; ++b) {
    w[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[b].dstSet = rigid_set;
    w[b].dstBinding = b;
    w[b].descriptorCount = 1;
  }
  w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
  w[0].pBufferInfo = &ubo_info;
  w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  w[1].pBufferInfo = &curr_skin_info;
  w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  w[2].pBufferInfo = &curr_skin_info;
  w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  w[3].pBufferInfo = &prev_skin_info;
  f.vkUpdateDescriptorSets(device, unsigned(w.size()), w.data(), 0, nullptr);
  if (any_unlit_native_gpu)
    prep.rigid_zero_set = rigid_set;

  for (std::size_t at = 0; at < s.draws.size(); ++at) {
    if (!prep.owner_mode[at])
      continue;
    if (uniforms[at].skin[2] == 0u) {
      prep.sets[at] = rigid_set;
      continue;
    }
    VkDescriptorSet skinned_set{};
    check(f.vkAllocateDescriptorSets(device, &ai, &skinned_set), "temporal skinned descriptor set");
    for (auto &write : w)
      write.dstSet = skinned_set;
    const auto &geom_buf = model_buffers.at(s.draws[at].model->geometry->key).local;
    const VkDescriptorBufferInfo geom_info{geom_buf.buffer, 0, geom_buf.size};
    w[1].pBufferInfo = &geom_info;
    f.vkUpdateDescriptorSets(device, unsigned(w.size()), w.data(), 0, nullptr);
    prep.sets[at] = skinned_set;
  }
  return prep;
}

void transition_temporal_owner_targets(VkCommandBuffer commands, bool first_this_frame) {
  const VkImageLayout prev_mask_layout =
      first_this_frame ? temporal_owner_mask_layout_ : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const VkImageLayout prev_pos_layout =
      first_this_frame ? temporal_prev_pos_layout_ : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const VkImageLayout prev_depth_layout =
      temporal_owner_depth_layout_;
  barrier_in(commands, temporal_owner_mask_.image, prev_mask_layout,
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          prev_mask_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_ACCESS_SHADER_READ_BIT
              : (prev_mask_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                     ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                     : 0),
          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          prev_mask_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
              : (prev_mask_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                     ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  barrier_in(commands, temporal_prev_pos_.image, prev_pos_layout,
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          prev_pos_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_ACCESS_SHADER_READ_BIT
              : (prev_pos_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                     ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                     : 0),
          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          prev_pos_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
              : (prev_pos_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                     ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  barrier_in(commands, temporal_owner_depth_.image, prev_depth_layout,
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          prev_depth_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_ACCESS_SHADER_READ_BIT
              : prev_depth_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
              // The reactive pass only tests this depth, but its store op still
              // counts as a write.
              ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
              : prev_depth_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
              ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
              : 0,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          prev_depth_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
              : (prev_depth_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
                 prev_depth_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
              ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
              : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
  temporal_owner_mask_layout_ = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  temporal_prev_pos_layout_ = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  temporal_owner_depth_layout_ = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

// The last use of the reactive image that a barrier out of its layout must wait for.
struct TemporalBarrierSource {
  VkAccessFlags access{};
  VkPipelineStageFlags stage{VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT};
};

TemporalBarrierSource temporal_reactive_barrier_source() const noexcept {
  if (temporal_reactive_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return {VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT};
  if (temporal_reactive_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
    return {VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
  return {};
}

void transition_temporal_reactive_targets(VkCommandBuffer commands) {
  const TemporalBarrierSource source = temporal_reactive_barrier_source();
  barrier_in(commands, temporal_reactive_.image, temporal_reactive_layout_,
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, source.access,
          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          source.stage, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT);
  temporal_reactive_layout_ = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  // The ownership replay has just written this depth; the effects only test it.
  barrier_in(commands, temporal_owner_depth_.image, temporal_owner_depth_layout_,
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
  temporal_owner_depth_layout_ = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
}

// Replays the scene's world draws once: for ownership, or (reactive) only the
// blended ones for their coverage, tested against the finished owner depth.
void replay_temporal_draws(VkCommandBuffer commands, const Scene &s,
                           const std::vector<VkDescriptorSet> &drawSets,
                           const std::vector<VkDescriptorSet> &skin_sets,
                           VkDescriptorSet sunSet,
                           const std::vector<unsigned> &visibility_flags,
                           const TemporalObjectPrep &temporal_objects,
                           bool readback_out, bool reactive) {
  const bool first_this_frame = !temporal_mask_initialized_this_frame_;
  if (reactive)
    transition_temporal_reactive_targets(commands);
  else
    transition_temporal_owner_targets(commands, first_this_frame);

  VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rb.renderPass = reactive ? temporal_reactive_render_pass_ : temporal_mask_render_pass_;
  rb.framebuffer = reactive ? temporal_reactive_framebuffer_ : temporal_mask_framebuffer_;
  rb.renderArea = {{0, 0}, {rw, rh}};
  f.vkCmdBeginRenderPass(commands, &rb, VK_SUBPASS_CONTENTS_INLINE);

  if (reactive && first_this_frame) {
    const VkClearAttachment clear{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
    const VkClearRect full{{{0, 0}, {rw, rh}}, 0, 1};
    f.vkCmdClearAttachments(commands, 1, &clear, 1, &full);
  }
  if (!reactive && first_this_frame && !(leading_full_clear(s) & 2u)) {
    const VkClearAttachment clears[]{{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}},
                                     {VK_IMAGE_ASPECT_COLOR_BIT, 1, {}},
                                     {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}}};
    const VkClearRect full{{{0, 0}, {rw, rh}}, 0, 1};
    f.vkCmdClearAttachments(commands, 3, clears, 1, &full);
  }
  std::array<float, 2> current_jitter{0.f, 0.f};
  VkViewport vp{0, 0, float(rw), float(rh), 0, 1};
  f.vkCmdSetViewport(commands, 0, 1, &vp);
  VkDeviceSize zero = 0;
  f.vkCmdBindVertexBuffers(commands, 0, 1, &vertexBuffer.buffer, &zero);
  VkBuffer boundVertices = vertexBuffer.buffer;
  // Neighbouring draws often share state. Recording it again for each of a few thousand draws
  // takes a noticeable part of a frame.
  VkPipeline bound_pipeline{};
  VkPipelineLayout bound_layout{};
  VkDescriptorSet bound_material{};
  VkRect2D bound_scissor{{-1, -1}, {}}; // no draw has a negative offset, so the first one differs
  bool fog_is_bound = false;

  for (size_t orderAt = 0; orderAt < s.order.size(); ++orderAt) {
    const auto &o = s.order[orderAt];
    if (o.clear) {
      const auto &c = s.clears[o.index];
      const bool clear_color = (c.flags & 1u) != 0u;
      const bool clear_depth = (c.flags & 2u) != 0u && s.has_depth;
      if (reactive) {
        // Cleared colour no longer shows the effects drawn before it.
        if (clear_color) {
          const VkClearAttachment clear{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
          std::vector<VkClearRect> rects;
          rects.reserve(c.rects.size());
          for (const auto &r : c.rects)
            rects.push_back({scaled(r), 0, 1});
          if (!rects.empty())
            f.vkCmdClearAttachments(commands, 1, &clear, unsigned(rects.size()), rects.data());
        }
        continue;
      }
      if (clear_color || clear_depth) {
        VkClearAttachment at[3]{};
        unsigned at_count = 2u;
        at[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        at[0].colorAttachment = 0;
        at[1].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        at[1].colorAttachment = 1;
        if (clear_depth) {
          at[2].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
          at[2].clearValue.depthStencil.depth = c.z;
          at_count = 3u;
        }
        std::vector<VkClearRect> rects;
        rects.reserve(c.rects.size());
        for (const auto &r : c.rects)
          rects.push_back({scaled(r), 0, 1});
        if (!rects.empty())
          f.vkCmdClearAttachments(commands, at_count, at, unsigned(rects.size()), rects.data());
      }
      continue;
    }
    const auto &d = s.draws[o.index];
    if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height)
      continue;
    if (model_skipped_this_frame(d))
      continue;
    // Ownership describes the surface that owns the depth. A blended draw that
    // writes no depth leaves that surface, and its motion, in place; the
    // reactive replay marks it instead.
    const bool writes_depth = d.key.zenable && d.key.zwrite;
    if (!reactive && d.key.blend && !writes_depth)
      continue;
    const TemporalReactiveMode reactive_mode =
        reactive ? temporal_reactive_mode_for_draw(d) : TemporalReactiveMode::none;
    if (reactive && reactive_mode == TemporalReactiveMode::none)
      continue;
    if (d.depth_only && (!d.key.zenable || !d.key.zwrite))
      continue;

    const auto draw_jitter = temporal_jitter_for_draw(s, d, readback_out);
    if (draw_jitter != current_jitter) {
      current_jitter = draw_jitter;
      vp.x = draw_jitter[0];
      vp.y = draw_jitter[1];
      f.vkCmdSetViewport(commands, 0, 1, &vp);
    }

    const bool model = bool(d.model);
    const bool world = d.model && d.model->world;
    // nativeTransparentVert is not handled here: blended models that the game draws on
    // the GPU use native_alpha instead.
    const bool native_geometry = d.model && d.model->gpu_vertices;
    const bool lit = !s.hud && sun_lit(d);
    const unsigned object_mode =
        o.index < temporal_objects.owner_mode.size() ? temporal_objects.owner_mode[o.index] : 0u;
    const bool object_motion = !reactive && (object_mode == 3u || object_mode == 4u);
    const bool use_temporal_model_vert =
        object_motion || (native_geometry && !lit && !world && temporal_model_vert_ != VK_NULL_HANDLE);
    unsigned owner_mode = 0u;
    if (object_motion)
      owner_mode = object_mode;
    else if (!reactive)
      owner_mode = temporal_owner_mode_for_draw(d);
    // An untrusted zoom surface still records its view, so that its labelled
    // fallback motion comes from the zoom camera and not the main one.
    const bool untrusted_zoom = !reactive && owner_mode == 0u && d.producer_view.present &&
                                d.producer_view.purpose == ::platform::ProducerPurpose::WorldZoom;
    if (untrusted_zoom)
      owner_mode = 5u;
    const VkPipelineLayout layout =
        use_temporal_model_vert ? temporal_object_layout_
                                : ((model || lit) ? modelLayout : pipelineLayout);
    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // displaces UVs and never writes gl_FragDepth, so all current POM draws
    // (supported rigid and unsupported alike) use their actual geometric depth
    // test and writes. Visible unsupported POM writes owner_mode=0 (invalid);
    // occluded POM fails depth test and leaves foreground ownership intact.
    // Final exact D32 depth equality in temporal_motion.comp still guards
    // against any future fragment-depth displacement.
    const VkPipeline mask_pipe = temporal_mask_pipeline(d.key, model, world, lit, native_geometry,
                                                        (d.push.mode[3] & 0x80000000U) != 0,
                                                        owner_mode, bool(d.native_alpha),
                                                        reactive_mode);
    if (mask_pipe != bound_pipeline) {
      f.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, mask_pipe);
      bound_pipeline = mask_pipe;
    }
    // A set bound through another layout may not count for this one.
    if (layout != bound_layout || drawSets[o.index] != bound_material) {
      f.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
                                &drawSets[o.index], 0, nullptr);
      bound_layout = layout;
      bound_material = drawSets[o.index];
    }
    if (object_motion) {
      const std::uint32_t obj_offset = std::uint32_t(o.index * temporal_object_stride_);
      f.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1,
                                &temporal_objects.sets[o.index], 1, &obj_offset);
    } else if (use_temporal_model_vert) {
      f.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1,
                                &temporal_objects.rigid_zero_set, 1,
                                &temporal_objects.rigid_zero_offset);
    } else if (layout == pipelineLayout) {
      bind_soft_edge_set_in(commands);
    } else if (lit) {
      const auto drawSunSet = skin_sets[o.index] ? skin_sets[o.index] : sunSet;
      const std::uint32_t offset = std::uint32_t(o.index * sunStride);
      // The normal maps of set 2 are left out: this pass's fragment shaders do not light.
      f.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &drawSunSet,
                                1, &offset);
    }
    const VkRect2D sc = scaled(d.scissor);
    if (std::memcmp(&sc, &bound_scissor, sizeof sc) != 0) {
      f.vkCmdSetScissor(commands, 0, 1, &sc);
      bound_scissor = sc;
    }
    const unsigned radial_far = uses_world_range(s, d) ? bridge_config.draw_distance : 0;
    if (model) {
      const auto &i = *d.model;
      const auto &b = model_buffers.at(i.geometry->key);
      const bool indexed = !i.geometry->indices.empty();
      if (indexed)
        f.vkCmdBindIndexBuffer(commands, b.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
      if (i.world) {
        const VkBuffer buffers[2]{b.local.buffer, vertexBuffer.buffer};
        const VkDeviceSize offsets[2]{0, VkDeviceSize(d.first) * 32};
        f.vkCmdBindVertexBuffers(commands, 0, 2, buffers, offsets);
        boundVertices = b.local.buffer;
      } else if (boundVertices != b.local.buffer) {
        f.vkCmdBindVertexBuffers(commands, 0, 1, &b.local.buffer, &zero);
        boundVertices = b.local.buffer;
      }
      ModelPush mp{};
      mp.base = d.push;
      mp.base.mode[0] |= radial_far << 16;
      mp.base.mode[0] |= visibility_flags[o.index];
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
      f.vkCmdPushConstants(commands, layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ModelPush), &mp);
      if (indexed)
        f.vkCmdDrawIndexed(commands, d.count, 1, d.first, 0, 0);
      else
        f.vkCmdDraw(commands, d.count, 1, i.world ? 0 : d.first, 0);
    } else {
      if (!fog_is_bound)
        f.vkCmdBindVertexBuffers(commands, 2, 1, &fogBuffer.buffer, &zero);
      fog_is_bound = true;
      if (lit) {
        const VkBuffer buffers[2]{vertexBuffer.buffer, normalBuffer.buffer};
        const VkDeviceSize offsets[2]{0, 0};
        f.vkCmdBindVertexBuffers(commands, 0, 2, buffers, offsets);
        boundVertices = vertexBuffer.buffer;
      } else if (boundVertices != vertexBuffer.buffer) {
        f.vkCmdBindVertexBuffers(commands, 0, 1, &vertexBuffer.buffer, &zero);
        boundVertices = vertexBuffer.buffer;
      }
      TlPush tl{d.push, {}, {}, {}, {}};
      if (d.native_alpha)
          tl.wet_camera1 = d.native_alpha_canvas;
      tl.base.mode[0] |= visibility_flags[o.index];
      tl.base.target[3] = 0;
      const auto &view = d.producer_view;
      if (radial_far && !d.wet_pass && view.canvas_available) {
        const auto &p = view.projection;
        const auto &c = view.canvas;
        if (c.width > 0 && c.height > 0 && p.fx_near > 0 && p.fy_near > 0 && p.near_z > 0 &&
            std::isfinite(p.near_z) && std::isfinite(p.fx_near) && std::isfinite(p.fy_near) &&
            std::isfinite(p.cx) && std::isfinite(p.cy)) {
          const float sx = float(s.width) / float(c.width);
          const float sy = float(s.height) / float(c.height);
          tl.radial_projection = {1.f / (p.fx_near * sx * radial_far),
                                  1.f / (p.fy_near * sy * radial_far), (p.cx - c.x) * sx,
                                  (p.cy - c.y) * sy};
          tl.base.target[3] = p.near_z / radial_far;
        }
      }
      f.vkCmdPushConstants(commands, layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(tl), &tl);
      if (d.native_alpha) {
          // Replay the same device-local TL lease and fan indices as colour.
          const auto vertex_offset = d.native_alpha->buffer_offset + d.native_alpha_vertex_offset;
          const auto index_offset = d.native_alpha->buffer_offset + d.native_alpha_index_offset;
          f.vkCmdBindVertexBuffers(commands, 0, 1, &d.native_alpha->buffer, &vertex_offset);
          boundVertices = d.native_alpha->buffer;
          f.vkCmdBindIndexBuffer(commands, d.native_alpha->buffer, index_offset,
                                 VK_INDEX_TYPE_UINT32);
          f.vkCmdDrawIndexed(commands, d.count, 1, 0, 0, 0);
      } else {
      f.vkCmdDraw(commands, d.count, 1, d.first, 0);
      }
    }
  }
  f.vkCmdEndRenderPass(commands);
}

// Matches the scene's objects with their last pose and records both replays. Runs on the replay
// helper while the render thread records the picture. Until the helper has finished, the render
// thread leaves alone the scene, the model buffers, the model history and every temporal member
// this reaches, and this touches nothing else that changes. It may make pipelines: Vulkan lets
// threads share the pipeline cache, and temporal_mask_pipelines_ is used only here. The commands
// are left open for the render thread, which adds the GPU timings and ends them.
void record_temporal_replay(const Scene &s, const std::vector<std::uint32_t> &skin_offsets,
                            const std::vector<VkDescriptorSet> &drawSets,
                            const std::vector<VkDescriptorSet> &skin_sets, VkDescriptorSet sunSet,
                            const std::vector<unsigned> &visibility_flags, bool readback_out) {
  const auto temporal_objects = prepare_temporal_objects(s, skin_offsets);
  const VkCommandBuffer commands = temporal_slot_.replay_commands;
  check(f.vkResetCommandPool(device, temporal_slot_.replay_pool, 0), "reset temporal replay pool");
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(commands, &begin), "begin temporal replay");
  for (const bool reactive : {false, true})
    replay_temporal_draws(commands, s, drawSets, skin_sets, sunSet, visibility_flags,
                          temporal_objects, readback_out, reactive);
  // Set after both replays: each clears its own targets on the frame's first scene.
  temporal_mask_initialized_this_frame_ = true;
}

void capture_temporal_depth() {
  if (!bridge_config.temporal_inputs || !temporal_world_open_ || temporal_frame_poisoned_ ||
      !temporal_mask_initialized_this_frame_ || !depthImage.image || target_frontend)
    return;
  if (!reduced_world_active && output_images_undefined)
    return;
  const auto internal = internal_world_extent();
  if (rw != internal.width || rh != internal.height)
    return;
  if (!temporal_targets_ready(internal.width, internal.height))
    return;
  if (!temporal_depth_.image)
    return;
  take_scene_slot();
  check(f.vkResetCommandPool(device, commandPool, 0), "reset temporal depth pool");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &bi), "begin temporal depth copy");
  record_wait_for_earlier_scenes();
  const auto live_layout = in_attachment_layout
                               ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                               : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier(depthImage.image, live_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          in_attachment_layout ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                               : VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_TRANSFER_READ_BIT,
          in_attachment_layout
              ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
              : VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
  barrier(temporal_depth_.image, temporal_depth_layout_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          temporal_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_ACCESS_SHADER_READ_BIT
              : 0,
          VK_ACCESS_TRANSFER_WRITE_BIT,
          temporal_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
              ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
              : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  VkBufferImageCopy from_depth{};
  from_depth.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
  from_depth.imageExtent = {internal.width, internal.height, 1};
  f.vkCmdCopyImageToBuffer(cmd, depthImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          temporal_depth_transfer_.buffer, 1, &from_depth);
  VkBufferMemoryBarrier dependency{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  dependency.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  dependency.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  dependency.srcQueueFamilyIndex = dependency.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  dependency.buffer = temporal_depth_transfer_.buffer;
  dependency.size = VK_WHOLE_SIZE;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &dependency, 0, nullptr);
  VkBufferImageCopy to_color = from_depth;
  to_color.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  f.vkCmdCopyBufferToImage(cmd, temporal_depth_transfer_.buffer, temporal_depth_.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &to_color);
  barrier(depthImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, live_layout,
          VK_ACCESS_TRANSFER_READ_BIT,
          in_attachment_layout
              ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
              : VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT,
          in_attachment_layout
              ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
              : VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
  barrier(temporal_depth_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT);
  temporal_depth_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  check(f.vkEndCommandBuffer(cmd), "end temporal depth copy");
  check(f.vkResetFences(device, 1, &fence), "reset temporal depth fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &si, fence), "submit temporal depth copy");
  scene_pending = true;
  temporal_depth_captured_this_frame_ = true;
}

// Names this frame's images and buffers in the active set's motion descriptors.
// The set's earlier use has finished.
void prepare_motion_descriptors(VkDeviceSize object_validity_bytes) {
  auto &slot = temporal_slot_;
  ensure(slot.motion_ubo, sizeof(mw34::temporal::TemporalMotionUniform),
         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  // A larger buffer may get the old one's handle, so compare sizes instead.
  if (slot.object_validity.size < object_validity_bytes)
    slot.motion_targets = 0;
  ensure(slot.object_validity, object_validity_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
  if (!slot.motion_pool) {
    const std::array<VkDescriptorPoolSize, 4> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kMotionStorageImages},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
    }};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = unsigned(pool_sizes.size());
    pi.pPoolSizes = pool_sizes.data();
    check(f.vkCreateDescriptorPool(device, &pi, nullptr, &slot.motion_pool),
          "temporal motion descriptor pool");
  }
  if (!slot.motion_set) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = slot.motion_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &temporal_motion_set_layout_;
    check(f.vkAllocateDescriptorSets(device, &ai, &slot.motion_set),
          "temporal motion descriptor set");
    slot.motion_targets = 0;
  }
  if (slot.motion_targets == temporal_allocation_count_)
    return;
  const VkSampler nearest_clamp = sampler((3U << 4) | (3U << 8));
  const VkDescriptorImageInfo depth_info{nearest_clamp, temporal_depth_.view,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo mask_info{nearest_clamp, temporal_owner_mask_.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo owner_depth_info{nearest_clamp, temporal_owner_depth_.view,
                                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo prev_pos_info{nearest_clamp, temporal_prev_pos_.view,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo motion_info{VK_NULL_HANDLE, temporal_motion_.view,
                                          VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorImageInfo validity_info{VK_NULL_HANDLE, temporal_validity_.view,
                                            VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorBufferInfo ubo_info{temporal_slot_.motion_ubo.buffer, 0,
                                        sizeof(mw34::temporal::TemporalMotionUniform)};
  const VkDescriptorBufferInfo object_valid_info{temporal_slot_.object_validity.buffer, 0,
                                              temporal_slot_.object_validity.size};
  std::array<VkWriteDescriptorSet, 12> writes{};
  for (unsigned b = 0; b < writes.size(); ++b) {
    writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[b].dstSet = temporal_slot_.motion_set;
    writes[b].dstBinding = b;
    writes[b].descriptorCount = 1;
  }
  writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  writes[0].pImageInfo = &depth_info;
  writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  writes[1].pImageInfo = &mask_info;
  writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  writes[2].pImageInfo = &motion_info;
  writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  writes[3].pImageInfo = &validity_info;
  writes[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  writes[4].pBufferInfo = &ubo_info;
  writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  writes[5].pImageInfo = &owner_depth_info;
  writes[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  writes[6].pImageInfo = &prev_pos_info;
  writes[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  writes[7].pBufferInfo = &object_valid_info;
  const VkDescriptorImageInfo reactive_info{nearest_clamp, temporal_reactive_.view,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo fsr_motion_info{VK_NULL_HANDLE, temporal_fsr_motion_.view,
                                              VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorImageInfo fsr_reactive_info{VK_NULL_HANDLE, temporal_fsr_reactive_.view,
                                                VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorImageInfo fallback_info{VK_NULL_HANDLE, temporal_fallback_reason_.view,
                                            VK_IMAGE_LAYOUT_GENERAL};
  writes[8].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  writes[8].pImageInfo = &reactive_info;
  for (unsigned b = 9; b < 12; ++b)
    writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  writes[9].pImageInfo = &fsr_motion_info;
  writes[10].pImageInfo = &fsr_reactive_info;
  writes[11].pImageInfo = &fallback_info;
  f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
  slot.motion_targets = temporal_allocation_count_;
}

void dispatch_temporal_motion() {
  if (!bridge_config.temporal_inputs || target_frontend)
    return;
  const auto internal = internal_world_extent();
  if (!internal.width || !internal.height)
    return;
  if (!temporal_depth_captured_this_frame_)
    capture_temporal_depth();
  if (!temporal_targets_ready(internal.width, internal.height))
    return;
  if (!temporal_motion_.image || !temporal_motion_descriptor_valid_)
    return;
  take_scene_slot();

  if (!temporal_depth_captured_this_frame_)
    camera_history.reject_completed_frame(
        temporal_frame_poisoned_ ? mw34::temporal::Reset::external_write
                                 : mw34::temporal::Reset::missing);

  std::uint32_t object_id_count = 0u;
  if (temporal_object_registry_ && !temporal_object_registry_->keys.empty())
    object_id_count = std::uint32_t(temporal_object_registry_->keys.size());
  {
    const VkDeviceSize needed_bytes = std::max<VkDeviceSize>(
        sizeof(std::uint32_t), VkDeviceSize(object_id_count) * sizeof(std::uint32_t));
    prepare_motion_descriptors(needed_bytes);
    auto *dst = static_cast<std::uint32_t *>(temporal_slot_.object_validity.mapped);
    if (object_id_count == 0u) {
      dst[0] = 0u;
    } else {
      const auto &keys = temporal_object_registry_->keys;
      for (std::uint32_t i = 0; i < object_id_count; ++i)
        dst[i] = !model_history.pending_unambiguous(keys[i]) ? 0u : keys[i].camera_space ? 2u : 1u;
    }
  }

  mw34::temporal::TemporalMotionUniform ubo{};
  ubo.extent = {internal.width, internal.height, object_id_count, 0u};
  temporal_reset_required_ = {true, true};
  for (const auto &[view, pair] : camera_history.pairs()) {
    if (view.role < 2u && pair.valid()) {
      ubo.views[view.role] =
          mw34::temporal::build_view_motion_params(pair, internal.width, internal.height);
      temporal_reset_required_[view.role] = false;
    }
  }
  std::memcpy(temporal_slot_.motion_ubo.mapped, &ubo, sizeof(ubo));

  check(f.vkResetCommandPool(device, commandPool, 0), "reset temporal motion pool");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &bi), "begin temporal motion");
  record_wait_for_earlier_scenes();

  if (!temporal_depth_captured_this_frame_) {
    // Every exposed input belongs to this frame, including first allocation
    // and diagnostic readback. UNDEFINED and prior-frame depth are not inputs.
    barrier(temporal_depth_.image, temporal_depth_layout_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            temporal_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_ACCESS_SHADER_READ_BIT : 0,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            temporal_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange full{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f.vkCmdClearColorImage(cmd, temporal_depth_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           &zero, 1, &full);
    barrier(temporal_depth_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
    temporal_depth_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  {
    const TemporalBarrierSource source = temporal_reactive_barrier_source();
    const bool replayed_this_frame =
        temporal_mask_initialized_this_frame_ && temporal_depth_captured_this_frame_;
    if (replayed_this_frame) {
      barrier(temporal_reactive_.image, temporal_reactive_layout_,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, source.access, VK_ACCESS_SHADER_READ_BIT,
              source.stage, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    } else {
      // Never hand last frame's effects to this frame.
      barrier(temporal_reactive_.image, temporal_reactive_layout_,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, source.access, VK_ACCESS_TRANSFER_WRITE_BIT,
              source.stage, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      const VkClearColorValue zero{};
      const VkImageSubresourceRange full{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      f.vkCmdClearColorImage(cmd, temporal_reactive_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &zero, 1, &full);
      barrier(temporal_reactive_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    temporal_reactive_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  if (!temporal_mask_initialized_this_frame_ || !temporal_depth_captured_this_frame_) {
    barrier(temporal_owner_mask_.image, temporal_owner_mask_layout_,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_ACCESS_SHADER_READ_BIT
                : temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                    ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                : temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                    ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                    : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    barrier(temporal_prev_pos_.image, temporal_prev_pos_layout_,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_ACCESS_SHADER_READ_BIT
                : temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                    ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                : temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                    ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                    : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    // A frame that recorded its replays and was then rejected leaves the depth
    // in the layout of the reactive replay.
    const bool owner_depth_was_attachment =
        temporal_owner_depth_layout_ == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
        temporal_owner_depth_layout_ == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    barrier(temporal_owner_depth_.image, temporal_owner_depth_layout_,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            temporal_owner_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_ACCESS_SHADER_READ_BIT
                : owner_depth_was_attachment
                    ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            temporal_owner_depth_layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                : owner_depth_was_attachment
                    ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                    : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT);
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = temporal_mask_render_pass_;
    rb.framebuffer = temporal_mask_framebuffer_;
    rb.renderArea = {{0, 0}, {internal.width, internal.height}};
    f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    const VkClearAttachment clears[]{{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}},
                                     {VK_IMAGE_ASPECT_COLOR_BIT, 1, {}},
                                     {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}}};
    const VkClearRect full{{{0, 0}, {internal.width, internal.height}}, 0, 1};
    f.vkCmdClearAttachments(cmd, 3, clears, 1, &full);
    f.vkCmdEndRenderPass(cmd);
    temporal_owner_depth_layout_ = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    barrier(temporal_owner_mask_.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    temporal_owner_mask_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier(temporal_prev_pos_.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    temporal_prev_pos_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  } else {
    if (temporal_owner_mask_layout_ != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
      barrier(temporal_owner_mask_.image, temporal_owner_mask_layout_,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                  ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                  : 0,
              VK_ACCESS_SHADER_READ_BIT,
              temporal_owner_mask_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                  ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                  : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      temporal_owner_mask_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (temporal_prev_pos_layout_ != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
      barrier(temporal_prev_pos_.image, temporal_prev_pos_layout_,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                  ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                  : 0,
              VK_ACCESS_SHADER_READ_BIT,
              temporal_prev_pos_layout_ == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                  ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                  : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      temporal_prev_pos_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
  }

  if (temporal_owner_depth_layout_ != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
    barrier(temporal_owner_depth_.image, temporal_owner_depth_layout_,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    temporal_owner_depth_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }

  const std::array<std::pair<VkImage, VkImageLayout *>, 5> compute_outputs{{
      {temporal_motion_.image, &temporal_motion_layout_state_},
      {temporal_validity_.image, &temporal_validity_layout_},
      {temporal_fsr_motion_.image, &temporal_fsr_motion_layout_},
      {temporal_fsr_reactive_.image, &temporal_fsr_reactive_layout_},
      {temporal_fallback_reason_.image, &temporal_fallback_reason_layout_},
  }};
  for (auto [img, layout_ptr] : compute_outputs) {
    barrier(img, *layout_ptr, VK_IMAGE_LAYOUT_GENERAL,
            *layout_ptr == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? VK_ACCESS_SHADER_READ_BIT
                                                                    : 0,
            VK_ACCESS_SHADER_WRITE_BIT,
            *layout_ptr == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
                : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    *layout_ptr = VK_IMAGE_LAYOUT_GENERAL;
  }

  f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, temporal_motion_pipeline_);
  f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, temporal_motion_layout_, 0, 1,
                            &temporal_slot_.motion_set, 0, nullptr);
  f.vkCmdDispatch(cmd, (internal.width + 7u) / 8u, (internal.height + 7u) / 8u, 1u);

  for (auto [img, layout_ptr] : compute_outputs) {
    barrier(img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
    *layout_ptr = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }

  check(f.vkEndCommandBuffer(cmd), "end temporal motion");
  check(f.vkResetFences(device, 1, &fence), "reset temporal motion fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &si, fence), "submit temporal motion");
  scene_pending = true;
}

struct TemporalInputsReadback {
  unsigned width{}, height{};
  bool allocated{};
  std::uint64_t allocation_count{};
  VkImageLayout depth_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout motion_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout validity_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  std::vector<float> depth;
  std::vector<std::array<float, 2>> motion;
  std::vector<std::uint8_t> validity;
  std::vector<std::uint8_t> owner_mask;
  std::vector<std::uint8_t> reactive; // raw replay, before the resolve
  std::vector<std::array<float, 2>> fsr_motion;
  std::vector<std::uint8_t> fsr_reactive;
  std::vector<std::uint8_t> fallback_reason;
  std::array<bool, 2> reset_required{};
};

TemporalInputsReadback readback_temporal_inputs(bool include_owner_mask = false) {
  TemporalInputsReadback out{};
  out.allocation_count = temporal_allocation_count_;
  out.reset_required = temporal_reset_required_;
  out.depth_layout = temporal_depth_layout_;
  out.motion_layout = temporal_motion_layout_state_;
  out.validity_layout = temporal_validity_layout_;
  if (!temporal_depth_.image || !temporal_motion_.image || !temporal_validity_.image ||
      (include_owner_mask && !temporal_owner_mask_.image) ||
      !temporal_extent_.width || !temporal_extent_.height)
    return out;
  settle();
  const unsigned w = temporal_extent_.width;
  const unsigned h = temporal_extent_.height;
  out.width = w;
  out.height = h;
  out.allocated = true;

  const VkDeviceSize pixels = VkDeviceSize(w) * h;
  const VkDeviceSize depth_bytes = pixels * sizeof(float);
  const VkDeviceSize motion_offset = (depth_bytes + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize motion_bytes = pixels * 2u * sizeof(float);
  const VkDeviceSize validity_offset = (motion_offset + motion_bytes + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize owner_offset = (validity_offset + pixels + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize reactive_offset = (owner_offset + pixels + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize fsr_motion_offset = (reactive_offset + pixels + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize fsr_reactive_offset =
      (fsr_motion_offset + motion_bytes + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize fallback_offset = (fsr_reactive_offset + pixels + 15u) & ~VkDeviceSize(15u);
  const VkDeviceSize total_bytes = fallback_offset + pixels;
  ensure(readback, total_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

  check(f.vkResetCommandPool(device, commandPool, 0), "reset temporal readback pool");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &bi), "begin temporal readback");

  auto to_src = [&](VkImage img, VkImageLayout layout, VkImageAspectFlags aspect) {
    barrier(img, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? VK_ACCESS_SHADER_READ_BIT : 0,
            VK_ACCESS_TRANSFER_READ_BIT,
            layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                ? (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
                : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, aspect);
  };
  auto to_read = [&](VkImage img, VkImageLayout target_layout, VkImageAspectFlags aspect) {
    barrier(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target_layout, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, aspect);
  };
  to_src(temporal_reactive_.image, temporal_reactive_layout_, VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_fsr_motion_.image, temporal_fsr_motion_layout_, VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_fsr_reactive_.image, temporal_fsr_reactive_layout_, VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_fallback_reason_.image, temporal_fallback_reason_layout_,
         VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_depth_.image, temporal_depth_layout_, VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_motion_.image, temporal_motion_layout_state_, VK_IMAGE_ASPECT_COLOR_BIT);
  to_src(temporal_validity_.image, temporal_validity_layout_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (include_owner_mask)
    to_src(temporal_owner_mask_.image, temporal_owner_mask_layout_, VK_IMAGE_ASPECT_COLOR_BIT);

  VkBufferImageCopy dc{};
  dc.bufferOffset = 0;
  dc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  dc.imageExtent = {w, h, 1};
  f.vkCmdCopyImageToBuffer(cmd, temporal_depth_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &dc);
  VkBufferImageCopy mc{};
  mc.bufferOffset = motion_offset;
  mc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  mc.imageExtent = {w, h, 1};
  f.vkCmdCopyImageToBuffer(cmd, temporal_motion_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &mc);
  VkBufferImageCopy vc{};
  vc.bufferOffset = validity_offset;
  vc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  vc.imageExtent = {w, h, 1};
  f.vkCmdCopyImageToBuffer(cmd, temporal_validity_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &vc);
  if (include_owner_mask) {
    VkBufferImageCopy oc{};
    oc.bufferOffset = owner_offset;
    oc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    oc.imageExtent = {w, h, 1};
    f.vkCmdCopyImageToBuffer(cmd, temporal_owner_mask_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &oc);
  }

  for (auto [img, offset] : {std::pair{temporal_reactive_.image, reactive_offset},
                              std::pair{temporal_fsr_motion_.image, fsr_motion_offset},
                              std::pair{temporal_fsr_reactive_.image, fsr_reactive_offset},
                              std::pair{temporal_fallback_reason_.image, fallback_offset}}) {
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {w, h, 1};
    f.vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &copy);
    to_read(img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
  }
  temporal_reactive_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  temporal_fsr_motion_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  temporal_fsr_reactive_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  temporal_fallback_reason_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  to_read(temporal_depth_.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_IMAGE_ASPECT_COLOR_BIT);
  to_read(temporal_motion_.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_IMAGE_ASPECT_COLOR_BIT);
  to_read(temporal_validity_.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_IMAGE_ASPECT_COLOR_BIT);
  temporal_depth_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  temporal_motion_layout_state_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  temporal_validity_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  if (include_owner_mask) {
    to_read(temporal_owner_mask_.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_ASPECT_COLOR_BIT);
    temporal_owner_mask_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }

  VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb,
                         0, nullptr, 0, nullptr);
  check(f.vkEndCommandBuffer(cmd), "end temporal readback");
  check(f.vkResetFences(device, 1, &fence), "reset temporal readback fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &si, fence), "submit temporal readback");
  check(f.vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ULL), "wait temporal readback");

  const auto *base = static_cast<const unsigned char *>(readback.mapped);
  out.fsr_motion.resize(std::size_t(pixels));
  std::memcpy(out.fsr_motion.data(), base + fsr_motion_offset, std::size_t(motion_bytes));
  for (auto [bytes, offset] : {std::pair{&out.reactive, reactive_offset},
                                std::pair{&out.fsr_reactive, fsr_reactive_offset},
                                std::pair{&out.fallback_reason, fallback_offset}}) {
    bytes->resize(std::size_t(pixels));
    std::memcpy(bytes->data(), base + offset, std::size_t(pixels));
  }
  out.depth.resize(std::size_t(pixels));
  std::memcpy(out.depth.data(), base, std::size_t(depth_bytes));
  out.motion.resize(std::size_t(pixels));
  std::memcpy(out.motion.data(), base + motion_offset, std::size_t(motion_bytes));
  out.validity.resize(std::size_t(pixels));
  std::memcpy(out.validity.data(), base + validity_offset, std::size_t(pixels));
  if (include_owner_mask) {
    out.owner_mask.resize(std::size_t(pixels));
    std::memcpy(out.owner_mask.data(), base + owner_offset, std::size_t(pixels));
  }
  return out;
}

bool temporal_dump_requested_for_frame(std::uint64_t frame) const noexcept {
  const auto &frames = bridge_config.temporal_dump_frames;
  return std::find(frames.begin(), frames.end(), frame) != frames.end();
}

void dump_temporal_frame_if_requested(std::uint64_t frame) {
  if (!temporal_dump_requested_for_frame(frame))
    return;
  std::array<const mw34::temporal::Pair *, 2> active_views{};
  for (const auto &[view, pair] : camera_history.pairs()) {
    if (view.role < 2u && pair.current && pair.current->frame == frame)
      active_views[view.role] = &pair;
  }
  if (!active_views[0] && !active_views[1])
    return;
  const auto rb = readback_temporal_inputs(/*include_owner_mask=*/true);
  if (!rb.allocated || !rb.width || !rb.height)
    throw std::runtime_error("Temporal dump readback unavailable for requested frame");
  for (unsigned role = 0; role < 2u; ++role) {
    if (!active_views[role])
      continue;
    mw34::temporal::TemporalDumpViewRequest req{};
    req.frame = frame;
    req.view_role = role;
    req.width = rb.width;
    req.height = rb.height;
    req.pair = active_views[role];
    req.depth = &rb.depth;
    req.motion = &rb.motion;
    req.validity = &rb.validity;
    req.owner_mask = &rb.owner_mask;
    req.frame_diagnostics = temporal_frame_diag_.get();
    req.fsr_motion = &rb.fsr_motion;
    req.fsr_reactive = &rb.fsr_reactive;
    req.fallback_reason = &rb.fallback_reason;
    req.reset_required = rb.reset_required[role];
    mw34::temporal::write_temporal_view_dump(bridge_config.temporal_dump_dir, req);
  }
}
