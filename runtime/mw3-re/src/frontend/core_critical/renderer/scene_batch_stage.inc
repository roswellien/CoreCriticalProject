// Included inside mw34::vkscene::Renderer. Owns a narrow, bounded batching
// fast path for consecutive resident unlit TL/overlay scenes (#1150).
// Uses its own command pool, fence, descriptor pool, and bounded host-visible
// upload slices so compatible resident scenes can record without stalling on
// the primary scene fence and consolidate into fewer queue submissions.
private:
  static constexpr VkDeviceSize kBatchInitialVertexBytes = 65536u;
  static constexpr VkDeviceSize kBatchInitialFogBytes = 32768u;
  static constexpr VkDeviceSize kBatchInitialTexUploadBytes = 262144u;
  static constexpr VkDeviceSize kBatchMaxVertexBytes = 2ULL * 1024ULL * 1024ULL;
  static constexpr VkDeviceSize kBatchMaxFogBytes = 1ULL * 1024ULL * 1024ULL;
  static constexpr VkDeviceSize kBatchMaxTexUploadBytes = 8ULL * 1024ULL * 1024ULL;
  static constexpr std::uint32_t kBatchMaxDescriptorSets = 512u;

  VkCommandPool batch_command_pool_{};
  VkCommandBuffer batch_cmd_{};
  VkFence batch_fence_{};
  VkDescriptorPool batch_descriptor_pool_{};
  VkQueryPool batch_profile_queries_{};
  bool batch_profile_queries_pending_{};
  Buffer batch_vertex_buffer_{};
  Buffer batch_fog_buffer_{};
  Buffer batch_tex_upload_{};
  VkDeviceSize batch_tex_copy_alignment_{16u};
  VkDeviceSize batch_vertex_offset_{};
  VkDeviceSize batch_fog_offset_{};
  VkDeviceSize batch_tex_upload_offset_{};
  std::uint32_t batch_descriptors_used_{};
  std::uint32_t batch_scenes_in_current_{};
  bool batch_recording_{};
  bool batch_in_render_pass_{};
  bool batch_pending_{};
  bool scene_batching_enabled_{true};
  std::map<std::pair<Tex *, unsigned>, VkDescriptorSet> batch_material_sets_{};
  trace::VkFrameTrace::RecordHandle batch_trace_handle_{};

  static VkDeviceSize align_batch_offset(VkDeviceSize offset, VkDeviceSize alignment) noexcept {
    if (alignment <= 1u)
      return offset;
    const VkDeviceSize remainder = offset % alignment;
    return remainder == 0u ? offset : offset + (alignment - remainder);
  }

  void batch_barrier(VkImage image_handle, VkImageLayout from, VkImageLayout to,
                     VkAccessFlags src_access, VkAccessFlags dst_access,
                     VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
                     VkImageAspectFlags aspect, unsigned base_level = 0u,
                     unsigned level_count = 1u) {
    VkImageMemoryBarrier barrier_info{};
    barrier_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier_info.srcAccessMask = src_access;
    barrier_info.dstAccessMask = dst_access;
    barrier_info.oldLayout = from;
    barrier_info.newLayout = to;
    barrier_info.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier_info.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier_info.image = image_handle;
    barrier_info.subresourceRange = {aspect, base_level, level_count, 0u, 1u};
    f.vkCmdPipelineBarrier(batch_cmd_, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1,
                           &barrier_info);
  }

  void batch_copy_in(VkBuffer buffer_handle, VkDeviceSize offset, VkImage image_handle,
                     unsigned copy_width, unsigned copy_height) {
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u};
    region.imageExtent = {copy_width, copy_height, 1u};
    f.vkCmdCopyBufferToImage(batch_cmd_, buffer_handle, image_handle,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  }

  void batch_generate_mips(Tex &texture) {
    unsigned mip_width = texture.width;
    unsigned mip_height = texture.height;
    for (unsigned level = 1u; level < texture.levels; ++level) {
      batch_barrier(texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT, level - 1u);
      const unsigned next_width = std::max(1u, mip_width / 2u);
      const unsigned next_height = std::max(1u, mip_height / 2u);
      VkImageBlit blit{};
      blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 0u, 1u};
      blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0u, 1u};
      blit.srcOffsets[1] = {int(mip_width), int(mip_height), 1};
      blit.dstOffsets[1] = {int(next_width), int(next_height), 1};
      f.vkCmdBlitImage(batch_cmd_, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                       VK_FILTER_LINEAR);
      batch_barrier(texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT, level - 1u);
      mip_width = next_width;
      mip_height = next_height;
    }
    batch_barrier(texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                  texture.levels - 1u);
    mip_levels_uploaded += texture.levels - 1u;
  }

  void batch_sync_attachments_for_pass() {
    // renderPass declares no subpass dependencies, so explicitly order prior
    // color and depth writes before loading attachments in a new render pass.
    batch_barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    batch_barrier(depthImage.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                  VK_IMAGE_ASPECT_DEPTH_BIT);
  }

  bool ensure_batch_core_objects() {
    if (batch_command_pool_ && batch_cmd_ && batch_fence_ && batch_descriptor_pool_)
      return true;
    try {
      VkPhysicalDeviceProperties props{};
      f.vkGetPhysicalDeviceProperties(gpu, &props);
      batch_tex_copy_alignment_ =
          std::max<VkDeviceSize>(16u, props.limits.optimalBufferCopyOffsetAlignment);

      if (!batch_command_pool_) {
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = family;
        check_allocation(f.vkCreateCommandPool(device, &pool_info, nullptr, &batch_command_pool_),
                         "scene batch command pool");
      }
      if (!batch_cmd_) {
        VkCommandBufferAllocateInfo alloc_info{};
        alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc_info.commandPool = batch_command_pool_;
        alloc_info.commandBufferCount = 1u;
        check_allocation(f.vkAllocateCommandBuffers(device, &alloc_info, &batch_cmd_),
                         "scene batch command buffer");
      }
      if (!batch_fence_) {
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        check_allocation(f.vkCreateFence(device, &fence_info, nullptr, &batch_fence_),
                         "scene batch fence");
      }
      if (!batch_descriptor_pool_) {
        const VkDescriptorPoolSize pool_size{
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            kBatchMaxDescriptorSets * scene_texture_bindings};
        VkDescriptorPoolCreateInfo desc_info{};
        desc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        desc_info.maxSets = kBatchMaxDescriptorSets;
        desc_info.poolSizeCount = 1u;
        desc_info.pPoolSizes = &pool_size;
        check_allocation(
            f.vkCreateDescriptorPool(device, &desc_info, nullptr, &batch_descriptor_pool_),
            "scene batch descriptor pool");
      }
      if (profile_queries && !batch_profile_queries_) {
        VkQueryPoolCreateInfo query_info{};
        query_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        query_info.queryCount = 2u;
        check_allocation(f.vkCreateQueryPool(device, &query_info, nullptr, &batch_profile_queries_),
                         "scene batch timestamp query pool");
      }
      return true;
    } catch (const PreloadAllocationFailure &) {
      destroy_scene_batch();
      return false;
    }
  }

  void collect_batch_profile_queries() {
    if (!batch_profile_queries_pending_)
      return;
    std::uint64_t values[2]{};
    check(f.vkGetQueryPoolResults(device, batch_profile_queries_, 0, 2, sizeof values, values,
                                  sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT),
          "completed scene batch timestamp results");
    const auto mask = profile_timestamp_bits == 64
                          ? ~std::uint64_t{}
                          : (std::uint64_t{1} << profile_timestamp_bits) - 1u;
    profile_gpu_ticks += (values[1] - values[0]) & mask;
    ++profile_gpu_submissions;
    batch_profile_queries_pending_ = false;
  }

  void abandon_scene_batch() noexcept {
    if (!batch_recording_)
      return;
    vk_trace_.abandon_record(batch_trace_handle_);
    batch_trace_handle_ = {};
    batch_recording_ = false;
    batch_in_render_pass_ = false;
    batch_scenes_in_current_ = 0u;
    batch_material_sets_.clear();
  }

  void destroy_scene_batch() noexcept {
    abandon_scene_batch();
    batch_pending_ = false;
    batch_profile_queries_pending_ = false;
    if (!device)
      return;
    if (batch_profile_queries_)
      f.vkDestroyQueryPool(device, std::exchange(batch_profile_queries_, VK_NULL_HANDLE), nullptr);
    if (batch_descriptor_pool_)
      f.vkDestroyDescriptorPool(device, std::exchange(batch_descriptor_pool_, VK_NULL_HANDLE),
                                nullptr);
    destroy_buffer(batch_vertex_buffer_);
    destroy_buffer(batch_fog_buffer_);
    destroy_buffer(batch_tex_upload_);
    if (batch_fence_)
      f.vkDestroyFence(device, std::exchange(batch_fence_, VK_NULL_HANDLE), nullptr);
    if (batch_command_pool_)
      f.vkDestroyCommandPool(device, std::exchange(batch_command_pool_, VK_NULL_HANDLE), nullptr);
    batch_cmd_ = VK_NULL_HANDLE;
    batch_vertex_offset_ = 0u;
    batch_fog_offset_ = 0u;
    batch_tex_upload_offset_ = 0u;
    batch_descriptors_used_ = 0u;
    batch_scenes_in_current_ = 0u;
  }

  void flush_scene_batch() {
    if (!batch_recording_)
      return;
    if (batch_in_render_pass_) {
      f.vkCmdEndRenderPass(batch_cmd_);
      batch_in_render_pass_ = false;
    }
    if (batch_profile_queries_)
      f.vkCmdWriteTimestamp(batch_cmd_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            batch_profile_queries_, 1u);
    vk_trace_.on_before_cmd_end(batch_trace_handle_, batch_cmd_);
    const VkResult end_result = f.vkEndCommandBuffer(batch_cmd_);
    vk_trace_.on_cmd_ended(batch_trace_handle_, end_result);
    batch_recording_ = false;
    batch_scenes_in_current_ = 0u;
    batch_material_sets_.clear();
    if (end_result != VK_SUCCESS) {
      vk_trace_.abandon_record(batch_trace_handle_);
      batch_trace_handle_ = {};
      check(end_result, "end scene batch");
    }
    try {
      check(f.vkResetFences(device, 1, &batch_fence_), "reset scene batch fence");
    } catch (...) {
      vk_trace_.abandon_record(batch_trace_handle_);
      batch_trace_handle_ = {};
      throw;
    }
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1u;
    submit_info.pCommandBuffers = &batch_cmd_;
    check(vk_trace_.submit(batch_trace_handle_, [&] {
            return f.vkQueueSubmit(queue, 1, &submit_info, batch_fence_);
          }),
          "submit scene batch");
    batch_trace_handle_ = {};
    batch_pending_ = true;
    batch_profile_queries_pending_ = batch_profile_queries_ != VK_NULL_HANDLE;
    ++scene_batch_counters.batch_submissions;
  }

  void settle_batch() {
    flush_scene_batch();
    if (!batch_pending_)
      return;
    sdlfe::CpuInterval interval(profile_cpu ? &profile_wait_ticks : nullptr);
    check(vk_trace_.wait_fence(
              trace::Stream::SceneBatch, trace::WaitKind::SceneFenceSettle, [&] {
                return f.vkWaitForFences(device, 1, &batch_fence_, VK_TRUE, 10000000000ULL);
              }),
          "wait previous scene batch");
    ++scene_batch_counters.settle_waits;
    collect_batch_profile_queries();
    vk_trace_.collect_completed(trace::Stream::SceneBatch);
    batch_pending_ = false;
  }

  struct BatchedScenePlan {
    VkDeviceSize vertex_bytes{};
    VkDeviceSize fog_bytes{};
    VkDeviceSize tex_upload_bytes{};
    std::vector<Tex *> bound;
    std::vector<TextureUpload> changed;
  };

  bool scene_batch_precheck(const Scene &s, bool upload_in, bool readback_out) const noexcept {
    if (!scene_batching_enabled_ || recording_backdrop || upload_in || readback_out)
      return false;
    // Enable resident overlay batching for 2x1 SSAA and native 1x1 FXAA only.
    const bool allow_ssaa_2x1 =
        !fxaa_enabled() && quality_settings.samples_x == 2u && quality_settings.samples_y == 1u;
    const bool allow_native_fxaa =
        fxaa_enabled() && quality_settings.samples_x == 1u && quality_settings.samples_y == 1u;
    if (!allow_ssaa_2x1 && !allow_native_fxaa)
      return false;
    // Briefing redraws must preserve the allocation baseline across mission target retries.
    if (s.frontend_canvas || preload_batch_inflight_)
      return false;
    // Never grow staging for a clear-only zoom pass or under a constrained upload budget.
    if (s.draws.empty() || optional_upload_cap_bytes_ != 0u)
      return false;
    if (s.pom_diagnostic_mode || s.pom_raw_readback)
      return false;
    if (!device || !colorImage.image || !depthImage.image || !framebuffer)
      return false;
    if (needs_target_update(s.width, s.height, s.frontend_canvas))
      return false;
    if (!in_attachment_layout || output_images_undefined)
      return false;
    if (!softDepthSet || !softDepthImage.view ||
        softDepthLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
      return false;
    if (s.canopy_update.active || !s.model_warmup.empty())
      return false;
    if (worldColor.image) {
      const bool inside_gameplay_world = reduced_world_phase_ == ReducedWorldPhase::world;
      const bool must_use_output_target =
          !inside_gameplay_world || s.guest_surface_write || s.frontend_canvas;
      const bool starts_reduced_world = !must_use_output_target && (leading_full_clear(s) & 1u);
      if ((must_use_output_target && reduced_world_active) || starts_reduced_world)
        return false;
    }
    const bool defer_reduced_world_fxaa =
        worldColor.image && reduced_world_phase_ == ReducedWorldPhase::world;
    const bool needs_inline_fxaa =
        gameplay_phase_ == GameplayPhase::implicit && !defer_reduced_world_fxaa &&
        (s.hud || (s.guest_surface_write && worldColor.image && !discarded_reduced_world)) &&
        quality_world_dirty && fxaa_enabled();
    if (needs_inline_fxaa)
      return false;
    if (fixtureTile && !s.hud && !s.frontend_canvas) {
      const unsigned light_count =
          std::min(unsigned(s.effect_lights.params[0]), mw34::effects::capacity);
      const unsigned weapon_count =
          std::min(unsigned(s.effect_lights.params[1]), light_count);
      if (light_count > weapon_count || fixtureGeneration != s.world_generation ||
          fixtureContext != s.world_context)
        return false;
    }
    return true;
  }

  bool prepare_batched_scene_plan(const Scene &s, BatchedScenePlan &plan) {
    if (s.vertices.size() % 32u != 0u)
      return false;
    const std::size_t vertex_count = s.vertices.size() / 32u;
    plan.vertex_bytes = std::max<VkDeviceSize>(s.vertices.size(), 32u);
    plan.fog_bytes = std::max<VkDeviceSize>(VkDeviceSize(vertex_count) * 16u, 16u);
    if (plan.vertex_bytes > kBatchMaxVertexBytes || plan.fog_bytes > kBatchMaxFogBytes)
      return false;

    for (const auto &d : s.draws) {
      if (d.model || (!s.hud && sun_lit(d)))
        return false;
      if (d.sky || d.native_sky || d.scene_color || d.canopy_glass || d.wet_pass ||
          d.effects_color || d.height_binding)
        return false;
      if (d.effects_reflection_source != mw34::world_rain::EffectsReflectionSource::None)
        return false;
      if (uses_world_range(s, d))
        return false;
      if ((d.push.mode[0] & mw34::soft_edges::kSoftEdgeFlag) != 0u)
        return false;
      if (d.texture >= 0 && std::size_t(d.texture) >= s.textures.size())
        return false;
      if (d.raw_fog) {
        if (d.raw_fog->size() != d.count || d.first > vertex_count ||
            d.count > vertex_count - d.first)
          return false;
      }
    }

    if (!s.textures.empty() && !batch_command_pool_ && !ensure_batch_core_objects())
      return false;

    plan.bound.resize(s.textures.size());
    plan.changed.clear();
    plan.tex_upload_bytes = 0u;
    for (std::size_t i = 0; i < s.textures.size(); ++i) {
      const auto &t = s.textures[i];
      if (textures_awaiting_pixels_.count(t.key) != 0u)
        return false;
      const auto found = textures.find(t.key);
      if (found == textures.end())
        return false;
      Tex &cached = found->second;
      if (!cached.image || cached.width != t.width || cached.height != t.height)
        return false;
      if (cached.hash != t.hash || !cached.valid) {
        const std::size_t texel_count = std::size_t(t.width) * t.height;
        const bool has_pixels =
            (t.format == TexFormat::rgba8888 ? t.pixels32.size() : t.pixels.size()) == texel_count;
        if (!has_pixels)
          return false;
        const auto storage =
            choose_storage(mw34::texture_staging::Pack16Rule::keep_or_widen, &cached, t);
        if (storage.recreate)
          return false;
        const VkDeviceSize aligned_offset =
            align_batch_offset(plan.tex_upload_bytes, batch_tex_copy_alignment_);
        const VkDeviceSize staged =
            mw34::texture_staging::staged_bytes(t.width, t.height, cached.pack);
        if (staged > kBatchMaxTexUploadBytes || aligned_offset > kBatchMaxTexUploadBytes - staged)
          return false;
        plan.changed.push_back({&cached, &t, cached.pack, aligned_offset});
        plan.tex_upload_bytes = aligned_offset + staged;
      }
      plan.bound[i] = &cached;
    }

    // Estimate distinct descriptor sets needed by this scene in isolation.
    std::set<std::pair<Tex *, unsigned>> scene_distinct;
    for (const auto &d : s.draws) {
      Tex *tex = d.texture >= 0 ? plan.bound[std::size_t(d.texture)] : &white;
      scene_distinct.insert({tex, d.sampler});
    }
    if (scene_distinct.size() > kBatchMaxDescriptorSets)
      return false;

    return true;
  }

  bool begin_scene_batch(VkDeviceSize min_vertex_bytes, VkDeviceSize min_fog_bytes,
                         VkDeviceSize min_tex_bytes) {
    if (!ensure_batch_core_objects())
      return false;
    if (batch_pending_)
      settle_batch();
    try {
      const VkDeviceSize want_vertex = std::min(
          kBatchMaxVertexBytes, std::max<VkDeviceSize>(min_vertex_bytes, kBatchInitialVertexBytes));
      const VkDeviceSize want_fog = std::min(
          kBatchMaxFogBytes, std::max<VkDeviceSize>(min_fog_bytes, kBatchInitialFogBytes));
      // Reserve a bounded initial texture staging slice even when the opening
      // scene uploads no textures so mid-batch in-place updates can fit without
      // forcing an early flush and settle.
      const VkDeviceSize want_tex = std::min(
          kBatchMaxTexUploadBytes,
          std::max<VkDeviceSize>(min_tex_bytes, kBatchInitialTexUploadBytes));
      ensure(batch_vertex_buffer_, want_vertex, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false);
      ensure(batch_fog_buffer_, want_fog, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false);
      ensure(batch_tex_upload_, want_tex, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
    } catch (const PreloadAllocationFailure &) {
      return false;
    }

    batch_trace_handle_ =
        vk_trace_.begin_record(trace::Stream::SceneBatch, trace::SubmissionKind::Scene);
    try {
      check(f.vkResetDescriptorPool(device, batch_descriptor_pool_, 0),
            "reset scene batch descriptor pool");
      check(f.vkResetCommandPool(device, batch_command_pool_, 0),
            "reset scene batch command pool");
      VkCommandBufferBeginInfo begin_info{};
      begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      check(f.vkBeginCommandBuffer(batch_cmd_, &begin_info), "begin scene batch");
      vk_trace_.on_cmd_began(batch_trace_handle_, batch_cmd_);
      if (batch_profile_queries_) {
        f.vkCmdResetQueryPool(batch_cmd_, batch_profile_queries_, 0u, 2u);
        f.vkCmdWriteTimestamp(batch_cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              batch_profile_queries_, 0u);
      }
    } catch (...) {
      vk_trace_.abandon_record(batch_trace_handle_);
      batch_trace_handle_ = {};
      throw;
    }
    batch_vertex_offset_ = 0u;
    batch_fog_offset_ = 0u;
    batch_tex_upload_offset_ = 0u;
    batch_descriptors_used_ = 0u;
    batch_scenes_in_current_ = 0u;
    batch_material_sets_.clear();
    batch_recording_ = true;
    batch_in_render_pass_ = false;
    return true;
  }

  bool render_batched_scene(const Scene &s, const BatchedScenePlan &plan) {
    // Count how many new descriptor sets this scene would add to the open batch.
    std::uint32_t new_descriptor_sets = 0u;
    if (batch_recording_) {
      std::set<std::pair<Tex *, unsigned>> pending_new;
      for (const auto &d : s.draws) {
        Tex *tex = d.texture >= 0 ? plan.bound[std::size_t(d.texture)] : &white;
        const std::pair<Tex *, unsigned> key{tex, d.sampler};
        if (batch_material_sets_.find(key) == batch_material_sets_.end())
          pending_new.insert(key);
      }
      new_descriptor_sets = static_cast<std::uint32_t>(pending_new.size());
    }

    const VkDeviceSize aligned_tex_start =
        align_batch_offset(batch_tex_upload_offset_, batch_tex_copy_alignment_);
    const bool fits_current_batch =
        batch_recording_ &&
        plan.vertex_bytes <= batch_vertex_buffer_.size - batch_vertex_offset_ &&
        plan.fog_bytes <= batch_fog_buffer_.size - batch_fog_offset_ &&
        (plan.tex_upload_bytes == 0u ||
         (batch_tex_upload_.buffer &&
          aligned_tex_start <= batch_tex_upload_.size &&
          plan.tex_upload_bytes <= batch_tex_upload_.size - aligned_tex_start)) &&
        batch_descriptors_used_ + new_descriptor_sets <= kBatchMaxDescriptorSets;

    const bool consolidating = fits_current_batch;
    const bool avoided_settle =
        fits_current_batch || (!batch_recording_ && !batch_pending_ && scene_pending);
    if (!fits_current_batch) {
      if (batch_recording_)
        flush_scene_batch();
      if (!begin_scene_batch(plan.vertex_bytes, plan.fog_bytes, plan.tex_upload_bytes))
        return false;
    }

    // Keep shadow anchor and fixture atlas bookkeeping identical to render_scene().
    if (lighting_settings.shadows && !s.hud) {
      if (scenesSinceShadow != ~0u)
        ++scenesSinceShadow;
      shadowAnchor.begin_scene();
      (void)shadowAnchor.choose(mw34::sun::ShadowAnchor::Batch::no_view);
      if (scenesSinceShadow <= 8u)
        ++sun_shadow_reused;
    }
    if (!s.hud && !s.frontend_canvas) {
      fixtureFrameCasters.clear();
      fixtureAtlasFrame = s.world_frame;
      fixtureAtlasRecorded = false;
    }

    // Copy vertices and raw fog into this scene's disjoint slice.
    const VkDeviceSize vertex_offset = batch_vertex_offset_;
    const VkDeviceSize fog_offset = batch_fog_offset_;
    if (!s.vertices.empty()) {
      std::memcpy(static_cast<unsigned char *>(batch_vertex_buffer_.mapped) + vertex_offset,
                  s.vertices.data(), s.vertices.size());
    }
    std::memset(static_cast<unsigned char *>(batch_fog_buffer_.mapped) + fog_offset, 0,
                static_cast<std::size_t>(plan.fog_bytes));
    for (const auto &draw : s.draws) {
      if (!draw.raw_fog)
        continue;
      std::memcpy(static_cast<unsigned char *>(batch_fog_buffer_.mapped) + fog_offset +
                      VkDeviceSize(draw.first) * 16u,
                  draw.raw_fog->data(), draw.count * 16u);
    }
    batch_vertex_offset_ += plan.vertex_bytes;
    batch_fog_offset_ += plan.fog_bytes;

    // Stage and record any in-place texture updates before entering the render pass.
    if (!plan.changed.empty()) {
      if (batch_in_render_pass_) {
        f.vkCmdEndRenderPass(batch_cmd_);
        batch_in_render_pass_ = false;
      }
      const VkDeviceSize tex_base =
          align_batch_offset(batch_tex_upload_offset_, batch_tex_copy_alignment_);
      {
        mw34::timing::ScopedDuration texture_staging_timer(
            gpu_resource_timing_.texture_upload_target());
        auto *staging = static_cast<unsigned char *>(batch_tex_upload_.mapped) + tex_base;
        for (const auto &upload_item : plan.changed) {
          const auto &t = *upload_item.ref;
          if (t.format == TexFormat::rgba8888) {
            mw34::texture_staging::stage_rgba8(staging + upload_item.offset, t.pixels32.data(),
                                               t.pixels32.size(), upload_item.pack);
          } else {
            stage_16bit(staging + upload_item.offset, t);
          }
          if (bridge_config.parallax_materials) {
            upload_item.tex->source_rgb565_hash = upload_item.tex->source_rgba8_hash = 0u;
            if (t.format == TexFormat::rgba8888) {
              const auto *pixels =
                  reinterpret_cast<const unsigned char *>(t.pixels32.data());
              upload_item.tex->source_rgb565_hash =
                  mw34::materials::canonical_upload_key(t.width, t.height, pixels, 1).hash;
              upload_item.tex->source_rgba8_hash =
                  mw34::materials::normal_hash(pixels, t.pixels32.size() * 4u);
            } else if (t.format == TexFormat::rgb565) {
              upload_item.tex->source_rgb565_hash =
                  mw34::materials::normal_hash(t.pixels.data(), t.pixels.size() * 2u);
            }
          }
          upload_item.tex->source = t.source;
        }
      }
      {
        mw34::timing::ScopedDuration texture_record_timer(
            gpu_resource_timing_.texture_upload_target());
        for (const auto &upload_item : plan.changed) {
          Tex *c = upload_item.tex;
          const TextureRef *t = upload_item.ref;
          batch_barrier(c->image,
                        c->valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                 : VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        c->valid ? VK_ACCESS_SHADER_READ_BIT : 0u, VK_ACCESS_TRANSFER_WRITE_BIT,
                        c->valid ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                 : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 0u, c->levels);
          batch_copy_in(batch_tex_upload_.buffer, tex_base + upload_item.offset, c->image, t->width,
                        t->height);
          batch_generate_mips(*c);
          c->hash = t->hash;
          c->valid = true;
          ++uploads;
        }
      }
      batch_tex_upload_offset_ = tex_base + plan.tex_upload_bytes;
    }

    // Allocate or reuse descriptor sets from the batch descriptor pool.
    std::vector<VkDescriptorSet> draw_sets(s.draws.size());
    for (std::size_t i = 0; i < s.draws.size(); ++i) {
      const auto &d = s.draws[i];
      Tex *t = d.texture >= 0 ? plan.bound[std::size_t(d.texture)] : &white;
      const std::pair<Tex *, unsigned> key{t, d.sampler};
      auto it = batch_material_sets_.find(key);
      if (it == batch_material_sets_.end()) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = batch_descriptor_pool_;
        ai.descriptorSetCount = 1u;
        ai.pSetLayouts = &setLayout;
        VkDescriptorSet set{};
        check(f.vkAllocateDescriptorSets(device, &ai, &set), "scene batch descriptor set");
        ++batch_descriptors_used_;
        VkDescriptorImageInfo info{sampler(d.sampler), t->view,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.descriptorCount = 1u;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        f.vkUpdateDescriptorSets(device, 1u, &write, 0u, nullptr);
        VkDescriptorImageInfo sky_info{sampler(3U | (3U << 4) | (3U << 8)), white.view,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write.dstBinding = 2u;
        write.pImageInfo = &sky_info;
        f.vkUpdateDescriptorSets(device, 1u, &write, 0u, nullptr);
        it = batch_material_sets_.emplace(key, set).first;
      }
      draw_sets[i] = it->second;
    }

    if (!batch_in_render_pass_) {
      batch_sync_attachments_for_pass();
      VkRenderPassBeginInfo rb{};
      rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rb.renderPass = renderPass;
      rb.framebuffer = framebuffer;
      rb.renderArea = {{0, 0}, {rw, rh}};
      f.vkCmdBeginRenderPass(batch_cmd_, &rb, VK_SUBPASS_CONTENTS_INLINE);
      batch_in_render_pass_ = true;
    }

    const VkViewport viewport{0.f, 0.f, float(rw), float(rh), 0.f, 1.f};
    f.vkCmdSetViewport(batch_cmd_, 0u, 1u, &viewport);
    f.vkCmdBindVertexBuffers(batch_cmd_, 0u, 1u, &batch_vertex_buffer_.buffer, &vertex_offset);
    f.vkCmdBindVertexBuffers(batch_cmd_, 2u, 1u, &batch_fog_buffer_.buffer, &fog_offset);

    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    VkDescriptorSet bound_set0 = VK_NULL_HANDLE;
    bool soft_set_bound = false;
    bool has_scissor = false;
    VkRect2D bound_scissor{};

    const bool combine = bridge_config.tl_combine;
    const auto same_tl = [&](unsigned a, unsigned b) {
      const auto &left = s.draws[a];
      const auto &right = s.draws[b];
      if (left.key.points || right.key.points || !left.count || !right.count ||
          left.count % 3u || right.count % 3u || left.key.packed() != right.key.packed() ||
          left.depth_only != right.depth_only ||
          !::platform::same_producer_view_bits(left.producer_view, right.producer_view) ||
          draw_sets[a] != draw_sets[b] ||
          std::memcmp(&left.push, &right.push, sizeof(Push)) != 0 ||
          std::memcmp(&left.scissor, &right.scissor, sizeof(VkRect2D)) != 0)
        return false;
      return true;
    };

    for (std::size_t order_at = 0; order_at < s.order.size(); ++order_at) {
      const auto &o = s.order[order_at];
      if (o.clear) {
        const auto &c = s.clears[o.index];
        std::vector<VkClearAttachment> attachments;
        if (c.flags & 1u) {
          VkClearAttachment a{VK_IMAGE_ASPECT_COLOR_BIT, 0u, {}};
          std::memcpy(a.clearValue.color.float32, c.color, 16u);
          attachments.push_back(a);
        }
        if ((c.flags & 2u) && s.has_depth) {
          VkClearAttachment a{VK_IMAGE_ASPECT_DEPTH_BIT, 0u, {}};
          a.clearValue.depthStencil.depth = c.z;
          attachments.push_back(a);
        }
        std::vector<VkClearRect> rects;
        for (const auto &r : c.rects)
          rects.push_back({scaled(r), 0u, 1u});
        if (!attachments.empty() && !rects.empty()) {
          f.vkCmdClearAttachments(batch_cmd_, unsigned(attachments.size()), attachments.data(),
                                  unsigned(rects.size()), rects.data());
        }
        bound_pipeline = VK_NULL_HANDLE;
        bound_set0 = VK_NULL_HANDLE;
        soft_set_bound = false;
        has_scissor = false;
        f.vkCmdBindVertexBuffers(batch_cmd_, 0u, 1u, &batch_vertex_buffer_.buffer, &vertex_offset);
        f.vkCmdBindVertexBuffers(batch_cmd_, 2u, 1u, &batch_fog_buffer_.buffer, &fog_offset);
        continue;
      }

      const auto &d = s.draws[o.index];
      if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height)
        continue;

      unsigned vertex_count = d.count;
      unsigned logical_draws = 1u;
      if (combine && !d.key.points && d.count % 3u == 0u) {
        while (order_at + 1u < s.order.size()) {
          const auto &next = s.order[order_at + 1u];
          if (next.clear)
            break;
          const auto &candidate = s.draws[next.index];
          if (std::uint64_t(d.first) + vertex_count != candidate.first ||
              std::uint64_t(vertex_count) + candidate.count > 0xffffffffULL ||
              !same_tl(o.index, next.index))
            break;
          vertex_count += candidate.count;
          ++logical_draws;
          ++order_at;
        }
      }

      if (producer_view_observer) {
        cc_mw3_re::testing::ProducerViewObservation observation{};
        observation.stage = cc_mw3_re::testing::ProducerViewStage::backend_group;
        observation.view = d.producer_view;
        observation.first = d.first;
        observation.count = vertex_count;
        observation.logical_draws = logical_draws;
        observation.combined = logical_draws > 1u;
        observation.tl_combine = combine;
        producer_view_observer->backend(observation);
      }

      const auto draw_pipeline =
          pipeline(d.key, false, false, false, false, (d.push.mode[3] & 0x80000000U) != 0u);
      if (draw_pipeline != bound_pipeline) {
        f.vkCmdBindPipeline(batch_cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pipeline);
        bound_pipeline = draw_pipeline;
        ++draw_state_counters.pipeline_binds;
      } else {
        ++draw_state_counters.pipeline_binds_saved;
      }
      if (draw_sets[o.index] != bound_set0) {
        f.vkCmdBindDescriptorSets(batch_cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0u,
                                  1u, &draw_sets[o.index], 0u, nullptr);
        bound_set0 = draw_sets[o.index];
        ++draw_state_counters.descriptor_binds;
      } else {
        ++draw_state_counters.descriptor_binds_saved;
      }
      if (!soft_set_bound) {
        f.vkCmdBindDescriptorSets(batch_cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1u,
                                  1u, &softDepthSet, 0u, nullptr);
        soft_set_bound = true;
        ++draw_state_counters.descriptor_binds;
      } else {
        ++draw_state_counters.descriptor_binds_saved;
      }

      const VkRect2D sc = scaled(d.scissor);
      const bool same_scissor =
          has_scissor && sc.offset.x == bound_scissor.offset.x &&
          sc.offset.y == bound_scissor.offset.y &&
          sc.extent.width == bound_scissor.extent.width &&
          sc.extent.height == bound_scissor.extent.height;
      if (!same_scissor) {
        f.vkCmdSetScissor(batch_cmd_, 0u, 1u, &sc);
        bound_scissor = sc;
        has_scissor = true;
        ++draw_state_counters.scissor_sets;
      } else {
        ++draw_state_counters.scissor_sets_saved;
      }

      TlPush tl{d.push, {}, {}, {}, {}};
      tl.soft_edge[2] = mw34::soft_edges::kFireballBrightness;
      tl.base.mode[0] &= ~(mw34::soft_edges::kSoftEdgeFlag |
                           mw34::soft_edges::kSoftEdgeAdditiveFlag);
      tl.base.target[3] = 0.f;
      f.vkCmdPushConstants(batch_cmd_, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u,
                           sizeof(tl), &tl);
      f.vkCmdDraw(batch_cmd_, vertex_count, 1u, d.first, 0u);

      draws += logical_draws;
      ++submitted_draws;
      combined_draws += logical_draws - 1u;
    }

    emission_draw_records += s.draws.size();
    emission_payloads += s.emissions.size();

    const bool writes_color =
        std::any_of(s.draws.begin(), s.draws.end(),
                    [](const Draw &draw) { return !draw.depth_only; });
    if (writes_color &&
        (gameplay_phase_ == GameplayPhase::world ||
         (gameplay_phase_ == GameplayPhase::implicit && !s.hud &&
          (!worldColor.image || reduced_world_active))))
      quality_world_dirty = true;
    if (reduced_world_active) {
      ++reduced_world_scenes;
      frame_has_reduced_world = true;
    }

    in_attachment_layout = true;
    ++scenes;
    ++batch_scenes_in_current_;
    ++scene_batch_counters.batched_scenes;
    if (avoided_settle)
      ++scene_batch_counters.settled_waits_avoided;
    if (consolidating)
      ++scene_batch_counters.consolidated_scenes;
    return true;
  }

public:
  void set_scene_batching_enabled_for_test(bool enabled) {
    if (!enabled && batch_recording_)
      flush_scene_batch();
    scene_batching_enabled_ = enabled;
  }
  bool scene_batch_recording_for_test() const noexcept { return batch_recording_; }

private:
