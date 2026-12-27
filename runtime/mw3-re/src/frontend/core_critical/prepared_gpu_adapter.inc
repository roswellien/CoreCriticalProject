cc::geometry::Submission
submit_prepared_geometry(const ::platform::ModelDrawContext &context,
                         const cc::geometry::Fog &fog) override {
  VisualFloatScope preserve;
  validate_damage_tint(context);
  if (geometry_mode_ == cc::geometry::Mode::legacy)
    return cc::geometry::Submission::unsupported;
  if (const auto binding = scenery_binding(context)) {
    ensure_geometry_scene();
    emit_gpu_prepared(scenery_placeholder::draw(unsigned(binding->part), context), context, fog);
    note_scenery_draw(binding->slot, binding->part, binding->position);
    ++geometry_statistics_.submitted_models;
    geometry_statistics_.skipped_vertices += context.source_vertices;
    geometry_statistics_.skipped_polygons += context.source_polygons;
    return cc::geometry::Submission::submitted;
  }
  if (!prepared_.has_binding(context))
    return cc::geometry::Submission::unsupported;
  const auto selected = prepared_.draw(
      context, geometry_mode_ != cc::geometry::Mode::cpu_reference, lab_preview_lighting_);
  if (!selected.replace)
    return cc::geometry::Submission::unsupported;
  ensure_geometry_scene();
  for (const auto &draw : selected.batches)
    emit_gpu_prepared(draw, context, fog);
  ++early_prepared_models_;
  ++geometry_statistics_.submitted_models;
  geometry_statistics_.skipped_vertices += context.source_vertices;
  geometry_statistics_.skipped_polygons += context.source_polygons;
  return cc::geometry::Submission::submitted;
}

// Ours (#971): a pack's HD cockpit, drawn at the native cockpit root in place
// of its whole subtree. The scene walk asks once per visible library root.
bool wants_prepared_cockpit(const void *root) const override {
  return geometry_mode_ != cc::geometry::Mode::legacy &&
         prepared_.cockpits().binding_for(static_cast<const zcls::Node *>(root));
}

bool submit_prepared_cockpit(const ::platform::ModelDrawContext &context,
                             const cc::geometry::Fog &fog,
                             const ::platform::CockpitLiveState &live) override {
  // Runs inside the guest scene walk and does host float and double math.
  VisualFloatScope preserve;
  validate_damage_tint(context);
  if (geometry_mode_ == cc::geometry::Mode::legacy)
    return false;
  auto &cockpits = prepared_.cockpits();
  const auto *cockpit = cockpits.binding_for(static_cast<const zcls::Node *>(context.node));
  if (!cockpit)
    return false;
  auto draws = cockpits.draw(*cockpit, context, live);
  if (draws.empty())
    return false;
  // Emission can still throw: a native screen or decal texture freed under
  // video-memory pressure (#496) makes bind_texture refuse it, and a bad
  // transform or projection is refused too. A throw here would escape the
  // scene walk every frame, so it disables the cockpit instead and the
  // native subtree draws this frame. Emission only appends to the scene and
  // counters, so cutting them back to where they were removes every batch
  // this cockpit already emitted; textures it bound stay bound and unused.
  //
  // Producer observations are held back until the emission succeeds, so an
  // observer never sees a row for a batch that was taken back. The scope
  // clears the pointer to the local list however this function is left.
  std::vector<testing::ProducerViewObservation> held_observations;
  struct HeldObservationScope {
    std::vector<testing::ProducerViewObservation> *&slot;
    ~HeldObservationScope() { slot = nullptr; }
  } held_scope{deferred_producer_observations_};
  deferred_producer_observations_ = &held_observations;
  std::optional<EmissionMark> mark;
  try {
    // The pictures first: making one may flush the scene (create_owned_texture
    // does when a slot is still bound), so the mark is taken only after them.
    if (cockpit->damage.empty())
      prepare_cockpit_decal_textures(live);
    else
      for (const auto &[piece, index] : cockpit->damage)
        cockpit_library_texture(damage_library_name(
            cockpit->textures.images.at(cockpit->textures.bindings.at(index)).name));
    for (auto &draw : draws) {
      // Only crack and ding decals draw a native picture with its alpha.
      if (draw.texture_alpha && draw.native_texture >= 0)
        draw.native_texture = cockpit_decal_texture(draw.native_texture, draw.quarter_crack_decal);
      // A damage batch takes the library's full-precision picture of its
      // texture's name, with its alpha and clamped edges, when there is one.
      if (draw.library_texture) {
        const auto picture = cockpit_library_texture(damage_library_name(*draw.library_texture));
        if (picture >= 0) {
          draw.native_texture = picture;
          draw.native_address_u = draw.native_address_v = 3;
          draw.texture_alpha = true;
        }
      }
    }
    ensure_geometry_scene();
    mark = emission_mark();
    for (const auto &draw : draws)
      emit_gpu_prepared(draw, context, fog);
  } catch (const std::exception &error) {
    if (mark)
      rewind_emission(*mark);
    cockpits.disable(*cockpit, error);
    return false;
  }
  deferred_producer_observations_ = nullptr;
  if (producer_observer_)
    for (const auto &observation : held_observations)
      producer_observer_->producer(observation);
  geometry_statistics_.cockpit_batches += draws.size();
  return true;
}

