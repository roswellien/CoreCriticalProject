// adapter_checks.cpp includes this file inside its private namespace.
}  // namespace
// The Windows RPC headers define small, also an SDL input counter.
#pragma push_macro("small")
#undef small
#include "frontend/sdl/sdl_input.h"
#pragma pop_macro("small")
#include "renderer/mech_headlights.hpp"
namespace {

void check_local_light_core() {
  using namespace mw34::effects;
  using namespace std;

  {
    // #859: a vertex the effect lighting can't place is reported, not thrown, so the
    // callers can skip one draw instead of ending the game.
    const array<float, 6> projection{1, 400, 400, 320, 240, 1000};
    const array<float, 12> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const float nan = numeric_limits<float>::quiet_NaN();
    const float inf = numeric_limits<float>::infinity();
    Point out{9, 9, 9};
    for (float depth : {0.0f, -1.0f, nan, inf})
      require(try_reconstruct(320, 240, depth, projection, identity, out) ==
                  PlaceFailure::projection,
              "A bad depth was not reported as an invalid projection");
    for (float bad : {nan, inf}) {
      require(try_reconstruct(bad, 240, 0.5f, projection, identity, out) ==
                  PlaceFailure::projection,
              "A bad screen x was not reported as an invalid projection");
      require(try_reconstruct(320, bad, 0.5f, projection, identity, out) ==
                  PlaceFailure::projection,
              "A bad screen y was not reported as an invalid projection");
    }
    require(try_reconstruct(320, 240, 1e-9f, projection, identity, out) ==
                PlaceFailure::outside_world,
            "A point past the supported world was not reported");
    require(out == Point{9, 9, 9}, "A failed placement wrote its output point");
    require(try_reconstruct(320, 240, 0.5f, projection, identity, out) == PlaceFailure::none &&
                out == Point{0, 0, 2} && out == reconstruct(320, 240, 0.5f, projection, identity),
            "A good vertex was not placed where reconstruct places it");

    auto throws = [&](float depth, const string &expected) {
      try {
        (void)reconstruct(320, 240, depth, projection, identity);
      } catch (const runtime_error &error) {
        return expected == error.what();
      }
      return false;
    };
    require(throws(0, "Invalid effect source projection"),
            "reconstruct lost its invalid projection message");
    require(throws(1e-9f, "Effect source position outside supported world"),
            "reconstruct lost its outside world message");

    SkipReport report;
    const bool a1 = report.first("a"), a2 = report.first("a"), a3 = report.first("a");
    const bool b1 = report.first("b");
    require(a1 && !a2 && !a3 && b1 && report.count() == 4,
            "SkipReport did not log once per texture while counting every skip");

    const string message =
        skip_message("weapon-glow", "laser", 2, 4, 1.5f, 2.5f, -1.0f, PlaceFailure::projection);
    require(message.find("site weapon-glow") != string::npos &&
                message.find("texture laser") != string::npos &&
                message.find("vertex 2 of 4") != string::npos &&
                message.find("sz -1") != string::npos &&
                message.find("invalid projection") != string::npos &&
                message.ends_with("); it is left out of the effect lighting "
                                  "(logged once per texture)\n"),
            "The skip warning lost the site, texture, vertex values, failure kind or ending");
  }

  {
    auto parse = [](const char *text) {
      std::istringstream stream(text);
      return platform::HeadlightBinding::read(stream, zin::kKeys);
    };
    const auto v1 = parse("CC_MW3_HEADLIGHTS_V1 286 25");
    require(v1.key == 286 && v1.button == 25 && v1.mouse == 0,
            "V1 headlights lost keyboard or controller metadata");
    const auto v2 = parse("CC_MW3_HEADLIGHTS_V2 0 -1 6\n");
    require(v2.key == 0 && v2.button == -1 && v2.mouse == 6,
            "V2 headlights refused a mouse-only binding");
    require(platform::HeadlightBinding::wheel_mask(6) == 1 &&
                platform::HeadlightBinding::wheel_mask(7) == 2 &&
                platform::HeadlightBinding::wheel_mask(5) == 0 &&
                platform::HeadlightBinding::wheel_mask(v1.mouse) == 0,
            "Headlight wheel mask did not isolate its bound direction");
    for (const char *bad : {"CC_MW3_HEADLIGHTS_V3 0 -1 6",
                           "CC_MW3_HEADLIGHTS_V2 0 -1 6 extra",
                           "CC_MW3_HEADLIGHTS_V2 0 -1 8",
                           "CC_MW3_HEADLIGHTS_V2 0 -1 -1",
                           "CC_MW3_HEADLIGHTS_V1 0 -1 6",
                           "CC_MW3_HEADLIGHTS_V2 0 -1",
                           "CC_MW3_HEADLIGHTS_V1 67 -1",
                           "CC_MW3_HEADLIGHTS_V1 68 -1",
                           "CC_MW3_HEADLIGHTS_V2 343 -1 6",
                           "CC_MW3_HEADLIGHTS_V2 256 -1 6",
                           "CC_MW3_HEADLIGHTS_V1 2014 -1",
                           "CC_MW3_HEADLIGHTS_V2 0 26 6",
                           "CC_MW3_HEADLIGHTS_V1 0-1"}) {
      bool rejected = false;
      try {
        parse(bad);
      } catch (const std::runtime_error &) {
        rejected = true;
      }
      require(rejected, bad);
    }

    sdlfe::SdlInput mouse;
    mouse.set_headlight_wheel(platform::HeadlightBinding::wheel_mask(v2.mouse));
    require(mouse.open(platform::Input::kMouse) && mouse.acquire(platform::Input::kMouse) == 0,
            "Could not acquire the headlight mouse fixture");
    mw34::headlights::PlayerState player;
    bool mouse_latch = false, key_latch = false;
    auto sample = [&](uint64_t tick, bool key_down = false, bool key_suppressed = false) {
      mouse.begin_poll(false, true);
      platform::MouseState raw{};
      const bool mouse_ready = mouse.mouse_state(&raw) == 0;
      require(raw.z == 0, "Headlight wheel leaked to the legacy mouse axis");
      const bool mouse_down = platform::headlight_input_down(
          mouse.mouse_input_down(v2.mouse), mouse.mouse_suppressed(v2.mouse), mouse_latch);
      const bool keyboard_down = platform::headlight_input_down(key_down, key_suppressed, key_latch);
      player.update(1, 1, tick, 0.016, false, mouse_down || keyboard_down, mouse_ready);
      return player.owner.envelope.desired;
    };
    require(!sample(1), "Mouse-only headlights did not start released");
    SDL_Event scroll{};
    scroll.type = SDL_EVENT_MOUSE_WHEEL;
    scroll.wheel.y = 2;
    mouse.on_event(scroll);
    require(sample(2) && sample(3) && !sample(4) && !sample(5),
            "Two wheel detents did not toggle once each on successive player edges");
    require(!sample(6, true, true) && !sample(7, true) && !sample(8, false) && sample(9, true),
            "A chord release toggled headlights before the suppressed key was repressed");
    require(!platform::headlight_input_down(true, true, mouse_latch) &&
                !platform::headlight_input_down(true, false, mouse_latch) &&
                !platform::headlight_input_down(false, false, mouse_latch) &&
                platform::headlight_input_down(true, false, mouse_latch),
            "A suppressed mouse button rearmed before release");

    // Exercise the virtual mask through the same renderer factory as startup.
    int window_count = 0;
    auto **windows = SDL_GetWindows(&window_count);
    auto *window = window_count ? windows[0] : nullptr;
    SDL_free(windows);
    require(window != nullptr, "Headlight adapter check needs the test window");
    const auto backend = SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN
        ? sdlfe::RendererBackend::core_critical_wsi
        : sdlfe::RendererBackend::core_critical_dxgi;
    const auto directory = std::filesystem::u8path(SDL_GetBasePath()) /
        ("headlight-bindings-" + std::to_string(SDL_GetTicksNS()));
    std::filesystem::create_directory(directory);
    struct Cleanup {
      std::filesystem::path path;
      ~Cleanup() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
      }
    } cleanup{directory};
    auto write = [&](const char *name, std::string_view bytes) {
      auto path = directory / name;
      std::ofstream file(path, std::ios::binary);
      file.write(bytes.data(), bytes.size());
      require(bool(file), "Could not write headlight adapter fixture");
      return path.string();
    };
    sdlfe::CoreCriticalAssets assets;
    assets.lighting = "flat";
    assets.effect_lights = assets.mech_headlights = true;
    // One effect light with unit radius, intensity, lifetime and color.
    assets.effect_light_catalog = write("effect.bin",
        {"MWFX1\0\0\0\1\0\0\0\1\0\0\0\1\0\0\0\1\0\0\0\1\0\0\0"
         "\1\0\0\0\0\0\0\0\0\0\x80\x3f\0\0\x80\x3f\0\0\x80\x3f"
         "\0\0\x80\x3f\0\0\x80\x3f\0\0\x80\x3f", 60});
    assets.stock_headlights = write("stock.bin", {"MWHDLT1\0\0\0\0\0", 12});
    assets.headlight_bindings = write("input.txt", "CC_MW3_HEADLIGHTS_V2 0 -1 7");
    const auto renderer = make_check_renderer(window, backend, {}, assets);
    const platform::Render3D &render = *renderer;
    require(render.headlight_wheel_mask() == 2, "Renderer did not expose the V2 wheel direction");
  }

