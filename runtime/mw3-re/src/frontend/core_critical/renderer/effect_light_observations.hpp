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

  std::vector<Candidate> candidates(double time) {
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
    return out;
  }

private:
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
      // Keep the lowest source id so the light keeps one identity between frames.
      Candidate &merged = out[fire_light.candidate_index];
      merged.source = std::min(merged.source, sprite.source);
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
