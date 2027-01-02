// Included inside Renderer. Lets the next scene be prepared while the GPU still
// draws earlier ones (#1150).
//
// A scene's commands, descriptors and mapped buffers may not be rewritten until
// the GPU has finished with them. With one set of them, every scene waits for the
// one before it. Here each scene takes the next set of a small ring and waits only
// for that set's previous use, several scenes ago.
//
// The renderer's own members, listed in `swap_scene_slot`, always hold the set in use;
// the other sets wait in `spare_slots_`, oldest first. What only the GPU writes stays
// shared, because scenes run there one after another: the tiled light lists alone are
// 171 MiB in C3M6. settle() waits for every set, so a path that is not converted keeps
// the full wait it always had.

// What the temporal inputs write for one scene or one motion dispatch.
struct TemporalSlotData {
  VkDescriptorPool object_pool{};
  unsigned object_pool_capacity{};
  Buffer object_ubo, prev_skin;
  // The replay's own commands: a command pool may not be used by two threads at once.
  VkCommandPool replay_pool{};
  VkCommandBuffer replay_commands{};
  VkDescriptorPool motion_pool{};
  VkDescriptorSet motion_set{};
  Buffer motion_ubo, object_validity;
  // Which allocation of the temporal images motion_set names; 0 when it must be written.
  std::uint64_t motion_targets{};
};
struct SceneSlot {
  VkCommandPool command_pool{};
  VkCommandBuffer command_buffer{};
  VkFence submitted_fence{};
  bool pending{};
  std::vector<std::shared_ptr<const NativeAlphaOutput>> native_alpha;
  std::shared_ptr<NativeAlphaArena> native_alpha_arena;
  VkDescriptorPool descriptors{};
  unsigned descriptor_capacity{};
  Buffer vertices, screen_2d, normals, fog, texture_upload, sun, skin, effects, height, fixture_vertices;
  Buffer tiled_views;
  VkDescriptorPool tiled_pool{};
  std::vector<VkDescriptorSet> tiled_sets;
  std::array<std::array<VkDescriptorBufferInfo, 3>, mw34::tiled::max_views> tiled_info{};
  Buffer flare_sources, flare_sprites;
  VkDescriptorPool flare_descriptors{};
  VkDescriptorSet flare_set{};
  TemporalSlotData temporal;
  std::uint64_t serial{};
};
// A frame submits its sky backdrop, world, FXAA, lens flare and HUD separately, and an open
// zoom window adds two depth copies, a picture copy and its own scene. Ten sets let the
// next frame start while those nine are still queued.
static constexpr std::size_t kSpareSceneSlots = 9;
// Temporal upscaling adds the depth copy, the motion, the colour copy, the upscale and the
// change of target. More sets than the default frame needs would only cost it memory.
static constexpr std::size_t kTemporalSpareSceneSlots = 15;
// Not inside the renderer: the checks keep several renderers on the stack.
std::vector<SceneSlot> spare_slots_ = std::vector<SceneSlot>(kTemporalSpareSceneSlots);
std::size_t spare_slots_in_use() const {
  return bridge_config.temporal_inputs ? kTemporalSpareSceneSlots : kSpareSceneSlots;
}
TemporalSlotData temporal_slot_{};
// Counts the sets taken, so that a later step can wait for one earlier submission.
std::uint64_t scene_serial_{}, last_scene_serial_{};
std::size_t oldest_spare_{};
bool overlap_scene_{};
// Room every set's texture upload buffer keeps for the HUD, so drawing the HUD needs no
// allocation during play whichever set it gets.
VkDeviceSize reserved_hud_upload_{};
std::uint64_t overlapped_scenes_{};
std::uint64_t full_waits_{};
bool overlap_requested_ = [] {
  const char *value = std::getenv("MW3_CC_SCENE_OVERLAP");
  return value && *value == '1';
}();

public:
static constexpr std::size_t scene_slot_count() { return kSpareSceneSlots + 1; }
bool scene_overlap() const { return overlap_requested_; }
// Chosen by the renderer's owner before the first scene. Off, every scene waits for
// the one before it, as it always did.
void set_scene_overlap(bool on) { overlap_requested_ = on; }
// Scenes prepared while the GPU was still drawing the one before.
std::uint64_t overlapped_scenes() const { return overlapped_scenes_; }
// How often the CPU waited for every scene, finished or not.
std::uint64_t full_waits() const { return full_waits_; }

private:

void swap_scene_slot(SceneSlot &slot) {
  std::swap(commandPool, slot.command_pool);
  std::swap(cmd, slot.command_buffer);
  std::swap(fence, slot.submitted_fence);
  std::swap(scene_pending, slot.pending);
  std::swap(native_alpha_inflight_, slot.native_alpha);
  std::swap(native_alpha_arena_, slot.native_alpha_arena);
  std::swap(descriptorPool, slot.descriptors);
  std::swap(descriptorCapacity, slot.descriptor_capacity);
  std::swap(vertexBuffer, slot.vertices);
  std::swap(screen2dBuffer, slot.screen_2d);
  std::swap(normalBuffer, slot.normals);
  std::swap(fogBuffer, slot.fog);
  std::swap(texUpload, slot.texture_upload);
  std::swap(sunBuffer, slot.sun);
  std::swap(skinBuffer, slot.skin);
  std::swap(effectBuffer, slot.effects);
  std::swap(height_upload, slot.height);
  std::swap(fixtureTlBuffer, slot.fixture_vertices);
  std::swap(tiledViews, slot.tiled_views);
  std::swap(tiledPool, slot.tiled_pool);
  std::swap(tiledSets, slot.tiled_sets);
  std::swap(tiledDescriptorInfo, slot.tiled_info);
  std::swap(flare_sources_, slot.flare_sources);
  std::swap(flare_sprites_, slot.flare_sprites);
  std::swap(flare_pool_, slot.flare_descriptors);
  std::swap(flare_set_, slot.flare_set);
  std::swap(temporal_slot_, slot.temporal);
  std::swap(scene_serial_, slot.serial);
}

void wait_spare_slot(SceneSlot &slot) {
  if (!slot.pending) {
    slot.native_alpha.clear();
    return;
  }
  sdlfe::CpuInterval interval(profile_cpu ? &profile_wait_ticks : nullptr);
  if (native_alpha_recording_)
      ++native_alpha_fence_waits_;
  check(f.vkWaitForFences(device, 1, &slot.submitted_fence, VK_TRUE, 10000000000ULL),
        "wait earlier scene");
  slot.pending = false;
  slot.native_alpha.clear();
}
void wait_spare_slots() {
  for (auto &slot : spare_slots_)
    wait_spare_slot(slot);
}
// Waits for the submission made from the set with this serial, and for earlier ones.
void wait_scene_serial(std::uint64_t serial) {
  for (auto &slot : spare_slots_)
    if (slot.serial <= serial)
      wait_spare_slot(slot);
}
// Every destroy of something a scene may use calls this first. Destroying is
// noexcept: a lost device is reported by the next submission instead.
void wait_spare_slots_before_destroy() noexcept {
  full_waits_ += std::any_of(spare_slots_.begin(), spare_slots_.end(),
                             [](const SceneSlot &slot) { return slot.pending; });
  try {
    wait_spare_slots();
  } catch (const std::exception &error) {
    MW3_LOG(E, "Waiting for earlier scenes before a release failed: %s\n", error.what());
    f.vkDeviceWaitIdle(device);
  }
}

bool can_overlap_scenes() const {
  // These paths share images or readings that expect the previous scene finished.
  return overlap_requested_ && device && !target_frontend && !profile_queries && !cc::geometry::alpha::profile::enabled() && !cc_mw3_re::frame_trace::is_enabled() &&
         !preload_batch_inflight_;
}
bool can_overlap_scene(const Scene &scene, bool upload_in, bool readback_out) const {
  if (!can_overlap_scenes() || upload_in || readback_out || scene.frontend_canvas ||
      scene.guest_surface_write || scene.pom_diagnostic_mode ||
      needs_target_update(scene.width, scene.height, scene.frontend_canvas))
    return false;
  // The cockpit glass's drops do not prevent it: only the GPU writes them, scene after
  // scene, and prepare_canopy waits before it replaces what holds them.
  return true;
}

// For a submission of its own between scenes: makes the active set free to record.
void take_scene_slot() {
  if (!can_overlap_scenes())
    settle();
  else if (scene_pending)
    advance_scene_slot();
}

