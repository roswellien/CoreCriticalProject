// Authored checks of the live FSR path (#869). No game files are needed.
//
// World-fixed stripes, some thinner than a render pixel, are drawn for many jittered frames.
// Their exact coverage of every output pixel is known on paper, so the error of the finished
// picture can be measured. Only correct jitter, motion and reset inputs let FSR beat one
// enlarged frame; a wrong sign in any of them leaves ghosts or a shifted picture.
#if defined(MW3_FIDELITYFX_SDK)
namespace {

constexpr int kFsrCheckWidth = 480, kFsrCheckHeight = 320;
constexpr float kFsrPlaneDistance = 20.f;
constexpr int kFsrCheckFrames = 48;
constexpr int kFsrBorder = 24; // the pattern scrolls in from the edges, where no history exists

struct FsrStripes {
  float period, width;
};
constexpr FsrStripes kVerticalStripes{11.3f, 3.7f};
constexpr FsrStripes kHorizontalStripes{9.1f, 1.3f};

// Fraction of [low, low + 1] covered by stripes [k * period, k * period + width).
double stripe_coverage(const FsrStripes &stripes, double low) {
  const auto covered_before = [&](double x) {
    const double whole = std::floor(x / stripes.period);
    return whole * stripes.width + std::min(x - whole * stripes.period, double(stripes.width));
  };
  return covered_before(low + 1.0) - covered_before(low);
}

struct FsrPicture {
  double error{};    // root mean square against the exact picture, in 8-bit steps
  double contrast{}; // standard deviation of the picture, in 8-bit steps
  std::uint64_t dispatches{}, resets{}, skipped{};
  std::string version;
  std::vector<std::uint8_t> pixels;
  std::uint64_t overlapped_scenes{}, full_waits{};
};

// `pan` is how far the picture moves each frame, in output pixels. `cut_at` jumps the camera far
// enough to count as a cut on that frame. Sharpening exaggerates edges, so the error is measured
// with it off unless a check asks for the default (no value).
struct FsrStripeColors {
  std::uint32_t stripe{0xffffffffu};
  std::uint32_t background{0xff000000u};
};

FsrPicture render_fsr_stripes(bool fsr, unsigned scale_percent, std::array<float, 2> pan,
                              int cut_at = -1, std::optional<float> sharpness = 0.f,
                              FsrStripeColors colors = {},
                              std::optional<int> generation = {},
                              std::optional<bool> overlap = {}) {
  auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
  config.fsr = config.temporal_inputs = config.temporal_jitter = fsr;
  config.fsr_sharpness = sharpness;
  config.fsr_generation = generation;
  config.world_scale_percent = scale_percent;
  mw34::vkscene::Renderer renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                   {1, 1, 1, false}, false, {}, false, config);
  if (overlap)
    renderer.set_scene_overlap(*overlap);
  const platform::ProducerRect full{0, 0, kFsrCheckWidth, kFsrCheckHeight};
  const auto projection =
      temporal_camera_fixture(0, {}, 0.f, kFsrCheckWidth, kFsrCheckHeight, full).view.projection;
  mw34::temporal::DrawnFrame frame;
  std::array<float, 2> shift{};
  for (int index = 0; index < kFsrCheckFrames; ++index) {
    shift = {pan[0] * float(index), pan[1] * float(index)};
    std::array<float, 3> eye{-shift[0] * kFsrPlaneDistance / projection.fx,
                             -shift[1] * kFsrPlaneDistance / projection.fy, 0.f};
    if (cut_at >= 0 && index >= cut_at) {
      eye[0] -= 100.f; // over the 50 metre cut limit
      shift[0] += 100.f * projection.fx / kFsrPlaneDistance;
    }
    const auto camera =
        temporal_camera_fixture(0, eye, 0.f, kFsrCheckWidth, kFsrCheckHeight, full);
    auto scene = effect_scene(kFsrCheckWidth, kFsrCheckHeight);
    const float depth = 1.f / kFsrPlaneDistance;
    const auto add = [&](std::array<float, 4> rect, std::uint32_t color) {
      add_effect_quad(scene, camera, {rect, depth, color, 0, 0, true, true});
    };
    add({0, 0, kFsrCheckWidth, kFsrCheckHeight}, colors.background);
    const auto add_stripes = [&](const FsrStripes &stripes, float offset, float length,
                                 std::uint32_t color, bool vertical) {
      for (float at = std::floor(-offset / stripes.period) * stripes.period + offset; at < length;
           at += stripes.period) {
        const float end = at + stripes.width;
        if (vertical)
          add({at, 0, end, kFsrCheckHeight / 2}, color);
        else
          add({0, std::max(at, kFsrCheckHeight / 2.f), kFsrCheckWidth,
               std::max(end, kFsrCheckHeight / 2.f)},
              color);
      }
    };
    add_stripes(kVerticalStripes, shift[0], kFsrCheckWidth, colors.stripe, true);
    add_stripes(kHorizontalStripes, shift[1], kFsrCheckHeight, colors.stripe, false);

    frame.begin(42, 1);
    frame.observe(camera);
    const std::optional packet = frame.prepare();
    renderer.begin_gameplay_world(true);
    renderer.render(scene, false, false);
    renderer.end_gameplay_world(fsr ? packet : std::nullopt);
    renderer.complete_drawn_camera_frame(*packet);
    frame.commit();
  }

