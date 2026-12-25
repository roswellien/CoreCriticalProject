// Authored camera inputs: no game installation or original data is needed.
platform::DrawnCamera camera_history_fixture(unsigned role = 0, float x = 0) {
  platform::DrawnCamera camera;
  camera.context = 0x100000001ULL;
  camera.node = 0x200000001ULL + role;
  camera.data = 0x300000001ULL + role;
  camera.window = 0x400000001ULL + role;
  camera.view.present = true;
  camera.view.purpose = role ? platform::ProducerPurpose::WorldZoom
                             : platform::ProducerPurpose::MainWorld;
  camera.view.mission_epoch = 1;
  camera.view.projection.near_z = 1;
  camera.view.projection.far_z = 1000;
  camera.view.projection.fx = camera.view.projection.fy = 16;
  camera.view.projection.cx = camera.view.projection.cy = 16;
  camera.view.camera_rect_available = true;
  camera.view.camera_rect = {0, 0, 32, 32};
  for (unsigned axis = 0; axis < 3; ++axis) {
    camera.view.camera[axis * 4] = 1;
    camera.inverse[axis * 4] = std::bit_cast<std::uint32_t>(1.f);
  }
  camera.view.camera[9] = x;
  camera.inverse[9] = std::bit_cast<std::uint32_t>(-x);
  return camera;
}

