// Scenes prepared while the GPU still draws earlier ones must give the same picture as
// scenes that wait (#1150). Nothing is cleared after the first scene, and every scene
// blends its own shape, colour and texture over the last, so one scene drawn from
// another's buffers, or out of order, changes the final picture. All scenes share one
// texture whose texels change every time. With FXAA, each scene is a whole gameplay world,
// smoothed in a submission of its own.
std::vector<std::uint8_t> draw_scene_sequence(bool overlap, bool fxaa, unsigned &overlapped) {
  namespace vk = mw34::vkscene;
  constexpr unsigned width = 1024, height = 768;
  constexpr unsigned scene_count = 60;
  // Enough overdraw that the GPU is still busy when the next scene is prepared.
  constexpr unsigned layers = 40;
  // The renderer smooths with either FXAA or supersampling, not both.
  const vk::Renderer::Quality quality{fxaa ? 1U : 2U, 1, 1, fxaa};
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, quality);
  renderer.set_scene_overlap(overlap);
  for (unsigned scene_index = 0; scene_index < scene_count; ++scene_index) {
    if (fxaa)
      renderer.begin_gameplay_world();
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    if (scene_index == 0) {
      scene.clears.push_back({3, {0, 0, 0, 1}, 0, {{{0, 0}, {width, height}}}});
      scene.order.push_back({true, 0});
    }
    const float left = float(scene_index * 97 % 700), top = float(scene_index * 61 % 500);
    const float right = left + 324, bottom = top + 268;
    const std::uint32_t colour =
        0x20000000u | (scene_index * 0x35a7c1u + 0x40u) % 0x01000000u;
    // Scenes of different sizes make the buffers grow while earlier scenes are drawing.
    const unsigned quads = layers + scene_index % 7 * 30;
    std::vector<::platform::TLVertex> vertices;
    const auto corner = [&](float x, float y) {
      vertices.push_back({x, y, .5f, 1, colour, 0, (x - left) / 324, (y - top) / 268});
    };
    for (unsigned quad = 0; quad < quads; ++quad) {
      corner(left, top);
      corner(right, top);
      corner(left, bottom);
      corner(left, bottom);
      corner(right, top);
      corner(right, bottom);
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(vertices.data());
    scene.vertices.assign(bytes, bytes + vertices.size() * sizeof(vertices[0]));
    vk::Draw draw{};
    draw.count = unsigned(vertices.size());
    draw.texture = 0;
    draw.key = {1, 5, 6, 0, 8, 1, 1};
    draw.push.target[0] = width;
    draw.push.target[1] = height;
    draw.push.mode[0] = 2 | 4;  // Pre-transformed vertices, textured.
    draw.push.mode[1] = draw.push.mode[2] = 2;
    draw.scissor = {{0, 0}, {width, height}};
    constexpr unsigned texture_size = 64;
    std::vector<std::uint32_t> texels(texture_size * texture_size);
    for (unsigned texel = 0; texel < texels.size(); ++texel)
      texels[texel] = 0xff000000u | ((texel + scene_index) * 0x9e3779b1u >> 8);
    // The same key with a new content hash replaces the texels of the same image.
    scene.textures.push_back(vk::TextureRef{1, scene_index + 1, texture_size, texture_size,
                                            vk::TexFormat::rgba8888, {}, std::move(texels)});
    scene.draws.push_back(draw);
    scene.order.push_back({false, 0});
    renderer.render(scene, false, false);
    if (fxaa) {
      renderer.end_gameplay_world();
      renderer.finish_world();
    }
  }
  overlapped = unsigned(renderer.overlapped_scenes());
  std::vector<std::uint8_t> pixels;
  unsigned pixel_width = 0, pixel_height = 0;
  renderer.capture_fullres_bgra(pixels, pixel_width, pixel_height);
  require(!pixels.empty(), "The overlap check read no picture");
  return pixels;
}

