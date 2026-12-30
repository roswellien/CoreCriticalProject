#pragma once
// WP04A unit4: presentation-only observations of original effect emitters.
// The cache owns value copies of Emitter/Point only; no node, material or
// game-state pointer is retained and the caller supplies every clock value.
// Ranking is not done here: rank_frame_lights consumes candidates() output.
#include "effect_light_catalog.hpp"
#include "effect_light_ranking.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace mw34::effects {

class ObservedLights {
  struct Entry {
    Emitter emitter;
    Point a, b;
    double observed;
    std::uint64_t source;
    // A fire sprite's share of its brightest animation frame (#921), from
    // FlameBrightness; 1 for every other light.
    double flame_share;
  };
  static constexpr size_t max_entries = 256;
  static constexpr double dedup2 = 0.75 * 0.75;
  // Emitter kind 6 is a fire or explosion sprite (fire_f*, nuke* in the
  // catalog). The catalog gives fire a strength of 2.5 and explosions 4, and
  // that light is added on top of full sunlight (about 0.85 to 1.35), so a
  // fire lit the ground brighter than the sun (#882). The owner compared
  // in-game captures on 2026-12-06 and chose 0.03: a steady fire at 0.075 and
  // an explosion flash at 0.12, a small warm glow at the fire. 0.3 and 0.1 were
  // tried first and were still too bright, together with the game's own
  // explosion lights (kNativeLightGain in effect_lighting_stage.inc). The gain
  // is applied here so installed catalogs keep working without being rebuilt.
  // After playing c1m2 with the modern blast on 2026-12-09 the owner found all
  // fire and explosions dimmed a little too far: every gain here, the game
  // lights' and the fireball's went up 1.5 times (0.03 to 0.045). On
  // 2026-12-13, after the night rain demo, the owner asked for fires and
  // explosions brighter again and lighting farther: 0.045 to 0.07, and every
  // fire light's reach times fire_reach_scale.
  static constexpr unsigned fire_kind = 6;
  static constexpr double fire_gain = 0.07;
  // How much farther a fire's or explosion's light (and its soft glow) reaches
  // than the catalog's reach (28 for a burning fire, 45 for a blast).
  static constexpr float fire_reach_scale = 1.4f;
  // A burning fire (a wreck's flames, fire_f*) is lit separately from an
  // explosion flash (nuke*): at 0.03 the owner found a burning wreck gave
  // almost no light, even at night (2026-12-06). The catalog tells them apart
  // only by reach: prepare_effect_lights.py gives fire 28 and explosions 45.
  static constexpr float burning_fire_max_radius = 36.0f;
  // Brings a burning fire's light to about 1.1 (0.5 before the 2026-12-09
  // raise, 0.75 before the 2026-12-13 one): a clear warm pool at night.
  static constexpr double burning_fire_gain = 0.45;
  // Emitter kind 5 is a weapon impact flash (impact*, laser_impact_*,
  // starbursts). Its catalog strength reaches 2.6 and lit a bright orange pool
  // around a hit mech; the same comparison chose 0.3, bringing it to about 0.8
  // at most, raised with the rest on 2026-12-09 to 0.45 (about 1.2). Laser,
  // PPC and Gauss muzzle and trail lights are unchanged.
  static constexpr unsigned impact_kind = 5;
  static constexpr double impact_gain = 0.45;
  // One fire is drawn as several sprites a few world units apart. Sprites
  // closer together than this fraction of their light radius count as the same
  // fire, and so does a chain of such sprites, so a fire spread over a wide
  // area still shares one light and the strengths no longer add up.
  static constexpr double fire_merge_radius_fraction = 0.5;