  const auto overlapped_scenes = renderer.overlapped_scenes();
  const auto full_waits = renderer.full_waits();
  auto pixels = renderer.output_color_for_test();
  double sum = 0, brightness = 0, squared_brightness = 0;
  std::size_t count = 0;
  for (int y = kFsrBorder; y < kFsrCheckHeight - kFsrBorder; ++y) {
    // The two patterns meet in the middle; their seam is not part of the measurement.
    if (std::abs(y - kFsrCheckHeight / 2) < 8)
      continue;
    for (int x = kFsrBorder; x < kFsrCheckWidth - kFsrBorder; ++x) {
      const double coverage = y < kFsrCheckHeight / 2
                                  ? stripe_coverage(kVerticalStripes, x - double(shift[0]))
                                  : stripe_coverage(kHorizontalStripes, y - double(shift[1]));
      const double actual = pixels.at((std::size_t(y) * kFsrCheckWidth + x) * 4);
      sum += (actual - coverage * 255.0) * (actual - coverage * 255.0);
      brightness += actual;
      squared_brightness += actual * actual;
      ++count;
    }
  }
  const auto totals = renderer.fsr_totals_for_test();
  const double mean = brightness / double(count);
  const double variance = squared_brightness / double(count) - mean * mean;
  return {std::sqrt(sum / double(count)), std::sqrt(variance), totals[0], totals[1], totals[2],
          renderer.fsr_version_for_test(), std::move(pixels), overlapped_scenes, full_waits};
}

