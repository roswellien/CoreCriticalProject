// adapter_checks.cpp includes this file inside its private namespace.

// Missile exhaust (#895): on by default (an older launcher passes no flag),
// off only when the launch says --cc-missile-exhaust 0.
void check_missile_exhaust_policy() {
  sdlfe::CoreCriticalAssets assets;
  require(assets.empty(), "The default missile exhaust must keep plain SDL compatibility");
  require(cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).missile_exhaust,
          "The missile exhaust is not on by default");
  for (const bool value : {false, true}) {
    assets.missile_exhaust_explicit = true;
    assets.missile_exhaust = value;
    require(!assets.empty(), "An explicit missile exhaust choice must require the Vulkan backend");
    require(cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).missile_exhaust ==
                value,
            "The launch's missile exhaust choice was not kept");
  }
}

// Missile exhaust (#895): the flame's draw flag and the trail puff shading.
void check_missile_exhaust() {
  using namespace mw34::missile_exhaust;
  // The flame flag must not share a bit with any other TL draw flag: the
  // fixed-function bits, #892's soft edges and the radial visibility bits.
  constexpr std::uint32_t taken = 1U | 2U | 4U | 8U | 16U | 32U | 64U | 128U | 512U |
                                  mw34::soft_edges::kSoftEdgeFlag |
                                  mw34::soft_edges::kSoftEdgeAdditiveFlag |
                                  mw34::soft_edges::kFireballFlag | (1U << 14) | (1U << 15);
  require((kExhaustFlag & taken) == 0, "The missile exhaust flag collides with another draw flag");
  require(kExhaustFlag == 8192U, "d3d_scene.frag tests the exhaust flag as 8192u");

  // A grey sun straight overhead and a dim fill, no dynamic lighting.
  TrailLight light;
  light.sun_direction = {0.0f, 1.0f, 0.0f};
  light.sun_color = {0.6f, 0.6f, 0.6f};
  light.ambient = {0.2f, 0.2f, 0.2f};
  const auto lit = trail_corner_colour(1.0f, 0.5f, light);
  const auto shadowed = trail_corner_colour(-1.0f, 0.5f, light);
  require(lit[0] > shadowed[0], "A trail puff's sunlit side is not brighter than its far side");
  require(std::fabs(shadowed[0] - (0.2f + 0.6f * (2.0f * kSunWrap - 1.0f)) * (1.0f - 0.5f * kAgeDarkening)) <
              1e-5f,
          "The shadowed side of a trail puff lost its wrapped sun");
  // Neutral colours stay neutral without the nozzle light, at any age.
  for (float age : {0.0f, 0.15f, 0.30f, 1.0f}) {
    const auto colour = trail_corner_colour(0.0f, age, light);
    require(colour[0] == colour[1] && colour[1] == colour[2], "A trail puff was tinted without the nozzle light");
  }
  // Older smoke is darker.
  require(trail_corner_colour(0.0f, 1.0f, light)[0] < trail_corner_colour(0.0f, 0.0f, light)[0],
          "Old trail smoke is not darker than fresh smoke");
  // With the nozzle light, a fresh puff is warm, half-way through the warm
  // part it is less so, and from kWarmLife on it is as without the light.
  light.warm = true;
  const auto fresh = trail_corner_colour(0.0f, 0.0f, light);
  const auto middle = trail_corner_colour(0.0f, 0.15f, light);
  const auto grey = trail_corner_colour(0.0f, 0.30f, light);
  require(fresh[0] > fresh[2] && middle[0] > middle[2], "A fresh trail puff is not warm");
  require(fresh[0] - fresh[2] > middle[0] - middle[2], "A trail puff does not cool as it ages");
  auto no_warm = light;
  no_warm.warm = false;
  require(grey == trail_corner_colour(0.0f, 0.30f, no_warm), "An old trail puff kept the flame's warmth");
  // A bright sun is clamped to what a vertex colour can hold.
  light.sun_color = {3.0f, 3.0f, 3.0f};
  for (float value : trail_corner_colour(1.0f, 0.5f, light))
    require(value >= 0.0f && value <= 1.0f, "A trail corner colour left 0..1");
  // Packing keeps the original alpha (the puff's fade).
  require(pack_corner({1.0f, 0.5f, 0.0f}, 0x80ffffffU) == 0x80ff8000U,
          "A shaded trail corner lost its alpha or colour");
  require(pack_corner({2.0f, -1.0f, 0.25f}, 0x40ffffffU) == 0x40ff0040U,
          "A trail corner colour was not clamped when packed");
  // A coloured puff keeps its colour: the shading multiplies it.
  require(pack_corner({1.0f, 1.0f, 1.0f}, 0x80204060U) == 0x80204060U,
          "Full light changed a coloured trail puff");
  require(pack_corner({0.5f, 0.5f, 0.5f}, 0xff808080U) == 0xff404040U,
          "Half light did not halve a grey trail puff");
  // The nearest kMaxLights nozzles become weapon point lights with distinct ids.
  std::vector<Nozzle> nozzles;
  for (std::uint64_t id = 1; id <= 12; ++id)
    nozzles.push_back({id, {float(id) * 10.0f, 0.0f, 0.0f}});
  std::reverse(nozzles.begin(), nozzles.end());  // farthest first
  const auto lights = nozzle_lights(nozzles, {0.0f, 0.0f, 0.0f});
  require(lights.size() == kMaxLights, "More or fewer than the allowed rocket lights");
  for (std::size_t i = 0; i < lights.size(); ++i) {
    require(lights[i].weapon && lights[i].source == kLightSourceBase + i + 1,
            "Rocket lights were not the nearest, in order, with their own ids");
    require(lights[i].light.end[3] == 0.0f && lights[i].light.start[3] == kLightRadius &&
                lights[i].light.color[3] == kMissileLightStrength,
            "A rocket light is not an orange point light of the chosen reach and strength");
  }
  require(nozzle_lights({}, {0, 0, 0}).empty(), "No rockets gave a light");
  // Ids stay while a body keeps flying; a body missing for an update comes
  // back with a new one.
  StableIds ids;
  const auto first = ids.assign({0x101, 0x201});
  const auto second = ids.assign({0x201, 0x101, 0x301});
  require(second[0] == first[1] && second[1] == first[0] && second[2] != first[0] && second[2] != first[1],
          "A flying body's light id changed, or a new body reused one");
  const auto third = ids.assign({0x301});
  const auto fourth = ids.assign({0x301, 0x101});
  require(third[0] == second[2] && fourth[0] == second[2] && fourth[1] != first[0],
          "A body that went missing kept its old light id");
  // The light constants the owner picks from: the October orange and reach.
  require(kMaxLights == 8 && kLightRadius == 8.0f && kMissileLightStrength > 0.0f,
          "The missile light budget, reach or strength changed");
}
