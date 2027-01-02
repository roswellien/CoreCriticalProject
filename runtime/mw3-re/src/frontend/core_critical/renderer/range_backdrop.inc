// A range backdrop contains only this producer's original opaque sky/horizon
// submissions. Its alpha is zero wherever neither a sky surface nor a valid
// guest color clear supplied a background. A separate zoom pass can instead use
// the resident color that is already under its scissor.
struct RangeBackdrop {
    Image color;
    VkFramebuffer framebuffer{};
    ::platform::ProducerView view{};
    bool resident{};
};
// The backdrops of one target size. Below 100% world scale a mission frame captures at two
// sizes: the gameplay world at internal resolution, then views drawn with the HUD (the mech
// status panel) at output resolution. Each size keeps its own images; sharing one set would
// destroy and reallocate them at every switch, twice per frame.
struct RangeBackdropSet {
    std::array<RangeBackdrop, 2> backdrops{};
    // Replays sample only color and can reuse the same depth attachment.
    Image depth;
    unsigned width{}, height{};
};
// Index 0 is used while the output target is selected, index 1 while the reduced one is.
std::array<RangeBackdropSet, 2> range_backdrop_sets{};
// The set the current scene's backdrops were captured into. It stays selected until the next
// capture, so a scene samples what was captured for it even if its target changes afterwards.
unsigned range_backdrop_set{};
RangeBackdrop *recording_backdrop{};

std::array<RangeBackdrop, 2> &range_backdrops() {
    return range_backdrop_sets[range_backdrop_set].backdrops;
}
const std::array<RangeBackdrop, 2> &range_backdrops() const {
    return range_backdrop_sets[range_backdrop_set].backdrops;
}

void destroy_backdrop(RangeBackdrop &sky) {
    if (sky.framebuffer)
        wait_spare_slots_before_destroy();
    if (sky.framebuffer)
        f.vkDestroyFramebuffer(device, sky.framebuffer, nullptr);
    destroy_range_image(sky.color);
    sky = {};
}

void destroy_range_backdrop_set(RangeBackdropSet &set) {
    const bool had_images = set.depth.image || set.backdrops[0].color.image ||
                            set.backdrops[1].color.image;
    if (had_images)
        ++range_backdrop_releases;
    for (auto &sky : set.backdrops)
        destroy_backdrop(sky);
    destroy_range_image(set.depth);
    set.width = set.height = 0;
}

void destroy_range_backdrops() {
    for (auto &set : range_backdrop_sets)
        destroy_range_backdrop_set(set);
}

void destroy_range_image(Image &image) {
    if (image.image)
        wait_spare_slots_before_destroy();
    if (image.view)
        f.vkDestroyImageView(device, image.view, nullptr);
    if (image.image)
        f.vkDestroyImage(device, image.image, nullptr);
    if (image.memory)
        release_memory(device, image.memory, nullptr);
    image = {};
}

void ensure_range_backdrop(unsigned index, bool depth = true) {
    range_backdrop_set = reduced_world_active ? 1 : 0;
    auto &set = range_backdrop_sets[range_backdrop_set];
    if (set.width != rw || set.height != rh) {
        destroy_range_backdrop_set(set);
        set.width = rw;
        set.height = rh;
    }
    ensure_backdrop(set.backdrops.at(index), depth ? &set.depth : nullptr, 0);
}

void ensure_backdrop_at(RangeBackdrop &sky, Image *depth, unsigned w, unsigned h,
                        VkImageUsageFlags depth_usage,
                        TargetFaultKind fault_kind = TargetFaultKind::backdrop) {
    if (!sky.color.image)
        image(sky.color.image, sky.color.memory, sky.color.view, w, h, VK_FORMAT_R8G8B8A8_UNORM,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                  VK_IMAGE_USAGE_SAMPLED_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, fault_kind);
    if (!depth || sky.framebuffer)
        return;
    if (!depth->image)
        image(depth->image, depth->memory, depth->view,
              w, h, VK_FORMAT_D32_SFLOAT,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | depth_usage,
              VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, fault_kind);
    const VkImageView views[]{sky.color.view, depth->view};
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = renderPass;
    info.attachmentCount = 2;
    info.pAttachments = views;
    info.width = w;
    info.height = h;
    info.layers = 1;
    create_target_framebuffer(info, sky.framebuffer, "range backdrop framebuffer");
}

void ensure_backdrop(RangeBackdrop &sky, Image *depth, VkImageUsageFlags depth_usage) {
    ensure_backdrop_at(sky, depth, rw, rh, depth_usage, TargetFaultKind::backdrop);
}