// `generation` is 3, or unset for the best one this GPU offers. Returns the version that ran.
std::string check_fsr_generation(std::optional<int> generation) {
  struct Case {
    const char *name;
    unsigned scale_percent;
    std::array<float, 2> pan;
    double largest_share_of_plain_error;
  };
  const Case cases[]{
      {"67% still", 67, {0.f, 0.f}, .7},
      {"67% panning", 67, {.37f, -.23f}, .8},
      {"100% still", 100, {0.f, 0.f}, .7},
      {"100% panning", 100, {.37f, -.23f}, .8},
  };
  const auto with_fsr = [&](unsigned scale_percent, std::array<float, 2> pan, int cut_at = -1,
                            std::optional<float> sharpness = 0.f, FsrStripeColors colors = {}) {
    return render_fsr_stripes(true, scale_percent, pan, cut_at, sharpness, colors, generation);
  };
  std::string version;
  bool passed = true;
  for (const auto &test : cases) {
    const auto plain = render_fsr_stripes(false, test.scale_percent, test.pan);
    const auto upscaled = with_fsr(test.scale_percent, test.pan);
    version = upscaled.version;
    const bool good = upscaled.error < plain.error * test.largest_share_of_plain_error &&
                      upscaled.dispatches == kFsrCheckFrames && upscaled.resets == 1 &&
                      upscaled.skipped == 0;
    std::fprintf(stderr,
                 "fsr-upscale %s: %s: error %.2f plain, %.2f FSR; %llu frames, %llu resets, "
                 "%llu skipped%s\n",
                 version.c_str(), test.name, plain.error, upscaled.error,
                 static_cast<unsigned long long>(upscaled.dispatches),
                 static_cast<unsigned long long>(upscaled.resets),
                 static_cast<unsigned long long>(upscaled.skipped), good ? "" : " FAIL");
    passed = passed && good;
  }
  const auto plain_cut = render_fsr_stripes(false, 67, {}, kFsrCheckFrames / 2);
  const auto cut = with_fsr(67, {}, kFsrCheckFrames / 2);
  std::fprintf(stderr, "fsr-upscale: camera cut: error %.2f plain, %.2f FSR; %llu resets\n",
               plain_cut.error, cut.error, static_cast<unsigned long long>(cut.resets));

  // The default must reach the picture when the world is enlarged, and stay off at full size.
  // FSR leaves values already at black or white alone, so these stripes are two greys.
  const FsrStripeColors greys{0xffa0a0a0u, 0xff606060u};
  const auto unsharpened = with_fsr(67, {}, -1, 0.f, greys);
  const auto sharpened = with_fsr(67, {}, -1, std::nullopt, greys);
  const auto full_size = with_fsr(100, {}, -1, 0.f, greys);
  const auto full_size_default = with_fsr(100, {}, -1, std::nullopt, greys);
  std::fprintf(stderr,
               "fsr-upscale: default sharpening: contrast 67%% %.2f to %.2f, 100%% %.2f to %.2f\n",
               unsharpened.contrast, sharpened.contrast, full_size.contrast,
               full_size_default.contrast);

  require(passed, "FSR did not improve on a single enlarged frame");
  require(sharpened.contrast > unsharpened.contrast * 1.01,
          "FSR did not sharpen an enlarged world by default");
  require(std::abs(full_size_default.contrast - full_size.contrast) < full_size.contrast * .002,
          "FSR sharpened a full-size world by default");
  require(cut.resets == 2, "a camera cut did not reset the FSR history");
  return version;
}

// Preparing a frame while the GPU still works on the last one must not change the picture.
void check_fsr_scene_overlap() {
  for (const unsigned scale_percent : {67u, 100u}) {
    const auto render = [&](bool overlap) {
      return render_fsr_stripes(true, scale_percent, {.37f, -.23f}, -1, 0.f, {}, 3, overlap);
    };
    const auto waiting = render(false), overlapped = render(true);
    int largest_difference = 0;
    for (std::size_t at = 0; at < waiting.pixels.size(); ++at)
      largest_difference = std::max(
          largest_difference, std::abs(int(waiting.pixels[at]) - int(overlapped.pixels[at])));
    std::fprintf(stderr,
                 "fsr-upscale: overlap at %u%%: largest difference %d of 255; %llu scenes "
                 "overlapped; full waits %llu off, %llu on\n",
                 scale_percent, largest_difference,
                 static_cast<unsigned long long>(overlapped.overlapped_scenes),
                 static_cast<unsigned long long>(waiting.full_waits),
                 static_cast<unsigned long long>(overlapped.full_waits));
    require(waiting.overlapped_scenes == 0, "FSR frames overlapped with the overlap off");
    require(overlapped.overlapped_scenes > 0, "FSR frames did not overlap");
    // Only the first frames, which create everything, may wait for all earlier work.
    require(overlapped.full_waits < std::uint64_t(kFsrCheckFrames),
            "FSR still waits for the GPU every frame");
    require(largest_difference <= 1, "overlapping FSR frames changed the picture");
  }
}

