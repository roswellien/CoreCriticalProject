unsigned opaque_world_range() const override {
  return scene_.frontend_canvas ? 0 : bridge_config_.draw_distance;
}
cc::geometry::Mode geometry_mode() const override { return geometry_mode_; }
cc::geometry::Statistics geometry_statistics() const override {
  auto stats = geometry_statistics_;
  if (geometry_mode_ != cc::geometry::Mode::legacy)
    stats.cpu_census = cpu_census_.snapshot();
  return stats;
}
void note_cpu_model_geometry() override {
  (void)note_cpu_model_geometry(cc::geometry::CpuReason::backend_refusal, nullptr, {});
}
uint32_t note_cpu_model_geometry(cc::geometry::CpuReason reason, const char *node_name,
                                 const ::platform::CpuModelIdentity &identity) override {
  ++geometry_statistics_.unsupported_models;
  if (geometry_mode_ == cc::geometry::Mode::legacy)
    return cc::geometry::CpuCensus::kNoNameId;
  return cpu_census_.note_model(reason, group_load_epoch_, identity.node_ptr,
                                identity.node_serial, identity.model_ptr, node_name);
}
cc::geometry::CpuReason last_model_submission_refusal() const noexcept override {
  return last_model_submission_refusal_;
}
std::shared_ptr<const cc::geometry::DetailSlot>
detailed_model_slot(const char *node_name, const float *positions, uint32_t position_count,
                    uint32_t polygon_count, std::uintptr_t node_id) const override {
  if (terrain_detail_.empty())
    return {};
  auto slot = terrain_detail_.find(node_name, positions, position_count, polygon_count, node_id);
  if (slot)
    ++terrain_detail_models_;
  return slot;
}

void measure_native_terrain(const cc::geometry::Resource &source,
                            float near_plane, float far_plane,
                            const std::vector<cc::geometry::Material> &materials,
                            const ::platform::prepared::Matrix &camera,
                            const ::platform::prepared::Matrix &world) {
  for (std::size_t range_index = 0; range_index < source.ranges.size(); ++range_index) {
    const int handle = materials[range_index].texture;
    if (handle < 0)
      continue;
    const auto &texture = textures_.at(handle);
    if (texture.group_load_epoch != group_load_epoch_ || texture.surface_key.hash == 0)
      continue;
    const auto &range = source.ranges[range_index];
    std::size_t polygon_index = range.polygon;
    for (auto index = range.first; index < range.first + range.count; index += 3) {
      if (polygon_index < source.polygon_spans.size() &&
          index == source.polygon_spans[polygon_index].end_index)
        ++polygon_index;
      // Reversed GameZ corners flip fans and odd strips. The alternating
      // triangle order cancels that flip for an even strip.
      const bool even_strip = polygon_index < source.polygon_spans.size() &&
                              source.polygon_spans[polygon_index].even_strip;
      const std::array triangle{source.indices[index],
                                source.indices[index + (even_strip ? 1 : 2)],
                                source.indices[index + (even_strip ? 2 : 1)]};
      // Clip in model space using camera depth. The clipped positions can
      // then be transformed directly with the same world matrix as the draw.
      struct SampleVertex {
        mw34::donor::Vec position{};
        double depth{};
      };
      // Each of the two parallel depth planes can add at most one corner.
      std::array<SampleVertex, 5> polygon{};
      std::size_t count = triangle.size();
      for (std::size_t corner = 0; corner < count; ++corner) {
        const auto &vertex = source.vertices[triangle[corner]];
        const mw34::donor::Vec position{vertex.x, vertex.y, vertex.z};
        polygon[corner] = {position, mw34::donor::point(camera, position)[2]};
      }
      const auto clip = [&](float plane, bool near) {
        if (count == 0)
          return;
        std::array<SampleVertex, 5> clipped{};
        std::size_t clipped_count = 0;
        auto previous = polygon[count - 1];
        for (std::size_t corner = 0; corner < count; ++corner) {
          const auto &current = polygon[corner];
          const bool previous_inside = near ? previous.depth >= plane : previous.depth <= plane;
          const bool current_inside = near ? current.depth >= plane : current.depth <= plane;
          if (previous_inside != current_inside) {
            const double fraction = (plane - previous.depth) / (current.depth - previous.depth);
            const auto edge = mw34::donor::sub(current.position, previous.position);
            clipped[clipped_count++] = {
                mw34::donor::add(previous.position, mw34::donor::scale(edge, fraction)), plane};
          }
          if (current_inside)
            clipped[clipped_count++] = current;
          previous = current;
        }
        polygon = clipped;
        count = clipped_count;
      };
      clip(near_plane, true);
      clip(far_plane, false);
      const auto world_position = [&](std::size_t corner) {
        const auto position = mw34::donor::point(world, polygon[corner].position);
        return std::array{float(position[0]), float(position[1]), float(position[2])};
      };
      for (std::size_t corner = 2; corner < count; ++corner)
        terrain_albedo_.add_triangle(handle, texture.version, world_position(0),
                                     world_position(corner - 1), world_position(corner));
    }
  }
}

