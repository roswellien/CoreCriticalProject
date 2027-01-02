bool compute_native_alpha(std::vector<std::uint32_t> &words) override {
    drain();
    return renderer_->compute_native_alpha(words);
}
struct NativeTransparentPacket final : ::platform::DeferredModelGeometry {
    vk::Draw draw;
    std::shared_ptr<const SortedTextureSnapshot> texture, normal;
    std::array<float, 4> projection_plane{};
};
bool supports_sorted_model_geometry() const noexcept override {
    return (geometry_mode_ == cc::geometry::Mode::partial ||
            geometry_mode_ == cc::geometry::Mode::gpu) && renderer_->native_alpha_ready();
}
bool supports_native_alpha() const noexcept override {
    return supports_sorted_model_geometry() && renderer_->native_alpha_ready();
}
std::unordered_set<const vk::NativeAlphaOutput *> producer_alpha_outputs_;
std::uint64_t producer_alpha_packet_bytes_{}, producer_alpha_table_bytes_{};
void draw_deferred_model_geometry(
    std::shared_ptr<const ::platform::DeferredModelGeometry> packet) override {
    const auto owned = std::dynamic_pointer_cast<const NativeTransparentPacket>(packet);
    if (!owned)
        throw std::runtime_error("Invalid deferred model packet");
    require_producer_live();
    validate_producer_view(owned->draw.producer_view);
    ensure_extent();
    if (scene_.hud && !scene_.draws.empty()) {
        flush();
        ensure_extent();
    }
    scene_.hud = false;
    const auto conflicts_with_scene = [&](const auto &texture) {
        return texture && std::any_of(scene_.textures.begin(), scene_.textures.end(),
            [&](const auto &bound) {
                return bound.key == texture->key &&
                       (bound.hash != texture->hash || bound.width != texture->width ||
                        bound.height != texture->height || bound.format != texture->format ||
                        bound.pack16 != texture->pack16);
            });
    };
    if (conflicts_with_scene(owned->texture) || conflicts_with_scene(owned->normal)) {
        // GPU images are keyed by logical handle, not by the retained CPU version.
        // Submit earlier draws before another version can replace that image.
        flush();
        ensure_extent();
        scene_.hud = false;
    }
    if (owned->draw.native_alpha &&
        !producer_alpha_outputs_.count(owned->draw.native_alpha.get())) {
        namespace abi = cc::geometry::alpha;
        const auto &input = owned->draw.native_alpha->input;
        const auto packet_bytes = std::uint64_t(abi::packet_words(input)) * 4;
        const auto table_bytes = std::uint64_t(input[abi::polygons]) * 8;
        if (!renderer_->native_alpha_batch_fits(producer_alpha_packet_bytes_ + packet_bytes,
                                               producer_alpha_table_bytes_ + table_bytes)) {
            // A whole model fits by preflight. Split an oversized scene before
            // appending its next model, preserving the native queue's order.
            flush();
            ensure_extent();
            scene_.hud = false;
            if (!renderer_->native_alpha_batch_fits(packet_bytes, table_bytes))
                throw std::logic_error("Native alpha output exceeds its preflighted limit");
        }
    }
    const auto is_current_texture = [&](const auto &texture) {
        if (!texture)
            return true;
        if (!texture->key || (texture->key - 1) / 2 >= textures_.size())
            return false;
        const auto &current = textures_[(texture->key - 1) / 2];
        return current.has_content() && current.version == texture->hash &&
               current.width == texture->width && current.height == texture->height;
    };
    const bool retained_old_version =
        !is_current_texture(owned->texture) || !is_current_texture(owned->normal);
    auto draw = owned->draw;
    // Scene slots, output extent and scissor may change before a native flush.
    // Reproject from owned canonical values using the same producer canvas as TL.
    auto viewport = viewport_;
    if (producer_view_.present && producer_view_.canvas_available) {
        const auto &canvas = producer_view_.canvas;
        viewport = {canvas.x, canvas.y, canvas.width, canvas.height};
    }
    if (!draw.native_alpha) {
        auto model = std::make_shared<vk::ModelInstance>(*draw.model);
        model->projection[1] = owned->projection_plane[0] * scene_.width / viewport[2];
        model->projection[2] = owned->projection_plane[1] * scene_.height / viewport[3];
        model->projection[3] =
            (owned->projection_plane[2] - viewport[0]) * scene_.width / viewport[2] - .5f;
        model->projection[4] =
            (owned->projection_plane[3] - viewport[1]) * scene_.height / viewport[3] - .5f;
        draw.model = std::move(model);
    }
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    if (draw.native_alpha) {
        // The native queue reads fog state at emission, after intervening
        // producers have sent their device colour. Do not freeze source fog.
        std::copy(fog_.begin(), fog_.end(), draw.push.fog);
        draw.push.mode[0] &= ~16u;
        if (zvid::draw_state().fog)
            draw.push.mode[0] |= 16u;
    }
    draw.scissor = producer_scissor();
    const auto bind_owned = [&](const auto &texture) {
        if (!texture)
            return -1;
        // A current texture is then bound like any other: changing it flushes this
        // scene first, so a later draw cannot add its new version here.
        const auto remember = [&](int slot) {
            if (is_current_texture(texture)) {
                auto &entry = textures_[(texture->key - 1) / 2];
                const bool sharp = (texture->key - 1) % 2 != 0;
                (sharp ? entry.sharp_index : entry.scene_index) = unsigned(slot);
            }
            return slot;
        };
        const auto found = std::find_if(
            scene_.textures.begin(), scene_.textures.end(), [&](const auto &candidate) {
                return candidate.key == texture->key && candidate.hash == texture->hash &&
                       candidate.width == texture->width && candidate.height == texture->height;
            });
        if (found != scene_.textures.end())
            return remember(int(found - scene_.textures.begin()));
        const auto slot = int(scene_.textures.size());
        auto binding = static_cast<const vk::TextureRef &>(*texture);
        binding.pixels32 = texture->kept.expand();
        scene_.textures.push_back(std::move(binding));
        return remember(slot);
    };
    draw.texture = bind_owned(owned->texture);
    draw.normal_texture = bind_owned(owned->normal);
    scene_.order.push_back({false, unsigned(scene_.draws.size())});
    add_draw(std::move(draw));
    if (owned->draw.native_alpha &&
        producer_alpha_outputs_.insert(owned->draw.native_alpha.get()).second) {
        namespace abi = cc::geometry::alpha;
        producer_alpha_packet_bytes_ += abi::packet_words(owned->draw.native_alpha->input) * 4;
        producer_alpha_table_bytes_ +=
            std::uint64_t(owned->draw.native_alpha->input[abi::polygons]) * 8;
    }
    ++geometry_statistics_.transparent_gpu_pieces;
    if (retained_old_version) {
        // A later ordinary bind of the updated/reused handle must start afresh too.
        flush();
        ensure_extent();
    }
}

