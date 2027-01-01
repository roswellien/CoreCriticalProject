// Night Visibility (#1283): the finished world gets brighter, black and white stay put, the
// HUD keeps its own brightness and a frame is never brightened twice.
constexpr unsigned night_check_width = 640, night_check_height = 480;
// The HUD panel covers the bottom third.
constexpr unsigned night_check_hud_top = 320;
// World grey levels, drawn as equal vertical bands from left to right.
constexpr std::array<unsigned, 4> night_check_greys{0, 16, 96, 255};
constexpr unsigned night_check_hud_grey = 16;

struct NightVisibilityFrame {
  std::vector<std::uint8_t> pixels;
  unsigned width{}, height{};
  std::uint64_t passes{};
  // The blue channel; every quad here is grey.
  int at(unsigned x, unsigned y) const {
    const std::size_t column = std::size_t(x) * width / night_check_width;
    const std::size_t row = std::size_t(y) * height / night_check_height;
    return pixels[(row * width + column) * 4];
  }
  int band(std::size_t index) const {
    const unsigned band_width = night_check_width / unsigned(night_check_greys.size());
    return at(unsigned(index) * band_width + band_width / 2, night_check_hud_top / 2);
  }
  int hud() const { return at(night_check_width / 2, night_check_hud_top + 40); }
};

mw34::vkscene::Scene make_night_check_scene(float left, float top, float right, float bottom,
                                            unsigned grey) {
  mw34::vkscene::Scene scene{};
  scene.width = night_check_width;
  scene.height = night_check_height;
  scene.has_depth = true;
  const std::uint32_t colour = 0xff000000u | grey << 16 | grey << 8 | grey;
  const auto corner = [&](float x, float y) {
    return ::platform::TLVertex{x, y, .5f, 1, colour, 0, 0, 0};
  };
  const ::platform::TLVertex vertices[] = {corner(left, top),    corner(right, top),
                                           corner(left, bottom), corner(left, bottom),
                                           corner(right, top),   corner(right, bottom)};
  const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
  scene.vertices.assign(bytes, bytes + sizeof(vertices));
  mw34::vkscene::Draw draw{};
  draw.count = 6;
  draw.texture = -1;
  draw.key = {0, 5, 6, 1, 8, 1, 1};
  draw.push.target[0] = night_check_width;
  draw.push.target[1] = night_check_height;
  draw.push.mode[0] = 2;  // Pre-transformed vertices, untextured.
  draw.push.mode[1] = draw.push.mode[2] = 2;
  draw.scissor = {{0, 0}, {night_check_width, night_check_height}};
  scene.draws.push_back(draw);
  scene.order.push_back({false, 0});
  return scene;
}

NightVisibilityFrame draw_night_visibility_frame(const char *level, bool fxaa, bool lens_flare,
                                                 unsigned world_scale) {
  namespace vk = mw34::vkscene;
  cc_mw3_re::RendererBridgeConfig config;
  config.world_scale_percent = world_scale;
  config.remaster_width = night_check_width;
  config.remaster_height = night_check_height;
  config.lens_flare = lens_flare;
  config.night_visibility_gain = mw34::night_visibility::shadow_gain(level);
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, fxaa}, false, {}, false,
                        config);
  // Two frames: the second must not inherit anything from the first.
  for (unsigned frame = 0; frame < 2; ++frame) {
    renderer.begin_gameplay_world();
    const float band_width = float(night_check_width) / float(night_check_greys.size());
    for (std::size_t band = 0; band < night_check_greys.size(); ++band) {
      auto scene = make_night_check_scene(float(band) * band_width, 0, float(band + 1) * band_width,
                                          night_check_height, night_check_greys[band]);
      if (band == 0) {
        scene.clears.push_back(
            {3, {0, 0, 0, 1}, 0, {{{0, 0}, {night_check_width, night_check_height}}}});
        scene.order.insert(scene.order.begin(), {true, 0});
      }
      renderer.render(scene, false, false);
    }
    renderer.end_gameplay_world();
    auto hud = make_night_check_scene(0, night_check_hud_top, night_check_width, night_check_height,
                                      night_check_hud_grey);
    hud.hud = true;
    renderer.render(hud, false, false);
    // Presenting a frame ends its gameplay world again.
    renderer.end_gameplay_world();
  }
  NightVisibilityFrame result;
  renderer.capture_fullres_bgra(result.pixels, result.width, result.height);
  result.passes = renderer.night_visibility_passes;
  require(!result.pixels.empty(), "The night visibility check read no picture");
  return result;
}

void check_night_visibility_mode(bool fxaa, bool lens_flare, unsigned world_scale) {
  const auto off = draw_night_visibility_frame("off", fxaa, lens_flare, world_scale);
  require(off.passes == 0, "Night Visibility drew a pass while off");
  for (std::size_t band = 0; band < night_check_greys.size(); ++band)
    require(std::abs(off.band(band) - int(night_check_greys[band])) <= 1,
            "Night Visibility changed the picture while off");
  auto darker = off;
  for (const char *level : {"low", "medium", "high"}) {
    const auto lit = draw_night_visibility_frame(level, fxaa, lens_flare, world_scale);
    require(lit.passes == 2, "Night Visibility must draw once for each frame");
    require(lit.band(0) == 0, "Night Visibility lifted black");
    require(lit.band(3) == 255, "Night Visibility changed white");
    require(lit.hud() == off.hud(), "Night Visibility brightened the HUD");
    const float gain = mw34::night_visibility::shadow_gain(level);
    for (std::size_t band : {std::size_t(1), std::size_t(2)}) {
      require(lit.band(band) > darker.band(band), "A higher level must be brighter");
      const float expected =
          mw34::night_visibility::brighten(float(off.band(band)) / 255.f, gain) * 255.f;
      // The noise that hides banding moves a pixel by up to half of (gain - 1) steps.
      require(std::abs(float(lit.band(band)) - expected) <= (gain - 1.f) * .5f + 1.f,
              "Night Visibility did not follow its brightness curve");
    }
    darker = lit;
  }
}

// The whole path from the command-line value, with dynamic lighting off.
void check_night_visibility_option(SDL_Window *window, sdlfe::RendererBackend backend) {
  const auto draw = [&](const char *level) {
    sdlfe::CoreCriticalAssets assets;
    assets.night_visibility = level;
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, night_check_width, night_check_height);
    renderer->begin_gameplay_world();
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 16, 80, .5f, 0xff202020, {});
    renderer->end_scene();
    renderer->end_gameplay_world();
    std::vector<std::uint32_t> pixels;
    int width = 0, height = 0;
    require(renderer->read_back(&pixels, &width, &height),
            "The night visibility option check did not read back");
    std::uint64_t total = 0;
    for (const auto pixel : pixels)
      total += pixel & 0xffu;
    return total;
  };
  const auto off = draw("off");
  require(off > 0 && draw("high") > off * 2, "--cc-night-visibility did not brighten the world");
}

void check_night_visibility(SDL_Window *window, sdlfe::RendererBackend backend) {
  for (const bool fxaa : {false, true})
    for (const bool lens_flare : {false, true})
      for (const unsigned world_scale : {100U, 75U})
        check_night_visibility_mode(fxaa, lens_flare, world_scale);
  check_night_visibility_option(window, backend);
  bool rejected = false;
  try {
    mw34::night_visibility::shadow_gain("bright");
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  require(rejected, "An unknown night visibility level was accepted");
  std::fprintf(stderr, "check_night_visibility: passed\n");
}
