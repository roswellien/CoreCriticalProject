void check_lens_flare_policy() {
  namespace flare = mw34::flare;
  using mw34::campaign::resolve_mission_lighting;
  sdlfe::CoreCriticalAssets assets;
  require(assets.empty(), "Default flare policy must retain plain SDL compatibility");
  assets.dynamic_lighting_explicit = true;
  for (const bool dynamic_lighting : {false, true}) {
    assets.dynamic_lighting = dynamic_lighting;
    assets.lens_flare_explicit = false;
    const auto config = cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, {}, assets);
    require(config.lens_flare == dynamic_lighting,
            "Lens flare did not follow the explicit dynamic lighting toggle");
    for (const bool flare_override : {false, true}) {
      assets.lens_flare_explicit = true;
      assets.lens_flare = flare_override;
      const auto overridden = cc_mw3_re::configure_bridge(
          sdlfe::RendererBackend::core_critical_wsi, {}, assets);
      require(overridden.lens_flare == flare_override,
              "The development lens flare override did not win");
    }
  }
  assets = {};
  assets.lens_flare_explicit = true;
  require(!assets.empty(), "An explicit flare override must require the Vulkan backend");
  ::platform::ProducerView view{};
  view.canvas_available = true;
  view.canvas = {10, 20, 400, 200};
  // A camera looking along +X, with a large world translation. Project
  // against the rendered projection center inside an offset, wide canvas.
  view.camera[2] = -1;
  view.camera[4] = 1;
  view.camera[6] = 1;
  view.camera[9] = 10000;
  view.projection.near_z = 4;
  view.projection.fx_near = 25;
  view.projection.fy_near = 20;
  view.projection.cx = 230;
  view.projection.cy = 110;
  const std::array<float, 4> direction{1, .25f, -.5f, 0};
  const auto output = flare::project_sun(direction, view, {800, 400});
  const auto ssaa = flare::project_sun(direction, view, {1600, 400});
  require(output && ssaa && output->x == 540 && output->y == 220 &&
              ssaa->x == 1080 && ssaa->y == 220,
          "Sun projection did not use the rendered camera, canvas, or asymmetric SSAA");
  require(!flare::project_sun({-1, -.25f, .5f, 0}, view, {1600, 400}),
          "A direction behind the camera projected a sun flare");
  require(flare::edge_fade({.5f, .5f}) == 1 && flare::edge_fade({-.01f, .5f}) == 0 &&
              flare::edge_fade({.04f, .5f}) > 0 && flare::edge_fade({.04f, .5f}) < 1,
          "Lens flare edge fade must taper to zero as the source leaves the view");

  const auto response = [](int step_ms) {
    float value = 0;
    for (int remaining = 100; remaining > 0; remaining -= step_ms)
      value += (1.f - value) * flare::smoothing_weight(std::min(remaining, step_ms) * .001f);
    return value;
  };
  const float fast = response(8), slow = response(33);
  require(fast > .7f && slow < .8f && std::abs(fast - slow) <= fast * .01f &&
              flare::smoothing_weight(.033f) > 0 && flare::smoothing_weight(.033f) < 1,
          "Lens flare visibility changed with frame rate or stepped instantly");

  struct MissionCase {
    const char *name;
    bool governed_sun, active;
  };
  constexpr MissionCase missions[] = {{"c1m1", true, true}, {"c2m1", true, true},
                         {"c4m3", true, true}, {"c1m2", true, false},
                         {"c1m3", true, false}, {"c1m4", true, false},
                         {"c2m2", true, false}, {"c2m3", true, false}, {"c2m4", true, false},
                         {"c4m1", true, false}, {"c4m2", true, false},
                         {"c4m4", false, false}, {"c4m5", false, false}, {"c4m6", false, false},
                         {"c3m1", false, false}, {"c3m6", false, false}, {"t1m2", false, false},
                         {"unknown", true, false}};
  for (const auto &test : missions) {
    const auto mission = resolve_mission_lighting(test.name);
    require(flare::mission_sun_glare(true, mission.has_profile, test.governed_sun,
                                   mission.policy.sky_source) == test.active,
            test.name);
    require(!flare::mission_sun_glare(false, mission.has_profile, test.governed_sun,
                                    mission.policy.sky_source),
            "Campaign lighting off enabled a sun glare");
  }
  require(!flare::mission_sun_glare(true, true, true, mw34::campaign::SkySource::ClearNight),
          "A night sky enabled sun glare even with a governed sun light");

  flare::LampSlots slots;
  slots.begin_frame();
  require(slots.touch(0) == true && slots.touch(1) == true && !slots.touch(0).has_value(),
          "New lamp slots did not start at zero or allowed duplicates");
  slots.finish_frame();
  slots.begin_frame();
  require(slots.touch(1) == false, "A continuing lamp lost its history");
  slots.finish_frame();
  slots.begin_frame();
  require(slots.touch(0) == true, "A reappearing lamp reused stale visibility");
}