unsigned opaque_world_range() const override {
  return scene_.frontend_canvas ? 0 : bridge_config_.draw_distance;
}
cc::geometry::Mode geometry_mode() const override { return geometry_mode_; }
cc::geometry::Statistics geometry_statistics() const override {
  auto stats = geometry_statistics_;
  const auto alpha = renderer_->native_alpha_counters();
  stats.alpha_fence_waits = alpha[0];
  stats.alpha_host_readbacks = alpha[1];
  stats.alpha_models = alpha[2];
  stats.alpha_batches = alpha[3];
  stats.alpha_scenes = alpha[4];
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
      if (materials[range_index].transparent)
          continue;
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
                  const bool previous_inside =
                      near ? previous.depth >= plane : previous.depth <= plane;
                  const bool current_inside =
                      near ? current.depth >= plane : current.depth <= plane;
                  if (previous_inside != current_inside) {
                      const double fraction =
                          (plane - previous.depth) / (current.depth - previous.depth);
                      const auto edge = mw34::donor::sub(current.position, previous.position);
                      clipped[clipped_count++] = {
                          mw34::donor::add(previous.position, mw34::donor::scale(edge, fraction)),
                          plane};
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

cc::geometry::CpuReason model_geometry_refusal(
    const std::shared_ptr<const cc::geometry::Resource> &source,
    const ::platform::ModelDrawContext &context,
    const std::vector<cc::geometry::Material> &materials) {
  using Reason = cc::geometry::CpuReason;
  if (prepared_.has_binding(context))
    return Reason::prepared_binding_deferred;
  if (!source || source->ranges.size() != materials.size() || !context.ordinary ||
      context.morphing || context.overlay || context.opacity != 1.f ||
      !context.model_to_world || !context.model_to_camera || !(context.near_z > 0) ||
      !(context.far_z > std::max(context.near_z, context.clip_near)))
    return Reason::backend_invalid_context;
  if (context.native_alpha_words) {
    if (viewport_[2] <= 0 || viewport_[3] <= 0 ||
        (producer_view_.canvas_available &&
         (producer_view_.canvas.width <= 0 || producer_view_.canvas.height <= 0)))
      return Reason::backend_invalid_context;
    for (const auto *matrix : {context.model_to_world, context.model_to_camera})
      for (unsigned i = 0; i < 12; ++i)
        if (!std::isfinite(matrix[i]))
          throw std::runtime_error("Nonfinite model transform");
    namespace abi = cc::geometry::alpha;
    const auto &words = *context.native_alpha_words;
    if (!renderer_->native_alpha_batch_fits(abi::packet_words(words) * 4,
                                           std::uint64_t(source->source_polygons) * 8))
      return Reason::transparent_clip_capacity;
  }
  const bool sorted = context.has_sorted_materials
      ? *context.has_sorted_materials
      : std::any_of(materials.begin(), materials.end(),
                    [](const auto &material) { return material.transparent; });
  if (sorted) {
    if (!supports_sorted_model_geometry() || !context.transparent_pieces)
      return Reason::backend_invalid_context;
    for (const auto &piece : *context.transparent_pieces)
      if (piece.native_colour_clip && !context.native_alpha_words)
        return Reason::transparent_native_colour_clip;
    if (!zvid::can_queue_model_pieces(*context.transparent_pieces))
      return Reason::transparent_queue_capacity;
  }
  if (context.native_alpha_words)
    for (const auto &material : materials)
      if (material.texture >= 0)
        (void)textures_.at(std::size_t(material.texture));
  return Reason::none;
}
cc::geometry::CpuReason preflight_model_geometry(
    std::shared_ptr<const cc::geometry::Resource> source,
    const ::platform::ModelDrawContext &context,
    const std::vector<cc::geometry::Material> &materials) override {
  VisualFloatScope preserve;
  validate_damage_tint(context);
  return model_geometry_refusal(source, context, materials);
}

cc::geometry::Submission
submit_model_geometry(std::shared_ptr<const cc::geometry::Resource> source,
                      const ::platform::ModelDrawContext &context,
                      const std::vector<cc::geometry::Material> &materials,
                      const cc::geometry::Fog &fog) override {
  cc::geometry::alpha::profile::Scope alpha_emit_profile(
      cc::geometry::alpha::profile::emit, context.native_alpha_words != nullptr);
  VisualFloatScope preserve;
  last_model_submission_refusal_ = cc::geometry::CpuReason::none;
  validate_damage_tint(context);
  const bool detail_on_gpu_models =
      context.draw_only_detail && renderer_ && renderer_->gpu_models();
  if (geometry_mode_ == cc::geometry::Mode::legacy && !detail_on_gpu_models)
    return cc::geometry::Submission::unsupported;
  last_model_submission_refusal_ = model_geometry_refusal(source, context, materials);
  if (last_model_submission_refusal_ != cc::geometry::CpuReason::none)
    return cc::geometry::Submission::unsupported;
  const bool sorted = context.has_sorted_materials
      ? *context.has_sorted_materials
      : std::any_of(materials.begin(), materials.end(),
                    [](const auto &material) { return material.transparent; });
  struct SortedModelStaging {
      std::vector<::platform::QueuedModelGeometry> queued;
      std::vector<vk::Draw> immediate;
      std::map<int, std::shared_ptr<const SortedTextureSnapshot>> owned_textures;
  };
  // MSVC's empty map owns a heap sentinel. Opaque models must not construct it.
  std::optional<SortedModelStaging> staging;
  if (sorted) {
      staging.emplace();
      auto &queued = staging->queued;
      queued.reserve(context.transparent_pieces->size());
      for (const auto &piece : *context.transparent_pieces) {
          const auto found =
              std::find_if(source->ranges.begin(), source->ranges.end(),
                           [&](const auto &range) { return range.polygon == piece.polygon; });
          if (found == source->ranges.end() ||
              !materials[found - source->ranges.begin()].transparent ||
              piece.first < found->first || piece.first > found->first + found->count ||
              piece.count > found->first + found->count - piece.first || !piece.count ||
              piece.count % 3)
              throw std::runtime_error("Invalid transparent GPU range");
          queued.push_back({piece.key, piece.vertices, {}});
      }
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
  const auto own_texture = [&](int slot) -> std::shared_ptr<const SortedTextureSnapshot> {
      if (slot < 0)
          return {};
      auto &owned = staging->owned_textures[slot];
      if (!owned) {
          const auto &binding = scene_.textures.at(slot);
          auto &entry = textures_.at((binding.key - 1) / 2);
          owned = entry.sorted_model_pixels;
          if (!owned || owned->hash != binding.hash || owned->key != binding.key) {
              cc::geometry::alpha::profile::Scope snapshot_profile(
                  cc::geometry::alpha::profile::texture_snapshot);
              // A Scene binding may omit an already-uploaded payload. Share one
              // complete immutable version across frames and queued pieces.
              // Construct it once rather than copying a Scene payload first.
              auto copy = std::make_shared<SortedTextureSnapshot>();
              static_cast<vk::TextureRef &>(*copy) = vk::TextureRef{
                  binding.key, binding.hash, binding.width, binding.height, binding.format,
                  binding.pixels, {}, binding.source, binding.pack16};
              // Copy the compact source directly whenever it is retained. A world
              // normal's upload path consumes its copy, so it is never an accessor.
              if (!entry.pixels.empty()) {
                  copy->kept = entry.pixels;
              } else if (!binding.pixels32.empty()) {
                  copy->kept.store(binding.pixels32.data(), binding.pixels32.size(), binding.pack16);
              } else if (entry.prepared_image) {
                  copy->kept.store(image_pixels(*entry.prepared_image), binding.pack16);
              } else if (entry.prepared_normal) {
                  const auto &pixels = entry.prepared_normal->pixels;
                  copy->kept.store(pixels.data(), pixels.size(), binding.pack16);
              } else if (entry.world_normal >= 0) {
                  const auto &pixels = surface_normal_image(entry.world_normal).pixels32;
                  copy->kept.store(pixels.data(), pixels.size(), binding.pack16);
              }
              if (binding.format == vk::TexFormat::rgba8888 &&
                  copy->kept.size() != std::size_t(binding.width) * binding.height)
                  throw std::runtime_error("Sorted texture snapshot has no complete source");
              copy->account(sorted_texture_memory_);
              ++geometry_statistics_.transparent_texture_snapshots;
              owned = std::move(copy);
              entry.sorted_model_pixels = owned;
          }
      }
      return owned;
  };
  std::shared_ptr<const vk::NativeAlphaOutput> native_alpha;
  if (context.native_alpha_words) {
      if ((*context.native_alpha_words)[cc::geometry::alpha::native_inputs] != 1)
          throw std::invalid_argument("Native alpha production input lacks its CPU prelude");
      native_alpha = vk::Renderer::queue_native_alpha_output(std::move(*context.native_alpha_words));
  }
  const auto stage_or_append_draw = [&](vk::Draw &&draw) {
      if (staging) {
          staging->immediate.push_back(std::move(draw));
          ++geometry_statistics_.staged_model_draws;
      } else {
          scene_.order.push_back({false, unsigned(scene_.draws.size())});
          add_draw(std::move(draw));
          ++geometry_statistics_.direct_model_draws;
      }
  };
  // Surfaces of one colour share their description of the model; it never changes again.
  // The first colour takes the description built above, so most models need no copy.
  if (!materials.empty()) {
    instance->color = materials.front().color;
    instance->sun_eligible = !materials.front().transparent;
  }
  std::shared_ptr<const vk::ModelInstance> material_instance = instance;
  for (std::size_t range_index = 0; range_index < source->ranges.size();
       ++range_index) {
    const auto &range = source->ranges[range_index];
    const auto &material = materials[range_index];
    vk::Draw draw{};
    draw.producer_view = producer_view_;
    draw.geometry_debug_normals = geometry_debug_;
    if (material_instance->color != material.color ||
        material_instance->sun_eligible == material.transparent) {
        auto coloured = std::make_shared<vk::ModelInstance>(*instance);
        coloured->color = material.color;
        coloured->sun_eligible = !material.transparent;
        material_instance = std::move(coloured);
    }
    draw.model = material_instance;
    draw.first = range.first;
    draw.count = range.count;
    draw.texture =
        material.texture < 0 ? -1 : int(bind_texture(material.texture, false));
    draw.normal_texture = bind_admitted_normal(admissions[range_index]);
    draw.height_binding = std::move(admissions[range_index].height_binding);
    draw.surface_parameters = admissions[range_index].surface_parameters;
    if (draw.height_binding)
      draw.surface_eye = surface_eye;
    draw.static_scenery = bridge_config_.temporal_inputs && !material.transparent &&
                          context.static_scenery && !draw.height_binding && !geometry_debug_ &&
                          producer_view_.present &&
                          (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
                           producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom);
    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // displaces UVs and never writes gl_FragDepth, so rigid native POM shares
    // exact geometric depth and vertex-interpolated object motion. Static POM
    // stays excluded from static camera-only above and may receive honest
    // object identity here when available.
    if (bridge_config_.temporal_inputs && !material.transparent && !draw.static_scenery &&
        !geometry_debug_ && context.temporal.valid && producer_view_.present &&
        (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
         producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)) {
        mw34::temporal::ModelObjectKey key{};
        key.view_role = producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom ? 1u : 0u;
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
    // Bit 16 asks for the player's texture filtering and the smaller texture copies
    // (Renderer::sampler). Without it distant ground is read at full size and flickers.
    draw.sampler = 3U | unsigned(material.address_u) << 4 |
                   unsigned(material.address_v) << 8 | 0x10000U;
    draw.key = {
        std::uint8_t(material.transparent),    5, 6, 1, 7, std::uint8_t(!material.transparent),
        std::uint8_t(range.two_sided ? 1 : 3), 0};
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    std::copy(fog.color.begin(), fog.color.end(), draw.push.fog);
    // Transparent source admission proved a uniform native, unfogged colour.
    // mode.w bit 30 selects packed attributes instead of opaque texture white.
    draw.push.mode[0] = 2U | (material.texture >= 0 ? 4U : 0U) |
                        (material.transparent ? (material.native_fog ? 16U : 0U)
                                              : (fog.active() && !geometry_debug_ ? 16U : 0U));
    draw.push.mode[1] = material.texture >= 0 ? 4U | (2U << 8) : 2U;
    draw.push.mode[2] = material.texture >= 0 ? (material.transparent ? 4U : 2U) | (2U << 8) : 2U;
    if (!material.transparent && context.damage_tint_weight > 0.f) {
        draw.push.mode[0] |= 128U;
        draw.push.mode[1] = pack_damage_tint_rgb(context.damage_tint_rgb);
        draw.push.mode[2] = std::bit_cast<std::uint32_t>(context.damage_tint_weight);
        if (material.texture >= 0)
            draw.push.mode[0] |= 512U;
    }
    draw.push.mode[3] = 0x80000000U; // Modern two-sided normal orientation.
    if (material.transparent)
        draw.push.mode[3] |=
            0x40000000U | ((material.color >> 24) << 8) | (material.specular >> 24);
    draw.scissor = producer_scissor();
    if (!material.transparent)
        apply_fixture_observation(draw,
                                  capture_fixture_range(*source, context, range, material.texture));
    if (!material.transparent && (material.color >> 24) == 255)
        apply_headlight_lens_payload(draw, headlight_lenses);
    if (temporal_dump_diagnostics_enabled()) {
      mw34::temporal::TemporalDrawDiag diag{};
      diag.path = context.temporal.cockpit
                      ? mw34::temporal::TemporalDrawPath::cockpit_original
                      : mw34::temporal::TemporalDrawPath::native_gpu;
      diag.has_producer_reason = true;
      if (material.transparent) {
          diag.producer_reason = mw34::temporal::TemporalKeyReason::blended;
      } else if (draw.static_scenery) {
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
    if (material.transparent) {
        for (size_t index = 0; index < context.transparent_pieces->size(); ++index) {
            const auto &piece = (*context.transparent_pieces)[index];
            if (piece.polygon != range.polygon)
                continue;
            auto packet = std::make_shared<NativeTransparentPacket>();
            packet->draw = draw;
            packet->projection_plane = {context.fx_near, context.fy_near, context.cx, context.cy};
            packet->texture = own_texture(draw.texture);
            packet->normal = own_texture(draw.normal_texture);
            packet->draw.first = piece.first;
            packet->draw.count = piece.count;
            if (native_alpha) {
                namespace abi = cc::geometry::alpha;
                const auto &words = native_alpha->input;
                const auto p = words[abi::polygon_offset] + abi::polygon_words * piece.polygon;
                if (piece.vertices < 3)
                    throw std::runtime_error("Native alpha GPU/native position piece mismatch");
                auto &raw = packet->draw;
                raw.model.reset();
                raw.native_alpha = native_alpha;
                raw.native_alpha_vertex_offset = VkDeviceSize(words[p + abi::output]) * 4;
                raw.native_alpha_index_offset = VkDeviceSize(words[p + abi::output_indices]) * 4;
                const auto canvas = producer_view_.canvas_available
                                        ? producer_view_.canvas
                                        : ::platform::ProducerRect{viewport_[0], viewport_[1],
                                                                   viewport_[2], viewport_[3]};
                raw.native_alpha_canvas = {float(canvas.x), float(canvas.y), float(canvas.width),
                                           float(canvas.height)};
                raw.first = 0;
                raw.count = (piece.vertices - 2) * 3;
                if (words[p + abi::reserved_indices] != raw.count)
                    throw std::logic_error("Native alpha draw does not match its reserved indices");
                raw.key.cull = 1;
                raw.push.target[2] = 0;
                raw.push.mode[3] = 0;
                raw.push.mode[0] &= ~16u;
                if (words[abi::needs] & 1)
                    raw.push.mode[0] |= 16u;
            }
            staging->queued[index].packet = std::move(packet);
        }
    } else {
        stage_or_append_draw(std::move(draw));
    }
  }
  // Every range/material/key and the entire native queue budget were checked
  // before committing either opaque draws or deferred pieces of this model.
  if (staging) {
      auto &immediate = staging->immediate;
      const auto reserve_geometrically = [](auto &values, std::size_t additional) {
          if (additional > values.max_size() - values.size())
              throw std::length_error("Sorted model scene capacity exceeded");
          const auto required = values.size() + additional;
          if (required > values.capacity()) {
              const auto growth = values.capacity() / 2 + 1;
              const auto grown =
                  values.capacity() + std::min(growth, values.max_size() - values.capacity());
              values.reserve(std::max(required, grown));
          }
      };
      // Complete every allocation before publishing to the native queue. Draw
      // moves cannot allocate, so commit cannot leave half a model in the scene.
      static_assert(std::is_nothrow_move_constructible_v<vk::Draw>);
      reserve_geometrically(scene_.order, immediate.size());
      reserve_geometrically(scene_.draws, immediate.size());
      if (!zvid::queue_model_geometry(staging->queued))
          throw std::runtime_error("Transparent model queue changed during admission");
      for (auto &draw : immediate) {
          scene_.order.push_back({false, unsigned(scene_.draws.size())});
          add_draw(std::move(draw));
      }
  }
  ++geometry_statistics_.submitted_models;
  geometry_statistics_.skipped_vertices += source->source_vertices;
  geometry_statistics_.skipped_polygons += source->source_polygons;
  return cc::geometry::Submission::submitted;
}