cc::geometry::Submission
submit_model_geometry(std::shared_ptr<const cc::geometry::Resource> source,
                      const ::platform::ModelDrawContext &context,
                      const std::vector<cc::geometry::Material> &materials,
                      const cc::geometry::Fog &fog) override {
  VisualFloatScope preserve;
  last_model_submission_refusal_ = cc::geometry::CpuReason::none;
  validate_damage_tint(context);
  const bool detail_on_gpu_models =
      context.draw_only_detail && renderer_ && renderer_->gpu_models();
  if (geometry_mode_ == cc::geometry::Mode::legacy && !detail_on_gpu_models)
    return cc::geometry::Submission::unsupported;
  // Prepared replacements must retain their selected visual until their
  // deformation path joins this same early boundary in the next slice.
  if (prepared_.has_binding(context)) {
    last_model_submission_refusal_ = cc::geometry::CpuReason::prepared_binding_deferred;
    return cc::geometry::Submission::unsupported;
  }
  if (!source || source->ranges.size() != materials.size() ||
      !context.ordinary || context.morphing || context.overlay ||
      context.opacity != 1.f || !context.model_to_world ||
      !context.model_to_camera || !(context.near_z > 0) ||
      !(context.far_z > std::max(context.near_z, context.clip_near))) {
    last_model_submission_refusal_ = cc::geometry::CpuReason::backend_invalid_context;
    return cc::geometry::Submission::unsupported;
  }
  auto admissions = native_geometry_admissions(source, context, materials);
  ensure_extent();
  if (scene_.hud && !scene_.draws.empty()) {
    flush();
    ensure_extent();
  }
  scene_.hud = false;
  auto matrix = [](const float *source) -> ::platform::prepared::Matrix {
    for (unsigned i = 0; i < 12; ++i)
      if (!std::isfinite(source[i]))
        throw std::runtime_error("Nonfinite model transform");
    return {source[0], source[3],  source[6], source[9], source[1], source[4],
            source[7], source[10], source[2], source[5], source[8], source[11],
            0,         0,          0,         1};
  };
  const auto camera = matrix(context.model_to_camera),
             world = matrix(context.model_to_world);
  // Relief needs the camera's place, found by inverting the model's transform.
  // A flattened object has no inverse and no depth to show relief on (#1203).
  if (mw34::sun::is_flattened(camera))
    for (auto &admission : admissions)
      admission.height_binding.reset();
  // Both modern emitters bypass append_draw, so sample the owned native
  // triangles at their common handoff. Fallback draws still measure via TL.
  if (lighting_.enabled && measuring_terrain_albedo())
    measure_native_terrain(*source, std::max(context.near_z, context.clip_near),
                           context.far_z, materials, camera, world);
  const auto headlight_lenses = capture_headlight_lenses(context);
  if (geometry_mode_ == cc::geometry::Mode::cpu_reference) {
    emit_reference_geometry(*source, materials, context, camera, world, fog, admissions, true,
                            headlight_lenses);
    ++geometry_statistics_.submitted_models;
    return cc::geometry::Submission::submitted;
  }
  std::array<float, 4> surface_eye{};
  if (std::any_of(admissions.begin(), admissions.end(),
                  [](const auto &admission) { return bool(admission.height_binding); }))
    surface_eye = native_height_eye(
        mw34::donor::product(world, mw34::donor::inverse(camera)));
  const auto geometry = native_model_geometry(source);
  auto instance = std::make_shared<vk::ModelInstance>();
  instance->geometry = geometry;
  instance->source = source;
  instance->gpu_vertices = true;
  instance->camera = matrix_rows(camera);
  instance->sun_world = matrix_rows(world);
  if (context.world_to_camera) {
    instance->world_to_camera = matrix_rows(matrix(context.world_to_camera));
    instance->has_world_to_camera = true;
  }
  instance->sun_normal = mw34::sun::normal_matrix(world);
  instance->sun_eligible = true;
  instance->geometry_near = context.clip_near;
  instance->geometry_fog0 = {fog.near_range, fog.inverse_range,
                             fog.low_altitude, fog.inverse_altitude};
  instance->geometry_fog1 = {fog.edge_start, fog.edge_inverse_range,
                             fog.enabled ? 1.f : 0.f, 0};
  instance->projection = {
      context.near_z,
      context.fx_near * scene_.width / viewport_[2],
      context.fy_near * scene_.height / viewport_[3],
      (context.cx - viewport_[0]) * scene_.width / viewport_[2] - .5f,
      (context.cy - viewport_[1]) * scene_.height / viewport_[3] - .5f,
      context.far_z};
  // Validate every binding before modifying the ordered scene packet.
  for (const auto &material : materials)
    if (material.texture >= 0)
      (void)textures_.at(std::size_t(material.texture));
  // Surfaces of one colour share their description of the model; it never changes again.
  // The first colour takes the description built above, so most models need no copy.
  if (!materials.empty())
    instance->color = materials.front().color;
  std::shared_ptr<const vk::ModelInstance> material_instance = instance;
  for (std::size_t range_index = 0; range_index < source->ranges.size();
       ++range_index) {
    const auto &range = source->ranges[range_index];
    const auto &material = materials[range_index];
    // Textures first: see DrawInPlace.
    const int texture =
        material.texture < 0 ? -1 : int(bind_texture(material.texture, false));
    const int normal_texture = bind_admitted_normal(admissions[range_index]);
    DrawInPlace in_place(*this);
    vk::Draw &draw = in_place.draw();
    draw.producer_view = producer_view_;
    draw.geometry_debug_normals = geometry_debug_;
    if (material_instance->color != material.color) {
      auto coloured = std::make_shared<vk::ModelInstance>(*instance);
      coloured->color = material.color;
      material_instance = std::move(coloured);
    }
    draw.model = material_instance;
    draw.first = range.first;
    draw.count = range.count;
    draw.texture = texture;
    draw.normal_texture = normal_texture;
    draw.height_binding = std::move(admissions[range_index].height_binding);
    draw.surface_parameters = admissions[range_index].surface_parameters;
    if (draw.height_binding)
      draw.surface_eye = surface_eye;
    draw.static_scenery =
        bridge_config_.temporal_inputs && context.static_scenery && !draw.height_binding &&
        !geometry_debug_ && producer_view_.present &&
        (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
         producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom);
    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // displaces UVs and never writes gl_FragDepth, so rigid native POM shares
    // exact geometric depth and vertex-interpolated object motion. Static POM
    // stays excluded from static camera-only above and may receive honest
    // object identity here when available.
    if (bridge_config_.temporal_inputs && !draw.static_scenery &&
        !geometry_debug_ && context.temporal.valid && producer_view_.present &&
        (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
         producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)) {
      mw34::temporal::ModelObjectKey key{};
      key.view_role =
          producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom ? 1u : 0u;
      key.kind = 1u;
      key.node = reinterpret_cast<std::uintptr_t>(context.node);
      key.node_life = context.temporal.node_life;
      key.node_serial = context.temporal.node_serial;
      key.source_revision = context.temporal.source_revision;
      key.load_epoch = context.temporal.load_epoch;
      key.geometry_key = geometry->key;
      key.geometry_hash = geometry->hash;
      key.model_ptr = context.temporal.model_ptr;
      key.sub_index = std::uint32_t(range_index);
      if (key.has_lifetime_proof()) {
        auto owned_instance = std::make_shared<vk::ModelInstance>(*draw.model);
        owned_instance->temporal_identity =
            std::make_shared<mw34::temporal::ModelObjectKey>(key);
        draw.model = std::move(owned_instance);
      }
    }
    draw.sampler = 3U | unsigned(material.address_u) << 4 |
                   unsigned(material.address_v) << 8;
    draw.key = {0, 5, 6, 1, 7, 1, std::uint8_t(range.two_sided ? 1 : 3), 0};
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    std::copy(fog.color.begin(), fog.color.end(), draw.push.fog);
    draw.push.mode[0] = 2U | (material.texture >= 0 ? 4U : 0U) |
                        (fog.active() && !geometry_debug_ ? 16U : 0U);
    draw.push.mode[1] = material.texture >= 0 ? 4U | (2U << 8) : 2U;
    draw.push.mode[2] = material.texture >= 0 ? 2U | (2U << 8) : 2U;
    if (context.damage_tint_weight > 0.f) {
      draw.push.mode[0] |= 128U;
      draw.push.mode[1] = pack_damage_tint_rgb(context.damage_tint_rgb);
      draw.push.mode[2] = std::bit_cast<std::uint32_t>(context.damage_tint_weight);
      if (material.texture >= 0)
        draw.push.mode[0] |= 512U;
    }
    draw.push.mode[3] = 0x80000000U; // Modern two-sided normal orientation.
    draw.scissor = producer_scissor();
    apply_fixture_observation(draw, capture_fixture_range(*source, context, range, material.texture));
    if ((material.color >> 24) == 255)
      apply_headlight_lens_payload(draw, headlight_lenses);
    if (temporal_dump_diagnostics_enabled()) {
      mw34::temporal::TemporalDrawDiag diag{};
      diag.path = context.temporal.cockpit
                      ? mw34::temporal::TemporalDrawPath::cockpit_original
                      : mw34::temporal::TemporalDrawPath::native_gpu;
      diag.has_producer_reason = true;
      if (draw.static_scenery) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::static_scenery;
      } else if (draw.model && draw.model->temporal_identity) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::eligible_key;
      } else if (geometry_debug_) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::overlay;
      } else if (!producer_view_.present ||
                 (producer_view_.purpose != ::platform::ProducerPurpose::MainWorld &&
                  producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom)) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::wrong_view;
      } else {
        diag.producer_reason = map_temporal_reject_reason(context.temporal.reject_reason);
      }
      diag.model_ptr = context.temporal.model_ptr;
      diag.node_ptr = reinterpret_cast<std::uintptr_t>(context.node);
      diag.geometry_key = geometry->key;
      diag.node_name = mw34::temporal::copy_temporal_diag_name(context.temporal.node_name);
      diag.source_asset = temporal_diag_asset(context.node);
      record_temporal_draw_diag(draw, diag);
    }
    in_place.finish();
  }
  ++geometry_statistics_.submitted_models;
  geometry_statistics_.skipped_vertices += source->source_vertices;
  geometry_statistics_.skipped_polygons += source->source_polygons;
  return cc::geometry::Submission::submitted;
}