// Ours (#971): the copy of a crack or ding picture a decal draws
// (make_decal_image says how it is made). Its source is the picture as its
// texture library holds it, read again by name at full precision: with an HD
// texture bank installed that is the HD picture with its 8-bit alpha, which
// the game's own upload narrows to ARGB4444. The uploaded pixels are used when
// no library has it or the read is unusable. Made once per picture (and again
// if the uploaded texture changes); nothing else draws these copies, so no
// other texture's filtering or look changes. Only a released picture disables
// the cockpit, exactly as bind_texture refuses it; a copy that can't be made
// falls back to drawing the uploaded picture itself.
struct CockpitDecalTexture {
  std::int32_t handle = -1;
  std::uint64_t source_version = 0, version = 0;
};
std::map<std::pair<std::int32_t, bool>, CockpitDecalTexture> cockpit_decal_textures_;
std::vector<testing::ProducerViewObservation> *deferred_producer_observations_ = nullptr;
testing::DecalPictureReader decal_picture_reader_ = zvid::read_full_precision_texture;

// Ours (#971): the texture libraries' full-precision picture a cockpit damage
// batch draws, by the name its texture names (damage_library_name: an
// installed HD bank's cpit_crack01 with its 8-bit alpha, say), or -1 for the
// batch's own texture. The lookup is case-insensitive across every loaded
// texture library, as the game's own is, so the cache is keyed by the
// lowercased name. Only a picture that carries alpha is used: an opaque
// library texture whose name happens to match keeps the pack's own art. Read
// once per name on the first cockpit frame, area-averaged down to at most
// kDecalImageMaxSize a side, 8-bit. A picture that can't be made is logged
// once and falls back to the batch's own texture.
struct CockpitLibraryTexture {
  std::int32_t handle = -1;
  std::uint64_t version = 0;
};
std::map<std::string, CockpitLibraryTexture> cockpit_library_textures_;

