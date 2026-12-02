// World presence is independent of lighting policy: Training's g15 and c3's
// ground lights must never become a directional sun.
void check_campaign_sun_flare() {
  using namespace mw34::campaign;
  enum class Expected { Ungoverned, Suppress, Draw };
  struct Row { const char* id; bool world; Expected expected; };
  const Row rows[] = {
      {"t1m1", false, Expected::Ungoverned}, {"t1m2", false, Expected::Ungoverned},
      {"t1m3", false, Expected::Ungoverned}, {"t1m4", false, Expected::Ungoverned},
      {"c1m1", true, Expected::Draw}, {"c1m2", true, Expected::Suppress},
      {"c1m3", true, Expected::Suppress}, {"c1m4", true, Expected::Suppress},
      {"c2m1", true, Expected::Draw}, {"c2m2", true, Expected::Suppress},
      {"c2m3", true, Expected::Suppress}, {"c2m4", true, Expected::Suppress},
      {"c3m1", false, Expected::Ungoverned}, {"c3m2", false, Expected::Ungoverned},
      {"c3m3", false, Expected::Ungoverned}, {"c3m4", false, Expected::Ungoverned},
      {"c3m5", false, Expected::Ungoverned}, {"c3m6", false, Expected::Ungoverned},
      {"c4m1", true, Expected::Suppress}, {"c4m2", true, Expected::Suppress},
      {"c4m3", true, Expected::Draw}, {"c4m4", false, Expected::Ungoverned},
      {"c4m5", false, Expected::Ungoverned}, {"c4m6", false, Expected::Ungoverned}};
  mw34::sun::Settings base{};
  base.enabled = true;
  unsigned drawn = 0, suppressed = 0, ungoverned = 0;
  const auto check_direction = [](const zrndr::SunFlareState& state,
                                  const mw34::sun::Settings& settings) {
    const auto expected = mw34::sun::uniform({}, settings).direction;
    float length_squared = 0.f;
    for (int i = 0; i < 3; ++i) {
      require(state.direction[i] == expected[i], "Flare direction differs from final lighting");
      length_squared += state.direction[i] * state.direction[i];
    }
    require(std::abs(length_squared - 1.f) < 1e-6f, "Sun flare direction is not a unit vector");
  };
  for (const auto& row : rows) {
    const auto resolved = resolve_mission_lighting(row.id);
    const auto settings = mission_sun_settings(base, resolved, true, false);
    const auto state = resolve_sun_flare(true, resolved.has_profile, row.world,
                                       resolved.policy.sky_source, settings);
    require(state.governed == (row.expected != Expected::Ungoverned) &&
                state.draw == (row.expected == Expected::Draw), row.id);
    if (state.draw) { ++drawn; check_direction(state, settings); }
    else if (state.governed) ++suppressed;
    else ++ungoverned;
  }
  require(drawn == 3 && suppressed == 8 && ungoverned == 13,
          "Sun flare mission totals changed");
  struct GuardRow { bool lighting, profile, world; };
  for (const auto& row : {GuardRow{false, true, true}, GuardRow{true, false, true},
                          GuardRow{true, true, false}}) {
    const auto state = resolve_sun_flare(row.lighting, row.profile, row.world,
                                       SkySource::ClearDay, base);
    require(!state.governed && !state.draw, "Sun flare rule ignored an admission guard");
    for (float value : state.direction) require(value == 0.f, "Ungoverned direction retained");
  }
  const auto unknown = resolve_mission_lighting("unknown");
  require(!resolve_sun_flare(true, unknown.has_profile, true,
                            unknown.policy.sky_source, base).governed,
          "Unknown mission governed a sun");
  for (auto source : {SkySource::OriginalClouds, SkySource::ClearNight,
                      SkySource::Interior, SkySource::DustHaze}) {
    const auto state = resolve_sun_flare(true, true, true, source, base);
    require(state.governed && !state.draw, "Non-sunny source drew a sun flare");
  }
  base.azimuth = 137.f;
  base.elevation = -12.f;
  base.strength = 0.f;
  const auto borrowed = resolve_mission_lighting("c2m1");
  auto manual = mission_sun_settings(base, borrowed, true, true);
  manual.strength = 0.f;
  const auto explicit_state = resolve_sun_flare(true, borrowed.has_profile, true,
                                               borrowed.policy.sky_source, manual);
  require(explicit_state.draw && manual.azimuth == 137.f && manual.elevation == -12.f,
          "Explicit below-horizon angles or zero strength disabled the flare");
  check_direction(explicit_state, manual);
  // An arena's actual world decides discovery; its borrowed profile decides sky.
  const auto borrowed_settings = mission_sun_settings(base, borrowed, true, false);
  const auto arena = resolve_sun_flare(true, borrowed.has_profile, true,
                                      borrowed.policy.sky_source, borrowed_settings);
  require(arena.draw && !resolve_sun_flare(true, borrowed.has_profile, false,
              borrowed.policy.sky_source, borrowed_settings).governed,
          "Borrowed lighting invented a sun in an absent world");
  check_direction(arena, borrowed_settings);
  struct Cardinal { float azimuth, elevation; float direction[3]; };
  const Cardinal cardinals[] = {{0, 0, {1, 0, 0}}, {90, 0, {0, 0, 1}},
                               {180, 0, {-1, 0, 0}}, {270, 0, {0, 0, -1}},
                               {0, 90, {0, 1, 0}}, {0, -90, {0, -1, 0}}};
  for (const auto& row : cardinals) {
    base.azimuth = row.azimuth;
    base.elevation = row.elevation;
    for (auto source : {SkySource::ClearDay, SkySource::Twilight}) {
      const auto state = resolve_sun_flare(true, true, true, source, base);
      require(state.draw, "Sunny source suppressed a cardinal direction");
      check_direction(state, base);
      for (int i = 0; i < 3; ++i)
        require(std::abs(state.direction[i] - row.direction[i]) < 1e-6f,
                "Sun flare cardinal direction changed");
    }
  }
  std::fprintf(stderr, "[CAMPAIGN_SUN_FLARE] 24 missions: 3 draw, 8 suppress, 13 ungoverned\n");
}