  // A fire sprite still lit this frame, waiting to be grouped into a fire.
  struct FireSprite {
    const Entry *entry;
    double power; // after the fire gain and fade
  };

private:
  std::vector<Entry> entries_;
  double previous_time_{};
  std::uint64_t next_id_ = 1;
  // Where each fire's light was the last time lights were listed, and the id
  // it had. A fire keeps its id while it burns even though its sprites come
  // and go, so whatever follows the light between frames (the glow's fade
  // history, #885) does not restart every time a sprite disappears.
  struct FireIdentity {
    Point position;
    float radius;
    std::uint64_t source;
    // The observations (Entry::source) of the fire's sprites, sorted. A sprite
    // that is seen again keeps its observation, so a fire that still has one
    // of these sprites is the same fire even when its middle has moved far.
    std::vector<std::uint64_t> sprites;
  };
  std::vector<FireIdentity> fire_identities_;

  static double squared(const Point &a, const Point &b) {
    double s = 0;
    for (size_t i = 0; i < 3; ++i) {
      const double q = static_cast<double>(a[i]) - static_cast<double>(b[i]);
      s += q * q;
    }
    return s;
  }

public:
  void clear() {
    entries_.clear();
    fire_identities_.clear();
    previous_time_ = 0;
    next_id_ = 1;
  }

private:
  void expire(double time) {
    if (!std::isfinite(time) || time < 0)
      throw std::runtime_error("ObservedLights: invalid time");
    if (time < previous_time_)
      clear();
    previous_time_ = time;
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const Entry &e) {
                                    return time - e.observed >
                                           static_cast<double>(
                                               e.emitter.lifetime);
                                  }),
                   entries_.end());
  }

public:
  size_t size() const { return entries_.size(); }

  // A fire's or explosion's single merged light, for drawing something at the
  // fire itself (the soft glow, #885).
  struct FireGlow {
    Point position;
    std::array<float, 3> color;
    float light_radius;   // world units
    // The light strength at the explosion-flash gain (fire_gain) for every
    // fire, after the fade. A burning fire's ground light is raised by
    // burning_fire_gain so wrecks light the ground at night; the glow is not,
    // so that split does not change how a fire glows compared with a blast.
    float power;
    std::uint64_t source; // stays the same while the fire burns
  };

  std::vector<Candidate> candidates(double time) {
    size_t first_fire = 0;
    return merged_candidates(time, first_fire);
  }

  std::vector<FireGlow> fire_glows(double time) {
    size_t first_fire = 0;
    const std::vector<Candidate> lights = merged_candidates(time, first_fire);
    std::vector<FireGlow> glows;
    for (size_t index = first_fire; index < lights.size(); ++index) {
      const Light &light = lights[index].light;
      const bool burning_fire = light.start[3] <= burning_fire_max_radius * fire_reach_scale;
      const double glow_power =
          burning_fire ? light.color[3] * (fire_gain / burning_fire_gain) : light.color[3];
      glows.push_back(FireGlow{{light.start[0], light.start[1], light.start[2]},
                               {light.color[0], light.color[1], light.color[2]},
                               light.start[3],
                               static_cast<float>(glow_power),
                               lights[index].source});
    }
    return glows;
  }

