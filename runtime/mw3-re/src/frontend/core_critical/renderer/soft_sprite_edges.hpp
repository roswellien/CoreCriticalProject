#pragma once
// Soft edges for the game's effect sprites (#892). Fire, smoke, dust, spark,
// impact and splash sprites are flat camera-facing squares; where one passes
// into the ground, a wall or a mech it was cut off along a hard straight line.
// The renderer copies the scene depth before such a sprite, and the unlit
// sprite shader (d3d_scene.frag built with MW34_SOFT_EDGES) fades the sprite
// out as it nears the surface behind it. Blended sprites never take the lit
// path: frame_renderer keeps them unlit so flashes do not turn dark.
#include <array>
#include <cctype>
#include <cstdint>
#include <string_view>

namespace mw34::soft_edges {

// Draw flag bits in Push::mode[0] (mode.x in the shaders). Bits 1, 2, 4, 8,
// 16, 32, 64, 128, 512, 14 and 15 are already taken; model draws use 16 and up
// for their draw distance, but these flags are only set on TL sprite draws.
inline constexpr std::uint32_t kSoftEdgeFlag = 1U << 10;
// The sprite adds its colour (ONE, ONE). Its colour, not its alpha, carries
// the fade; an alpha-blended sprite fades through its alpha alone.
inline constexpr std::uint32_t kSoftEdgeAdditiveFlag = 1U << 11;
// A fire or explosion sprite, drawn at kFireballBrightness. Unlike the soft
// edge it needs no depth copy, so it stays on when the edge is dropped.
inline constexpr std::uint32_t kFireballFlag = 1U << 12;

// The fire and explosion artwork drew a white-hot blob over the scene. The
// owner chose half brightness from in-game captures on 2026-12-06, together
// with the dimmed fire and game lights of #882, and raised to 0.65 with them
// on 2026-12-09 when they turned out a little too dim.
inline constexpr float kFireballBrightness = 0.65f;

// How far in front of a surface, in world units (metres), a sprite starts to
// fade. A fire sprite is a few metres across, so 3 hides the cut line without
// thinning sprites that stand clear of the ground.
inline constexpr float kFadeDistance = 3.0f;

// A scene's depth is copied again only after a draw wrote depth, and at most
// this many times per scene, so a busy frame cannot stall on copies. Sprites
// past the limit are drawn as before, with hard edges.
inline constexpr unsigned kMaxDepthCopiesPerScene = 4;

// The game's effect textures, by name prefix, as named in the shipped texture
// banks (zbd/*/rtexture.zbd). Names ending in a frame number match by prefix.
// Muzzle flashes are left out: they sit on the weapon, not on a surface.
inline bool starts_with_lowercase(std::string_view name, std::string_view prefix) {
  if (name.size() < prefix.size())
    return false;
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(name[i])) != prefix[i])
      return false;
  return true;
}

// Fire and explosion sprites: the ones drawn at kFireballBrightness.
inline bool is_fireball_texture(std::string_view name) {
  return starts_with_lowercase(name, "fire_f") || starts_with_lowercase(name, "nuke") ||
         starts_with_lowercase(name, "green_exp");
}

inline bool is_effect_texture(std::string_view name) {
  constexpr std::array<std::string_view, 17> prefixes{
      "fire_f",    "nuke",          "green_exp", "bsmok",       "wsmok",      "wtsmoke",
      "dust",      "kickdust",      "spark_part", "sparkpuff",  "impact",     "mgun_impact",
      "laser_impact_", "blue_starburst", "red_starburst", "ric_yellow", "splashup"};
  for (const auto prefix : prefixes)
    if (starts_with_lowercase(name, prefix))
      return true;
  return false;
}

// Which sprites are softened: an effect texture blended over the scene
// without writing depth, in the 3D world (not the HUD or a 2D layer). The
// shadow, brighten and subtract passes are not sprites and keep their look.
//
// Names alone are not enough. The game plays an animated texture, such as a
// fire, by loading each frame's pixels into one texture slot, and the slot
// keeps the name of whatever texture first had it: a burning wreck's flames
// arrive named "crate04". The effect-light catalog recognises the frame by
// its pixels instead, so its emitter kind (effect_light_catalog.hpp: 5 an
// impact flash, 6 a fire or explosion, 0 not in the catalog) identifies
// those sprites. The catalog is loaded with dynamic lighting.
inline constexpr unsigned kCatalogImpactKind = 5;
inline constexpr unsigned kCatalogFireKind = 6;
struct SpriteDraw {
  bool hud, sharp, blend, depth_write, additive, multiply, brighten, subtract;
  std::string_view texture_name;
  unsigned catalog_kind; // effect-light catalog kind of the texture's pixels, 0 if none
};
inline std::uint32_t flags_for(const SpriteDraw &draw) {
  const bool special_blend = draw.multiply || draw.brighten || draw.subtract;
  const bool fire_pixels = draw.catalog_kind == kCatalogFireKind;
  const bool effect = is_effect_texture(draw.texture_name) || fire_pixels ||
                      draw.catalog_kind == kCatalogImpactKind;
  if (draw.hud || draw.sharp || !draw.blend || draw.depth_write || special_blend || !effect)
    return 0;
  std::uint32_t flags = kSoftEdgeFlag;
  if (draw.additive)
    flags |= kSoftEdgeAdditiveFlag;
  if (is_fireball_texture(draw.texture_name) || fire_pixels)
    flags |= kFireballFlag;
  return flags;
}

// What the shader computes (d3d_scene.frag, MW34_SOFT_EDGES), for tests: how much of the sprite remains at a
// pixel. Depths are the renderer's reversed depth, near / distance, so larger
// is nearer; near_plane is the camera's near plane in world units. (Not
// `near`: Windows headers define that as a macro.) A pixel with
// nothing behind it (scene depth 0, the cleared sky) stays whole.
inline float fade(float sprite_depth, float scene_depth, float near_plane) {
  if (!(near_plane > 0) || !(sprite_depth > 0) || !(scene_depth > 0))
    return 1.0f;
  const float sprite_distance = near_plane / sprite_depth;
  const float scene_distance = near_plane / scene_depth;
  const float gap = (scene_distance - sprite_distance) / kFadeDistance;
  return gap < 0 ? 0.0f : (gap > 1 ? 1.0f : gap);
}

} // namespace mw34::soft_edges