  // Stock and selected-pack catalogs share exact material keys. Composition
  // retains every definition or rejects the whole result on disagreement.
  {
    const Emitter emitter{2, 10.f, 1.f, .25f, {1.f, .5f, .25f}};
    const mw34::materials::SurfaceKey base_key{1, 1, 1, 100};
    const mw34::materials::SurfaceKey pack_key{1, 1, 1, 200};
    const Catalog base{{base_key, emitter}}, pack{{pack_key, emitter}};
    auto same_catalog = [](const Catalog &a, const Catalog &b) {
      if (a.size() != b.size())
        return false;
      return std::equal(a.begin(), a.end(), b.begin(), [](const auto &left,
                                                        const auto &right) {
        const auto &x = left.second;
        const auto &y = right.second;
        return left.first == right.first && x.kind == y.kind &&
               x.radius == y.radius && x.intensity == y.intensity &&
               x.lifetime == y.lifetime && x.color == y.color;
      });
    };
    unsigned passed = 0;
    auto check_case = [&](bool condition, const char *message) {
      require(condition, message);
      ++passed;
    };
    auto rejects = [&](auto operation, const char *message) {
      bool rejected = false;
      try {
        operation();
      } catch (const std::runtime_error &) {
        rejected = true;
      }
      check_case(rejected, message);
    };
    const auto merged = merge_catalogs(base, pack);
    check_case(merged.size() == 2 && merged.count(base_key) == 1 &&
                   merged.count(pack_key) == 1,
               "Catalog composition lost a base or pack material");
    check_case(same_catalog(merge_catalogs(merged, base), merged),
               "Equal emitter definitions were not deduplicated");
    check_case(same_catalog(merge_catalogs(pack, base), merged) &&
                   same_catalog(merge_catalogs({}, merged), merged),
               "Catalog composition depends on source ordering");
    check_case(same_catalog(base, Catalog{{base_key, emitter}}) &&
                   same_catalog(pack, Catalog{{pack_key, emitter}}) &&
                   same_catalog(merge_catalogs(base, {}), base),
               "Catalog composition mutated a source definition");
    for (unsigned field = 0; field < 7; ++field) {
      auto changed = emitter;
      if (field == 0)
        changed.kind = 3;
      else if (field == 1)
        changed.radius = std::nextafter(changed.radius, 11.f);
      else if (field == 2)
        changed.intensity = 2.f;
      else if (field == 3)
        changed.lifetime = .5f;
      else
        changed.color[field - 4] += .125f;
      // The new key sorts before the conflict: failure must not leave that
      // partial insertion in either caller-owned input.
      const Catalog conflicting{{{1, 1, 1, 50}, emitter}, {base_key, changed}};
      rejects([&] { merge_catalogs(base, conflicting); },
              "Conflicting emitter field was accepted");
      check_case(same_catalog(base, Catalog{{base_key, emitter}}) &&
                     conflicting.size() == 2 &&
                     conflicting.at(base_key).kind == changed.kind &&
                     conflicting.at(base_key).radius == changed.radius &&
                     conflicting.at(base_key).intensity == changed.intensity &&
                     conflicting.at(base_key).lifetime == changed.lifetime &&
                     conflicting.at(base_key).color == changed.color,
                 "Rejected catalog composition mutated an input");
    }
    Catalog lower, upper;
    for (std::uint64_t hash = 1; hash <= 8192; ++hash)
      (hash <= 4096 ? lower : upper).emplace(
          mw34::materials::SurfaceKey{1, 1, 1, hash}, emitter);
    const auto full = merge_catalogs(lower, upper);
    check_case(full.size() == 8192 && lower.size() == 4096 && upper.size() == 4096,
               "Catalog composition rejected the exact combined limit");
    check_case(same_catalog(merge_catalogs(full, lower), full),
               "Equal definitions at the combined limit were rejected");
    const Catalog overflow{{{1, 1, 1, 9000}, emitter}};
    rejects([&] { merge_catalogs(full, overflow); },
            "Catalog composition exceeded the combined limit");
    auto oversized = full;
    oversized.insert(*overflow.begin());
    rejects([&] { merge_catalogs(oversized, {}); },
            "Oversized base catalog was accepted");
    check_case(full.size() == 8192 && overflow.size() == 1,
               "Overflow rejection changed a source catalog");
    std::fprintf(stderr, "[EFFECT_CATALOG_CHECKS] passed_cases=%u conflict_fields=7\n",
                 passed);
  }

