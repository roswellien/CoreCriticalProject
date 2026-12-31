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
  for (const bool value : {false, true}) {
    assets.lens_flare = value;
    require(!assets.empty(), "An explicit flare override must require the Vulkan backend");
  }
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
  // Daytime Lighting (#1287) puts a sun in every outdoor sky, night missions included.
  for (const std::string id : {"c1m1", "c2m1", "c4m3", "c1m2", "c1m3", "c4m1", "c4m2"}) {
    const auto daytime =
        resolve_mission_lighting(mw34::campaign::lighting_mission_id(id, "", true));
    require(flare::mission_sun_glare(true, daytime.has_profile, true, daytime.policy.sky_source),
            "Daytime Lighting lost the sun glare");
  }
  require(!flare::mission_sun_glare(true, true, true, mw34::campaign::SkySource::ClearNight),
          "A night sky enabled sun glare even with a governed sun light");

  // A fire 40 units ahead of the camera glows at the screen centre, sized by
  // its light's reach and tested against depth a little nearer than itself (#885).
  {
    const flare::WorldGlow fire{{10040, 0, 0}, {1, .42f, .08f}, 28, .75f};
    const auto glow = flare::project_glow(fire, view);
    require(glow && std::abs(glow->uv.x - .55f) < 1e-5f && std::abs(glow->uv.y - .45f) < 1e-5f,
            "A fire glow was not placed at the fire");
    // 7 world units of glow at distance 40: 7 * 25 * 4 / 40 = 17.5 px of a 200 px side.
    require(std::abs(glow->glow_radius - .0875f) < 1e-5f, "A fire glow has the wrong size");
    require(std::abs(glow->gain - .75f * flare::kGlowGainPerPower) < 1e-5f,
            "A fire glow has the wrong brightness");
    // Depth is near/distance; the test point is 14 units nearer than the fire.
    require(std::abs(glow->depth - 4.f / 26.f) < 1e-6f,
            "A fire glow is not depth tested in front of its own sprites");
    require(!flare::project_glow({{9960, 0, 0}, fire.color, 28, .75f}, view),
            "A fire behind the camera glowed");
    require(!flare::project_glow({{10040, 0, 400}, fire.color, 28, .75f}, view),
            "A fire off screen glowed");
    const auto close = flare::project_glow({{10005, 0, 0}, fire.color, 28, .75f}, view);
    require(close && close->glow_radius == flare::kGlowMaxRadius,
            "A fire at the camera covered the screen");
    // A fire nearer than its depth lead is tested halfway between the near
    // plane (4) and the fire, not at the near plane where nothing hides it.
    require(std::abs(close->depth - 4.f / 4.5f) < 1e-6f,
            "A close fire glow is depth tested at the near plane");
    const auto fifteen = flare::project_glow({{10015, 0, 0}, fire.color, 28, .75f}, view);
    require(fifteen && std::abs(fifteen->depth - 4.f / 9.5f) < 1e-6f,
            "A fire within its depth lead is not tested halfway to the camera");
    std::vector<flare::Sprite> sprites;
    auto source = *glow;
    source.slot = 1;
    flare::append_sprites(sprites, source, {1, 1});
    require(sprites.size() == 1 && sprites[0].quad[2] == glow->glow_radius &&
                sprites[0].color[3] == glow->gain,
            "A fire glow sprite lost its size or brightness");
    flare::Source lamp{{.5f, .5f}, {1, 1, 1}, .1f, 1, 2, true};
    sprites.clear();
    flare::append_sprites(sprites, lamp, {1, 1});
    require(sprites.size() == 1 && sprites[0].quad[2] == .027f &&
                std::abs(sprites[0].color[3] - .23f) < 1e-6f,
            "A lamp flare changed size or brightness");
  }

  flare::LampSlots slots;
  const zrndr::LampIdentity first{1, 1, 0, 0}, shared{2, 1, 0, 0}, chasing{2, 1, 0, 1};
  const auto initial = slots.assign({first, shared, chasing});
  require(initial[0].reset && initial[1].reset && initial[2].reset &&
              initial[0].index != initial[1].index && initial[1].index != initial[2].index,
          "Shared model lights and chasing vertices must have separate history");
  const zrndr::LampIdentity replacement{2, 2, 0, 0};
  const auto next = slots.assign({replacement, chasing});
  require(next[0].reset && !next[1].reset && next[1].index == initial[2].index,
          "A replaced model reused history or a continuing lamp lost its slot");
  slots.assign({});
  const auto resumed = slots.assign({first, chasing});
  require(resumed[0].reset && resumed[1].reset, "A reappearing lamp reused stale visibility");
  for (const auto &invalid : {std::vector<zrndr::LampIdentity>(flare::kLampSlots + 1, first),
                              std::vector<zrndr::LampIdentity>{{}}}) {
    bool rejected = false;
    try {
      slots.assign(invalid);
    } catch (const std::invalid_argument &) {
      rejected = true;
    }
    require(rejected, "Lamp slots accepted too many lamps or a zero node life");
  }
  require(!slots.assign({first})[0].reset, "Rejected lamps changed slot history");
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
  enum class SkyPackets { single, split, range_only_after_sky, dome, horizon, clear_only, stale };
  enum class PostWorld { none, zoom, zoom_and_cockpit, round_zoom, round_zoom_and_cockpit };
  const auto draw = [&](vk::Renderer &target, unsigned blocked, bool lamp, bool reset,
                        float weight, SkyPackets sky_packets = SkyPackets::single,
                        flare::Point uv = {.5f, .5f},
                        PostWorld post_world = PostWorld::none,
                        unsigned output_width = 128, unsigned output_height = 96) {
    const auto emission_records = target.emission_draw_records;
    const auto fxaa_passes = target.fxaa_passes;
    target.begin_gameplay_world();
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    scene.clears.push_back({3, {0, 0, 0, 1}, 0, {{{0, 0}, {width, height}}}});
    scene.order.push_back({true, 0});
    // A sun samples the reference sky at nonzero depth. A lamp samples
    // terrain behind it, with a nearer occluder covering part of the disc.
    const auto corner = [lamp](float x, float y) {
      return ::platform::TLVertex{x, y, lamp ? .15f : .1f, 1, 0xff000000, 0, 0, 0};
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
    sky.native_sky = !lamp && sky_packets != SkyPackets::dome && sky_packets != SkyPackets::horizon;
    if (sky_packets == SkyPackets::dome)
      sky.sky = 1;
    if (sky_packets == SkyPackets::horizon)
      sky.sky = 2;
    sky.producer_view.present = true;
    sky.producer_view.purpose = ::platform::ProducerPurpose::MainWorld;
    sky.producer_view.producer_generation = ++generation;
    sky.producer_view.mission_epoch = 1;
    if (sky_packets == SkyPackets::split)
      sky.scissor.extent.width = 3 * width / 4;
    if (sky_packets != SkyPackets::clear_only) {
      scene.draws.push_back(sky);
      scene.order.push_back({false, 0});
    }
    const bool split = sky_packets == SkyPackets::split ||
                       sky_packets == SkyPackets::range_only_after_sky;
    if (split) {
      target.render(scene, false, false);
      scene.clears.clear();
      scene.order = {{false, 0}, {false, 1}};
      auto &later_sky = scene.draws.front();
      later_sky.scissor = {{3 * width / 4, 0}, {width / 4, height}};
      if (sky_packets == SkyPackets::range_only_after_sky)
        later_sky.key.zwrite = false;
      auto terrain = later_sky;
      terrain.native_sky = false;
      terrain.key.zwrite = true;
      scene.draws.push_back(terrain);
    }
    if (blocked) {
      scene.clears.push_back({2, {}, .8f, {{{0, 0}, {blocked, height}}}});
      scene.order.push_back({true, unsigned(scene.clears.size() - 1)});
    }
    target.render(scene, false, false);
    // Split cases submit three live draws and the existing range color backdrop.
    unsigned expected_records = split ? 4 : 1;
    if (sky_packets == SkyPackets::clear_only)
      expected_records = 0;
    require(target.emission_draw_records - emission_records == expected_records,
            "Flare sky depth must not submit a second scene");
    vk::Scene overlay{};
    overlay.width = width;
    overlay.height = height;
    overlay.has_depth = true;
    overlay.hud = true;
    overlay.vertices.assign(bytes, bytes + sizeof(vertices));
    auto panel = sky;
    panel.native_sky = false;
    panel.sky = 0;
    panel.producer_view = {};
    panel.key.zwrite = false;
    panel.scissor.extent.width = width / 4;
    overlay.draws.push_back(panel);
    overlay.order.push_back({false, 0});
    if (target.fxaa_enabled()) {
      auto tint = overlay;
      auto &quad = tint.draws.front();
      quad.key.blend = true;
      quad.key.zfunc = 8;
      quad.scissor.extent.width = width;
      target.render(tint, false, false);
    }
    if (post_world != PostWorld::none) {
      // Zoom writes nearer depth over the sun. A round window clears it again.
      // Any cockpit strut draws over the depth left by the selected zoom shape.
      auto occluder = overlay;
      occluder.hud = false;
      auto &draw = occluder.draws.front();
      draw.key.zwrite = true;
      draw.scissor.offset.x = 3 * width / 8;
      constexpr std::array<float, 4> zoom_bounds{.375f, 0.f, .625f, 1.f};
      draw.producer_view = sky.producer_view;
      draw.producer_view.purpose = ::platform::ProducerPurpose::WorldZoom;
      draw.producer_view.producer_generation++;
      const auto set_depth = [&](float depth) {
        std::array<::platform::TLVertex, 6> near_vertices;
        std::copy_n(vertices, near_vertices.size(), near_vertices.begin());
        for (auto &vertex : near_vertices)
          vertex.sz = depth;
        const auto *near_bytes = reinterpret_cast<const unsigned char *>(near_vertices.data());
        occluder.vertices.assign(near_bytes, near_bytes + sizeof(near_vertices));
      };
      set_depth(.8f);
      target.capture_zoom_flare_depth(true, zoom_bounds);
      target.render(occluder, false, false);
      if (post_world == PostWorld::round_zoom || post_world == PostWorld::round_zoom_and_cockpit) {
        vk::Scene clear_zoom{};
        clear_zoom.width = width;
        clear_zoom.height = height;
        clear_zoom.has_depth = true;
        clear_zoom.clears.push_back({2, {}, 0, {draw.scissor}});
        clear_zoom.order.push_back({true, 0});
        target.render(clear_zoom, false, false);
      }
      target.capture_zoom_flare_depth(false, zoom_bounds);
      if (post_world == PostWorld::zoom_and_cockpit ||
          post_world == PostWorld::round_zoom_and_cockpit) {
        draw.producer_view = {};
        set_depth(.875f);
        target.render(occluder, false, false);
      }
    }
    flare::Frame frame;
    frame.sources.push_back({uv, {1, .8f, .5f}, lamp ? .25f : 0.f,
                             1, lamp ? 1U : 0U, reset});
    frame.world_view = sky_packets == SkyPackets::stale ? generation + 1 : generation;
    frame.weight = weight;
    target.draw_lens_flares(frame);
    require(target.fxaa_passes == fxaa_passes, "FXAA ran before the gameplay HUD");
    target.end_gameplay_world();
    if (target.fxaa_enabled()) {
      overlay.hud = false;  // A 3D HUD panel draws with ordinary depth state.
      target.render(overlay, false, false);
      overlay.hud = true;
      target.render(overlay, false, false);
    }
    std::vector<std::uint8_t> pixels;
    unsigned w = 0, h = 0;
    target.capture_fullres_bgra(pixels, w, h);
    require(target.fxaa_passes == fxaa_passes + unsigned(target.fxaa_enabled()),
            "Gameplay FXAA must run once before the 3D HUD when enabled");
    target.reset_gameplay_world();
    require(w == target.sample_grid().x * output_width && h == output_height &&
                pixels.size() == std::size_t(w) * h * 4,
            "Lens flare output did not retain the render raster");
    if (post_world != PostWorld::none) {
      vk::Scene readback{};
      readback.width = width;
      readback.height = height;
      readback.color.resize(width * height);
      readback.depth.resize(width * height);
      target.fetch_resident(readback);
      float expected = .875f;
      if (post_world == PostWorld::zoom)
        expected = .8f;
      else if (post_world == PostWorld::round_zoom)
        expected = 0.f;
      const auto stored = std::uint16_t(std::lround(expected * 65535.f));
      require(readback.depth[width * (height / 2) + width / 2] == stored,
              "Lens flare changed live depth inside the zoom window");
    }
    const auto red = [&](unsigned x, unsigned y) {
      return int(pixels[(std::size_t(y) * w + x) * 4 + 2]);
    };
    if (uv.x != .5f) {
      const unsigned ghost_x = unsigned((uv.x + (.5f - uv.x) * 1.66f) * w);
      require(red(ghost_x, h / 2 + 2) > red(ghost_x, h / 2) && red(ghost_x, h / 2 + 6) == 0,
              "The off-center sun did not produce a ghost rim across the screen center");
    }
    return red(unsigned(uv.x * w), unsigned(uv.y * h));
  };
  for (const bool lamp : {false, true}) {
    const int clear = draw(renderer, 0, lamp, true, 1.f);
    const int covered = draw(renderer, width, lamp, false, .5f);
    const int half = draw(renderer, width / 2, lamp, true, 1.f);
    const int hidden = draw(renderer, width, lamp, true, 1.f);
    require(clear > 20 && covered > 0 && hidden == 0 &&
                std::abs(covered * 2 - clear) <= 2 && half > clear / 3 && half < 2 * clear / 3,
            "GPU flare visibility did not respond to fractional depth coverage and history");
  }
  for (const auto packets : {SkyPackets::split, SkyPackets::range_only_after_sky})
    require(draw(renderer, 0, false, true, 1.f, packets) > 20,
            "A range backdrop packet erased the main view's sky depth");
  require(draw(renderer, 0, false, true, 1.f, SkyPackets::single, {.14f, .5f}) > 20,
          "The off-center sun flare disappeared");
  for (const auto packets : {SkyPackets::dome, SkyPackets::horizon, SkyPackets::clear_only})
    require(draw(renderer, 0, false, true, 1.f, packets) > 20,
            "Heuristic sky or clear depth obscured the sun");
  require(draw(renderer, 0, false, true, 1.f, SkyPackets::stale) == 0,
          "Nonzero depth used a sky reference from another view");
  require(draw(renderer, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::zoom_and_cockpit) == 0,
          "SSAA lost cockpit occlusion after zoom");

  const auto rejects = [&](const flare::Frame &frame, const char *reason) {
    try {
      renderer.draw_lens_flares(frame);
    } catch (const std::runtime_error &error) {
      require(std::string_view(error.what()) == reason, "Wrong flare slot diagnostic");
      return;
    }
    require(false, "Renderer accepted invalid lens flare slots");
  };
  flare::Frame invalid;
  invalid.sources.resize(flare::kSourceSlots + 1);
  rejects(invalid, "Too many lens flare sources");
  invalid.sources.resize(2);
  rejects(invalid, "Invalid or duplicate lens flare source slot");
  invalid.sources.resize(1);
  invalid.sources.front().slot = flare::kSourceSlots;
  rejects(invalid, "Invalid or duplicate lens flare source slot");

  vk::Renderer fxaa(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true},
                    false, {}, false, config);
  fxaa.set_lens_flare_sky(true);
  require(draw(fxaa, 0, true, true, 1.f) > 20, "FXAA removed the lamp flare");
  require(draw(fxaa, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::zoom) > 20,
          "Zoom depth obscured the main world's sun");
  require(draw(fxaa, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::zoom_and_cockpit) == 0,
          "Cockpit geometry drawn after zoom failed to occlude the sun");
  require(draw(fxaa, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::round_zoom) > 20,
          "Round zoom hid an unobstructed main-world sun");
  require(draw(fxaa, width, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::round_zoom) == 0,
          "Round zoom's depth clear exposed a sun occluded by the main world");
  require(draw(fxaa, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::round_zoom_and_cockpit) == 0,
          "Cockpit geometry inside the round zoom failed to occlude the sun");

  config.world_scale_percent = 75;
  config.remaster_width = 640;
  config.remaster_height = 480;
  vk::Renderer reduced(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true},
                       false, {}, false, config);
  reduced.set_lens_flare_sky(true);
  require(draw(reduced, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::zoom, 640, 480) > 20,
          "Reduced world scale lost sun visibility through zoom");
  require(draw(reduced, 0, false, true, 1.f, SkyPackets::single, {.5f, .5f},
               PostWorld::zoom_and_cockpit, 640, 480) == 0,
          "Reduced world scale lost cockpit occlusion");
}