void check_campaign_sun_flare_lifetime(SDL_Window* window, sdlfe::RendererBackend backend) {
  struct Restore {
    platform::Render3D* renderer = zvid::render3d();
    mech3::WorldHooks world = mech3::world_hooks();
    zrndr::FlareHooks hooks = zrndr::flare_hooks();
    zvid::ProducerViewStateForTest producer = zvid::capture_producer_view_state_for_test();
    ~Restore() {
      zvid::set_render3d(renderer);
      mech3::world_hooks() = world;
      zrndr::flare_hooks() = hooks;
      zvid::restore_producer_view_for_test(producer);
    }
  } restore;
  platform::ArenaLookScope normal_lighting({}, {}, false);
  zcls::Node world{}, horizon{}, sun{};
  zcls::Node* world_children[] = {&horizon};
  zcls::Node* horizon_children[] = {&sun};
  zcls::Node* parents[] = {&horizon};
  std::strcpy(reinterpret_cast<char*>(horizon.raw), "horizon");
  std::strcpy(reinterpret_cast<char*>(sun.raw), "sunpoly");
  world.children = world_children;
  world.put<int32_t>(0x5c, 1);
  horizon.children = horizon_children;
  horizon.put<int32_t>(0x5c, 1);
  sun.parents = parents;
  sun.put<int32_t>(0x54, 1);
  zmod::Model model{};
  zmod::Light light{};
  float vertex[] = {0, 0, 100};
  uint32_t one = 1;
  std::memcpy(model.header + 0x20, &one, sizeof one);
  std::memcpy(light.raw + 0x0c, &one, sizeof one);
  std::memcpy(light.raw + 0x3c, &one, sizeof one);
  model.lights = &light;
  light.vertices = vertex;
  sun.model = &model;
  mech3::world_hooks().world = &world;
  sdlfe::CoreCriticalAssets assets;
  assets.lighting = "normal";
  auto renderer = make_check_renderer(window, backend, {}, assets);
  zvid::set_render3d(renderer.get());
  const auto governed = [&] {
    return zrndr::flare_hooks().keep && !zrndr::flare_hooks().keep(light.raw + 0x30);
  };
  renderer->mission_scene_changed({0, 1}, true);
  require(governed(), "Loaded mission did not bind its authored sun");
  const auto keep = zrndr::flare_hooks().keep;
  const auto append = zrndr::flare_hooks().before_pick;
  { auto inactive = make_check_renderer(window, backend, {}, assets); }
  require(zrndr::flare_hooks().keep == keep && zrndr::flare_hooks().before_pick == append &&
              governed(), "Inactive renderer disconnected the active sun binding");
  renderer->set_lab_preview_lighting(true);
  require(!governed(), "Lab retained the mission sun");
  renderer->set_lab_preview_lighting(false);
  require(governed(), "Lab exit did not rebind retained world storage");
  renderer->mission_scene_retiring();
  require(!governed(), "Scene retirement retained a sun binding");
  renderer->mission_scene_changed({0, 1}, true);
  require(governed(), "Sun was not rediscovered after scene retirement");
  renderer->mission_scene_changed({}, false);
  require(!governed(), "Retirement or failed load retained a sun binding");
  renderer->mission_scene_changed({0, 1}, true);
  require(governed(), "Same-world restart did not rediscover the sun");
  renderer->mission_scene_changed({}, false);
  require(!governed(), "Failed load retained a sun binding");
  renderer->mission_scene_changed({0, 1}, true);
  renderer->reset_scene_resources();
  require(!governed(), "Resource reset retained a sun binding");
  renderer->mission_scene_changed({0, 1}, true);
  renderer->mission_scene_changed({-1, 0}, true);
  require(!governed(), "Non-campaign transition retained a governed sun");
  {
    platform::ArenaLookScope borrowed_lighting("c2m1", {}, false);
    renderer->mission_scene_changed({-1, 0}, true);
    require(governed(), "Arena did not use its borrowed lighting profile");
    mech3::world_hooks().world = nullptr;
    renderer->mission_scene_changed({-1, 0}, true);
    require(!governed(), "Arena lighting invented a sun without a world");
    mech3::world_hooks().world = &world;
  }
  renderer->mission_scene_changed({0, 1}, true);
  require(zrndr::flare_hooks().sprite == restore.hooks.sprite,
          "Sun binding replaced the sprite callback");
  zvid::set_render3d(nullptr);
  require(keep(light.raw + 0x30), "Foreign renderer did not preserve original flares");
  append(nullptr, 0);
  renderer.reset();
  std::fprintf(stderr, "[SUN_FLARE_LIFETIME] Lab, restart, failed load, reset, inactive renderer\n");
}