  // --- Part 1: rank_frame_lights ---
  {
    vector<Candidate> cands;
    cands.reserve(128);
    for (int i = 0; i < 128; ++i) {
      Candidate c{};
      c.light = Light{};
      c.cone = {1.0f, 1.0f, 1.0f, 1.0f};
      c.source = static_cast<uint64_t>(i + 1);
      c.weapon = (i < 32);
      c.light.start = {static_cast<float>(i), 0.0f, 0.0f, 10.0f};
      c.light.end = {static_cast<float>(i), 0.0f, 0.0f, 0.0f};
      c.light.color = {1.0f, 1.0f, 1.0f, 1.0f};
      cands.push_back(c);
    }

    Point eye{0.0f, 0.0f, 0.0f};
    Uniform u1 = rank_frame_lights(cands, eye, 64, 16);
    require(u1.params[0] == 64, "rank total 64");
    require(u1.params[1] == 32, "rank weapons 32");
    require(u1.params[2] == 32, "rank fixtures 32");

    vector<Candidate> rev = cands;
    reverse(rev.begin(), rev.end());
    Uniform u2 = rank_frame_lights(rev, eye, 64, 16);
    require(memcmp(&u1, &u2, sizeof u1) == 0,
            "rank byte-identical after reverse");

    // Reserve sixteen slots for weapons even when all sources are fixtures.
    for (auto &c : cands)
      c.weapon = false;
    Uniform u3 = rank_frame_lights(cands, eye, 64, 16);
    require(u3.params[0] == 48, "rank total 48 all fixture");
    require(u3.params[1] == 0, "rank weapons 0 all fixture");
    require(u3.params[2] == 48, "rank fixtures 48 all fixture");
  }

  // --- Part 1b: headlights are admitted first (#913) ---
  {
    auto light = [](uint64_t source, float x, bool weapon, bool headlight) {
      Candidate c{};
      c.cone = {1.0f, 1.0f, 1.0f, 1.0f};
      c.source = source;
      c.weapon = weapon;
      c.headlight = headlight;
      c.light.start = {x, 0.0f, 0.0f, 10.0f};
      c.light.end = {x, 0.0f, 0.0f, 0.0f};
      c.light.color = {1.0f, 1.0f, 1.0f, 1.0f};
      return c;
    };
    vector<Candidate> cands;
    // 80 weapon lights near the eye, 3 headlights far away (lowest scores).
    for (int i = 0; i < 80; ++i)
      cands.push_back(light(uint64_t(i + 1), float(i) * 0.1f, true, false));
    for (int i = 0; i < 3; ++i)
      cands.push_back(light((1ULL << 63) + uint64_t(i), 500.0f + float(i), false, true));
    const Point eye{0.0f, 0.0f, 0.0f};
    const Uniform u = rank_frame_lights(cands, eye, 64, 16);
    require(u.params[0] == 64 && u.params[1] == 61 && u.params[2] == 3,
            "Headlights were not admitted ahead of weapon lights");
    for (int i = 0; i < 3; ++i)
      require(u.lights[61 + i].start[0] == 500.0f + float(i),
              "Headlights do not follow the weapon prefix in order");
    // Headlights and lamps share the non-weapon slots: 3 headlights leave 45 lamps.
    vector<Candidate> lamps;
    for (int i = 0; i < 100; ++i)
      lamps.push_back(light(uint64_t(i + 1), float(i), false, false));
    for (int i = 0; i < 3; ++i)
      lamps.push_back(light((1ULL << 63) + uint64_t(i), 900.0f, false, true));
    lamps.back().light.start[0] = lamps.back().light.end[0] = 901.0f;
    const Uniform v = rank_frame_lights(lamps, eye, 64, 16);
    require(v.params[0] == 48 && v.params[1] == 0 && v.params[2] == 48,
            "Headlights and lamps took more than the non-weapon slots");
    require(v.params[3] == 3, "Fixture prefix is excluded from haze check");

    for (auto &lamp : lamps) {
        if (lamp.headlight) {
            lamp.cone[3] = 0.f;
        }
    }

    const Uniform v2 = rank_frame_lights(lamps, eye, 64, 16);
    require(v2.params[0] == 48 && v2.params[1] == 0 && v2.params[2] == 48,
            "Headlights and lamps took more than the non-weapon slots");
    require(v2.params[3] == 0, "Haze check should exclude headlights even if fixtures are tagged");
    // A headlight cannot also be a weapon light.
    bool refused = false;
    try {
      (void)rank_frame_lights({light(1, 0.0f, true, true)}, eye, 64, 16);
    } catch (const std::runtime_error &) {
      refused = true;
    }
    require(refused, "A headlight weapon light was accepted");
  }

