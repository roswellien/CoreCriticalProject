#include "prepared_models.hpp"
#include "renderer/geometry/reference.hpp"
#include "../../../tests/command_capture.h"

std::array<float, 3> reference_haze_color(const mw34::sun::Settings &settings,
                                         const std::array<float, 3> &view) {
    // CPU mirror of sun_scene.frag's hazeColor, before target dithering/quantization.
    const auto uniform = mw34::sun::uniform({}, settings);
    const auto &direction = uniform.direction;
    const float view_length = std::hypot(view[0], view[2]);
    const float sun_length = std::hypot(direction[0], direction[2]);
    float side = .5f;
    if (view_length >= 1e-5f && sun_length >= 1e-5f)
        side = std::clamp(.5f + .5f * (view[0] * direction[0] + view[2] * direction[2]) /
                                     (view_length * sun_length), 0.f, 1.f);
    const float angle = std::acos(std::clamp(view[0] * direction[0] + view[1] * direction[1] +
                                               view[2] * direction[2], -1.f, 1.f));
    const float glow = settings.glow_strength *
        (std::exp(-angle * settings.glow_focus) +
         .35f * side * side * side * std::exp(-std::max(view[1], 0.f) * 4.f));
    auto result = mw34::sun::fog_color(settings, {.125f, .125f, .188f});
    for (unsigned channel = 0; channel < 3; ++channel)
        result[channel] = result[channel] * (settings.anti_haze + side * (1.f - settings.anti_haze)) +
                          settings.glow_color[channel] * glow * .6f;
    return result;
}

void check_campaign_fog_color() {
    namespace vk = mw34::vkscene;
    mw34::sun::Settings base;
    base.enabled = true;
    auto campaign = mw34::campaign::mission_sun_settings(
        base, mw34::campaign::resolve_mission_lighting("c3m3"), true, false);
    // Isolate distance haze from weather effects, keeping the real campaign haze/sky settings.
    campaign.dust_intensity = campaign.valley_fog_density = campaign.heat_shimmer = 0;
    campaign.rain_wetness = campaign.lava_glow = 0;
    constexpr std::array<float, 3> authored{.125f, .125f, .188f};
    require(mw34::sun::fog_color(base, authored) == authored,
            "Lighting without an atmosphere profile changed the ZBD colour");
    const auto haze = reference_haze_color(campaign, {0, 0, 1});
    require(campaign.haze_manual && campaign.haze_color == std::array<float, 3>{.42f, .25f, .22f},
            "c3m3 campaign haze fixture changed");
    for (bool lighting_on : {false, true}) {
        auto settings = campaign;
        settings.enabled = lighting_on;
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true, settings);
        const auto selected = mw34::sun::fog_color(settings, authored);
        require(selected == (lighting_on ? campaign.haze_color : authored),
                "Campaign lighting colour selection lost its ZBD fallback");
        std::uint16_t full_fog_pixel = 0;
        std::uint64_t expected_haze_draws = 0;
        for (float fraction : {.4f, .7f, 1.f}) {
            cc::geometry::Fog fog;
            fog.enabled = true;
            fog.near_range = 48;
            fog.inverse_range = 1.f / 1077.f;
            fog.low_altitude = 80;
            fog.inverse_altitude = 1.f / 20.f;
            fog.edge_start = 1050;
            fog.edge_inverse_range = 1.f / 150.f;
            const float distance = fog.near_range + fraction * 1077.f;
            const float amount = cc::geometry::fog_amount(fog, distance, 1.f);
            require(std::abs(amount - fraction) < 2e-6f,
                    "Proportional haze did not retain its linear density");
            vk::Scene scene{};
            scene.width = scene.height = 32;
            scene.has_depth = true;
            scene.color.resize(32 * 32);
            scene.depth.resize(32 * 32);
            scene.clears.push_back({3, {authored[0], authored[1], authored[2], 1}, 0,
                                    {{{0, 0}, {32, 32}}}});
            scene.order.push_back({true, 0});
            const auto visibility = std::uint32_t(std::lround((1.f - amount) * 255.f)) << 24;
            const platform::TLVertex vertices[]{
                {0, 0, .5f, .5f, 0xff000000, visibility, 0, 0},
                {32, 0, .5f, .5f, 0xff000000, visibility, 0, 0},
                {32, 32, .5f, .5f, 0xff000000, visibility, 0, 0},
                {0, 0, .5f, .5f, 0xff000000, visibility, 0, 0},
                {32, 32, .5f, .5f, 0xff000000, visibility, 0, 0},
                {0, 32, .5f, .5f, 0xff000000, visibility, 0, 0}};
            const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
            scene.vertices.assign(bytes, bytes + sizeof vertices);
            vk::Draw draw{};
            draw.count = 6;
            draw.texture = -1;
            draw.key = {0, 5, 6, 1, 7, 1, 1, 0};
            draw.push.target[0] = draw.push.target[1] = 32;
            draw.push.target[2] = .5f;
            std::copy(authored.begin(), authored.end(), draw.push.fog);
            draw.push.mode[0] = 2U | 16U;
            draw.push.mode[1] = draw.push.mode[2] = 2U;
            draw.scissor = {{0, 0}, {32, 32}};
            auto view = std::make_shared<mw34::sun::Tl>();
            view->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            view->projection = {1, 16, 16, 16, 16, 800};
            draw.sun_tl = view;
            scene.draws.push_back(draw);
            scene.order.push_back({false, 0});
            renderer.render(scene);
            if (lighting_on) ++expected_haze_draws;
            require(std::equal(selected.begin(), selected.end(), scene.draws[0].push.fog),
                    "Atmosphere did not apply the campaign/ZBD colour to push.fog");
            require(renderer.haze_draws == expected_haze_draws,
                    "Campaign haze draw routing changed");
            const auto pixel = scene.color[16 * 32 + 16];
            const std::array<float, 3> rgb{float((pixel >> 11) & 31) / 31.f,
                                          float((pixel >> 5) & 63) / 63.f, float(pixel & 31) / 31.f};
            for (unsigned channel = 0; channel < 3; ++channel) {
                const float expected = (lighting_on ? haze[channel] : authored[channel]) * amount;
                // One 5-bit step + sky dither (half a 5-bit step), RGBA8 rounding,
                // and the vertex visibility byte together fit inside .055 linear RGB.
                require(std::abs(rgb[channel] - expected) < .055f,
                        "Fogged pixel differs from CPU hazeColor/amount beyond dither precision");
            }
            if (lighting_on && fraction == 1.f) {
                full_fog_pixel = pixel;
                // At view.y == 0 < horizon_low, the actual dome must equal full haze.
                scene.draws[0].sky = 1;
                renderer.render(scene);
                require(scene.color[16 * 32 + 16] == full_fog_pixel,
                        "Fully fogged geometry did not match the below-horizon dome");
            }
        }
    }
}

// Haze and sky shading read the eye from a camera-to-world view. A GPU model
// draw records model-to-camera rows, so its view must be inverted and put
// back into the world, or the eye lands on the model's camera-space origin.
void check_model_sky_eye() {
    namespace vk = mw34::vkscene;
    auto yaw_rows = [](float degrees, std::array<float, 3> translation) {
        const float radians = degrees * 3.14159265f / 180.f;
        const float c = std::cos(radians), s = std::sin(radians);
        return std::array<float, 12>{c, 0, s, translation[0], 0, 1, 0, translation[1],
                                     -s, 0, c, translation[2]};
    };
    const std::array<float, 3> eye{100.f, 20.f, -300.f};
    // World to camera: move the eye to the origin, then turn the view by 60 degrees.
    const auto turn = yaw_rows(60.f, {0, 0, 0});
    const auto world_to_camera = mw34::tiled::compose_affine(
        turn, std::array<float, 12>{1, 0, 0, -eye[0], 0, 1, 0, -eye[1], 0, 0, 1, -eye[2]});
    vk::ModelInstance model;
    model.sun_world = yaw_rows(30.f, {500.f, 0.f, 200.f});
    model.camera = mw34::tiled::compose_affine(world_to_camera, model.sun_world);
    for (bool recorded_world_to_camera : {false, true}) {
        model.world_to_camera = world_to_camera;
        model.has_world_to_camera = recorded_world_to_camera;
        const auto view = vk::model_camera_world(model);
        require(view.has_value(), "GPU model draw gave no camera-to-world view");
        const std::array<float, 3> view_eye{(*view)[3], (*view)[7], (*view)[11]};
        for (unsigned axis = 0; axis < 3; ++axis)
            require(std::abs(view_eye[axis] - eye[axis]) < 1e-3f,
                    "GPU model draw's haze eye is not the camera position");
        // The camera's forward axis (0, 0, 1) must come back as the world view direction.
        const auto back = mw34::tiled::inverse_affine(turn);
        for (unsigned axis = 0; axis < 3; ++axis)
            require(std::abs((*view)[axis * 4 + 2] - back[axis * 4 + 2]) < 1e-5f,
                    "GPU model draw's view direction is not the camera's");
    }
    // A recorded world-to-camera that does not match this draw (a billboard's
    // altered orientation, for example) is ignored in favour of the draw's own rows.
    model.world_to_camera = yaw_rows(10.f, {5.f, 5.f, 5.f});
    model.has_world_to_camera = true;
    const auto mismatched = vk::model_camera_world(model);
    require(mismatched.has_value() && std::abs((*mismatched)[3] - eye[0]) < 1e-3f &&
                std::abs((*mismatched)[11] - eye[2]) < 1e-3f,
            "A mismatched recorded camera replaced the draw's own view");
    // A TL view built from the model keeps its projection, with the GPU model's
    // -0.5 pixel-centre offset taken back out.
    model.projection = {1.f, 400.f, 400.f, 479.5f, 359.5f, 1200.f};
    const auto tl_view = vk::model_tl_view(model);
    require(tl_view.has_value() && tl_view->projection[3] == 480.f &&
                tl_view->projection[4] == 360.f && tl_view->projection[1] == 400.f &&
                tl_view->projection[5] == 1200.f,
            "GPU model draw's TL view kept the model pixel-centre offset");
    model.camera = {};
    model.has_world_to_camera = false;
    require(!vk::model_camera_world(model).has_value(),
            "A degenerate model transform produced a haze eye");
}