void check_drawn_camera_history() {
  using namespace mw34::temporal;
  DrawnFrame frame;
  History history;
  const auto complete = [&](DrawnFrame::Packet packet) {
    observe_packet(history, packet, 7, 8, {32, 32, 32, 32, 16, 16});
    history.complete(packet.frame, 7);
  };
  const View main{0x100000001ULL, 0x200000001ULL, 0x300000001ULL, 0};
  const View zoom{0x100000001ULL, 0x200000002ULL, 0x300000002ULL, 1};
  for (unsigned number = 1; number <= 4; ++number) {
    frame.begin(42, 1);
    auto camera = camera_history_fixture(0, number * .25f);
    frame.observe(camera);
    frame.observe(camera_history_fixture(0, 999));  // an auxiliary walk cannot replace the main view
    if (number != 3) frame.observe(camera_history_fixture(1, 10 + number));
    require(history.completed_frame() == number - 1, "camera-clock advanced during a world walk");
    auto packet = frame.finish();
    camera.view.camera[9] = 999;  // neither the collector nor the worker may borrow this storage
    std::exception_ptr failure;
    std::thread worker([&, packet] {
      try { complete(packet); } catch (...) { failure = std::current_exception(); }
    });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    require(history.completed_frame() == number, "camera-clock missed a drawn frame");
    const auto& pair = history.pairs().at(main);
    require(std::bit_cast<float>(pair.current->camera[9]) == number * .25f,
            "camera-owned snapshot was overwritten by an auxiliary or later camera");
    if (number == 1)
      require(!pair.valid() && pair.reset == Reset::first, "camera-first frame reused history");
    else {
      require(pair.valid() && pair.previous->frame == number - 1 &&
                  std::bit_cast<float>(pair.previous->camera[9]) == (number - 1) * .25f,
              "camera-previous is not the previous drawn frame");
      if (number == 2)
        require(history.pairs().at(zoom).valid() &&
                    std::bit_cast<float>(history.pairs().at(zoom).previous->camera[9]) == 11,
                "camera-view separation mixed main and zoom");
      if (number == 4)
        require(!history.pairs().at(zoom).valid(), "camera-zoom opening reused closed-window history");
    }
  }
  bool duplicate_rejected = false;
  try { (void)frame.finish(); } catch (const std::runtime_error&) { duplicate_rejected = true; }
  require(duplicate_rejected, "camera-clock accepted a duplicate frame completion");

  DrawnFrame base_frame;
  base_frame.begin(42, 1);
  auto base = snapshot(camera_history_fixture(), base_frame.finish(), 0);
  base.target = 7; base.attachment = 8; base.sizes = {32, 32, 32, 32, 16, 16};
  const auto rejects = [&](const char* name, const std::function<void(Snapshot&)>& change,
                           bool invalid = false) {
    History changed;
    changed.observe(std::make_shared<const Snapshot>(base));
    changed.complete(1, 7);
    auto next = base;
    next.frame = 2;
    change(next);
    changed.observe(std::make_shared<const Snapshot>(next));
    changed.complete(2, next.target);
    for (const auto& [view, pair] : changed.pairs())
      require(!pair.valid(), name);
    if (invalid)
      require(changed.last_reset() == Reset::invalid && changed.pairs().empty(), name);
    std::fprintf(stderr, "camera-reset: %s passed\n", name);
  };
  rejects("context", [](auto& s) { ++s.view.context; });
  rejects("view", [](auto& s) { ++s.view.node; });
  rejects("camera-data", [](auto& s) { ++s.view.data; });
  rejects("projection", [](auto& s) { s.projection[1] *= 2; });
  rejects("viewport", [](auto& s) { ++s.viewport; });
  rejects("rectangle", [](auto& s) { --s.viewport_rect[2]; });
  rejects("guest-size", [](auto& s) { ++s.sizes[0]; });
  rejects("output-size", [](auto& s) { ++s.sizes[2]; });
  rejects("internal-size", [](auto& s) { ++s.sizes[4]; });
  rejects("target", [](auto& s) { ++s.target; });
  rejects("attachment", [](auto& s) { ++s.attachment; });
  rejects("mission-load", [](auto& s) { ++s.load_epoch; });
  rejects("reset-epoch", [](auto& s) { ++s.reset_epoch; });
  rejects("cut-epoch", [](auto& s) { ++s.camera_epoch; });
  rejects("controller", [](auto& s) { ++s.controller; });
  rejects("mode", [](auto& s) { ++s.mode; });
  rejects("position-cut", [](auto& s) { s.camera[9] = std::bit_cast<std::uint32_t>(51.f); });
  rejects("turn-cut", [](auto& s) { s.camera[0] = s.camera[8] = std::bit_cast<std::uint32_t>(-1.f); });
  rejects("roll-cut", [](auto& s) { s.camera[0] = s.camera[4] = std::bit_cast<std::uint32_t>(-1.f); });
  rejects("invalid-camera", [](auto& s) { s.camera[0] = 0x7fc00000; }, true);
  rejects("missing-matrix", [](auto& s) { s.inverse = {}; }, true);
  rejects("invalid-projection", [](auto& s) { s.projection[0] = 0; }, true);
  rejects("missing-window", [](auto& s) { s.viewport = 0; }, true);

  frame.begin(42, 1);
  frame.observe(camera_history_fixture(1));
  complete(frame.finish());
  require(history.last_reset() == Reset::missing && history.pairs().empty(),
          "camera-missing frame retained valid history");
  frame.begin(42, 1);
  frame.observe(camera_history_fixture());
  const auto before_abort = history.completed_frame();
  require(frame.finish(false).frame == 0 && frame.completed_frame() == before_abort,
          "camera-aborted draw consumed a producer frame");
  history.invalidate(Reset::external_write);
  history.discard();
  require(history.completed_frame() == before_abort && history.pairs().empty(),
          "camera-aborted draw advanced history");
  for (auto reason : {Reset::invalid, Reset::external_write}) {
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    frame.invalidate(reason);
    frame.invalidate(Reset::transition);
    history.invalidate(reason);
    history.invalidate(Reset::transition);
    frame.observe(camera_history_fixture());
    complete(frame.finish());
    require(history.pairs().empty() && history.last_reset() == reason,
            "camera-poisoned frame recovered from a later valid camera");
  }
  for (bool during_draw : {false, true}) {
    if (!during_draw) frame.invalidate(Reset::transition);
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    if (during_draw) frame.invalidate(Reset::transition);
    history.invalidate(Reset::transition);
    complete(frame.finish());
    require(history.pairs().size() == 1 && history.pairs().at(main).current &&
                !history.pairs().at(main).valid() &&
                history.last_reset() == Reset::transition,
            "camera-transition discarded the first current camera");
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    complete(frame.finish());
    require(history.pairs().at(main).valid(), "camera-transition delayed the second valid frame");
  }
  std::fprintf(stderr, "camera-history: drawn clock, owned worker packet and reset controls passed\n");
}