  // --- Part 1d: the 192-light budget with its defaults (#913) ---
  {
    auto light = [](uint64_t source, float x, bool weapon, bool headlight) {
      Candidate c{};
      c.cone = {1.0f, 1.0f, 1.0f, 1.0f};
      c.source = source;
      c.weapon = weapon;
      c.headlight = headlight;
      c.light.start = {x, 0.0f, 0.0f, 10.0f};
      c.light.end = {x, 0.0f, 0.0f, 0.0f};
      c.light.color = {1.0f, 1.0f, 1.0f, 1.0f};
      return c;
    };
    auto set = [&](unsigned headlights, unsigned weapons, unsigned lamps) {
      vector<Candidate> out;
      uint64_t id = 1;
      for (unsigned i = 0; i < weapons; ++i)
        out.push_back(light(id++, float(i) * 0.1f, true, false));
      for (unsigned i = 0; i < lamps; ++i)
        out.push_back(light(id++, float(i) * 0.1f, false, false));
      for (unsigned i = 0; i < headlights; ++i)
        out.push_back(light((1ULL << 63) + i, 800.0f + float(i), false, true));
      return out;
    };
    const Point eye{0.0f, 0.0f, 0.0f};
    require(capacity == 192 && kWeaponReserve == 48 && sizeof(Uniform) == 15376,
            "The effect light budget is not 192 lights in 15,376 bytes");
    // Weapons alone exceed the budget: every headlight still gets in.
    Uniform a = rank_frame_lights(set(5, 230, 140), eye);
    require(a.params[0] == 192 && a.params[1] == 187 && a.params[2] == 5,
            "Headlights lost their slots to weapon lights at 192");
    // Lamps alone stop at 144, leaving 48 for weapon lights.
    Uniform b = rank_frame_lights(set(0, 0, 200), eye);
    require(b.params[0] == 144 && b.params[1] == 0 && b.params[2] == 144,
            "Lamps took more than 144 slots");
    // 48 weapons, 5 headlights and many lamps fill the budget exactly.
    Uniform c = rank_frame_lights(set(5, 48, 200), eye);
    require(c.params[0] == 192 && c.params[1] == 48 && c.params[2] == 144,
            "The 48-weapon, 144-non-weapon split did not fill the budget");
    require(c.lights[48].start[0] == 800.0f, "Headlights do not follow the weapon prefix");
    // Shadow slots stop at the atlas's 64 lights: 10 weapons and 100 lamps.
    Uniform s{};
    s.params = {110, 10, 100, 0};
    for (unsigned i = 0; i < 110; ++i)
      s.lights[i].start = {float(i), 0.0f, 0.0f, 5.0f};
    mw34::fixture_shadow::assign_shadow_slots(s);
    require(s.shadow[73][0] == 64.0f && s.shadow[74][0] == 0.0f && s.shadow[109][0] == 0.0f,
            "Shadow slots ran past the atlas's 64 lights");
  }

  // --- Part 1c: fixture shadow slots (#913) ---
  {
    // Built directly, not through ranking: lights after the weapon prefix get
    // slots 1.. in list order, up to the atlas's kShadowSlots.
    Uniform u{};
    u.params = {64, 10, 54, 0};
    for (unsigned i = 0; i < 64; ++i)
      u.lights[i].start = {float(i), 0.0f, 0.0f, 5.0f + float(i)};
    mw34::fixture_shadow::assign_shadow_slots(u);
    for (unsigned i = 0; i < 10; ++i)
      require(u.shadow[i][0] == 0.0f, "A weapon light got a shadow slot");
    for (unsigned i = 10; i < 64; ++i)
      require(u.shadow[i][0] == float(i - 9) && u.shadow[i][2] == u.lights[i].start[3],
              "A lamp's shadow slot or reach is wrong");
    u.params = {64, 0, 64, 0};
    mw34::fixture_shadow::assign_shadow_slots(u);
    require(u.shadow[0][0] == 1.0f && u.shadow[63][0] == float(mw34::fixture_shadow::kShadowSlots),
            "Shadow slots do not run 1..kShadowSlots");
    require(mw34::fixture_shadow::atlas_tile(u.shadow[63][0], 5) ==
                mw34::fixture_shadow::columns * mw34::fixture_shadow::rows - 1,
            "The last slot's last face is not the atlas's last tile");
  }

  // --- Part 2: ObservedLights ---
  {
    ObservedLights obs;
    Emitter e{};
    e.kind = 2;
    e.radius = 10.0f;
    e.intensity = 2.0f;
    e.lifetime = 1.0f;
    e.color = {1.0f, 0.5f, 0.2f};

    vector<Point> pts = {{1.0f, 2.0f, 3.0f}, {3.0f, 4.0f, 5.0f}};
    obs.observe(e, pts, 0.0);
    require(obs.size() == 1, "obs size 1");
    auto cands = obs.candidates(0.0);
    require(cands.size() == 1, "obs candidates 1");
    // centroid = (2,3,4)
    require(fabs(cands[0].light.start[0] - 2.0f) < 1e-5, "centroid x");
    require(fabs(cands[0].light.start[1] - 3.0f) < 1e-5, "centroid y");
    require(fabs(cands[0].light.start[2] - 4.0f) < 1e-5, "centroid z");

    // Observe same emitter at t=0.1 -> same id, size stays 1
    vector<Point> pts2 = {{2.1f, 3.0f, 4.0f}};
    obs.observe(e, pts2, 0.1);
    require(obs.size() == 1, "obs size still 1");
    auto cands2 = obs.candidates(0.1);
    require(cands2.size() == 1 && cands2[0].source == cands[0].source,
            "obs dedup retains source");

    // candidates at 1.2 -> empty (lifetime 1.0, expired)
    auto cands3 = obs.candidates(1.2);
    require(cands3.empty(), "obs candidates expired");

    // Observe at time 2 then rewind to 1 -> empty
    obs.clear();
    obs.observe(e, pts, 2.0);
    auto cands4 = obs.candidates(1.0);
    require(cands4.empty(), "obs rewind empty");

    obs.clear();
    require(obs.size() == 0, "obs cleared");
  }