// The same, for frames whose zoom view (the zoom window, and the HUD's 3D target display)
// copies the picture under it, and the depth around it for the lens flare (#1245), and whose
// HUD draws GPU-expanded 2D shapes. The zoom scene fades into that copy, and nothing is
// cleared after the first frame, so a copy taken too early or too late changes the pictures
// after it. Later frames cover earlier ones: only the last few decide the final picture.
std::vector<std::uint8_t> draw_zoom_sequence(bool overlap, unsigned &overlapped,
                                             unsigned &full_waits,
                                             const std::vector<std::uint32_t> *alpha = nullptr,
                                             bool gpu_alpha = true) {
  namespace vk = mw34::vkscene;
  using Purpose = ::platform::ProducerPurpose;
  constexpr unsigned width = 1024, height = 768, frame_count = 40;
  // Enough overdraw that the GPU is still busy when the copy is recorded.
  constexpr unsigned world_layers = 60;
  constexpr float near_depth = 8.f;
  const VkRect2D whole{{0, 0}, {width, height}};
  const VkRect2D zoom_rect{{256, 192}, {512, 384}};
  cc_mw3_re::RendererBridgeConfig config;
  config.world_scale_percent = 100;
  config.draw_distance = 1600;
  config.remaster_width = width;
  config.remaster_height = height;
  config.lens_flare = true;
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {2, 1, 1, false}, false, {},
                        alpha != nullptr, config);
  renderer.set_scene_overlap(overlap);

  const auto make_scene = [&](Purpose purpose, const VkRect2D &area, std::uint32_t colour,
                              unsigned layers, float distance, bool blend) {
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    const float left = float(area.offset.x), top = float(area.offset.y);
    const float right = left + float(area.extent.width), bottom = top + float(area.extent.height);
    std::vector<::platform::TLVertex> vertices;
    const auto corner = [&](float x, float y) {
      vertices.push_back({x, y, near_depth / distance, .5f, colour, 0, 0, 0});
    };
    for (unsigned layer = 0; layer < layers; ++layer) {
      corner(left, top);
      corner(right, top);
      corner(right, bottom);
      corner(left, top);
      corner(right, bottom);
      corner(left, bottom);
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(vertices.data());
    scene.vertices.assign(bytes, bytes + vertices.size() * sizeof(vertices[0]));
    vk::Draw draw{};
    draw.count = unsigned(vertices.size());
    draw.texture = -1;
    draw.key = {std::uint8_t(blend), 5, 6, 1, 8, 1, 1, 0};
    draw.push.target[0] = width;
    draw.push.target[1] = height;
    draw.push.target[2] = .5f;
    draw.push.mode[0] = 2;
    draw.push.mode[1] = draw.push.mode[2] = 2;
    draw.scissor = area;
    auto &view = draw.producer_view;
    view.present = true;
    view.purpose = purpose;
    view.canvas_available = true;
    view.canvas = {0, 0, int(width), int(height)};
    view.projection.near_z = near_depth;
    view.projection.fx_near = view.projection.fy_near = 100000.f;
    view.projection.cx = width * .5f;
    view.projection.cy = height * .5f;
    if (purpose == Purpose::WorldZoom) {
      view.camera_rect_available = true;
      view.camera_rect = {area.offset.x, area.offset.y, int(area.extent.width),
                          int(area.extent.height)};
    }
    scene.draws.push_back(draw);
    return scene;
  };

  const auto append_alpha = [&](vk::Scene &scene) {
    if (!alpha)
      return;
    namespace abi = cc::geometry::alpha;
    const auto polygon = (*alpha)[abi::polygon_offset];
    vk::Draw draw = scene.draws.front();
    draw.count = (*alpha)[polygon + abi::output_count];
    draw.texture = -1;
    draw.key = {1, 5, 6, 1, 8, 0, 1};
    if (gpu_alpha) {
      draw.native_alpha = vk::Renderer::queue_native_alpha_output(*alpha);
      draw.native_alpha_vertex_offset = VkDeviceSize((*alpha)[polygon + abi::output]) * 4;
      draw.native_alpha_index_offset = VkDeviceSize((*alpha)[polygon + abi::output_indices]) * 4;
      draw.native_alpha_canvas = {0, 0, 32, 32};
    } else {
      draw.first = unsigned(scene.vertices.size() / sizeof(::platform::TLVertex));
      const auto start = scene.vertices.size();
      scene.vertices.resize(start + draw.count * sizeof(::platform::TLVertex));
      for (unsigned index = 0; index < draw.count; ++index) {
        ::platform::TLVertex vertex;
        std::memcpy(&vertex, alpha->data() + (*alpha)[polygon + abi::output] + index * 8,
                    sizeof(vertex));
        vertex.sx = vertex.sx * width / 32.f;
        vertex.sy = vertex.sy * height / 32.f;
        std::memcpy(scene.vertices.data() + start + index * sizeof(vertex), &vertex, sizeof(vertex));
      }
    }
    scene.order.push_back({false, unsigned(scene.draws.size())});
    scene.draws.push_back(std::move(draw));
  };

  // Making images and growing buffers needs full waits. Seven scenes a frame take turns with
  // ten scene sets, so after ten frames every set has held every scene and stops growing.
  constexpr unsigned warm_up_frames = 12;
  std::uint64_t waits_before = 0;
  VkBuffer previous_hud_buffer{};
  for (unsigned frame = 0; frame < frame_count; ++frame) {
    if (frame == warm_up_frames)
      waits_before = renderer.full_waits();
    renderer.begin_gameplay_world();
    const VkRect2D shape{{int(frame * 97 % 600), int(frame * 61 % 400)}, {424, 368}};
    const std::uint32_t colour = 0x20000000u | (frame * 0x35a7c1u + 0x40u) % 0x01000000u;
    auto world = make_scene(Purpose::MainWorld, shape, colour, world_layers, 500.f, true);
    if (frame == 0) {
      world.clears.push_back({3, {.2f, .1f, .3f, 1}, 0, {whole}});
      world.order.push_back({true, 0});
    }
    world.order.push_back({false, 0});
    append_alpha(world);
    renderer.render(world, false, false);

    const std::array<float, 4> bounds{float(zoom_rect.offset.x), float(zoom_rect.offset.y),
                                      float(zoom_rect.extent.width),
                                      float(zoom_rect.extent.height)};
    renderer.capture_zoom_flare_depth(true, bounds);
    // At 1550 m of 1600 the range fade shows mostly the copied picture.
    auto zoom = make_scene(Purpose::WorldZoom, zoom_rect, 0xff000000u | (frame * 0x1b873593u >> 8),
                           1, 1550.f, false);
    zoom.clears.push_back({2, {}, 0, {zoom_rect}});
    zoom.order.push_back({true, 0});
    zoom.order.push_back({false, 0});
    append_alpha(zoom);
    renderer.render(zoom, false, false);
    require(renderer.zoom_backdrop_resident_for_test(),
            "The overlap check's zoom scene copied no picture");
    renderer.capture_zoom_flare_depth(false, bounds);

    mw34::flare::Frame flare;
    flare.sources.push_back({{.5f, .5f}, {1.f, .8f, .5f}, 0.f, .2f, 0U, true});
    renderer.draw_lens_flares(flare);
    renderer.end_gameplay_world();

    // Each frame's rectangle is somewhere else, so drawing another frame's records shows.
    vk::Scene hud{};
    hud.width = width;
    hud.height = height;
    hud.has_depth = true;
    hud.hud = true;
    cc::geometry::Screen2DRecord rectangle{};
    const float left = float(frame * 131 % 800), top = float(frame * 89 % 600);
    const float corners[4]{left, top, left + 200, top + 150};
    std::copy_n(corners, 4, rectangle.data0);
    rectangle.data1[0] = .5f;
    rectangle.data1[1] = 1.f;
    rectangle.diffuse = 0xc0000000u | (frame * 0x5bd1e9u + 0x80u) % 0x01000000u;
    rectangle.kind_flags = std::uint32_t(cc::geometry::Screen2DKind::rect);
    hud.screen_2d_records.push_back(rectangle);
    vk::Draw shape_draw{};
    shape_draw.count = 1;
    shape_draw.texture = -1;
    shape_draw.key = {1, 5, 6, 1, 8, 0, 1, 0};
    shape_draw.push.target[0] = width;
    shape_draw.push.target[1] = height;
    shape_draw.push.mode[0] = shape_draw.push.mode[1] = shape_draw.push.mode[2] = 2;
    shape_draw.scissor = whole;
    shape_draw.screen_2d = true;
    shape_draw.screen_2d_vertex_count = 6;
    shape_draw.screen_2d_clip = {0.f, float(width), 0.f, float(height)};
    shape_draw.screen_2d_viewport = {0.f, 0.f, float(width), float(height)};
    hud.draws.push_back(shape_draw);
    hud.order.push_back({false, 0});
    renderer.render(hud, false, false);
    // On a fast GPU the last HUD may be finished by now, and sharing its buffer would not
    // change the picture. So compare the buffers too.
    require(!overlap || renderer.screen_2d_buffer_for_test() != previous_hud_buffer,
            "Two overlapping HUD scenes wrote their 2D shapes to the same buffer");
    previous_hud_buffer = renderer.screen_2d_buffer_for_test();
  }
  full_waits = unsigned(renderer.full_waits() - waits_before);
  overlapped = unsigned(renderer.overlapped_scenes());
  std::vector<std::uint8_t> pixels;
  unsigned pixel_width = 0, pixel_height = 0;
  renderer.capture_fullres_bgra(pixels, pixel_width, pixel_height);
  require(!pixels.empty(), "The zoom overlap check read no picture");
  return pixels;
}