// The player's options must reach the renderer, and a graphics card that cannot run FSR must
// still start, with the anti-aliasing the player chose.
void check_upscaler_options(SDL_Window *window, sdlfe::RendererBackend backend) {
  sdlfe::CoreCriticalQuality quality;
  quality.antialiasing = "ssaa2";
  sdlfe::CoreCriticalAssets assets;
  require(!cc_mw3_re::configure_bridge(backend, quality, assets).fsr,
          "FSR was on without being asked for");

  assets.upscaler = "fsr";
  const std::array<std::pair<const char *, unsigned>, 4> modes{
      {{"native", 100}, {"quality", 67}, {"balanced", 59}, {"performance", 50}}};
  for (const auto &[mode, percent] : modes) {
    assets.upscale_mode = mode;
    const auto config = cc_mw3_re::configure_bridge(backend, quality, assets);
    require(config.fsr && config.temporal_inputs && config.temporal_jitter &&
                config.world_scale_percent == percent && config.samples_x == 1 && !config.fxaa,
            "an upscale mode did not reach the renderer");
    require(!config.fsr_sharpness && !config.fsr_generation,
            "automatic sharpness or FSR version was not left to the upscaler");
  }
  assets.upscale_mode = "quality";
  assets.upscale_sharpness = 0.25f;
  assets.fsr3_only = true;
  const auto chosen = cc_mw3_re::configure_bridge(backend, quality, assets);
  require(chosen.fsr_sharpness == 0.25f && chosen.fsr_generation == 3,
          "the chosen sharpness or FSR version did not reach the renderer");

  const auto is_refused = [&](const sdlfe::CoreCriticalAssets &bad) {
    try {
      (void)cc_mw3_re::configure_bridge(backend, quality, bad);
    } catch (const std::runtime_error &) {
      return true;
    }
    return false;
  };
  auto bad = assets;
  bad.upscaler = "other";
  require(is_refused(bad), "an unknown upscaler was accepted");
  bad = assets;
  bad.upscale_mode = "other";
  require(is_refused(bad), "an unknown upscale mode was accepted");
  bad = assets;
  bad.world_scale_percent = 75;
  require(is_refused(bad), "--cc-world-scale was accepted together with an upscale mode");
  const auto benchmark_output = std::filesystem::temp_directory_path() /
                                ("mw3-fsr-options-" + std::to_string(SDL_GetTicksNS()));
  sdlfe::benchmark::Run benchmark({}, 0, 32, 32, benchmark_output, {});
  bad = assets;
  bad.benchmark_run = &benchmark;
  require(is_refused(bad), "a benchmark accepted the upscaler");

  {
    const auto renderer = make_check_renderer(window, backend, quality, assets);
    const auto state = cc_mw3_re::testing::upscaler_state(*renderer);
    require(state.fsr && state.fsr_version.starts_with("3.1.") && state.samples_x == 1 &&
                state.world_scale_percent == 67,
            "the renderer did not start with the chosen FSR");
    require(zcls::interp::camera_history_enabled(), "FSR runs without the camera history it needs");
  }
  struct LimitReset {
    ~LimitReset() { mw34::vkscene::storage_image_limit_for_test.store(0); }
  } limit_reset;
  mw34::vkscene::storage_image_limit_for_test.store(4);
  const auto renderer = make_check_renderer(window, backend, quality, assets);
  const auto state = cc_mw3_re::testing::upscaler_state(*renderer);
  require(!state.fsr && !state.temporal_inputs && state.fsr_version.empty() &&
              state.samples_x == 2 && state.world_scale_percent == 100,
          "without FSR the renderer did not use the chosen anti-aliasing at full resolution");
  require(!zcls::interp::camera_history_enabled(),
          "camera history stayed on after FSR turned out not to run");
  std::fprintf(stderr, "fsr-upscale: player options and the start without FSR passed\n");
}

// One small mission frame through the whole adapter. Returns whether its world was drawn reduced.
bool draw_fsr_mission_frame(cc_mw3_re::VulkanFrameRenderer &renderer, bool photo) {
  if (!photo) {
    renderer.begin_drawn_frame(42, 1);
    renderer.capture_drawn_camera(camera_history_fixture(0));
  }
  renderer.begin_gameplay_world();
  renderer.clear(true, 0, 0, 0);
  quad(renderer, 4, 300, .5f, 0xffe08040);
  renderer.end_scene();
  const bool reduced = cc_mw3_re::testing::upscaler_state(renderer).reduced_world_active;
  renderer.end_gameplay_world();
  if (!photo)
    renderer.end_drawn_frame();
  return reduced;
}