void check_lens_flare_host(SDL_Window *window, sdlfe::RendererBackend backend) {
  static unsigned guest_sprites = 0;
  auto &nodes = zcls::lists().list[zcls::kAllNodes];
  std::string scene_order;
  struct Restore {
    ::platform::Render3D *renderer;
    zrndr::FlareHooks hooks;
    zcls::WorldRenderHooks scene_hooks;
    std::unique_ptr<zrndr::Flares> flares;
    zcls::List &list;
    zcls::List saved;
    ~Restore() {
      zvid::set_render3d(renderer);
      zrndr::flare_hooks() = hooks;
      zcls::world_render_hooks() = scene_hooks;
      zrndr::flares() = *flares;
      list = saved;
    }
  } restore{zvid::render3d(), zrndr::flare_hooks(), zcls::world_render_hooks(),
            std::make_unique<zrndr::Flares>(zrndr::flares()), nodes, nodes};
  auto &scene_hooks = zcls::world_render_hooks();
  scene_hooks.ctx = &scene_order;
  scene_hooks.begin_scene = [](void *ctx) {
    *static_cast<std::string *>(ctx) += 'B';
    zvid::begin_scene();
  };
  scene_hooks.flush_transparent = [](void *ctx) {
    *static_cast<std::string *>(ctx) += 'T';
    zvid::flush_transparent();
  };
  scene_hooks.end_scene = [](void *ctx) {
    *static_cast<std::string *>(ctx) += 'E';
    zvid::end_scene();
  };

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
  zrndr::flare_add(world_point, screen_point, 0xffff, light.raw + 0x30, {1, 1, 0, 0});
  zrndr::flare_hooks().sprite = [](const float *, const zimg::TextureEntry *, float, float, int32_t) {
    ++guest_sprites;
  };
  zvid::set_render3d(nullptr);
  guest_sprites = 0;
  zcls::camera_draw_flares(&camera, 0);
  require(guest_sprites == 4, "The legacy sprite fixture failed to draw without a host");
  require(scene_order == "BTE", "Original flare stage did not bracket its transparent flush");

  require(SDL_SetWindowSize(window, 128, 96), "Could not size the lens flare fixture");
  {
    sdlfe::CoreCriticalQuality quality;
    quality.antialiasing = "fxaa";
    sdlfe::CoreCriticalAssets assets;
    assets.lens_flare_explicit = assets.lens_flare = true;
    auto renderer = make_check_renderer(window, backend, quality, assets);
    renderer->set_viewport(0, 0, 128, 96);
    std::vector<std::uint32_t> pixels;
    int w = 0, h = 0;
    const auto draw_world = [&] {
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 16, 80, .5f, 0xffffffff, {});
      renderer->end_scene();
    };
    const auto read_world = [&] {
      require(renderer->read_back(&pixels, &w, &h), "FXAA fixture did not read back");
      return renderer->quality_statistics().fxaa_passes;
    };

    renderer->begin_gameplay_world();
    renderer->abandon_producer_work();
    renderer->reset_producer_work();
    draw_world();
    require(read_world() == 1, "Producer recovery left the renderer in the gameplay world");

    renderer->begin_gameplay_world();
    renderer->reset_producer_work();
    draw_world();
    require(read_world() == 2, "Producer reset skipped implicit world FXAA");

    renderer->reset_scene_resources();
    renderer->begin_gameplay_world();
    draw_world();
    require(read_world() == 2, "Renderer replacement lost the gameplay world phase");
    renderer->end_gameplay_world();
    require(read_world() == 3, "Gameplay world did not finish after renderer replacement");
  }
  struct FlareCase {
    bool dynamic_lighting, override_explicit, override_value, enabled, daytime;
  };
  constexpr FlareCase cases[] = {{true, false, false, true, false},
                                {true, false, false, true, true},
                                {false, false, false, false, false},
                                {true, true, false, false, false},
                                {false, true, true, true, false}};
  for (const auto &test : cases) {
    sdlfe::CoreCriticalAssets assets;
    assets.dynamic_lighting_explicit = true;
    assets.dynamic_lighting = test.dynamic_lighting;
    assets.daytime_lighting = test.daytime;
    assets.lens_flare_explicit = test.override_explicit;
    assets.lens_flare = test.override_value;
    const bool check_sun = test.dynamic_lighting && !test.override_explicit;
    if (check_sun) {
      assets.lighting = "flat";
      assets.sun_explicit = assets.sun_shadows_explicit = true;
    }
    sdlfe::CoreCriticalQuality quality;
    if (!test.enabled)
      quality.antialiasing = "fxaa";
    auto renderer = make_check_renderer(window, backend, quality, assets);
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
    zrndr::flares_clear();
    const float left[]{32, 48, .25f}, right[]{96, 48, .25f};
    zrndr::flare_add(world_point, left, 0xffff, light.raw + 0x30, {1, 1, 0, 0});
    zrndr::flare_add(world_point, screen_point, 0xffff, light.raw + 0x30, {2, 1, 0, 0});
    zrndr::flare_add(world_point, right, 0xffff, light.raw + 0x30, {2, 1, 0, 1});
    renderer->clear(true, 0, 0, 0);
    zrndr::flare_hooks().world(view, 0, zrndr::flare_count());
    scene_order.clear();
    zcls::camera_draw_flares(&camera, 0);
    require(scene_order == "BTE", "The host changed the original transparent flush bracket");
    std::vector<std::uint32_t> pixels;
    int w = 0, h = 0;
    require(renderer->read_back(&pixels, &w, &h), "Lens flare fixture did not read back a frame");
    require(guest_sprites == 0, "A Core Critical frame emitted original flare sprites");
    const auto lit_at = [&](int x, int y) {
      return (pixels[std::size_t(y) * w + x] & 0xffffff) != 0;
    };
    for (const auto x : {w / 4, w / 2, 3 * w / 4}) {
      const bool lit = lit_at(x, h / 2);
      require(lit == test.enabled,
              "The host flare dropped a lamp or ignored its lighting configuration");
    }
    if (!test.enabled) {
      const auto before = renderer->quality_statistics().fxaa_passes;
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 16, 80, .5f, 0xffffffff);
      renderer->end_scene();
      require(renderer->quality_statistics().fxaa_passes == before,
              "Flare-off FXAA ran before the HUD packet");

      ::platform::DrawState tint{};
      tint.blend = tint.depth_always = true;
      tint.depth_write = false;
      quad(*renderer, 0, 96, 0, 0x80004000, tint);
      renderer->end_scene();
      require(renderer->quality_statistics().fxaa_passes == before + 1,
              "The tint packet did not trigger implicit FXAA with the flare off");

      renderer->end_gameplay_world();
      require(renderer->read_back(&pixels, &w, &h), "Flare-off FXAA fixture did not read back");
      require(renderer->quality_statistics().fxaa_passes == before + 1,
              "Flare-off FXAA ran again after the tint packet");
    }
    if (check_sun) {
      zcls::Node horizon{};
      std::memcpy(horizon.raw, "horizon", sizeof("horizon"));
      zcls::Node *parents[] = {&horizon};
      lamp.parents = parents;
      view.camera[6] = 1;  // Positive sun X. Zero lateral projections center it.
      view.projection.fx_near = view.projection.fy_near = 1;
      view.projection.cx = 64;
      view.projection.cy = 48;
      struct SunCase {
        int mission;
        const char *name;
        bool has_horizon, visible;
      };
      // Mission 2 of the first world is a night mission: its sun shows only when
      // Daytime Lighting (#1287) lights it as day.
      const SunCase sun_cases[] = {{1, "sunpoly", true, true}, {1, "sunpoly", false, false},
                                  {1, "other", true, false}, {2, "sunpoly", true, test.daytime}};
      for (const auto &sun : sun_cases) {
        std::memcpy(lamp.raw, sun.name, std::strlen(sun.name) + 1);
        lamp.put<int32_t>(0x54, sun.has_horizon ? 1 : 0);
        renderer->mission_scene_changed({0, sun.mission}, true);
        renderer->clear(true, 0, 0, 0);
        zrndr::flare_hooks().world(view, 0, 0);
        zcls::camera_draw_flares(&camera, 0);
        require(renderer->read_back(&pixels, &w, &h), "Sun flare fixture did not read back a frame");
        require(lit_at(w / 2, h / 2) == sun.visible,
                "Sun glare did not follow the mission's policy and horizon ancestry");
      }
      lamp.put<int32_t>(0x54, 0);
      lamp.parents = nullptr;
    }
    zvid::set_render3d(nullptr);
  }
}
