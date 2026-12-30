// adapter_checks.cpp includes this file inside its private namespace.

// Soft sprite edges (#892): which draws are softened and how much remains.
void check_soft_sprite_edges() {
  using namespace mw34::soft_edges;
  const SpriteDraw fire{false, false, true, false, false, false, false, false, "fire_f03", 0};
  require(flags_for(fire) == (kSoftEdgeFlag | kFireballFlag),
          "A blended fire sprite was not softened and dimmed");
  auto additive = fire;
  additive.additive = true;
  require(flags_for(additive) == (kSoftEdgeFlag | kSoftEdgeAdditiveFlag | kFireballFlag),
          "An additive sprite did not fade through its colour");
  // Only fire and explosion artwork is dimmed; smoke and impacts keep theirs.
  for (const char *name : {"NUKE3", "green_exp01"}) {
    auto sprite = fire;
    sprite.texture_name = name;
    require((flags_for(sprite) & kFireballFlag) != 0, "An explosion sprite was not dimmed");
  }
  for (const char *name : {"bsmok1", "impact3", "sparkpuff2"}) {
    auto sprite = fire;
    sprite.texture_name = name;
    require((flags_for(sprite) & kFireballFlag) == 0, "A smoke or impact sprite was dimmed");
  }
  require(kFireballBrightness == 0.65f, "Fireball brightness is not the chosen 0.65");
  // An animated fire keeps the slot's first name ("crate04" in c1mp1); its
  // pixels, through the catalog, still mark it as a fire or an impact.
  auto renamed_fire = fire;
  renamed_fire.texture_name = "crate04";
  require(flags_for(renamed_fire) == 0, "A crate texture was softened");
  renamed_fire.catalog_kind = kCatalogFireKind;
  require(flags_for(renamed_fire) == (kSoftEdgeFlag | kFireballFlag),
          "A fire recognised by its pixels was not softened and dimmed");
  auto renamed_impact = renamed_fire;
  renamed_impact.catalog_kind = kCatalogImpactKind;
  require(flags_for(renamed_impact) == kSoftEdgeFlag,
          "An impact recognised by its pixels was not softened, or was dimmed");
  auto beam = renamed_fire;
  beam.catalog_kind = 1; // laser beams and muzzle flashes stay as they are
  require(flags_for(beam) == 0, "A beam was softened");
  for (const char *name : {"FIRE_F01", "nuke2", "bsmok1", "kickdust3", "sparkpuff10",
                           "mgun_impact2", "laser_impact_red", "blue_starburst", "splashup"}) {
    auto sprite = fire;
    sprite.texture_name = name;
    require(flags_for(sprite) != 0, "An effect texture was not softened");
  }
  // Muzzle flashes, mechs, ground, decals and water keep their hard edges.
  for (const char *name : {"ppcmuz", "gausmuz", "firefly_dirt", "water01", "", "fir"}) {
    auto sprite = fire;
    sprite.texture_name = name;
    require(flags_for(sprite) == 0, "A non-effect texture was softened");
  }
  // HUD, 2D layers, opaque or depth-writing draws and the special passes are left alone.
  for (int field = 0; field < 7; ++field) {
    auto sprite = fire;
    if (field == 0) sprite.hud = true;
    if (field == 1) sprite.sharp = true;
    if (field == 2) sprite.blend = false;
    if (field == 3) sprite.depth_write = true;
    if (field == 4) sprite.multiply = true;
    if (field == 5) sprite.brighten = true;
    if (field == 6) sprite.subtract = true;
    require(flags_for(sprite) == 0, "A draw that is not an effect sprite was softened");
  }
  // Near plane 1: a sprite 20 m away over ground 21.5 m away keeps half.
  require(std::fabs(fade(1.f / 20.f, 1.f / 21.5f, 1.f) - .5f) < 1e-4f,
          "A sprite 1.5 m in front of a surface did not keep half");
  require(fade(1.f / 20.f, 1.f / 30.f, 1.f) == 1.f, "A sprite well clear of the ground faded");
  require(fade(1.f / 20.f, 1.f / 19.f, 1.f) == 0.f, "A sprite behind a surface was drawn");
  require(fade(1.f / 20.f, 0.f, 1.f) == 1.f, "A sprite against the sky faded");
  require(fade(1.f / 20.f, 1.f / 21.f, 0.f) == 1.f, "A sprite without a near plane faded");
  // The flags must not collide with the bits the shaders already read.
  constexpr std::uint32_t taken = 1 | 2 | 4 | 8 | 16 | 32 | 64 | 128 | 512 | (1U << 14) | (1U << 15);
  require((taken & (kSoftEdgeFlag | kSoftEdgeAdditiveFlag | kFireballFlag)) == 0,
          "Soft-edge flags reuse a draw flag bit");
  std::puts("check_soft_sprite_edges: passed");
}