  // --- Part 2b: one fire drawn as several sprites is one light (#882) ---
  {
    ObservedLights obs;
    Emitter fire{};
    fire.kind = 6;
    fire.radius = 28.0f;
    fire.intensity = 2.5f;
    fire.lifetime = 1.0f;
    fire.color = {1.0f, 0.42f, 0.08f};
    // Three sprites of one fire, a few units apart, and a second fire far away.
    obs.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0);
    obs.observe(fire, {{4.0f, 0.0f, 0.0f}}, 0.0);
    obs.observe(fire, {{2.0f, 6.0f, 0.0f}}, 0.0);
    obs.observe(fire, {{100.0f, 0.0f, 0.0f}}, 0.0);
    require(obs.size() == 4, "fire sprites observed separately");
    auto fires = obs.candidates(0.0);
    require(fires.size() == 2, "nearby fire sprites share one light");
    // A burning fire (reach 28): 2.5 catalog strength * 0.45 = 1.125, about sunlight
    // (0.85..1.35; raised by the owner on 2026-12-13, #939).
    require(fabs(fires[0].light.color[3] - 1.125f) < 1e-5,
            "merged fire strength is one sprite's, not the sum");
    require(fabs(fires[1].light.color[3] - 1.125f) < 1e-5, "far fire strength");
    // Its light reaches 1.4 times the catalog's reach.
    require(fabs(fires[0].light.start[3] - 28.0f * 1.4f) < 1e-4,
            "fire light reach is scaled");
    // An explosion flash (reach 45, strength 4) stays at the 0.07 gain: 0.28.
    {
      ObservedLights blast;
      Emitter nuke = fire;
      nuke.radius = 45.0f;
      nuke.intensity = 4.0f;
      blast.observe(nuke, {{0.0f, 0.0f, 0.0f}}, 0.0);
      const auto flash = blast.candidates(0.0);
      require(flash.size() == 1 && fabs(flash[0].light.color[3] - 0.28f) < 1e-5,
              "an explosion flash is dimmed more than a burning fire");
    }
    require(fabs(fires[0].light.start[0] - 2.0f) < 1e-5 &&
                fabs(fires[0].light.start[1] - 2.0f) < 1e-5,
            "merged fire sits in the middle of its sprites");
    require(fires[0].light.end[0] == fires[0].light.start[0] &&
                fires[0].light.end[1] == fires[0].light.start[1] &&
                fires[0].light.end[2] == fires[0].light.start[2] &&
                fires[0].light.end[3] == 0,
            "merged fire stays a point light");
    require(fabs(fires[1].light.start[0] - 100.0f) < 1e-5, "far fire keeps its place");
    // A fire spread out in a chain, each sprite within the merge distance (14)
    // of the next but the ends 40 apart, is still one fire, seen in any order.
    for (const vector<Point> &order :
         {vector<Point>{{0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f},
                        {30.0f, 0.0f, 0.0f}, {40.0f, 0.0f, 0.0f}},
          vector<Point>{{40.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {30.0f, 0.0f, 0.0f},
                        {20.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f}}}) {
      ObservedLights chain;
      for (const Point &sprite : order)
        chain.observe(fire, {sprite}, 0.0);
      const auto chained = chain.candidates(0.0);
      require(chained.size() == 1 && fabs(chained[0].light.start[0] - 20.0f) < 1e-4 &&
                  fabs(chained[0].light.color[3] - 1.125f) < 1e-5,
              "a chain of fire sprites is one fire whatever the order");
    }
    // The ranker rejects malformed lights, so this also proves the merged light is valid.
    Uniform ranked = rank_frame_lights(fires, Point{0.0f, 0.0f, 0.0f}, 64, 16);
    require(ranked.params[0] == 2, "merged fire lights rank");

    // A weapon flash of the same strength keeps its full catalog strength.
    Emitter flash = fire;
    flash.kind = 2;
    ObservedLights weapon;
    weapon.observe(flash, {{0.0f, 0.0f, 0.0f}}, 0.0);
    weapon.observe(flash, {{4.0f, 0.0f, 0.0f}}, 0.0);
    auto flashes = weapon.candidates(0.0);
    require(flashes.size() == 2 && fabs(flashes[0].light.color[3] - 2.5f) < 1e-5,
            "weapon lights are not merged or dimmed");

    // A weapon impact flash is dimmed to 0.3 of its catalog strength, not merged.
    Emitter impact = fire;
    impact.kind = 5;
    ObservedLights impacts;
    impacts.observe(impact, {{0.0f, 0.0f, 0.0f}}, 0.0);
    impacts.observe(impact, {{4.0f, 0.0f, 0.0f}}, 0.0);
    auto impact_lights = impacts.candidates(0.0);
    require(impact_lights.size() == 2 && fabs(impact_lights[0].light.color[3] - 1.125f) < 1e-5,
            "impact flashes are dimmed but not merged");
  }