unsigned range_backdrop(const Scene &scene, const Draw &draw) const {
    if (recording_backdrop || draw.key.blend || !uses_world_range(scene, draw))
        return 0;
    // Only the two world view purposes (MainWorld = 1, WorldZoom = 2) own a backdrop, stored at
    // index purpose - 1. Original (0) or any other value must not index the array.
    const unsigned id = unsigned(draw.producer_view.purpose);
    const auto &backdrops = range_backdrops();
    if (id < 1 || id > backdrops.size())
        return 0;
    return backdrops[id - 1].view.present &&
                   ::platform::same_producer_view_bits(backdrops[id - 1].view, draw.producer_view)
               ? id
               : 0;
}

// Zoom can be a separate no-clear packet composited over the resident main
// picture. Only copy the authenticated scissor; preserve the incoming image
// layout and leave both guest color and depth untouched.
bool copy_zoom_backdrop(const Scene &scene, bool upload) {
    using Purpose = ::platform::ProducerPurpose;
    if (upload || scene.draws.empty() ||
        std::any_of(scene.clears.begin(), scene.clears.end(),
                    [](const auto &clear) { return (clear.flags & 1) != 0; }))
        return false;
    const auto &first = scene.draws.front();
    const auto &view = first.producer_view;
    if (!view.present || view.purpose != Purpose::WorldZoom || !view.camera_rect_available ||
        !view.canvas_available || view.camera_rect.width <= 0 || view.camera_rect.height <= 0 ||
        view.canvas.width <= 0 || view.canvas.height <= 0)
        return false;
    const auto &r = first.scissor;
    if (r.offset.x < 0 || r.offset.y < 0 || !r.extent.width || !r.extent.height ||
        unsigned(r.offset.x) + std::uint64_t(r.extent.width) > scene.width ||
        unsigned(r.offset.y) + std::uint64_t(r.extent.height) > scene.height)
        return false;
    bool opaque = false;
    for (const auto &draw : scene.draws) {
        opaque |= !draw.key.blend;
        if (!uses_world_range(scene, draw) ||
            !::platform::same_producer_view_bits(view, draw.producer_view) ||
            draw.scissor.offset.x != r.offset.x || draw.scissor.offset.y != r.offset.y ||
            draw.scissor.extent.width != r.extent.width ||
            draw.scissor.extent.height != r.extent.height)
            return false;
    }
    if (!opaque)
        return false;
    // The zoom window belongs to the same internal-resolution world image.
    // Promoting here would end the reduced phase before its scene is drawn.
    const bool copy_reduced_world =
        reduced_world_phase_ == ReducedWorldPhase::world && reduced_world_active;
    if (!copy_reduced_world)
        select_world_target(false, false);
    // A fresh output pair has no resident picture for the zoom fade to sample.
    if (!reduced_world_active && output_images_undefined)
        return false;
    // render() took a free set of commands for an overlapping scene. This copy uses it,
    // and render_scene then moves on to the next set. Promoting above may have used it.
    if (!overlap_scene_)
        settle();
    else if (scene_pending)
        advance_scene_slot();
    const auto rect = scaled(r);
    // Any scaled scissor can collapse; Vulkan image copies require nonzero extents.
    if (!rect.extent.width || !rect.extent.height)
        return false;
    ensure_range_backdrop(1, false);
    auto &sky = range_backdrops()[1];
    check(f.vkResetCommandPool(device, commandPool, 0), "reset zoom backdrop pool");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxZoomBackdropCopy);
    check(f.vkBeginCommandBuffer(cmd, &begin), "begin zoom backdrop copy");
    aux_trace.on_cmd_began(cmd);
    record_wait_for_earlier_scenes();
    if (in_attachment_layout)
        barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    // An earlier scene may still be reading this image, so its new contents start only
    // after the wait recorded above.
    barrier(sky.color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffset = region.dstOffset = {rect.offset.x, rect.offset.y, 0};
    region.extent = {rect.extent.width, rect.extent.height, 1};
    f.vkCmdCopyImage(cmd, colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sky.color.image,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier(sky.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    if (in_attachment_layout)
        barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(aux_end_r);
    check(aux_end_r, "end zoom backdrop copy");
    check(f.vkResetFences(device, 1, &fence), "reset zoom backdrop fence");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
          "submit zoom backdrop copy");
    scene_pending = true;
    sky.view = view;
    sky.resident = true;
    return true;
}

template <typename IncludeDraw>
void replay_backdrop(Scene &original, RangeBackdrop &destination,
                     const std::array<float, 4> &clear_color, IncludeDraw include_draw) {
    Scene capture{};
    capture.width = original.width;
    capture.height = original.height;
    capture.has_depth = true;
    capture.detail_settings = original.detail_settings;
    capture.detail_time = original.detail_time;
    Clear clear{};
    clear.flags = 3;
    std::copy(clear_color.begin(), clear_color.end(), clear.color);
    clear.rects.push_back({{0, 0}, {capture.width, capture.height}});
    capture.clears.push_back(std::move(clear));
    capture.order.push_back({true, 0});
    for (const auto &o : original.order) {
        if (o.clear || !include_draw(original.draws[o.index]))
            continue;
        auto draw = original.draws[o.index];
        const auto offset = size_t(draw.first) * 32, size = size_t(draw.count) * 32;
        if (offset > original.vertices.size() || size > original.vertices.size() - offset)
            throw std::runtime_error("Backdrop TL vertex range is invalid");
        draw.first = unsigned(capture.vertices.size() / 32);
        draw.emission_index = mw34::submission::DrawEmissions::none;
        capture.vertices.insert(capture.vertices.end(), original.vertices.begin() + offset,
                                original.vertices.begin() + offset + size);
        capture.order.push_back({false, unsigned(capture.draws.size())});
        capture.draws.push_back(std::move(draw));
    }
    struct Scope {
        Renderer &r;
        Scene &original, &capture;
        bool attachment, dirty;
        Scope(Renderer &r, Scene &original, Scene &capture, RangeBackdrop &destination)
            : r(r), original(original), capture(capture), attachment(r.in_attachment_layout),
              dirty(r.quality_world_dirty) {
            original.textures.swap(capture.textures);
            r.recording_backdrop = &destination;
        }
        ~Scope() {
            r.recording_backdrop = nullptr;
            r.in_attachment_layout = attachment;
            r.quality_world_dirty = dirty;
            original.textures.swap(capture.textures);
        }
    } scope(*this, original, capture, destination);
    render_scene(capture, false, false);
}

void capture_range_backdrops(Scene &original, bool upload, bool readback) {
    for (auto &set : range_backdrop_sets)
        for (auto &sky : set.backdrops)
            sky.view = {};
    if (!rgba || original.hud || original.frontend_canvas || original.guest_surface_write ||
        original.pom_diagnostic_mode)
        return;
    // Capture the main sky at the size render_scene will use, so the world
    // and the zoom window that copies from it share one set of backdrops.
    if (worldColor.image &&
        reduced_world_phase_ == ReducedWorldPhase::world && !readback &&
        (leading_full_clear(original) & 1)) {
        quality_world_dirty = false;
        select_world_target(true, upload);
        if (!overlap_scene_)
            settle();
        else if (scene_pending)
            advance_scene_slot();
    }
    if (copy_zoom_backdrop(original, upload))
        return;
    // Range color needs an unambiguous background for the packet.
    bool emitted = false;
    bool range_eligible = true;
    std::array<float, 4> clear_color{};
    std::array<const ::platform::ProducerView *, 2> views{};
    std::array<bool, 2> ambiguous{};
    for (const auto &o : original.order) {
        if (o.clear) {
            const auto &clear = original.clears[o.index];
            if (!(clear.flags & 1))
                continue;
            if (emitted || clear.rects.size() != 1 || clear.rects.front().offset.x != 0 ||
                clear.rects.front().offset.y != 0 ||
                clear.rects.front().extent.width != original.width ||
                clear.rects.front().extent.height != original.height) {
                range_eligible = false;
                continue;
            }
            std::copy_n(clear.color, 4, clear_color.begin());
            clear_color[3] = 1.f;
            continue;
        }
        const auto &d = original.draws[o.index];
        emitted = true;
        if (!d.native_sky && d.sky != 1 && d.sky != 2)
            continue;
        const auto &v = d.producer_view;
        const unsigned id = unsigned(v.purpose);
        if (!v.present || !id || id > views.size()) {
            range_eligible = false;
            continue;
        }
        if (d.model || d.key.blend ||
            (views[id - 1] && !::platform::same_producer_view_bits(*views[id - 1], v)))
            ambiguous[id - 1] = true;
        views[id - 1] = &v;
    }
    for (unsigned id = 0; id < views.size(); ++id) {
        const bool for_range = range_eligible && views[id] && !ambiguous[id] &&
            std::any_of(original.draws.begin(), original.draws.end(), [&](const auto &draw) {
              return uses_world_range(original, draw) && !draw.key.blend &&
                     ::platform::same_producer_view_bits(*views[id], draw.producer_view);
            });
        if (!for_range)
            continue;
        ensure_range_backdrop(id);
        auto &destination = range_backdrops()[id];
        destination.resident = false;
        replay_backdrop(original, destination, clear_color, [&](const Draw &source) {
            return (source.native_sky || source.sky == 1 || source.sky == 2) &&
                   ::platform::same_producer_view_bits(*views[id], source.producer_view);
        });
        destination.view = *views[id];
    }
}
