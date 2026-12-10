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
            // The zoom has its own depth, but retains the main view's color backdrop.
            scene.clears.push_back({2, {}, 0, {zoom_rect}});
            scene.order.push_back({true, unsigned(scene.clears.size() - 1)});
        }
        constexpr float depth = 8.f / 1150.f;
        if (purpose == Purpose::MainWorld && full_clear) {
            auto sky = draw;
            sky.native_sky = true;
            append_draw(scene, sky, 0xff00ffff, depth * .25f);
        }
        if (purpose == Purpose::WorldZoom) {
            // At 1400 m the range fade retains about 68% green and 32% backdrop.
            // Green still dominates at the edge, so an output-pixel shift is observable.
            append_draw(scene, draw, 0xff00ff00, 8.f / 1400.f);
        } else {
            append_draw(scene, draw, 0xffff0000, depth);
            // A copy from outside the zoom rectangle gets red instead of yellow.
            // The yellow's green channel also distinguishes a missing backdrop from a copy.
            auto zoom_backdrop = draw;
            zoom_backdrop.scissor = zoom_rect;
            append_draw(scene, zoom_backdrop, 0xffffff00, depth);
        }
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
    const auto color_channels = [](std::uint16_t color) {
        return std::array<int, 3>{int(color >> 11) * 255 / 31,
                                 int((color >> 5) & 63) * 255 / 63,
                                 int(color & 31) * 255 / 31};
    };
    const auto dominant_channel = [&](std::uint16_t color) {
        const auto channels = color_channels(color);
        return unsigned(std::max_element(channels.begin(), channels.end()) - channels.begin());
    };
    const auto edges_in_place = [&](const std::vector<std::uint16_t> &image,
                                    const VkRect2D &rect, unsigned inside_channel) {
        const unsigned left = unsigned(rect.offset.x), top = unsigned(rect.offset.y);
        const unsigned right = left + rect.extent.width, bottom = top + rect.extent.height;
        const unsigned middle_x = (left + right) / 2, middle_y = (top + bottom) / 2;
        const auto crosses_edge = [&](unsigned outside_x, unsigned outside_y,
                                      unsigned inside_x, unsigned inside_y) {
            // Midpoints avoid corner filtering. Blended edge pixels must still change
            // dominance at the exact edge: red outside, green (zoom) or blue (HUD) inside.
            return dominant_channel(image[size_t(outside_y) * width + outside_x]) == 0 &&
                   dominant_channel(image[size_t(inside_y) * width + inside_x]) == inside_channel;
        };
        return crosses_edge(left - 1, middle_y, left, middle_y) &&
               crosses_edge(right, middle_y, right - 1, middle_y) &&
               crosses_edge(middle_x, top - 1, middle_x, top) &&
               crosses_edge(middle_x, bottom, middle_x, bottom - 1);
    };
    for (unsigned percent : {50U, 75U, 100U}) {
        cc_mw3_re::RendererBridgeConfig config;
        config.world_scale_percent = percent;
        config.draw_distance = 1600;
        config.remaster_width = width;
        config.remaster_height = height;
        config.lens_flare = true;
        vk::MenuRipplePass ripple{};
        ripple.center_u = ripple.center_v = .5f;
        ripple.scale_u = ripple.scale_v = 1.f;
        ripple.outer = .4f;
        ripple.amplitude = .02f;
        ripple.wavelength = .1f;
        mw34::flare::Frame flare;
        flare.sources.push_back({{.5f, .5f}, {1.f, .8f, .5f}, 0.f, 1.f, 0U, true});
        const auto normal_frame = [&](vk::Renderer &renderer) {
            renderer.begin_gameplay_world();
            render_world(renderer);
            renderer.draw_lens_flares(flare);
            renderer.end_gameplay_world();
            renderer.apply_menu_ripple(ripple);
            std::vector<std::uint8_t> pixels;
            unsigned output_width = 0, output_height = 0;
            renderer.capture_fullres_bgra(pixels, output_width, output_height);
            require(output_width == width && output_height == height,
                    "Fresh-target recovery changed the output size");
            return pixels;
        };
        vk::Renderer reference(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                               false, {}, false, config);
        const auto reference_pixels = normal_frame(reference);
        {
            vk::Renderer fresh(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                               false, {}, false, config);
            auto zoom = make_scene(Purpose::WorldZoom, false);
            // Truly no-clear: always pass depth without depending on its fresh contents.
            zoom.clears.clear();
            zoom.order.erase(std::remove_if(zoom.order.begin(), zoom.order.end(),
                                           [](const auto &command) { return command.clear; }),
                             zoom.order.end());
            for (auto &draw : zoom.draws)
                draw.key.zfunc = 8;
            fresh.render(zoom, false, false);
            require(!fresh.zoom_backdrop_resident_for_test(),
                    "First no-clear zoom copied an undefined resident backdrop");
            require(normal_frame(fresh) == reference_pixels,
                    "Normal frame after a first no-clear zoom differs from its reference");
        }
        enum class FreshEffect { ripple, flare, zoom_depth };
        for (auto effect : {FreshEffect::ripple, FreshEffect::flare, FreshEffect::zoom_depth}) {
            for (bool previous_attachment : {false, true}) {
                vk::Renderer fresh(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                                   false, {}, false, config);
                if (previous_attachment) {
                    auto previous = make_hud();
                    previous.frontend_canvas = true;
                    fresh.render(previous, true, false);
                }
                // The existing invalid-POM rejection happens just after target().
                // It leaves undrawn images with either incoming attachment flag,
                // reproducing an aborted render without a special allocation hook.
                auto aborted = make_world_visibility_fixture().first;
                aborted.pom_diagnostic_mode = 2;
                bool rejected = false;
                try {
                    fresh.render(aborted, false, false);
                } catch (const std::runtime_error &error) {
                    rejected = std::string_view(error.what()).starts_with(
                        "POM raw capture requires");
                }
                require(rejected, "Fresh-target fixture did not stop before submission");
                switch (effect) {
                case FreshEffect::ripple:
                    fresh.apply_menu_ripple(ripple);
                    require(fresh.menu_ripple_passes == 0,
                            "Menu ripple processed an undrawn output image");
                    break;
                case FreshEffect::flare:
                    fresh.draw_lens_flares(flare);
                    break;
                case FreshEffect::zoom_depth:
                    fresh.begin_gameplay_world();
                    fresh.capture_zoom_flare_depth(true, {.25f, .25f, .75f, .75f});
                    fresh.capture_zoom_flare_depth(false, {.25f, .25f, .75f, .75f});
                    fresh.reset_gameplay_world();
                    break;
                }
                require(normal_frame(fresh) == reference_pixels,
                        "Normal frame after a fresh-target effect differs from its reference");
            }
        }
    }
    // The first resident scene has no upload or full clear. Only inspect pixels
    // actually written; untouched fresh storage has no defined color or depth.
    for (unsigned percent : {50U, 75U, 100U}) {
        for (bool frontend : {false, true}) {
            cc_mw3_re::RendererBridgeConfig config;
            config.world_scale_percent = percent;
            vk::Renderer fresh(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,false},
                               false, {}, false, config);
            auto hud = make_hud();
            hud.has_depth = false;
            hud.frontend_canvas = frontend;
            fresh.render(hud, false, false);
            // A second non-upload scene must retain the HUD written by the first.
            auto partial = make_world_visibility_fixture().first;
            partial.has_depth = false;
            partial.frontend_canvas = frontend;
            partial.guest_surface_write = true;
            partial.clears.push_back({1, {1, 0, 0, 1}, 0, {{{128, 128}, {32, 32}}}});
            partial.order.push_back({true, 0});
            fresh.render(partial, false, false);
            fresh.fetch_resident(partial);
            require(partial.color[size_t(64) * width + 64] == 0x001f,
                    "First HUD scene was discarded by a later partial write");
            require(partial.color[size_t(144) * width + 144] == 0xf800,
                    "Partial write after the first HUD scene is missing");
        }
    }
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
                     renderer.world_promotions == before.world_promotions,
                     "HUD inside the gameplay world promoted the reduced target");
        require_case(renderer.fxaa_passes == fxaa_before,
                     "Reduced world was not filtered exactly once");
        renderer.end_gameplay_world();
        const auto after_end = counters(renderer);
        const auto fxaa_after_end = renderer.fxaa_passes;
        renderer.fetch_resident(backdrop);
        require_case(counters(renderer) == after_end,
                     "Gameplay world was not promoted exactly once");
        require_case(renderer.fxaa_passes == fxaa_after_end,
                     "Reduced world was not filtered exactly once");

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
        const auto reference_color = reference_image.color;
        const auto require_image_match = [&](const std::vector<std::uint16_t> &image,
                                             const std::vector<std::uint16_t> &expected_color,
                                             const char *message) {
            bool matches_reference = image.size() == expected_color.size();
            require_case(matches_reference, "Promoted image size differs from the reference");
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const auto index = size_t(y) * width + x;
                    const auto color = image[index];
                    const auto edge_band = [&](const VkRect2D &rect) {
                        return inside_rect(rect, x, y, -1) && !inside_rect(rect, x, y, 1);
                    };
                    if (edge_band(zoom_rect) || edge_band(hud_rect)) {
                        // Measured at 640x480, 75% scale on RX 9070, flare off/on:
                        // all interiors and pixels beyond these one-pixel rings are exact.
                        // Linear upscale then output FXAA changes zoom RGB by at most
                        // (25,33,0)/255 and HUD RGB by (33,0,33)/255 after RGB565 readback.
                        // Only the four inside HUD corners with flare OFF need (139,0,140):
                        // 0x880e vs 0x001f. The 100% implicit phase filters before this HUD,
                        // while the reduced phase defers FXAA until after promotion.
                        // Flare ON filters after this HUD at both scales (corner 0x880e
                        // vs 0x7011). No fade/interior or other channel tolerance is needed.
                        std::array<int, 3> limits = edge_band(zoom_rect)
                            ? std::array<int, 3>{25, 33, 0} : std::array<int, 3>{33, 0, 33};
                        const int right = hud_rect.offset.x + int(hud_rect.extent.width) - 1;
                        const int bottom = hud_rect.offset.y + int(hud_rect.extent.height) - 1;
                        const bool hud_corner = (int(x) == hud_rect.offset.x || int(x) == right) &&
                                                (int(y) == hud_rect.offset.y || int(y) == bottom);
                        if (!lens_flare && hud_corner)
                            limits = {139, 0, 140};
                        const auto actual = color_channels(color);
                        const auto expected = color_channels(expected_color[index]);
                        for (unsigned channel = 0; channel < actual.size(); ++channel)
                            matches_reference &= std::abs(actual[channel] - expected[channel]) <=
                                                 limits[channel];
                    } else {
                        matches_reference &= color == expected_color[index];
                    }
                }
            }
            require_case(matches_reference, message);
        };
        const auto require_reference = [&](const std::vector<std::uint16_t> &image) {
            require_image_match(image, reference_color,
                                "Promoted image differs from the 100% reference");
            bool world_covered = true, zoom_covered = true, hud_covered = true;
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const auto color = image[size_t(y) * width + x];
                    if (inside_rect(zoom_rect, x, y, 2))
                        // Yellow backdrop plus fading green: full green, about 32% red.
                        zoom_covered &= (color >> 11) >= 9 && (color >> 11) <= 11 &&
                                        (color & 0x07ff) == 0x07e0;
                    else if (inside_rect(hud_rect, x, y, 2))
                        hud_covered &= color == 0x001f;
                    else if (!inside_rect(zoom_rect, x, y, -2) &&
                             !inside_rect(hud_rect, x, y, -2))
                        world_covered &= color == 0xf800;
                }
            }
            require_case(world_covered, "Promoted world is missing from the output image");
            require_case(zoom_covered, "Zoom window was not promoted in place");
            require_case(hud_covered, "HUD draw inside the gameplay world is missing");
            require_case(edges_in_place(image, zoom_rect, 1), "Zoom window edge moved");
            require_case(edges_in_place(image, hud_rect, 2), "HUD edge moved");
        };
        require_reference(backdrop.color);

        auto hud = make_hud();
        renderer.render(hud, false, false);
        renderer.end_gameplay_world();
        require_case(counters(renderer) == after_end,
                     "Gameplay world was not promoted exactly once");
        require_case(renderer.fxaa_passes == fxaa_after_end,
                     "Reduced world was not filtered exactly once");
        // The mech status panel is a zoom view the game draws with the HUD, after the world.
        auto panel = make_scene(Purpose::WorldZoom, false);
        renderer.render(panel, false, false);
        require_case(counters(renderer) == after_end,
                     "A view after the gameplay world used the reduced target");
        renderer.reset_gameplay_world();
        auto reference_hud = make_hud();
        reference.render(reference_hud, false, false);
        reference.end_gameplay_world();
        auto reference_panel = make_scene(Purpose::WorldZoom, false);
        reference.render(reference_panel, false, false);
        reference.reset_gameplay_world();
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

        reference.begin_gameplay_world();
        render_world(reference);
        reference.end_gameplay_world();
        auto second_reference_panel = make_scene(Purpose::WorldZoom, false);
        reference.render(second_reference_panel, false, false);
        reference.reset_gameplay_world();

        renderer.fetch_resident(backdrop);
        for (auto [upload_discarded, readback_discarded] :
             {std::pair{false, true}, std::pair{true, true},
              std::pair{false, false}, std::pair{true, false}}) {
            vk::Renderer discard_renderer(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                                          false, {}, false, config);
            vk::Renderer discard_reference(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                                           false, {}, false, reference_config);
            auto initial_output = make_world_visibility_fixture().first;
            auto initial_reference_output = initial_output;
            discard_renderer.render(initial_output, true, false);
            discard_reference.render(initial_reference_output, true, false);
            // Exercise entry with and without an upload after an output LOAD pass.
            // A discard must expose the partly drawn world at both scales.
            auto retained_output = make_world_visibility_fixture().first;
            retained_output.hud = true;
            discard_renderer.render(retained_output, false, false);
            auto reference_retained_output = make_world_visibility_fixture().first;
            reference_retained_output.hud = true;
            discard_reference.render(reference_retained_output, false, false);
            const auto before_discard = counters(discard_renderer);
            const auto fxaa_before_discard = discard_renderer.fxaa_passes;
            discard_renderer.begin_gameplay_world();
            auto discarded_world = make_scene(Purpose::MainWorld, true);
            discard_renderer.render(discarded_world, upload_discarded, false);
            require_case(discard_renderer.reduced_world_active_for_test(),
                         "Reduced work did not start before the discard");
            discard_renderer.reset_gameplay_world();
            discard_reference.begin_gameplay_world();
            auto reference_discarded_world = make_scene(Purpose::MainWorld, true);
            discard_reference.render(reference_discarded_world, upload_discarded, false);
            discard_reference.reset_gameplay_world();
            require_case(!discard_renderer.reduced_world_active_for_test() &&
                         discard_renderer.world_promotions == before_discard.world_promotions + 1 &&
                         discard_renderer.world_phase_promotions ==
                             before_discard.world_phase_promotions &&
                         discard_renderer.other_promotions == before_discard.other_promotions + 1,
                         "A discarded gameplay frame left the reduced target selected");
            require_case(discard_renderer.fxaa_passes == fxaa_before_discard &&
                         discard_renderer.fxaa_passes == discard_reference.fxaa_passes,
                         "Discard reset FXAA count differs from the 100% reference");
            const auto after_discard = counters(discard_renderer);
            const auto reference_after_discard = counters(discard_reference);
            if (readback_discarded) {
                // Read immediately: another draw could conceal a missing promotion copy.
                discard_renderer.fetch_resident(backdrop);
                discard_reference.fetch_resident(reference_image);
                require_case(discard_renderer.fxaa_passes == fxaa_before_discard + 1 &&
                             discard_renderer.fxaa_passes == discard_reference.fxaa_passes,
                             "Discard readback FXAA count differs from the 100% reference");
                require_image_match(backdrop.color, reference_image.color,
                                    "A discarded gameplay frame did not match 100% behaviour");
            } else {
                // The game can clear its DirectDraw surface before beginning the next
                // world. No readback may settle the discarded picture's pending AA first.
                auto surface_clear = make_world_visibility_fixture().first;
                surface_clear.guest_surface_write = true;
                surface_clear.clears.push_back({3, {0, 0, 0, 1}, 0,
                                               {{{0, 0}, {width, height}}}});
                surface_clear.order.push_back({true, 0});
                auto reference_surface_clear = surface_clear;
                discard_renderer.render(surface_clear, false, false);
                discard_reference.render(reference_surface_clear, false, false);
                require_case(discard_renderer.fxaa_passes == fxaa_before_discard &&
                             discard_renderer.fxaa_passes == discard_reference.fxaa_passes,
                             "Post-discard guest clear filtered the abandoned world");
            }
            require_case(counters(discard_renderer) == after_discard &&
                         counters(discard_reference) == reference_after_discard,
                         "Post-discard readback or guest clear added a promotion");
            discard_renderer.begin_gameplay_world();
            render_world(discard_renderer);
            discard_renderer.end_gameplay_world();
            require_case(!discard_renderer.reduced_world_active_for_test() &&
                         discard_renderer.world_promotions == before_discard.world_promotions + 2 &&
                         discard_renderer.world_phase_promotions ==
                             before_discard.world_phase_promotions + 1 &&
                         discard_renderer.other_promotions == before_discard.other_promotions + 1,
                         "Gameplay world was not promoted exactly once");
            discard_reference.begin_gameplay_world();
            render_world(discard_reference);
            discard_reference.end_gameplay_world();
            const auto expected_fxaa = fxaa_before_discard + (readback_discarded ? 2 : 1);
            require_case(discard_renderer.fxaa_passes == expected_fxaa &&
                         discard_renderer.fxaa_passes == discard_reference.fxaa_passes,
                         "Complete-frame FXAA count differs from the 100% reference");
            require_case(discard_reference.world_promotions ==
                             reference_after_discard.world_promotions &&
                         discard_reference.world_phase_promotions ==
                             reference_after_discard.world_phase_promotions &&
                         discard_reference.other_promotions == reference_after_discard.other_promotions,
                         "The 100% reference unexpectedly promoted a world target");
            discard_renderer.fetch_resident(backdrop);
            discard_reference.fetch_resident(reference_image);
            require_reference(backdrop.color);
            require_image_match(backdrop.color, reference_image.color,
                                "Promoted image differs from the 100% reference");
            require_case(discard_renderer.fxaa_passes == expected_fxaa &&
                         discard_renderer.fxaa_passes == discard_reference.fxaa_passes,
                         "Complete-frame readback FXAA count differs from the 100% reference");
            discard_renderer.reset_gameplay_world();
            discard_reference.reset_gameplay_world();
        }

        for (bool upload_discarded : {true, false}) {
            // With upload, only the reduced pair is initialized before reset promotes.
            // Without upload, reduced entry must transition the fresh UNDEFINED output
            // pair on this renderer's very first scene, before the full clear replaces it.
            vk::Renderer fresh(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                               false, {}, false, config);
            vk::Renderer fresh_reference(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,true},
                                         false, {}, false, reference_config);
            const auto before_discard = counters(fresh);
            const auto fxaa_before_discard = fresh.fxaa_passes;
            fresh.begin_gameplay_world();
            auto discarded_world = make_scene(Purpose::MainWorld, true);
            fresh.render(discarded_world, upload_discarded, false);
            require_case(fresh.reduced_world_active_for_test(),
                         "Reduced work did not start before the discard");
            fresh.reset_gameplay_world();
            fresh_reference.begin_gameplay_world();
            auto reference_discarded_world = make_scene(Purpose::MainWorld, true);
            // The reference starts at 100% on fresh output images. Its leading
            // full clear replaces the upload without changing the comparison.
            fresh_reference.render(reference_discarded_world, true, false);
            fresh_reference.reset_gameplay_world();
            require_case(!fresh.reduced_world_active_for_test() &&
                         fresh.world_promotions == before_discard.world_promotions + 1 &&
                         fresh.world_phase_promotions == before_discard.world_phase_promotions &&
                         fresh.other_promotions == before_discard.other_promotions + 1,
                         "A discarded gameplay frame left the reduced target selected");
            require_case(fresh.fxaa_passes == fxaa_before_discard &&
                         fresh.fxaa_passes == fresh_reference.fxaa_passes,
                         "Fresh discard reset FXAA count differs from the 100% reference");
            auto fresh_image = make_world_visibility_fixture().first;
            auto fresh_reference_image = make_world_visibility_fixture().first;
            fresh.fetch_resident(fresh_image);
            fresh_reference.fetch_resident(fresh_reference_image);
            require_case(fresh.fxaa_passes == fxaa_before_discard + 1 &&
                         fresh.fxaa_passes == fresh_reference.fxaa_passes,
                         "Fresh discard readback FXAA count differs from the 100% reference");
            require_image_match(fresh_image.color, fresh_reference_image.color,
                                "A discarded gameplay frame did not match 100% behaviour");
            fresh.begin_gameplay_world();
            render_world(fresh);
            fresh.end_gameplay_world();
            fresh_reference.begin_gameplay_world();
            render_world(fresh_reference);
            fresh_reference.end_gameplay_world();
            require_case(fresh.fxaa_passes == fxaa_before_discard + 2 &&
                         fresh.fxaa_passes == fresh_reference.fxaa_passes,
                         "Fresh complete-frame FXAA count differs from the 100% reference");
            require_case(!fresh.reduced_world_active_for_test() &&
                         fresh.world_promotions == before_discard.world_promotions + 2 &&
                         fresh.world_phase_promotions == before_discard.world_phase_promotions + 1 &&
                         fresh.other_promotions == before_discard.other_promotions + 1,
                         "Gameplay world was not promoted exactly once");
            fresh.fetch_resident(fresh_image);
            fresh_reference.fetch_resident(fresh_reference_image);
            require_reference(fresh_image.color);
            require_image_match(fresh_image.color, fresh_reference_image.color,
                                "Promoted image differs from the 100% reference");
            require_case(fresh.fxaa_passes == fxaa_before_discard + 2 &&
                         fresh.fxaa_passes == fresh_reference.fxaa_passes,
                         "Fresh complete-frame readback FXAA count differs from the 100% reference");
            fresh.reset_gameplay_world();
            fresh_reference.reset_gameplay_world();
        }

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
                         renderer.world_phase_promotions == before_early.world_phase_promotions,
                         "Gameplay world was not promoted exactly once");
            require_case(renderer.fxaa_passes == fxaa_before_early,
                         "FXAA stayed pending after the gameplay world");
            const auto after_early = counters(renderer);
            renderer.end_gameplay_world();
            require_case(counters(renderer) == after_early,
                         "Gameplay world was not promoted exactly once");
            require_case(renderer.fxaa_passes == fxaa_before_early + 1,
                         "FXAA stayed pending after the gameplay world");
            // With no draw, this non-HUD packet can flush pending FXAA but cannot dirty color.
            renderer.render(surface_write, false, false);
            require_case(renderer.fxaa_passes == fxaa_before_early + 1,
                         "FXAA stayed pending after the gameplay world");
            // This sequence draws only MainWorld, without the zoom or HUD, so its image
            // cannot be compared with the complete-frame reference above.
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