// Each scene samples a small patch around the given sightline. Reversed
// depth represents forward depth; deliberately unrelated texture RHWs prove
// the range test uses the position, including on legacy clip-fallback TL.
void check_radial_world_visibility() {
    namespace vk = mw34::vkscene;
    constexpr unsigned width = 640, height = 480;
    constexpr unsigned range = 1600;
    enum class Sample {
        world, tinted, tinted_textured_diffuse_alpha, tinted_textured, sky, haze, crossing, layered, zoom
    };
    std::vector<std::uint16_t> reference_depth;
    unsigned reference_textured_coverage[2]{};
    unsigned reference_cutout_boundary_length[2]{};
    const auto interior_pixel = [](const std::vector<std::uint16_t> &depth, unsigned x, unsigned y) {
        const bool drawn = depth[y * width + x] != 0;
        // Clamp at the image border so a uniformly drawn surface still has interior there.
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const unsigned neighbour_x = unsigned(std::clamp(int(x) + dx, 0, int(width) - 1));
                const unsigned neighbour_y = unsigned(std::clamp(int(y) + dy, 0, int(height) - 1));
                if ((depth[neighbour_y * width + neighbour_x] != 0) != drawn)
                    return false;
            }
        }
        return true;
    };
    struct Configuration {
        unsigned scale;
        bool explicit_output_size;
    };
    // All configurations produce the same guest-sized output, so they share references.
    constexpr Configuration configurations[]{{100, true}, {75, true}, {75, false}};
    for (const auto [scale, explicit_output_size] : configurations) {
        cc_mw3_re::RendererBridgeConfig config;
        config.draw_distance = range;
        if (explicit_output_size) {
            config.remaster_width = width;
            config.remaster_height = height;
        }
        config.world_scale_percent = scale;
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1,1,1,false},
                              false, {}, false, config);
        unsigned angle_index = 0;
        auto sample = [&](float radius, float angle, Sample sample = Sample::world) {
            auto [scene, draw] = make_world_visibility_fixture();
            if (sample == Sample::zoom)
                for (std::size_t i = 0; i < scene.color.size(); ++i)
                    scene.color[i] = i % width < width/2 ? 0x07e0 : 0x001f;
            const auto world_phase_promotions = renderer.world_phase_promotions;
            const auto other_promotions = renderer.other_promotions;
            if (scale == 100) {
                renderer.render(scene, true, false);
            } else {
                renderer.begin_gameplay_world();
                // A leading full clear admits the scene to the reduced world target.
                const vk::Clear full_clear{3, {0, 0, 1, 1}, 0, {{{0, 0}, {width, height}}}};
                if (sample == Sample::zoom) {
                    auto main_world = make_world_visibility_fixture().first;
                    main_world.clears.push_back(full_clear);
                    main_world.order.push_back({true, 0});
                    // Colour-only halves leave depth zero outside the later zoom scissor.
                    main_world.clears.push_back({1, {0, 1, 0, 1}, 0,
                                                 {{{0, 0}, {width/2, height}}}});
                    main_world.order.push_back({true, 1});
                    main_world.clears.push_back({1, {0, 0, 1, 1}, 0,
                                                 {{{int(width/2), 0}, {width/2, height}}}});
                    main_world.order.push_back({true, 2});
                    renderer.render(main_world, false, false);
                    // A colour clear here would prevent copying the resident zoom backdrop.
                } else {
                    scene.clears.push_back(full_clear);
                    scene.order.push_back({true, 0});
                }
            }
            if (sample == Sample::tinted || sample == Sample::tinted_textured_diffuse_alpha ||
                sample == Sample::tinted_textured) {
                draw.push.mode[0] |= 128U | 32U;
                draw.push.mode[3] = 5U | (128U << 8);
                // A red tint preserves the existing surface-color check.
                draw.push.mode[1] = 0x0000ffU;
                // As a float this is about 0.5, a normal tint weight. As an alpha
                // operation it is SUBTRACT (10) of diffuse from diffuse: alpha 0
                // discards every pixel, so misreading mode.z covers nothing.
                // Only flag 512 selects cutout alpha; other tinted draws use vertex alpha 0xff.
                draw.push.mode[2] = 0x3f00000aU;
            }
            if (sample == Sample::tinted_textured_diffuse_alpha || sample == Sample::tinted_textured) {
                draw.push.mode[0] |= 4U;
                if (sample == Sample::tinted_textured)
                    draw.push.mode[0] |= 512U;
                draw.texture = 0;
                scene.textures.push_back(vk::TextureRef{1, 1, 2, 2, vk::TexFormat::rgba8888, {},
                    {0xffffffffU, 0x00ffffffU, 0xffffffffU, 0x00ffffffU}});
            }
            draw.native_sky = sample == Sample::sky;
            draw.sky = sample == Sample::haze ? 3 : 0;
            auto& view = draw.producer_view;
            if (sample == Sample::zoom) {
                view.purpose = ::platform::ProducerPurpose::WorldZoom;
                view.camera_rect_available = true;
                view.camera_rect = {int(width/4), int(height/4), int(width/2), int(height/2)};
                draw.scissor = {{int(width/4), int(height/4)}, {width/2, height/2}};
            }
            auto& projection = view.projection;
            projection.near_z = 8;
            projection.fx_near = projection.fy_near = (sample == Sample::crossing || sample == Sample::layered) ? 20.f : 100000.f;
            projection.cx = width * .5f - std::tan(angle) * projection.fx_near * projection.near_z;
            projection.cy = height * .5f;
            const float depth = projection.near_z / (radius * std::cos(angle));
            const auto vertex = [depth](float x, float y, float rhw) {
                return ::platform::TLVertex{x, y, depth, rhw, 0xffff0000, 0, 0, 0};
            };
            ::platform::TLVertex vertices[]{vertex(-1,-1,.4f), vertex(width,-1,.8f),
                    vertex(width,height,.25f), vertex(-1,-1,.4f), vertex(width,height,.25f),
                    vertex(-1,height,.5f)};
            if (sample == Sample::tinted_textured_diffuse_alpha || sample == Sample::tinted_textured) {
                for (auto &v : vertices) {
                    v.tu = (v.sx + 1.f) / (width + 1.f);
                    v.tv = .5f;
                }
            }
            auto append = [&](bool sky, float z, std::uint32_t color) {
                auto layer = draw;
                layer.native_sky |= sky;
                layer.first = unsigned(scene.vertices.size() / sizeof(::platform::TLVertex));
                for (auto &v : vertices) {
                    v.sz = z;
                    v.diffuse = color;
                }
                const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
                scene.vertices.insert(scene.vertices.end(), bytes, bytes + sizeof(vertices));
                scene.order.push_back({false, unsigned(scene.draws.size())});
                scene.draws.push_back(layer);
            };
            if (sample == Sample::layered) {
                append(true, depth * .25f, 0xff00ff00);   // Two different authored sky regions.
                scene.draws.back().scissor = {{0, 0}, {width/2, height}};
                append(true, depth * .25f, 0xff0000ff);
                scene.draws.back().scissor = {{int(width/2), 0}, {width/2, height}};
                append(false, depth * .95f, 0xffffff00);  // A farther yellow surface.
            }
            // Texture alpha must ignore diffuse alpha when flag 512 is set.
            append(false, depth, sample == Sample::tinted_textured ? 0x00ff0000 : 0xffff0000);
            renderer.render(scene, false, false);
            if (scale < 100)
                renderer.end_gameplay_world();
            renderer.fetch_resident(scene);
            if (scale < 100)
                require(renderer.world_phase_promotions == world_phase_promotions + 1 &&
                            renderer.other_promotions == other_promotions,
                        "Reduced sample did not promote exactly once at the gameplay-world boundary");
            if (sample == Sample::zoom) {
                // These edges map to whole internal pixels at 75%; nearest depth cannot
                // move them. Check the entire mask before colour so shifts name this failure.
                for (unsigned y = 0; y < height; ++y) {
                    for (unsigned x = 0; x < width; ++x) {
                        const bool inside = x >= width/4 && x < 3*width/4 &&
                                            y >= height/4 && y < 3*height/4;
                        require((scene.depth[y * width + x] != 0) == inside,
                                "Zoom depth edges moved from their exact scissor");
                    }
                }
            }
            unsigned drawn = 0;
            for (std::size_t i = 0; i < scene.depth.size(); ++i) {
                const unsigned pixel_x = unsigned(i % width), pixel_y = unsigned(i / width);
                if (sample == Sample::zoom) {
                    const unsigned x = pixel_x, y = pixel_y;
                    const bool inside = x >= width/4 && x < 3*width/4 && y >= height/4 && y < 3*height/4;
                    drawn += scene.depth[i] != 0;
                    // Linear colour filtering can mix the two sides within one output pixel
                    // of a scissor edge or the green/blue seam, unlike nearest depth.
                    const bool vertical_edge = y >= height/4 - 1 && y <= 3*height/4 + 1 &&
                        (std::abs(float(x) - width/4) <= 1.f ||
                         std::abs(float(x) - 3*width/4) <= 1.f);
                    const bool horizontal_edge = x >= width/4 - 1 && x <= 3*width/4 + 1 &&
                        (std::abs(float(y) - height/4) <= 1.f ||
                         std::abs(float(y) - 3*height/4) <= 1.f);
                    const bool colour_edge = vertical_edge || horizontal_edge ||
                        std::abs(float(x) - width/2) <= 1.f;
                    if (scale < 100 && (colour_edge || !interior_pixel(scene.depth, x, y)))
                        continue;
                    const auto color = scene.color[i];
                    if (inside) {
                        // At 1530 m the fade leaves about 12% red over the retained backdrop.
                        require(((color >> 11) == 3 || (color >> 11) == 4) &&
                            (x < width/2 ? ((color >> 5) & 63) >= 54 && !(color & 31) :
                                           (color & 31) >= 27 && !(color & 0x07e0)),
                            "Zoom fade did not sample its retained scissor backdrop");
                    } else {
                        require(color == (x < width/2 ? 0x07e0 : 0x001f),
                                "Zoom backdrop changed pixels outside its scissor");
                    }
                } else if (sample == Sample::layered) {
                    const float x = float(i % width) - projection.cx;
                    const float y = float(i / width) - projection.cy;
                    const float r = std::hypot(radius, x / (depth * projection.fx_near),
                                                       y / (depth * projection.fy_near));
                    const float fade = std::clamp((r / range - .8f) / .2f, 0.f, 1.f);
                    const float remaining = 1.f - fade * fade * (3.f - 2.f * fade);
                    const bool green = i % width < width/2;
                    const auto color = scene.color[i];
                    // One internal pixel spans 4/3 output pixels at 75%; a two-pixel seam
                    // band excludes colours for which neither sky half's fade formula applies.
                    if (scale == 100 || std::abs(float(pixel_x) - width/2) > 2.f) {
                        const std::array<float, 3> errors{
                            std::abs(int(color >> 11) - remaining * 31.f),
                            std::abs(int((color >> 5) & 63) - (green ? (1.f - remaining) * 63.f : 0.f)),
                            std::abs(int(color & 31) - (green ? 0.f : (1.f - remaining) * 31.f))};
                        // Internal RGBA8 rounding, linear promotion and RGB565 rounding
                        // measured at most 0.7036 of a channel step at 75% on the RX 9070.
                        // The 100% tolerance of 1.01 steps covers that with room for other GPUs.
                        const float tolerance = 1.01f;
                        for (unsigned channel = 0; channel < errors.size(); ++channel) {
                            require(errors[channel] <= tolerance,
                                    "World sample did not fade continuously against its own sky pixel");
                        }
                    }

                    const auto foreground = scene.depth[(height / 2) * width + width / 2];
                    const auto background = scene.depth[0];
                    require(foreground > background && background > 0, "Layered sky depth was lost");
                    const float contour_radius = std::sqrt(float(range * range) - radius * radius) *
                                                 depth * projection.fx_near;
                    // Nearest depth may move the radial contour by one internal pixel,
                    // rounded up to two output pixels; away from it both depths must agree.
                    const bool contour_band = scale < 100 &&
                        std::abs(std::hypot(x, y) - contour_radius) <= 2.f;
                    // At 100% the tiny radial epsilon avoids the shader's exact cutoff;
                    // one depth unit allows the existing readback quantization rounding.
                    if (!contour_band && std::abs(r - range) > .01f)
                        require(std::abs(int(scene.depth[i]) - int(r < range ? foreground : background)) <= 1,
                                "Smooth world fade wrote incorrect depth");
                    if (scale < 100 && !contour_band)
                        require(scene.depth[i] == reference_depth[i],
                                "Reduced world changed depth away from the radial contour");
                    drawn += r < range;
                } else {
                    const bool admitted = scene.depth[i] != 0;
                    drawn += admitted;
                    // Perspective texture RHWs can slope the cutout boundary. Count its
                    // output-pixel edges so the coverage limit follows its actual length.
                    if (scale == 100 && sample == Sample::tinted_textured) {
                        if (pixel_x + 1 < width)
                            reference_cutout_boundary_length[angle_index] +=
                                admitted != (scene.depth[i + 1] != 0);
                        if (pixel_y + 1 < height)
                            reference_cutout_boundary_length[angle_index] +=
                                admitted != (scene.depth[i + width] != 0);
                    }
                    // Crossing colour is checked only at its centre and corner, both far from
                    // its dithered fade, which promotion can mix; other samples check colour
                    // on interior pixels, away from edges the linear colour blit blends.
                    const bool crossing_witness = i == 0 || i == (height/2) * width + width/2;
                    const bool check_colour = scale == 100 ||
                        (sample == Sample::crossing ? crossing_witness
                                                    : interior_pixel(scene.depth, pixel_x, pixel_y));
                    if (check_colour) {
                        if (admitted) {
                            require(scene.color[i] == 0xf800,
                                    "Admitted world sample lost its surface color");
                        } else {
                            require(scene.color[i] == 0x001f, "Culled world sample changed backdrop");
                        }
                    }
                }
            }
            if (sample == Sample::layered) {
                require(drawn > 0 && drawn < scene.depth.size(), "Layered fixture missed the fade boundary");
                if (scale == 100) {
                    reference_depth = scene.depth;
                }
            }
            if (sample == Sample::zoom) {
                unsigned blended = 0;
                // This row is above the scissor, so only promotion can blend the sky seam.
                // Two pixels on either side include the linear filter's entire footprint.
                for (unsigned x = width/2 - 2; x <= width/2 + 2; ++x) {
                    const auto color = scene.color[(height/8) * width + x];
                    blended += color != 0x07e0 && color != 0x001f;
                }
                require(scale < 100 ? blended > 0 : blended == 0,
                        "Zoom backdrop seam did not use linear colour promotion only below 100%");
            }
            if (sample == Sample::crossing) {
                require(scene.depth[(height / 2) * width + width / 2] && scene.depth[0] == 0,
                        "Triangle with distant vertices lost its in-range interior");
            }
            return drawn;
        };
        // Run the exact zoom witnesses first so broken promotion filtering or placement
        // reports the dedicated seam or depth-edge failure before broader coverage checks.
        require(sample(1530, 0, Sample::zoom) == width * height / 4, "Zoom scissor lost coverage");
        for (float angle : {0.f, .7f}) {
            const unsigned near_coverage = sample(1150, angle);
            if (!explicit_output_size)
                require(near_coverage == width * height && renderer.reduced_world_scenes > 0 &&
                        renderer.world_phase_promotions > 0,
                        "Reduced world resolution needed an explicit output resolution");
            require(near_coverage == width * height, "Near terrain lost radial coverage");
            const unsigned tinted_coverage = sample(1150, angle, Sample::tinted);
            require(tinted_coverage > 0 && tinted_coverage == near_coverage,
                    "Tinted draw lost radial coverage");
            const unsigned diffuse_alpha_coverage =
                sample(1150, angle, Sample::tinted_textured_diffuse_alpha);
            require(diffuse_alpha_coverage == near_coverage,
                    "Textured tinted draw without texture alpha lost coverage");
            const unsigned textured_coverage = sample(1150, angle, Sample::tinted_textured);
            if (scale == 100)
                reference_textured_coverage[angle_index] = textured_coverage;
            // One internal pixel rounds up to two output pixels on each side of every
            // cutout boundary, times the boundary length measured at output resolution.
            const unsigned cutout_limit = scale == 100 ? 0 :
                2 * 2 * reference_cutout_boundary_length[angle_index];
            require(textured_coverage > 0 && textured_coverage < near_coverage &&
                    std::abs(int(textured_coverage) - int(reference_textured_coverage[angle_index])) <=
                        int(cutout_limit),
                    "Textured tinted draw changed depth coverage beyond its cutout boundary limit");
            ++angle_index;
            const unsigned retained = sample(1530, angle);
            // Bayer dithering retains about 12% at 1530 m; this band allows its phase
            // to change with internal resolution while rejecting a missing radial fade.
            require(retained >= width * height * .115f && retained <= width * height * .135f, "1530 m coverage should be about 12 percent");
            require(sample(1620, angle) == 0, "Beyond-range world geometry still writes depth");
        }
        require(sample(1800, .7f, Sample::sky) == width * height, "Native sky acquired a scenery cutoff");
        require(sample(1800, .7f, Sample::haze) == 0,
                "Haze-routed scenery beyond the radial range remained visible");
        sample(1000, 0, Sample::crossing);
        sample(1000, 0, Sample::layered);
        require(scale == 100 || renderer.world_phase_promotions > 0,
                "Reduced gameplay-world promotion was skipped");
        vk::Scene resized{};
        resized.width = resized.height = 32;
        resized.has_depth = true;
        resized.color.resize(32 * 32);
        resized.depth.resize(32 * 32);
        renderer.render(resized);
        sample(1000, 0, Sample::layered);  // Recreate both the guest and private targets.
    }
    check_gameplay_world_promotion();
}

