#include "prepared_models.hpp"
#include "renderer/geometry/reference.hpp"
#include "command_capture.h"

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
    vk::WorldCameraInverse inverses;
    vk::ModelInstance model;
    model.sun_world = yaw_rows(30.f, {500.f, 0.f, 200.f});
    model.camera = mw34::tiled::compose_affine(world_to_camera, model.sun_world);
    for (bool recorded_world_to_camera : {false, true}) {
        model.world_to_camera = world_to_camera;
        model.has_world_to_camera = recorded_world_to_camera;
        const auto view = vk::model_camera_world(model, inverses);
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
    const auto mismatched = vk::model_camera_world(model, inverses);
    require(mismatched.has_value() && std::abs((*mismatched)[3] - eye[0]) < 1e-3f &&
                std::abs((*mismatched)[11] - eye[2]) < 1e-3f,
            "A mismatched recorded camera replaced the draw's own view");
    // A TL view built from the model keeps its projection, with the GPU model's
    // -0.5 pixel-centre offset taken back out.
    model.projection = {1.f, 400.f, 400.f, 479.5f, 359.5f, 1200.f};
    const auto tl_view = vk::model_tl_view(model, inverses);
    require(tl_view.has_value() && tl_view->projection[3] == 480.f &&
                tl_view->projection[4] == 360.f && tl_view->projection[1] == 400.f &&
                tl_view->projection[5] == 1200.f,
            "GPU model draw's TL view kept the model pixel-centre offset");
    // A kept inverse belongs to its own camera: one that comes in between, or that has no
    // inverse, changes nothing about the answer for the next.
    const auto other_camera = yaw_rows(10.f, {5.f, 5.f, 5.f});
    for (const auto &camera : {world_to_camera, other_camera, world_to_camera})
        require(inverses.of(camera) == mw34::tiled::inverse_affine(camera),
                "A model draw was given the inverse of another camera");
    int refusals = 0;
    for (int request = 0; request < 2; ++request) {
        try {
            (void)inverses.of({});
        } catch (const std::invalid_argument &) {
            ++refusals;
        }
    }
    require(refusals == 2 && inverses.of(other_camera) == mw34::tiled::inverse_affine(other_camera),
            "A camera without an inverse was answered, or spoiled the next one");
    // render_scene works the sun out once and gives each draw its own normal rows.
    for (bool hemisphere : {false, true}) {
        mw34::sun::Settings settings;
        settings.hemisphere = hemisphere;
        auto shared_sun = mw34::sun::uniform({}, settings);
        shared_sun.normal = world_to_camera;
        const auto own_sun = mw34::sun::uniform(world_to_camera, settings);
        require(std::memcmp(&shared_sun, &own_sun, sizeof own_sun) == 0,
                "The sun of a scene depends on the draw it was worked out for");
    }
    model.camera = {};
    model.has_world_to_camera = false;
    require(!vk::model_camera_world(model, inverses).has_value(),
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

// Ground and buildings must get the player's texture filtering. Without it every
// pixel of distant ground picks one texel of the full-size picture and flickers.
void check_model_texture_filtering(SDL_Window *window, sdlfe::RendererBackend backend) {
    // Left half black, right half white. The square below fits one whole copy of
    // the picture into each pixel, so the exact average would be mid grey (127). Filtering
    // leans half a step to the sharper side (Renderer::sampler), which blends in the two
    // pixel copy of the picture: 159. An unfiltered read gives plain white (255).
    constexpr int texture_size = 64;
    std::vector<std::uint8_t> halves(texture_size * texture_size * 4, 255);
    for (int y = 0; y < texture_size; ++y)
        for (int x = 0; x < texture_size / 2; ++x)
            for (int channel = 0; channel < 3; ++channel)
                halves[std::size_t((y * texture_size + x) * 4 + channel)] = 0;
    const float positions[]{-1, -1, 2, 1, -1, 2, 1, 1, 2, -1, 1, 2};
    const std::uint32_t indices[]{3, 2, 1, 0};
    // The eighth keeps pixel centres off the black/white border, where even an
    // unfiltered read would blend to grey.
    constexpr float first = .125f, last = 16.125f;
    const float uv[]{first, first, last, first, last, last, first, last};
    const auto square = cc::geometry::register_resource(
        positions, 4, nullptr, 0, {{4, indices, nullptr, uv, false, true}});
    std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    platform::ModelDrawContext context;
    context.model_to_camera = context.model_to_world = matrix.data();
    context.ordinary = true;
    context.near_z = context.clip_near = 1;
    context.far_z = 10;
    context.fx_near = context.fy_near = 16;
    context.cx = context.cy = 16;
    for (const char *mode : {"partial", "cpu-reference"}) {
        for (const char *anisotropy : {"1", "16"}) {
            sdlfe::CoreCriticalQuality quality;
            quality.anisotropy = anisotropy;
            sdlfe::CoreCriticalAssets assets;
            assets.geometry = mode;
            auto renderer = make_check_renderer(window, backend, quality, assets);
            renderer->set_viewport(0, 0, 32, 32);
            renderer->begin_scene();
            renderer->clear(true, 0, 0, 255);
            cc::geometry::Material material;
            material.texture =
                renderer->create_texture(texture_size, texture_size, halves.data(), 0);
            require(renderer->submit_model_geometry(square, context, {material}, {}) ==
                        cc::geometry::Submission::submitted,
                    "Filtered model geometry was not submitted");
            renderer->end_scene();
            std::vector<std::uint32_t> pixels;
            int width{}, height{};
            require(renderer->read_back(&pixels, &width, &height) && width == 32 && height == 32,
                    "Filtered model readback extent changed");
            const auto green = (pixels[16 * 32 + 16] >> 8) & 255U;
            const bool filtering_on = std::string_view(anisotropy) != "1";
            const bool right_shade = filtering_on ? green >= 148 && green <= 170 : green >= 248;
            const std::string message = std::string("Model texture filtering is wrong: geometry=") +
                                        mode + " anisotropy=" + anisotropy +
                                        " green=" + std::to_string(green);
            require(right_shade, message.c_str());
            renderer->release_texture(material.texture);
        }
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

// Each scene start looks at only 64 entries of the native geometry cache. This uses more than
// two such slices to show that cleanup moves on to later entries and then starts again.
void check_geometry_cleanup_slices(SDL_Window *window, sdlfe::RendererBackend backend) {
    sdlfe::CoreCriticalAssets options;
    options.geometry = "partial";
    auto renderer = make_check_renderer(window, backend, {}, options);
    renderer->set_viewport(0, 0, 32, 32);
    const std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    platform::ModelDrawContext context;
    context.model_to_camera = context.model_to_world = matrix.data();
    context.ordinary = true;
    context.near_z = context.clip_near = 1;
    context.far_z = 10;
    context.fx_near = context.fy_near = 16;
    context.cx = context.cy = 16;
    const float positions[]{-1, -1, 3, 1, -1, 3, 0, 1, 3};
    const std::uint32_t indices[]{2, 1, 0};
    cc::geometry::Material material;
    material.color = 0xffff0000;

    constexpr std::size_t resource_count = 130;
    std::vector<std::shared_ptr<const cc::geometry::Resource>> resources;
    renderer->begin_scene();
    for (std::size_t index = 0; index < resource_count; ++index) {
        resources.push_back(cc::geometry::register_resource(
            positions, 3, nullptr, 0, {{3, indices, nullptr, nullptr, false, false}}));
        require(renderer->submit_model_geometry(resources.back(), context, {material}, {}) ==
                    cc::geometry::Submission::submitted,
                "Cleanup fixture geometry was rejected");
    }
    renderer->end_scene();
    renderer->drain(); // The drawn packet must not keep a resource alive.

    const auto cached_entries = [&] {
        return renderer->asset_statistics().native_geometry_cache_entries;
    };
    const auto run_one_cleanup_pass = [&] {
        constexpr std::size_t scenes = resource_count / 64 + 2;
        for (std::size_t scene = 0; scene < scenes; ++scene) {
            renderer->begin_scene();
            renderer->end_scene();
        }
    };
    require(cached_entries() == resource_count, "Cleanup fixture did not fill the cache");
    // Keys rise with each registration, so the last resource is in the last slice.
    resources.back().reset();
    run_one_cleanup_pass();
    require(cached_entries() == resource_count - 1,
            "Scene cleanup did not reach an expired entry in a later slice");
    resources.front().reset();
    run_one_cleanup_pass();
    require(cached_entries() == resource_count - 2,
            "Scene cleanup did not return to the first entries after the last");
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
    if (!cpu_reference) {
        auto growth_renderer = make_check_renderer(window, backend, {}, options);
        growth_renderer->set_viewport(0, 0, 32, 32);
        growth_renderer->begin_scene();
        const auto before = growth_renderer->geometry_statistics();
        auto storage = growth_renderer->scene_binding_statistics();
        unsigned draw_reallocations = 0, order_reallocations = 0;
        for (unsigned i = 0; i < 1024; ++i) {
            require(growth_renderer->submit_model_geometry(source, context, {material}, {}) ==
                        cc::geometry::Submission::submitted,
                    "Opaque repeated submission refused");
            const auto next = growth_renderer->scene_binding_statistics();
            draw_reallocations += next.draw_capacity != storage.draw_capacity;
            order_reallocations += next.order_capacity != storage.order_capacity;
            storage = next;
        }
        const auto after = growth_renderer->geometry_statistics();
        require(after.direct_model_draws == before.direct_model_draws + 1024 &&
                    after.staged_model_draws == before.staged_model_draws &&
                    draw_reallocations <= 24 && order_reallocations <= 24,
                "Opaque models staged draws or grew scene storage linearly");
        growth_renderer->end_scene();
        std::printf("Opaque direct path: 1024 submissions, %u/%u draw/order reallocations\n",
                    draw_reallocations, order_reallocations);
    }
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

// Inspect the exact module embedded in the renderer, not shader source spelling.
void check_screen_2d_spirv_contract(const uint32_t *words, size_t word_count) {
    require(word_count >= 5 && words[0] == 0x07230203, "Invalid screen-2D SPIR-V header");
    std::unordered_map<uint32_t, std::string> names;
    std::unordered_map<uint32_t, std::vector<uint32_t>> inputs, stores;
    std::unordered_map<uint32_t, uint32_t> operations;
    std::unordered_set<uint32_t> no_contraction;
    std::unordered_set<uint32_t> vertex_entries, rte32_entries;
    bool rte_capability = false, float_controls_extension = false;
    unsigned integer_products = 0;
    for (size_t i = 5; i < word_count;) {
        const uint32_t length = words[i] >> 16, op = words[i] & 65535;
        require(length > 0 && length <= word_count - i, "Malformed screen-2D SPIR-V");
        // Guard every operand before reading it, including variable-length strings.
        const auto operands = [&](unsigned minimum) {
            require(length >= minimum, "Truncated screen-2D SPIR-V operands");
        };
        const auto string_operand = [&](unsigned offset) {
            operands(offset + 1);
            const char *begin = reinterpret_cast<const char *>(words + i + offset);
            const char *end = static_cast<const char *>(
                std::memchr(begin, 0, (length - offset) * sizeof(uint32_t)));
            require(end != nullptr, "Unterminated screen-2D SPIR-V string");
            return std::string(begin, end);
        };
        if (op == 5) { // OpName (glslang retains names in these embedded modules).
            operands(3);
            names[words[i + 1]] = string_operand(2);
        }
        if (op == 10) // OpExtension
            float_controls_extension |= string_operand(1) == "SPV_KHR_float_controls";
        if (op == 11) // OpExtInstImport
            (void)string_operand(2);
        if (op == 15) { // OpEntryPoint
            (void)string_operand(3);
            if (words[i + 1] == 0) // Vertex execution model
                vertex_entries.insert(words[i + 2]);
        }
        if (op == 16) { // OpExecutionMode RoundingModeRTE, width 32
            operands(3);
            if (words[i + 2] == 4462) {
                require(length == 4, "Malformed screen-2D RoundingModeRTE");
                if (words[i + 3] == 32)
                    rte32_entries.insert(words[i + 1]);
            }
        }
        if (op == 17) { // OpCapability
            operands(2);
            rte_capability |= words[i + 1] == 4467;
        }
        if (op == 71) { // OpDecorate NoContraction
            operands(3);
            if (words[i + 2] == 42)
                no_contraction.insert(words[i + 1]);
        }
        if (op == 12) { // GLSL.std.450 Fma is opcode 50; no other ext set in this shader.
            operands(5);
            require(words[i + 4] != 50, "Screen-2D SPIR-V must not depend on Fma");
        }
        if (op == 151) { // OpUMulExtended: exact 24 x 24 -> 48-bit product.
            operands(5);
            ++integer_products;
        }
        if (op == 62) {
            operands(3);
            stores[words[i + 1]].push_back(words[i + 2]);
        }
        if (op == 61 || op == 79 || op == 80 || op == 81 || op == 127 ||
            op == 129 || op == 131 || op == 133 || op == 136 || (op >= 142 && op <= 148)) {
            operands(op == 79 ? 6 : (op == 61 || op == 80 || op == 127 ? 4 : 5));
            operations[words[i + 2]] = op;
            // CompositeExtract's indices are literals, not IDs.
            const size_t end = op == 81 ? i + 4 : (op == 79 ? i + 5 : i + length);
            inputs[words[i + 2]] = {words + i + 3, words + end};
        }
        i += length;
    }
    require(rte_capability && float_controls_extension && !vertex_entries.empty() &&
                std::all_of(vertex_entries.begin(), vertex_entries.end(),
                            [&](auto entry) { return rte32_entries.count(entry) != 0; }),
            "Screen-2D SPIR-V requires RoundingModeRTE 32 on every vertex entry point");
    require(integer_products > 0, "Screen-2D division lost its exact integer product");
    std::unordered_set<uint32_t> visited;
    unsigned checked = 0, roots = 0;
    const auto inspect = [&](auto &&self, uint32_t id) -> void {
        if (!visited.insert(id).second)
            return;
        const auto op = operations.find(id);
        if (op != operations.end() && (op->second == 129 || op->second == 131 || op->second == 133 ||
                                       (op->second >= 142 && op->second <= 148))) {
            require(no_contraction.count(id) != 0,
                    "Screen-2D position/clip arithmetic lost NoContraction");
            ++checked;
        }
        for (auto input : inputs[id])
            self(self, input);
        for (auto value : stores[id])
            self(self, value);
    };
    for (const auto &[id, name] : names) {
        if (name.starts_with("corePos") || name.starts_with("coreNeg") ||
            name.starts_with("outerPos") || name.starts_with("outerNeg") ||
            name.starts_with("pIn") || name.starts_with("pOut") ||
            name == "intersection" || name == "previousDistance" ||
            name == "currentDistance" || name == "denominator" || name == "numerator") {
            ++roots;
            inspect(inspect, id);
        }
    }
    require(roots >= 10 && checked >= 40, "Screen-2D precision inspection missed critical arithmetic");
    std::printf("Screen-2D SPIR-V: RoundingModeRTE 32; no Fma; %u exact integer products; %u NoContraction operations\n",
                integer_products, checked);
}

void check_screen_2d_arithmetic_contract(
    const uint32_t *words = screen_2d_vert_spv,
    size_t word_count = sizeof(screen_2d_vert_spv) / sizeof(screen_2d_vert_spv[0])) {
    check_screen_2d_spirv_contract(words, word_count);
    for (uint32_t opcode : {5u, 10u, 11u, 12u, 15u, 16u, 17u, 61u, 62u, 71u,
                            79u, 80u, 81u, 127u, 129u, 131u, 133u, 136u,
                            142u, 143u, 144u, 145u, 146u, 147u, 148u, 151u}) {
        const uint32_t malformed[]{0x07230203u, 0x10000u, 0, 1, 0, 0x10000u | opcode};
        std::string failure;
        try {
            check_screen_2d_spirv_contract(malformed, std::size(malformed));
        } catch (const std::runtime_error &error) {
            failure = error.what();
        }
        require(failure == "Truncated screen-2D SPIR-V operands",
                "Malformed instruction escaped screen-2D operand bounds check");
    }
    for (uint32_t opcode : {5u, 10u, 11u, 15u}) {
        const unsigned offset = opcode == 10 ? 1 : (opcode == 15 ? 3 : 2);
        std::vector<uint32_t> malformed{0x07230203u, 0x10000u, 0, 1, 0};
        malformed.resize(5 + offset + 1, 0xffffffffu);
        malformed[5] = ((offset + 1) << 16) | opcode;
        std::string failure;
        try {
            check_screen_2d_spirv_contract(malformed.data(), malformed.size());
        } catch (const std::runtime_error &error) {
            failure = error.what();
        }
        require(failure == "Unterminated screen-2D SPIR-V string",
                "Malformed instruction escaped screen-2D string bounds check");
    }

    const auto bits = [](float value) {
        uint32_t result;
        std::memcpy(&result, &value, sizeof(result));
        return result;
    };
    const auto value = [](uint32_t raw) {
        float result;
        std::memcpy(&result, &raw, sizeof(result));
        return result;
    };
    // CPU emulation of referenceDivide, with the GPU quotient supplied explicitly.
    // uint64_t here emulates the shader's exact two-word operations/UMulExtended.
    const auto corrected = [&](float n, float d, float approximate) {
        const uint32_t nb = bits(n), db = bits(d), qb = bits(approximate);
        const uint32_t sign = (nb ^ db) & 0x80000000u;
        if ((nb & 0x7fffffffu) == 0)
            return value(sign);
        const uint32_t nm = (nb & 0x7fffffu) | 0x800000u;
        const uint32_t dm = (db & 0x7fffffu) | 0x800000u;
        const unsigned shift = nm < dm ? 24 : 23;
        int exponent = int((nb >> 23) & 255) - int((db >> 23) & 255) + 127 - int(shift - 23);
        const uint64_t dividend = uint64_t(nm) << shift;
        uint32_t candidate = (qb & 0x7fffffu) | 0x800000u;
        const int offset = int((qb >> 23) & 255) - exponent;
        if (offset > 0)
            candidate <<= offset;
        else if (offset < 0)
            candidate >>= -offset;
        uint64_t product = uint64_t(candidate) * dm;
        for (unsigned i = 0; i < 4 && dividend < product; ++i) {
            --candidate;
            product -= dm;
        }
        uint64_t remainder = dividend - product;
        for (unsigned i = 0; i < 4 && remainder >= dm; ++i) {
            ++candidate;
            remainder -= dm;
        }
        require(remainder < dm, "Screen-2D quotient correction exceeded its bound");
        if (2 * remainder > dm || (2 * remainder == dm && (candidate & 1)))
            ++candidate;
        if (candidate == 0x1000000u) {
            candidate >>= 1;
            ++exponent;
        }
        return value(sign | (uint32_t(exponent) << 23) | (candidate & 0x7fffffu));
    };
    // (248,250)-(616,119), canvas 853x480 -> 2560x1440: one feather corner.
    // Force separately rounded mul/sub so this reproduces permitted UNFUSED Fma.
    volatile float numerator = 1579534.375f, denominator = 853.f;
    volatile float quotient = 1851.7401123046875f;
    volatile float product = quotient * denominator;
    volatile float residual = numerator - product;
    volatile float correction = residual / denominator;
    volatile float unfused = quotient + correction;
    const float reference = numerator / denominator;
    require(reference == 1851.740234375f && unfused != reference && residual == 0.f,
            "Unfused division regression no longer reproduces the review case");
    require(corrected(numerator, denominator, quotient) == reference,
            "Exact quotient correction failed the permitted unfused case");
    // Astra: (98,40)-(762,471), 853x480 canvas -> 2560x1440 output.
    // Even exact quotient correction cannot undo an RTZ-rounded scaling product.
    volatile float corner = 763.6527099609375f, output_width = 2560.f;
    const double exact_product = double(corner) * double(output_width);
    volatile float rte_product = corner * output_width;
    const float rtz_product = std::nextafter(rte_product, 0.f);
    const float rte_position = corrected(rte_product, 853.f, rte_product / 853.f);
    const float rtz_position = corrected(rtz_product, 853.f, rtz_product / 853.f);
    require(exact_product == 1954950.9375 && rte_product == 1954951.f &&
                rtz_product == 1954950.875f && double(rtz_product) < exact_product &&
                rte_position == 2291.853515625f && rtz_position == 2291.853271484375f &&
                std::lround(rte_position * 256.f) == 586715 &&
                std::lround(rtz_position * 256.f) == 586714,
            "RTE/RTZ scaling regression no longer reproduces Astra's subpixel case");
    unsigned power_of_two_cases = 0;
    for (float n : {1.f, -1.f, 1.5f, -1.5f, 12.f}) {
        for (float d : {n, -n, n * 2.f, -n * 8.f}) {
            volatile float rounded = n / d;
            // At a binade boundary the 2.5-ULP allowance reaches 3.75
            // normalized candidate units: exercise the full four-step repair.
            for (int perturbation = -7; perturbation <= 3; ++perturbation) {
                require(bits(corrected(n, d, value(bits(rounded) + perturbation))) == bits(rounded),
                        "Screen-2D exact power-of-two quotient correction failed");
                ++power_of_two_cases;
            }
        }
    }
    uint32_t random = 0x5981229u;
    const auto next = [&] { random = random * 1664525u + 1013904223u; return random; };
    for (unsigned i = 0; i < 50000; ++i) {
        const float n = value((next() & 0x807fffffu) | ((90u + next() % 70u) << 23));
        const float d = value((next() & 0x807fffffu) | ((90u + next() % 70u) << 23));
        volatile float rounded = n / d;
        for (int perturbation = -2; perturbation <= 2; ++perturbation) {
            const float approximate = value(bits(rounded) + perturbation);
            require(bits(corrected(n, d, approximate)) == bits(rounded),
                    "Screen-2D integer division differs from CPU round-to-nearest/even");
        }
    }
    for (float n : {0.f, -0.f, 1.f, -1.f, 16777215.f}) {
        for (float d : {1.f, -1.f, 2.f, 853.f}) {
            volatile float rounded = n / d;
            for (int perturbation = -2; perturbation <= 2; ++perturbation)
                require(bits(corrected(n, d, value(bits(rounded) + perturbation))) == bits(rounded),
                        "Screen-2D division zero/sign/binade regression");
        }
    }
    std::printf("Screen-2D CPU emulation: unfused and RTE/RTZ cases; 250,100 perturbed quotients; "
                "%u power-of-two quotients; parser bounds pass\n", power_of_two_cases);
}

void check_gpu_screen_2d(SDL_Window *window, sdlfe::RendererBackend backend) {
    check_screen_2d_arithmetic_contract();
    using Reason = cc::geometry::CpuReason;
    struct Screen2DStateGuard {
        platform::Render3D *render = zvid::render3d();
        zvid::DeviceState device = zvid::device_state();
        platform::DrawState draw = zvid::draw_state();
        zrndr::Target2D target = zrndr::target2d();
        decltype(zrndr::layer_cover()) cover = zrndr::layer_cover();
        zrndr::DrawObserver *observer = zrndr::draw_observer();
        ~Screen2DStateGuard() {
            zrndr::set_draw_observer(observer);
            zrndr::target2d() = target;
            zrndr::layer_cover() = cover;
            zvid::set_render3d(render);
            zvid::device_state() = device;
            zvid::draw_state() = draw;
            zvid::reset_producer_transport();
        }
    } guard;

    // configure_bridge() forces temporal inputs off in a player build, even with
    // MW34_TEMPORAL_INPUTS=1. Use the build type, not the renderer's own setting, so a
    // development build that loses its temporal inputs still fails.
#ifdef MW3_PACKAGE_BUILD
    constexpr bool build_allows_temporal_inputs = false;
#else
    constexpr bool build_allows_temporal_inputs = true;
#endif

    constexpr int width = 64, height = 64, pitch = width * 2;
    // The adapter runner's shared window is 32x32. Use an owned target large
    // enough for every authored primitive instead of clipping half the fixture.
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> fixture_window(
        SDL_CreateWindow("GPU screen-2D checks", width, height,
                         SDL_WINDOW_HIDDEN |
                             (backend == sdlfe::RendererBackend::core_critical_wsi
                                  ? SDL_WINDOW_VULKAN : 0)),
        SDL_DestroyWindow);
    require(fixture_window != nullptr, SDL_GetError());
    window = fixture_window.get();
    std::vector<uint16_t> canvas(std::size_t(width) * height, 0);
    std::array<uint16_t, 4> sprite_pixels{0xffff, 0xf800, 0x07e0, 0x001f};
    zimg::Texture tex{};
    tex.pixels = sprite_pixels.data();
    tex.width = 2;
    tex.height = 2;
    tex.width_again = 2;
    sdlfe::HudOptions hud_options;
    hud_options.mode = "core-critical";
    hud_options.text = false;

    auto render_all_families = [&](const char *mode_name,
                                   cc::geometry::Statistics *out_stats, bool atmosphere = false,
                                   cc_mw3_re::testing::TemporalInputsTestReadback *out_temporal = nullptr,
                                   bool panels = true, bool crossing = false) {
        sdlfe::CoreCriticalAssets opts;
        opts.geometry = mode_name;
        if (atmosphere) {
            opts.lighting = "normal";
            opts.dynamic_lighting_explicit = true;
            opts.dynamic_lighting = true;
        }
        auto renderer = make_check_renderer(window, backend, {}, opts);
        if (atmosphere)
            renderer->mission_changed({2, 3});
        renderer->set_viewport(0, 0, width, height);
        renderer->set_fog_color(200, 120, 60);
        zvid::set_render3d(renderer.get());
        zvid::reset_producer_transport();
        zvid::reset_tint_quad();
        zvid::set_tint_depth(0.99f);
        zvid::device_state() = {};
        zvid::device_state().primitive = 6;
        zvid::draw_state() = {};
        // Mirror live mission state where FOGENABLE stays on during 3D/HUD passes.
        zvid::set_fog(1);
        if (atmosphere) {
            platform::ProducerView view;
            view.present = true;
            view.purpose = platform::ProducerPurpose::MainWorld;
            view.producer_generation = view.mission_epoch = 1;
            view.mission = {2, 3};
            view.canvas_available = view.camera_rect_available = true;
            view.canvas = view.camera_rect = {0, 0, width, height};
            view.projection.near_z = view.clip_near = 1;
            view.projection.far_z = 800;
            view.projection.fx_near = view.projection.fy_near = 32;
            view.projection.cx = view.projection.cy = 32;
            view.camera[0] = view.camera[4] = view.camera[8] = 1;
            renderer->exchange_producer_view(view);
        }


        if (atmosphere) {
            renderer->begin_drawn_frame(42, 1);
            renderer->begin_gameplay_world();
        }
        renderer->begin_scene();
        renderer->clear(true, 12, 24, 48);
        if (atmosphere) {
            // A current-epoch keyed surface supplies the same borrowed world
            // camera that routes live translucent panels through directional haze.
            const uint16_t pixel = 0xffff;
            mw34::materials::set_active_surface_key({1, 1, 1,
                mw34::materials::normal_hash(&pixel, sizeof(pixel))});
            const int texture = renderer->create_named_texture("panel-lighting-receiver", 1, 1,
                reinterpret_cast<const uint8_t*>(&pixel), 1);
            mw34::materials::clear_active_surface_key();
            platform::DrawState receiver;
            receiver.texture = texture;
            receiver.fog = true;
            quad(*renderer, 0, 3, .25f, 0xffffffff, receiver);
        }

        // Family 1: screen-2d-hud-panel (two translucent quads through transparent queue).
        zvid::TLVertex *tl = zvid::draw_buffers().tl;
        auto set_quad = [&](float x0, float y0, float x1, float y1, float z) {
            tl[0].sx = x0; tl[0].sy = y0; tl[0].sz = z;
            tl[1].sx = x1; tl[1].sy = y0; tl[1].sz = z;
            tl[2].sx = x1; tl[2].sy = y1; tl[2].sz = z;
            tl[3].sx = x0; tl[3].sy = y1; tl[3].sz = z;
        };
        if (panels) {
            const zvid::CpuDrawDiagnosticScope scope({Reason::screen_2d_hud_panel});
            set_quad(4.f, 4.f, 36.f, 26.f, 0.5f);
            zvid::draw_flat(0x07e0u, 160, 4, 0, 0);
            set_quad(20.f, 14.f, 56.f, 40.f, 0.75f);
            zvid::draw_flat(0xf800u, 180, 4, 0, 0);
        }
        zvid::flush_transparent();

        // Family 2: tint-quad with active fog state.
        const int32_t tint_rect[4]{0, 0, width, height};
        zvid::set_tint_quad(0x001fu, tint_rect, 0.25);
        zvid::draw_tint_quad();
        renderer->end_scene();
        if (atmosphere)
            renderer->end_gameplay_world();

        // Families 3 & 4: screen-2d-canvas-rectangle and screen-2d-canvas-stroke
        // interleaved with textured state.sharp sprites.
        sdlfe::GpuHud hud(*renderer, hud_options);
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), width, height, pitch, 6};
        zrndr::layer_cover() = {};
        hud.begin(canvas.data(), width, height, pitch, height);
        const int32_t stroke_clip[4]{6, 6, 56, 56};
        const int32_t open_poly[]{10, 46, 26, 46, 26, 54};
        // Keep every turn within the existing stroke admission contract.
        const int32_t closed_poly[]{36, 44, 52, 44, 52, 54, 36, 54, 36, 44};
        hud.span(canvas.data() + 3 * width + 4, 14, 0x07e0);
        hud.span(canvas.data() + 4 * width + 4, 10, 0xf800);
        hud.image(&tex, 2, 2, 0, nullptr);
        hud.pixel(canvas.data() + 10 * width + 10, 0xffff);
        hud.pixel(canvas.data() + 10 * width + 11, 0x001f);
        require(hud.line(8, 18, 48, 30, 0xffff, nullptr, 0),
                "Real-backend screen-2D unclipped line failed");
        require(hud.line(2, 12, 34, 42, 0x07ff, stroke_clip, 0),
                "Real-backend screen-2D clipped line failed");
        require(hud.line_list(open_poly, 2, stroke_clip, 0xffe0),
                "Real-backend screen-2D open polyline failed");
        require(hud.line_list(closed_poly, 4, stroke_clip, 0xf810),
                "Real-backend screen-2D closed polyline failed");
        require(hud.circle(32, 32, 12, 0x07e0, nullptr),
                "Real-backend screen-2D unclipped circle failed");
        require(hud.circle(54, 32, 10, 0xf800, stroke_clip),
                "Real-backend screen-2D clipped circle failed");
        // Degenerate / off-clip strokes must decline identically in all modes.
        const int32_t tight_clip[4]{20, 20, 26, 26};
        require(!hud.line(10, 19, 19, 10, 0xffff, tight_clip, 0) &&
                    !hud.circle(23, 23, 20, 0xffff, tight_clip),
                "Real-backend screen-2D accepted degenerate clipped stroke");
        if (crossing) {
            const int32_t points[]{8, 20, 28, 40, 42, 40, 56, 26, 42, 12, 28, 12, 8, 32};
            const int32_t full_clip[]{0, 0, width - 1, height - 1};
            require(hud.line_list(points, 6, full_clip, 0xbdf7),
                    "Self-crossing polyline was not admitted");
        }
        hud.image(&tex, 58, 58, 0, nullptr);
        require(hud.finish(), "Real-backend screen-2D HUD finish failed");

        if (atmosphere)
            renderer->end_drawn_frame(true);
        std::vector<std::uint32_t> pixels;
        int out_w{}, out_h{};
        require(renderer->read_back(&pixels, &out_w, &out_h) && out_w == width && out_h == height,
                "Real-backend screen-2D readback failed");
        *out_stats = renderer->geometry_statistics();
        if (atmosphere) {
            require(renderer->asset_statistics().lit_draws >= 2,
                    "Panel fixture did not exercise lit receiver and directional haze panels");
            auto temporal = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
            if (build_allows_temporal_inputs)
                require(temporal.allocated && !temporal.depth.empty(),
                        "Panel fixture did not allocate and write temporal inputs");
            else
                require(!temporal.allocated && temporal.allocation_count == 0,
                        "Player build allocated temporal inputs for the panel fixture");
            if (out_temporal)
                *out_temporal = std::move(temporal);
        }
        zvid::set_render3d(nullptr);
        return pixels;
    };

    cc::geometry::Statistics ref_stats{}, partial_stats{};
    const auto ref_pixels = render_all_families("cpu-reference", &ref_stats);
    const auto partial_pixels = render_all_families("partial", &partial_stats);

    unsigned differing = 0;
    for (std::size_t i = 0; i < ref_pixels.size(); ++i) {
        if (ref_pixels[i] != partial_pixels[i]) {
            if (differing < 20)
                std::fprintf(stderr, "Screen-2D mismatch (%zu,%zu): reference=%08x GPU=%08x\n",
                             i % width, i / width, ref_pixels[i], partial_pixels[i]);
            ++differing;
        }
    }
    std::fprintf(stderr, "Screen-2D differing pixels: %u\n", differing);

    // Exact pixel identity (zero tolerance) against CPU-reference across all 4 families.
    require(partial_pixels == ref_pixels,
            "Real-backend partial GPU screen-2D pixels differed from cpu-reference");


    // Strict coverage of tint and canvas families must not depend on world panels,
    // which intentionally fail strict admission before insertion.
    cc::geometry::Statistics strict_reference_stats{}, strict_stats{};
    const auto strict_reference = render_all_families("cpu-reference", &strict_reference_stats,
                                                     false, nullptr, false);
    const auto strict_pixels = render_all_families("gpu", &strict_stats, false, nullptr, false);
    require(strict_pixels == strict_reference && strict_stats.screen_2d.canvas_rectangles == 2 &&
                strict_stats.screen_2d.tint_quads == 1 && strict_stats.screen_2d.fallbacks == 0 &&
                strict_stats.cpu_census.total_draws == 0,
            "Strict GPU tint/canvas real-backend pixels or admission differed");
    {
        cc::geometry::Statistics unused{};
        const auto reference = render_all_families("cpu-reference", &unused, false, nullptr,
                                                  false, true);
        for (const char *mode : {"partial", "gpu"}) {
            const auto actual = render_all_families(mode, &unused, false, nullptr, false, true);
            unsigned different = 0, max_delta = 0;
            for (size_t i = 0; i < reference.size(); ++i) {
                different += actual[i] != reference[i];
                for (unsigned shift = 0; shift < 32; shift += 8)
                    max_delta = std::max(max_delta, unsigned(std::abs(
                        int((actual[i] >> shift) & 255) - int((reference[i] >> shift) & 255))));
            }
            // Lock parity for this authored crossing, observed on the RX 9070.
            // Different CPU whole-strip/GPU per-segment ordering still precludes
            // a claim about every possible self-crossing polyline.
            std::printf("Self-crossing polyline %s: %u differing pixels, max channel delta %u\n",
                        mode, different, max_delta);
            require(different == 0, "Authored self-crossing polyline lost exact pixel parity");
        }
    }

    // The live radar uses a fractional horizontal scale and a three-times
    // output density. A unit-scale fixture misses its feather-rounding boundary.
    {
        constexpr int canvas_width = 853, canvas_height = 480;
        constexpr int output_width = 2560, output_height = 1440;
        std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> radar_window(
            SDL_CreateWindow("GPU radar scale checks", output_width, output_height,
                             SDL_WINDOW_HIDDEN |
                                 (backend == sdlfe::RendererBackend::core_critical_wsi
                                      ? SDL_WINDOW_VULKAN : 0)),
            SDL_DestroyWindow);
        require(radar_window != nullptr, SDL_GetError());
        std::vector<std::uint16_t> radar_canvas(canvas_width * canvas_height);
        const auto radar_frame = [&](const char *mode, const std::array<int, 3> &background) {
            sdlfe::CoreCriticalAssets assets;
            assets.geometry = mode;
            auto renderer = make_check_renderer(radar_window.get(), backend, {}, assets);
            renderer->set_viewport(0, 0, canvas_width, canvas_height);
            renderer->begin_scene();
            renderer->clear(true, background[0], background[1], background[2]);
            renderer->end_scene();
            sdlfe::GpuHud hud(*renderer, hud_options);
            zrndr::target2d() = {reinterpret_cast<std::uint8_t *>(radar_canvas.data()),
                                  uint32_t(canvas_width), canvas_height, uint32_t(canvas_width * 2), 6};
            zrndr::layer_cover() = {};
            hud.begin(radar_canvas.data(), canvas_width, canvas_height, canvas_width * 2,
                      output_height);
            require(hud.line(248, 250, 616, 119, 0x07e0, nullptr, 0),
                    "Concrete unfused-FMA stroke was rejected");
            require(hud.line(98, 40, 762, 471, 0x001f, nullptr, 0),
                    "Concrete RTE-required stroke was rejected");
            require(hud.line(43, 103, 95, 84, 0xf800, nullptr, 0),
                    "Fractionally scaled radar stroke was rejected");
            require(hud.finish(), "Fractionally scaled radar HUD finish failed");
            std::vector<std::uint32_t> pixels;
            int actual_width{}, actual_height{};
            require(renderer->read_back(&pixels, &actual_width, &actual_height) &&
                        actual_width == output_width && actual_height == output_height,
                    "Fractionally scaled radar readback extent changed");
            return pixels;
        };
        for (const auto &background : {std::array<int, 3>{239, 112, 85},
                                      std::array<int, 3>{255, 128, 96},
                                      std::array<int, 3>{128, 100, 72}}) {
            const auto reference = radar_frame("cpu-reference", background);
            for (const char *mode : {"partial", "gpu"}) {
                const auto actual = radar_frame(mode, background);
                unsigned radar_differences = 0;
                for (std::size_t i = 0; i < reference.size(); ++i) {
                    if (actual[i] != reference[i]) {
                        if (radar_differences < 20)
                            std::fprintf(stderr,
                                         "Radar %s mismatch (%zu,%zu): reference=%08x GPU=%08x\n",
                                         mode, i % output_width, i / output_width,
                                         reference[i], actual[i]);
                        ++radar_differences;
                    }
                }
                std::fprintf(stderr, "Radar %s background %d/%d/%d differing pixels: %u\n",
                             mode, background[0], background[1], background[2], radar_differences);
                require(actual == reference,
                        "Fractionally scaled radar pixels differed from cpu-reference");
            }
        }
    }

    {
        struct RestoreTemporal {
            std::optional<std::string> previous;
            RestoreTemporal() {
                if (const char *value = std::getenv("MW34_TEMPORAL_INPUTS"))
                    previous = value;
                local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
            }
            ~RestoreTemporal() {
                local_light_test_env("MW34_TEMPORAL_INPUTS", previous ? previous->c_str() : nullptr);
            }
        } temporal;
        cc::geometry::Statistics reference_stats{}, atmosphere_stats{};
        cc_mw3_re::testing::TemporalInputsTestReadback reference_temporal, actual_temporal;
        const auto reference = render_all_families("cpu-reference", &reference_stats, true,
                                                  &reference_temporal);
        const auto actual = render_all_families("partial", &atmosphere_stats, true,
                                               &actual_temporal);
        require(reference_temporal.depth == actual_temporal.depth &&
                reference_temporal.motion == actual_temporal.motion &&
                reference_temporal.validity == actual_temporal.validity,
                "World panel temporal depth/motion/validity differed from cpu-reference");
        require(actual == reference, "Lit sky/temporal panel pixels differed from cpu-reference");
        require(atmosphere_stats.screen_2d.fallbacks == 2 &&
                atmosphere_stats.cpu_census.at(Reason::screen_2d_hud_panel).draws == 2,
                "World panels escaped the counted CPU atmosphere/temporal route");
        std::fprintf(stderr,
                     "Lit sky/temporal world panel comparison: zero differences, 2 fallbacks, "
                     "temporal inputs %s\n",
                     build_allows_temporal_inputs ? "compared" : "off in a player build");
    }

    // Fractional output densities expose half-pixel clip boundaries, rounded
    // miters and small-circle directions that unit-scale axis-aligned tests miss.
    for (const int output_height : {720, 1080, 1440}) {
        for (int finding = 0; finding < 4; ++finding) {
            const int canvas_width = finding == 0 ? 640 : 853;
            constexpr int canvas_height = 480;
            const int output_width = finding == 0 ? output_height * 4 / 3 : output_height * 16 / 9;
            std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> scaled_window(
                SDL_CreateWindow("GPU 2D review regressions", output_width, output_height,
                                 SDL_WINDOW_HIDDEN |
                                     (backend == sdlfe::RendererBackend::core_critical_wsi
                                          ? SDL_WINDOW_VULKAN
                                          : 0)),
                SDL_DestroyWindow);
            require(scaled_window != nullptr, SDL_GetError());
            std::vector<uint16_t> scaled_canvas(canvas_width * canvas_height);
            const auto frame = [&](const char *mode, bool force_fallback) {
                sdlfe::CoreCriticalAssets assets;
                assets.geometry = mode;
                auto renderer = make_check_renderer(scaled_window.get(), backend, {}, assets);
                if (force_fallback)
                    cc_mw3_re::testing::set_screen_2d_capacity_for_test(*renderer, 0);
                renderer->set_viewport(0, 0, canvas_width, canvas_height);
                renderer->begin_scene();
                renderer->clear(true, 239, 112, 85);
                renderer->end_scene();
                if (finding == 3) {
                    platform::DrawState state;
                    state.depth_always = true;
                    state.depth_write = false;
                    renderer->begin_scene();
                    for (int edge = 0; edge < 65; ++edge) {
                        for (int tie = 0; tie < 3; ++tie) {
                            for (int neighbor = -2; neighbor <= 2; ++neighbor) {
                                for (const auto kind : {cc::geometry::Screen2DKind::rect,
                                                        cc::geometry::Screen2DKind::quad}) {
                                    const float raster_edge =
                                        float(32 + edge * 29) + .5f + float(tie) / 512.f;
                                    const float logical_edge =
                                        raster_edge * float(canvas_width) / float(output_width);
                                    float left = 102.79251098632812f;
                                    if (edge != 0) {
                                        left = logical_edge;
                                        for (int step = 0; step < std::abs(neighbor); ++step)
                                            left =
                                                std::nextafter(left, neighbor < 0 ? 0.f : 10000.f);
                                    }
                                    const float top =
                                        float((tie * 5 + neighbor + 2) * 28) +
                                        (kind == cc::geometry::Screen2DKind::rect ? .125f
                                                                                  : 12.625f);
                                    cc::geometry::Screen2DRecord record{};
                                    record.kind_flags = uint32_t(kind);
                                    record.diffuse = 0xff07d9b3;
                                    const platform::TLVertex corners[]{
                                        {left, top, 0, 1, record.diffuse, 0, 0, 0},
                                        {left + 2.375f, top, 0, 1, record.diffuse, 0, 0, 0},
                                        {left + 2.375f, top + 6.1875f, 0, 1, record.diffuse, 0, 0,
                                         0},
                                        {left, top + 6.1875f, 0, 1, record.diffuse, 0, 0, 0}};
                                    record.data0[0] = corners[0].sx;
                                    record.data0[1] = corners[0].sy;
                                    if (kind == cc::geometry::Screen2DKind::rect) {
                                        record.data0[2] = corners[2].sx;
                                        record.data0[3] = corners[2].sy;
                                        record.data1[1] = 1;
                                    } else {
                                        record.data0[2] = corners[1].sx;
                                        record.data0[3] = corners[1].sy;
                                        record.data1[0] = corners[2].sx;
                                        record.data1[1] = corners[2].sy;
                                        record.data1[2] = corners[3].sx;
                                        record.data1[3] = corners[3].sy;
                                    }
                                    const auto result = renderer->submit_screen_2d(
                                        &record, 1, state, Reason::screen_2d_canvas_rectangle, {},
                                        true);
                                    if (result != cc::geometry::Screen2DSubmission::submitted)
                                        renderer->draw(platform::Primitive::kFan, corners, 4,
                                                       state);
                                }
                            }
                        }
                    }
                    renderer->end_scene();
                } else {
                    sdlfe::GpuHud hud(*renderer, hud_options);
                    zrndr::target2d() = {reinterpret_cast<uint8_t *>(scaled_canvas.data()),
                                         uint32_t(canvas_width), canvas_height,
                                         uint32_t(canvas_width * 2), 6};
                    zrndr::layer_cover() = {};
                    hud.begin(scaled_canvas.data(), canvas_width, canvas_height, canvas_width * 2,
                              output_height);
                    const int top = output_height < 1080 ? 3 : 6;
                    const int32_t clip[]{top, top, 700, 450};
                    if (finding == 0) {
                        require(hud.line(2, top, 150, top, 0x07ff, clip, 0) &&
                                    hud.line(top, 2, top, 150, 0xffff, clip, 0) &&
                                    hud.line(2, 12, 34, 42, 0xf800, clip, 0),
                                "Half-pixel clipped strokes rejected");
                        // Large, valid offscreen endpoints amplify a permitted
                        // division error during clipping; they remain inside the
                        // producer's documented +/-32768 coordinate bounds.
                        require(hud.line(-30000, -30000, 30000, 30001, 0x07e0, clip, 0) &&
                                    hud.line(-30000, 30400, 30000, -29600, 0xf800, clip, 0),
                                "Long clipped strokes rejected");
                    } else if (finding == 1) {
                        const int32_t diagonal[]{120, 80, 160, 120, 200, 120};
                        const int32_t acute[]{328, 6, 356, 241, 375, 418};
                        require(hud.line_list(diagonal, 2, clip, 0xffff) &&
                                    hud.line_list(acute, 2, clip, 0xf800),
                                "Fractional polyline joins rejected");
                        // Sweep translated diagonal joins across raster subpixel
                        // ties. One reported miter can quantize to the same edge on
                        // a given GPU even though its packed float bits are wrong.
                        for (int sample = 0; sample < 400; ++sample) {
                            const int x = 12 + sample % 20 * 32;
                            const int y = 10 + sample / 20 * 20;
                            const int32_t points[]{x,
                                                   y,
                                                   x + 11 + sample % 5,
                                                   y + 3 + sample % 4,
                                                   x + 21 + sample % 8,
                                                   y + 14};
                            require(hud.line_list(points, 2, clip, sample % 2 ? 0xffff : 0xf800),
                                    "Translated diagonal miter sweep rejected");
                        }
                    } else {
                        require(hud.circle(140, 160, 43, 0x07e0, nullptr) &&
                                    hud.circle(28, 52, 30, 0xf800, clip),
                                "Fractional radar circles rejected");
                        for (int sample = 0; sample < 12; ++sample) {
                            require(hud.circle(90 + sample % 4 * 180, 100 + sample / 4 * 130,
                                               17 + sample * 2, sample % 2 ? 0x07e0 : 0xf800,
                                               nullptr),
                                    "Translated radar circle sweep rejected");
                        }
                    }
                    require(hud.finish(), "Review regression HUD finish failed");
                }
                std::vector<uint32_t> pixels;
                int width{}, height{};
                require(renderer->read_back(&pixels, &width, &height) && width == output_width &&
                            height == output_height,
                        "Review regression output extent changed");
                return pixels;
            };
            const auto reference = frame("cpu-reference", false);
            for (int route = 0; route < 3; ++route) {
                const auto actual = frame(route == 1 ? "gpu" : "partial", route == 2);
                size_t differences = 0;
                for (size_t pixel = 0; pixel < reference.size(); ++pixel)
                    differences += reference[pixel] != actual[pixel];
                std::fprintf(stderr,
                             "Review fixture finding=%d height=%d route=%d differences=%zu\n",
                             finding, output_height, route, differences);
                require(actual == reference,
                        "Review GPU/fallback pixels differed from cpu-reference");
            }
        }
    }

    // Verify GPU stats, batching/splitting, zero CPU census in partial/gpu, and sharp count.
    require(ref_stats.screen_2d.total_primitives == 0 &&
                ref_stats.cpu_census.at(Reason::screen_2d_canvas_rectangle).draws == 2 &&
                ref_stats.cpu_census.at(Reason::screen_2d_canvas_stroke).draws > 0 &&
                ref_stats.cpu_census.at(Reason::screen_2d_hud_panel).draws == 2 &&
                ref_stats.cpu_census.at(Reason::tint_quad).draws == 1 &&
                ref_stats.sharp_cpu_canvas_draws == 2,
            "Real-backend cpu-reference screen-2D census or sharp count mismatch");

    for (const auto &stats : {partial_stats}) {
        require(stats.screen_2d.canvas_rectangles == 2 &&
                    stats.screen_2d.canvas_strokes > 0 &&
                    stats.screen_2d.hud_panels == 0 &&
                    stats.screen_2d.tint_quads == 1 &&
                    stats.screen_2d.fallbacks == 2 &&
                    stats.screen_2d.batches >= 3 &&
                    stats.cpu_draw_calls == 2 &&
                    stats.cpu_census.total_draws == 2 &&
                    stats.cpu_census.at(Reason::screen_2d_hud_panel).draws == 2 &&
                    stats.sharp_cpu_canvas_draws == 2,
                "Real-backend GPU screen-2D statistics, batching or sharp separation mismatch");
    }

    // Exercise the same queried-property predicate that gates shader creation.
    // Both absent RTE and incompatible independence must refuse compact draws.
    for (bool independence : {false, true}) {
        for (const char *mode : {"partial", "gpu"}) {
            sdlfe::CoreCriticalAssets opts;
            opts.geometry = mode;
            auto renderer = make_check_renderer(window, backend, {}, opts);
            renderer->set_viewport(0, 0, width, height);
            renderer->begin_scene();
            renderer->clear(true, 0, 0, 0);
            cc_mw3_re::testing::set_screen_2d_rounding_unsupported_for_test(*renderer, independence);
            zvid::set_render3d(renderer.get());
            zvid::reset_producer_transport();
            zvid::reset_tint_quad();
            zvid::set_tint_depth(0.99f);
            zvid::device_state() = {};
            zvid::device_state().primitive = 6;
            zvid::draw_state() = {};
            const int32_t tint_rect[4]{0, 0, width, height};
            zvid::set_tint_quad(0x07e0u, tint_rect, 0.5);
            std::string refusal;
            try {
                zvid::draw_tint_quad();
            } catch (const std::runtime_error &error) {
                refusal = error.what();
            }
            const auto stats = renderer->geometry_statistics();
            if (std::string_view(mode) == "partial") {
                require(refusal.empty() && stats.screen_2d.fallbacks == 1 &&
                            stats.screen_2d.total_primitives == 0 &&
                            stats.cpu_census.at(Reason::tint_quad).draws == 1,
                        "Unsupported FP32 RTE did not take a counted partial CPU fallback");
            } else {
                require(refusal.find("float32-rte-unsupported") != std::string::npos &&
                            refusal.find("tint-quad") != std::string::npos &&
                            stats.screen_2d.total_primitives == 0,
                        "Unsupported FP32 RTE did not fail strict GPU with an explicit reason");
            }
            renderer->end_scene();
            zvid::set_render3d(nullptr);
        }
    }

    // Real-backend capacity (buffer-full) and pipeline-unavailable hooks in partial vs strict gpu.
    {
        sdlfe::CoreCriticalAssets opts;
        opts.geometry = "partial";
        auto partial = make_check_renderer(window, backend, {}, opts);
        partial->set_viewport(0, 0, width, height);
        zvid::set_render3d(partial.get());
        zvid::reset_producer_transport();
        zvid::reset_tint_quad();
        zvid::set_tint_depth(0.99f);
        zvid::device_state() = {};
        zvid::device_state().primitive = 6;
        zvid::draw_state() = {};

        partial->begin_scene();
        partial->clear(true, 0, 0, 0);
        cc_mw3_re::testing::set_screen_2d_capacity_for_test(*partial, 0);
        const int32_t tint_rect[4]{0, 0, width, height};
        zvid::set_tint_quad(0x07e0u, tint_rect, 0.5);
        zvid::draw_tint_quad();
        cc_mw3_re::testing::set_screen_2d_capacity_for_test(
            *partial, cc::geometry::kMaxScreen2DPrimitivesPerScene);
        cc_mw3_re::testing::set_screen_2d_pipeline_unavailable_for_test(*partial, true);
        zvid::set_tint_quad(0xf800u, tint_rect, 0.5);
        zvid::draw_tint_quad();
        cc_mw3_re::testing::set_screen_2d_pipeline_unavailable_for_test(*partial, false);
        partial->end_scene();
        const auto stats = partial->geometry_statistics();
        require(stats.screen_2d.fallbacks == 2 &&
                    stats.screen_2d.tint_quads == 0 &&
                    stats.cpu_census.at(Reason::tint_quad).draws == 2,
                "Real-backend partial mode did not fall back and count buffer-full/pipeline-unavailable");
        zvid::set_render3d(nullptr);
    }
    {
        sdlfe::CoreCriticalAssets opts;
        opts.geometry = "gpu";
        auto strict = make_check_renderer(window, backend, {}, opts);
        strict->set_viewport(0, 0, width, height);
        strict->begin_scene();
        strict->clear(true, 0, 0, 0);

        cc::geometry::Screen2DRecord rect{};
        rect.data0[2] = 16.f;
        rect.data0[3] = 16.f;
        rect.data1[1] = 1.f;
        rect.diffuse = 0xff00ff00u;
        rect.kind_flags = static_cast<std::uint32_t>(cc::geometry::Screen2DKind::rect);
        platform::DrawState state{};
        state.blend = true;
        state.depth_always = true;
        state.depth_write = false;

        {
            auto world_state = state;
            world_state.depth_always = false;
            std::string refusal;
            try {
                strict->submit_screen_2d(&rect, 1, world_state, Reason::screen_2d_hud_panel,
                                         {}, false);
            } catch (const std::runtime_error &error) {
                refusal = error.what();
            }
            require(refusal.find("world-scene-unsupported") != std::string::npos &&
                    refusal.find("screen-2d-hud-panel") != std::string::npos,
                    "Strict screen-2D admitted a world-scene panel");
        }
        {
            std::vector<cc::geometry::Screen2DRecord> circle(48);
            for (auto &record : circle) {
                record.kind_flags = uint32_t(cc::geometry::Screen2DKind::stroke_circle);
                record.segment_count = 16;
            }
            circle.back().kind_flags = uint32_t(cc::geometry::Screen2DKind::rect);
            std::string refusal;
            try {
                strict->submit_screen_2d(circle.data(), circle.size(), state,
                                         Reason::screen_2d_canvas_stroke, {}, true);
            } catch (const std::runtime_error &error) {
                refusal = error.what();
            }
            require(refusal.find("mixed-primitive-batch") != std::string::npos,
                    "Strict GPU accepted a non-circle record in a circle batch");
        }
        cc_mw3_re::testing::set_screen_2d_capacity_for_test(*strict, 0);
        std::string cap_msg;
        try {
            (void)strict->submit_screen_2d(&rect, 1, state, Reason::screen_2d_canvas_rectangle,
                                           {}, true);
        } catch (const std::runtime_error &err) {
            cap_msg = err.what();
        }
        require(cap_msg.find("screen-2d-canvas-rectangle") != std::string::npos &&
                    cap_msg.find("buffer-full") != std::string::npos,
                "Real-backend strict gpu mode did not fail visibly on buffer-full");

        cc_mw3_re::testing::set_screen_2d_capacity_for_test(
            *strict, cc::geometry::kMaxScreen2DPrimitivesPerScene);
        cc_mw3_re::testing::set_screen_2d_pipeline_unavailable_for_test(*strict, true);
        std::string pipe_msg;
        try {
            (void)strict->submit_screen_2d(&rect, 1, state, Reason::tint_quad, {}, false);
        } catch (const std::runtime_error &err) {
            pipe_msg = err.what();
        }
        require(pipe_msg.find("tint-quad") != std::string::npos &&
                    pipe_msg.find("pipeline-unavailable") != std::string::npos,
                "Real-backend strict gpu mode did not fail visibly on pipeline-unavailable");

        cc_mw3_re::testing::set_screen_2d_pipeline_unavailable_for_test(*strict, false);
        // Strict gpu still rejects the first 3D CPU draw family visibly.
        platform::DrawState world_3d{};
        std::string draw_3d_msg;
        try {
            quad(*strict, 4, 28, 0.5f, 0xffff0000u, world_3d);
        } catch (const std::runtime_error &err) {
            draw_3d_msg = err.what();
        }
        require(draw_3d_msg.find("Strict GPU geometry: CPU 3D draw") == 0,
                "Real-backend strict gpu mode lost first 3D CPU draw rejection");
        strict->end_scene();
    }
    std::printf("Real-backend GPU screen-2D pixel identity, batching, fallback and strict checks pass\n");
}

// Independent TL draws supply their own state. This compares the production
// GPU range/queue adapter against a separately authored CPU route, so a shared
// wrong alpha/depth state cannot make both sides pass.
void check_sorted_model_alpha(SDL_Window *window, sdlfe::RendererBackend backend,
                              bool versions_only = false) {
    auto *previous = zvid::render3d();
    int original_width{}, original_height{};
    SDL_GetWindowSize(window, &original_width, &original_height);
    struct Restore {
        platform::Render3D *previous;
        SDL_Window *window;
        int width, height;
        ~Restore() {
            zvid::set_render3d(previous);
            SDL_SetWindowSize(window, width, height);
            SDL_PumpEvents();
        }
    } restore{previous, window, original_width, original_height};
    if (!versions_only)
    for (bool lighting_on : {false, true})
        for (unsigned extent : {32U, 64U})
            for (uint32_t colour : {0xffffffffU, 0xffa16f35U})
                for (unsigned alpha : {0U, 85U, 255U}) {
                    std::array<std::vector<uint32_t>, 2> images;
                    for (unsigned gpu = 0; gpu < 2; ++gpu) {
                        sdlfe::CoreCriticalAssets options;
                        options.geometry = "partial";
                        if (lighting_on) {
                            options.lighting = "normal";
                            options.dynamic_lighting_explicit = true;
                            options.dynamic_lighting = true;
                        }
                        SDL_SetWindowSize(window, 32, 32);
                        SDL_PumpEvents();
                        auto renderer = make_check_renderer(window, backend, {}, options);
                        renderer->set_viewport(0, 0, 32, 32);
                        zvid::set_render3d(renderer.get());
                        renderer->begin_scene();
                        renderer->clear(true, 0, 0, 255);
                        const uint8_t texel[]{255, 0, 0, uint8_t(alpha)};
                        mw34::materials::set_active_surface_key({1, 1, 0, 0x598a8});
                        const auto handle = renderer->create_texture(1, 1, texel, 0);
                        mw34::materials::clear_active_surface_key();
                        const float positions[]{-1, -1, 2, 1, -1, 2, 1, 1, 2, -1, 1, 2};
                        const uint32_t indices[]{3, 2, 1, 0};
                        const float uv[]{0, 0, 1, 0, 1, 1, 0, 1};
                        auto resource = cc::geometry::register_resource(
                            positions, 4, nullptr, 0, {{4, indices, nullptr, uv, false, true}});
                        std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
                        platform::ModelDrawContext context;
                        context.model_to_camera = context.model_to_world = matrix.data();
                        context.ordinary = true;
                        context.static_scenery = true; // Alpha must still remain reactive.
                        context.near_z = context.clip_near = 1;
                        context.far_z = 10;
                        context.fx_near = context.fy_near = 16;
                        const unsigned offset = extent == 64 ? 34 : 0;
                        context.cx = context.cy = float(16 + offset);
                        int32_t key;
                        const float depth = .5f;
                        std::memcpy(&key, &depth, 4);
                        const std::vector<cc::geometry::TransparentPiece> pieces{{0, 0, 6, 4, key}};
                        context.transparent_pieces = &pieces;
                        cc::geometry::Material material;
                        material.texture = handle;
                        material.transparent = true;
                        material.color = colour;
                        if (gpu) {
                            auto &queue = zvid::transparent_queue();
                            auto cut_pieces = pieces;
                            cut_pieces[0].native_colour_clip = true;
                            auto cut_context = context;
                            cut_context.transparent_pieces = &cut_pieces;
                            const auto before_cut = renderer->scene_binding_statistics();
                            require(
                                renderer->submit_model_geometry(resource, cut_context, {material},
                                                                {}) ==
                                        cc::geometry::Submission::unsupported &&
                                    renderer->last_model_submission_refusal() ==
                                        cc::geometry::CpuReason::transparent_native_colour_clip &&
                                    renderer->scene_binding_statistics().draws ==
                                        before_cut.draws &&
                                    queue.count == 0,
                                "Native colour cut escaped backend atomic refusal");
                            queue.count = zvid::TransparentQueue::kMaxPolys;
                            const auto before = renderer->scene_binding_statistics();
                            auto mixed_resource = cc::geometry::register_resource(
                                positions, 4, nullptr, 0,
                                {{4, indices, nullptr, uv, false, true},
                                 {4, indices, nullptr, uv, false, true}});
                            auto mixed_pieces = pieces;
                            mixed_pieces.front().polygon = 1;
                            mixed_pieces.front().first = mixed_resource->ranges.back().first;
                            auto mixed_context = context;
                            mixed_context.transparent_pieces = &mixed_pieces;
                            auto opaque_material = material;
                            opaque_material.transparent = false;
                            require(
                                renderer->submit_model_geometry(mixed_resource, mixed_context,
                                                                {opaque_material, material}, {}) ==
                                        cc::geometry::Submission::unsupported &&
                                    renderer->last_model_submission_refusal() ==
                                        cc::geometry::CpuReason::transparent_queue_capacity &&
                                    renderer->scene_binding_statistics().draws == before.draws &&
                                    renderer->scene_binding_statistics().commands ==
                                        before.commands &&
                                    queue.count == zvid::TransparentQueue::kMaxPolys,
                                "Full sorted queue committed the opaque part of a mixed model");
                            require(renderer->submit_model_geometry(resource, context, {material},
                                                                    {}) ==
                                            cc::geometry::Submission::unsupported &&
                                        renderer->last_model_submission_refusal() ==
                                            cc::geometry::CpuReason::transparent_queue_capacity &&
                                        renderer->scene_binding_statistics().draws ==
                                            before.draws &&
                                        queue.count == zvid::TransparentQueue::kMaxPolys,
                                    "Alpha backend refused after partial scene or queue insertion");
                            queue.count = 0;
                            require(renderer->submit_model_geometry(resource, context, {material},
                                                                    {}) ==
                                            cc::geometry::Submission::submitted &&
                                        queue.count == 1 && queue.vertex_count == 4,
                                    "Alpha production range did not enter the native queue");
                            require(renderer->geometry_statistics().transparent_gpu_pieces == 0,
                                    "Queued alpha was counted as emitted before native flush");
                            const auto snapshots =
                                renderer->geometry_statistics().transparent_texture_snapshots;
                            require(snapshots == 1, "First sorted texture snapshot was not unique");
                            // Retire every warmup lease. An unchanged texture must
                            // still reuse its immutable snapshot next frame.
                            zvid::flush_transparent();
                            renderer->drain();
                            renderer->clear(true, 0, 0, 255);
                            require(renderer->submit_model_geometry(resource, context, {material},
                                                                    {}) ==
                                            cc::geometry::Submission::submitted &&
                                        queue.count == 1 && queue.vertex_count == 4 &&
                                        renderer->geometry_statistics().transparent_texture_snapshots ==
                                            snapshots,
                                    "Sorted texture snapshot was copied again after lease retirement");
                            // Force a real Scene flush and release before native queue emission.
                            // The packet must own both its geometry and original texture version.
                            std::vector<uint32_t> interim;
                            int w{}, h{};
                            require(renderer->read_back(&interim, &w, &h),
                                    "Alpha lifetime fixture could not flush");
                            if (lighting_on) {
                                using Hook = cc_mw3_re::testing::RigidCaptureTestHook;
                                auto opaque_material = material;
                                opaque_material.transparent = false;
                                (void)Hook::native_geometry_admissions(
                                    *renderer, resource, context, {opaque_material});
                                require(Hook::texture_cache_state(*renderer, handle) ==
                                            std::array<bool, 2>{true, true},
                                        "Sorted snapshot and remembered surface were not both live");
                                // The queued draw must retain the old red texture while a real
                                // update discards both caches of the slot's published content.
                                const uint8_t updated[]{0, 255, 0, uint8_t(alpha)};
                                renderer->update_texture(handle, 1, 1, updated);
                                require(Hook::texture_cache_state(*renderer, handle) ==
                                            std::array<bool, 2>{false, false},
                                        "Texture update retained a surface answer or sorted snapshot");
                            }
                            renderer->release_texture(handle);
                            resource.reset();
                            renderer->flush();
                            SDL_SetWindowSize(window, int(extent), int(extent));
                            SDL_PumpEvents();
                            renderer->set_viewport(0, 0, int(extent), int(extent));
                            renderer->clear(true, 0, 0, 255);
                            // A nearer opaque occluder must survive alpha drawn later.
                            platform::DrawState foreground;
                            quad(*renderer, 18 + offset, 22 + offset, .75f, 0xff00ffff, foreground);
                            zvid::flush_transparent();
                            require(queue.count == 0 && queue.vertex_count == 0,
                                    "Alpha intermediate flush retained its queue");
                        } else {
                            renderer->flush();
                            SDL_SetWindowSize(window, int(extent), int(extent));
                            SDL_PumpEvents();
                            renderer->set_viewport(0, 0, int(extent), int(extent));
                            renderer->clear(true, 0, 0, 255);
                            // A nearer opaque occluder must survive alpha drawn later.
                            platform::DrawState foreground;
                            quad(*renderer, 18 + offset, 22 + offset, .75f, 0xff00ffff, foreground);
                            const float shift = float(offset);
                            const platform::TLVertex vertices[]{
                                {8 + shift, 8 + shift, .5f, .5f, colour, 0xff000000, 0, 0},
                                {24 + shift, 8 + shift, .5f, .5f, colour, 0xff000000, 1, 0},
                                {24 + shift, 24 + shift, .5f, .5f, colour, 0xff000000, 1, 1},
                                {8 + shift, 24 + shift, .5f, .5f, colour, 0xff000000, 0, 1}};
                            platform::DrawState state;
                            state.texture = handle;
                            state.blend = state.alpha_modulate = true;
                            state.depth_write = false;
                            state.queue = platform::DrawQueue::Transparent;
                            renderer->draw(platform::Primitive::kFan, vertices, 4, state);
                        }
                        // A later opaque surface behind the alpha proves it never wrote depth.
                        platform::DrawState opaque;
                        quad(*renderer, 12 + offset, 20 + offset, .25f, 0xff00ff00, opaque);
                        renderer->end_scene();
                        int width{}, height{};
                        require(renderer->read_back(&images[gpu], &width, &height) &&
                                    width == int(extent) && height == int(extent),
                                "Alpha pixel fixture lost output extent");
                        require(images[gpu][(16 + offset) * extent + 16 + offset] == 0xff00ff00,
                                "Sorted model alpha wrote depth or disabled reversed-Z testing");
                        require(images[gpu][(19 + offset) * extent + 19 + offset] == 0xff00ffff,
                                "Sorted model alpha ignored the nearer opaque occluder's depth");
                        require(renderer->geometry_statistics().transparent_gpu_pieces == gpu * 2,
                                "Type-4 GPU emission counter confused native CPU and GPU draws");
                        const auto witness = images[gpu][(10 + offset) * extent + 10 + offset];
                        require(
                            alpha == 0     ? (witness & 0xffffff) == 0xff
                            : alpha == 255 ? (witness & 0xffffff) == (colour & 0xff0000)
                                           : ((witness >> 16) & 255) > 0 && (witness & 255) > 0,
                            "Alpha zero/full/fractional texel lost its native blended coverage");
                        zvid::set_render3d(nullptr);
                    }
                    if (images[0] != images[1]) {
                        const auto mismatch =
                            std::mismatch(images[0].begin(), images[0].end(), images[1].begin());
                        const auto pixel = std::size_t(mismatch.first - images[0].begin());
                        std::fprintf(
                            stderr,
                            "Sorted alpha parity: lighting=%u alpha=%u extent=%u pixel=(%zu,%zu) "
                            "CPU=%08x GPU=%08x\n",
                            unsigned(lighting_on), alpha, extent, pixel % extent, pixel / extent,
                            *mismatch.first, *mismatch.second);
                    }
                    require(images[0] == images[1], "Sorted GPU alpha differs from the independent "
                                                    "CPU route at an exact pixel");
                }
    for (bool reuse_handle : {false, true}) {
        std::array<std::vector<uint32_t>, 2> version_images;
        for (unsigned gpu = 0; gpu < 2; ++gpu) {
            sdlfe::CoreCriticalAssets options;
            options.geometry = "partial";
            SDL_SetWindowSize(window, 32, 32);
            SDL_PumpEvents();
            auto renderer = make_check_renderer(window, backend, {}, options);
            renderer->set_viewport(0, 0, 32, 32);
            zvid::set_render3d(renderer.get());
            renderer->begin_scene();
            renderer->clear(true, 0, 0, 255);
            const uint8_t red[]{255, 0, 0, 255};
            const uint8_t green[]{0, 255, 0, 255, 0, 255, 0, 255,
                                  0, 255, 0, 255, 0, 255, 0, 255};
            const auto red_handle = renderer->create_texture(1, 1, red, 0);
            const float positions[]{-.5f, -.5f, 2, .5f, -.5f, 2, .5f, .5f, 2, -.5f, .5f, 2};
            const uint32_t indices[]{3, 2, 1, 0};
            const float uv[]{0, 0, 1, 0, 1, 1, 0, 1};
            auto resource = cc::geometry::register_resource(
                positions, 4, nullptr, 0, {{4, indices, nullptr, uv, false, true}});
            std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
            platform::ModelDrawContext context;
            context.model_to_camera = context.model_to_world = matrix.data();
            context.ordinary = true;
            context.near_z = context.clip_near = 1;
            context.far_z = 10;
            context.fx_near = context.fy_near = context.cy = 16;
            const std::vector<cc::geometry::TransparentPiece> pieces{{0, 0, 6, 4, 0x3f000000}};
            context.transparent_pieces = &pieces;
            cc::geometry::Material material;
            material.texture = red_handle;
            material.transparent = true;
            material.color = 0xffffffff;
            const auto emit = [&](int handle, float centre) {
                if (gpu) {
                    context.cx = centre;
                    material.texture = handle;
                    require(renderer->submit_model_geometry(resource, context, {material}, {}) ==
                                cc::geometry::Submission::submitted,
                            "Retained texture version did not queue");
                } else {
                    const platform::TLVertex vertices[]{
                        {centre - 4, 12, .5f, .5f, 0xffffffff, 0xff000000, 0, 0},
                        {centre + 4, 12, .5f, .5f, 0xffffffff, 0xff000000, 1, 0},
                        {centre + 4, 20, .5f, .5f, 0xffffffff, 0xff000000, 1, 1},
                        {centre - 4, 20, .5f, .5f, 0xffffffff, 0xff000000, 0, 1}};
                    platform::DrawState draw;
                    draw.texture = handle;
                    draw.blend = draw.alpha_modulate = true;
                    draw.depth_write = false;
                    draw.queue = platform::DrawQueue::Transparent;
                    renderer->draw(platform::Primitive::kFan, vertices, 4, draw);
                }
            };
            emit(red_handle, 8);
            int green_handle;
            if (!gpu) {
                green_handle = renderer->create_texture(reuse_handle ? 2 : 1,
                                                       reuse_handle ? 2 : 1, green, 0);
            } else if (reuse_handle) {
                renderer->release_texture(red_handle);
                green_handle = renderer->create_texture(2, 2, green, 0);
                require(green_handle == red_handle, "Texture reuse witness did not reuse its slot");
            } else {
                renderer->update_texture(red_handle, 1, 1, green);
                green_handle = red_handle;
            }
            emit(green_handle, 24);
            if (gpu) {
                require(zvid::transparent_queue().count == 2,
                        "Texture update prematurely flushed the native queue");
                zvid::flush_transparent();
            }
            renderer->end_scene();
            int width{}, height{};
            require(renderer->read_back(&version_images[gpu], &width, &height) &&
                        width == 32 && height == 32 &&
                        version_images[gpu][16 * 32 + 8] == 0xffff0000 &&
                        version_images[gpu][16 * 32 + 24] == 0xff00ff00,
                    "One native flush aliased retained red/green texture versions");
            zvid::set_render3d(nullptr);
        }
        require(version_images[0] == version_images[1],
                "Retained texture versions differ from independent exact TL pixels");
    }
    {
        // A queued piece drawn into a scene that started after it was queued, then its texture
        // changes and an ordinary draw uses the new version.
        sdlfe::CoreCriticalAssets options;
        options.geometry = "partial";
        auto renderer = make_check_renderer(window, backend, {}, options);
        renderer->set_viewport(0, 0, 32, 32);
        zvid::set_render3d(renderer.get());
        renderer->begin_scene();
        renderer->clear(true, 0, 0, 255);
        const uint8_t red[]{255, 0, 0, 255};
        const uint8_t green[]{0, 255, 0, 255};
        const auto handle = renderer->create_texture(1, 1, red, 0);
        const auto other = renderer->create_texture(1, 1, red, 0);
        const auto draw_quad = [&](int texture, float centre) {
            const platform::TLVertex vertices[]{
                {centre - 4, 12, .5f, .5f, 0xffffffff, 0xff000000, 0, 0},
                {centre + 4, 12, .5f, .5f, 0xffffffff, 0xff000000, 1, 0},
                {centre + 4, 20, .5f, .5f, 0xffffffff, 0xff000000, 1, 1},
                {centre - 4, 20, .5f, .5f, 0xffffffff, 0xff000000, 0, 1}};
            platform::DrawState draw;
            draw.texture = texture;
            draw.blend = draw.alpha_modulate = true;
            draw.depth_write = false;
            draw.queue = platform::DrawQueue::Transparent;
            renderer->draw(platform::Primitive::kFan, vertices, 4, draw);
        };
        const float positions[]{-.5f, -.5f, 2, .5f, -.5f, 2, .5f, .5f, 2, -.5f, .5f, 2};
        const uint32_t indices[]{3, 2, 1, 0};
        const float uv[]{0, 0, 1, 0, 1, 1, 0, 1};
        auto resource = cc::geometry::register_resource(positions, 4, nullptr, 0,
                                                        {{4, indices, nullptr, uv, false, true}});
        std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        platform::ModelDrawContext context;
        context.model_to_camera = context.model_to_world = matrix.data();
        context.ordinary = true;
        context.near_z = context.clip_near = 1;
        context.far_z = 10;
        context.fx_near = context.fy_near = context.cy = 16;
        context.cx = 8;
        const std::vector<cc::geometry::TransparentPiece> pieces{{0, 0, 6, 4, 0x3f000000}};
        context.transparent_pieces = &pieces;
        cc::geometry::Material material;
        material.texture = handle;
        material.transparent = true;
        material.color = 0xffffffff;
        require(renderer->submit_model_geometry(resource, context, {material}, {}) ==
                    cc::geometry::Submission::submitted,
                "Texture change witness did not queue its model");
        draw_quad(other, 24);
        renderer->update_texture(other, 1, 1, red); // starts a new scene
        zvid::flush_transparent();
        renderer->update_texture(handle, 1, 1, green);
        draw_quad(handle, 24);
        renderer->end_scene();
        std::vector<uint32_t> image;
        int width{}, height{};
        require(renderer->read_back(&image, &width, &height) && width == 32 && height == 32 &&
                    image[16 * 32 + 8] == 0xffff0000 && image[16 * 32 + 24] == 0xff00ff00,
                "A texture change after a queued piece was drawn changed that piece");
        zvid::set_render3d(nullptr);
    }
    std::puts("Retained texture versions: red/update/green and differently sized handle reuse exact");
    if (!versions_only)
    std::puts("Sorted model alpha: exact independent CPU pixels, 0/85/255 texels, queue capacity "
              "and flush ownership passed; persistent texture snapshot reuse after lease retirement");
}

// The oracle is the real native draw table and queue, not emit_reference_geometry.
// Explicit packed values on the GPU side independently exercise its byte contract.
// Real model admission separately refuses lighting/fog/varying source attributes
// that the early boundary cannot prove (test_geometry_handoff.cpp).
void check_native_transparent_colours(SDL_Window *window, sdlfe::RendererBackend backend) {
    auto *previous = zvid::render3d();
    const auto buffers = zvid::draw_buffers();
    const auto device = zvid::device_state();
    const auto state = zvid::draw_state();
    const auto point = zvid::point_light();
    const auto fixes = zfix::options();
    struct Restore {
        std::function<void()> apply;
        ~Restore() { apply(); }
    } restore{[&] {
        zvid::set_render3d(previous);
        zvid::draw_buffers() = buffers;
        zvid::device_state() = device;
        zvid::draw_state() = state;
        zvid::point_light() = point;
        zfix::options() = fixes;
    }};
    enum class Variant { textured, lit, vertex_lit, white, projected };
    const char *names[]{"textured", "textured-lit", "textured-vertex-lit", "textured-white",
                        "projected"};
    const float positions[]{-1, -1, 2, 1, -1, 2, 1, 1, 2, -1, 1, 2};
    const uint32_t indices[]{3, 2, 1, 0};
    const float uv[]{0, 0, 1, 0, 1, 1, 0, 1};
    const auto resource = cc::geometry::register_resource(positions, 4, nullptr, 0,
                                                          {{4, indices, nullptr, uv, false, true}});
    std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    platform::ModelDrawContext context;
    context.model_to_camera = context.model_to_world = matrix.data();
    context.ordinary = true;
    context.near_z = context.clip_near = 1;
    context.far_z = 10;
    context.fx_near = context.fy_near = context.cx = context.cy = 16;
    const std::vector<cc::geometry::TransparentPiece> pieces{
        {0, 0, 6, 4, std::bit_cast<int32_t>(.5f)}};
    context.transparent_pieces = &pieces;
    for (auto variant :
         {Variant::textured, Variant::lit, Variant::vertex_lit, Variant::white, Variant::projected})
        for (bool fogged : {false, true})
            for (bool precision53 : {false, true})
                for (bool coloured_point : {false, true})
                    for (bool varying : {false, true}) {
                        zfix::options().fpu53 = precision53;
                        const uint32_t flags = uint32_t(fogged) | (coloured_point ? 4U : 0U);
                        // Fractions distinguish truncation, +0.5 rounding, magic rounding,
                        // clamping and opacity. A white source would hide the old defect.
                        zvid::WorkRecord work[4]{};
                        float projected[12];
                        for (unsigned i = 0; i < 4; ++i) {
                            work[i].darkness = .25f;
                            work[i].point = .5f;
                            work[i].fog = .375f;
                            work[i].color[0] = 96.25f;
                            work[i].color[1] = 160.75f;
                            work[i].color[2] = 224.5f;
                            projected[3 * i] = .5f;
                            projected[3 * i + 1] = .75f;
                            projected[3 * i + 2] = 1.25f;
                            if (varying) {
                                work[i].darkness = .125f * float(i + 1);
                                work[i].fog = .125f * float(i + 1);
                                work[i].color[0] += float(i * 11);
                                work[i].color[1] -= float(i * 7);
                            }
                        }
                        zvid::point_light().color[0] = 64;
                        zvid::point_light().color[1] = 128;
                        zvid::point_light().color[2] = 192;
                        std::array<uint32_t, 4> diffuse{};
                        std::array<uint32_t, 4> specular{};
                        const bool uses_fog =
                            fogged && variant != Variant::white && variant != Variant::textured;
                        for (unsigned i = 0; i < 4; ++i) {
                            diffuse[i] = (variant == Variant::projected ? 128U : 127U) << 24;
                            specular[i] = uses_fog
                                              ? uint32_t(int(255.5f - work[i].fog * 255.f)) << 24
                                              : 0xff000000;
                            for (unsigned channel = 0; channel < 3; ++channel) {
                                float value = work[i].color[channel];
                                bool magic = false;
                                if (variant == Variant::white) {
                                    value = 255;
                                } else if (variant == Variant::projected && coloured_point) {
                                    value = value * projected[3 * i + channel];
                                    magic = true;
                                } else if (variant == Variant::lit ||
                                           variant == Variant::vertex_lit) {
                                    float scale =
                                        1.f - work[variant == Variant::lit ? 0 : i].darkness;
                                    if (coloured_point) {
                                        const float intensity = .5f * (1.f / 255.f);
                                        scale =
                                            intensity * zvid::point_light().color[channel] + scale;
                                        magic = true;
                                    }
                                    value = scale * value;
                                }
                                const float shifted = value + .5f;
                                int packed =
                                    magic ? (precision53 ? int(std::nearbyint(double(shifted))) : 0)
                                          : int(shifted);
                                if (magic)
                                    packed = std::clamp(packed, 0, 255);
                                diffuse[i] |= uint32_t(packed) << (16 - 8 * channel);
                            }
                        }
                        const bool cpu_fallback = varying && variant != Variant::white;
                        const auto reason =
                            variant == Variant::textured
                                ? cc::geometry::CpuReason::transparent_vertex_colour
                                : cc::geometry::CpuReason::transparent_native_lighting;
                        std::array<std::vector<uint32_t>, 2> images;
                        for (unsigned gpu = 0; gpu < 2; ++gpu) {
                            sdlfe::CoreCriticalAssets options;
                            options.geometry = gpu ? "partial" : "cpu-reference";
                            options.lighting = "normal";
                            options.dynamic_lighting_explicit = options.dynamic_lighting = true;
                            auto renderer = make_check_renderer(window, backend, {}, options);
                            renderer->set_viewport(0, 0, 32, 32);
                            zvid::set_render3d(renderer.get());
                            zvid::device_state() = {};
                            zvid::device_state().primitive = 6;
                            zvid::draw_state() = {};
                            zvid::draw_state().fog = true;
                            renderer->set_fog_color(17, 89, 203);
                            renderer->begin_scene();
                            renderer->clear(true, 0, 0, 255);
                            const uint8_t texel[]{255, 255, 255, 85};
                            zvid::D3DTexture texture{renderer->create_texture(1, 1, texel, 0), 4, 1,
                                                     1};
                            if (gpu && !cpu_fallback) {
                                cc::geometry::Material material;
                                material.texture = texture.handle;
                                material.transparent = true;
                                material.color = diffuse[0];
                                material.specular = specular[0];
                                material.native_fog = uses_fog;
                                cc::geometry::Fog fog;
                                fog.color = {17.f / 255, 89.f / 255, 203.f / 255};
                                require(renderer->submit_model_geometry(resource, context,
                                                                        {material}, fog) ==
                                                cc::geometry::Submission::submitted &&
                                            zvid::transparent_queue().count == 1,
                                        "Native packed transparent GPU packet did not queue");
                            } else {
                                std::optional<zvid::CpuDrawDiagnosticScope> diagnostic;
                                if (cpu_fallback) {
                                    const auto name_id = renderer->note_cpu_model_geometry(
                                        reason, names[unsigned(variant)], {});
                                    diagnostic.emplace(
                                        platform::CpuDrawDiagnostic{reason, name_id});
                                }
                                platform::TLVertex vertices[]{{8, 8, .5f, .5f, 0, 0, 0, 0},
                                                              {24, 8, .5f, .5f, 0, 0, 1, 0},
                                                              {24, 24, .5f, .5f, 0, 0, 1, 1},
                                                              {8, 24, .5f, .5f, 0, 0, 0, 1}};
                                zvid::draw_buffers() = {vertices, work, nullptr};
                                switch (variant) {
                                case Variant::textured:
                                    zvid::draw_textured(4, &texture, .5f, 0);
                                    break;
                                case Variant::lit:
                                    zvid::draw_textured_lit(flags, 4, &texture, 0, .5f, 0);
                                    break;
                                case Variant::vertex_lit:
                                    zvid::draw_textured_vertex_lit(flags, 4, &texture, .5f, 0);
                                    break;
                                case Variant::white:
                                    zvid::draw_textured_white(4, &texture, 0, .5f, 0);
                                    break;
                                case Variant::projected:
                                    zvid::draw_projected(coloured_point ? projected : nullptr,
                                                         flags, 4, &texture, 0, .5f, 0);
                                    break;
                                }
                                require(zvid::transparent_queue().count == 1,
                                        "Native draw-table variant did not queue type 4");
                                for (unsigned i = 0; i < 4; ++i)
                                    require(vertices[i].diffuse == diffuse[i] &&
                                                vertices[i].specular == specular[i],
                                            "Native draw-table packed colour/fog differed from "
                                            "independent arithmetic");
                                zvid::draw_buffers() = buffers;
                            }
                            zvid::flush_transparent();
                            renderer->end_scene();
                            int width{}, height{};
                            require(renderer->read_back(&images[gpu], &width, &height) &&
                                        width == 32 && height == 32,
                                    "Native transparent variant lost its pixel fixture extent");
                            if (!gpu || cpu_fallback)
                                require(renderer->geometry_statistics()
                                                .cpu_census
                                                .at(cpu_fallback ? reason
                                                                 : cc::geometry::CpuReason::
                                                                       unlabelled_transparent)
                                                .draws == 1,
                                        "Native draw-table fallback escaped the CPU census");
                            require(renderer->geometry_statistics().transparent_gpu_pieces ==
                                        unsigned(gpu && !cpu_fallback),
                                    "Native variant counter claimed CPU fallback as GPU emission");
                            zvid::set_render3d(nullptr);
                        }
                        if (images[0] != images[1])
                            std::fprintf(
                                stderr,
                                "Native alpha variant=%s fog=%u fpu53=%u point=%u varying=%u\n",
                                names[unsigned(variant)], unsigned(fogged), unsigned(precision53),
                                unsigned(coloured_point), unsigned(varying));
                        require(images[0] == images[1], "Native draw-table/GPU packed transparent "
                                                        "pixels differed (zero tolerance)");
                    }
    std::puts("Native alpha: all five draw-table variants, lighting enabled, fog off/on, point "
              "off/on, fpu24/53, uniform GPU and counted varying CPU: exact pixels passed");
}

void check_native_alpha_arithmetic(SDL_Window *window, sdlfe::RendererBackend backend) {
    sdlfe::CoreCriticalAssets options;
    options.geometry = "partial";
    auto renderer = make_check_renderer(window, backend, {}, options);
    std::vector<std::uint32_t> words(4);
    words[0] = 5985;
    const auto add = [&](float x, float y) {
        words.push_back(std::bit_cast<std::uint32_t>(x));
        words.push_back(std::bit_cast<std::uint32_t>(y));
        words.resize(words.size() + 6);
        ++words[1];
    };
    for (float x : {0.f, -0.f, 1.f, -1.f, .5f, 126.5f, std::numeric_limits<float>::min(),
                    std::numeric_limits<float>::denorm_min(), std::nextafter(1.f, 0.f),
                    std::nextafter(1.f, 2.f)})
        for (float y : {1.f, -1.f, 2.f, 853.f, 16777215.f})
            add(x, y);
    add(std::bit_cast<float>(0x3fa4573bu), std::bit_cast<float>(0x3fa3393eu));
    std::uint32_t random = 5984;
    const auto next = [&] {
        random = random * 1664525u + 1013904223u;
        return random;
    };
    for (unsigned i = 0; i < 50000; ++i) {
        const float x =
            std::bit_cast<float>((next() & 0x807fffffu) | ((60u + next() % 130u) << 23));
        const float y =
            std::bit_cast<float>((next() & 0x807fffffu) | ((60u + next() % 130u) << 23));
        if (std::isfinite(x / y))
            add(x, y);
    }
    require(renderer->compute_native_alpha(words),
            "Native alpha exact arithmetic device contract unavailable");
    require(words[2] == 0, "Native alpha exact arithmetic refused a finite qualification row");
    for (unsigned i = 0; i < words[1]; ++i) {
        const unsigned p = 4 + 8 * i;
        const float x = std::bit_cast<float>(words[p]), y = std::bit_cast<float>(words[p + 1]);
        volatile float quotient = x / y;
        const float root = std::sqrt(std::abs(x));
        volatile double xx = double(x) * double(x), zz = double(y) * double(y);
        volatile double sum = xx + zz;
        const float hypot = float(std::sqrt(sum));
        if (words[p + 2] != std::bit_cast<std::uint32_t>(float(quotient)) ||
            words[p + 3] != std::bit_cast<std::uint32_t>(root) ||
            words[p + 4] != std::bit_cast<std::uint32_t>(hypot))
            std::fprintf(
                stderr,
                "Native alpha arithmetic row %u x=%a y=%a div=%a/%a sqrt=%a/%a hypot=%a/%a\n", i, x,
                y, std::bit_cast<float>(words[p + 2]), float(quotient),
                std::bit_cast<float>(words[p + 3]), root, std::bit_cast<float>(words[p + 4]),
                hypot);
        require(words[p + 2] == std::bit_cast<std::uint32_t>(float(quotient)),
                "Native alpha integer divide differs");
        require(words[p + 3] == std::bit_cast<std::uint32_t>(root),
                "Native alpha integer sqrt32 differs");
        require(words[p + 4] == std::bit_cast<std::uint32_t>(hypot),
                "Native alpha binary64 hypot differs");
        const auto rootBits = std::uint64_t(words[p + 5]) | (std::uint64_t(words[p + 6]) << 32);
        require(rootBits == std::bit_cast<std::uint64_t>(std::sqrt(sum)),
                "Native alpha binary64 root differs before float conversion");
    }
    std::printf("Native alpha integer division/sqrt32 and binary64 hypot: %u exact rows\n",
                words[1]);
    words.assign(4, 0);
    words[0] = 5986;
    const auto add64 = [&](double x, double y) {
        volatile double quotient = x / y;
        if (!std::isfinite(quotient))
            return;
        const auto xb = std::bit_cast<uint64_t>(x), yb = std::bit_cast<uint64_t>(y);
        words.insert(words.end(), {uint32_t(xb), uint32_t(xb >> 32), uint32_t(yb),
                                   uint32_t(yb >> 32), 0, 0, 0, 0});
        ++words[1];
    };
    for (double x : {0., -0., 1., -1., 126.5, std::numeric_limits<double>::min(),
                     std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max(),
                     std::nextafter(1., 0.), std::nextafter(1., 2.)})
        for (double y : {1., -1., 2., 3., 853., std::numeric_limits<double>::min(),
                         std::numeric_limits<double>::max()})
            add64(x, y);
    for (unsigned i = 0; i < 50000; ++i) {
        const auto xb = uint64_t(next()) | (uint64_t(next()) << 32);
        const auto yb = uint64_t(next()) | (uint64_t(next()) << 32);
        const double x = std::bit_cast<double>((xb & 0x800fffffffffffffULL) |
                                               (uint64_t(1 + next() % 2046) << 52));
        const double y = std::bit_cast<double>((yb & 0x800fffffffffffffULL) |
                                               (uint64_t(1 + next() % 2046) << 52));
        add64(x, y);
    }
    require(renderer->compute_native_alpha(words) && !words[2],
            "Native alpha binary64 division refused a finite row");
    for (unsigned i = 0; i < words[1]; ++i) {
        const auto p = 4 + i * 8;
        const double x = std::bit_cast<double>(uint64_t(words[p]) | (uint64_t(words[p + 1]) << 32));
        const double y =
            std::bit_cast<double>(uint64_t(words[p + 2]) | (uint64_t(words[p + 3]) << 32));
        volatile double quotient = x / y;
        require((uint64_t(words[p + 4]) | (uint64_t(words[p + 5]) << 32)) ==
                    std::bit_cast<uint64_t>(double(quotient)),
                "Native alpha binary64 integer division differs");
    }
    std::printf("Native alpha binary64 integer division: %u exact rows\n", words[1]);
}
