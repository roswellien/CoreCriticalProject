// adapter_checks.cpp includes this file inside its private namespace.

// World rain (#997): an optional layer. Off by default (no flag: the original
// rain exactly as before), on only when the launch says --cc-world-rain 1.
void check_world_rain_policy() {
  sdlfe::CoreCriticalAssets assets;
  require(assets.empty(), "The default world rain must keep plain SDL compatibility");
  require(!cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).world_rain,
          "The world rain must be off unless the launch turns it on");
  for (const bool value : {false, true}) {
    assets.world_rain_explicit = true;
    assets.world_rain = value;
    require(!assets.empty(), "An explicit world rain choice must require the Vulkan backend");
    require(cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).world_rain == value,
            "The launch's world rain choice was not kept");
    require(!cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).canopy_drops,
            "World rain alone must never enable canopy drops");
    assets.canopy_drops = true;
    require(cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, assets).canopy_drops == value,
            "Canopy drops require both the glass option and world rain");
    assets.canopy_drops = false;
  }
}

// World rain (#997): the draw flag and the drops' colour.
void check_world_rain() {
  using namespace mw34::world_rain;
  // The rain flag must not share a bit with any other TL draw flag: the
  // fixed-function bits, #892's soft edges, #895's exhaust and the radial
  // visibility bits.
  constexpr std::uint32_t taken = 1U | 2U | 4U | 8U | 16U | 32U | 64U | 128U | 512U |
                                  mw34::soft_edges::kSoftEdgeFlag | mw34::soft_edges::kSoftEdgeAdditiveFlag |
                                  mw34::soft_edges::kFireballFlag | mw34::missile_exhaust::kExhaustFlag |
                                  (1U << 14) | (1U << 15);
  require((kRainFlag & taken) == 0, "The world rain flag shares a draw flag bit");
  require(kRainFlag == 256U, "d3d_scene.frag tests the rain flag as 256u");
  // A drop keeps the stock colour's hue at the scene light's brightness, and
  // its alpha (the game side's fade).
  RainLight day;
  day.ambient = {0.30f, 0.30f, 0.30f};
  day.sun_color = {0.8f, 0.8f, 0.8f};
  const std::uint32_t lit = lit_colour(0x80808080U | 0x2cU, day);
  require((lit >> 24) == 0x80U, "A drop's alpha was not kept");
  const unsigned red = (lit >> 16) & 0xffU, blue = lit & 0xffU;
  require(blue >= red && red > 0x80U, "A lit drop lost its hue or brightness");
  // On a dark map a drop is dim, but never gone.
  RainLight night;
  const std::uint32_t dark = lit_colour(0xff8080acU, night);
  require((dark & 0xffU) > 0 && (dark & 0xffU) < 0x40U, "A drop at night is not faint but visible");

  // Wetness: heavy rain soaks the world in about a minute, light rain in two
  // and less deeply, and it dries over about three once the rain stops.
  auto run = [](float wetness, float intensity, float seconds) {
    for (int frame = 0; frame < int(seconds * 60.0f); ++frame)
      wetness = next_wetness(wetness, intensity, 1.0f / 60.0f);
    return wetness;
  };
  require(run(0.0f, 1.0f, 30.0f) > 0.45f && run(0.0f, 1.0f, 30.0f) < 0.55f, "Heavy rain does not soak in a minute");
  require(std::fabs(run(0.0f, 1.0f, 70.0f) - 1.0f) < 1e-4f, "Heavy rain does not reach soaked");
  require(std::fabs(run(0.0f, 0.5f, 200.0f) - wetness_target(0.5f)) < 1e-4f && wetness_target(0.5f) < 0.8f,
          "Light rain does not settle less wet");
  require(run(1.0f, 0.0f, 90.0f) > 0.45f && run(1.0f, 0.0f, 90.0f) < 0.55f, "Drying does not take about three minutes");
  require(run(1.0f, 0.0f, 200.0f) == 0.0f, "The world does not dry fully");
  require(next_wetness(0.0f, 1.0f, 100.0f) == next_wetness(0.0f, 1.0f, kLongestStep), "A long pause soaks at once");
  require(next_wetness(0.3f, 1.0f, -1.0f) == 0.3f, "A clock running backwards changes the wetness");
  // Porosity: painted metal holds a film, ground soaks.
  require(kMechPorosity < kGroundPorosity, "Mechs soak more than the ground");
  require(material_porosity(1.0f, 0.0f) == 0.9f && material_porosity(0.2f, 1.0f) == 0.1f,
          "A material's porosity does not follow its roughness and metalness");
  require(offsetof(mw34::sun::Uniform, wet) == 1088, "The wet layer must append one std140 vec4");
}