// FSR can run out of memory long after the start. The mission must go on, and the next one must
// get the player's anti-aliasing.
void check_fsr_failure_during_a_mission(SDL_Window *window, sdlfe::RendererBackend backend) {
  using mw34::vkscene::FsrFailureForTest;
  using mw34::vkscene::fsr_failure_for_test;
  struct Restore {
    ~Restore() { fsr_failure_for_test = FsrFailureForTest::none; }
  } restore;
  sdlfe::CoreCriticalQuality quality;
  quality.antialiasing = "ssaa2";
  sdlfe::CoreCriticalAssets assets;
  assets.upscaler = "fsr";
  assets.fsr3_only = true;
  for (const auto failure : {FsrFailureForTest::inputs, FsrFailureForTest::context,
                             FsrFailureForTest::dispatch}) {
    fsr_failure_for_test = FsrFailureForTest::none;
    const auto renderer = make_check_renderer(window, backend, quality, assets);
    renderer->set_viewport(0, 0, kFsrCheckWidth, kFsrCheckHeight);
    if (failure == FsrFailureForTest::dispatch) {
      require(draw_fsr_mission_frame(*renderer, false), "FSR's world was not reduced");
      require(!draw_fsr_mission_frame(*renderer, true),
              "a photo, which FSR cannot draw, was reduced");
      require(draw_fsr_mission_frame(*renderer, false), "FSR did not return after a photo");
      require(cc_mw3_re::testing::upscaler_state(*renderer).upscaled_frames == 2,
              "the mission frames did not go through FSR");
    }
    fsr_failure_for_test = failure;
    (void)draw_fsr_mission_frame(*renderer, false);
    const auto failed = cc_mw3_re::testing::upscaler_state(*renderer);
    require(failed.failed, "the failed upscale was not noticed");
    for (int frame = 0; frame < 3; ++frame)
      require(!draw_fsr_mission_frame(*renderer, false),
              "the world stayed reduced although FSR had failed");
    require(cc_mw3_re::testing::upscaler_state(*renderer).upscaled_frames ==
                failed.upscaled_frames,
            "FSR was tried again after it had failed");
    renderer->set_viewport(0, 0, kFsrCheckWidth - 32, kFsrCheckHeight - 32);
    require(!draw_fsr_mission_frame(*renderer, false),
            "a new window size brought the reduced world back");
    require(!cc_mw3_re::testing::temporal_inputs_readback(*renderer).allocated,
            "FSR's input images were kept or made again after it had failed");
    renderer->reset_scene_resources();
    (void)draw_fsr_mission_frame(*renderer, false);
    const auto next = cc_mw3_re::testing::upscaler_state(*renderer);
    require(!next.fsr && !next.failed && next.samples_x == 2 && next.world_scale_percent == 100,
            "the next mission did not use the chosen anti-aliasing");
  }
  std::fprintf(stderr, "fsr-upscale: failures during a mission and photo mode passed\n");
}

