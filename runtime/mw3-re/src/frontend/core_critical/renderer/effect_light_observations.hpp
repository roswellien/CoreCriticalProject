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
  };
  static constexpr size_t max_entries = 256;
  static constexpr double dedup2 = 0.75 * 0.75;
  // Emitter kind 6 is a fire or explosion sprite (fire_f*, nuke* in the
  // catalog). The catalog gives fire a strength of 2.5 and explosions 4, while
  // direct sunlight is about 0.85 to 1.35, so a fire outshone the sun (#882).
  // This gain brings a steady fire to 0.75, clearly below sunlight, and an
  // explosion flash to 1.2, about as bright as the sun. It is applied here so
  // installed catalogs keep working without being rebuilt.
  static constexpr unsigned fire_kind = 6;
  static constexpr double fire_gain = 0.3;
  // One fire is drawn as several sprites a few world units apart. Sprites
  // closer together than this fraction of their light radius count as the same
  // fire and share one light, so their strengths no longer add up.
  static constexpr double fire_merge_radius_fraction = 0.5;

  // One light standing in for every sprite of the same fire.
  struct FireLight {
    size_t candidate_index; // where its Candidate sits in the output list
    Point anchor;           // first sprite's position; later sprites join by distance to it
    std::array<double, 3> weighted_position_sum;
    double weight_sum;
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
    float power;          // light strength after the fire gain and fade
    std::uint64_t source; // stays the same while the fire burns
  };

  std::vector<Candidate> candidates(double time) {
    std::vector<size_t> fire_candidate_indices;
    return merged_candidates(time, fire_candidate_indices);
  }

  std::vector<FireGlow> fire_glows(double time) {
    std::vector<size_t> fire_candidate_indices;
    const std::vector<Candidate> lights = merged_candidates(time, fire_candidate_indices);
    std::vector<FireGlow> glows;
    glows.reserve(fire_candidate_indices.size());
    for (const size_t index : fire_candidate_indices) {
      const Light &light = lights[index].light;
      glows.push_back(FireGlow{{light.start[0], light.start[1], light.start[2]},
                               {light.color[0], light.color[1], light.color[2]},
                               light.start[3],
                               light.color[3],
                               lights[index].source});
    }
    return glows;
  }