std::int32_t cockpit_library_texture(const std::string &texture_name) {
  std::string name = texture_name;
  std::transform(name.begin(), name.end(), name.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  const auto alive = [&](const CockpitLibraryTexture &copy) {
    return copy.handle >= 0 && std::size_t(copy.handle) < textures_.size() &&
           !textures_[copy.handle].pixels.empty() &&
           textures_[copy.handle].version == copy.version;
  };
  const auto known = cockpit_library_textures_.find(name);
  if (known != cockpit_library_textures_.end()) {
    if (known->second.handle < 0 || alive(known->second))
      return known->second.handle;
  }
  auto &cached = cockpit_library_textures_[name];
  const auto previous = cached;
  cached = {};
  std::vector<std::uint32_t> pixels;
  std::int32_t width = 0, height = 0;
  if (name.empty() || !decal_picture_reader_ ||
      !decal_picture_reader_(name.c_str(), &width, &height, &pixels) || width <= 0 ||
      height <= 0 || pixels.size() != std::size_t(width) * std::size_t(height)) {
    MW3_LOG(I, "Prepared cockpit damage texture %s: no library picture; the batch draws its "
               "own texture\n",
            name.c_str());
    return -1;
  }
  const bool carries_alpha = std::any_of(pixels.begin(), pixels.end(),
                                         [](std::uint32_t pixel) { return pixel >> 24 != 255U; });
  if (!carries_alpha) {
    MW3_LOG(I, "Prepared cockpit damage texture %s: the library picture has no alpha; the "
               "batch draws its own texture\n",
            name.c_str());
    return -1;
  }
  try {
    auto picture = fit_picture(pixels, unsigned(width), unsigned(height), kDecalImageMaxSize);
    cached.handle = create_owned_texture(int(picture.width), int(picture.height),
                                         std::move(picture.pixels), vk::TextureSource::guest,
                                         mw34::texture_staging::Pack16::none);
    cached.version = textures_.at(cached.handle).version;
    MW3_LOG(I, "Prepared cockpit damage texture %s: full-precision library image %dx%d, "
               "drawn %ux%u\n",
            name.c_str(), width, height, textures_.at(cached.handle).width,
            textures_.at(cached.handle).height);
  } catch (const std::exception &error) {
    cached = {};
    MW3_LOG(W, "Prepared cockpit damage texture %s: the library picture %dx%d could not be "
               "made (%s); the batch draws its own texture\n",
            name.c_str(), width, height, error.what());
    return -1;
  }
  // As for decal copies: an old copy still alive (a slot republished by a
  // later path without new pixels) is released at the next scene boundary,
  // never mid-emission (#395).
  if (alive(previous))
    retiring_skin_textures_.push_back(previous.handle);
  return cached.handle;
}

// Mission teardown (reset_scene_resources): the cached copies and misses
// belong to the mission's libraries, so they are freed and forgotten.
void release_cockpit_picture_textures() {
  const auto release = [&](std::int32_t handle, std::uint64_t version) {
    if (handle >= 0 && std::size_t(handle) < textures_.size() &&
        textures_[handle].version == version)
      textures_[handle] = {};
  };
  for (const auto &[name, copy] : cockpit_library_textures_)
    release(copy.handle, copy.version);
  for (const auto &[key, copy] : cockpit_decal_textures_)
    release(copy.handle, copy.version);
  cockpit_library_textures_.clear();
  cockpit_decal_textures_.clear();
}

// Every crack and ding picture the cockpit has is made ready on the first
// cockpit frame (the marks are hidden then), so the library read and the
// resampling do not land on the frame of the first head hit.
void prepare_cockpit_decal_textures(const ::platform::CockpitLiveState &live) {
  for (unsigned slot = 0; slot < 3; ++slot)
    for (const auto &[texture, quarter] :
         {std::pair{live.crack_textures[slot], true}, std::pair{live.ding_textures[slot], false}})
      if (texture.handle >= 0 && std::size_t(texture.handle) < textures_.size() &&
          !textures_[texture.handle].pixels.empty())
        cockpit_decal_texture(texture.handle, quarter);
}

std::int32_t cockpit_decal_texture(std::int32_t source_handle, bool quarter) {
  const auto &source = textures_.at(source_handle);
  if (source.pixels.empty())
    throw std::runtime_error("mw3-re draw references a released texture");
  auto &cached = cockpit_decal_textures_[{source_handle, quarter}];
  // The copy is still ours only while its slot keeps the version we gave it;
  // a slot released and reused by another texture is never written to.
  const bool copy_alive = cached.handle >= 0 &&
                          std::size_t(cached.handle) < textures_.size() &&
                          !textures_[cached.handle].pixels.empty() &&
                          textures_[cached.handle].version == cached.version;
  if (copy_alive && cached.source_version == source.version)
    return cached.handle;
  // A copy that could not be made draws the uploaded picture until it changes.
  if (cached.handle == source_handle && cached.source_version == source.version)
    return source_handle;
  const auto source_version = source.version;
  const std::string name = source.name;
  std::vector<std::uint32_t> library_pixels;
  std::int32_t library_width = 0, library_height = 0;
  const bool from_library =
      !name.empty() && decal_picture_reader_ &&
      decal_picture_reader_(name.c_str(), &library_width, &library_height, &library_pixels) &&
      library_width > 0 && library_height > 0 &&
      library_pixels.size() == std::size_t(library_width) * std::size_t(library_height);
  const auto layout = quarter ? DecalLayout::quarter : DecalLayout::centred;
  // Read through textures_ again: the library read may run game code, and
  // `source` must not be held across it.
  const auto &uploaded = textures_.at(source_handle);
  const int shown_width = from_library ? library_width : int(uploaded.width);
  const int shown_height = from_library ? library_height : int(uploaded.height);
  const auto old_handle = cached.handle;
  try {
    auto image = from_library ? make_decal_image(library_pixels, unsigned(library_width),
                                                 unsigned(library_height), layout)
                              : make_decal_image(uploaded.pixels, uploaded.width,
                                                 uploaded.height, layout);
    MW3_LOG(I, "Prepared cockpit decal picture %s: %s %dx%d, drawn %ux%u%s\n",
            name.empty() ? "(unnamed)" : name.c_str(),
            from_library ? "full-precision library image" : "uploaded pixels", shown_width,
            shown_height, image.width, image.height, quarter ? " as a quarter crack" : "");
    // Smooth alpha stays 8-bit: never narrowed to a 16-bit format.
    cached.handle = create_owned_texture(int(image.width), int(image.height),
                                         std::move(image.pixels), vk::TextureSource::guest,
                                         mw34::texture_staging::Pack16::none);
    cached.version = textures_.at(cached.handle).version;
  } catch (const std::exception &error) {
    MW3_LOG(W, "Prepared cockpit decal picture %s: its copy could not be made (%s); the "
               "uploaded picture is drawn\n",
            name.empty() ? "(unnamed)" : name.c_str(), error.what());
    cached.handle = source_handle;
    cached.version = 0;
  }
  cached.source_version = source_version;
  // A changed picture gets a new slot. The old copy may be bound by draws
  // already in this scene, and releasing or rewriting it now would flush the
  // scene mid-emission (#395), so it is released at the next scene boundary,
  // and only once its replacement exists.
  if (copy_alive && old_handle != cached.handle)
    retiring_skin_textures_.push_back(old_handle);
  return cached.handle;
}

// Where the scene and the prepared-draw counters stood before an emission
// that may have to be taken back (submit_prepared_cockpit).
struct EmissionMark {
  std::size_t draws{}, order{}, vertices{};
  std::uint64_t batches{}, gpu_vertices{}, reference_vertices{}, clipped_triangles{};
};

EmissionMark emission_mark() const {
  return {scene_.draws.size(), scene_.order.size(), scene_.vertices.size(), prepared_batches_,
          gpu_prepared_vertices_, prepared_reference_vertices_, cpu_clipped_triangles_};
}

void rewind_emission(const EmissionMark &mark) {
  // The mark is taken after every step that may flush, so the scene only grew
  // since; the bounds are kept anyway rather than trusted.
  scene_.draws.resize(std::min(scene_.draws.size(), mark.draws));
  scene_.order.resize(std::min(scene_.order.size(), mark.order));
  scene_.vertices.resize(std::min(scene_.vertices.size(), mark.vertices));
  prepared_batches_ = mark.batches;
  gpu_prepared_vertices_ = mark.gpu_vertices;
  prepared_reference_vertices_ = mark.reference_vertices;
  cpu_clipped_triangles_ = mark.clipped_triangles;
}

void ensure_geometry_scene() {
  ensure_extent();
  if (scene_.hud && !scene_.draws.empty()) {
    flush();
    ensure_extent();
  }
  scene_.hud = false;
}

static cc::geometry::Fog prepared_fog() {
  const auto &source = zmod::render_fog();
  cc::geometry::Fog fog;
  fog.enabled = source.on != 0;
  std::copy_n(zmod::render_fog_color(), 3, fog.color.begin());
  fog.near_range = source.near_range;
  fog.inverse_range = source.inv_range;
  fog.low_altitude = source.alt_low;
  fog.inverse_altitude = source.inv_alt;
  const auto edge = zmod::render_fog_edge();
  fog.edge_start = edge.start;
  fog.edge_inverse_range = edge.inverse_range;
  return fog;
}

void emit_gpu_prepared(const PreparedBatchDraw &source,
                       const ::platform::ModelDrawContext &context,
                       const cc::geometry::Fog &fog) {
  validate_damage_tint(context);
  if (!source.deformed.empty() && source.donor_bones.empty())
    throw std::runtime_error(
        "GPU prepared geometry does not admit CPU-deformed vertices");
  if (!(context.near_z > 0) ||
      !(context.far_z > std::max(context.near_z, context.clip_near)))
    throw std::runtime_error(
        "GPU prepared geometry requires valid clip planes");
  for (const auto value :
       {context.fx_near, context.fy_near, context.cx, context.cy,
        context.near_z, context.clip_near, context.far_z})
    if (!std::isfinite(value))
      throw std::runtime_error("Nonfinite prepared projection");
  const auto headlight_lenses = source.source_mesh_sha256.empty()
                                    ? mw34::headlights::LensPayload{}
                                    : capture_headlight_lenses(context, source.source_mesh_sha256);
  const auto geometry = prepared_geometry(*source.batch);
  // Ours (#971): a native texture handle shares the renderer's texture table,
  // so bind_texture serves both. Its batch takes no HD normal map.
  const bool native_texture = source.native_texture >= 0;
  // D3D addressing as the native draw packs it (frame_renderer's draw): 3 is
  // clamp and anything else wraps, so no stray value reaches the next nibble
  // of draw.sampler.
  const unsigned address_u = native_texture && source.native_address_u == 3U ? 3U : 1U;
  const unsigned address_v = native_texture && source.native_address_v == 3U ? 3U : 1U;
  const auto texture = native_texture
                           ? source.native_texture
                           : prepared_texture(*source.texture, source.texture_owner);
  const auto normal = source.normal && lighting_.normals && !native_texture
                          ? prepared_normal(*source.normal, source.normal_owner)
                          : -1;
  const float opacity = context.opacity * source.opacity;
  // Glass and decals blend and skip depth writes, as a fading node does.
  const bool blended = opacity < 1.f || source.texture_alpha;
  const bool damage_tint = context.damage_tint_weight > 0.f;
  const vk::DrawProducer producer =
      source.identity.cockpit ? vk::DrawProducer::cockpit : vk::DrawProducer::unspecified;
  const vk::DrawStableKey stable_key{source.identity.instance, source.identity.generation,
                                     source.identity.batch, source.identity.cockpit};
  if (geometry_mode_ == cc::geometry::Mode::cpu_reference) {
    // This deliberately slow oracle evaluates the same modern fog/material
    // policy and hardware clipping inputs, independently of the GPU stream.
    cc::geometry::Resource reference;
    const auto &vertices = source.cpu_vertices();
    reference.vertices.reserve(vertices.size());
    for (const auto &v : vertices)
      reference.vertices.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]});
    reference.indices.reserve(reference.vertices.size());
    for (std::uint32_t index = 0; index < reference.vertices.size(); ++index)
      reference.indices.push_back(index);
    reference.ranges.push_back(
        {0, std::uint32_t(reference.indices.size()), 0, true, 0});
    cc::geometry::Material material;
    material.texture = texture;
    material.color = source.batch->color;
    if (native_texture) {
      material.address_u = std::uint8_t(address_u);
      material.address_v = std::uint8_t(address_v);
    }
    NativeGroundRangeAdmission admission;
    admission.height_binding = source.height_binding;
    auto batch_context = context;
    batch_context.opacity = opacity;
    const auto first = scene_.draws.size();
    emit_reference_geometry(reference, {material}, batch_context, source.camera,
                            source.world, fog, {admission}, false);
    for (auto index = first; index < scene_.draws.size(); ++index) {
      auto &draw = scene_.draws[index];
      // emit_reference_geometry pushes each draw without merging, so this loop
      // reaches every draw the call added.
      draw.prepared_model = true;
      apply_surface_material(draw, source, lighting_.normals, bridge_config_.parallax_materials,
                             group_load_epoch_, textures_.at(texture).version);
      draw.sampler |= 0x10000U;
      draw.push.mode[3] = 0; // Preserve prepared smooth-normal orientation.
      // Prepared textures are RGB565 and alpha belongs to the source material,
      // so take alpha from the staged diffuse, which already includes node opacity.
      // The reference emitter's tint flag selects texture alpha for native meshes.
      draw.push.mode[0] &= ~512U;
      if (context.damage_tint_weight == 0.f)
        draw.push.mode[2] = 2U;
      // emit_reference_geometry keys only on the node opacity; a decal also
      // blends. Keep the cull byte it chose.
      draw.key = {blended, 5, 6, 1, 7, !blended, draw.key.cull, 0};
      if (source.texture_alpha) {
        if (damage_tint)
          draw.push.mode[0] |= 512U; // Selects texture alpha under a damage tint.
        else
          draw.push.mode[2] = 4U | (2U << 8); // Texture alpha x diffuse alpha.
      }
      // The TL vertex shader makes a textured draw's diffuse white, as the
      // GPU branch's does, so the tint takes the same texture x TFACTOR route.
      // Under a damage tint the shader forces texture x diffuse and the glass
      // tint is dropped on both branches.
      if (source.tint_rgb && !damage_tint) {
        draw.push.mode[1] = 4U | (2U << 8) | (3U << 16);
        for (unsigned channel = 0; channel < 3; ++channel)
          draw.push.factor[channel] =
              float((*source.tint_rgb >> (16 - 8 * channel)) & 255U) / 255.f;
      }
      draw.producer = producer;
      draw.stable_key = stable_key;
      // An unlit draw takes no sun view (vk_scene sun_lit), as on the GPU branch.
      if (source.unlit)
        draw.sun_tl.reset();
      apply_fixture_observation(draw, capture_fixture_prepared(source, texture));
      apply_headlight_lens_payload(draw, headlight_lenses, true);
      if (normal >= 0)
        draw.normal_texture = int(bind_texture(normal, false));
      if (temporal_dump_diagnostics_enabled()) {
        mw34::temporal::TemporalDrawDiag diag{};
        diag.path = (producer == vk::DrawProducer::cockpit || context.temporal.cockpit)
                        ? mw34::temporal::TemporalDrawPath::cockpit_original
                        : mw34::temporal::TemporalDrawPath::cpu_tl;
        diag.has_producer_reason = true;
        diag.producer_reason = blended ? mw34::temporal::TemporalKeyReason::blended
                                       : (draw.height_binding
                                              ? mw34::temporal::TemporalKeyReason::height
                                              : mw34::temporal::TemporalKeyReason::no_lifetime);
        diag.model_ptr = reinterpret_cast<std::uintptr_t>(source.batch);
        diag.node_ptr = reinterpret_cast<std::uintptr_t>(context.node);
        diag.geometry_key = geometry->key;
        diag.node_name = mw34::temporal::copy_temporal_diag_name(context.temporal.node_name);
        diag.source_asset = temporal_diag_asset(context.node);
        record_temporal_draw_diag(draw, diag);
      }
      // emit_reference_geometry pushes without observing; observe here so
      // cpu-reference checks see the same append rows as the GPU branch.
      observe_producer_draw(draw);
    }
    prepared_reference_vertices_ += reference.vertices.size();
  } else {
    auto instance = std::make_shared<vk::ModelInstance>();
    instance->geometry = geometry;
    if (!source.donor_bones.empty()) {
      if (geometry->bone_indices.size() != geometry->vertices.size())
        throw std::runtime_error("Prepared bone index count mismatch");
      for (const auto index : geometry->bone_indices)
        if (index >= source.donor_bones.size())
          throw std::runtime_error("Prepared bone index outside palette");
      instance->skin = prepared_bone_history_.retain(
          reinterpret_cast<std::uintptr_t>(context.node),
          reinterpret_cast<std::uintptr_t>(source.batch), source.donor_bones);
    }
    instance->gpu_vertices = true;
    // A model draw is lit only when it is sun-eligible (vk_scene sun_lit).
    instance->sun_eligible = !source.unlit;
    instance->camera = matrix_rows(source.camera);
    instance->sun_world = matrix_rows(source.world);
    if (const auto *view = context.world_to_camera) {
      for (unsigned i = 0; i < 12; ++i)
        if (!std::isfinite(view[i]))
          throw std::runtime_error("Nonfinite prepared camera transform");
      const ::platform::prepared::Matrix camera{
          view[0], view[3], view[6], view[9], view[1], view[4],
          view[7], view[10], view[2], view[5], view[8], view[11], 0, 0, 0, 1};
      instance->world_to_camera = matrix_rows(camera);
      instance->has_world_to_camera = true;
    }
    instance->sun_normal = mw34::sun::normal_matrix(source.world);
    instance->color = source.tint_rgb ? (*source.tint_rgb & 0x00ffffffU) : source.batch->color;
    instance->geometry_near = context.clip_near;
    instance->geometry_fog0 = {fog.near_range, fog.inverse_range,
                               fog.low_altitude, fog.inverse_altitude};
    // Reuse spare UBO components; push constants and SunLighting size stay unchanged.
    instance->geometry_fog1 = {fog.edge_start, fog.edge_inverse_range,
                               fog.enabled ? 1.f : 0.f, 0};
    instance->projection = {
        context.near_z,
        context.fx_near * scene_.width / viewport_[2],
        context.fy_near * scene_.height / viewport_[3],
        (context.cx - viewport_[0]) * scene_.width / viewport_[2] - .5f,
        (context.cy - viewport_[1]) * scene_.height / viewport_[3] - .5f,
        context.far_z};
    vk::Draw draw{};
    draw.producer_view = producer_view_;
    // Same key as prepare_draw: a fading node blends and skips depth writes.
    draw.key = {blended, 5, 6, 1, 7, !blended, 1, 0};
    // Prepared model draws do not use mode.w for alpha testing.
    draw.push.mode[3] = prepared_opacity_bits(opacity);
    draw.producer = producer;
    draw.stable_key = stable_key;
    apply_surface_material(draw, source, lighting_.normals, bridge_config_.parallax_materials,
                           group_load_epoch_, textures_.at(texture).version);
    using TemporalReject = ::platform::ModelDrawContext::TemporalRejectReason;
    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // displaces UVs and never writes gl_FragDepth, so rigid POM shares exact
    // geometric depth and vertex-interpolated object motion. Skinned POM
    // remains P3b. context.temporal.reject_reason applies unconditionally to
    // all prepared GPU draws (not only POM) so morph-capable, cycling, sky,
    // blended, overlay, and wrong-view metadata cannot be bypassed.
    const bool reject_reason_allowed =
        context.temporal.reject_reason == TemporalReject::None ||
        context.temporal.reject_reason == TemporalReject::NoLifetime;
    const bool height_temporal_allowed =
        !draw.height_binding || (source.donor_bones.empty() && !instance->skin);
    if (bridge_config_.temporal_inputs && !blended && reject_reason_allowed &&
        height_temporal_allowed && !source.temporal_animated_screen && !geometry_debug_ &&
        !context.morphing && !context.overlay && !context.second_pass && producer_view_.present &&
        (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
         producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)) {
      const auto &tid = source.identity.cockpit
                            ? source.identity
                            : (source.temporal_identity.generation ? source.temporal_identity
                                                                   : source.identity);
      const std::uint64_t life =
          tid.generation ? tid.generation : context.temporal.node_life;
      const std::uint32_t serial = context.temporal.node_serial;
      if (life != 0u || serial != 0u) {
        mw34::temporal::ModelObjectKey key{};
        key.view_role =
            producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom ? 1u : 0u;
        key.kind = tid.cockpit ? 3u : 2u;
        key.node = tid.instance ? tid.instance : reinterpret_cast<std::uintptr_t>(context.node);
        key.node_life = life;
        key.node_serial = serial;
        key.source_revision = context.temporal.source_revision;
        key.load_epoch = context.temporal.load_epoch;
        key.geometry_key = geometry->key;
        key.geometry_hash = geometry->hash;
        key.model_ptr = reinterpret_cast<std::uintptr_t>(source.batch);
        key.sub_index = tid.batch;
        const auto skin_ptr = reinterpret_cast<std::uintptr_t>(source.texture);
        const std::uint64_t native_tex_version =
            native_texture ? textures_.at(texture).version : 0ULL;
        key.skin_key =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(context.temporal.prepared_skin))
             << 32) ^
            (static_cast<std::uint64_t>(skin_ptr) * 0x9e3779b97f4a7c15ULL) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(texture)) ^
            (native_tex_version * 0xbf58476d1ce4e5b9ULL);
        if (key.has_lifetime_proof())
          instance->temporal_identity =
              std::make_shared<mw34::temporal::ModelObjectKey>(key);
      }
    }
    draw.model = std::move(instance);
    draw.geometry_debug_normals = geometry_debug_;
    draw.count = unsigned(geometry->vertices.size());
    draw.texture = int(bind_texture(texture, false));
    if (normal >= 0)
      draw.normal_texture = int(bind_texture(normal, false));
    // A native texture keeps the addressing its native polygon used, so a
    // clamped crack picture doesn't bleed its border across the decal.
    draw.sampler = 3U | (address_u << 4) | (address_v << 8) | 0x10000U;
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    std::copy(fog.color.begin(), fog.color.end(), draw.push.fog);
    // Flag 256 tells the shared native-geometry vertex shader that mode.w holds
    // node opacity for this draw rather than a native normal-orientation marker.
    draw.push.mode[0] = 2U | 4U | 256U | (fog.active() && !geometry_debug_ ? 16U : 0U);
    // Texture x diffuse; the vertex shader makes diffuse white when textured,
    // so the colour factor (instance->color) is unused unless a tint selects
    // texture x TFACTOR (argument 3) instead. The lit path takes its albedo
    // from the same operation, and alpha stays the diffuse (opacity) alpha.
    draw.push.mode[1] = source.tint_rgb ? 4U | (2U << 8) | (3U << 16) : 4U | (2U << 8);
    // Diffuse alpha: RGB565 textures carry none of their own. A decal's native
    // texture does, so it modulates texture alpha by the diffuse alpha.
    draw.push.mode[2] = source.texture_alpha ? 4U | (2U << 8) : 2U;
    if (damage_tint) {
      // The shader forces texture x diffuse under a damage tint, so a glass
      // tint is dropped; bit 512 keeps a decal's texture alpha.
      draw.push.mode[0] |= 128U;
      draw.push.mode[1] = pack_damage_tint_rgb(context.damage_tint_rgb);
      draw.push.mode[2] = std::bit_cast<std::uint32_t>(context.damage_tint_weight);
      if (source.texture_alpha)
        draw.push.mode[0] |= 512U;
    }
    draw.scissor = producer_scissor();
    apply_fixture_observation(draw, capture_fixture_prepared(source, texture));
    apply_headlight_lens_payload(draw, headlight_lenses, true);
    const std::size_t draw_index = scene_.draws.size();
    if (temporal_dump_diagnostics_enabled()) {
      mw34::temporal::TemporalDrawDiag diag{};
      if (source.identity.cockpit || context.temporal.cockpit)
        diag.path = mw34::temporal::TemporalDrawPath::cockpit_original;
      else if (!source.donor_bones.empty())
        diag.path = mw34::temporal::TemporalDrawPath::prepared_gpu_skinned;
      else
        diag.path = mw34::temporal::TemporalDrawPath::prepared_gpu_rigid;
      diag.has_producer_reason = true;
      if (draw.model && draw.model->temporal_identity) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::eligible_key;
      } else if (blended || context.temporal.reject_reason == TemporalReject::Blended) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::blended;
      } else if (context.morphing ||
                 context.temporal.reject_reason == TemporalReject::Morphing) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::morphing;
      } else if (source.temporal_animated_screen ||
                 context.temporal.reject_reason == TemporalReject::Cycling) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::cycling;
      } else if (draw.height_binding && !height_temporal_allowed) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::height;
      } else if (context.overlay || context.second_pass || geometry_debug_ ||
                 context.temporal.reject_reason == TemporalReject::Overlay ||
                 context.temporal.reject_reason == TemporalReject::Sky) {
        diag.producer_reason = map_temporal_reject_reason(
            context.temporal.reject_reason == TemporalReject::Sky
                ? TemporalReject::Sky
                : TemporalReject::Overlay);
      } else if (!producer_view_.present ||
                 (producer_view_.purpose != ::platform::ProducerPurpose::MainWorld &&
                  producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom) ||
                 context.temporal.reject_reason == TemporalReject::WrongView) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::wrong_view;
      } else if (!reject_reason_allowed) {
        diag.producer_reason = map_temporal_reject_reason(context.temporal.reject_reason);
      } else {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::no_lifetime;
      }
      diag.model_ptr = reinterpret_cast<std::uintptr_t>(source.batch);
      diag.node_ptr = reinterpret_cast<std::uintptr_t>(context.node);
      diag.geometry_key = geometry->key;
      diag.node_name = mw34::temporal::copy_temporal_diag_name(context.temporal.node_name);
      diag.source_asset = temporal_diag_asset(context.node);
      record_temporal_draw_diag(draw, diag);
    }
    scene_.order.push_back({false, unsigned(draw_index)});
    scene_.draws.push_back(std::move(draw));
    observe_producer_draw(scene_.draws.back());
    gpu_prepared_vertices_ += geometry->vertices.size();
  }
  ++prepared_batches_;
}
