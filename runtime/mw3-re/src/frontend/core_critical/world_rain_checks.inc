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

  // Wet effects reflection source classification (#1074).
  auto base_sprite = []() {
    EffectsReflectionSprite s{};
    s.blend = true;
    return s;
  };
  // Ineligible draw states must always classify as None.
  {
    auto ineligible = base_sprite();
    ineligible.effect_sprite.kind = ::platform::EffectSpriteKind::MissileExhaust;
    require(effects_reflection_source(ineligible) == EffectsReflectionSource::Light,
            "Eligible missile exhaust must classify as Light");
    auto hud_s = ineligible;
    hud_s.hud = true;
    require(effects_reflection_source(hud_s) == EffectsReflectionSource::None,
            "HUD sprite must not reflect");
    auto sharp_s = ineligible;
    sharp_s.sharp = true;
    require(effects_reflection_source(sharp_s) == EffectsReflectionSource::None,
            "Sharp 2D sprite must not reflect");
    auto depth_only_s = ineligible;
    depth_only_s.depth_only = true;
    require(effects_reflection_source(depth_only_s) == EffectsReflectionSource::None,
            "Depth-only draw must not reflect");
    auto opaque_s = ineligible;
    opaque_s.blend = false;
    require(effects_reflection_source(opaque_s) == EffectsReflectionSource::None,
            "Opaque draw must not reflect");
    auto zwrite_s = ineligible;
    zwrite_s.depth_write = true;
    require(effects_reflection_source(zwrite_s) == EffectsReflectionSource::None,
            "Depth-writing sprite must not reflect");
    auto mul_s = ineligible;
    mul_s.multiply = true;
    require(effects_reflection_source(mul_s) == EffectsReflectionSource::None,
            "Multiply pass must not reflect");
    auto bright_s = ineligible;
    bright_s.brighten = true;
    require(effects_reflection_source(bright_s) == EffectsReflectionSource::None,
            "Brighten pass must not reflect");
    auto sub_s = ineligible;
    sub_s.subtract = true;
    require(effects_reflection_source(sub_s) == EffectsReflectionSource::None,
            "Subtract pass must not reflect");
  }
  // Rain: only lightning bolts (kBoltU <= u < kBoltU + 2) classify as Light.
  {
    auto rain = base_sprite();
    rain.effect_sprite.kind = ::platform::EffectSpriteKind::Rain;
    rain.first_u = kBoltU;
    require(effects_reflection_source(rain) == EffectsReflectionSource::Light,
            "Lightning bolt at kBoltU must classify as Light");
    rain.first_u = kBoltU + 1.5f;
    require(effects_reflection_source(rain) == EffectsReflectionSource::Light,
            "Lightning bolt within [kBoltU, kBoltU+2) must classify as Light");
    for (const float excluded_u : {0.5f, 2.5f, 4.5f, 6.5f, kBoltU + 2.0f, kCanopyFieldU,
                                   kWetScreenMarkerU, 100.0f, kEffectsReflectionMarkerU, 200.0f}) {
      rain.first_u = excluded_u;
      require(effects_reflection_source(rain) == EffectsReflectionSource::None,
              "Non-bolt rain polygon must not classify as a reflection source");
    }
  }
  // Modern effect sprite kinds and BlastSheet entries.
  {
    auto blast_fire = base_sprite();
    blast_fire.effect_sprite.kind = ::platform::EffectSpriteKind::BlastFire;
    require(effects_reflection_source(blast_fire) == EffectsReflectionSource::Light,
            "BlastFire must classify as Light");
    auto blast_smoke = base_sprite();
    blast_smoke.effect_sprite.kind = ::platform::EffectSpriteKind::BlastSmoke;
    require(effects_reflection_source(blast_smoke) == EffectsReflectionSource::None,
            "BlastSmoke must classify as None");
    auto trail = base_sprite();
    trail.effect_sprite.kind = ::platform::EffectSpriteKind::MissileTrail;
    require(effects_reflection_source(trail) == EffectsReflectionSource::None,
            "MissileTrail smoke must classify as None");
    auto sheet = base_sprite();
    sheet.effect_sprite.kind = ::platform::EffectSpriteKind::BlastSheet;
    for (const auto light_sheet : {::platform::BlastSheet::FireballRadial,
                                   ::platform::BlastSheet::FireballDome,
                                   ::platform::BlastSheet::ReactorMushroom}) {
      sheet.effect_sprite.sheet = static_cast<std::uint8_t>(light_sheet);
      require(effects_reflection_source(sheet) == EffectsReflectionSource::Light,
              "Fireball and reactor blast sheets must classify as Light");
    }
    sheet.effect_sprite.sheet = static_cast<std::uint8_t>(::platform::BlastSheet::FlamesBurning);
    require(effects_reflection_source(sheet) == EffectsReflectionSource::Fire,
            "FlamesBurning blast sheet must classify as Fire");
    for (const auto none_sheet : {::platform::BlastSheet::SmokeBillow,
                                  ::platform::BlastSheet::SmokeWisp,
                                  ::platform::BlastSheet::DustBurst}) {
      sheet.effect_sprite.sheet = static_cast<std::uint8_t>(none_sheet);
      require(effects_reflection_source(sheet) == EffectsReflectionSource::None,
              "Smoke and dust blast sheets must classify as None");
    }
    sheet.effect_sprite.sheet = static_cast<std::uint8_t>(::platform::kBlastSheetCount);
    require(effects_reflection_source(sheet) == EffectsReflectionSource::None,
            "Out-of-range blast sheet must classify as None");
  }
  // Stock MWFX1 catalog kinds: 1..5 Light, 6 radius <= 36 Fire else Light.
  {
    auto cat = base_sprite();
    cat.texture_name = "crate04";
    for (unsigned kind = 1; kind <= 5; ++kind) {
      cat.catalog_kind = kind;
      cat.catalog_radius = 12.0f;
      require(effects_reflection_source(cat) == EffectsReflectionSource::Light,
              "MWFX1 kinds 1..5 must classify as Light");
    }
    cat.catalog_kind = 6;
    cat.catalog_radius = 18.0f;
    require(effects_reflection_source(cat) == EffectsReflectionSource::Fire,
            "MWFX1 kind 6 with small radius must classify as Fire");
    cat.catalog_radius = kFireCatalogMaxRadius;
    require(effects_reflection_source(cat) == EffectsReflectionSource::Fire,
            "MWFX1 kind 6 at radius 36 must classify as Fire");
    cat.catalog_radius = kFireCatalogMaxRadius + 0.1f;
    require(effects_reflection_source(cat) == EffectsReflectionSource::Light,
            "MWFX1 kind 6 above radius 36 must classify as Light");
  }
  // Name fallbacks when catalog is absent (case-insensitive).
  {
    auto named = base_sprite();
    named.texture_name = "FIRE_F01";
    require(effects_reflection_source(named) == EffectsReflectionSource::Fire,
            "fire_f fallback must classify as Fire (case-insensitive)");
    for (const char *light_name :
         {"beamblue01", "BEAMGRN", "beamred", "gausmuz1", "ppcmuz", "macblst0", "ppc_trail",
          "gaustrail", "impact02", "mgun_impact", "laser_impact_01", "green_exp",
          "blue_starburst", "RED_STARBURST", "nuke00", "spark_part", "ric_yellow"}) {
      named.texture_name = light_name;
      require(effects_reflection_source(named) == EffectsReflectionSource::Light,
              "Fallback light effect texture prefix must classify as Light");
    }
    for (const char *non_emitter :
         {"bsmok01", "wsmok01", "wtsmoke", "dust01", "kickdust", "sparkpuff", "splashup",
          "crate04", ""}) {
      named.texture_name = non_emitter;
      require(effects_reflection_source(named) == EffectsReflectionSource::None,
              "Smoke, dust, and ordinary textures must classify as None");
    }
  }
  // Collection interval gate: idle on quiet frames, no crossing clears/views/stale frames.
  {
    EffectsReflectionGate gate{};
    ::platform::ProducerView main7{};
    main7.present = true;
    main7.purpose = ::platform::ProducerPurpose::MainWorld;
    main7.producer_generation = 7;
    ::platform::ProducerView main8 = main7;
    main8.producer_generation = 8;
    ::platform::ProducerView zoom7 = main7;
    zoom7.purpose = ::platform::ProducerPurpose::WorldZoom;
    ::platform::ProducerView untyped{};

    require(!gate.can_collect(false, false, main7, EffectsReflectionSource::Light),
            "Unarmed gate must not collect");
    require(!gate.should_run_effects_pass(true, main7), "Unarmed gate must not run effects pass");
    require(!gate.arm(zoom7) && !gate.arm(untyped),
            "Zoom or untyped view must not arm effects reflection gate");

    require(gate.arm(main7), "Main world view must arm effects reflection gate");
    require(!gate.should_run_effects_pass(true, main7),
            "Quiet frame with no collected sources must skip effects reflection pass");
    require(!gate.can_collect(true, false, main7, EffectsReflectionSource::Light),
            "Model draw must not be collected");
    require(!gate.can_collect(false, true, main7, EffectsReflectionSource::Light),
            "HUD draw must not be collected");
    require(!gate.can_collect(false, false, main7, EffectsReflectionSource::None),
            "Non-emitter draw must not be collected");
    require(!gate.can_collect(false, false, zoom7, EffectsReflectionSource::Light),
            "Zoom view draw must not be collected into main world interval");
    require(!gate.can_collect(false, false, main8, EffectsReflectionSource::Light),
            "Different generation draw must not be collected");

    require(gate.can_collect(false, false, main7, EffectsReflectionSource::Fire),
            "Eligible Fire draw in matching main world view must be collected");
    gate.note_collected();
    require(gate.should_run_effects_pass(true, main7),
            "Active gate with collected source must run effects reflection pass");
    require(!gate.should_run_effects_pass(false, main7),
            "Effects reflection pass must skip when soft edges are unavailable");
    require(!gate.should_run_effects_pass(true, main8),
            "Effects reflection pass must not run across generations");

    gate.on_clear();
    require(!gate.active && !gate.should_run_effects_pass(true, main7),
            "Clear must reset gate and prevent crossing clears");

    // Re-arming for a new frame must not leak collected counts from an earlier frame.
    require(gate.arm(main7), "Re-arming main7 must succeed");
    gate.note_collected();
    require(gate.arm(main8), "Arming next frame main8 must reset prior frame collection");
    require(!gate.should_run_effects_pass(true, main8),
            "Next quiet frame must not leak collected sources from prior frame");
  }
}
