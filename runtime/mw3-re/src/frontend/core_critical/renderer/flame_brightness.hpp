#pragma once
// Fire and explosion light that follows the flame animation (#921).
//
// The game draws a fire as a stream of short puffs. Each puff plays a one-shot
// animation that starts bright and fades: in the stock banks fire_f01 has a
// mean brightness of 0.44 and fire_f16 0.004, nuke01 0.68 and nuke10 0.13.
// The stock catalog gives every frame the same strength, so a fire's
// light stayed flat and sat at the middle of all its puffs, old and new alike.
//
// Each frame's brightness is measured once from its pixels and compared with
// the brightest frame of the same fire seen so far. The light of a puff is
// scaled by that share, so a burning wreck's light rises with each fresh puff,
// settles between them, and leans towards the newest flames. Measuring at
// runtime keeps installed catalogs and HD replacement frames working.
#include "effect_light_catalog.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace mw34::effects {

// The catalog's emitter kind for fire and explosion frames (fire_f*, nuke*;
// prepare_effect_lights.py). Only these follow their animation.
inline constexpr unsigned kFlameCatalogKind = 6;

// Mean brightness of an RGBA8 frame as the renderer holds it (red in the low
// byte, alpha in the top), weighting each pixel's luminance by its alpha, so
// clear pixels around the flame count as dark. 0 is black or empty, 1 white.
inline double frame_brightness(const std::vector<std::uint32_t> &pixels) {
  if (pixels.empty())
    return 0.0;
  double sum = 0.0;
  for (const std::uint32_t pixel : pixels) {
    const double red = pixel & 255;
    const double green = (pixel >> 8) & 255;
    const double blue = (pixel >> 16) & 255;
    const double alpha = (pixel >> 24) & 255;
    // Rec. 709 luminance weights on the stored values; no gamma conversion,
    // since only one frame's share of another frame matters here.
    const double luminance = 0.2126 * red + 0.7152 * green + 0.0722 * blue;
    sum += luminance * alpha;
  }
  return sum / (255.0 * 255.0 * static_cast<double>(pixels.size()));
}

class FlameBrightness {
public:
  // Whether share() still has to measure this frame, and so reads its pixels.
  bool needs_pixels(const materials::SurfaceKey &key) const { return frames_.count(key) == 0; }

  // The share of the brightest frame seen so far for this fire's look, from 0
  // to 1. A frame is measured once and remembered by its surface key, which
  // identifies its pixels. The first frame seen of a look is its own brightest
  // and lights at full strength, and the light settles once the bright opening
  // frames have played, within a puff's lifetime.
  double share(const materials::SurfaceKey &key, const Emitter &look,
               const std::vector<std::uint32_t> &pixels) {
    auto measured = frames_.find(key);
    if (measured == frames_.end())
      measured = frames_.emplace(key, frame_brightness(pixels)).first;
    const double brightness = measured->second;
    double &brightest = brightest_[look_of(look)];
    brightest = std::max(brightest, brightness);
    if (!(brightest > 0.0))
      return 1.0; // nothing to compare with; keep the catalog strength
    return std::clamp(brightness / brightest, 0.0, 1.0);
  }

  void clear() {
    frames_.clear();
    brightest_.clear();
  }

private:
  // Installed radius-14 explosion frames can vary in strength. Group them
  // by their stable properties and keep the authored power on each frame.
  using Look = std::tuple<unsigned, float, float, std::array<float, 3>>;
  static Look look_of(const Emitter &emitter) {
    return {emitter.kind, emitter.radius, emitter.lifetime, emitter.color};
  }

  std::map<materials::SurfaceKey, double> frames_;
  std::map<Look, double> brightest_;
};

} // namespace mw34::effects
