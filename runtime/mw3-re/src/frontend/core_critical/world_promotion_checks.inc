// Checks for the reduced world target following the gameplay-world boundary (issue #925).
// They live apart from geometry_checks.inc, which shares the fixture below, to keep that
// file under 1,000 lines.

std::pair<mw34::vkscene::Scene, mw34::vkscene::Draw> make_world_visibility_fixture() {
    namespace vk = mw34::vkscene;
    constexpr unsigned width = 640, height = 480;
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    scene.color.assign(width * height, 0x001f);
    scene.depth.resize(width * height);
    vk::Draw draw{};
    draw.count = 6;
    draw.texture = -1;
    draw.key = {0, 5, 6, 1, 7, 1, 1, 0};
    draw.push.target[0] = width;
    draw.push.target[1] = height;
    draw.push.target[2] = .5f;
    draw.push.mode[0] = 2;
    draw.push.mode[1] = draw.push.mode[2] = 2;
    draw.scissor = {{0,0}, {width,height}};
    auto& view = draw.producer_view;
    view.present = true;
    view.purpose = ::platform::ProducerPurpose::MainWorld;
    view.canvas_available = true;
    view.canvas = {0, 0, width, height};
    return {std::move(scene), std::move(draw)};
}

void check_gameplay_world_promotion() {
    namespace vk = mw34::vkscene;
    using Purpose = ::platform::ProducerPurpose;
    constexpr unsigned width = 640, height = 480;
    const VkRect2D zoom_rect{{int(width/4), int(height/4)}, {width/2, height/2}};
    const VkRect2D hud_rect{{32, 32}, {64, 64}};
    const auto append_draw = [&](vk::Scene &scene, vk::Draw draw, std::uint32_t color, float depth) {
        const auto vertex = [=](float x, float y, float rhw) {
            return ::platform::TLVertex{x, y, depth, rhw, color, 0, 0, 0};
        };
        const ::platform::TLVertex vertices[]{vertex(-1,-1,.4f), vertex(width,-1,.8f),
                vertex(width,height,.25f), vertex(-1,-1,.4f), vertex(width,height,.25f),
                vertex(-1,height,.5f)};
        draw.first = unsigned(scene.vertices.size() / sizeof(::platform::TLVertex));
        const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
        scene.vertices.insert(scene.vertices.end(), bytes, bytes + sizeof(vertices));
        scene.order.push_back({false, unsigned(scene.draws.size())});
        scene.draws.push_back(std::move(draw));
    };
    const auto make_scene = [&](Purpose purpose, bool full_clear) {
        auto [scene, draw] = make_world_visibility_fixture();
        if (full_clear) {
            scene.clears.push_back({3, {0, 0, 0, 1}, 0, {{{0, 0}, {width, height}}}});
            scene.order.push_back({true, 0});
        }
        auto& view = draw.producer_view;
        view.purpose = purpose;
        view.projection.near_z = 8;
        view.projection.fx_near = view.projection.fy_near = 100000.f;
        view.projection.cx = width * .5f;
        view.projection.cy = height * .5f;
        if (purpose == Purpose::WorldZoom) {
            view.camera_rect_available = true;
            view.camera_rect = {zoom_rect.offset.x, zoom_rect.offset.y,
                                int(zoom_rect.extent.width), int(zoom_rect.extent.height)};
            draw.scissor = zoom_rect;
        }
        constexpr float depth = 8.f / 1150.f;
        if (purpose == Purpose::MainWorld && full_clear) {
            auto sky = draw;
            sky.native_sky = true;
            append_draw(scene, sky, 0xff00ffff, depth * .25f);
        }
        append_draw(scene, draw, purpose == Purpose::WorldZoom ? 0xff00ff00 : 0xffff0000, depth);
        return scene;
    };
    const auto make_hud = [&] {
        auto [scene, draw] = make_world_visibility_fixture();
        scene.hud = true;
        draw.producer_view.purpose = Purpose::Original;
        draw.key.blend = 1;
        draw.key.zenable = draw.key.zwrite = 0;
        draw.scissor = hud_rect;
        // Opaque alpha in a blended pipeline makes missing HUD coverage unambiguous.
        append_draw(scene, draw, 0xff0000ff, 8.f / 1150.f);
        return scene;
    };
    const auto render_world = [&](vk::Renderer &renderer) {
        auto main_world = make_scene(Purpose::MainWorld, true);
        renderer.render(main_world, false, false);
        auto zoom = make_scene(Purpose::WorldZoom, false);
        renderer.render(zoom, false, false);
        auto hud = make_hud();
        renderer.render(hud, false, false);
    };
    struct WorldCounters {
        std::uint64_t reduced_world_scenes, world_promotions, world_phase_promotions;
        std::uint64_t other_promotions, coverage_scenes;
        bool operator==(const WorldCounters&) const = default;
    };
    const auto counters = [](const vk::Renderer &renderer) {
        return WorldCounters{renderer.reduced_world_scenes, renderer.world_promotions,
            renderer.world_phase_promotions, renderer.other_promotions, renderer.coverage_scenes};
    };
    const auto inside_rect = [](const VkRect2D &rect, unsigned x, unsigned y, int inset) {
        return int(x) >= rect.offset.x + inset && int(y) >= rect.offset.y + inset &&
               int(x) < rect.offset.x + int(rect.extent.width) - inset &&
               int(y) < rect.offset.y + int(rect.extent.height) - inset;
    };
    for (bool lens_flare : {false, true}) {
        const std::string suffix = lens_flare ? " (lens flare on)" : " (lens flare off)";
        const auto require_case = [&](bool passed, const char *message) {
            require(passed, (std::string(message) + suffix).c_str());
        };
        cc_mw3_re::RendererBridgeConfig config;
        config.draw_distance = 1600;
        config.remaster_width = width;
        config.remaster_height = height;
        config.world_scale_percent = 75;
        // The bridge flag also requests sampled depth, as in the flare fixture.
        config.lens_flare = lens_flare;
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                              false, {}, false, config);
        auto backdrop = make_world_visibility_fixture().first;
        renderer.render(backdrop, true, false);
        const auto before = counters(renderer);
        const auto fxaa_before = renderer.fxaa_passes;
        renderer.begin_gameplay_world();
        render_world(renderer);
        require_case(renderer.reduced_world_active_for_test() &&
                     renderer.world_promotions == before.world_promotions &&
                     renderer.fxaa_passes == fxaa_before,
                     "HUD inside the gameplay world promoted or filtered the reduced target");
        renderer.end_gameplay_world();
        const auto after_end = counters(renderer);
        const auto fxaa_after_end = renderer.fxaa_passes;
        renderer.fetch_resident(backdrop);
        require_case(counters(renderer) == after_end && renderer.fxaa_passes == fxaa_after_end,
                     "Gameplay world was not promoted exactly once");

        std::vector<std::uint16_t> reference_color;
        {
            auto reference_config = config;
            reference_config.world_scale_percent = 100;
            vk::Renderer reference(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                                   false, {}, false, reference_config);
            auto reference_image = make_world_visibility_fixture().first;
            reference.render(reference_image, true, false);
            reference.begin_gameplay_world();
            render_world(reference);
            reference.end_gameplay_world();
            reference.fetch_resident(reference_image);
            reference.reset_gameplay_world();
            reference_color = std::move(reference_image.color);
        }
        bool world_covered = true, zoom_covered = true, hud_covered = true;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const auto index = size_t(y) * width + x;
                const auto color = backdrop.color[index];
                const bool matches_reference = color == reference_color[index];
                // Only the two-pixel edge bands may differ after upscaling and FXAA.
                if (inside_rect(zoom_rect, x, y, 2))
                    zoom_covered &= color == 0x07e0 && matches_reference;
                else if (inside_rect(hud_rect, x, y, 2))
                    hud_covered &= color == 0x001f && matches_reference;
                else if (!inside_rect(zoom_rect, x, y, -2) &&
                         !inside_rect(hud_rect, x, y, -2))
                    world_covered &= color == 0xf800 && matches_reference;
            }
        }
        require_case(world_covered, "Promoted world is missing from the output image");
        require_case(zoom_covered, "Zoom window was not promoted in place");
        require_case(hud_covered, "HUD draw inside the gameplay world is missing");

        auto hud = make_hud();
        renderer.render(hud, false, false);
        renderer.end_gameplay_world();
        require_case(counters(renderer) == after_end && renderer.fxaa_passes == fxaa_after_end,
                     "Gameplay world was not promoted exactly once");
        // The mech status panel is a zoom view the game draws with the HUD, after the world.
        auto panel = make_scene(Purpose::WorldZoom, false);
        renderer.render(panel, false, false);
        require_case(counters(renderer) == after_end,
                     "A view after the gameplay world used the reduced target");
        renderer.reset_gameplay_world();
        // The sky backdrop replay is another reduced submission beside world, zoom and HUD.
        require_case(renderer.reduced_world_scenes == before.reduced_world_scenes + 4 &&
                     renderer.world_promotions == before.world_promotions + 1 &&
                     renderer.world_phase_promotions == before.world_phase_promotions + 1 &&
                     renderer.other_promotions == before.other_promotions &&
                     renderer.coverage_scenes == before.coverage_scenes,
                     "Gameplay world was not promoted exactly once");
        require_case(renderer.fxaa_passes == fxaa_before + 1,
                     "Reduced world was not filtered exactly once");

        // A second frame reuses the backdrop sets at internal and output resolution.
        const auto after_frame = counters(renderer);
        const auto backdrop_releases = renderer.range_backdrop_releases;
        renderer.begin_gameplay_world();
        render_world(renderer);
        renderer.end_gameplay_world();
        auto second_panel = make_scene(Purpose::WorldZoom, false);
        renderer.render(second_panel, false, false);
        renderer.reset_gameplay_world();
        require_case(renderer.reduced_world_scenes == after_frame.reduced_world_scenes + 4 &&
                     renderer.world_phase_promotions == after_frame.world_phase_promotions + 1 &&
                     renderer.other_promotions == after_frame.other_promotions &&
                     renderer.coverage_scenes == after_frame.coverage_scenes,
                     "A second gameplay world was not promoted exactly once");
        require_case(renderer.range_backdrop_releases == backdrop_releases,
                     "Range backdrop images were recreated between frames");

        const auto before_discard = counters(renderer);
        const auto fxaa_before_discard = renderer.fxaa_passes;
        renderer.begin_gameplay_world();
        auto discarded_world = make_scene(Purpose::MainWorld, true);
        renderer.render(discarded_world, false, false);
        require_case(renderer.reduced_world_active_for_test(),
                     "A discarded gameplay frame left the reduced target selected");
        renderer.reset_gameplay_world();
        require_case(!renderer.reduced_world_active_for_test() &&
                     renderer.world_promotions == before_discard.world_promotions &&
                     renderer.world_phase_promotions == before_discard.world_phase_promotions &&
                     renderer.other_promotions == before_discard.other_promotions &&
                     renderer.fxaa_passes == fxaa_before_discard,
                     "A discarded gameplay frame left the reduced target selected");
        renderer.begin_gameplay_world();
        render_world(renderer);
        renderer.end_gameplay_world();
        require_case(!renderer.reduced_world_active_for_test() &&
                     renderer.world_promotions == before_discard.world_promotions + 1 &&
                     renderer.world_phase_promotions == before_discard.world_phase_promotions + 1 &&
                     renderer.other_promotions == before_discard.other_promotions,
                     "Gameplay world was not promoted exactly once");
        require_case(renderer.fxaa_passes == fxaa_before_discard + 1,
                     "Reduced world was not filtered exactly once");
        renderer.reset_gameplay_world();

        if (!lens_flare) {
            const auto before_early = counters(renderer);
            const auto fxaa_before_early = renderer.fxaa_passes;
            renderer.begin_gameplay_world();
            auto early_world = make_scene(Purpose::MainWorld, true);
            renderer.render(early_world, false, false);
            // A guest write forces output selection while the world still defers FXAA.
            auto surface_write = make_world_visibility_fixture().first;
            surface_write.guest_surface_write = true;
            renderer.render(surface_write, false, false);
            require_case(!renderer.reduced_world_active_for_test() &&
                         renderer.world_promotions == before_early.world_promotions + 1 &&
                         renderer.other_promotions == before_early.other_promotions + 1 &&
                         renderer.world_phase_promotions == before_early.world_phase_promotions &&
                         renderer.fxaa_passes == fxaa_before_early,
                         "FXAA stayed pending after the gameplay world");
            const auto after_early = counters(renderer);
            renderer.end_gameplay_world();
            require_case(counters(renderer) == after_early &&
                         renderer.fxaa_passes == fxaa_before_early + 1,
                         "FXAA stayed pending after the gameplay world");
            // With no draw, this non-HUD packet can flush pending FXAA but cannot dirty color.
            renderer.render(surface_write, false, false);
            require_case(renderer.fxaa_passes == fxaa_before_early + 1,
                         "FXAA stayed pending after the gameplay world");
            renderer.reset_gameplay_world();
        }

        vk::Renderer outside(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                             false, {}, false, config);
        outside.render(backdrop, true, false);
        const auto before_outside = counters(outside);
        auto unbounded_world = make_scene(Purpose::MainWorld, true);
        outside.render(unbounded_world, false, false);
        require_case(counters(outside) == before_outside,
                     "World drawn outside the gameplay boundary used the reduced target");
    }
}