private:
  // All lights, with the fires' lights last, from `first_fire` on.
  std::vector<Candidate> merged_candidates(double time, size_t &first_fire) {
    expire(time);
    std::vector<Candidate> out;
    std::vector<FireSprite> fire_sprites;
    for (const Entry &e : entries_) {
      const double fade =
          std::clamp(1.0 - (time - e.observed) / e.emitter.lifetime, 0.0, 1.0);
      // Preserve the reference presentation gain without changing an
      // installed catalog or compounding gain on repeated observations.
      const bool ppc =
          e.emitter.kind == 3 ||
          (e.emitter.kind == 2 && e.emitter.color == Point{.15f, .4f, 1.f});
      const bool fire = e.emitter.kind == fire_kind;
      double kind_gain = 1.0;
      if (ppc)
        kind_gain = 1.25;
      else if (fire)
        kind_gain = e.emitter.radius <= burning_fire_max_radius ? burning_fire_gain : fire_gain;
      else if (e.emitter.kind == impact_kind)
        kind_gain = impact_gain;
      const double power = e.emitter.intensity * kind_gain * fade * fade * e.flame_share;
      if (!std::isfinite(power))
        throw std::runtime_error("ObservedLights: non-finite power");
      if (power <= 0.0001)
        continue;
      if (fire) {
        fire_sprites.push_back(FireSprite{&e, power});
        continue;
      }
      Candidate c;
      c.weapon = true;
      c.source = e.source;
      c.light.start = {e.a[0], e.a[1], e.a[2], e.emitter.radius};
      c.light.end = {e.b[0], e.b[1], e.b[2], e.emitter.kind == 1 ? 1.f : 0.f};
      c.light.color = {e.emitter.color[0], e.emitter.color[1],
                       e.emitter.color[2], static_cast<float>(power)};
      out.push_back(std::move(c));
    }
    first_fire = out.size();
    std::vector<std::vector<std::uint64_t>> sprites_of_fire;
    append_fire_lights(fire_sprites, out, sprites_of_fire);
    assign_fire_identities(first_fire, out, sprites_of_fire);
    return out;
  }

  // How many sprite observations two sorted lists have in common.
  static size_t shared_sprites(const std::vector<std::uint64_t> &a,
                               const std::vector<std::uint64_t> &b) {
    size_t shared = 0;
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
      if (a[i] == b[j]) {
        ++shared;
        ++i;
        ++j;
      } else if (a[i] < b[j]) {
        ++i;
      } else {
        ++j;
      }
    }
    return shared;
  }

  // Gives each fire light the id of the same fire last time, or a new id for a
  // new fire, then remembers this list for next time. The same fire is the
  // earlier fire that shares the most sprites with it. Those claims are settled
  // across all fires at once, largest overlap first, so when a fire splits, the
  // part that keeps most of its sprites keeps its id, not a faint piece that
  // happens to come first. A fire left without a match is matched by place
  // instead, to the nearest unclaimed earlier fire of the same size. Matching by
  // sprites keeps a wide, chained fire's id when its middle moves further than
  // the merge distance (#885 review).
  void assign_fire_identities(size_t first_fire, std::vector<Candidate> &out,
                              std::vector<std::vector<std::uint64_t>> &sprites_of_fire) {
    const size_t fire_count = out.size() - first_fire;
    const size_t no_match = fire_identities_.size();
    std::vector<size_t> match(fire_count, no_match);
    std::vector<bool> taken(fire_identities_.size(), false);

    struct Overlap {
      size_t shared, fire, earlier;
    };
    std::vector<Overlap> overlaps;
    for (size_t fire = 0; fire < fire_count; ++fire) {
      const float radius = out[first_fire + fire].light.start[3];
      for (size_t earlier = 0; earlier < fire_identities_.size(); ++earlier) {
        if (fire_identities_[earlier].radius != radius)
          continue;
        const size_t shared =
            shared_sprites(fire_identities_[earlier].sprites, sprites_of_fire[fire]);
        if (shared > 0)
          overlaps.push_back(Overlap{shared, fire, earlier});
      }
    }
    std::sort(overlaps.begin(), overlaps.end(), [](const Overlap &a, const Overlap &b) {
      if (a.shared != b.shared)
        return a.shared > b.shared;
      if (a.earlier != b.earlier)
        return a.earlier < b.earlier;
      return a.fire < b.fire;
    });
    for (const Overlap &overlap : overlaps) {
      if (match[overlap.fire] != no_match || taken[overlap.earlier])
        continue;
      match[overlap.fire] = overlap.earlier;
      taken[overlap.earlier] = true;
    }

    std::vector<FireIdentity> current;
    for (size_t fire = 0; fire < fire_count; ++fire) {
      Candidate &light = out[first_fire + fire];
      const Point position{light.light.start[0], light.light.start[1], light.light.start[2]};
      const float radius = light.light.start[3];
      if (match[fire] == no_match) {
        const double same_fire_distance =
            static_cast<double>(radius) * fire_merge_radius_fraction;
        double best_distance2 = same_fire_distance * same_fire_distance;
        for (size_t earlier = 0; earlier < fire_identities_.size(); ++earlier) {
          const FireIdentity &candidate = fire_identities_[earlier];
          const double distance2 = squared(candidate.position, position);
          if (!taken[earlier] && candidate.radius == radius && distance2 < best_distance2) {
            match[fire] = earlier;
            best_distance2 = distance2;
          }
        }
        if (match[fire] != no_match)
          taken[match[fire]] = true;
      }
      if (match[fire] != no_match) {
        light.source = fire_identities_[match[fire]].source;
      } else {
        if (next_id_ == std::numeric_limits<std::uint64_t>::max())
          throw std::runtime_error("ObservedLights: source id exhausted");
        light.source = next_id_++;
      }
      current.push_back(
          FireIdentity{position, radius, light.source, std::move(sprites_of_fire[fire])});
    }
    fire_identities_ = std::move(current);
  }

  // Groups fire sprites into fires and adds one light per fire to `out`. Two
  // sprites belong to the same fire when they come from the same catalog entry
  // look (radius and colour, which are catalog constants, so they compare
  // exactly) and are closer than the merge distance; a chain of such sprites is
  // one fire. The grouping does not depend on the order the sprites were seen.
  // `sprites_of_fire` gets each added fire's sprite observations, sorted.
  static void append_fire_lights(const std::vector<FireSprite> &sprites,
                                 std::vector<Candidate> &out,
                                 std::vector<std::vector<std::uint64_t>> &sprites_of_fire) {
    // group[i] points towards the first sprite of sprite i's fire.
    std::vector<size_t> group(sprites.size());
    for (size_t i = 0; i < sprites.size(); ++i)
      group[i] = i;
    const auto find_first = [&group](size_t i) {
      while (group[i] != i)
        i = group[i] = group[group[i]];
      return i;
    };
    for (size_t i = 0; i < sprites.size(); ++i) {
      const Emitter &first = sprites[i].entry->emitter;
      const double merge_distance = static_cast<double>(first.radius) * fire_merge_radius_fraction;
      for (size_t j = i + 1; j < sprites.size(); ++j) {
        const Emitter &second = sprites[j].entry->emitter;
        const bool same_look = first.radius == second.radius && first.color == second.color;
        if (!same_look ||
            squared(sprites[i].entry->a, sprites[j].entry->a) >= merge_distance * merge_distance)
          continue;
        const size_t a = find_first(i), b = find_first(j);
        group[std::max(a, b)] = std::min(a, b);
      }
    }
    // One light per fire: at the strength-weighted middle of its sprites, so
    // it drifts smoothly as sprites fade in and out instead of jumping, with
    // the brightest sprite's strength, because adding them is what made one
    // fire brighter than the sun.
    for (size_t first = 0; first < sprites.size(); ++first) {
      if (find_first(first) != first)
        continue;
      std::array<double, 3> weighted_position_sum{};
      double weight_sum = 0, brightest = 0;
      std::vector<std::uint64_t> observations;
      for (size_t i = first; i < sprites.size(); ++i) {
        if (find_first(i) != first)
          continue;
        const FireSprite &sprite = sprites[i];
        observations.push_back(sprite.entry->source);
        for (size_t axis = 0; axis < 3; ++axis)
          weighted_position_sum[axis] += sprite.entry->a[axis] * sprite.power;
        weight_sum += sprite.power;
        brightest = std::max(brightest, sprite.power);
      }
      const Emitter &look = sprites[first].entry->emitter;
      Candidate c;
      c.weapon = true;
      c.source = 0; // set by assign_fire_identities
      for (size_t axis = 0; axis < 3; ++axis) {
        const float middle = static_cast<float>(weighted_position_sum[axis] / weight_sum);
        c.light.start[axis] = middle;
        c.light.end[axis] = middle; // a point light must have end equal to start
      }
      c.light.start[3] = look.radius * fire_reach_scale;
      c.light.end[3] = 0.f;
      c.light.color = {look.color[0], look.color[1], look.color[2],
                       static_cast<float>(brightest)};
      out.push_back(std::move(c));
      std::sort(observations.begin(), observations.end());
      sprites_of_fire.push_back(std::move(observations));
    }
  }