void check_lens_flare_depth() {
  namespace vk = mw34::vkscene;
  namespace flare = mw34::flare;
  cc_mw3_re::RendererBridgeConfig config;
  config.lens_flare = true;
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {2, 1, 1, false},
                        false, {}, false, config);
  renderer.set_lens_flare_sky(true);
  constexpr unsigned width = 128, height = 96;
  std::uint64_t generation = 0;
  const auto draw = [&](unsigned blocked, bool lamp, bool reset, float weight) {
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    scene.clears.push_back({3, {0, 0, 0, 1}, 0, {{{0, 0}, {width, height}}}});
    scene.order.push_back({true, 0});
    // Sky has a nonzero reversed depth in the live renderer. A fabricated sky
    // surface here exercises the same GPU capture and comparison, with an
    // independent, nearer depth-only occluder covering part of the sample disc.
    const auto corner = [](float x, float y) {
      return ::platform::TLVertex{x, y, .1f, 1, 0xff000000, 0, 0, 0};
    };
    const ::platform::TLVertex vertices[] = {
        corner(-1, -1), corner(width, -1), corner(-1, height),
        corner(-1, height), corner(width, -1), corner(width, height)};
    const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
    scene.vertices.assign(bytes, bytes + sizeof(vertices));
    vk::Draw sky{};
    sky.count = 6;
    sky.texture = -1;
    sky.key = {0, 5, 6, 1, 7, 1, 1};
    sky.push.target[0] = width;
    sky.push.target[1] = height;
    sky.push.mode[0] = 2;
    sky.push.mode[1] = sky.push.mode[2] = 2;
    sky.scissor = {{0, 0}, {width, height}};
    sky.native_sky = true;
    sky.producer_view.present = true;
    sky.producer_view.purpose = ::platform::ProducerPurpose::MainWorld;
    sky.producer_view.producer_generation = ++generation;
    sky.producer_view.mission_epoch = 1;
    scene.draws.push_back(sky);
    scene.order.push_back({false, 0});
    if (blocked) {
      scene.clears.push_back({2, {}, .8f, {{{0, 0}, {blocked, height}}}});
      scene.order.push_back({true, 1});
    }
    renderer.render(scene, false, false);
    flare::Frame frame;
    frame.sources.push_back({{.5f, .5f}, {1, .8f, .5f}, lamp ? .25f : 0.f,
                             1, lamp ? 1U : 0U, reset});
    frame.world_view = generation;
    frame.weight = weight;
    renderer.draw_lens_flares(frame);
    std::vector<std::uint8_t> pixels;
    unsigned w = 0, h = 0;
    renderer.capture_fullres_bgra(pixels, w, h);
    require(w == 2 * width && h == height && pixels.size() == std::size_t(w) * h * 4,
            "Lens flare output did not retain the asymmetric SSAA raster");
    return int(pixels[(std::size_t(h / 2) * w + w / 2) * 4 + 2]);
  };
  for (const bool lamp : {false, true}) {
    const int clear = draw(0, lamp, true, 1.f);
    const int covered = draw(width, lamp, false, .5f);
    const int half = draw(width / 2, lamp, true, 1.f);
    const int hidden = draw(width, lamp, true, 1.f);
    require(clear > 20 && covered > 0 && hidden == 0 &&
                std::abs(covered * 2 - clear) <= 2 && half > clear / 3 && half < 2 * clear / 3,
            "GPU flare visibility did not respond to fractional depth coverage and history");
  }
}

