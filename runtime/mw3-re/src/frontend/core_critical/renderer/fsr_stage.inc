// Included inside mw34::vkscene::Renderer. FSR temporal upscaling of the world picture (#869).
// Nothing here allocates or records unless bridge_config.fsr is set.
//
// end_gameplay_world() runs it between the last world draw and the first HUD draw:
//   1. prepare_fsr_inputs() resolves this frame's motion early and copies the world colour.
//   2. The ordinary promotion fills the output pair (its depth is still needed by the HUD).
//   3. upscale_world_with_fsr() replaces the output colour with the FSR result.
// At 100% world scale the two sizes are equal and FSR acts as anti-aliasing only.

VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR fsr_derivative_features_{
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
std::unique_ptr<mw34::fsr::Upscaler> fsr_;
Image fsr_color_{};  // render size, R8G8B8A8_UNORM copy of the world colour
Image fsr_output_{}; // output size, R8G8B8A8_UNORM storage image
static constexpr VkImageUsageFlags kFsrOutputUsage =
    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
VkExtent2D fsr_render_size_{}, fsr_output_size_{};
// The history continues only when consecutive drawn frames were upscaled.
std::uint64_t fsr_last_frame_{};
bool fsr_zoom_open_{};
// The sets that recorded the last two upscales, oldest first.
std::array<std::uint64_t, 2> fsr_upscale_serials_{};
std::chrono::steady_clock::time_point fsr_last_time_{};
std::uint64_t fsr_dispatches_{}, fsr_resets_{}, fsr_skipped_frames_{};
// Frame whose motion was resolved before the HUD, so completion need not repeat it.
std::uint64_t temporal_motion_frame_{};
mw34::temporal::Reset temporal_motion_reset_{mw34::temporal::Reset::first};
std::optional<mw34::fsr::Frame> fsr_frame_;

// Resolves motion for a frame that is still being drawn. Every world camera has been seen by
// now; the HUD adds none. The real history is completed after the HUD, so this works on a copy.
bool resolve_motion_before_hud(const mw34::temporal::DrawnFrame::Packet &packet) {
  if (temporal_frame_poisoned_ || !temporal_depth_captured_this_frame_)
    return false;
  const bool zoom_was_open = std::exchange(fsr_zoom_open_, false);
  auto drawn_history = camera_history;
  observe_drawn_camera_frame(packet);
  camera_history.complete(packet.frame, drawn_output_identity()[0]);
  try {
    dispatch_temporal_motion();
  } catch (...) {
    camera_history = std::move(drawn_history);
    throw;
  }
  temporal_motion_frame_ = packet.frame;
  temporal_motion_reset_ = camera_history.last_reset();
  std::swap(camera_history, drawn_history);
  // drawn_history now holds the completed pair; keep the main view's camera for FSR.
  const mw34::temporal::Pair *main_view = nullptr;
  for (const auto &[view, pair] : drawn_history.pairs()) {
    if (view.role == 0 && pair.current)
      main_view = &pair;
    if (view.role == 1 && pair.current && pair.current->frame == packet.frame)
      fsr_zoom_open_ = true;
  }
  if (!main_view)
    return false;
  const auto &camera = *main_view->current;
  const auto render = internal_world_extent();
  const auto projection =
      mw34::temporal::internal_projection(camera, render.width, render.height);
  mw34::fsr::Frame frame;
  frame.render_size = render;
  frame.output_size = output_world_extent();
  frame.jitter = camera.jitter;
  frame.near_plane = camera.projection[0];
  frame.far_plane = camera.far_clip;
  frame.vertical_field_of_view =
      2.f * std::atan(0.5f * float(render.height) / std::abs(projection[1]));
  // FSR keeps one history for the whole picture, so a zoom window that opens, closes or jumps
  // ends it too.
  const bool zoom_jumped =
      fsr_zoom_open_ != zoom_was_open || (fsr_zoom_open_ && temporal_reset_required_[1]);
  frame.reset =
      temporal_reset_required_[0] || zoom_jumped || fsr_last_frame_ + 1 != packet.frame;
  fsr_frame_ = frame;
  return true;
}

void destroy_fsr_targets() noexcept {
  destroy_range_image(fsr_color_);
  destroy_range_image(fsr_output_);
  fsr_render_size_ = fsr_output_size_ = {};
}

void destroy_fsr() noexcept {
  fsr_.reset();
  destroy_fsr_targets();
}

bool fsr_targets_fit(const mw34::fsr::Frame &frame) const {
  const auto same = [](VkExtent2D a, VkExtent2D b) {
    return a.width == b.width && a.height == b.height;
  };
  return same(fsr_render_size_, frame.render_size) && same(fsr_output_size_, frame.output_size);
}
bool fsr_ready_for(const mw34::fsr::Frame &frame) const {
  return fsr_ && fsr_targets_fit(frame);
}

// The caller has waited for all submitted work.
void ensure_fsr_targets(const mw34::fsr::Frame &frame) {
  if (fsr_targets_fit(frame))
    return;
  destroy_fsr_targets();
  image(fsr_color_.image, fsr_color_.memory, fsr_color_.view, frame.render_size.width,
        frame.render_size.height, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
        1, nullptr, TargetFaultKind::none, false);
  image(fsr_output_.image, fsr_output_.memory, fsr_output_.view, frame.output_size.width,
        frame.output_size.height, VK_FORMAT_R8G8B8A8_UNORM, kFsrOutputUsage,
        VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::none, false);
  fsr_render_size_ = frame.render_size;
  fsr_output_size_ = frame.output_size;
}

std::unique_ptr<mw34::fsr::Upscaler> create_fsr() {
  using mw34::fsr::Generation;
  const int forced = bridge_config.fsr_generation.value_or(0);
  if (forced == 4 && !fsr4_enabled_)
    throw std::runtime_error("FSR: this GPU offers no FSR 4, its Vulkan features are missing");
  Generation generation = fsr4_enabled_ ? Generation::best : Generation::fsr3;
  if (forced == 4)
    generation = Generation::fsr4;
  else if (forced == 3)
    generation = Generation::fsr3;
  return std::make_unique<mw34::fsr::Upscaler>(
      mw34::fsr::Device{gpu, device, f.vkGetDeviceProcAddr}, generation);
}

// Finds out at startup whether FSR runs here, while the renderer can still start without it.
// The first world frame would be too late: everything is sized for FSR by then.
void require_working_fsr() {
  // Without a window to choose a GPU for there is no device yet; the first world frame then
  // creates FSR instead.
  if (!bridge_config.fsr || fsr_ || !device)
    return;
  try {
    init_temporal(); // checks the image formats and limits FSR's inputs need
    auto upscaler = create_fsr();
    // Creating a context builds AMD's shaders, which is where an unsuitable driver fails.
    // The first world frame replaces this context with one of its own size. Running out of
    // video memory there is caught by give_up_on_fsr().
    upscaler->prepare({640, 360}, {1280, 720});
    fsr_ = std::move(upscaler);
  } catch (const DeviceLost &) {
    throw;
  } catch (const std::exception &error) {
    throw mw34::fsr::Unavailable(error.what());
  }
}

// Call only while handling an FSR failure, before anything of it was submitted. The ordinary
// enlarged picture then finishes this frame. Later ones are drawn at full size, and the next
// mission's renderer is built without FSR.
void give_up_on_fsr(const std::exception &error) {
  if (!bridge_config.fsr_may_fall_back || dynamic_cast<const DeviceLost *>(&error))
    throw;
  MW3_LOG(E,
          "FSR stopped working: %s. This mission goes on at full resolution without "
          "anti-aliasing\n",
          error.what());
  fsr_failed_ = true;
}

// The rest of the mission can use the video memory. Runs the frame after the failure, when no
// half-recorded commands name these images any more.
void release_failed_fsr() {
  if (!fsr_ && !fsr_color_.image && !temporal_depth_.image)
    return;
  settle();
  destroy_fsr();
  destroy_temporal_targets();
}

// The caller has waited for all submitted work.
void ensure_fsr(mw34::fsr::Frame &frame) {
  if (fsr_failure_for_test == FsrFailureForTest::context)
    throw std::runtime_error("context failure asked for by a check");
  if (!fsr_)
    fsr_ = create_fsr();
  ensure_fsr_targets(frame);
  if (fsr_->prepare(frame.render_size, frame.output_size)) {
    frame.reset = true;
    MW3_LOG(I, "[FSR] FSR %s on: world %ux%u, output %ux%u\n", fsr_->version().c_str(),
            frame.render_size.width, frame.render_size.height, frame.output_size.width,
            frame.output_size.height);
  }
}

template <typename Record> void submit_fsr_commands(const char *what, Record &&record) {
  check(f.vkResetCommandPool(device, commandPool, 0), what);
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  check(f.vkBeginCommandBuffer(cmd, &begin), what);
  record_wait_for_earlier_scenes();
  record();
  check(f.vkEndCommandBuffer(cmd), what);
  check(f.vkResetFences(device, 1, &fence), what);
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &cmd;
  check(f.vkQueueSubmit(queue, 1, &submit, fence), what);
  scene_pending = true;
}

// Returns false when this frame cannot be upscaled; the ordinary promotion is then its picture.
bool prepare_fsr_inputs(const mw34::temporal::DrawnFrame::Packet &packet) {
  fsr_frame_.reset();
  if (fsr_failed_) {
    release_failed_fsr();
    return false;
  }
  if (!resolve_motion_before_hud(packet)) {
    ++fsr_skipped_frames_;
    return false;
  }
  if (!fsr_ready_for(*fsr_frame_)) {
    settle();
    try {
      ensure_fsr(*fsr_frame_);
    } catch (const std::exception &error) {
      give_up_on_fsr(error);
      return false;
    }
  }
  take_scene_slot();
  submit_fsr_commands("FSR colour copy", [this] {
    const auto attachment = in_attachment_layout ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAccessFlags access = in_attachment_layout ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                                      : VK_ACCESS_TRANSFER_READ_BIT;
    barrier(colorImage.image, attachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, access,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    barrier(fsr_color_.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    // A blit, not a copy: the world target may be R5G6B5.
    blit_img(colorImage.image, rw, rh, fsr_color_.image, fsr_render_size_.width,
             fsr_render_size_.height, VK_IMAGE_ASPECT_COLOR_BIT, VK_FILTER_NEAREST);
    barrier(fsr_color_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    if (in_attachment_layout)
      barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, attachment,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
  });
  return true;
}

// The output pair is active again: colorImage is the output colour.
void upscale_world_with_fsr(std::uint64_t drawn_frame) {
  auto &frame = *fsr_frame_;
  if (rw != frame.output_size.width || rh != frame.output_size.height)
    throw std::runtime_error("FSR: the output changed size while the world was finished");
  const auto now = std::chrono::steady_clock::now();
  const float elapsed = std::chrono::duration<float, std::milli>(now - fsr_last_time_).count();
  // FSR wants a real, positive frame time. After a pause the history is reset anyway.
  frame.milliseconds_since_last_frame = frame.reset ? 16.f : std::clamp(elapsed, 0.1f, 100.f);
  take_scene_slot();
  // The SDK reuses its own constants and descriptors after a few frames and does not say how
  // many. Two upscales in flight is what any renderer with two frames in flight gives it.
  wait_scene_serial(fsr_upscale_serials_[0]);
  fsr_upscale_serials_ = {fsr_upscale_serials_[1], scene_serial_};
  const auto record_upscale = [this, &frame] {
    barrier(fsr_output_.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
            VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    frame.commands = cmd;
    frame.sharpness = bridge_config.fsr_sharpness.value_or(
        mw34::fsr::default_sharpness(frame.render_size, frame.output_size));
    frame.color = fsr_color_.image;
    frame.depth = temporal_depth_.image;
    frame.motion = temporal_fsr_motion_.image;
    frame.reactive = temporal_fsr_reactive_.image;
    frame.output = fsr_output_.image;
    try {
      if (fsr_failure_for_test == FsrFailureForTest::dispatch)
        throw std::runtime_error("dispatch failure asked for by a check");
      fsr_->record(frame);
    } catch (const std::exception &error) {
      throw mw34::fsr::Unavailable(error.what());
    }
    barrier(fsr_output_.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
    const auto attachment = in_attachment_layout ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier(colorImage.image, attachment, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            in_attachment_layout ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                 : VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    blit_img(fsr_output_.image, rw, rh, colorImage.image, rw, rh, VK_IMAGE_ASPECT_COLOR_BIT,
             VK_FILTER_NEAREST);
    barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, attachment,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT |
                (in_attachment_layout ? VkAccessFlags(VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT)
                                      : VkAccessFlags(0)),
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
  };
  try {
    submit_fsr_commands("FSR upscale", record_upscale);
  } catch (const mw34::fsr::Unavailable &error) {
    // Nothing was submitted, so the output still holds the ordinary enlarged picture.
    give_up_on_fsr(error);
    return;
  }
  fsr_last_time_ = now;
  fsr_last_frame_ = drawn_frame;
  ++fsr_dispatches_;
  fsr_resets_ += frame.reset;
  // Sparse proof in the log that the live picture really goes through FSR.
  if (fsr_dispatches_ == 1 || fsr_dispatches_ % 600 == 0)
    MW3_LOG(I, "[FSR] %llu frames upscaled, %llu history resets, %llu frames without FSR\n",
            static_cast<unsigned long long>(fsr_dispatches_),
            static_cast<unsigned long long>(fsr_resets_),
            static_cast<unsigned long long>(fsr_skipped_frames_));
}

// Output colour as tightly packed R8G8B8A8, for authored checks.
std::vector<std::uint8_t> read_output_color() {
  if (!rgba || reduced_world_active)
    throw std::runtime_error("FSR check needs the R8G8B8A8 output to be active");
  settle();
  const VkDeviceSize bytes = VkDeviceSize(rw) * rh * 4;
  ensure(readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  submit_fsr_commands("output colour readback", [this] {
    const auto attachment = in_attachment_layout ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const auto move = [&](VkImageLayout from, VkImageLayout to) {
      barrier(colorImage.image, from, to, VK_ACCESS_MEMORY_WRITE_BIT,
              VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
    };
    move(attachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {rw, rh, 1};
    f.vkCmdCopyImageToBuffer(cmd, colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &copy);
    move(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, attachment);
  });
  settle();
  const auto *first = static_cast<const std::uint8_t *>(readback.mapped);
  return {first, first + bytes};
}
