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
            view.camera_rect = {int(width/4), int(height/4), int(width/2), int(height/2)};
            draw.scissor = {{int(width/4), int(height/4)}, {width/2, height/2}};
        }
        const auto vertex = [](float x, float y, float rhw) {
            return ::platform::TLVertex{x, y, 8.f / 1150.f, rhw, 0xffff0000, 0, 0, 0};
        };
        const ::platform::TLVertex vertices[]{vertex(-1,-1,.4f), vertex(width,-1,.8f),
                vertex(width,height,.25f), vertex(-1,-1,.4f), vertex(width,height,.25f),
                vertex(-1,height,.5f)};
        const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
        scene.vertices.assign(bytes, bytes + sizeof(vertices));
        scene.draws.push_back(draw);
        scene.order.push_back({false, 0});
        return scene;
    };
    const auto counters = [](const vk::Renderer &renderer) {
        return std::array<std::uint64_t, 5>{renderer.reduced_world_scenes, renderer.world_promotions,
            renderer.world_phase_promotions, renderer.other_promotions, renderer.coverage_scenes};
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
        auto [backdrop, backdrop_draw] = make_world_visibility_fixture();
        renderer.render(backdrop, true, false);
        const auto before = counters(renderer);
        const auto fxaa_before = renderer.fxaa_passes;
        renderer.begin_gameplay_world();
        auto main_world = make_scene(Purpose::MainWorld, true);
        renderer.render(main_world, false, false);
        auto zoom = make_scene(Purpose::WorldZoom, false);
        renderer.render(zoom, false, false);
        renderer.end_gameplay_world();
        const auto after_end = counters(renderer);
        const auto fxaa_after_end = renderer.fxaa_passes;
        auto hud = make_scene(Purpose::Original, false);
        hud.hud = true;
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
        require_case(renderer.reduced_world_scenes == before[0] + 2 &&
                     renderer.world_promotions == before[1] + 1 &&
                     renderer.world_phase_promotions == before[2] + 1 &&
                     renderer.other_promotions == before[3] &&
                     renderer.coverage_scenes == before[4] &&
                     renderer.fxaa_passes == fxaa_before + 1,
                     "Gameplay world was not promoted exactly once");

        // A second frame of the same shape reuses the first frame's backdrop images: the zoom
        // window's at internal resolution and the panel's at output resolution.
        const auto after_frame = counters(renderer);
        const auto backdrop_releases = renderer.range_backdrop_releases;
        renderer.begin_gameplay_world();
        auto second_world = make_scene(Purpose::MainWorld, true);
        renderer.render(second_world, false, false);
        auto second_zoom = make_scene(Purpose::WorldZoom, false);
        renderer.render(second_zoom, false, false);
        renderer.end_gameplay_world();
        auto second_panel = make_scene(Purpose::WorldZoom, false);
        renderer.render(second_panel, false, false);
        renderer.reset_gameplay_world();
        require_case(renderer.reduced_world_scenes == after_frame[0] + 2 &&
                     renderer.world_phase_promotions == after_frame[2] + 1 &&
                     renderer.other_promotions == after_frame[3] &&
                     renderer.coverage_scenes == after_frame[4],
                     "A second gameplay world was not promoted exactly once");
        require_case(renderer.range_backdrop_releases == backdrop_releases,
                     "Range backdrop images were recreated between frames");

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