void check_drawn_camera_bridge(SDL_Window* window, sdlfe::RendererBackend backend) {
  using namespace mw34::temporal;
  const auto* old_value = std::getenv("MW34_TEMPORAL_INPUTS");
  const auto saved = old_value ? std::optional<std::string>(old_value) : std::nullopt;
  struct Restore {
    std::optional<std::string> value;
    ~Restore() { local_light_test_env("MW34_TEMPORAL_INPUTS", value ? value->c_str() : nullptr); }
  } restore{saved};
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
#ifdef MW3_PACKAGE_BUILD
  require(!cc_mw3_re::configure_bridge(backend).temporal_inputs, "camera-package enabled diagnostics");
  return;
#else
  require(cc_mw3_re::configure_bridge(backend).temporal_inputs, "camera-dev control is forced off");
  const auto benchmark_output = std::filesystem::temp_directory_path() /
      ("mw3-camera-history-" + std::to_string(SDL_GetTicksNS()));
  sdlfe::benchmark::Run benchmark({}, 0, 32, 32, benchmark_output, {});
  sdlfe::CoreCriticalAssets scored;
  scored.benchmark_run = &benchmark;
  require(!cc_mw3_re::configure_bridge(backend, {}, scored).temporal_inputs,
          "camera-benchmark enabled diagnostics");
  auto renderer = make_check_renderer(window, backend);
  renderer->set_viewport(0, 0, 32, 32);
  for (unsigned number = 1; number <= 3; ++number) {
    renderer->begin_drawn_frame(42, (3U << 16) | 1U);
    renderer->capture_drawn_camera(camera_history_fixture(0, number * .25f));
    renderer->capture_drawn_camera(camera_history_fixture(1, 10 + number));
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 4, 28, .5f, 0xffe08040);
    renderer->end_scene();
    renderer->begin_scene();
    quad(*renderer, 8, 24, .6f, 0xff4080e0);
    renderer->end_scene();
    require(renderer->camera_history_state().completed_frame() == number - 1,
            "camera-bridge advanced at EndScene");
    {
      struct FloatEnvironment {
        std::fenv_t saved;
        FloatEnvironment() { require(std::fegetenv(&saved) == 0, "camera-FP save failed"); }
        ~FloatEnvironment() { std::fesetenv(&saved); }
      } preserve;
      require(std::fesetround(FE_DOWNWARD) == 0, "camera-FP rounding setup failed");
      std::feclearexcept(FE_ALL_EXCEPT);
      std::feraiseexcept(FE_DIVBYZERO);
      const int flags = std::fetestexcept(FE_ALL_EXCEPT);
      renderer->end_drawn_frame();
      require(std::fegetround() == FE_DOWNWARD && std::fetestexcept(FE_ALL_EXCEPT) == flags,
              "camera-FP completion changed the guest environment");
    }
    const auto state = renderer->camera_history_state();
    require(state.completed_frame() == number && state.pairs().size() == 2,
            "camera-bridge did not complete both views once");
    for (const auto& [view, pair] : state.pairs()) {
      require(pair.current && pair.current->mode == ((3U << 16) | 1U),
              "camera-bridge lost current or packed mode");
      if (number == 1)
        require(!pair.valid() && pair.reset == Reset::transition &&
                    state.last_reset() == Reset::transition,
                "camera-bridge first target frame did not seed transition history");
      else
        require(pair.valid() && pair.previous->frame == number - 1,
                "camera-bridge lost the previous drawn frame");
    }
  }
  const std::pair<const char*, std::function<void()>> transitions[] = {
      {"menu/cinematic canvas", [&] { renderer->set_frontend_canvas(true); }},
      {"Mech Lab", [&] { renderer->set_lab_preview_lighting(true); }},
      {"mission/load", [&] { renderer->reset_scene_resources(); }},
      {"pause/resume", [&] { renderer->reset_drawn_camera_history(); }},
      {"non-mission present", [&] { renderer->present(); renderer->present(); }}};
  for (const auto& [name, enter] : transitions) {
    enter();
    require(renderer->camera_history_state().pairs().empty(), name);
    const auto before_transition = renderer->camera_history_state().completed_frame();
    if (std::string_view(name) == "menu/cinematic canvas" || std::string_view(name) == "Mech Lab") {
      renderer->begin_drawn_frame(42, 1);
      require(!renderer->wants_drawn_camera(),
              "camera-nonmission context admitted a mission camera");
      renderer->end_drawn_frame(false);
      require(renderer->camera_history_state().completed_frame() == before_transition,
              "camera-nonmission draw advanced history");
    }
    renderer->set_frontend_canvas(false);
    renderer->set_lab_preview_lighting(false);
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(camera_history_fixture());
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 4, 28, .5f, 0xffe08040);
      renderer->end_scene();
      renderer->end_drawn_frame();
      const auto state = renderer->camera_history_state();
      require(state.completed_frame() == before_transition + recovery && state.pairs().size() == 1,
              "camera-transition did not record its first current camera");
      const auto& pair = state.pairs().begin()->second;
      require(pair.current && (recovery == 1
                  ? (!pair.valid() && pair.reset == Reset::transition &&
                     state.last_reset() == Reset::transition)
                  : (pair.valid() && pair.previous->frame == before_transition + 1)),
              "camera-transition did not recover on the second frame");
    }
    const auto recovered = renderer->camera_history_state();
    require(!recovered.pairs().empty() && recovered.pairs().begin()->second.valid(),
            "camera-transition never recovered with real camera samples");
  }
  {
    const auto before_abort = renderer->camera_history_state().completed_frame();
    renderer->begin_drawn_frame(42, 1);
    renderer->capture_drawn_camera(camera_history_fixture());
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 4, 28, .5f, 0xffe08040);
    renderer->end_scene();
    renderer->end_drawn_frame(false);
    require(renderer->camera_history_state().completed_frame() == before_abort &&
                renderer->camera_history_state().pairs().empty(),
            "camera-aborted hardware frame advanced history");
    renderer->present();
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(camera_history_fixture());
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 4, 28, .5f, 0xffe08040);
      renderer->end_scene();
      renderer->end_drawn_frame();
      const auto state = renderer->camera_history_state();
      require(state.completed_frame() == before_abort + recovery && state.pairs().size() == 1,
              "camera-aborted recovery lost sequence or current");
      const auto& pair = state.pairs().begin()->second;
      require(recovery == 1 ? pair.current && pair.reset == Reset::transition : pair.valid(),
              "camera-aborted recovery retained stale history");
    }
  }
  {
    sdlfe::CoreCriticalQuality quality;
    quality.antialiasing = "ssaa4";
    auto supersampled = make_check_renderer(window, backend, quality);
    supersampled->set_viewport(0, 0, 32, 32);
    for (unsigned number = 1; number <= 2; ++number) {
      supersampled->begin_drawn_frame(42, 1);
      supersampled->capture_drawn_camera(camera_history_fixture());
      supersampled->clear(true, 0, 0, 0);
      quad(*supersampled, 4, 28, .5f, 0xffe08040);
      supersampled->end_scene();
      supersampled->end_drawn_frame();
      const auto state = supersampled->camera_history_state();
      require(state.pairs().size() == 1 && state.pairs().begin()->second.current &&
                  state.pairs().begin()->second.current->sizes ==
                      std::array<unsigned, 6>{32, 32, 32, 32, 64, 64},
              "camera-sizes first SSAA frame lost the current raster size");
      require(number == 1 ? state.last_reset() == Reset::transition
                          : state.pairs().begin()->second.valid(),
              "camera-sizes SSAA recovery was delayed");
    }
    const auto state = supersampled->camera_history_state();
    require(!state.pairs().empty() && state.pairs().begin()->second.current->sizes ==
                std::array<unsigned, 6>{32, 32, 32, 32, 64, 64},
            "camera-sizes confused the SSAA raster with output pixels");
  }
  {
    cc_mw3_re::RendererBridgeConfig config;
    config.temporal_inputs = true;
    config.world_scale_percent = 75;
    mw34::vkscene::Renderer reduced(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                    {}, {1, 1, 1, false}, false, {}, false, config);
    mw34::vkscene::Scene scene{};
    scene.width = scene.height = 32;
    scene.has_depth = true;
    mw34::vkscene::Clear clear{};
    clear.flags = 3;
    clear.color[3] = 1.f;
    clear.z = 1.f;
    clear.rects.push_back({{0, 0}, {32, 32}});
    scene.clears.push_back(clear);
    scene.order.push_back({true, 0});
    DrawnFrame frame;
    for (unsigned number = 1; number <= 2; ++number) {
      frame.begin(42, 1);
      frame.observe(camera_history_fixture());
      reduced.begin_gameplay_world();
      reduced.render(scene, false, false);
      require(reduced.reduced_world_active_for_test(), "camera-reduced target was not active");
      if (number == 2) reduced.end_gameplay_world();
      reduced.complete_drawn_camera_frame(frame.finish());
      require(reduced.camera_history.pairs().size() == 1,
              "camera-reduced completion lost its first current camera");
      const auto& pair = reduced.camera_history.pairs().begin()->second;
      require(pair.current && pair.current->sizes ==
                  std::array<unsigned, 6>{32, 32, 32, 32, 24, 24},
              "camera-reduced active target reported output as internal dimensions");
      if (number == 1) reduced.end_gameplay_world();
      else require(pair.valid(), "camera-reduced active phase changed output attachment identity");
      reduced.reset_gameplay_world();
    }
    reduced.settle();
  }
#endif
  // Unusable camera sidecars must leave the off path's read-back pixels intact.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
  std::array<std::vector<std::uint32_t>, 2> images;
  for (unsigned sidecars = 0; sidecars < 2; ++sidecars) {
    auto off = make_check_renderer(window, backend);
    off->set_viewport(0, 0, 32, 32);
    if (sidecars) {
      off->begin_drawn_frame(42, 1);
      off->capture_drawn_camera({});
    }
    off->clear(true, 0, 0, 0);
    quad(*off, 4, 28, .5f, 0xffe08040);
    off->end_scene();
    if (sidecars) off->end_drawn_frame();
    int width{}, height{};
    require(off->read_back(&images[sidecars], &width, &height), "camera-off readback failed");
    require(off->camera_history_state().completed_frame() == 0, "camera-off advanced history");
  }
  require(images[0] == images[1], "camera-off changed guest pixels");
  std::fprintf(stderr, "camera-bridge: configuration, ordered completion and off bytes passed\n");
}