public:
  // `flame_share` scales a fire sprite's light by how bright its current
  // animation frame is (FlameBrightness, #921); other lights pass 1.
  void observe(const Emitter &e, const std::vector<Point> &points, double time,
               double flame_share = 1.0) {
    const float radius = e.radius, intensity = e.intensity,
                lifetime = e.lifetime;
    if (e.kind < 1 || e.kind > 6 || !(lifetime > 0) ||
        !std::isfinite(lifetime) || !(radius > 0) || !std::isfinite(radius) ||
        !(intensity >= 0) || !std::isfinite(intensity))
      throw std::runtime_error("ObservedLights: invalid emitter");
    for (const float c : e.color)
      if (!(c >= 0) || !std::isfinite(c))
        throw std::runtime_error("ObservedLights: invalid color");
    if (points.empty() || points.size() > 1024)
      throw std::runtime_error("ObservedLights: invalid point count");
    if (!(flame_share >= 0.0 && flame_share <= 1.0))
      throw std::runtime_error("ObservedLights: invalid flame share");
    for (const Point &p : points)
      for (const float v : p)
        if (!std::isfinite(v) || std::fabs(v) > 1e6)
          throw std::runtime_error("ObservedLights: invalid point");
    expire(time);
    Point a{}, b{};
    if (e.kind == 1 && points.size() > 1) {
      // Endpoints of the rendered beam in double; reject overlong beams
      // outright instead of fabricating an endpoint.
      const Point &first = points.front();
      double best = -1;
      for (const Point &p : points) {
        const double d = squared(first, p);
        if (d > best) {
          best = d;
          b = p;
        }
      }
      best = -1;
      for (const Point &p : points) {
        const double d = squared(b, p);
        if (d > best) {
          best = d;
          a = p;
        }
      }
      if (squared(a, b) > 4096.0 * 4096.0)
        return;
      if (b < a)
        std::swap(a, b); // lexicographic order keeps orientation stable
    } else {
      std::array<double, 3> sum{};
      for (const Point &p : points)
        for (size_t i = 0; i < 3; ++i)
          sum[i] += static_cast<double>(p[i]);
      for (size_t i = 0; i < 3; ++i)
        a[i] = static_cast<float>(sum[i] / points.size());
      b = a;
    }
    for (Entry &old : entries_) {
      // Move a matching source: preserve its identity instead of leaving
      // a trail of stationary lights behind it.
      if (old.emitter.kind == e.kind && old.emitter.color == e.color &&
          old.emitter.radius == radius && old.emitter.intensity == intensity &&
          old.emitter.lifetime == lifetime && squared(old.a, a) < dedup2 &&
          squared(old.b, b) < dedup2) {
        old = Entry{e, a, b, time, old.source, flame_share};
        return;
      }
    }
    if (next_id_ == std::numeric_limits<std::uint64_t>::max())
      throw std::runtime_error("ObservedLights: source id exhausted");
    if (entries_.size() >= max_entries) {
      // Deterministic saturation: replace the oldest observation, then
      // the lowest source id on a tie.
      auto victim = entries_.begin();
      for (auto it = entries_.begin(); it != entries_.end(); ++it)
        if (it->observed < victim->observed ||
            (it->observed == victim->observed && it->source < victim->source))
          victim = it;
      *victim = Entry{e, a, b, time, next_id_, flame_share};
    } else {
      entries_.push_back(Entry{e, a, b, time, next_id_, flame_share});
    }
    ++next_id_;
  }
};

} // namespace mw34::effects
