#pragma once
// The modern big blast's renderer side (#939; the particles are drawn by
// mech3/blast.cpp). The game shows a big blast as a flipbook sprite of the
// nuke* frames. The renderer recognises those frames by their pixels through
// the effect-light catalog, notes where each new blast starts and how big its
// sprite is, hands that to the game side and stops drawing the sprite.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "effect_light_catalog.hpp"
#include "effect_lighting.hpp"
#include "platform/render3d.h"

namespace mw34::blasts {

// A big blast's frames in the catalog: the fire-and-explosion kind, apart
// from burning fire. prepare_effect_lights.py gives burning fire (fire_f*) a
// reach of 28 and the nuke* blast 45. The installed packs (2026-12) also list
// fire-and-explosion frames with the default reach of 14 and per-frame
// strengths; in c1m2 a mech's death drew the old flat explosion while no nuke*
// frame was seen (owner, 2026-12-09), so those count as blasts too. Which
// textures they are is logged at exit ([BLAST_LOOKS]) to confirm it.
inline constexpr unsigned kCatalogFireKind = 6;
inline constexpr float kBurningFireReach = 28.0f;
inline bool is_blast(const effects::Emitter &emitter) {
  return emitter.kind == kCatalogFireKind && emitter.radius != kBurningFireReach;
}
// A burning fire's frame (fire_f*): a wreck left burning after it died. With
// modern blasts and the flipbook sheets loaded it is hidden too, and the game
// side draws the looping flames sheet in its place (owner, 2026-12-13: the
// wreck's fire still looked like the old sprites).
inline bool is_burning_fire(const effects::Emitter &emitter) {
  return emitter.kind == kCatalogFireKind && emitter.radius == kBurningFireReach;
}

// A sprite drawn this close to a blast that is still showing belongs to it:
// this many times the larger sprite's radius, and never less than kMinSame.
// One blast plays several frames in one place, sometimes as a few sprites.
inline constexpr float kSameBlastPerRadius = 1.5f;
inline constexpr float kMinSameBlastDistance = 6.0f;
// A blast not drawn for this long is over; a sprite there later is a new one.
inline constexpr double kForgetSeconds = 1.0;
// New blasts wait here until the game side takes them; past this many (the
// game side not drawing, say) the oldest are dropped.
inline constexpr std::size_t kMaxPending = 64;

// The middle of a sprite's corners and its half width: corners sit
// half width * sqrt(2) from the middle of a square sprite.
struct SpriteSize {
  std::array<float, 3> centre{};
  float radius = 0;
};
inline SpriteSize sprite_size(const std::vector<effects::Point> &corners) {
  SpriteSize size;
  if (corners.empty())
    return size;
  for (const auto &corner : corners)
    for (int c = 0; c < 3; ++c)
      size.centre[c] += corner[c] / static_cast<float>(corners.size());
  float farthest = 0;
  for (const auto &corner : corners) {
    float distance2 = 0;
    for (int c = 0; c < 3; ++c) {
      const float d = corner[c] - size.centre[c];
      distance2 += d * d;
    }
    farthest = std::max(farthest, std::sqrt(distance2));
  }
  size.radius = farthest / std::sqrt(2.0f);
  return size;
}

inline bool valid_sprite(const SpriteSize &sprite) {
  if (!(sprite.radius > 0.0f) || !std::isfinite(sprite.radius))
    return false;
  for (float c : sprite.centre)
    if (!std::isfinite(c))
      return false;
  return true;
}

class BlastTracker {
public:
  // A blast sprite drawn at `time` (seconds on the renderer's clock).
  // Returns true when accepted (new or matching an active blast); false on
  // invalid geometry or pending overflow without evicting pending work.
  bool observe(const SpriteSize &sprite, double time) {
    if (!valid_sprite(sprite) || !std::isfinite(time))
      return false;
    if (time < last_time_)
      clear(); // the clock restarted with a new mission
    last_time_ = time;
    tracked_.erase(std::remove_if(tracked_.begin(), tracked_.end(),
                                  [&](const Tracked &t) { return time - t.last_seen > kForgetSeconds; }),
                   tracked_.end());
    for (Tracked &t : tracked_) {
      const float same = std::max(kMinSameBlastDistance,
                                  kSameBlastPerRadius * std::max(t.radius, sprite.radius));
      float distance2 = 0;
      for (int c = 0; c < 3; ++c) {
        const float d = t.centre[c] - sprite.centre[c];
        distance2 += d * d;
      }
      if (distance2 < same * same) {
        t.last_seen = time;
        return true;
      }
    }
    if (pending_.size() >= kMaxPending)
      return false;
    tracked_.push_back(Tracked{sprite.centre, sprite.radius, time});
    platform::Blast blast;
    blast.id = next_id_++;
    for (int c = 0; c < 3; ++c)
      blast.position[c] = sprite.centre[c];
    blast.radius = sprite.radius;
    pending_.push_back(blast);
    ++found_;
    return true;
  }

  // Hands over up to `capacity` new blasts, oldest first.
  std::size_t take(platform::Blast *out, std::size_t capacity) {
    const std::size_t count = std::min(capacity, pending_.size());
    std::copy(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(count), out);
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(count));
    return count;
  }

  void clear() {
    tracked_.clear();
    pending_.clear();
    last_time_ = 0;
  }

  std::size_t pending() const { return pending_.size(); }