void check_lens_flare_host(SDL_Window *window, sdlfe::RendererBackend backend) {
  static unsigned guest_sprites = 0;
  auto &nodes = zcls::lists().list[zcls::kAllNodes];
  struct Restore {
    ::platform::Render3D *renderer;
    zrndr::FlareHooks hooks;
    std::unique_ptr<zrndr::Flares> flares;
    zcls::List &list;
    zcls::List saved;
    ~Restore() {
      zvid::set_render3d(renderer);
      zrndr::flare_hooks() = hooks;
      zrndr::flares() = *flares;
      list = saved;
    }
  } restore{zvid::render3d(), zrndr::flare_hooks(),
            std::make_unique<zrndr::Flares>(zrndr::flares()), nodes, nodes};

  zmod::Light light{};
  const int32_t active = 1;
  const float full = 20, gone = 100;
  std::memcpy(light.raw + 0x3c, &active, sizeof(active));
  std::memcpy(light.raw + 0x44, &full, sizeof(full));
  std::memcpy(light.raw + 0x48, &gone, sizeof(gone));
  zmod::Model model{};
  std::memcpy(model.header + 0x20, &active, sizeof(active));
  model.lights = &light;
  zcls::Node lamp{};
  lamp.model = &model;
  zcls::ListItem item{&lamp, nullptr, nullptr, 0};
  nodes = {&item, &item, 0};

  zcls::World world{};
  zcls::Node world_node{};
  world_node.data = &world;
  zcls::Camera camera{};
  camera.nodes[0] = &world_node;
  zrndr::flares() = {};
  zrndr::flares().on = 1;
  const float world_point[]{0, 0, 4};
  const float screen_point[]{64, 48, .25f};
  zrndr::flare_add(world_point, screen_point, 0xffff, light.raw + 0x30);
  zrndr::flare_hooks().sprite = [](const float *, const zimg::TextureEntry *, float, float, int32_t) {
    ++guest_sprites;
  };
  zvid::set_render3d(nullptr);
  guest_sprites = 0;
  zcls::camera_draw_flares(&camera, 0);
  require(guest_sprites == 4, "The legacy sprite fixture failed to draw without a host");

  require(SDL_SetWindowSize(window, 128, 96), "Could not size the lens flare fixture");
  struct FlareCase {
    bool dynamic_lighting, override_explicit, override_value, enabled;
  };
  constexpr FlareCase cases[] = {{true, false, false, true},
                                {false, false, false, false},
                                {true, true, false, false},
                                {false, true, true, true}};
  for (const auto &test : cases) {
    sdlfe::CoreCriticalAssets assets;
    assets.dynamic_lighting_explicit = true;
    assets.dynamic_lighting = test.dynamic_lighting;
    assets.lens_flare_explicit = test.override_explicit;
    assets.lens_flare = test.override_value;
    auto renderer = make_check_renderer(window, backend, {}, assets);
    zvid::set_render3d(renderer.get());
    renderer->set_viewport(0, 0, 128, 96);
    renderer->mission_scene_changed({}, true);
    ::platform::ProducerView view{};
    view.present = view.canvas_available = true;
    view.canvas = {0, 0, 128, 96};
    view.purpose = ::platform::ProducerPurpose::MainWorld;
    view.producer_generation = view.mission_epoch = 1;
    view.projection.near_z = 1;
    guest_sprites = 0;
    renderer->clear(true, 0, 0, 0);
    zrndr::flare_hooks().world(view, 0, 1);
    zcls::camera_draw_flares(&camera, 0);
    std::vector<std::uint32_t> pixels;
    int w = 0, h = 0;
    require(renderer->read_back(&pixels, &w, &h), "Lens flare fixture did not read back a frame");
    const bool lit = std::any_of(pixels.begin(), pixels.end(),
                                 [](std::uint32_t pixel) { return (pixel & 0xffffff) != 0; });
    require(guest_sprites == 0, "A Core Critical frame emitted original flare sprites");
    require(lit == test.enabled,
            "The host flare did not honor dynamic lighting or the development override");
    zvid::set_render3d(nullptr);
  }
}