private:
  std::vector<Candidate> merged_candidates(double time,
                                           std::vector<size_t> &fire_candidate_indices) {
    expire(time);
    std::vector<Candidate> out;
    std::vector<FireLight> fire_lights;
    for (const Entry &e : entries_) {
      const double fade =
          std::clamp(1.0 - (time - e.observed) / e.emitter.lifetime, 0.0, 1.0);
      // Preserve the reference presentation gain without changing an
      // installed catalog or compounding gain on repeated observations.
      const bool ppc =
          e.emitter.kind == 3 ||
          (e.emitter.kind == 2 && e.emitter.color == Point{.15f, .4f, 1.f});
      const bool fire = e.emitter.kind == fire_kind;
      const double kind_gain = ppc ? 1.25 : (fire ? fire_gain : 1.0);
      const double power = e.emitter.intensity * kind_gain * fade * fade;
      if (!std::isfinite(power))
        throw std::runtime_error("ObservedLights: non-finite power");
      if (power <= 0.0001)
        continue;
      if (fire && join_fire_light(e, power, fire_lights, out))
        continue;
      Candidate c;
      c.weapon = true;
      c.source = e.source;
      c.light.start = {e.a[0], e.a[1], e.a[2], e.emitter.radius};
      c.light.end = {e.b[0], e.b[1], e.b[2], e.emitter.kind == 1 ? 1.f : 0.f};
      c.light.color = {e.emitter.color[0], e.emitter.color[1],
                       e.emitter.color[2], static_cast<float>(power)};
      if (fire) {
        fire_lights.push_back(FireLight{out.size(),
                                        e.a,
                                        {e.a[0] * power, e.a[1] * power, e.a[2] * power},
                                        power});
      }
      out.push_back(std::move(c));
    }
    fire_candidate_indices.clear();
    for (const FireLight &fire_light : fire_lights)
      fire_candidate_indices.push_back(fire_light.candidate_index);
    assign_fire_identities(fire_candidate_indices, out);
    return out;
  }

  // Gives each fire light the id of the fire that was at the same place last
  // time, or a new id for a new fire, then remembers this list for next time.
  void assign_fire_identities(const std::vector<size_t> &fire_candidate_indices,
                              std::vector<Candidate> &out) {
    std::vector<FireIdentity> current;
    std::vector<bool> taken(fire_identities_.size(), false);
    for (const size_t index : fire_candidate_indices) {
      Candidate &fire = out[index];
      const Point position{fire.light.start[0], fire.light.start[1], fire.light.start[2]};
      const float radius = fire.light.start[3];
      const double same_fire_distance =
          static_cast<double>(radius) * fire_merge_radius_fraction;
      // The nearest earlier fire of the same size that no other light has claimed.
      size_t best = fire_identities_.size();
      double best_distance2 = same_fire_distance * same_fire_distance;
      for (size_t i = 0; i < fire_identities_.size(); ++i) {
        const FireIdentity &earlier = fire_identities_[i];
        const double distance2 = squared(earlier.position, position);
        if (!taken[i] && earlier.radius == radius && distance2 < best_distance2) {
          best = i;
          best_distance2 = distance2;
        }
      }
      if (best < fire_identities_.size()) {
        taken[best] = true;
        fire.source = fire_identities_[best].source;
      } else {
        if (next_id_ == std::numeric_limits<std::uint64_t>::max())
          throw std::runtime_error("ObservedLights: source id exhausted");
        fire.source = next_id_++;
      }
      current.push_back(FireIdentity{position, radius, fire.source});
    }
    fire_identities_ = std::move(current);
  }

  // Adds a fire sprite to a fire light that is already in `out`, if one of the
  // same colour and radius is close enough. Returns false when the sprite is
  // the first of a new fire and needs its own light.
  static bool join_fire_light(const Entry &sprite, double power,
                              std::vector<FireLight> &fire_lights,
                              std::vector<Candidate> &out) {
    const double merge_distance =
        static_cast<double>(sprite.emitter.radius) * fire_merge_radius_fraction;
    for (FireLight &fire_light : fire_lights) {
      Light &light = out[fire_light.candidate_index].light;
      const bool same_look = light.start[3] == sprite.emitter.radius &&
                             light.color[0] == sprite.emitter.color[0] &&
                             light.color[1] == sprite.emitter.color[1] &&
                             light.color[2] == sprite.emitter.color[2];
      if (!same_look ||
          squared(fire_light.anchor, sprite.a) >= merge_distance * merge_distance)
        continue;
      // The light sits at the strength-weighted middle of its sprites, so it
      // drifts smoothly as sprites fade in and out instead of jumping.
      fire_light.weight_sum += power;
      for (size_t axis = 0; axis < 3; ++axis) {
        fire_light.weighted_position_sum[axis] += sprite.a[axis] * power;
        const float middle =
            static_cast<float>(fire_light.weighted_position_sum[axis] / fire_light.weight_sum);
        light.start[axis] = middle;
        light.end[axis] = middle; // a point light must have end equal to start
      }
      // The brightest sprite sets the strength; adding them is what made one
      // fire brighter than the sun.
      light.color[3] = std::max(light.color[3], static_cast<float>(power));
      return true;
    }
    return false;
  }

public:
  void observe(const Emitter &e, const std::vector<Point> &points,
               double time) {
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
        old = Entry{e, a, b, time, old.source};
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
      *victim = Entry{e, a, b, time, next_id_};
    } else {
      entries_.push_back(Entry{e, a, b, time, next_id_});
    }
    ++next_id_;
  }
};

} // namespace mw34::effects