void check_zoom_scene_overlap() {
  unsigned waited = 0, overlapped = 0, waits_without_overlap = 0, waits_with_overlap = 0;
  const auto expected = draw_zoom_sequence(false, waited, waits_without_overlap);
  const auto actual = draw_zoom_sequence(true, overlapped, waits_with_overlap);
  require(waited == 0, "Zoom scenes overlapped with the overlap off");
  std::printf("Zoom scenes prepared while the GPU was drawing: %u, full waits %u (%u without)\n",
              overlapped, waits_with_overlap, waits_without_overlap);
  require(waits_without_overlap > 0 && waits_with_overlap == 0,
          "Frames with a zoom view waited for the whole GPU with the overlap on");
  require(overlapped >= 10, "Zoom scenes did not overlap with the overlap on");
  const std::set<std::uint8_t> levels(expected.begin(), expected.end());
  require(levels.size() > 32, "The zoom overlap check drew almost nothing");
  require(expected == actual, "Overlapped zoom scenes drew a different picture");
}

// The same, with rain on the cockpit glass. Every scene steps the one shared set of drops
// and shows it over its own background, so a step that ran early, twice or on memory being
// replaced changes the picture. The glass changes shape halfway, which replaces that memory.
std::vector<std::uint8_t> draw_canopy_sequence(bool overlap, unsigned &overlapped) {
  namespace vk = mw34::vkscene;
  constexpr unsigned width = 1024, height = 768, scene_count = 60;
  // Enough overdraw that the GPU is still busy when the next scene is prepared.
  constexpr unsigned layers = 60;
  const VkRect2D whole{{0, 0}, {width, height}};
  cc_mw3_re::RendererBridgeConfig config;
  config.world_rain = true;
  config.canopy_drops = true;
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {2, 1, 1, false}, false, {}, false,
                        config);
  renderer.set_scene_overlap(overlap);
  for (unsigned scene_index = 0; scene_index < scene_count; ++scene_index) {
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    if (scene_index == 0) {
      scene.clears.push_back({3, {.2f, .4f, .6f, 1}, 0, {whole}});
      scene.order.push_back({true, 0});
    }
    std::vector<::platform::TLVertex> vertices;
    const auto add_quad = [&](std::uint32_t colour, float first_u) {
      const auto corner = [&](float u, float v) {
        vertices.push_back({u * width, v * height, .5f, 1, colour, 0, first_u + u, v});
      };
      corner(0, 0);
      corner(1, 0);
      corner(0, 1);
      corner(0, 1);
      corner(1, 0);
      corner(1, 1);
    };
    const std::uint32_t colour =
        0x08000000u | (scene_index * 0x35a7c1u + 0x404040u) % 0x01000000u;
    for (unsigned layer = 0; layer < layers; ++layer)
      add_quad(colour, 0);
    const unsigned background_vertices = unsigned(vertices.size());
    add_quad(0xff8080acu, mw34::world_rain::kCanopyFieldU);
    const auto *bytes = reinterpret_cast<const unsigned char *>(vertices.data());
    scene.vertices.assign(bytes, bytes + vertices.size() * sizeof(vertices[0]));

    vk::Draw background{};
    background.count = background_vertices;
    background.texture = -1;
    background.key = {1, 5, 6, 0, 8, 1, 1};
    background.push.target[0] = width;
    background.push.target[1] = height;
    background.push.mode[0] = 2;  // Pre-transformed vertices.
    background.push.mode[1] = background.push.mode[2] = 2;
    background.scissor = whole;
    vk::Draw glass = background;
    glass.first = background_vertices;
    glass.count = 6;
    glass.push.mode[0] |= mw34::world_rain::kRainFlag;
    glass.scene_color = true;
    glass.canopy_glass = true;
    scene.draws.push_back(background);
    scene.draws.push_back(glass);
    scene.order.push_back({false, 0});
    scene.order.push_back({false, 1});

    scene.canopy_update.active = true;
    scene.canopy_update.dt = 1.f / 30.f;
    scene.canopy_update.intensity = 1.f;
    scene.canopy_update.forward = 12.f;
    scene.canopy_update.turn = .4f;
    scene.canopy_update.aspect = scene_index < scene_count / 2 ? 16.f / 9.f : 2.4f;
    scene.canopy_update.reset = scene_index == 0 ? 1u : 0u;
    scene.canopy_update.seed = 0x9e3779b9u;
    scene.canopy_update.step_index = scene_index;
    renderer.render(scene, false, false);
  }
  overlapped = unsigned(renderer.overlapped_scenes());
  std::vector<std::uint8_t> pixels;
  unsigned pixel_width = 0, pixel_height = 0;
  renderer.capture_fullres_bgra(pixels, pixel_width, pixel_height);
  const auto drops = renderer.probe_canopy_for_test();
  require(drops.compute_dispatches == scene_count && drops.bead_texels > 0,
          "The canopy overlap check made no drops");
  return pixels;
}