  // --- Part 2c: a fire keeps one id while its sprites come and go (#885) ---
  {
    ObservedLights obs;
    Emitter fire{};
    fire.kind = 6;
    fire.radius = 28.0f;
    fire.intensity = 2.5f;
    fire.lifetime = 0.18f;
    fire.color = {1.0f, 0.42f, 0.08f};
    obs.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0);
    obs.observe(fire, {{4.0f, 0.0f, 0.0f}}, 0.0);
    const auto first = obs.fire_glows(0.0);
    require(first.size() == 1, "one glow per fire");
    // A burning fire's ground light is 1.125, but its glow keeps the 0.07 gain:
    // 2.5 x 0.07 = 0.175. The glow follows the light's scaled reach.
    require(fabs(first[0].power - 0.175f) < 1e-5 &&
                fabs(first[0].light_radius - 28.0f * 1.4f) < 1e-4,
            "glow carries the fire's glow strength and reach");
    // The first sprite expires; a new one appears a little to the side.
    obs.observe(fire, {{4.0f, 0.0f, 0.0f}}, 0.15);
    obs.observe(fire, {{6.0f, 1.0f, 0.0f}}, 0.15);
    const auto later = obs.fire_glows(0.2);
    require(later.size() == 1 && later[0].source == first[0].source,
            "a burning fire keeps its id when its sprites change");
    // A fire elsewhere is a different fire.
    obs.observe(fire, {{200.0f, 0.0f, 0.0f}}, 0.2);
    const auto two = obs.fire_glows(0.2);
    require(two.size() == 2 && two[0].source != two[1].source, "separate fires, separate ids");
    // Lights and glows agree on the id, so the ranker still sees unique sources.
    const auto lights = obs.candidates(0.2);
    require(lights.size() == 2 && (lights[0].source == two[0].source ||
                                   lights[0].source == two[1].source),
            "fire light and glow share an id");
    rank_frame_lights(lights, Point{0.0f, 0.0f, 0.0f}, 64, 16);
    // An explosion flash glows at its light strength: 4 x 0.07 = 0.28, brighter
    // than a burning fire's glow.
    ObservedLights blast_lights;
    Emitter blast = fire;
    blast.radius = 45.0f;
    blast.intensity = 4.0f;
    blast_lights.observe(blast, {{0.0f, 0.0f, 0.0f}}, 0.0);
    const auto blast_glows = blast_lights.fire_glows(0.0);
    require(blast_glows.size() == 1 && fabs(blast_glows[0].power - 0.28f) < 1e-5,
            "an explosion flash glows at its light strength");
    // A wide fire chained from five sprites keeps its id while one end keeps
    // burning and the rest fade, although its middle moves further (from 20
    // towards 40) than the 14-unit merge distance.
    ObservedLights chain;
    for (float x : {0.0f, 10.0f, 20.0f, 30.0f, 40.0f})
      chain.observe(fire, {{x, 0.0f, 0.0f}}, 0.0);
    const auto wide = chain.fire_glows(0.0);
    require(wide.size() == 1 && fabs(wide[0].position[0] - 20.0f) < 1e-3,
            "a chained fire has one glow at its middle");
    chain.observe(fire, {{40.0f, 0.0f, 0.0f}}, 0.15);
    const auto turned = chain.fire_glows(0.15);
    require(turned.size() == 1 && turned[0].position[0] - 20.0f > 14.0f,
            "the chained fire's middle moved past the merge distance");
    require(turned[0].source == wide[0].source,
            "a chained fire keeps its id while one of its sprites still burns");
    // When a fire splits, the part that keeps most of its sprites keeps the id,
    // whichever part is listed first (#885 review). The bridge sprite at 10
    // fades out, leaving a faint piece at 0 and a strong part at 20 to 40.
    for (const bool reversed : {false, true}) {
      ObservedLights split;
      std::vector<float> places{0.0f, 10.0f, 20.0f, 30.0f, 40.0f};
      if (reversed)
        std::reverse(places.begin(), places.end());
      for (float x : places)
        split.observe(fire, {{x, 0.0f, 0.0f}}, 0.0);
      split.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.03);
      for (float x : {20.0f, 30.0f, 40.0f})
        split.observe(fire, {{x, 0.0f, 0.0f}}, 0.15);
      const auto whole = split.fire_glows(0.15);
      require(whole.size() == 1, "the fire is still one piece before it splits");
      const auto parts = split.fire_glows(0.19);
      require(parts.size() == 2, "the fire split in two");
      const auto &strong = parts[0].position[0] > 10.0f ? parts[0] : parts[1];
      const auto &faint = parts[0].position[0] > 10.0f ? parts[1] : parts[0];
      require(strong.source == whole[0].source && faint.source != whole[0].source,
              "the larger part of a split fire keeps its id");
    }
    // Weapon flashes never become glows.
    ObservedLights weapon;
    Emitter flash = fire;
    flash.kind = 5;
    weapon.observe(flash, {{0.0f, 0.0f, 0.0f}}, 0.0);
    require(weapon.fire_glows(0.0).empty(), "impact flashes do not glow");
  }

  // --- Part 2d: a fire's light follows its animation frame (#921) ---
  {
    // Brightness: luminance weighted by alpha, 0 to 1.
    const vector<uint32_t> white(16, 0xFFFFFFFFu);
    const vector<uint32_t> clear(16, 0x00FFFFFFu);  // white colour, no alpha
    const vector<uint32_t> half_alpha_white(16, 0x80FFFFFFu);
    require(fabs(frame_brightness(white) - 1.0) < 1e-9, "opaque white frame is full brightness");
    require(frame_brightness(clear) == 0.0, "clear pixels count as dark");
    require(fabs(frame_brightness(half_alpha_white) - 128.0 / 255.0) < 1e-9,
            "brightness is weighted by alpha");
    require(frame_brightness({}) == 0.0, "an empty frame is dark");

    Emitter fire{};
    fire.kind = kFlameCatalogKind;
    fire.radius = 28.0f;
    fire.intensity = 2.5f;
    fire.lifetime = 1.0f;
    fire.color = {1.0f, 0.42f, 0.08f};
    Emitter nuke = fire;
    nuke.radius = 45.0f;
    nuke.intensity = 4.0f;
    const mw34::materials::SurfaceKey opening{32, 32, 1, 501};
    const mw34::materials::SurfaceKey fading{32, 32, 1, 502};
    const mw34::materials::SurfaceKey blast{32, 32, 1, 503};
    const mw34::materials::SurfaceKey empty_frame{32, 32, 1, 504};

    FlameBrightness flames;
    require(flames.needs_pixels(opening), "an unseen fire frame did not ask for its pixels");
    require(fabs(flames.share(opening, fire, white) - 1.0) < 1e-9,
            "the brightest frame lights at full strength");
    require(!flames.needs_pixels(opening) && flames.needs_pixels(fading),
            "a fire frame's pixels were not read exactly once");
    require(fabs(flames.share(fading, fire, half_alpha_white) - 128.0 / 255.0) < 1e-9,
            "a fading frame lights by its share of the brightest");
    // A frame is measured once: its key, not the pixels passed later, decides.
    require(fabs(flames.share(fading, fire, white) - 128.0 / 255.0) < 1e-9,
            "a frame's brightness is remembered by its key");
    // An explosion compares with its own frames, not the fire's.
    require(fabs(flames.share(blast, nuke, half_alpha_white) - 1.0) < 1e-9,
            "each fire look has its own brightest frame");
    require(flames.share(empty_frame, Emitter{7, 1.0f, 1.0f, 1.0f, {}}, clear) == 1.0,
            "a look with no bright frame keeps the catalog strength");
    // The installed radius-14 frames vary in intensity within one animation.
    FlameBrightness installed;
    Emitter fire14 = fire;
    fire14.radius = 14.0f;
    fire14.intensity = 2.0f;
    fire14.lifetime = 0.14f;
    require(fabs(installed.share(opening, fire14, white) - 1.0) < 1e-9, "the brightest frame lights at full strength");
    fire14.intensity = 0.44f;
    require(fabs(installed.share(fading, fire14, half_alpha_white) - 128.0 / 255.0) < 1e-9, "a fading frame lights by its share of the brightest");

    // A dim first frame lights fully until a brighter one is seen.
    FlameBrightness late;
    require(fabs(late.share(fading, fire, half_alpha_white) - 1.0) < 1e-9 &&
                fabs(late.share(opening, fire, white) - 1.0) < 1e-9 &&
                fabs(late.share(fading, fire, half_alpha_white) - 128.0 / 255.0) < 1e-9,
            "the brightest frame seen so far is the reference");
    flames.clear();
    require(fabs(flames.share(fading, fire, half_alpha_white) - 1.0) < 1e-9,
            "clear forgets measured frames");

    // The share scales the sprite's light: a burning fire at 1.125 becomes 0.5625.
    ObservedLights obs;
    obs.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0, 0.5);
    auto lights = obs.candidates(0.0);
    require(lights.size() == 1 && fabs(lights[0].light.color[3] - 0.5625f) < 1e-5,
            "a fire sprite's light follows its frame's share");
    // A sprite seen again takes its new frame's share.
    obs.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0, 1.0);
    lights = obs.candidates(0.0);
    require(lights.size() == 1 && fabs(lights[0].light.color[3] - 1.125f) < 1e-5,
            "a sprite's light brightens with its next frame");

    // A fresh puff beside a fading one: the light takes the fresh puff's
    // strength and its middle leans towards it, (0 * 1 + 4 * 0.25) / 1.25.
    ObservedLights puffs;
    puffs.observe(fire, {{4.0f, 0.0f, 0.0f}}, 0.0, 0.25);
    puffs.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0, 1.0);
    lights = puffs.candidates(0.0);
    require(lights.size() == 1 && fabs(lights[0].light.color[3] - 1.125f) < 1e-5 &&
                fabs(lights[0].light.start[0] - 0.8f) < 1e-5,
            "a fire's light leans towards its brightest puff");
    // The glow follows the same light.
    const auto glows = puffs.fire_glows(0.0);
    require(glows.size() == 1 && fabs(glows[0].position[0] - 0.8f) < 1e-5,
            "the fire glow follows the brightest puff");

    for (const double bad : {-0.1, 1.1, numeric_limits<double>::quiet_NaN()}) {
      bool threw = false;
      try {
        ObservedLights rejected;
        rejected.observe(fire, {{0.0f, 0.0f, 0.0f}}, 0.0, bad);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      require(threw, "a flame share outside 0..1 is refused");
    }
  }

  // --- Part 2e: big blasts are found from their sprites (#939) ---
  {
    using namespace mw34::blasts;
    Emitter nuke{};
    nuke.kind = 6;
    nuke.radius = 45.0f;
    Emitter burning = nuke;
    burning.radius = 28.0f;
    Emitter impact = nuke;
    impact.kind = 5;
    Emitter puff = nuke;  // the packs' short-reach explosion frames
    puff.radius = 14.0f;
    require(is_blast(nuke) && is_blast(puff) && !is_blast(burning) && !is_blast(impact),
            "explosion frames are big blasts; burning fire and impacts are not");

    // A square sprite 6 wide, centred at (10, 2, 0).
    const vector<Point> corners = {
        {7.0f, -1.0f, 0.0f}, {13.0f, -1.0f, 0.0f}, {13.0f, 5.0f, 0.0f}, {7.0f, 5.0f, 0.0f}};
    const SpriteSize size = sprite_size(corners);
    require(fabs(size.centre[0] - 10.0f) < 1e-5f && fabs(size.centre[1] - 2.0f) < 1e-5f &&
                fabs(size.radius - 3.0f) < 1e-4f,
            "a sprite's middle and half width");

    BlastTracker tracker;
    tracker.observe(size, 1.0);
    // The next frames of the same blast are not new blasts.
    tracker.observe(size, 1.05);
    SpriteSize nearby = size;
    nearby.centre[0] += 4.0f;  // within 1.5 radii and the 6-unit minimum
    tracker.observe(nearby, 1.1);
    require(tracker.pending() == 1, "one blast for its frames and nearby sprites");
    platform::Blast taken[4];
    require(tracker.take(taken, 4) == 1 && taken[0].id == 1 && taken[0].radius == size.radius &&
                taken[0].position[0] == size.centre[0],
            "a new blast is handed over with its place and size");
    require(tracker.take(taken, 4) == 0, "a blast is handed over once");
    // Another blast far away is new.
    SpriteSize far = size;
    far.centre[0] += 100.0f;
    tracker.observe(far, 1.2);
    // The first place again after the blast was forgotten: new.
    tracker.observe(size, 1.1 + kForgetSeconds + 0.5);
    require(tracker.pending() == 2, "a far blast and a later blast in the same place are new");
    require(tracker.take(taken, 1) == 1 && taken[0].id == 2 && tracker.pending() == 1,
            "take hands over at most the capacity, oldest first");
    // The clock running backwards (a new mission) forgets everything.
    tracker.observe(far, 0.5);
    require(tracker.pending() == 1 && tracker.take(taken, 4) == 1 && taken[0].id == 4,
            "a restarted clock starts tracking afresh");
    // A degenerate sprite is ignored.
    tracker.observe(SpriteSize{}, 0.6);
    require(tracker.pending() == 0, "a sprite with no size is not a blast");

    // The flipbook sheets: 8 square frames across, the table's rows down.
    require(blast_sheet_frame_size(2048, 2048, 8) == 256 && blast_sheet_frame_size(2048, 1024, 4) == 256 &&
                blast_sheet_frame_size(2048, 2000, 8) == 0 && blast_sheet_frame_size(2047, 2047, 8) == 0 &&
                blast_sheet_frame_size(0, 0, 8) == 0,
            "a blast sheet's frame size, or 0 when it is the wrong shape");
    // A folder without the sheets is refused, naming the first one missing.
    bool refused = false;
    try {
      load_blast_sheet_images(std::filesystem::temp_directory_path() / "mw34-no-blast-sheets-here");
    } catch (const std::runtime_error &error) {
      refused = std::string(error.what()).find("fireball_radial.mw3h") != std::string::npos;
    }
    require(refused, "a missing blast sheet is reported by name");
  }

  // --- Part 3: Beam kind 1 ---
  {
    ObservedLights obs;
    Emitter e{};
    e.kind = 1;
    e.radius = 10.0f;
    e.intensity = 1.0f;
    e.lifetime = 1.0f;
    e.color = {1.0f, 1.0f, 1.0f};
    vector<Point> pts = {{0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f}};
    obs.observe(e, pts, 0.0);
    auto cands = obs.candidates(0.0);
    require(cands.size() == 1, "beam candidates 1");
    require(fabs(cands[0].light.end[0] - 10.0f) < 1e-5 &&
                cands[0].light.end[3] == 1,
            "beam endpoint/capsule kind");
  }

  // --- Part 4: Invalid NaN time throws ---
  {
    bool threw = false;
    try {
      ObservedLights obs;
      Emitter e{};
      e.kind = 2;
      e.radius = 1.0f;
      e.intensity = 1.0f;
      e.lifetime = 1.0f;
      e.color = {1.0f, 1.0f, 1.0f};
      vector<Point> pts = {{0.0f, 0.0f, 0.0f}};
      obs.observe(e, pts, numeric_limits<double>::quiet_NaN());
    } catch (...) {
      threw = true;
    }
    require(threw, "NaN time throws");
  }

  // Native creation permits diffuse=0, ambient=1. Both contribute to
  // projected-light intensity; validate them before combining in double.
  {
    zcls::Node node{};
    zcls::Light data{};
    node.put<int32_t>(0x34, 9);
    node.data = &data;
    data.put<uint32_t>(0xb0, 0x202);
    data.put<float>(0xb8, 10);
    data.put<float>(0xa0, 1);
    data.put<float>(0xa4, 1);
    zmod::LightList list{};
    list.count = 1;
    list.list[0].node = &node;
    list.list[0].data = &data;
    const auto before = data;
    const auto lights = collect_native_lights(list);
    // Ambient 1 counts, at the game-light gain of 0.3 (#882, raised 2026-12-09).
    require(lights.size() == 1 && std::fabs(lights[0].light.color[3] - 0.3f) < 1e-6f,
            "Ambient-only native light discarded or not dimmed");
    require(!std::memcmp(before.raw, data.raw, sizeof data.raw),
            "Ambient light collection mutated native data");
    data.put<float>(0x9c, std::numeric_limits<float>::max());
    data.put<float>(0xa0, std::numeric_limits<float>::max());
    bool rejected = false;
    try {
      collect_native_lights(list);
    } catch (const std::exception &) {
      rejected = true;
    }
    require(rejected, "Overflowing diffuse+ambient accepted");
  }
  // Full parent hierarchy and mutation/depth controls.
  {

    zcls::Node root{}, grand{}, parent{}, leaf{};
    zcls::Object3d gd{}, pd{};
    zcls::Light ld{};
    root.put<int32_t>(0x34, 2);
    grand.put<int32_t>(0x34, 5);
    parent.put<int32_t>(0x34, 5);
    leaf.put<int32_t>(0x34, 9);
    grand.data = &gd;
    parent.data = &pd;
    leaf.data = &ld;
    zcls::Node *gp[]{&root};
    zcls::Node *pp[]{&grand};
    zcls::Node *lp[]{&parent};
    grand.parents = gp;
    parent.parents = pp;
    leaf.parents = lp;
    grand.put<int32_t>(0x54, 1);
    parent.put<int32_t>(0x54, 1);
    leaf.put<int32_t>(0x54, 1);
    float g[]{0, 2, 0, -3, 0, 0, 0, 0, 4, 10, 20, 30},
        p[]{1, 0, 0, 0, 1, 0, 0, 0, 1, 1, 2, 3};
    std::memcpy(gd.raw + 0x30, g, 48);
    std::memcpy(pd.raw + 0x30, p, 48);
    ld.put<float>(0xc, 4);
    ld.put<float>(0x10, 5);
    ld.put<float>(0x14, 6);
    auto before = ld;
    auto gb = gd;
    auto pb = pd;
    auto matrix = mw34::effects::light_world_transform(leaf);
    if (std::abs(matrix[3] + 11) > 1e-5 || std::abs(matrix[7] - 30) > 1e-5 ||
        std::abs(matrix[11] - 66) > 1e-5)
      throw std::runtime_error("full parent hierarchy placement lost");
    if (std::memcmp(before.raw, ld.raw, sizeof(ld.raw)) ||
        std::memcmp(gb.raw, gd.raw, sizeof(gd.raw)) ||
        std::memcmp(pb.raw, pd.raw, sizeof(pd.raw)))
      throw std::runtime_error("native data mutated");
    auto rejects = [](auto fn) {
      try {
        fn();
      } catch (const std::exception &) {
        return;
      }
      throw std::runtime_error("bad hierarchy accepted");
    };
    lp[0] = &leaf;
    rejects([&] { mw34::effects::light_world_transform(leaf); });
    lp[0] = &parent;
    leaf.put<int32_t>(0x54, 2);
    rejects([&] { mw34::effects::light_world_transform(leaf); });
    leaf.put<int32_t>(0x54, 1);
    std::vector<zcls::Node> chain(65);
    std::vector<std::array<zcls::Node *, 1>> links(65);
    for (size_t i = 0; i < 65; ++i) {
      chain[i].put<int32_t>(0x34, 6);
      if (i) {
        links[i][0] = &chain[i - 1];
        chain[i].parents = links[i].data();
        chain[i].put<int32_t>(0x54, 1);
      }
    }
    chain[0].put<int32_t>(0x34, 5);
    chain[0].data = &gd;
    auto at64 = mw34::effects::light_world_transform(chain[63]);
    if (at64[3] != 10)
      throw std::runtime_error("64-level root skipped");
    rejects([&] { mw34::effects::light_world_transform(chain[64]); });
  }

#include "blast_checks.inc"
}