// Exercise the actual model submission boundary, including the reference TL
// fallback. A camera plane beyond 800 m isolates radial discard from clipping.
void check_radial_model_views(SDL_Window *window, sdlfe::RendererBackend backend) {
    const float positions[]{-500,-500,0, 500,-500,0, 0,500,0};
    const std::uint32_t indices[]{2,1,0};
    const auto resource = cc::geometry::register_resource(
        positions, 3, nullptr, 0, {{3, indices, nullptr, nullptr, false, true}});
    cc::geometry::Material material;
    material.color = 0xffff0000;
    for (const char *mode : {"partial", "cpu-reference"}) {
        sdlfe::CoreCriticalAssets assets;
        assets.geometry = mode;
        auto renderer = make_check_renderer(window, backend, {}, assets);
        renderer->set_viewport(0, 0, 32, 32);
        auto sample = [&](float distance, platform::ProducerPurpose purpose) {
            std::array<float,12> camera{1,0,0, 0,1,0, 0,0,1, 0,0,distance};
            platform::ModelDrawContext context;
            context.model_to_camera = context.model_to_world = camera.data();
            context.ordinary = true;
            context.near_z = context.clip_near = 1;
            context.far_z = 1000;
            context.fx_near = context.fy_near = context.cx = context.cy = 16;
            const zvid::ProducerPurposeScope requested(purpose);
            zvid::ProducerWorldScope world;
            world.begin_emission();
            auto view = zvid::capture_producer_view();
            if (purpose != platform::ProducerPurpose::Original) {
                view.canvas_available = true;
                view.canvas = {0, 0, 32, 32};
                view.projection.near_z = 1;
                view.projection.fx_near = view.projection.fy_near = 16;
                view.projection.cx = view.projection.cy = 16;
            }
            renderer->begin_scene();
            renderer->clear(true, 0, 0, 255);
            {
                const zvid::ProducerBindingScope binding(renderer.get(), view);
                require(renderer->submit_model_geometry(resource, context, {material}, {}) ==
                        cc::geometry::Submission::submitted, "Radial model fixture was rejected");
            }
            renderer->end_scene();
            std::vector<std::uint32_t> pixels;
            int width{}, height{};
            require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32,
                    "Radial model readback failed");
            return pixels[16 * 32 + 16] & 0xffffffu;
        };
        for (auto purpose : {platform::ProducerPurpose::MainWorld, platform::ProducerPurpose::WorldZoom}) {
            require(sample(560, purpose) == 0xff0000, "Near typed world model was lost");
            require(sample(840, purpose) == 0x0000ff, "Distant typed world model wrote over the backdrop");
        }
        require(sample(840, platform::ProducerPurpose::Original) == 0xff0000,
                "Untyped nested model acquired the world range");
    }
}