void check_canopy_scene_overlap() {
  unsigned waited = 0, overlapped = 0;
  const auto expected = draw_canopy_sequence(false, waited);
  const auto actual = draw_canopy_sequence(true, overlapped);
  require(waited == 0, "Cockpit rain scenes overlapped with the overlap off");
  std::printf("Cockpit rain scenes prepared while the GPU was drawing: %u\n", overlapped);
  require(overlapped >= 10, "Cockpit rain scenes did not overlap with the overlap on");
  const std::set<std::uint8_t> levels(expected.begin(), expected.end());
  require(levels.size() > 32, "The canopy overlap check drew almost nothing");
  require(expected == actual, "Overlapped cockpit rain scenes drew a different picture");
}

void check_scene_overlap(SDL_Window *window, sdlfe::RendererBackend backend) {
  for (const bool fxaa : {false, true}) {
    unsigned waited = 0, overlapped = 0;
    const auto expected = draw_scene_sequence(false, fxaa, waited);
    const auto actual = draw_scene_sequence(true, fxaa, overlapped);
    require(waited == 0, "Scenes overlapped with the overlap off");
    std::printf("Scenes prepared while the GPU was drawing: %u, FXAA %s\n", overlapped,
                fxaa ? "on" : "off");
    // How many depends on the machine's speed, but some must.
    require(overlapped >= 10, "Scenes did not overlap with the overlap on");
    const std::set<std::uint8_t> levels(expected.begin(), expected.end());
    require(levels.size() > 32, "The overlap check drew almost nothing");
    require(expected == actual, "Overlapped scenes drew a different picture");
  }
  check_zoom_scene_overlap();
  check_canopy_scene_overlap();
  if (std::getenv("MW3_CC_SCENE_OVERLAP"))
    return;  // Someone chose, so there is no default to check.
  const bool threads_before = threaded_checks;
  for (const bool threaded : {false, true}) {
    threaded_checks = threaded;
    const auto host = make_check_renderer(window, backend);
    threaded_checks = threads_before;
    require(cc_mw3_re::testing::scene_overlap(*host) == threaded,
            "Scenes must overlap by default with the render thread, and only then");
  }
}

// Sorted world polygons and the zoom view must share neither slot uploads nor
// arena generations, including the frame's neighbouring HUD shape draws.
void check_native_alpha_zoom_overlap(const std::vector<std::uint32_t> &input) {
  unsigned ignored{}, waits{}, overlapped{}, overlap_waits{};
  const auto reference = draw_zoom_sequence(false, ignored, waits, &input, false);
  const auto serial = draw_zoom_sequence(false, ignored, waits, &input, true);
  const auto concurrent = draw_zoom_sequence(true, overlapped, overlap_waits, &input, true);
  require(reference == serial && reference == concurrent,
          "Sorted native alpha with an open zoom view changed pixels");
  require(waits > 0 && overlap_waits == 0 && overlapped >= 10,
          "Sorted native alpha with an open zoom view added full waits or lost overlap");
  std::printf("Native alpha zoom: exact CPU/serial/overlap pixels; %u overlapped, %u full waits\n",
              overlapped, overlap_waits);
}