  // Every fire-and-explosion look drawn over the run (reach and strength),
  // with how many sprites and the largest sprite radius, for the exit log.
  struct LookStats {
    std::uint64_t sprites = 0;
    float largest_radius = 0;
  };
  void count_look(const effects::Emitter &emitter, const SpriteSize &sprite) {
    if (emitter.kind != kCatalogFireKind)
      return;
    auto &stats = looks_[{emitter.radius, emitter.intensity}];
    ++stats.sprites;
    stats.largest_radius = std::max(stats.largest_radius, sprite.radius);
  }
  const std::map<std::pair<float, float>, LookStats> &looks() const { return looks_; }
  // How many blasts were found over the run; clear() keeps the count.
  std::uint64_t found() const { return found_; }

private:
  struct Tracked {
    std::array<float, 3> centre;
    float radius;
    double last_seen;
  };
  std::vector<Tracked> tracked_;
  std::vector<platform::Blast> pending_;
  double last_time_ = 0;
  // Ids are never reused within a run, so the game side's random looks per
  // blast do not repeat after a mission change.
  std::uint64_t next_id_ = 1;
  std::uint64_t found_ = 0;
  std::map<std::pair<float, float>, LookStats> looks_;
};

// The fires burning now, from the burning-fire sprites drawn each frame. One
// wreck draws its fire as many small flames (0.7 to 3.4 m across in c1m2)
// that rise as they burn, spread several metres around it; those within
// kSameBlastPerRadius times the larger radius across the ground, and never
// less than kMinSameFireDistance, whatever their height, are one fire. A fire keeps
// the place across the ground it was first seen at, so its flames do not
// wander as sprites come and go, stands on the bottom of its lowest sprite,
// and is forgotten once no sprite of it was drawn for kFireForgetSeconds.
//
// Only a wreck's fire is tracked. The game plays the same fire sprite where a
// weapon hits a mech that lives on (the weapon's damage animation, zweapon.cpp
// play_at): small flames left at the hit point that fall and go out. Turning
// those into a wreck's looping flames left big fires on the ground behind the
// mech (owner, 2026-12-13), so the game side names the burning wrecks each
// frame (set_wreck_areas) and a sprite outside them stays the game's own.
inline constexpr float kMinSameFireDistance = 12.0f;
inline constexpr double kFireForgetSeconds = 0.5;
inline constexpr std::size_t kMaxFires = 32;

class FireTracker {
public:
  // The burning wrecks the game side is drawing flames for: each one's place
  // and, as its radius, how far across the ground its fire may reach. Kept
  // until the next call.
  void set_wreck_areas(const platform::Blast *areas, std::size_t count) {
    areas_.assign(areas, areas + count);
  }

  // Whether a sprite is an accepted wreck fire: it is then tracked, and the
  // renderer hides it for the game side's flames. False leaves the sprite to
  // be drawn (invalid geometry, outside wreck areas, or cap reached).
  bool observe(const SpriteSize &sprite, double time) {
    if (!valid_sprite(sprite) || !std::isfinite(time))
      return false;
    if (!in_wreck_area(sprite))
      return false;
    if (time < last_time_)
      fires_.clear(); // the clock restarted with a new mission
    last_time_ = time;
    forget(time);
    for (Fire &fire : fires_) {
      const float same =
          std::max(kMinSameFireDistance, kSameBlastPerRadius * std::max(fire.radius, sprite.radius));
      // Across the ground only: world y is up.
      const float dx = fire.centre[0] - sprite.centre[0];
      const float dz = fire.centre[2] - sprite.centre[2];
      if (dx * dx + dz * dz < same * same) {
        fire.last_seen = time;
        fire.radius = std::max(fire.radius, sprite.radius);
        fire.ground = std::min(fire.ground, sprite.centre[1] - sprite.radius);
        return true;
      }
    }
    if (fires_.size() >= kMaxFires)
      return false;
    fires_.push_back(Fire{next_id_++, sprite.centre, sprite.radius, sprite.centre[1] - sprite.radius, time});
    return true;
  }

  // Up to `capacity` fires still burning at `time`, oldest first. The id is
  // the fire's own, kept while it burns, so its flames keep their look. The
  // position's height is the ground the fire stands on.
  std::size_t live(platform::Blast *out, std::size_t capacity, double time) {
    if (time < last_time_)
      clear(); // the clock restarted with a new mission
    forget(time);
    const std::size_t count = std::min(capacity, fires_.size());
    for (std::size_t i = 0; i < count; ++i) {
      out[i].id = fires_[i].id;
      out[i].position[0] = fires_[i].centre[0];
      out[i].position[1] = fires_[i].ground;
      out[i].position[2] = fires_[i].centre[2];
      out[i].radius = fires_[i].radius;
    }
    return count;
  }

  std::size_t size() const { return fires_.size(); }

  void clear() {
    fires_.clear();
    areas_.clear();
    last_time_ = 0;
  }

private:
  bool in_wreck_area(const SpriteSize &sprite) const {
    for (const platform::Blast &area : areas_) {
      if (!(area.radius > 0.0f) || !std::isfinite(area.radius) ||
          !std::isfinite(area.position[0]) || !std::isfinite(area.position[2]))
        continue;
      const float dx = area.position[0] - sprite.centre[0];
      const float dz = area.position[2] - sprite.centre[2];
      if (dx * dx + dz * dz < area.radius * area.radius)
        return true;
    }
    return false;
  }

  void forget(double time) {
    fires_.erase(std::remove_if(fires_.begin(), fires_.end(),
                                [&](const Fire &f) { return time - f.last_seen > kFireForgetSeconds; }),
                 fires_.end());
  }
  struct Fire {
    std::uint64_t id;
    std::array<float, 3> centre;
    float radius;
    float ground;
    double last_seen;
  };
  std::vector<Fire> fires_;
  std::vector<platform::Blast> areas_;
  double last_time_ = 0;
  // Fire ids start far above the blast tracker's, so a fire never shares a
  // blast's random look.
  std::uint64_t next_id_ = 1ull << 32;
};

} // namespace mw34::blasts
