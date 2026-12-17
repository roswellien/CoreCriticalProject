// Private Renderer implementation. The alternate pair owns the inactive target;
// swapping ownership lets the existing draw/scissor/guest-transfer paths use
// rw/rh.
Image worldColor, worldDepth;
VkFramebuffer worldFramebuffer{};
unsigned alternate_width{}, alternate_height{};
bool reduced_world_active{};
bool discarded_reduced_world{};
// Tracks the output pair even while it is inactive in worldColor/worldDepth.
bool output_images_undefined{};
bool retained_color_warning{};
enum class ReconstructionStage { normal, shading, coverage };
ReconstructionStage reconstruction_stage{ReconstructionStage::normal};
bool world_scene_prepared{};
const Scene *world_shadow_scene{};
bool world_shadow_inputs_ready{};
bool world_shadow_recorded{};
ShadowFrame world_shadow_frame{};
mw34::effects::Uniform world_fixture_lights{};
Image reconstructedColor;
VkFramebuffer reconstructionFramebuffer{};
VkShaderModule coverageFrag{};

// Atmosphere roles 1 and 2 are the sky dome and horizon; 3 is world haze.
static bool uses_world_range(const Scene &scene, const Draw &draw) {
  using Purpose = ::platform::ProducerPurpose;
  const auto &view = draw.producer_view;
  return view.present && (view.purpose == Purpose::MainWorld || view.purpose == Purpose::WorldZoom) &&
         !scene.hud && !scene.frontend_canvas && !draw.native_sky && draw.sky != 1 &&
         draw.sky != 2 && !draw.depth_only && draw.key.zenable;
}
// Only opaque resident submissions can replace their shaded RGB during replay.
// Blended draws and guest uploads keep the existing ordered full-resolution
// path.
bool can_reconstruct_world(const Scene &scene, bool upload,
                           bool readback) const {
  return legacy_world_reconstruction_for_test_ &&
         worldColor.image && !scene.hud && !scene.guest_surface_write &&
         !scene.frontend_canvas && !upload && !readback &&
         !scene.draws.empty() && !(leading_full_clear(scene) & 1) &&
         std::any_of(scene.order.begin(), scene.order.end(),
                     [&](const Command &command) {
                       if (command.clear)
                         return false;
                       const auto &draw = scene.draws.at(command.index);
                       return !draw.key.blend && !draw.key.points;
                     });
}
// Keep the guest command stream ordered. Only contiguous opaque runs use the
// reconstruction path; intervening clears, fades and transparent draws retain
// their original order and full-resolution destination reads.
void render_reconstructed_world(Scene &scene) {
  // Sky routing can use a later draw's camera. Prepare the complete original
  // scene once before splitting, then share that prepared state in both passes.

  struct PreparedScene {
    Renderer &renderer;
    explicit PreparedScene(Renderer &owner, const Scene &source)
        : renderer(owner) {
      renderer.world_scene_prepared = true;
      renderer.world_shadow_scene = &source;
      renderer.world_shadow_inputs_ready = false;
      renderer.world_shadow_recorded = false;
      renderer.world_shadow_frame = {};
      renderer.world_fixture_lights = {};
    }
    ~PreparedScene() {
      renderer.world_scene_prepared = false;
      renderer.world_shadow_scene = nullptr;
      renderer.world_shadow_inputs_ready = false;
      renderer.world_shadow_recorded = false;
      renderer.world_shadow_frame = {};
      renderer.world_fixture_lights = {};
    }
  } prepared(*this, scene);
  Scene batch{};
  batch.detail_time = scene.detail_time;
  batch.world_frame = scene.world_frame;
  batch.world_generation = scene.world_generation;
  batch.world_context = scene.world_context;
  batch.world_eye = scene.world_eye;
  batch.world_eye_valid = scene.world_eye_valid;
  batch.effect_lights = scene.effect_lights;
  batch.width = scene.width;
  batch.height = scene.height;
  batch.has_depth = scene.has_depth;
  batch.model_warmup = scene.model_warmup;
  // Load every model before shadow preparation so later batches can cast into
  // the same full-scene maps as the first batch.
  for (const auto &draw : scene.draws)
    if (draw.model)
      batch.model_warmup.push_back(draw.model->geometry);
  // Geometry, immutable texture inputs and emission indices have one owner.
  // Move their containers for batching, then restore them even on exceptions.
  struct ResidentInputs {
    Scene &source;
    Scene &batch;
    ResidentInputs(Scene &source_scene, Scene &batch_scene)
        : source(source_scene), batch(batch_scene) {
      swap();
    }
    void swap() {
      source.vertices.swap(batch.vertices);
      source.textures.swap(batch.textures);
      std::swap(source.emissions, batch.emissions);
    }
    ~ResidentInputs() { swap(); }
  } inputs(scene, batch);
  const auto original_scene_count = scenes;
  auto prepared_draws = scene.draws;
  std::vector<unsigned> original_indices;
  bool opaque = false, has_draw = false;
  auto flush = [&] {
    if (batch.order.empty())
      return;
    if (opaque && has_draw && !(leading_full_clear(batch) & 1))
      render_opaque_world_batch(batch);
    else
      render_scene(batch, false, false);
    for (size_t index = 0; index < original_indices.size(); ++index)
      prepared_draws[original_indices[index]] = batch.draws[index];
    batch.order.clear();
    batch.draws.clear();
    batch.clears.clear();
    original_indices.clear();
    has_draw = false;
  };
  for (const auto &command : scene.order) {
    if (command.clear) {
      batch.order.push_back({true, unsigned(batch.clears.size())});
      batch.clears.push_back(scene.clears.at(command.index));
    } else {
      const auto &draw = scene.draws.at(command.index);
      const bool next_opaque = !draw.key.blend && !draw.key.points && !draw.native_sky && draw.sky != 1 && draw.sky != 2;
      if (has_draw) {
        const auto &previous = batch.draws.back();
        const bool ranged = uses_world_range(scene, draw);
        // Reconstructed RGB must never include another view or an exempt sky
        // draw behind a subsequently discarded pixel.
        if (opaque != next_opaque ||
            (opaque && (ranged != uses_world_range(scene, previous) ||
                        (ranged && !::platform::same_producer_view_bits(draw.producer_view, previous.producer_view)))))
          flush();
      }
      opaque = next_opaque;
      has_draw = true;
      batch.order.push_back({false, unsigned(batch.draws.size())});
      batch.draws.push_back(draw);
      original_indices.push_back(command.index);
    }
  }
  flush();
  scene.draws.swap(prepared_draws);
  // Batching and coverage replay are GPU work, not additional guest scenes.
  scenes = original_scene_count + 1;
}
void render_opaque_world_batch(Scene &scene) {
  finish_world();
  struct ResetStage {
    Renderer &renderer;
    ~ResetStage() {
      renderer.reconstruction_stage = ReconstructionStage::normal;
    }
  } reset{*this};
  reconstruction_stage = ReconstructionStage::shading;
  select_world_target(true, false, WorldPromotionReason::other);
  render_scene(scene, false, false);
  settle();
  reconstruct_world_color();
  reconstruction_stage = ReconstructionStage::coverage;
  render_scene(scene, false, false);
  if (gameplay_phase_ == GameplayPhase::implicit)
    quality_world_dirty = false;
  ++coverage_scenes;
}
void reconstruct_world_color() {
  check(f.vkResetCommandPool(device, commandPool, 0),
        "reset reconstruction pool");
  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  trace::VkFrameTrace::ScopedRecord aux_trace(
      vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxReconstruction);
  check(f.vkBeginCommandBuffer(cmd, &begin), "begin reconstruction");
  aux_trace.on_cmd_began(cmd);
  barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  barrier(depthImage.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
  const auto shaded_image = colorImage.image;
  const auto shaded_width = rw, shaded_height = rh;
  // No promotion copy: keep the old output color and precise output depth.
  // The original geometry/depth operations will update those during replay.
  select_world_target(false, true, WorldPromotionReason::other);
  barrier(reconstructedColor.image, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT);
  blit_img(shaded_image, shaded_width, shaded_height, reconstructedColor.image,
           rw, rh, VK_IMAGE_ASPECT_COLOR_BIT, VK_FILTER_LINEAR);
  barrier(reconstructedColor.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  const bool filter_batch = fxaa_enabled() && gameplay_phase_ == GameplayPhase::implicit;
  if (filter_batch) {
    std::swap(colorImage, reconstructedColor);
    std::swap(framebuffer, reconstructionFramebuffer);
    quality_world_dirty = true;
    record_fxaa();
    barrier(depthImage.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    std::swap(colorImage, reconstructedColor);
    std::swap(framebuffer, reconstructionFramebuffer);
  }
  barrier(reconstructedColor.image,
          filter_batch ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                       : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          filter_batch ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                       : VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  in_attachment_layout = false;
  if (gameplay_phase_ == GameplayPhase::implicit)
    quality_world_dirty = false;
  aux_trace.on_before_cmd_end(cmd);
  const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
  aux_trace.on_cmd_ended(aux_end_r);
  check(aux_end_r, "end reconstruction");
  check(f.vkResetFences(device, 1, &fence), "reset reconstruction fence");
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &cmd;
  check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
        "submit reconstruction");
  scene_pending = true;
}
unsigned world_scale_percent() const {
  const unsigned percent = bridge_config.world_scale_percent;
  if (percent < 50 || percent > 100)
    throw std::runtime_error(
        "--cc-world-scale requires an integer from 50 to 100");
  return percent;
}
// Full color replacement is required before reducing a retained output image.
static unsigned leading_full_clear(const Scene &scene) {
  unsigned cleared = 0;
  for (const auto &command : scene.order) {
    if (!command.clear)
      break;
    const auto &clear = scene.clears.at(command.index);
    for (const auto &rect : clear.rects) {
      if (rect.offset.x == 0 && rect.offset.y == 0 &&
          rect.extent.width == scene.width &&
          rect.extent.height == scene.height)
        cleared |= clear.flags;
    }
  }
  return scene.has_depth ? cleared : 0;
}
void destroy_world_target() {
  frame_has_reduced_world = false;
  destroy_range_backdrops();
  for (auto &snapshot : zoom_main_depths_) {
    destroy_range_image(snapshot.depth);
    snapshot.extent = {};
  }
  for (auto &snapshot : zoom_pass_depths_) {
    destroy_range_image(snapshot.depth);
    snapshot.extent = {};
  }
  zoom_main_depth_target_ = zoom_pass_depth_target_ = 0;
  reset_zoom_flare_depth();
  destroy_flare_sky_targets();
  if (reconstructionFramebuffer)
    f.vkDestroyFramebuffer(device, reconstructionFramebuffer, nullptr);
  reconstructionFramebuffer = {};
  if (reconstructedColor.view)
    f.vkDestroyImageView(device, reconstructedColor.view, nullptr);
  if (reconstructedColor.image)
    f.vkDestroyImage(device, reconstructedColor.image, nullptr);
  if (reconstructedColor.memory)
    release_memory(device, reconstructedColor.memory, nullptr);
  reconstructedColor = {};
  if (worldFramebuffer)
    f.vkDestroyFramebuffer(device, worldFramebuffer, nullptr);
  worldFramebuffer = {};
  for (Image *image : {&worldColor, &worldDepth}) {
    if (image->view)
      f.vkDestroyImageView(device, image->view, nullptr);
    if (image->image)
      f.vkDestroyImage(device, image->image, nullptr);
    if (image->memory)
      release_memory(device, image->memory, nullptr);
    *image = {};
  }
  reduced_world_active = false;
  discarded_reduced_world = false;
}
void create_world_target_into(Image &out_world_color, Image &out_world_depth,
                              VkFramebuffer &out_world_framebuffer,
                              Image &out_reconstructed_color,
                              VkFramebuffer &out_reconstruction_framebuffer,
                              unsigned &out_alternate_width,
                              unsigned &out_alternate_height,
                              VkImageView output_depth_view,
                              unsigned output_rw, unsigned output_rh,
                              unsigned guest_w, unsigned guest_h,
                              bool is_frontend, unsigned percent,
                              unsigned samples_x, unsigned samples_y,
                              VkImageUsageFlags extra_depth_usage) {
  if (percent < 50 || percent > 100)
    throw std::runtime_error(
        "--cc-world-scale requires an integer from 50 to 100");
  if (percent == 100 || is_frontend) {
    out_alternate_width = 0;
    out_alternate_height = 0;
    return;
  }
  if (samples_x != 1 || samples_y != 1)
    throw std::runtime_error(
        "--cc-world-scale below 100 requires AA off or FXAA, not SSAA");
  out_alternate_width =
      std::max(1U, unsigned(std::uint64_t(output_rw) * percent / 100));
  out_alternate_height =
      std::max(1U, unsigned(std::uint64_t(output_rh) * percent / 100));
  const auto color_format =
      rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16;
  for (auto format : {color_format, VK_FORMAT_D32_SFLOAT}) {
    VkFormatProperties properties{};
    f.vkGetPhysicalDeviceFormatProperties(gpu, format, &properties);
    auto required =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if (format == color_format)
      required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((properties.optimalTilingFeatures & required) != required)
      throw std::runtime_error("Reduced world resolution needs color/depth "
                               "blits and linear color filtering");
  }
  image(out_world_color.image, out_world_color.memory, out_world_color.view,
        out_alternate_width, out_alternate_height, color_format,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
  image(out_world_depth.image, out_world_depth.memory, out_world_depth.view,
        out_alternate_width, out_alternate_height, VK_FORMAT_D32_SFLOAT,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            extra_depth_usage,
        VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, TargetFaultKind::resize);
  const VkImageView views[]{out_world_color.view, out_world_depth.view};
  VkFramebufferCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  info.renderPass = renderPass;
  info.attachmentCount = 2;
  info.pAttachments = views;
  info.width = out_alternate_width;
  info.height = out_alternate_height;
  info.layers = 1;
  create_target_framebuffer(info, out_world_framebuffer, "world framebuffer");
  image(out_reconstructed_color.image, out_reconstructed_color.memory,
        out_reconstructed_color.view, output_rw, output_rh, color_format,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
  const VkImageView reconstruction_views[]{out_reconstructed_color.view,
                                           output_depth_view};
  info.pAttachments = reconstruction_views;
  info.width = output_rw;
  info.height = output_rh;
  create_target_framebuffer(info, out_reconstruction_framebuffer,
                            "reconstruction framebuffer");
  MW3_LOG(I,
          "World resolution: internal %ux%u, output %ux%u, guest %ux%u\n",
          out_alternate_width, out_alternate_height, output_rw, output_rh,
          guest_w, guest_h);
}
void create_world_target() {
  const auto samples = sample_grid();
  create_world_target_into(worldColor, worldDepth, worldFramebuffer,
                           reconstructedColor, reconstructionFramebuffer,
                           alternate_width, alternate_height, depthImage.view,
                           rw, rh, width, height, target_frontend,
                           world_scale_percent(), samples.x, samples.y,
                           lens_flare_depth_usage());
}
void select_world_target(bool reduced, bool discard,
                         WorldPromotionReason promotion_reason = WorldPromotionReason::other) {
  if (!worldColor.image || reduced == reduced_world_active)
    return;
  settle();
  if (!discard) {
    check(f.vkResetCommandPool(device, commandPool, 0),
          "reset world transfer pool");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxWorldTransfer);
    check(f.vkBeginCommandBuffer(cmd, &begin), "begin world transfer");
    aux_trace.on_cmd_began(cmd);
    auto source_color_layout =
        in_attachment_layout ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    auto source_depth_layout =
        in_attachment_layout ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAccessFlags source_color_access = in_attachment_layout ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                                            : VK_ACCESS_TRANSFER_READ_BIT;
    VkAccessFlags source_depth_access =
        in_attachment_layout ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                             : VK_ACCESS_TRANSFER_READ_BIT;
    // target() creates the output pair in UNDEFINED, independently of the
    // previous target's attachment flag. Reduced entry reads that output pair;
    // promotion instead overwrites it as the transfer destination.
    const bool fresh_output = !reduced_world_active && output_images_undefined;
    if (fresh_output) {
      source_color_layout = VK_IMAGE_LAYOUT_UNDEFINED;
      source_depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
      source_color_access = 0;
      source_depth_access = 0;
    }
    barrier(colorImage.image, source_color_layout,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            source_color_access,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    barrier(depthImage.image, source_depth_layout,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            source_depth_access,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    for (auto [target, aspect] :
         {std::pair{worldColor.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)},
          std::pair{worldDepth.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)}})
      barrier(target, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, aspect);
    blit_img(colorImage.image, rw, rh, worldColor.image, alternate_width,
             alternate_height, VK_IMAGE_ASPECT_COLOR_BIT, VK_FILTER_LINEAR);
    blit_img(depthImage.image, rw, rh, worldDepth.image, alternate_width,
             alternate_height, VK_IMAGE_ASPECT_DEPTH_BIT, VK_FILTER_NEAREST);
    for (auto [target, aspect] :
         {std::pair{worldColor.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)},
          std::pair{worldDepth.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)}})
      barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              aspect);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(aux_end_r);
    check(aux_end_r, "end world transfer");
    check(f.vkResetFences(device, 1, &fence), "reset world transfer fence");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
          "submit world transfer");
    scene_pending = true;
    output_images_undefined = false;
  }
  std::swap(colorImage, worldColor);
  std::swap(depthImage, worldDepth);
  std::swap(framebuffer, worldFramebuffer);
  std::swap(rw, alternate_width);
  std::swap(rh, alternate_height);
  scale_x = float(rw) / float(width);
  in_attachment_layout = false;
  reduced_world_active = reduced;
  if (reduced)
    discarded_reduced_world = false;
  if (!reduced) {
    ++world_promotions;
    if (promotion_reason == WorldPromotionReason::world_phase)
      ++world_phase_promotions;
    else
      ++other_promotions;
  }
}
