void emit_reference_geometry(
    const cc::geometry::Resource &resource,
    const std::vector<cc::geometry::Material> &materials,
    const ::platform::ModelDrawContext &context,
    const ::platform::prepared::Matrix &camera,
    const ::platform::prepared::Matrix &world, const cc::geometry::Fog &fog,
    const std::vector<NativeGroundRangeAdmission> &admissions,
    bool native_fixture_source = true,
    const mw34::headlights::LensPayload &headlight_lenses = {}) {
  validate_damage_tint(context);
  const auto normal_matrix = mw34::sun::normal_matrix(camera);
  const auto camera_to_world =
      mw34::donor::product(world, mw34::donor::inverse(camera));
  std::array<float, 4> surface_eye{};
  if (std::any_of(admissions.begin(), admissions.end(),
                  [](const auto &admission) { return bool(admission.height_binding); }))
    surface_eye = native_height_eye(camera_to_world);
  std::vector<cc::geometry::ReferenceVertex> vertices;
  vertices.reserve(resource.vertices.size());
  for (const auto &source : resource.vertices) {
    cc::geometry::ReferenceVertex vertex;
    const float p[]{source.x, source.y, source.z},
        n[]{source.nx, source.ny, source.nz};
    for (unsigned row = 0; row < 3; ++row) {
      vertex.camera[row] = float(camera[row * 4 + 3]);
      for (unsigned axis = 0; axis < 3; ++axis) {
        vertex.camera[row] += float(camera[row * 4 + axis]) * p[axis];
        vertex.normal[row] += normal_matrix[row * 4 + axis] * n[axis];
      }
    }
    vertex.u = source.u;
    vertex.v = source.v;
    if (fog.active()) {
      const float height =
          float(world[4] * p[0] + world[5] * p[1] + world[6] * p[2] + world[7]);
      const float distance = std::hypot(vertex.camera[0], vertex.camera[2]);
      vertex.fog = cc::geometry::fog_factors(fog, distance, height);
    }
    vertices.push_back(vertex);
  }
  auto view = std::make_shared<mw34::sun::Tl>();
  view->camera_world = matrix_rows(camera_to_world);
  view->projection = {context.near_z,
                      context.fx_near * scene_.width / viewport_[2],
                      context.fy_near * scene_.height / viewport_[3],
                      (context.cx - viewport_[0]) * scene_.width / viewport_[2],
                      (context.cy - viewport_[1]) * scene_.height /
                          viewport_[3],
                      context.far_z};
  for (std::size_t range_index = 0; range_index < resource.ranges.size();
       ++range_index) {
    const auto &range = resource.ranges[range_index];
    const auto &material = materials[range_index];
    vk::Draw draw{};
    draw.producer_view = producer_view_;
    draw.main_camera_pass = main_camera_pass_;
    draw.geometry_debug_normals = geometry_debug_;
    draw.first = unsigned(scene_.vertices.size() / sizeof(TLVertex));
    draw.texture =
        material.texture < 0 ? -1 : int(bind_texture(material.texture, false));
    apply_native_geometry_admission(draw, admissions[range_index]);
    if (draw.height_binding)
      draw.surface_eye = surface_eye;
    // Bit 16: mip levels and anisotropic filtering, as in the GPU path this is compared with.
    draw.sampler = 3U | unsigned(material.address_u) << 4 |
                   unsigned(material.address_v) << 8 | 0x10000U;
    // Native flush_transparent draws fractional-opacity polygons without
    // writing depth. Only prepared reference draws reach this with opacity < 1.
    draw.key = {context.opacity < 1.f, 5, 6, 1, 7, context.opacity >= 1.f,
                std::uint8_t(range.two_sided ? 1 : 3), 0};
    draw.sun_tl = view;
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
    draw.push.mode[3] = 0x80000000U;
    draw.scissor = producer_scissor();
    auto normals = std::make_shared<std::vector<std::array<float, 3>>>();
    auto raw_fog = std::make_shared<std::vector<std::array<float, 4>>>();
    for (std::uint32_t triangle = range.first;
         triangle < range.first + range.count; triangle += 3) {
      std::vector<cc::geometry::ReferenceVertex> clipped{
          vertices[resource.indices[triangle]],
          vertices[resource.indices[triangle + 1]],
          vertices[resource.indices[triangle + 2]]};
      clipped = cc::geometry::clip_reference(
          clipped, std::max(context.near_z, context.clip_near), true);
      clipped = cc::geometry::clip_reference(clipped, context.far_z, false);
      for (std::size_t corner = 2; corner < clipped.size(); ++corner) {
        for (std::size_t index : {std::size_t{0}, corner - 1, corner}) {
          const auto &vertex = clipped[index];
          const float visibility = 1.f - cc::geometry::fog_amount(vertex.fog);
          const float depth = context.near_z / vertex.camera[2];
          TLVertex tl{
              vertex.camera[0] * view->projection[1] * depth +
                  view->projection[3],
              vertex.camera[1] * view->projection[2] * depth +
                  view->projection[4],
              depth,
              depth,
              (material.color & 0x00ffffffU) |
                  (std::uint32_t(std::lround(
                       float((material.color >> 24) & 255U) * context.opacity))
                   << 24),
              std::uint32_t(std::clamp(visibility * 255.f, 0.f, 255.f))
                  << 24,
              vertex.u,
              vertex.v};
          const auto *bytes = reinterpret_cast<const unsigned char *>(&tl);
          scene_.vertices.insert(scene_.vertices.end(), bytes,
                                 bytes + sizeof tl);
          normals->push_back(vertex.normal);
          raw_fog->push_back({vertex.fog[0], vertex.fog[1], vertex.fog[2], 1.f});
        }
        ++cpu_clipped_triangles_;
      }
    }
    draw.count = unsigned(normals->size());
    draw.lit_normals = std::move(normals);
    // Every append above uses project == true (this is the CPU-clipped branch), so no vertex can
    // skip its raw fog entry: raw_fog.size() always equals the draw's count.
    draw.raw_fog = std::move(raw_fog);
    if (draw.count) {
      if (native_fixture_source) {
        apply_fixture_observation(draw, capture_fixture_range(resource, context, range,
                                                              material.texture));
        if (context.opacity == 1.f && (material.color >> 24) == 255)
          apply_headlight_lens_payload(draw, headlight_lenses);
      }
      const std::size_t draw_index = scene_.draws.size();
      if (temporal_dump_diagnostics_enabled()) {
        mw34::temporal::TemporalDrawDiag diag{};
        diag.path = context.temporal.cockpit
                        ? mw34::temporal::TemporalDrawPath::cockpit_original
                        : mw34::temporal::TemporalDrawPath::cpu_tl;
        diag.has_producer_reason = true;
        if (context.opacity < 1.f)
          diag.producer_reason = mw34::temporal::TemporalKeyReason::blended;
        else if (draw.height_binding)
          diag.producer_reason = mw34::temporal::TemporalKeyReason::height;
        else if (!producer_view_.present ||
                 (producer_view_.purpose != ::platform::ProducerPurpose::MainWorld &&
                  producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom))
          diag.producer_reason = mw34::temporal::TemporalKeyReason::wrong_view;
        else
          diag.producer_reason = map_temporal_reject_reason(context.temporal.reject_reason);
        diag.model_ptr = context.temporal.model_ptr;
        diag.node_ptr = reinterpret_cast<std::uintptr_t>(context.node);
        diag.geometry_key = resource.identity;
        diag.node_name = mw34::temporal::copy_temporal_diag_name(context.temporal.node_name);
        diag.source_asset = temporal_diag_asset(context.node);
        record_temporal_draw_diag(draw, diag);
      }
      scene_.order.push_back({false, unsigned(draw_index)});
      scene_.draws.push_back(std::move(draw));
    }
  }
}