// One large upload, such as a mission's first frame, must not leave every set holding a
// buffer that size. Call only when the GPU has finished with these buffers.
void trim_upload_buffer(Buffer &buffer) noexcept {
  const VkDeviceSize most_kept = std::max(kPreloadBatchCap, reserved_hud_upload_);
  if (buffer.size > most_kept)
    release_finished_buffer(buffer);
}
// False when memory is short. The caller can go on: a scene that needs the room asks again.
bool keep_hud_upload(Buffer &upload) noexcept {
  if (upload.size >= reserved_hud_upload_)
    return true;
  try {
    ensure(upload, reserved_hud_upload_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
    return true;
  } catch (const std::exception &error) {
    MW3_LOG(W, "No upload memory to reserve for the HUD: %s\n", error.what());
    reserved_hud_upload_ = 0;  // Trying again for every scene would stall each one.
    return false;
  }
}
void trim_spare_uploads() noexcept {
  for (std::size_t at = 0; at < spare_slots_in_use(); ++at) {
    auto &slot = spare_slots_[at];
    trim_upload_buffer(slot.texture_upload);
    keep_hud_upload(slot.texture_upload);
    trim_upload_buffer(slot.height);
  }
}
// The GPU is idle.
bool reserve_hud_upload_in_spare_slots(VkDeviceSize bytes) noexcept {
  if (!overlap_requested_)
    return true;
  reserved_hud_upload_ = bytes;
  const auto end = spare_slots_.begin() + std::ptrdiff_t(spare_slots_in_use());
  return std::all_of(spare_slots_.begin(), end, [this](SceneSlot &slot) {
    return keep_hud_upload(slot.texture_upload);
  });
}

// Moves on to the set that was submitted longest ago.
void advance_scene_slot() {
  oldest_spare_ %= spare_slots_in_use(); // The temporal inputs may have been switched off.
  auto &oldest = spare_slots_[oldest_spare_];
  wait_spare_slot(oldest);
  const bool previous_scene_still_drawing =
      scene_pending && f.vkGetFenceStatus(device, fence) == VK_NOT_READY;
  overlapped_scenes_ += previous_scene_still_drawing;
  swap_scene_slot(oldest);
  scene_serial_ = ++last_scene_serial_;
  oldest_spare_ = (oldest_spare_ + 1) % spare_slots_in_use();
  trim_upload_buffer(texUpload);
  keep_hud_upload(texUpload);
  trim_upload_buffer(height_upload);
  // The fence is made last, so having one means the set is complete.
  if (fence)
    return;
  if (commandPool) {
    f.vkDestroyCommandPool(device, commandPool, nullptr);
    commandPool = {};
  }
  VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pool_info.queueFamilyIndex = family;
  check(f.vkCreateCommandPool(device, &pool_info, nullptr, &commandPool), "scene slot pool");
  VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  allocation.commandPool = commandPool;
  allocation.commandBufferCount = 1;
  check(f.vkAllocateCommandBuffers(device, &allocation, &cmd), "scene slot commands");
  const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  check(f.vkCreateFence(device, &fence_info, nullptr, &fence), "scene slot fence");
}

// The barriers inside a scene were written for a GPU that had finished the scene
// before it. This one makes the GPU, not the CPU, wait for that.
void record_wait_for_earlier_scenes() {
  if (!overlap_requested_)
    return;
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0,
                         nullptr);
}

// No submitted work uses this data any more.
void destroy_temporal_slot_data(TemporalSlotData &data) noexcept {
  for (Buffer *buffer : {&data.object_ubo, &data.prev_skin, &data.motion_ubo, &data.object_validity})
    destroy_buffer(*buffer);
  for (VkDescriptorPool pool : {data.object_pool, data.motion_pool})
    if (pool)
      f.vkDestroyDescriptorPool(device, pool, nullptr);
  if (data.replay_pool)
    f.vkDestroyCommandPool(device, data.replay_pool, nullptr);
  data = {};
}

// The device is idle.
void destroy_spare_slots() {
  // First for every set, so that releasing a buffer below has nothing to wait for.
  for (auto &slot : spare_slots_)
    slot.pending = false;
  VkDeviceSize spare_bytes = 0;
  for (auto &slot : spare_slots_) {
    for (Buffer *buffer : {&slot.vertices, &slot.screen_2d, &slot.normals, &slot.fog,
                           &slot.texture_upload, &slot.sun, &slot.skin, &slot.effects,
                           &slot.height, &slot.fixture_vertices, &slot.tiled_views,
                           &slot.flare_sources, &slot.flare_sprites}) {
      spare_bytes += buffer->size;
      destroy_buffer(*buffer);
    }
    destroy_temporal_slot_data(slot.temporal);
    for (VkDescriptorPool pool : {slot.descriptors, slot.tiled_pool, slot.flare_descriptors})
      if (pool)
        f.vkDestroyDescriptorPool(device, pool, nullptr);
    if (slot.submitted_fence)
      f.vkDestroyFence(device, slot.submitted_fence, nullptr);
    if (slot.command_pool)
      f.vkDestroyCommandPool(device, slot.command_pool, nullptr);
    slot = {};
  }
  if (overlap_requested_)
    MW3_LOG(I, "Scenes prepared while the GPU drew the one before: %llu (%llu MiB of spare buffers)\n",
            (unsigned long long)overlapped_scenes_, (unsigned long long)(spare_bytes >> 20));
}