void check_distance_fog(SDL_Window *window, sdlfe::RendererBackend backend) {
    const auto saved_fog = zmod::fog();
    const auto saved_calc = zmod::fog_calc();
    zmod::fog_calc() = {};
    zmod::fog_calc().camera_to_world[1][1] = 1.f;
    // All three vertices have horizontal radius 1 (the base uses a 3-4-5 triangle).
    // Scaling the camera transform therefore gives constant fog over the whole triangle,
    // allowing an independent numerical pixel check rather than just GPU/reference agreement.
    const float positions[]{-.6f, -.6f, .8f, .6f, -.6f, .8f, 0.f, .6f, 1.f};
    const std::uint32_t indices[]{2, 1, 0};
    const auto source = cc::geometry::register_resource(
        positions, 3, nullptr, 0, {{3, indices, nullptr, nullptr, false, true}});
    cc::geometry::Material material;
    material.color = 0xff000000;
    constexpr float fractions[]{.4f, .7f, .95f, 1.f};
    constexpr float mission_density[]{288.f / 718.f, 528.f / 718.f, 1.f, 1.f};
    constexpr float edge_at_95[]{.6f, .6f, 7.f / 15.f, .2f, 0.f};
    std::vector<std::uint32_t> gpu_pixels;
    for (bool cpu_reference : {false, true}) {
        sdlfe::CoreCriticalAssets options;
        options.geometry = cpu_reference ? "cpu-reference" : "partial";
        auto renderer = make_check_renderer(window, backend, {}, options);
        renderer->set_viewport(0, 0, 32, 32);
        std::size_t pixel_sample = 0;
        for (bool altitude_band : {false, true}) {
            for (bool mission_on : {false, true}) {
                zmod::fog() = {};
                zmod::fog_set_on(mission_on);
                zmod::fog_set_linear(1);
                zmod::fog_set_near(32.f);
                zmod::fog_set_far(750.f);
                zmod::fog_set_alt_low(altitude_band ? 80.f : 1000.f);
                zmod::fog_set_alt_high(altitude_band ? 100.f : 1001.f);
                for (std::size_t option_index = 0;
                     option_index < std::size(zcls::kViewDistanceOptions); ++option_index) {
                    const float view_distance =
                        float(zcls::kViewDistanceOptions[option_index].view_distance);
                    zmod::ScopedRenderFog scope(800.f, view_distance);
                    const auto &render = zmod::render_fog();
                    const auto edge = zmod::render_fog_edge();
                    cc::geometry::Fog fog;
                    fog.enabled = mission_on;
                    fog.color = {1, 1, 1};
                    fog.near_range = render.near_range;
                    fog.inverse_range = render.inv_range;
                    fog.low_altitude = render.alt_low;
                    fog.inverse_altitude = render.inv_alt;
                    fog.edge_start = edge.start;
                    fog.edge_inverse_range = edge.inverse_range;
                    for (std::size_t sample = 0; sample < std::size(fractions); ++sample) {
                        const float distance = view_distance * fractions[sample];
                        const float expected_edge = sample == 3 ? 1.f :
                            (sample == 2 ? edge_at_95[option_index] : 0.f);
                        for (float height : {1.f, 500.f}) {
                            const float mission = mission_on && (!altitude_band || height < 80.f)
                                                      ? mission_density[sample] : 0.f;
                            const float expected = 1.f - (1.f - mission) * (1.f - expected_edge);
                            const float vertex[]{0.f, height, distance};
                            require(std::abs(zmod::fog_at(vertex) - expected) < 2e-6f &&
                                        std::abs(cc::geometry::fog_amount(fog, distance, height) -
                                                 expected) < 2e-6f,
                                    "CPU/reference distance fog differs from the numerical fixture");
                            std::array<float, 12> camera{distance, 0, 0, 0, distance, 0,
                                                         0, 0, distance, 0, 0, 0};
                            std::array<float, 12> world{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, height, 0};
                            platform::ModelDrawContext context;
                            context.model_to_camera = camera.data();
                            context.model_to_world = world.data();
                            context.ordinary = true;
                            context.near_z = context.clip_near = 1;
                            context.far_z = view_distance + 1;
                            context.fx_near = context.fy_near = 16;
                            context.cx = context.cy = 16;
                            renderer->begin_scene();
                            // Magenta makes a missing/culled black triangle fail at amount zero.
                            renderer->clear(true, 255, 0, 255);
                            require(renderer->submit_model_geometry(source, context, {material}, fog) ==
                                        cc::geometry::Submission::submitted,
                                    "Distance fog geometry was not submitted");
                            renderer->end_scene();
                            std::vector<std::uint32_t> pixels;
                            int width{}, height_pixels{};
                            require(renderer->read_back(&pixels, &width, &height_pixels) &&
                                        width == 32 && height_pixels == 32,
                                    "Distance fog readback extent changed");
                            const auto pixel = pixels[16 * 32 + 16];
                            for (unsigned shift : {0U, 8U, 16U})
                                require(std::abs(float((pixel >> shift) & 255) - expected * 255.f) <= 8.f,
                                        "GPU/reference fog amount differs beyond RGB565 precision");
                            if (!cpu_reference)
                                gpu_pixels.push_back(pixel);
                            else {
                                for (unsigned shift : {0U, 8U, 16U})
                                    require(std::abs(int((pixel >> shift) & 255) -
                                                     int((gpu_pixels.at(pixel_sample) >> shift) & 255)) <= 8,
                                            "GPU/reference distance fog pixel mismatch");
                            }
                            ++pixel_sample;
                        }
                    }
                }
            }
        }
        require(pixel_sample == 160, "Distance fog fixture lost a scenario");
        // Unequal radii and depths expose endpoint clamping: the old edge factors
        // are 0/0/1, giving about half fog where the triangle reaches z == 3200.
        const float crossing_positions[]{-500, -100, 3000, 500, -100, 3000, 0, 100, 3400};
        const auto crossing = cc::geometry::register_resource(
            crossing_positions, 3, nullptr, 0, {{3, indices, nullptr, nullptr, false, true}});
        std::array<float, 12> camera{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        std::array<float, 12> world{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 500, 0};
        zmod::fog() = {};
        zmod::ScopedRenderFog scope(800, 3200);
        cc::geometry::Fog edge;
        edge.color = {1, 1, 1};
        edge.edge_start = 3050;
        edge.edge_inverse_range = 1.f / 150.f;
        std::vector<cc::geometry::ReferenceVertex> triangle(3);
        for (unsigned index = 0; index < 3; ++index) {
            auto &vertex = triangle[index];
            std::copy_n(crossing_positions + index * 3, 3, vertex.camera.begin());
            vertex.fog = cc::geometry::fog_factors(
                edge, std::hypot(vertex.camera[0], vertex.camera[2]), vertex.camera[1] + 500);
        }
        const auto clipped = cc::geometry::clip_reference(triangle, 3200, false);
        unsigned cut_vertices = 0;
        for (const auto &vertex : clipped) {
            if (vertex.camera[2] != 3200) continue;
            require(cc::geometry::fog_amount(vertex.fog) == 1.f &&
                        zmod::fog_at(vertex.camera.data()) == 1.f,
                    "Crossing GPU-reference/CPU cut vertices retained visibility");
            ++cut_vertices;
        }
        require(cut_vertices == 2, "Crossing fog fixture lost its cut vertices");
        platform::ModelDrawContext context;
        context.model_to_camera = camera.data();
        context.model_to_world = world.data();
        context.ordinary = true;
        context.near_z = context.clip_near = 1;
        context.far_z = 3200;
        context.fx_near = 64;
        // Magnify the y direction so row 15 is just inside the clipped edge.
        context.fy_near = 3200;
        context.cx = context.cy = 16;
        renderer->begin_scene();
        renderer->clear(true, 255, 0, 255);
        require(renderer->submit_model_geometry(crossing, context, {material}, edge) ==
                    cc::geometry::Submission::submitted,
                "Crossing fog geometry was not submitted");
        renderer->end_scene();
        std::vector<std::uint32_t> pixels;
        int width{}, height{};
        require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32,
                "Crossing fog readback extent changed");
        for (unsigned shift : {0U, 8U, 16U})
            require(((pixels[15 * 32 + 16] >> shift) & 255) >= 247,
                    "Crossing GPU/reference triangle exposed the far cut");

        // The far cut must not spread fog into the interior before the edge band.
        // On the centreline y = (z - 2200) / 1200. This projection puts z == 2100
        // at pixel (16, 16); packed endpoint visibility incorrectly fogs that pixel.
        const float interior_positions[]{-1, -1, 1000, 1, -1, 1000, 0, 1, 3400};
        const auto interior = cc::geometry::register_resource(
            interior_positions, 3, nullptr, 0, {{3, indices, nullptr, nullptr, false, true}});
        context.fx_near = context.fy_near = 16000;
        context.cx = 16.5f;
        context.cy = 16.5f + 16000.f / 25200.f;
        require(cc::geometry::fog_amount(edge, 2100.f, 500.f - 1.f / 12.f) == 0.f,
                "Interior fog fixture is not before the edge band");
        renderer->begin_scene();
        renderer->clear(true, 255, 0, 255);
        require(renderer->submit_model_geometry(interior, context, {material}, edge) ==
                    cc::geometry::Submission::submitted,
                "Interior fog geometry was not submitted");
        // A second, identical raw-fog draw right after the first (the case draw coalescing looks
        // at): the scene must still submit and read back, with the same black interior pixel.
        require(renderer->submit_model_geometry(interior, context, {material}, edge) ==
                    cc::geometry::Submission::submitted,
                "Second consecutive raw-fog geometry was not submitted");
        renderer->end_scene();
        require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32,
                "Interior fog readback extent changed");
        require((pixels[16 * 32 + 16] & 0xffffffU) == 0,
                "GPU/reference interior pixel acquired fog before the edge band");
    }
    zmod::fog() = saved_fog;
    zmod::fog_calc() = saved_calc;
}

