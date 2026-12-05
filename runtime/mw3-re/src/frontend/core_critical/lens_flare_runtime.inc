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

  void configure_lens_flare_mission(
      bool known_mission, const mw34::campaign::ResolvedMissionLighting &resolved) {
    flare_frame_ = {};
    flare_lamps_.clear();
    flare_slots_ = {};
    flare_last_time_.reset();
    sun_visible_last_frame_ = false;
    sun_glare_ = false;
    if (!mission_world_loaded_) {
      if (renderer_)
        renderer_->set_lens_flare_sky(false);
      return;
    }

    bool governed_sun = false;
    for (auto *item = zcls::list_head(zcls::kAllNodes); item; item = item->next) {
      const auto *node = item->node;
      if (!node || !node->model || !node->model->lights)
        continue;
      const auto &model = *node->model;
      std::optional<bool> sky;
      for (unsigned i = 0; i < model.count(0x20); ++i) {
        const auto *light = model.lights[i].raw;
        int32_t flares = 0;
        std::memcpy(&flares, light + 0x3c, sizeof(flares));
        if (!flares)
          continue;
        if (!sky.has_value())
          sky = under_horizon(node);
        if (*sky) {
          governed_sun |= std::strcmp(node->name(), "sunpoly") == 0;
          continue;
        }
        // Each authored model light owns one slot even when nodes share a model.
        const auto id = reinterpret_cast<std::uintptr_t>(light + 0x30);
        if (flare_lamps_.size() < mw34::flare::kLampSlots &&
            std::find(flare_lamps_.begin(), flare_lamps_.end(), id) == flare_lamps_.end())
          flare_lamps_.push_back(id);
      }
    }
    sun_glare_ = bridge_config_.lens_flare && mw34::flare::mission_sun_glare(
        campaign_enabled_ && lighting_.enabled,
        known_mission && resolved.has_profile && resolved.environment, governed_sun,
        resolved.policy.sky_source);
    if (renderer_)
      renderer_->set_lens_flare_sky(sun_glare_ ||
                                    (bridge_config_.lens_flare && !flare_lamps_.empty()));
    MW3_LOG(I, "[LENS_FLARE] sun_glare=%d lamp_sources=%zu enabled=%d\n",
            int(sun_glare_), flare_lamps_.size(), int(bridge_config_.lens_flare));
  }

  void capture_lens_flares(const ::platform::ProducerView &view, int32_t first,
                           int32_t end) {
    if (!bridge_config_.lens_flare || !mission_world_loaded_ || lab_preview_lighting_ ||
        !view.present || view.purpose != ::platform::ProducerPurpose::MainWorld)
      return;
    VisualFloatScope float_scope;
    using namespace mw34::flare;
    flare_frame_.sources.clear();
    flare_frame_.world_view = view.producer_generation;
    flare_slots_.begin_frame();
    if (!view.canvas_available || view.canvas.width <= 0 || view.canvas.height <= 0)
      return;
    if (sun_glare_) {
      const auto sun = mw34::sun::uniform({}, lighting_);
      if (const auto uv = project_sun(sun.direction, view, {1, 1})) {
        const float gain = std::clamp(sun.direction[3] / 1.5f, 0.f, 1.f) * edge_fade(*uv);
        if (gain > 0)
          flare_frame_.sources.push_back(
              {*uv, lighting_.color, 0, gain, 0, !sun_visible_last_frame_});
      }
    }

    const auto &flares = zrndr::flares();
    const int32_t source_end = std::min({end, flares.count, zrndr::Flares::kPickable});
    for (int32_t i = std::max(0, first); i < source_end; ++i) {
      const auto &source = flares.list[i];
      const auto light = std::find(flare_lamps_.begin(), flare_lamps_.end(),
                                  reinterpret_cast<std::uintptr_t>(source.light));
      if (light == flare_lamps_.end() || !(source.screen[2] > 0) ||
          !std::isfinite(source.screen[2]))
        continue;
      float scale;
      if (!zrndr::flare_scale(source, view.projection.near_z, scale) || !(scale > 0))
        continue;
      const Point uv = framebuffer_point({source.screen[0], source.screen[1]},
                                        view.canvas, {1, 1});
      if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1))
        continue;
      const auto slot = unsigned(light - flare_lamps_.begin());
      const auto reset = flare_slots_.touch(slot);
      if (!reset)
        continue;
      const auto color = ::platform::rgb565::widen(std::uint16_t(source.color));
      flare_frame_.sources.push_back(
          {uv, {color.red / 255.f, color.green / 255.f, color.blue / 255.f},
           source.screen[2], std::min(1.f, scale), slot + 1, *reset});
    }
  }

  void submit_lens_flares() {
    // The original flare stage also drains the transparent queue.
    zvid::flush_transparent();
    if (!flare_frame_.world_view)
      return;
    VisualFloatScope float_scope;
    auto frame = std::exchange(flare_frame_, {});
    flare_slots_.finish_frame();
    sun_visible_last_frame_ = !frame.sources.empty() && frame.sources.front().slot == 0;
    const double now = benchmark_time_ ? *benchmark_time_ :
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double seconds = flare_last_time_ && now >= *flare_last_time_
                               ? now - *flare_last_time_ : 1.0 / 60.0;
    flare_last_time_ = now;
    frame.weight = mw34::flare::smoothing_weight(float(seconds));
    if (frame.sources.empty())
      return;

    // Queued world, weather and cockpit draws must have written depth before
    // this job. No game pointers or mutable producer state cross to the worker.
    flush();
    complete_local_light_packets();
    if (worker_)
      worker_->post([this, frame = std::move(frame)] { renderer_->draw_lens_flares(frame); });
    else
      renderer_->draw_lens_flares(frame);
  }