// FSR knows one jitter for the whole picture, so a zoom window opened later must use the main
// view's and not start a sequence of its own.
void check_fsr_zoom_window() {
  auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
  config.fsr = config.temporal_inputs = config.temporal_jitter = true;
  config.fsr_generation = 3;
  config.world_scale_percent = 67;
  mw34::vkscene::Renderer renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                   {1, 1, 1, false}, false, {}, false, config);
  const platform::ProducerRect full{0, 0, kFsrCheckWidth, kFsrCheckHeight};
  const platform::ProducerRect corner{kFsrCheckWidth / 2, 0, kFsrCheckWidth / 2,
                                      kFsrCheckHeight / 2};
  const auto main_view =
      temporal_camera_fixture(0, {}, 0.f, kFsrCheckWidth, kFsrCheckHeight, full);
  const auto zoom = temporal_camera_fixture(1, {}, 0.f, kFsrCheckWidth, kFsrCheckHeight, corner);
  auto jumped_zoom = zoom;
  jumped_zoom.view.projection.fx *= 2.f;
  jumped_zoom.view.projection.fy *= 2.f;
  jumped_zoom.view.projection.fx_near *= 2.f;
  jumped_zoom.view.projection.fy_near *= 2.f;
  struct Step {
    const char *name;
    const platform::DrawnCamera *zoom;
    bool resets;
  };
  const Step steps[]{{"first frame", nullptr, true},  {"main only", nullptr, false},
                     {"main only", nullptr, false},   {"zoom opens", &zoom, true},
                     {"zoom stays", &zoom, false},    {"zoom jumps", &jumped_zoom, true},
                     {"zoom stays", &jumped_zoom, false}, {"zoom closes", nullptr, true},
                     {"main only", nullptr, false}};
  mw34::temporal::DrawnFrame frame;
  for (const auto &step : steps) {
    auto scene = effect_scene(kFsrCheckWidth, kFsrCheckHeight);
    const auto add = [&](const platform::DrawnCamera &camera, const platform::ProducerRect &rect) {
      add_effect_quad(scene, camera,
                      {{float(rect.x), float(rect.y), float(rect.x + rect.width),
                        float(rect.y + rect.height)},
                       1.f / kFsrPlaneDistance, 0xff8080ffu, 0, 0, true, true});
    };
    frame.begin(42, 1);
    frame.observe(main_view);
    add(main_view, full);
    if (step.zoom) {
      frame.observe(*step.zoom);
      add(*step.zoom, corner);
    }
    const std::optional packet = frame.prepare();
    const auto resets_before = renderer.fsr_totals_for_test()[1];
    renderer.begin_gameplay_world(true);
    renderer.render(scene, false, false);
    renderer.end_gameplay_world(packet);
    renderer.complete_drawn_camera_frame(*packet);
    frame.commit();
    const bool reset = renderer.fsr_totals_for_test()[1] != resets_before;
    const std::string wrong_reset = std::string("FSR's history reset is wrong: ") + step.name;
    require(reset == step.resets, wrong_reset.c_str());
    if (!step.zoom)
      continue;
    // A drawn view reports the jitter its geometry was really shifted by.
    std::array<std::optional<std::array<float, 2>>, 2> jitter;
    for (const auto &[view, pair] : renderer.camera_history.pairs())
      if (view.role < 2 && pair.current)
        jitter[view.role] = pair.current->jitter;
    require(jitter[0] && jitter[1], "the zoom check lost a view");
    require(*jitter[0] != std::array<float, 2>{}, "the main view was not jittered");
    require(*jitter[0] == *jitter[1], "the zoom window's jitter differs from the main view's");
  }
}

void check_fsr_upscale(SDL_Window *window, sdlfe::RendererBackend backend) {
  check_upscaler_options(window, backend);
  check_fsr_failure_during_a_mission(window, backend);
  check_fsr_zoom_window();
  check_fsr_scene_overlap();
  const std::string older = check_fsr_generation(3);
  require(older.starts_with("3.1."), "asking for FSR 3 ran another version");
  // The best version must be FSR 4 exactly when this GPU can run it.
  bool offers_fsr4 = true;
  try {
    (void)render_fsr_stripes(true, 67, {}, -1, 0.f, {}, 4);
  } catch (const std::exception &error) {
    if (std::string_view(error.what()).find("offers no FSR 4") == std::string_view::npos)
      throw;
    offers_fsr4 = false;
  }
  if (!offers_fsr4) {
    const auto fallback = render_fsr_stripes(true, 67, {});
    std::fprintf(stderr, "fsr-upscale: no FSR 4 on this GPU, FSR %s runs instead\n",
                 fallback.version.c_str());
    require(fallback.version == older, "FSR did not fall back to version 3.1");
    return;
  }
  const std::string best = check_fsr_generation(std::nullopt);
  require(best.starts_with("4."), "FSR 4 is offered but was not chosen");
}

} // namespace
#endif