void check_strict_geometry(SDL_Window *window, sdlfe::RendererBackend backend) {
    using Reason = cc::geometry::CpuReason;
    sdlfe::CoreCriticalAssets options;
    options.geometry = "gpu";
    auto renderer = make_check_renderer(window, backend, {}, options);
    renderer->set_viewport(0, 0, 32, 32);
    renderer->begin_scene();
    renderer->clear(true, 0, 0, 0);
    // A failed target admission enters the same native-draw suppression path
    // as a prepared replacement. Restore target availability before drawing so
    // only the suppression flag can exclude the strict-mode CPU submission.
    cc_mw3_re::testing::set_mission_targets_unusable_for_test(*renderer, true);
    renderer->begin_model_draw({});
    cc_mw3_re::testing::set_mission_targets_unusable_for_test(*renderer, false);
    platform::DrawState suppressed_state;
    quad(*renderer, 4, 28, .5f, 0xffff0000, suppressed_state);
    const auto suppressed_stats = renderer->geometry_statistics();
    require(suppressed_stats.cpu_draw_calls == 0 &&
                suppressed_stats.cpu_census.total_draws == 0,
            "Suppressed native draw was counted or aborted in strict mode");
    renderer->end_model_draw();
    for (bool overlay : {false, true}) {
        platform::DrawState state;
        state.depth_always = overlay;
        std::string message;
        try {
            quad(*renderer, 4, 28, .5f, 0xffff0000, state);
        } catch (const std::runtime_error &error) {
            message = error.what();
        }
        const std::string_view expected_reason =
            overlay ? "reason=unlabelled-overlay" : "reason=unlabelled-tl-draw";
        require(std::string_view(message).find("Strict GPU geometry: CPU 3D draw") == 0 &&
                    message.find(expected_reason) != std::string::npos,
                "Strict mode silently admitted CPU geometry or omitted exact draw reason");
    }
    {
        platform::DrawState rain;
        rain.effect_sprite.kind = platform::EffectSpriteKind::Rain;
        std::string message;
        try {
            quad(*renderer, 4, 28, .5f, 0xffff0000, rain);
        } catch (const std::runtime_error &error) {
            message = error.what();
        }
        require(message.find("reason=weather-rain") != std::string::npos,
                "Strict mode did not name weather-rain on CPU rain draw");
    }
    {
        platform::DrawState flare;
        flare.flare_diagnostic.slot = 0;
        std::string message;
        try {
            quad(*renderer, 4, 28, .5f, 0xffff0000, flare);
        } catch (const std::runtime_error &error) {
            message = error.what();
        }
        require(message.find("reason=lens-flare") != std::string::npos,
                "Strict mode did not name lens-flare on CPU flare draw");
    }
    platform::DrawState hud;
    hud.sharp = hud.depth_always = true;
    hud.depth_write = false;
    quad(*renderer, 4, 28, 0, 0xff00ff00, hud);
    renderer->end_scene();
    std::vector<std::uint32_t> pixels;
    int width{}, height{};
    require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32 &&
                pixels[16 * 32 + 16] == 0xff00ff00,
            "Strict mode lost the permitted output-resolution HUD");
    const auto strict_stats = renderer->geometry_statistics();
    require(strict_stats.cpu_draw_calls == 4 &&
                strict_stats.cpu_census.total_draws == 4 &&
                strict_stats.cpu_census.at(Reason::unlabelled_tl_draw).draws == 1 &&
                strict_stats.cpu_census.at(Reason::unlabelled_overlay).draws == 1 &&
                strict_stats.cpu_census.at(Reason::weather_rain).draws == 1 &&
                strict_stats.cpu_census.at(Reason::lens_flare).draws == 1,
            "Strict residual CPU draw attempts did not reconcile per reason");

    // Partial-mode CPU 3D census across effects, flares, points, unlabelled, and
    // prepared mixed-bone CPU deformation (plus strict rejection of prepared deformation).
    auto make_deformed_fixture = [](zcls::Node &node,
                                    platform::prepared::Batch &batch,
                                    platform::prepared::Image &image,
                                    cc_mw3_re::PreparedBatchDraw &draw,
                                    platform::ModelDrawContext &context,
                                    std::array<float, 12> &matrix) {
        std::memset(node.raw, 0, sizeof(node.raw));
        std::strncpy(reinterpret_cast<char *>(node.raw), "deform_mech", 0x23);
        node.serial = 77;
        batch = {};
        batch.color = 0xffffffff;
        batch.vertices = {
            {-1.f, -1.f, 3.f, 0.f, 0.f, -1.f, 0.f, 0.f},
            {1.f, -1.f, 3.f, 0.f, 0.f, -1.f, 1.f, 0.f},
            {0.f, 1.f, 3.f, 0.f, 0.f, -1.f, 0.5f, 1.f},
        };
        image = {};
        image.width = 2;
        image.height = 2;
        image.pixels.assign(4, 0xffff);
        draw = {};
        draw.batch = &batch;
        draw.texture = &image;
        draw.camera = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        draw.world = draw.camera;
        draw.deformed = batch.vertices;
        // Empty donor_bones forces the mixed-bone CPU deformation fallback in emit_prepared.
        draw.donor_bones.clear();
        matrix = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        context = {};
        context.node = &node;
        context.model_to_camera = matrix.data();
        context.model_to_world = matrix.data();
        context.ordinary = true;
        context.near_z = context.clip_near = 1.f;
        context.far_z = 10.f;
        context.fx_near = context.fy_near = 16.f;
        context.cx = context.cy = 16.f;
    };
    {
        sdlfe::CoreCriticalAssets partial_options;
        partial_options.geometry = "partial";
        auto partial = make_check_renderer(window, backend, {}, partial_options);
        partial->set_viewport(0, 0, 32, 32);
        partial->begin_scene();
        partial->clear(true, 0, 0, 0);
        zcls::Node node{};
        platform::prepared::Batch batch{};
        platform::prepared::Image image{};
        cc_mw3_re::PreparedBatchDraw deformed{};
        platform::ModelDrawContext context{};
        std::array<float, 12> matrix{};
        make_deformed_fixture(node, batch, image, deformed, context, matrix);
        const platform::CpuModelIdentity identity{
            reinterpret_cast<std::uintptr_t>(&node), node.serial, 0};
        // A previous invocation at this address may have returned before any
        // late callback (point models and strict refusal are examples).
        partial->note_cpu_model_geometry(Reason::point_model, node.name(), identity);
        cc_mw3_re::testing::emit_prepared_for_test(*partial, deformed, context, 3);
        auto snapshot = partial->geometry_statistics();
        require(snapshot.cpu_census.at(Reason::point_model).models == 1 &&
                    snapshot.cpu_census.at(Reason::prepared_cpu_deformation).models == 1 &&
                    snapshot.cpu_census.at(Reason::prepared_cpu_deformation).draws == 3 &&
                    snapshot.unsupported_models == 2 && snapshot.cpu_draw_calls == 3,
                "Prepared multi-batch draw lost a model after prior point refusal at same address");
        // Each new call has fresh batch deduplication, including a reused node.
        cc_mw3_re::testing::emit_prepared_for_test(*partial, deformed, context, 2);
        snapshot = partial->geometry_statistics();
        require(snapshot.cpu_census.at(Reason::prepared_cpu_deformation).models == 2 &&
                    snapshot.cpu_census.at(Reason::prepared_cpu_deformation).draws == 5,
                "Prepared fallback deduplication escaped a single model invocation");
        for (auto reason : {Reason::prepared_binding_deferred, Reason::model_lights}) {
            const auto name_id = partial->note_cpu_model_geometry(reason, node.name(), identity);
            context.cpu_diagnostic = {reason, name_id};
            cc_mw3_re::testing::emit_prepared_for_test(*partial, deformed, context, 3);
            snapshot = partial->geometry_statistics();
            const auto &entry = snapshot.cpu_census.at(reason);
            require(entry.models == 1 && entry.draws == 3 && entry.top_names.size() == 1 &&
                        entry.top_names[0].name == "deform_mech" &&
                        entry.top_names[0].models == 1 && entry.top_names[0].draws == 3,
                    "Late prepared CPU fallback split its first refusal model and draws");
        }
        const auto counted_name = partial->note_cpu_model_geometry(
            Reason::material_alpha, nullptr, {0x1234, 1, 0x5678});
        platform::DrawState state;
        state.cpu_diagnostic = {Reason::material_alpha, counted_name};
        quad(*partial, 4, 28, .5f, 0xffffffff, state);
        snapshot = partial->geometry_statistics();
        const auto &unnamed = snapshot.cpu_census.at(Reason::material_alpha);
        require(unnamed.models == 1 && unnamed.draws == 1 && unnamed.top_names.size() == 1 &&
                    unnamed.top_names[0].name == "(unnamed)" &&
                    unnamed.top_names[0].models == 1 && unnamed.top_names[0].draws == 1,
                "Real renderer split unnamed model count and draw across two names");
        state.cpu_diagnostic = {Reason::model_lights, context.cpu_diagnostic.name_id};
        state.effect_sprite.kind = platform::EffectSpriteKind::Rain;
        quad(*partial, 4, 28, .5f, 0xffffffff, state);
        state.effect_sprite = {};
        state.flare_diagnostic.slot = 0;
        quad(*partial, 4, 28, .5f, 0xffffffff, state);
        snapshot = partial->geometry_statistics();
        require(snapshot.cpu_census.at(Reason::weather_rain).top_names[0].name == "weather-rain" &&
                    snapshot.cpu_census.at(Reason::lens_flare).top_names[0].name == "lens-flare",
                "Real renderer attributed overriding effect or flare to the outer model");
        require(snapshot.unsupported_models == snapshot.cpu_census.total_models &&
                    snapshot.cpu_draw_calls == snapshot.cpu_census.total_draws,
                "Prepared fallback regression totals did not reconcile");
        partial->end_scene();
    }
    {
        zcls::Node deform_node{};
        platform::prepared::Batch batch{};
        platform::prepared::Image image{};
        cc_mw3_re::PreparedBatchDraw deformed{};
        platform::ModelDrawContext ctx{};
        std::array<float, 12> mat{};
        make_deformed_fixture(deform_node, batch, image, deformed, ctx, mat);
        renderer->begin_scene();
        std::string message;
        try {
            cc_mw3_re::testing::emit_prepared_for_test(*renderer, deformed, ctx);
        } catch (const std::runtime_error &error) {
            message = error.what();
        }
        renderer->end_scene();
        require(message.find("reason=prepared-cpu-deformation") != std::string::npos &&
                    message.find("name=deform_mech") != std::string::npos,
                "Strict mode did not name prepared-cpu-deformation and node name");
    }
    {
        sdlfe::CoreCriticalAssets partial_opts;
        partial_opts.geometry = "partial";
        auto partial = make_check_renderer(window, backend, {}, partial_opts);
        partial->set_viewport(0, 0, 32, 32);
        partial->begin_scene();
        partial->clear(true, 0, 0, 0);

        const auto intern_requests = partial->geometry_statistics().cpu_census.name_intern_requests;
        require(partial->submit_model_geometry(nullptr, {}, {}, {}) ==
                    cc::geometry::Submission::unsupported &&
                    partial->last_model_submission_refusal() == Reason::backend_invalid_context,
                "Invalid backend model context lost its refusal reason");

        platform::DrawState st{};
        st.effect_sprite.kind = platform::EffectSpriteKind::MissileExhaust;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        st = {};
        st.effect_sprite.kind = platform::EffectSpriteKind::MissileTrail;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        st = {};
        st.effect_sprite.kind = platform::EffectSpriteKind::Rain;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        for (auto kind : {platform::EffectSpriteKind::BlastFire,
                          platform::EffectSpriteKind::BlastSmoke,
                          platform::EffectSpriteKind::BlastSheet}) {
            st.effect_sprite.kind = kind;
            quad(*partial, 4, 28, .5f, 0xffff0000, st);
        }
        st = {};
        st.blend = true;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        st = {};
        st.cpu_diagnostic.reason = Reason::particle_sprite;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        st = {};
        st.flare_diagnostic.slot = 1;
        quad(*partial, 4, 28, .5f, 0xffff0000, st);
        st = {};
        const platform::TLVertex pt{16.f, 16.f, .5f, .5f, 0xffffffff, 0xff000000, 0, 0};
        partial->draw(platform::Primitive::kPoints, &pt, 1, st);
        // 2D sharp draw must stay excluded from CPU 3D census.
        quad(*partial, 4, 28, 0.f, 0xff00ff00, hud);
        require(partial->geometry_statistics().cpu_census.name_intern_requests == intern_requests,
                "CPU effect draws performed name collection in the hot path");

        zcls::Node deform_node{};
        platform::prepared::Batch batch{};
        platform::prepared::Image image{};
        cc_mw3_re::PreparedBatchDraw deformed{};
        platform::ModelDrawContext ctx{};
        std::array<float, 12> mat{};
        make_deformed_fixture(deform_node, batch, image, deformed, ctx, mat);
        cc_mw3_re::testing::emit_prepared_for_test(*partial, deformed, ctx);
        partial->end_scene();

        const auto stats = partial->geometry_statistics();
        std::uint64_t sum_models = 0, sum_draws = 0;
        for (const auto &entry : stats.cpu_census.reasons) {
            sum_models += entry.models;
            sum_draws += entry.draws;
        }
        require(stats.cpu_draw_calls == 11 && stats.cpu_census.total_draws == 11 &&
                    sum_draws == stats.cpu_draw_calls &&
                    stats.unsupported_models == 1 && stats.cpu_census.total_models == 1 &&
                    sum_models == stats.unsupported_models &&
                    stats.cpu_census.at(Reason::effect_missile_exhaust).draws == 1 &&
                    stats.cpu_census.at(Reason::effect_missile_trail).draws == 1 &&
                    stats.cpu_census.at(Reason::weather_rain).draws == 1 &&
                    stats.cpu_census.at(Reason::effect_blast_fire).draws == 1 &&
                    stats.cpu_census.at(Reason::effect_blast_smoke).draws == 1 &&
                    stats.cpu_census.at(Reason::effect_blast_sheet).draws == 1 &&
                    stats.cpu_census.at(Reason::unlabelled_transparent).draws == 1 &&
                    stats.cpu_census.at(Reason::particle_sprite).draws == 1 &&
                    stats.cpu_census.at(Reason::particle_sprite).top_names[0].name ==
                        "particle-sprite" &&
                    stats.cpu_census.at(Reason::lens_flare).draws == 1 &&
                    stats.cpu_census.at(Reason::unlabelled_points).draws == 1 &&
                    stats.cpu_census.at(Reason::prepared_cpu_deformation).models == 1 &&
                    stats.cpu_census.at(Reason::prepared_cpu_deformation).draws == 1 &&
                    !stats.cpu_census.at(Reason::prepared_cpu_deformation).top_names.empty() &&
                    stats.cpu_census.at(Reason::prepared_cpu_deformation).top_names[0].name ==
                        "deform_mech",
                "Partial-mode CPU geometry census failed to attribute or reconcile draws");
        // Eleven observed families exceed MW3_LOG's ten-repeat allowance.
        // Capture the real destructor output: checking only the snapshot would
        // miss a logger silently dropping the last family from a live census.
        const auto summary_path = std::filesystem::temp_directory_path() /
            ("mw3-cpu-summary-" + std::to_string(SDL_GetPerformanceCounter()) + ".txt");
        struct SummaryFileScope {
            std::filesystem::path path;
            ~SummaryFileScope() noexcept {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
            }
        } summary_file{summary_path};
        std::string summary;
        {
            check::CommandCapture capture(stdout, summary_path);
            partial.reset();
            summary = capture.text();
        }
        require(summary.find("Geometry CPU census") != std::string::npos,
                "CPU geometry summary header was repeat-suppressed");
        unsigned observed = 0;
        for (const auto &entry : stats.cpu_census.reasons) {
            if (!entry.models && !entry.draws)
                continue;
            ++observed;
            const std::string row =
                std::string("[CPU_GEOMETRY] reason=") +
                cc::geometry::cpu_reason_name(entry.reason) + " models=" +
                std::to_string(entry.models) + " draws=" + std::to_string(entry.draws);
            require(summary.find(row) != std::string::npos,
                    "CPU geometry summary omitted an observed family after ten rows");
        }
        require(observed > 10, "CPU geometry summary fixture no longer exceeds the log limit");
    }
    {
        sdlfe::CoreCriticalAssets legacy_opts;
        legacy_opts.geometry = "legacy";
        auto legacy = make_check_renderer(window, backend, {}, legacy_opts);
        legacy->set_viewport(0, 0, 32, 32);
        legacy->begin_scene();
        legacy->clear(true, 0, 0, 0);
        platform::DrawState st{};
        quad(*legacy, 4, 28, .5f, 0xffff0000, st);
        legacy->end_scene();
        const auto stats = legacy->geometry_statistics();
        require(stats.cpu_draw_calls == 0 && stats.unsupported_models == 0 &&
                    stats.cpu_census.total_draws == 0 && stats.cpu_census.total_models == 0 &&
                    stats.cpu_census.interned_names == 0,
                "Legacy off path recorded CPU geometry census entries");
    }
}

