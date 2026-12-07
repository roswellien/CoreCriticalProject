  static bool under_horizon(const zcls::Node *node) {
    std::vector<const zcls::Node *> parents{node};
    std::unordered_set<const zcls::Node *> visited;
    while (!parents.empty()) {
      const auto *parent = parents.back();
      parents.pop_back();
      if (!parent || !visited.insert(parent).second)
        continue;
      if (std::strcmp(parent->name(), "horizon") == 0)
        return true;
      for (int i = 0; i < parent->parent_count(); ++i)
        parents.push_back(parent->parents[i]);
    }
    return false;
  }

  void reset_lens_flare_history() noexcept {
    pending_flare_view_.reset();
    flare_slots_ = {};
    flare_last_time_.reset();
    sun_visible_last_frame_ = false;
    flare_world_drawn_ = false;
  }

  bool lens_flare_sky_enabled() const {
    // Lamps can spawn after mission setup and still need a sky reference.
    return bridge_config_.lens_flare && mission_world_loaded_ && !lab_preview_lighting_;
  }

  void configure_lens_flare_mission(
      bool known_mission, const mw34::campaign::ResolvedMissionLighting &resolved) {
    reset_lens_flare_history();
    bool governed_sun = false;
    for (auto *item = bridge_config_.lens_flare && mission_world_loaded_ ?
             zcls::list_head(zcls::kAllNodes) : nullptr;
         item && !governed_sun; item = item->next) {
      const auto *node = item->node;
      if (!node || !node->model || !node->model->lights ||
          std::strcmp(node->name(), "sunpoly") != 0 || !under_horizon(node))
        continue;
      const auto &model = *node->model;
      for (unsigned i = 0; i < model.count(0x20); ++i) {
        const auto *light = model.lights[i].raw;
        int32_t flares = 0;
        std::memcpy(&flares, light + 0x3c, sizeof(flares));
        if (flares) {
          governed_sun = true;
          break;
        }
      }
    }
    sun_glare_ = bridge_config_.lens_flare && mw34::flare::mission_sun_glare(
        campaign_enabled_ && lighting_.enabled,
        known_mission && resolved.has_profile && resolved.environment, governed_sun,
        resolved.policy.sky_source);
    if (renderer_)
      renderer_->set_lens_flare_sky(lens_flare_sky_enabled());
    MW3_LOG(I, "[LENS_FLARE] sun_glare=%d enabled=%d\n",
            int(sun_glare_), int(bridge_config_.lens_flare));
  }

  void remember_lens_flare_view(const ::platform::ProducerView &view, int32_t first, int32_t end) {
    if (producer_failed_ || !lens_flare_sky_enabled() || !view.present ||
        view.purpose != ::platform::ProducerPurpose::MainWorld)
      return;
    if (!view.canvas_available || view.canvas.width <= 0 || view.canvas.height <= 0)
      return;
    pending_flare_view_ = FlareView{view, first, end};
  }

  void draw_pending_lens_flares() {
    const auto pending = std::exchange(pending_flare_view_, std::nullopt);
    if (!pending || producer_failed_)
      return;
    const auto &[view, first, end] = *pending;
    VisualFloatScope float_scope;
    using namespace mw34::flare;
    const bool frozen = zcls::interp::photo_drawing();
    if (frozen)
      reset_lens_flare_history();
    flare_world_drawn_ = true;
    Frame frame;
    frame.world_view = view.producer_generation;
    if (sun_glare_) {
      const auto sun = mw34::sun::uniform({}, lighting_);
      if (const auto uv = project_sun(sun.direction, view, {1, 1})) {
        const float gain = std::clamp(sun.direction[3] / 1.5f, 0.f, 1.f) * edge_fade(*uv);
        if (gain > 0)
          frame.sources.push_back(
              {*uv, lighting_.color, 0, gain, 0, !sun_visible_last_frame_});
      }
    }

    const bool sun_visible = !frame.sources.empty();
    const auto first_lamp = frame.sources.size();
    std::vector<zrndr::LampIdentity> lamps;
    const auto &flares = zrndr::flares();
    const int32_t source_end = std::min({end, flares.count, zrndr::Flares::kMax});
    for (int32_t i = std::max(0, first); i < source_end && lamps.size() < kLampSlots; ++i) {
      const auto &source = flares.list[i];
      if (!source.lamp.node_life || !source.light ||
          !(source.screen[2] > 0) || !std::isfinite(source.screen[2]))
        continue;
      float scale;
      if (!zrndr::flare_scale(source, view.projection.near_z, scale) || !(scale > 0))
        continue;
      const Point uv = framebuffer_point({source.screen[0], source.screen[1]},
                                        view.canvas, {1, 1});
      if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1))
        continue;
      if (std::find(lamps.begin(), lamps.end(), source.lamp) != lamps.end())
        continue;
      lamps.push_back(source.lamp);
      const auto color = ::platform::rgb565::widen(std::uint16_t(source.color));
      frame.sources.push_back(
          {uv, {color.red / 255.f, color.green / 255.f, color.blue / 255.f},
           source.screen[2], std::min(1.f, scale), 0, true});
    }

    // Fires and explosions glow too (#885). They take the lamp slots the real
    // lamps left free, brightest first, and use the same depth test and fade.
    if (bridge_config_.effect_lights) {
      auto fire_glows = local_observed_.fire_glows(local_time_);
      std::sort(fire_glows.begin(), fire_glows.end(),
                [](const auto &a, const auto &b) {
                  return a.power != b.power ? a.power > b.power : a.source < b.source;
                });
      for (const auto &fire : fire_glows) {
        if (lamps.size() >= kLampSlots)
          break;
        auto source = project_glow({fire.position, fire.color, fire.light_radius, fire.power}, view);
        if (!source)
          continue;
        // Real lamps never have an all-ones model light life, so a fire's
        // identity cannot be mistaken for a lamp's.
        lamps.push_back(zrndr::LampIdentity{fire.source, ~std::uint64_t{0}, 0, 0});
        frame.sources.push_back(*source);
      }
    }

    // Photo camera moves still change occlusion, but frozen draws neither
    // advance the clock nor seed the next live frame's history.
    auto photo_slots = LampSlots{};
    const auto slots = (frozen ? photo_slots : flare_slots_).assign(lamps);
    for (unsigned i = 0; i < lamps.size(); ++i) {
      auto &source = frame.sources[first_lamp + i];
      source.slot = slots[i].index + 1;
      source.reset = slots[i].reset;
    }
    if (frozen) {
      frame.weight = 1;
    } else {
      sun_visible_last_frame_ = sun_visible;
      const double now = benchmark_time_ ? *benchmark_time_ :
          std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      const double seconds = flare_last_time_ && now >= *flare_last_time_
                                 ? now - *flare_last_time_ : 1.0 / 60.0;
      flare_last_time_ = now;
      frame.weight = smoothing_weight(float(seconds));
    }
    if (frame.sources.empty())
      return;

    // Submit all remaining cockpit/transparent work before sampling live depth.
    flush();
    complete_local_light_packets();
    submit_renderer_step(
        [this, frame = std::move(frame)] { renderer_->draw_lens_flares(frame); });
  }
