// The player's performance monitor (#1262): off by default, on only when the
// launch asks, never in a benchmark, and really on the presented picture.
void check_performance_monitor_policy() {
    const auto monitor_on = [](const sdlfe::CoreCriticalAssets &assets) {
        return cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets)
            .performance_monitor;
    };
    sdlfe::CoreCriticalAssets assets{};
    require(assets.empty() && !monitor_on(assets), "The performance monitor is not off by default");
    assets.performance_monitor_explicit = assets.performance_monitor = true;
    require(!assets.empty(), "The performance monitor must require the Vulkan backend");
    require(monitor_on(assets), "The launch's performance monitor choice was not kept");
    sdlfe::benchmark::Run benchmark(
        {}, 0, 32, 32,
        std::filesystem::temp_directory_path() /
            ("mw3-performance-monitor-" + std::to_string(SDL_GetTicksNS())),
        {});
    assets.benchmark_run = &benchmark;
    // This policy-only configuration call creates no renderer. The GPU matrix
    // keeps validation on outside this scope; scored benchmarks must reject it.
    struct RestoreValidation {
        bool present = std::getenv("MW34_VK_VALIDATION") != nullptr;
        std::string value = present ? std::getenv("MW34_VK_VALIDATION") : "";
        static int set(const char *value) {
#ifdef _WIN32
            return _putenv_s("MW34_VK_VALIDATION", value ? value : "");
#else
            return value ? setenv("MW34_VK_VALIDATION", value, 1) : unsetenv("MW34_VK_VALIDATION");
#endif
        }
        ~RestoreValidation() { set(present ? value.c_str() : nullptr); }
    } restore_validation;
    require(RestoreValidation::set("0") == 0, "Cannot isolate benchmark validation policy");
    require(std::string_view(std::getenv("MW34_VK_VALIDATION")) == "0",
            "Benchmark policy did not isolate its CRT environment");
    require(!monitor_on(assets), "A benchmark would pay for the performance monitor");
    require(RestoreValidation::set("1") == 0, "Cannot exercise benchmark validation refusal");
    bool diagnostics_refused = false;
    try {
        (void)monitor_on(assets);
    } catch (const std::runtime_error &error) {
        diagnostics_refused = std::string_view(error.what()) ==
                              "Benchmark does not allow active renderer diagnostics";
    }
    require(diagnostics_refused, "A scored benchmark accepted active validation");
    assets.benchmark_run = nullptr;
    assets.performance_monitor = false;
    require(!monitor_on(assets), "The performance monitor ignored an explicit off");
}

// Presents a plain picture through the real window and reads the swapchain
// image back, with the monitor off and on.
void check_performance_monitor_gpu(SDL_Window *window) {
    namespace vk = mw34::vkscene;
    constexpr int width = 640, height = 480;
    int previous_width = 0, previous_height = 0;
    SDL_GetWindowSize(window, &previous_width, &previous_height);
    const bool was_hidden = (SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN) != 0;
    require(SDL_SetWindowSize(window, width, height) && SDL_ShowWindow(window) &&
                SDL_SyncWindow(window),
            SDL_GetError());
    SDL_PumpEvents();
    const auto native = cc_mw3_re::platform::get_window_native_handle(window);
    const std::vector<std::uint32_t> picture(std::size_t(width) * height, 0xff306090u);

    const auto presented_pixels = [&](bool monitor) {
        vk::Renderer::WindowSurface surface;
        surface.extensions = cc_mw3_re::platform::get_instance_extensions();
        surface.create = [&](VkInstance instance) {
            return cc_mw3_re::platform::create_surface(window, instance);
        };
        surface.destroy = cc_mw3_re::platform::destroy_surface;
        surface.is_visible = [](auto) { return true; };
        surface.get_drawable_size = [&](auto, long *drawable_width, long *drawable_height) {
            if (drawable_width)
                *drawable_width = width;
            if (drawable_height)
                *drawable_height = height;
        };
        cc_mw3_re::RendererBridgeConfig config;
        config.dxgi_present = false;
        config.strict_swapchain_readback = true;
        config.performance_monitor = monitor;
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, surface, {1, 1, 1, false}, false,
                              {}, false, config);
        vk::Scene scene{};
        scene.width = width;
        scene.height = height;
        scene.clears.push_back({1, {.2f, .4f, .6f, 1}, 0, {{{0, 0}, {width, height}}}});
        scene.order.push_back({true, 0});
        renderer.render(scene, false, false);
        require(renderer.present(native, reinterpret_cast<const std::uint8_t *>(picture.data()),
                                 width, height, width * 4, false, true),
                "The performance monitor check could not bind its window");
        vk::Renderer::ResidentPresentResult result;
        require(renderer.present_resident(native, width, height, false, nullptr, &result) &&
                    result.pixels.size() == picture.size() * 4,
                "The performance monitor check could not read the presented picture");
        std::vector<std::uint32_t> pixels(picture.size());
        std::memcpy(pixels.data(), result.pixels.data(), result.pixels.size());
        return pixels;
    };

    const auto without = presented_pixels(false);
    const auto with = presented_pixels(true);
    const auto panel =
        mw34::performance::paint_panel(mw34::performance::format_metrics({}), width, height);
    std::size_t text = 0;
    for (unsigned y = 0; y < unsigned(height); ++y)
        for (unsigned x = 0; x < unsigned(width); ++x) {
            const std::size_t index = std::size_t(y) * width + x;
            // The figures change the panel's width, so only rows prove its place.
            const bool panel_row = y >= panel.y && y < panel.y + panel.height;
            if (!panel_row)
                require(with[index] == without[index],
                        "The performance monitor changed the picture around it");
            text += with[index] == mw34::performance::kTextColor;
            require(without[index] != mw34::performance::kTextColor,
                    "The performance monitor drew while it was off");
        }
    require(text > 100, "The performance monitor is missing from the presented picture");

    if (was_hidden)
        SDL_HideWindow(window);
    require(SDL_SetWindowSize(window, previous_width, previous_height) && SDL_SyncWindow(window),
            SDL_GetError());
}