std::vector<std::vector<std::uint32_t>> check_native_geometry(SDL_Window *window,
                                                              sdlfe::RendererBackend backend,
                                                              bool cpu_reference = false) {
    sdlfe::CoreCriticalAssets options;
    options.geometry = cpu_reference ? "cpu-reference" : "partial";
    auto renderer = make_check_renderer(window, backend, {}, options);
    renderer->set_viewport(0, 0, 32, 32);
    std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    platform::ModelDrawContext context;
    context.model_to_camera = context.model_to_world = matrix.data();
    context.ordinary = true;
    context.near_z = context.clip_near = 1;
    context.far_z = 10;
    context.fx_near = context.fy_near = 16;
    context.cx = context.cy = 16;
    float positions[]{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    std::uint32_t indices[]{2, 1, 0};
    bool two_sided = false;
    if (!cpu_reference) {
        // Register the real live model during loading, then reuse its exact
        // owned resource on the first visible native draw.
        zmod::Material native_material{};
        native_material.alpha = 255;
        zmod::Polygon native_polygon{};
        native_polygon.flags = 3;
        native_polygon.vertex_indices = indices;
        native_polygon.material = &native_material;
        zmod::Model native_model{};
        native_model.vertices = positions;
        native_model.polygons = &native_polygon;
        const std::uint32_t vertex_count = 3, polygon_count = 1;
        std::memcpy(native_model.header + 0x14, &vertex_count, sizeof vertex_count);
        std::memcpy(native_model.header + 0x10, &polygon_count, sizeof polygon_count);
        std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> native_node(
            zcls::object3d_create(), zcls::tree_destroy);
        require(bool(native_node), "Cannot allocate native warmup fixture node");
        native_node->model = &native_model;
        struct NativeModelBinding {
            zcls::Node *node;
            ~NativeModelBinding() { node->model = nullptr; }
        } native_binding{native_node.get()};
        auto warmed_renderer = make_check_renderer(window, backend, {}, options);
        warmed_renderer->set_viewport(0, 0, 32, 32);
        warmed_renderer->mission_changed({});
        require(native_model.render_geometry &&
                    warmed_renderer->asset_statistics().geometry_uploads == 1,
                "Native model was not registered and uploaded during loading");
        warmed_renderer->begin_scene();
        warmed_renderer->end_scene();
        require(warmed_renderer->asset_statistics().geometry_uploads == 1,
                "First world boundary duplicated native geometry upload");
        cc::geometry::Material warmed_material;
        warmed_material.color = 0xffff0000;
        warmed_renderer->clear(true, 0, 0, 0);
        warmed_renderer->begin_scene();
        const auto prune_passes =
            warmed_renderer->asset_statistics().native_geometry_prune_passes;
        require(warmed_renderer->submit_model_geometry(
                    native_model.render_geometry, context, {warmed_material}, {}) ==
                    cc::geometry::Submission::submitted,
                "Warmed native model did not reach the normal draw path");
        require(warmed_renderer->asset_statistics().native_geometry_prune_passes ==
                    prune_passes,
                "Native geometry cache hit repeated full expiry scan");
        warmed_renderer->end_scene();
        std::vector<std::uint32_t> warmed_pixels;
        int warmed_width{}, warmed_height{};
        require(warmed_renderer->read_back(
                    &warmed_pixels, &warmed_width, &warmed_height) &&
                    warmed_width == 32 && warmed_height == 32 &&
                    warmed_renderer->asset_statistics().gpu_model_draws > 0 &&
                    warmed_renderer->asset_statistics().geometry_uploads == 1,
                "First native draw did not reuse its warmed immutable buffer");
        const auto original_identity = native_model.render_geometry->identity;
        native_model.invalidate_render_geometry();
        warmed_renderer->mission_changed({});
        warmed_renderer->begin_scene();
        warmed_renderer->end_scene();
        require(native_model.render_geometry &&
                    native_model.render_geometry->identity != original_identity &&
                    warmed_renderer->asset_statistics().geometry_uploads == 2,
                "Native model invalidation did not refresh load-time geometry");
        zmod::Material replacement_material = native_material;
        native_polygon.material = &replacement_material;
        warmed_renderer->mission_changed({});
        warmed_renderer->begin_scene();
        warmed_renderer->end_scene();
        require(native_model.render_materials.size() == 1 &&
                    native_model.render_materials[0] == &replacement_material &&
                    warmed_renderer->asset_statistics().geometry_uploads == 3,
                "Native material identity change reused stale registered geometry");
        require(warmed_renderer->asset_statistics().native_geometry_cache_entries > 0,
                "Native cleanup fixture retained no cached geometry");
        native_model.invalidate_render_geometry();
        native_node->model = nullptr;
        warmed_renderer->begin_scene();
        warmed_renderer->end_scene();
        require(warmed_renderer->asset_statistics().native_geometry_cache_entries == 0,
                "Expired native geometry survived scene-boundary cleanup");
    }
    const auto make = [&] {
        return cc::geometry::register_resource(positions, 3, nullptr, 0,
                                               {{3, indices, nullptr, nullptr, false, two_sided}});
    };
    auto source = make();
    cc::geometry::Material material;
    material.color = 0xffff0000;
    for (float weight : {-.1f, std::numeric_limits<float>::quiet_NaN(),
                         std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity(), 1.1f}) {
        context.damage_tint_weight = weight;
        bool rejected = false;
        try {
            renderer->submit_model_geometry(source, context, {material}, {});
        } catch (const std::runtime_error &error) {
            rejected = std::string_view(error.what()) == "Model has an invalid native tint weight";
        }
        require(rejected, "Native geometry adapter accepted an invalid tint weight");
    }
    for (float channel : {-.1f, std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity(), 1.1f}) {
        context.damage_tint_rgb[1] = channel;
        bool rejected = false;
        try {
            renderer->submit_model_geometry(source, context, {material}, {});
        } catch (const std::runtime_error &error) {
            rejected = std::string_view(error.what()) == "Model has an invalid native tint color";
        }
        require(rejected, "Native geometry adapter accepted an invalid tint color");
    }
    context.damage_tint_rgb[1] = 0.f;
    context.damage_tint_weight = 0.f;
    const auto frame = [&](const cc::geometry::Fog &fog = cc::geometry::Fog{}) {
        renderer->begin_scene();
        renderer->clear(true, 0, 0, 0);
        require(renderer->submit_model_geometry(source, context, {material}, fog) ==
                    cc::geometry::Submission::submitted,
                "Authored native geometry rejected");
        renderer->end_scene();
        std::vector<std::uint32_t> pixels;
        int width{}, height{};
        require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32,
                "Native geometry readback changed dimensions");
        return pixels;
    };
    const auto first = frame();
    require(std::count_if(first.begin(), first.end(),
                          [](auto p) { return (p & 0x00ff0000) > 0x00800000; }) > 10,
            "Indexed native GPU geometry produced no red pixels");
    material.color = 0xffffffff;
    const auto untinted_white = frame();
    context.damage_tint_rgb[0] = 0.f;
    context.damage_tint_rgb[1] = 1.f;
    context.damage_tint_rgb[2] = 0.f;
    context.damage_tint_weight = .3f;
    const auto green_tint = frame();
    context.damage_tint_rgb[0] = 1.f;
    context.damage_tint_rgb[1] = 0.f;
    const auto red_tint = frame();
    unsigned green_witnesses = 0;
    for (std::size_t index = 0; index < untinted_white.size(); ++index) {
        if (!(untinted_white[index] & 0x00ffffff))
            continue;
        require(green_tint[index] != untinted_white[index] &&
                    green_tint[index] != red_tint[index],
                "Green tint did not differ from untinted and red tint pixels");
        require(((green_tint[index] >> 8) & 255) > ((green_tint[index] >> 16) & 255),
                "Green tint pixel did not retain green greater than red");
        ++green_witnesses;
    }
    require(green_witnesses > 10, "Green tint rendered no useful geometry witness");
    context.damage_tint_weight = 0.f;
    context.damage_tint_rgb[0] = context.damage_tint_rgb[1] = 0.f;
    material.color = 0xffff0000;
    require(frame() == first &&
                renderer->asset_statistics().geometry_uploads == (cpu_reference ? 0 : 1),
            "Immutable native geometry changed or reuploaded every frame");
    matrix[9] = .75f;
    const auto moved = frame();
    require(moved != first &&
                renderer->asset_statistics().geometry_uploads == (cpu_reference ? 0 : 1),
            "GPU instance transform was ignored or rebuilt vertices");
    matrix[9] = 0;
    cc::geometry::Fog fog;
    fog.enabled = true;
    fog.inverse_range = 1;
    fog.low_altitude = 10;
    fog.inverse_altitude = 1;
    fog.color = {0, 0, 1};
    const auto fogged = frame(fog);
    require(std::count_if(fogged.begin(), fogged.end(), [](auto p) { return (p & 255) > 128; }) >
                10,
            "Vertex fog was not evaluated on the GPU");
    positions[2] = .25f;
    source = make();
    const auto clipped = frame();
    require(std::count_if(clipped.begin(), clipped.end(),
                          [](auto p) { return (p & 0x00ff0000) > 0x00800000; }) > 0,
            "Near-plane crossing was dropped instead of GPU-clipped");
    context.clip_near = 4;
    const auto near_rejected = frame();
    require(std::none_of(near_rejected.begin(), near_rejected.end(),
                         [](auto p) { return (p & 0x00ffffff) != 0; }),
            "View near plane distinct from projection near scale was ignored");
    context.clip_near = 1;
    positions[2] = positions[5] = positions[8] = 20;
    source = make();
    const auto far = frame();
    require(std::none_of(far.begin(), far.end(), [](auto p) { return (p & 0x00ffffff) != 0; }),
            "Hardware far clipping was omitted");
    const auto statistics = renderer->geometry_statistics();
    require(statistics.submitted_models == 10 && !statistics.unsupported_models &&
                (cpu_reference ? renderer->asset_statistics().cpu_clipped_triangles > 0
                               : renderer->asset_statistics().cpu_clipped_triangles == 0),
            "Native indexed geometry used an unreported CPU route");
    if (!cpu_reference)
        require(renderer->asset_statistics().retired_geometry_buffers >= 2,
                "Expired native GPU resources were not retired after completion");
    renderer.reset();
    options.geometry_debug_normals = true;
    renderer = make_check_renderer(window, backend, {}, options);
    renderer->set_viewport(0, 0, 32, 32);
    positions[2] = positions[5] = positions[8] = 3;
    two_sided = true;
    source = make();
    const auto normal_debug = frame();
    require(normal_debug != first &&
                std::count_if(normal_debug.begin(), normal_debug.end(),
                              [](auto p) { return ((p >> 8) & 255) > 100; }) > 10,
            "GPU normal debug view was not evaluated");
    const auto front_normal = normal_debug[16 * 32 + 16];
    require(((front_normal >> 16) & 255) > 100 && ((front_normal >> 8) & 255) > 100 &&
                (front_normal & 255) < 10,
            "Two-sided front normal points away from the camera");
    std::swap(indices[0], indices[1]);
    source = make();
    const auto back_normal = frame();
    require(back_normal == normal_debug, "Two-sided back normal did not face the viewer");
    std::printf("Native %s transforms, fog and near/far clipping pass\n",
                cpu_reference ? "CPU reference" : "indexed GPU");
    return {first, moved, fogged, clipped, near_rejected, far, normal_debug, back_normal};
}
