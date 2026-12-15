  // --- Part 5: Enhanced explosions opt-in, dual catalogs, sheets & tracking (#1049) ---
  {
    using namespace mw34::blasts;

    // 5a. Tracker unit checks: return status, invalid geometry, overflow without
    // eviction, duplicate/matching observations, and wreck fire discrimination.
    {
      const SpriteSize base{{10.0f, 2.0f, 0.0f}, 3.0f};
      const float nan = std::numeric_limits<float>::quiet_NaN();
      const float inf = std::numeric_limits<float>::infinity();

      BlastTracker blasts;
      require(!blasts.observe(SpriteSize{{0.0f, 0.0f, 0.0f}, 0.0f}, 1.0),
              "BlastTracker accepted zero-radius sprite");
      require(!blasts.observe(SpriteSize{{0.0f, 0.0f, 0.0f}, -2.0f}, 1.0),
              "BlastTracker accepted negative-radius sprite");
      require(!blasts.observe(SpriteSize{{0.0f, 0.0f, 0.0f}, nan}, 1.0),
              "BlastTracker accepted NaN-radius sprite");
      require(!blasts.observe(SpriteSize{{nan, 0.0f, 0.0f}, 3.0f}, 1.0),
              "BlastTracker accepted NaN-centre sprite");
      require(!blasts.observe(SpriteSize{{0.0f, inf, 0.0f}, 3.0f}, 1.0),
              "BlastTracker accepted Inf-centre sprite");
      require(!blasts.observe(base, nan),
              "BlastTracker accepted NaN time");
      require(blasts.pending() == 0, "Invalid sprites queued pending blasts");

      // Fill to kMaxPending with well-separated blasts.
      for (std::size_t i = 0; i < kMaxPending; ++i) {
        const SpriteSize s{{static_cast<float>(i) * 100.0f, 2.0f, 0.0f}, 3.0f};
        require(blasts.observe(s, 1.0), "BlastTracker rejected blast below capacity");
      }
      require(blasts.pending() == kMaxPending, "BlastTracker did not reach kMaxPending");
      // Matching an existing tracked blast while full is still accepted.
      require(blasts.observe(SpriteSize{{0.0f, 2.0f, 0.0f}, 3.0f}, 1.05),
              "BlastTracker rejected matching observation while full");
      // A new blast past capacity is rejected without evicting pending work.
      require(!blasts.observe(SpriteSize{{99999.0f, 2.0f, 0.0f}, 3.0f}, 1.05),
              "BlastTracker accepted overflow blast");
      require(blasts.pending() == kMaxPending, "Overflow changed pending blast count");
      platform::Blast first{};
      require(blasts.take(&first, 1) == 1 && first.id == 1,
              "Overflow evicted oldest pending blast");

      // FireTracker: wreck discrimination, invalid geometry, and overflow without eviction.
      FireTracker fires;
      const SpriteSize mech_hit{{20.0f, 4.0f, 0.0f}, 2.0f};
      require(!fires.observe(mech_hit, 1.0),
              "FireTracker accepted fire sprite with no wreck area (living mech)");
      platform::Blast living_far{};
      living_far.position[0] = 200.0f;
      living_far.position[2] = 0.0f;
      living_far.radius = 15.0f;
      fires.set_wreck_areas(&living_far, 1);
      require(!fires.observe(mech_hit, 1.0),
              "FireTracker accepted fire sprite outside wreck area");
      require(!fires.observe(SpriteSize{{200.0f, nan, 0.0f}, 2.0f}, 1.0),
              "FireTracker accepted NaN-centre fire sprite");
      require(!fires.observe(SpriteSize{{200.0f, 4.0f, 0.0f}, 2.0f}, nan),
              "FireTracker accepted NaN time");

      std::vector<platform::Blast> many_wrecks(kMaxFires + 2);
      for (std::size_t i = 0; i < many_wrecks.size(); ++i) {
        many_wrecks[i].position[0] = static_cast<float>(i) * 100.0f;
        many_wrecks[i].position[2] = 0.0f;
        many_wrecks[i].radius = 15.0f;
      }
      fires.set_wreck_areas(many_wrecks.data(), many_wrecks.size());
      for (std::size_t i = 0; i < kMaxFires; ++i) {
        const SpriteSize f{{static_cast<float>(i) * 100.0f, 3.0f, 0.0f}, 2.0f};
        require(fires.observe(f, 1.0), "FireTracker rejected wreck fire below cap");
      }
      require(fires.size() == kMaxFires, "FireTracker did not reach kMaxFires");
      require(fires.observe(SpriteSize{{0.0f, 3.0f, 0.0f}, 2.0f}, 1.05),
              "FireTracker rejected matching wreck fire while full");
      require(!fires.observe(SpriteSize{{static_cast<float>(kMaxFires) * 100.0f, 3.0f, 0.0f}, 2.0f}, 1.05),
              "FireTracker accepted overflow wreck fire");
      require(fires.size() == kMaxFires, "FireTracker overflow changed tracked fire count");
    }

    // 5b. CoreCriticalAssets::empty() and bridge configuration isolation.
    {
      sdlfe::CoreCriticalAssets empty_assets;
      require(empty_assets.empty(), "Default CoreCriticalAssets should be empty");
      sdlfe::CoreCriticalAssets only_visual;
      only_visual.enhanced_explosions_catalog = "visual.bin";
      require(!only_visual.empty(), "enhanced_explosions_catalog must make CoreCriticalAssets non-empty");
    }

    // Set up synthetic temp directory, catalogs, and 7 minimal valid MW3H sheets.
    int window_count = 0;
    auto **windows = SDL_GetWindows(&window_count);
    auto *window = window_count ? windows[0] : nullptr;
    SDL_free(windows);
    require(window != nullptr, "Blast checks need the test window");
    const auto backend = SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN
        ? sdlfe::RendererBackend::core_critical_wsi
        : sdlfe::RendererBackend::core_critical_dxgi;
    const auto dir = std::filesystem::u8path(SDL_GetBasePath()) /
        ("blast-checks-" + std::to_string(SDL_GetTicksNS()));
    std::filesystem::create_directories(dir);
    struct TempCleanup {
      std::filesystem::path path;
      ~TempCleanup() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
      }
    } temp_cleanup{dir};

    auto write_bytes = [](const std::filesystem::path &path, const std::vector<uint8_t> &bytes) {
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
      require(bool(out), "Could not write blast check fixture");
      return path.string();
    };
    auto append_u32 = [](std::vector<uint8_t> &buf, uint32_t v) {
      for (int i = 0; i < 4; ++i)
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
    };
    auto append_u64 = [](std::vector<uint8_t> &buf, uint64_t v) {
      for (int i = 0; i < 8; ++i)
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
    };
    auto append_f32 = [&](std::vector<uint8_t> &buf, float v) {
      uint32_t bits = 0;
      std::memcpy(&bits, &v, sizeof(bits));
      append_u32(buf, bits);
    };
    auto make_catalog = [&](const std::vector<std::pair<mw34::materials::SurfaceKey, Emitter>> &entries) {
      std::vector<uint8_t> buf{'M', 'W', 'F', 'X', '1', 0, 0, 0};
      append_u32(buf, static_cast<uint32_t>(entries.size()));
      for (const auto &[k, e] : entries) {
        append_u32(buf, k.width);
        append_u32(buf, k.height);
        append_u32(buf, k.format);
        append_u32(buf, e.kind);
        append_u64(buf, k.hash);
        append_f32(buf, e.radius);
        append_f32(buf, e.intensity);
        append_f32(buf, e.lifetime);
        for (float c : e.color) append_f32(buf, c);
      }
      return buf;
    };
    auto write_sheets = [&](const std::filesystem::path &folder,
                            std::size_t skip_index = ::platform::kBlastSheetCount) {
      std::filesystem::create_directories(folder);
      for (std::size_t i = 0; i < ::platform::kBlastSheetCount; ++i) {
        if (i == skip_index) continue;
        const auto &info = ::platform::kBlastSheets[i];
        const uint32_t w = static_cast<uint32_t>(::platform::kBlastSheetColumns);
        const uint32_t h = static_cast<uint32_t>(info.rows);
        std::vector<uint8_t> buf{'M', 'W', '3', 'H'};
        append_u32(buf, w);
        append_u32(buf, h);
        append_f32(buf, 0.0f);
        append_f32(buf, 0.0f);
        append_f32(buf, 1.0f);
        append_f32(buf, 1.0f);
        buf.resize(buf.size() + std::size_t(w) * h * 4, 0xffu);
        write_bytes(folder / info.file, buf);
      }
      return folder.string();
    };

    const mw34::materials::SurfaceKey key_both{2, 2, 1, 0x1001};
    const mw34::materials::SurfaceKey key_fire{2, 2, 1, 0x1002};
    const mw34::materials::SurfaceKey key_light_only{2, 2, 1, 0x1003};
    const mw34::materials::SurfaceKey key_visual_only{2, 2, 1, 0x1004};
    const mw34::materials::SurfaceKey key_ordinary{2, 2, 1, 0x1005};

    const Emitter nuke_emitter{6, 45.0f, 1.0f, 0.5f, {1.0f, 0.6f, 0.2f}};
    const Emitter fire_emitter{6, 28.0f, 1.0f, 0.5f, {1.0f, 0.5f, 0.1f}};

    const std::string shared_cat = write_bytes(
        dir / "shared.bin", make_catalog({{key_both, nuke_emitter}, {key_fire, fire_emitter}}));
    const std::string light_cat = write_bytes(
        dir / "light_only.bin",
        make_catalog({{key_both, nuke_emitter}, {key_light_only, nuke_emitter}}));
    const std::string visual_cat = write_bytes(
        dir / "visual_only.bin",
        make_catalog({{key_both, nuke_emitter},
                      {key_visual_only, nuke_emitter},
                      {key_fire, fire_emitter}}));
    const std::string empty_cat = write_bytes(dir / "empty.bin", {});
    const std::string bad_cat = write_bytes(dir / "bad.bin", {'N', 'O', 'P', 'E', 0, 0, 0, 0});
    const std::string sheets_ok = write_sheets(dir / "sheets_ok");
    const std::string sheets_missing = write_sheets(dir / "sheets_missing", 6);

    // Save/restore global projection, camera, timer, and surface key state.
    struct WorldStateGuard {
      zmth::Projection saved_proj = zmth::projection();
      zmth::View saved_view = zmth::view();
      double saved_time = ztimer::state().total_scaled;
      ~WorldStateGuard() {
        zmth::projection() = saved_proj;
        zmth::view() = saved_view;
        ztimer::state().total_scaled = saved_time;
        mw34::materials::clear_active_surface_key();
      }
    } world_guard;

    zmth::projection().near_z = 1.0f;
    zmth::projection().fx_near = 400.0f;
    zmth::projection().fy_near = 400.0f;
    zmth::projection().cx = 320.0f;
    zmth::projection().cy = 240.0f;
    zmth::projection().far_z = 1000.0f;
    std::fill(std::begin(zmth::view().camera.m), std::end(zmth::view().camera.m), 0.0f);
    zmth::view().camera.m[0] = 1.0f;
    zmth::view().camera.m[4] = 1.0f;
    zmth::view().camera.m[8] = 1.0f;
    ztimer::state().total_scaled = 10.0;

    const platform::MissionIdentity c1m1{0, 1};
    auto make_sprite_tex = [](platform::Render3D &r, const mw34::materials::SurfaceKey &key) {
      const uint8_t rgba[16] = {255, 255, 255, 255, 255, 255, 255, 255,
                                255, 255, 255, 255, 255, 255, 255, 255};
      mw34::materials::set_active_surface_key(key);
      const int32_t handle = r.create_texture(2, 2, rgba, 1);
      mw34::materials::clear_active_surface_key();
      return handle;
    };
    auto draw_quad = [](platform::Render3D &r, int32_t tex, float x0, float y0, float x1, float y1,
                        float sz) {
      platform::TLVertex v[4]{};
      v[0].sx = x0; v[0].sy = y0; v[0].sz = sz; v[0].rhw = sz; v[0].diffuse = 0xffffffff;
      v[1].sx = x1; v[1].sy = y0; v[1].sz = sz; v[1].rhw = sz; v[1].diffuse = 0xffffffff;
      v[2].sx = x1; v[2].sy = y1; v[2].sz = sz; v[2].rhw = sz; v[2].diffuse = 0xffffffff;
      v[3].sx = x0; v[3].sy = y1; v[3].sz = sz; v[3].rhw = sz; v[3].diffuse = 0xffffffff;
      platform::DrawState state{};
      state.texture = tex;
      state.blend = true;
      r.draw(platform::Primitive::kFan, v, 4, state);
    };

    // 5c. Stale environment: no implicit opt-in, and dynamic-lighting reset
    // does not clear an explicit enhanced_explosions_catalog.
    {
      struct EnvGuard {
        std::optional<std::string> prev_lights, prev_cat;
        EnvGuard() {
          if (const char *v = SDL_getenv("MW34_EFFECT_LIGHTS")) prev_lights = v;
          if (const char *v = SDL_getenv("MW34_EFFECT_LIGHT_CATALOG")) prev_cat = v;
        }
        ~EnvGuard() {
          if (prev_lights) SDL_setenv_unsafe("MW34_EFFECT_LIGHTS", prev_lights->c_str(), 1);
          else SDL_unsetenv_unsafe("MW34_EFFECT_LIGHTS");
          if (prev_cat) SDL_setenv_unsafe("MW34_EFFECT_LIGHT_CATALOG", prev_cat->c_str(), 1);
          else SDL_unsetenv_unsafe("MW34_EFFECT_LIGHT_CATALOG");
        }
      } env_guard;
      SDL_setenv_unsafe("MW34_EFFECT_LIGHTS", "1", 1);
      SDL_setenv_unsafe("MW34_EFFECT_LIGHT_CATALOG", shared_cat.c_str(), 1);

      sdlfe::CoreCriticalAssets omitted;
      omitted.lighting = "flat";
      omitted.blast_sheets = sheets_ok;
      const auto cfg_omitted = cc_mw3_re::configure_bridge(backend, {}, omitted);
      require(cfg_omitted.enhanced_explosions_catalog.empty(),
              "Stale env or blast_sheets implicitly opted into enhanced explosions");

      sdlfe::CoreCriticalAssets dl_off_visual_on;
      dl_off_visual_on.dynamic_lighting_explicit = true;
      dl_off_visual_on.dynamic_lighting = false;
      dl_off_visual_on.enhanced_explosions_catalog = visual_cat;
      dl_off_visual_on.blast_sheets = sheets_ok;
      const auto cfg_independent = cc_mw3_re::configure_bridge(backend, {}, dl_off_visual_on);
      require(!cfg_independent.effect_lights &&
                  cfg_independent.enhanced_explosions_catalog == visual_cat,
              "Dynamic-lighting reset cleared enhanced_explosions_catalog");
    }

    // 5d. Omitted request (sheets data only) and 4 lighting/visual combinations.
    {
      // (1) Lighting OFF, Visual OFF (even with blast_sheets directory provided).
      sdlfe::CoreCriticalAssets off_off;
      off_off.dynamic_lighting_explicit = true;
      off_off.dynamic_lighting = false;
      off_off.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, off_off);
      r->mission_scene_changed(c1m1, true);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "blast_sheets alone activated enhanced explosions");
      const int32_t tex = make_sprite_tex(*r, key_both);
      r->begin_scene();
      const auto before = r->scene_binding_statistics().draws;
      draw_quad(*r, tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == before + 1,
              "Stock blast sprite suppressed when both lighting and visual are off");
      platform::Blast out[4];
      require(r->take_blasts(out, 4) == 0, "Blasts reported when visual is off");
      r->end_scene();
    }
    {
      // (2) Lighting ON, Visual OFF.
      sdlfe::CoreCriticalAssets on_off;
      on_off.lighting = "flat";
      on_off.dynamic_lighting_explicit = true;
      on_off.dynamic_lighting = true;
      on_off.effect_lights = true;
      on_off.effect_light_catalog = shared_cat;
      on_off.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, on_off);
      r->mission_scene_changed(c1m1, true);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "Lighting ON without --cc-enhanced-explosions activated enhanced explosions");
      const int32_t tex = make_sprite_tex(*r, key_both);
      r->begin_scene();
      const auto before = r->scene_binding_statistics().draws;
      draw_quad(*r, tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == before + 1,
              "Lighting ON without visual opt-in suppressed stock blast sprite");
      platform::Blast out[4];
      require(r->take_blasts(out, 4) == 0, "Lighting ON without visual opt-in queued blasts");
      r->end_scene();
    }
    {
      // (3) Lighting OFF, Visual ON (visual-only): readiness, suppression,
      // duplicate observation, invalid sprite, fire on living mech vs wreck.
      sdlfe::CoreCriticalAssets off_on;
      off_on.dynamic_lighting_explicit = true;
      off_on.dynamic_lighting = false;
      off_on.enhanced_explosions_catalog = shared_cat;
      off_on.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, off_on);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "Enhanced explosions active before mission preload upload receipts");
      r->mission_scene_changed(c1m1, true);
      require(r->wants_modern_blasts() && r->blast_sheets_ready(),
              "Visual-only enhanced explosions did not activate after mission preload");
      const int32_t blast_tex = make_sprite_tex(*r, key_both);
      const int32_t fire_tex = make_sprite_tex(*r, key_fire);
      const int32_t ord_tex = make_sprite_tex(*r, key_ordinary);
      r->begin_scene();
      // Ordinary sprite stays drawn.
      auto draws = r->scene_binding_statistics().draws;
      draw_quad(*r, ord_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws + 1,
              "Ordinary sprite was suppressed in visual-only mode");
      // Invalid/unplaceable blast sprite (sz = 0) is NOT suppressed.
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, blast_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.0f);
      require(r->scene_binding_statistics().draws == draws + 1,
              "Invalid unplaceable blast sprite was suppressed");
      platform::Blast taken[4];
      require(r->take_blasts(taken, 4) == 0, "Invalid blast sprite queued a blast");
      // Valid blast sprite: suppressed and queued once; duplicate frame suppressed, not re-queued.
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, blast_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws,
              "Accepted blast sprite was not suppressed in visual-only mode");
      draw_quad(*r, blast_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws,
              "Matching duplicate blast sprite was not suppressed");
      require(r->take_blasts(taken, 4) == 1, "Duplicate blast sprite queued more than one blast");
      // Fire on living mech (no wreck area): NOT suppressed, burning_fires() == 0.
      r->wreck_fire_areas(nullptr, 0);
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, fire_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws + 1,
              "Fire sprite on a living mech was suppressed");
      require(r->burning_fires(taken, 4) == 0, "Living mech fire was handed over as a wreck fire");
      // Same fire sprite inside a wreck area: suppressed, burning_fires() == 1.
      platform::Blast wreck{};
      wreck.position[0] = 0.0f;
      wreck.position[2] = 5.0f;
      wreck.radius = 20.0f;
      r->wreck_fire_areas(&wreck, 1);
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, fire_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws,
              "Wreck fire sprite inside wreck area was not suppressed");
      require(r->burning_fires(taken, 4) == 1, "Accepted wreck fire was not handed over");
      r->end_scene();
    }
    {
      // (4) Lighting ON, Visual ON (shared catalog path).
      sdlfe::CoreCriticalAssets on_on;
      on_on.lighting = "flat";
      on_on.dynamic_lighting_explicit = true;
      on_on.dynamic_lighting = true;
      on_on.effect_lights = true;
      on_on.effect_light_catalog = shared_cat;
      on_on.enhanced_explosions_catalog = shared_cat;
      on_on.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, on_on);
      r->mission_scene_changed(c1m1, true);
      require(r->wants_modern_blasts() && r->blast_sheets_ready(),
              "Shared lighting+visual enhanced explosions did not activate");
      const int32_t blast_tex = make_sprite_tex(*r, key_both);
      r->begin_scene();
      const auto draws = r->scene_binding_statistics().draws;
      draw_quad(*r, blast_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws,
              "Shared lighting+visual did not suppress accepted blast sprite");
      platform::Blast taken[4];
      require(r->take_blasts(taken, 4) == 1, "Shared lighting+visual did not queue blast");
      r->end_scene();
    }

    // 5e. Distinct valid lighting and visual catalogs; key present in only one.
    {
      sdlfe::CoreCriticalAssets distinct;
      distinct.lighting = "flat";
      distinct.dynamic_lighting_explicit = true;
      distinct.dynamic_lighting = true;
      distinct.effect_lights = true;
      distinct.effect_light_catalog = light_cat;
      distinct.enhanced_explosions_catalog = visual_cat;
      distinct.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, distinct);
      r->mission_scene_changed(c1m1, true);
      require(r->wants_modern_blasts() && r->blast_sheets_ready(),
              "Distinct lighting and visual catalogs failed to activate");
      const int32_t t_light = make_sprite_tex(*r, key_light_only);
      const int32_t t_visual = make_sprite_tex(*r, key_visual_only);
      const int32_t t_both = make_sprite_tex(*r, key_both);
      r->begin_scene();
      auto draws = r->scene_binding_statistics().draws;
      draw_quad(*r, t_light, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws + 1,
              "Key present only in lighting catalog was suppressed as a blast");
      platform::Blast taken[4];
      require(r->take_blasts(taken, 4) == 0,
              "Key present only in lighting catalog queued a blast");
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, t_visual, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      require(r->scene_binding_statistics().draws == draws,
              "Key present only in visual catalog was not suppressed");
      require(r->take_blasts(taken, 4) == 1,
              "Key present only in visual catalog did not queue a blast");
      draws = r->scene_binding_statistics().draws;
      draw_quad(*r, t_both, 100.0f, 100.0f, 180.0f, 180.0f, 0.05f);
      require(r->scene_binding_statistics().draws == draws,
              "Key present in both distinct catalogs was not suppressed");
      require(r->take_blasts(taken, 4) == 1,
              "Key present in both distinct catalogs did not queue a blast");
      r->end_scene();
    }

    const std::string fire_only = write_bytes(dir / "fire_only.bin", make_catalog({{key_fire, fire_emitter}}));
    for (const auto &lights : {fire_only, shared_cat}) {
      sdlfe::CoreCriticalAssets a;
      a.lighting = "flat";
      a.dynamic_lighting_explicit = true;
      a.dynamic_lighting = true;
      a.effect_lights = true;
      a.effect_light_catalog = lights;
      a.enhanced_explosions_catalog = fire_only;
      a.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, a);
      r->mission_scene_changed(c1m1, true);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(), "Fire-only catalog activated enhanced explosions");
    }

    // 5f. Wrong or empty visual catalog: retains stock, never breaks working lights.
    // Fatal validation for required lighting catalog is preserved.
    for (const std::string &bad_visual : {empty_cat, bad_cat, (dir / "nonexistent.bin").string()}) {
      sdlfe::CoreCriticalAssets bad_with_lights;
      bad_with_lights.lighting = "flat";
      bad_with_lights.dynamic_lighting_explicit = true;
      bad_with_lights.dynamic_lighting = true;
      bad_with_lights.effect_lights = true;
      bad_with_lights.effect_light_catalog = shared_cat;
      bad_with_lights.enhanced_explosions_catalog = bad_visual;
      bad_with_lights.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, bad_with_lights);
      r->mission_scene_changed(c1m1, true);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "Wrong/empty visual catalog activated enhanced explosions");
    }
    {
      sdlfe::CoreCriticalAssets bad_required_lights;
      bad_required_lights.lighting = "flat";
      bad_required_lights.dynamic_lighting_explicit = true;
      bad_required_lights.dynamic_lighting = true;
      bad_required_lights.effect_lights = true;
      bad_required_lights.effect_light_catalog = bad_cat;
      bool threw = false;
      try {
        (void)make_check_renderer(window, backend, {}, bad_required_lights);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      require(threw, "Invalid required lighting catalog did not throw");
    }

    // 5g. Missing blast sheet: optional fallback to stock, no throw.
    {
      sdlfe::CoreCriticalAssets missing_sheet;
      missing_sheet.dynamic_lighting_explicit = true;
      missing_sheet.dynamic_lighting = false;
      missing_sheet.enhanced_explosions_catalog = shared_cat;
      missing_sheet.blast_sheets = sheets_missing;
      auto r = make_check_renderer(window, backend, {}, missing_sheet);
      r->mission_scene_changed(c1m1, true);
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "Missing blast sheet activated enhanced explosions");
    }

    // 5h. Interrupted preload, recovery on next preload, reset invalidation,
    // and lost-receipt invalidation.
    {
      sdlfe::CoreCriticalAssets full_visual;
      full_visual.dynamic_lighting_explicit = true;
      full_visual.dynamic_lighting = false;
      full_visual.enhanced_explosions_catalog = shared_cat;
      full_visual.blast_sheets = sheets_ok;
      auto r = make_check_renderer(window, backend, {}, full_visual);
      mw34::vkscene::PreloadFaultInjection fault{};
      fault.override_budget = true;
      fault.synthetic_heap_budget_bytes = mw34::vkscene::kMinimumPreloadHeadroomBytes;
      cc_mw3_re::testing::set_preload_fault_injection(*r, fault);
      r->mission_scene_changed(c1m1, true);
      const auto fault_state = cc_mw3_re::testing::preload_test_state(*r);
      require(fault_state.last_preload_stopped &&
              fault_state.stop_info.reason == mw34::vkscene::PreloadStopReason::budget_denied &&
              fault_state.stop_info.heap_budget_bytes == fault_state.stop_info.headroom_bytes &&
              fault_state.prepared_staged_bytes == 0 && fault_state.native_staged_bytes == 0,
              "Actual preload allocations crossed the synthetic budget cap");
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "Interrupted preload marked blast sheets ready without all 7 receipts");

      // Clear fault and reload mission: all 7 receipts complete.
      cc_mw3_re::testing::set_preload_fault_injection(*r, {});
      r->mission_scene_changed(c1m1, true);
      require(r->wants_modern_blasts() && r->blast_sheets_ready(),
              "Completed preload after interruption did not activate enhanced explosions");

      // Queue a blast, then reset scene resources: readiness invalidated & stale tracking cleared.
      const int32_t blast_tex = make_sprite_tex(*r, key_both);
      r->begin_scene();
      draw_quad(*r, blast_tex, 280.0f, 200.0f, 360.0f, 280.0f, 0.2f);
      r->end_scene();
      r->reset_scene_resources();
      require(!r->wants_modern_blasts() && !r->blast_sheets_ready(),
              "reset_scene_resources did not invalidate blast sheet readiness");
      platform::Blast stale[4];
      require(r->take_blasts(stale, 4) == 0 && r->burning_fires(stale, 4) == 0,
              "reset_scene_resources left stale blast or fire tracking");

      // Next mission re-uploads sheets; freeing unused textures loses receipts.
      r->mission_scene_changed(c1m1, true);
      require(r->wants_modern_blasts() && r->blast_sheets_ready(),
              "Mission preload after reset did not restore blast sheet readiness");
      cc_mw3_re::testing::free_unused_textures(*r, 0);
      require(!r->blast_sheets_ready() && !r->wants_modern_blasts(),
              "Lost GPU texture receipts did not invalidate blast sheet readiness");
    }
  }
