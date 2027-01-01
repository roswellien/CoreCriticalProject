
// Values only. The borrowed arguments below are consumed synchronously; the
// process trace keeps just serialized bytes and bounded record fingerprints.
struct FixtureTracePose {
  std::array<float,12> world{};
  float opacity{};
  bool available{},scope_available{},ordinary{},morphing{},overlay{};
  bool source_finite{true},float_range{true};
} fixture_trace_pose_;
struct FixtureTraceGeometry {
  std::size_t count{};
  std::uint64_t uv_hash{0xcbf29ce484222325ULL},position_hash{0xcbf29ce484222325ULL};
  std::array<float,4> uv_bounds{};
  bool uv_available{},uv_finite{true},uv_unit{true},positions_available{},positions_finite{true};
  const char* status{"geometry_unavailable"};
  void point(const float* position,const float* uv) {
    if(uv) {
      uv_hash=fixture_trace_hash(uv,2*sizeof(float),uv_hash);
      if(!std::isfinite(uv[0]) || !std::isfinite(uv[1])) uv_finite=false;
      else {
        uv_unit=uv_unit && uv[0]>=0 && uv[0]<=1 && uv[1]>=0 && uv[1]<=1;
        if(!count) uv_bounds={uv[0],uv[1],uv[0],uv[1]};
        else { uv_bounds[0]=std::min(uv_bounds[0],uv[0]); uv_bounds[1]=std::min(uv_bounds[1],uv[1]);
               uv_bounds[2]=std::max(uv_bounds[2],uv[0]); uv_bounds[3]=std::max(uv_bounds[3],uv[1]); }
      }
      uv_available=true;
    }
    if(position) {
      position_hash=fixture_trace_hash(position,3*sizeof(float),position_hash);
      positions_available=true;
      for(unsigned component=0;component<3;++component)
        positions_finite=positions_finite && std::isfinite(position[component]);
    }
    ++count;
  }
};
void fixture_trace_model(const ::platform::ModelDrawContext& context) {
  // begin_model_draw already holds VisualFloatScope; no renderer/game state
  // is changed by this owned copy, including when the normal fixture gate is off.
  fixture_trace_pose_={};
  fixture_trace_pose_.scope_available=true;
  fixture_trace_pose_.ordinary=context.ordinary;
  fixture_trace_pose_.morphing=context.morphing;
  fixture_trace_pose_.overlay=context.overlay;
  fixture_trace_pose_.opacity=context.opacity;
  fixture_trace_pose_.available=context.model_to_world!=nullptr;
  if(context.model_to_world)
    std::memcpy(fixture_trace_pose_.world.data(),context.model_to_world,12*sizeof(float));
}
void fixture_trace_emit(const char* producer,const zcls::Node* node,const zmod::Model* model,
    const zmod::Material* material,const zimg::TextureEntry* entry,
    std::optional<std::uint32_t> polygon,int texture,const FixtureTracePose& pose,
    const FixtureTraceGeometry& geometry,bool binding_current,
    const PreparedBatchDraw* prepared=nullptr) {
  auto& run=fixture_trace_run();
  if(!run.open() || current_mission_id_.empty()) return;
  VisualFloatScope preserve;
  FixtureTraceRecord record;
  record.append("[NATIVE_FIXTURE_SOURCE] {\"schema\":\"mw34.fixture-source.v1\",\"type\":\"source\"");
  record.text("producer",producer,std::strlen(producer));
  record.text("mission",current_mission_id_,64);
  record.append(",\"mission_world\":%d,\"mission_number\":%d,\"world_source_epoch\":%llu,"
      "\"group_epoch\":%llu,\"source_life\":%llu",
      current_mission_identity_.world_index,current_mission_identity_.number,
      (unsigned long long)zcls::world_source_epoch(),(unsigned long long)group_load_epoch_,
      (unsigned long long)(node ? node->fixture_life : 0));
  const auto proof=node ? zcls::fixture_source_proof(node->fixture_life) : std::nullopt;
  if(proof) record.append(",\"pool_epoch\":%llu,\"native_load_epoch\":%llu,\"source_revision\":%llu,"
      "\"transform_revision\":%llu,\"source_active\":%s,\"vehicle_root\":%llu,\"healthy_root\":%llu",
      (unsigned long long)proof->pool_epoch,(unsigned long long)proof->load_epoch,
      (unsigned long long)proof->source_revision,(unsigned long long)proof->transform_revision,
      proof->active ? "true":"false",(unsigned long long)proof->vehicle_root,
      (unsigned long long)proof->healthy_root);
  else record.append(",\"pool_epoch\":null,\"native_load_epoch\":null,\"source_revision\":null,"
      "\"transform_revision\":null,\"source_active\":null,\"vehicle_root\":null,\"healthy_root\":null");
  record.append(",\"node_class\":");
  if(node) record.append("%d",node->cls()); else record.append("null");
  const auto length=[](const char* text,std::size_t size) {
    return std::size_t(std::find(text,text+size,'\0')-text);
  };
  record.text("node_name",node ? node->name():nullptr,node ? length(node->name(),0x24):0,36);
  if(node && length(node->name(),0x24)==0x24) record.append(",\"node_name_unterminated\":true");
  record.append(",\"model_name\":null,\"material_name\":null,"
      "\"name_status\":\"native_Model_and_Material_have_no_name_fields\"");
  const auto* asset=node && node->source_asset ? node->source_asset.get() :
      (model ? model->world_source_asset.get() : nullptr);
  if(asset) {
    record.text("asset_name",asset->name,128);
    record.text("asset_member_sha256",asset->member_sha256,64);
  } else record.append(",\"asset_name\":null,\"asset_member_sha256\":null");
  if(asset && asset->world) {
    record.text("source_kind",asset->world->kind,64);
    record.text("source_member",asset->world->member,192);
    record.text("source_sha256",asset->world->sha256,64);
    record.append(",\"source_bytes\":%llu,\"asset_load_epoch\":%llu,\"model_slot\":%u",
        (unsigned long long)asset->world->bytes,(unsigned long long)asset->world->load_epoch,
        asset->world->model_slot);
  } else record.append(",\"source_kind\":null,\"source_member\":null,\"source_sha256\":null,"
      "\"source_bytes\":null,\"asset_load_epoch\":null,\"model_slot\":null");
  record.text("texture_name",entry ? entry->name : nullptr,entry ? length(entry->name,20):0,20);
  if(entry && length(entry->name,20)==20) record.append(",\"texture_name_unterminated\":true");
  const Texture* slot=texture>=0 && std::size_t(texture)<textures_.size() ? &textures_[texture] : nullptr;
  if(slot) {
    record.text("visible_texture_name",prepared && prepared->texture ? prepared->texture->name :
        (slot->replacement ? slot->replacement->name : slot->name),128);
    record.append(",\"texture_handle\":%d,\"texture_version\":%llu,\"texture_group_epoch\":%llu",
        texture,(unsigned long long)slot->version,(unsigned long long)slot->group_load_epoch);
  } else record.append(",\"visible_texture_name\":null,\"texture_handle\":null,"
      "\"texture_version\":null,\"texture_group_epoch\":null");
  std::optional<mw34::materials::SurfaceKey> original,visible;
  if(slot && slot->group_load_epoch==group_load_epoch_) {
    // A diagnostic must report malformed optional image data as unavailable,
    // rather than create a new exception path for an unknown source key.
    try { visible=fixture_visual_key(texture); } catch(const std::exception&) {}
    if(binding_current && !prepared && slot->surface_key.width && slot->surface_key.height && slot->surface_key.hash)
      original=slot->surface_key;
  }
  record.key("original_key",original ? &*original:nullptr);
  record.key("visible_key",visible ? &*visible:nullptr);
  const char* key_status=prepared ? "unavailable_prepared_batch_no_original_material_binding" :
      (original ? "current_original_texture_binding":"unavailable_original_texture_binding");
  record.text("original_key_status",key_status,std::strlen(key_status));
  record.append(",\"polygon\":");
  if(polygon) record.append("%u",*polygon); else record.append("null");
  record.append(",\"material_flags\":");
  if(material) record.append("%u",unsigned(material->flags)); else record.append("null");
  record.append(",\"material_alpha\":");
  if(material) record.append("%u",unsigned(material->alpha)); else record.append("null");
  record.text("geometry_status",geometry.status,std::strlen(geometry.status));
  record.append(",\"geometry_point_count\":%zu,\"original_corner_count\":",geometry.count);
  if(prepared) record.append("null"); else record.append("%zu",geometry.count);
  record.append(",\"uv_finite\":%s,\"uv_single_tile\":%s,\"positions_finite\":%s",
      geometry.uv_available ? (geometry.uv_finite ? "true":"false"):"null",
      geometry.uv_available && geometry.uv_finite ? (geometry.uv_unit ? "true":"false"):"null",
      geometry.positions_available ? (geometry.positions_finite ? "true":"false"):"null");
  const char* uv_source=prepared ? "prepared_batch":"original_polygon";
  record.text("uv_source",uv_source,std::strlen(uv_source));
  record.floats("visible_uv_bounds",geometry.uv_bounds.data(),4,geometry.uv_available && geometry.uv_finite);
  if(geometry.uv_available) record.hash("visible_uv_fingerprint",geometry.uv_hash);
  else record.append(",\"visible_uv_fingerprint\":null");
  record.floats("original_uv_bounds",geometry.uv_bounds.data(),4,!prepared && geometry.uv_available && geometry.uv_finite);
  if(!prepared && geometry.uv_available) record.hash("original_uv_fingerprint",geometry.uv_hash);
  else record.append(",\"original_uv_fingerprint\":null");
  if(geometry.positions_available && geometry.positions_finite) record.hash("local_position_fingerprint",geometry.position_hash);
  else record.append(",\"local_position_fingerprint\":null");
  bool pose_finite=pose.available && pose.source_finite;
  if(pose.float_range)
    for(float value:pose.world) pose_finite=pose_finite && std::isfinite(value);
  const bool pose_usable=pose_finite && pose.float_range;
  record.append(",\"pose_finite\":%s",pose.available ? (pose_finite ? "true":"false"):"null");
  record.append(",\"pose_float_range\":%s",pose.available && pose_finite ?
      (pose.float_range ? "true":"false"):"null");
  if(pose_usable) record.hash("owned_pose_fingerprint",fixture_trace_hash(pose.world.data(),sizeof pose.world));
  else record.append(",\"owned_pose_fingerprint\":null");
  record.floats("world_origin",pose.world.data()+9,3,pose_usable);
  if(pose_usable && geometry.positions_available && geometry.positions_finite)
    record.hash("owned_position_pose_fingerprint",fixture_trace_hash(pose.world.data(),sizeof pose.world,geometry.position_hash));
  else record.append(",\"owned_position_pose_fingerprint\":null");
  record.append(",\"model_scope_available\":%s,\"ordinary\":%s,\"morphing\":%s,\"overlay\":%s,\"opacity\":",
      pose.scope_available ? "true":"false",pose.scope_available ? (pose.ordinary ? "true":"false"):"null",
      pose.scope_available ? (pose.morphing ? "true":"false"):"null",
      pose.scope_available ? (pose.overlay ? "true":"false"):"null");
  if(pose.scope_available) record.scalar(pose.opacity); else record.append("null");
  record.append(",\"fixture_gate\":%s,\"active_world_view\":%s,\"hud\":%s,\"frontend_canvas\":%s,\"binding_current\":%s",
      fixture_producer_enabled() ? "true":"false",local_active_ ? "true":"false",
      scene_.hud ? "true":"false",scene_.frontend_canvas ? "true":"false",binding_current ? "true":"false");
  record.append(",\"prepared_alpha\":");
  if(prepared && prepared->batch) record.append("%u",unsigned(prepared->batch->color>>24));
  else record.append("null");
  const auto* surface=entry && entry->surface ? static_cast<const zvid::D3DTexture*>(entry->surface):nullptr;
  record.append(",\"native_texture_type\":");
  if(surface) record.append("%d",surface->type); else record.append("null");
  const auto* definition=visible ? mw34::native_fixtures::match(*visible):nullptr;
  const char* reason="catalog_scope_candidate";
  if(!binding_current && !prepared) reason="original_material_binding_mismatch";
  else if(!geometry.uv_available) reason=geometry.status;
  else if(!visible || !visible->hash) reason="visible_key_unavailable";
  else if(!fixture_producer_enabled()) reason="fixture_switch_or_lighting_disabled";
  else if(!local_active_) reason="outside_active_world_view";
  else if(!pose.float_range) reason="prepared_pose_outside_float_range";
  else if(!pose.scope_available) reason="native_model_scope_unavailable_prepared";
  else if(!pose.ordinary || pose.morphing || pose.overlay || !pose_finite || pose.opacity!=1.f)
    reason="model_scope_ineligible";
  else if(material && (!(material->flags&1) || material->alpha!=255)) reason="original_material_not_opaque_textured";
  else if(prepared && prepared->batch && (prepared->batch->color>>24)!=255) reason="prepared_batch_not_opaque";
  else if(surface && surface->type!=1) reason="unsupported_native_texture_type";
  else if(!definition) reason="catalog_miss";
  else if(!geometry.uv_finite || !geometry.uv_unit) reason="unsupported_nonfinite_or_repeating_uv";
  else if(definition->emission_only || definition->radius<=0) reason="catalog_glow_only";
  if(definition) {
    record.text("catalog_name",definition->name,std::strlen(definition->name),64);
    const bool vehicle=definition->classification==mw34::native_fixtures::Classification::vehicle_headlamp;
    record.append(",\"classification\":\"%s\",\"emission_only\":%s,\"radius\":",
        vehicle ? "vehicle_headlamp":"scenery",definition->emission_only ? "true":"false");
    record.scalar(definition->radius);
    record.append(",\"intensity\":");record.scalar(definition->intensity);
    record.append(",\"regions\":[");
    for(std::size_t index=0;index<definition->emission_regions.size();++index) {
      if(index) record.append(","); record.append("[");
      for(unsigned component=0;component<4;++component) {
        if(component) record.append(","); record.scalar(definition->emission_regions[index][component]);
      }
      record.append("]");
    }
    record.append("]");
    if(vehicle && std::strcmp(reason,"catalog_scope_candidate")==0) {
      const auto owner=proof ? zcls::fixture_vehicle_proof(proof->vehicle_root):std::nullopt;
      const auto healthy=proof ? zcls::fixture_source_proof(proof->healthy_root):std::nullopt;
      if(!owner || !owner->registered) reason="vehicle_owner_unregistered";
      else if(!owner->active) reason="vehicle_owner_inactive";
      else if(!healthy || !healthy->active || !healthy->healthy_branch) reason="vehicle_healthy_missing_or_inactive";
      else if(!owner->pose_valid || !owner->world_valid) reason="vehicle_owned_pose_unavailable";
    }
  } else record.append(",\"catalog_name\":null,\"classification\":null,\"emission_only\":null,\"radius\":null,\"intensity\":null,\"regions\":null");
  record.text("reason",reason,std::strlen(reason));
  record.append(",\"projection\":\"not_evaluated_by_diagnostic\",\"fingerprint\":\"fnv1a64_raw_float_bytes\"}");
  run.submit(record);
}
void fixture_trace_native(const char* producer,const ::platform::MaterialDrawContext& context,
                          int texture,const ::platform::ModelDrawContext* direct,
                          bool resource_current=true) {
  if(!fixture_trace_run().open() || current_mission_id_.empty()) return;
  const auto* node=direct ? static_cast<const zcls::Node*>(direct->node):native_context_.node;
  // One actual native source observation checks that optional diagnostics keep
  // the caller's FP/RNG/raw bytes. The normal adapter fixture exercises this
  // same path; this is not a parser-generated metadata stand-in.
  const bool check=node && !fixture_trace_run().native_control;
  const auto rounding=check ? std::fegetround():0;
  const auto exceptions=check ? std::fetestexcept(FE_ALL_EXCEPT):0;
  const auto random=check ? crt::msvc_rand_state():0;
  std::array<unsigned char,0xd0> raw{};
  const auto link=check ? node->link:0;
  if(check) std::memcpy(raw.data(),node->raw,raw.size());
  {
  VisualFloatScope preserve;
  if(!fixture_trace_run().claim()) return;
  const auto* model=direct ? (node ? node->model:nullptr):native_context_.model;
  auto pose=fixture_trace_pose_;
  if(direct) {
    pose={}; pose.scope_available=true; pose.available=direct->model_to_world!=nullptr;
    pose.ordinary=direct->ordinary;pose.morphing=direct->morphing;pose.overlay=direct->overlay;pose.opacity=direct->opacity;
    if(pose.available) std::memcpy(pose.world.data(),direct->model_to_world,sizeof pose.world);
  }
  FixtureTraceGeometry geometry;
  const zmod::Material* material=nullptr;
  const zimg::TextureEntry* entry=nullptr;
  bool current=resource_current && node && model && node->model==model && context.model==model &&
      model->polygons && model->count(0x10)<=4096 && context.polygon<model->count(0x10);
  if(current) {
    const auto& polygon=model->polygons[context.polygon];
    material=polygon.material;
    current=material && material==context.material && material->texture==context.texture_entry;
    if(current) {
      entry=material->texture;
      if(entry && entry->surface) {
        const auto* surface=static_cast<const zvid::D3DTexture*>(entry->surface);
        if(texture<0) texture=surface->handle;
        current=surface->handle==texture;
      } else current=false;
      const auto count=polygon.flags&255;
      if(count<3 || count>64) geometry.status="unsupported_original_corner_count";
      else if(!polygon.uvs) geometry.status="original_uv_unavailable";
      else {
        geometry.status="original_polygon_metadata";
        for(unsigned corner=0;corner<count;++corner) {
          const float* position=nullptr;
          if(model->vertices && polygon.vertex_indices && model->count(0x14)<=1048576 &&
              polygon.vertex_indices[corner]<model->count(0x14))
            position=model->vertices+std::size_t(polygon.vertex_indices[corner])*3;
          else { geometry.status="original_position_index_unavailable";geometry.positions_finite=false; }
          geometry.point(position,polygon.uvs+corner*2);
        }
      }
    }
  }
  fixture_trace_emit(producer,node,model,material,entry,context.polygon,texture,pose,geometry,current);
  }
  if(check) {
    if(std::fegetround()!=rounding || std::fetestexcept(FE_ALL_EXCEPT)!=exceptions ||
        crt::msvc_rand_state()!=random || node->link!=link ||
        std::memcmp(raw.data(),node->raw,raw.size())!=0)
      throw std::runtime_error("Fixture diagnostic changed native FP/RNG/source bytes");
    fixture_trace_run().native_control=true;
  }
}
void fixture_trace_prepared(const PreparedBatchDraw& source,int texture) {
  if(!fixture_trace_run().open() || current_mission_id_.empty()) return;
  VisualFloatScope preserve;
  if(!fixture_trace_run().claim()) return;
  auto pose=fixture_trace_pose_;
  pose.available=true;
  pose.world={};
  pose.source_finite=true;
  pose.float_range=true;
  constexpr std::array<unsigned,12> components{0,4,8,1,5,9,2,6,10,3,7,11};
  for(unsigned component=0;component<components.size();++component) {
    const double value=source.world[components[component]];
    if(!std::isfinite(value)) { pose.source_finite=false; continue; }
    const double magnitude=std::abs(value);
    if(magnitude>double(std::numeric_limits<float>::max()) ||
        (magnitude>0 && magnitude<double(std::numeric_limits<float>::denorm_min()))) {
      pose.float_range=false;
      continue;
    }
    // Prepared matrices are double; narrow only a finite, bounded diagnostic
    // copy. The original matrix and production fixture calculation are untouched.
    pose.world[component]=static_cast<float>(value);
    if(value!=0 && pose.world[component]==0) pose.float_range=false;
  }
  FixtureTraceGeometry geometry;
  if(source.batch && source.texture) {
    const auto& vertices=source.cpu_vertices();
    if(vertices.size()>4096*3) geometry.status="prepared_vertex_limit";
    else {
      geometry.status="prepared_batch_original_polygon_unavailable";
      for(const auto& vertex:vertices) geometry.point(vertex.data(),vertex.data()+6);
    }
  }
  fixture_trace_emit("prepared",pose.scope_available ? native_context_.node:nullptr,
      pose.scope_available ? native_context_.model:nullptr,nullptr,nullptr,
      std::nullopt,texture,pose,geometry,false,&source);
}

// Native source truth is independent of renderer attachment and copied on demand.
mw34::native_fixtures::VisibleSources local_fixture_sources_;
std::uint64_t fixture_observations_{}, fixture_rejections_{}, fixture_vehicle_pending_{};


// Producer cache is bounded independently of the per-Scene staging budget.
// Scene/worker payloads still contain only copied masks and the final Uniform.
std::vector<std::shared_ptr<const mw34::native_fixtures::Observation>> fixture_retained_;
std::vector<std::shared_ptr<const mw34::native_fixtures::Observation>> fixture_view_;
std::uint64_t fixture_expired_{}, fixture_retained_peak_{}, fixture_evictions_{};

std::optional<mw34::native_fixtures::Matrix> fixture_owner_world(
    const zcls::FixtureVehicleProof& vehicle, bool require_active = true) const {
  using namespace mw34::native_fixtures;
  if (!vehicle.registered || (require_active && !vehicle.active) || !vehicle.pose_valid || !vehicle.world_valid)
    return std::nullopt;
  const auto inverse = inverse_matrix(vehicle.observed_local);
  if (!inverse) return std::nullopt;
  // Keep the proven parent/world basis while replacing only the native root
  // local pose. Ancestor revisions below are required to remain unchanged.
  const auto parent = compose_matrix(*inverse, vehicle.observed_world);
  auto world = compose_matrix(vehicle.local_pose, parent);
  if (!inverse_matrix(world)) return std::nullopt;
  return world;
}

std::optional<mw34::native_fixtures::Matrix> fixture_validate(
    const mw34::native_fixtures::Observation& observation, bool require_active = true) {
  using namespace mw34::native_fixtures;
  if (!observation.proof) return identity_matrix; // Explicit visible-only source.
  const auto& proof = *observation.proof;
  if (proof.model_revision.expired() ||
      (proof.material_bound && proof.material_revision.expired()) || proof.texture < 0 ||
      std::size_t(proof.texture) >= textures_.size() || proof.texture_epoch != group_load_epoch_ ||
      textures_[proof.texture].version != proof.texture_version ||
      !(fixture_visual_key(proof.texture) == observation.key)) return std::nullopt;
  std::optional<zcls::FixtureVehicleProof> vehicle;
  if (proof.owner_root) {
    vehicle = zcls::fixture_vehicle_proof(proof.owner_root);
    const auto healthy = zcls::fixture_source_proof(proof.healthy_root);
    if (!vehicle || !healthy || (require_active && !healthy->active) || !healthy->healthy_branch ||
        healthy->destroyed_path || healthy->vehicle_root != proof.owner_root)
      return std::nullopt;
  }
  bool found_source=false, found_owner=!proof.owner_root, found_healthy=!proof.owner_root;
  unsigned healthy_branches=0;
  for (const auto& dependency : proof.dependencies) {
    const auto current = zcls::fixture_source_proof(dependency.life);
    if (!current || (require_active && !current->active) || current->pool_epoch != proof.pool_epoch ||
        current->load_epoch != proof.load_epoch ||
        current->source_revision != dependency.source_revision || current->destroyed_branch)
      return std::nullopt;
    if(proof.owner_root && current->healthy_branch && ++healthy_branches>1) return std::nullopt;
    found_source = found_source || current->life == proof.life;
    found_healthy = found_healthy || current->life == proof.healthy_root;
    if (current->life == proof.owner_root) {
      found_owner = true;
      if (!vehicle || vehicle->transform_revision != current->transform_revision)
        return std::nullopt; // A local mutation without the native pose callback.
    } else if (current->transform_revision != dependency.transform_revision) {
      return std::nullopt;
    }
  }
  if (!found_source || !found_owner || !found_healthy) return std::nullopt;
  return vehicle ? fixture_owner_world(*vehicle,require_active) : std::optional<Matrix>(identity_matrix);
}

std::shared_ptr<const mw34::native_fixtures::SourceProof> fixture_source_receipt(
    int texture, std::uint32_t polygon, bool retainable) {
  using namespace mw34::native_fixtures;
  const auto* node = native_context_.node;
  const auto* model = native_context_.model;
  if (!node || !model || !node->fixture_life) return {};
  const auto ancestry = zcls::fixture_ancestry();
  if (!ancestry.supported || ancestry.nodes.empty() ||
      ancestry.nodes.back().life != node->fixture_life) {
    fixture_reject("retention requires supported existing native ancestry; source remains per-view");
    return {};
  }
  const auto& source = ancestry.nodes.back();
  auto receipt = std::make_shared<SourceProof>();
  receipt->life = source.life;
  receipt->pool_epoch = source.pool_epoch;
  receipt->load_epoch = source.load_epoch;
  receipt->polygon = polygon;
  receipt->retainable = retainable;
  receipt->texture = texture;
  receipt->texture_epoch = group_load_epoch_;
  receipt->texture_version = textures_[texture].version;
  for (const auto& proof : ancestry.nodes) {
    if (!proof.active || proof.destroyed_path || proof.destroyed_branch) return {};
    receipt->dependencies.push_back({proof.life,proof.source_revision,proof.transform_revision});
  }
  const auto* definition = match(fixture_visual_key(texture));
  if (definition && definition->classification == Classification::vehicle_headlamp) {
    if (!source.vehicle_root || !source.healthy_root || source.destroyed_path) return {};
    receipt->owner_root = source.vehicle_root;
    receipt->healthy_root = source.healthy_root;
    auto vehicle = zcls::fixture_vehicle_proof(source.vehicle_root);
    if (!vehicle) return {};
    auto world = fixture_owner_world(*vehicle);
    if (!world) return {};
    receipt->owner_world = *world;
    if(!rigid_matrix(*world)) {
      receipt->retainable=false;
      fixture_reject("nonrigid vehicle world basis supports current geometry only");
    }
  }
  if (!model->fixture_revision) model->fixture_revision = std::make_shared<const int>(0);
  receipt->model_revision = model->fixture_revision;
  if(polygon != 0xffffffffU) {
    const auto* material=model->polygons[polygon].material;
    if(!material) return {};
    if(!material->fixture_revision) material->fixture_revision=std::make_shared<const int>(0);
    receipt->material_revision=material->fixture_revision;
    receipt->material_bound=true;
  }
  return receipt;
}

std::optional<mw34::native_fixtures::Observation> fixture_current_observation(
    const mw34::native_fixtures::Observation& source) {
  using namespace mw34::native_fixtures;
  const auto world = fixture_validate(source);
  if (!world) return std::nullopt;
  Observation result = source;
  if (!source.proof || !source.proof->owner_root) return result;
  const auto inverse = inverse_matrix(source.proof->owner_world);
  if (!inverse) return std::nullopt;
  const auto delta = compose_matrix(*inverse, *world);
  // A rigid copied pose preserves the authored outward offset and cone.
  // Scaling/reflection changes require a fresh original-geometry observation.
  if(!rigid_matrix(delta)) return std::nullopt;
  for(auto& entry : result.physical_lights) {
    auto& light = entry.light;
    const auto position = transform_point(delta,{light.start[0],light.start[1],light.start[2]});
    std::copy(position.begin(),position.end(),light.start.begin());
    if(light.end[3] == 0) {
      std::copy(position.begin(),position.end(),light.end.begin());
    } else if(light.end[3] == 2) {
      const auto direction = detail::unit_direction(transform_point(delta,
          {light.end[0],light.end[1],light.end[2]},true));
      std::copy(direction.begin(),direction.end(),light.end.begin());
    }
  }
  return result;
}

void fixture_remember(const std::shared_ptr<const mw34::native_fixtures::Observation>& observation) {
  const auto same = [&](const auto& entry) {
    if (!observation->proof || !entry->proof || !observation->proof->retainable ||
        !entry->proof->retainable) return entry == observation;
    return entry->proof->life == observation->proof->life &&
        entry->proof->polygon == observation->proof->polygon && entry->key == observation->key;
  };
  auto view = std::find_if(fixture_view_.begin(),fixture_view_.end(),same);
  if(view != fixture_view_.end()) *view=observation;
  else if(fixture_view_.size()<4096) fixture_view_.push_back(observation);
  else fixture_reject("per-view fixture observation limit reached");
  if(!observation->proof || !observation->proof->retainable || observation->physical_lights.empty()) return;
  auto retained = std::find_if(fixture_retained_.begin(),fixture_retained_.end(),same);
  if(retained != fixture_retained_.end()) *retained=observation;
  else {
    if(fixture_retained_.size()==256) {
      fixture_retained_.erase(fixture_retained_.begin());
      if(++fixture_evictions_==1) fixture_reject("retained source limit reached; oldest receipt evicted");
    }
    fixture_retained_.push_back(observation);
  }
  fixture_retained_peak_=std::max(fixture_retained_peak_,std::uint64_t(fixture_retained_.size()));
}

void fixture_refresh_sources() {
  local_fixture_sources_.clear();
  local_fixture_sources_.set_eye({local_camera_[3],local_camera_[7],local_camera_[11]});
  for(auto iterator=fixture_retained_.begin();iterator!=fixture_retained_.end();) {
    const auto current=fixture_current_observation(**iterator);
    if(current) { local_fixture_sources_.observe(*current); ++iterator; }
    else if(!fixture_validate(**iterator,false)) {
      iterator=fixture_retained_.erase(iterator);
      ++fixture_expired_;
    } else {
      // Activation is distinct from lifetime. A surviving source can switch
      // on again off camera without resurrecting a freed or replaced node.
      ++iterator;
    }
  }
  for(const auto& observation : fixture_view_)
    if(const auto current=fixture_current_observation(*observation))
      local_fixture_sources_.observe(*current);
}

bool fixture_producer_enabled() const {
  return lighting_.enabled && bridge_config_.effect_lights && bridge_config_.fixture_lights;
}

mw34::materials::SurfaceKey prepared_fixture_key(const ::platform::prepared::Image &image) const {
  if (!image.width || !image.height || image.width > 4096 || image.height > 4096 ||
      image.pixels.size() != std::size_t(image.width) * image.height)
    throw std::runtime_error("Prepared fixture image is not a complete RGB565 plane");
  // BWTEX1's declared image.hash is not authenticated by its reader. Derive
  // this admission key from every immutable pixel rather than trusting it.
  return {image.width, image.height, 1,
          mw34::materials::normal_hash(image.pixels.data(), image.pixels.size() * 2)};
}

mw34::materials::SurfaceKey fixture_visual_key(int texture) {
  if (texture < 0 || std::size_t(texture) >= textures_.size())
    return {};
  auto &slot = textures_[texture];
  if (slot.group_load_epoch != group_load_epoch_)
    return {};
  if (!slot.replacement)
    return slot.surface_key;
  if (!slot.fixture_visual_key)
    slot.fixture_visual_key = prepared_fixture_key(*slot.replacement);
  return *slot.fixture_visual_key;
}

void fixture_reject(const char *reason) {
  if (++fixture_rejections_ <= 8)
    MW3_LOG(I, "[NATIVE_FIXTURE_REJECT] reason=%s\n", reason);
}

std::shared_ptr<const mw34::native_fixtures::Observation> fixture_observation(
    const mw34::materials::SurfaceKey &key,
    const std::vector<mw34::native_fixtures::UvPoint> &triangles,
    bool separate_triangles = false,
    std::shared_ptr<const mw34::native_fixtures::SourceProof> proof = {}) {
  VisualFloatScope guard;
  try {
    std::optional<mw34::native_fixtures::Point> forward;
    if (proof && proof->owner_root) {
      const auto& world=proof->owner_world;
      forward=mw34::native_fixtures::detail::unit_direction({-world[6],-world[7],-world[8]});
    }
    const auto result = mw34::native_fixtures::observe_source(
        key, triangles, mw34::native_fixtures::Winding::original, separate_triangles, forward);
    if (result.status == mw34::native_fixtures::ObservationStatus::vehicle_pending) {
      if (++fixture_vehicle_pending_ == 1)
        MW3_LOG(I, "[NATIVE_FIXTURES] vehicle rejected: missing registered active healthy pose proof\n");
    } else if (result.status == mw34::native_fixtures::ObservationStatus::unsupported_mapping) {
      fixture_reject("repeating or nonfinite original UV mapping");
    }
    if (!result.value || !proof) return result.value;
    auto observation=std::make_shared<mw34::native_fixtures::Observation>(*result.value);
    observation->proof=std::move(proof);
    return fixture_validate(*observation) ? observation : nullptr;
  } catch (const std::invalid_argument &error) {
    fixture_reject(error.what());
    return {};
  }
}

void fixture_model_scope(const ::platform::ModelDrawContext &context) {
  native_context_.fixture_eligible = fixture_producer_enabled() && context.ordinary &&
      !context.morphing && !context.overlay && context.opacity == 1.f && context.model_to_world;
  if (!native_context_.fixture_eligible)
    return;
  const auto *matrix = context.model_to_world;
  for (unsigned index = 0; index < 12; ++index)
    if (!std::isfinite(matrix[index]))
      throw std::runtime_error("Fixture source has a nonfinite native transform");
  native_context_.fixture_world =
      {matrix[0], matrix[3], matrix[6], matrix[9], matrix[1], matrix[4], matrix[7], matrix[10],
       matrix[2], matrix[5], matrix[8], matrix[11], 0, 0, 0, 1};
}

std::shared_ptr<const mw34::native_fixtures::Observation>
capture_fixture_polygon(int texture) {
  if (!fixture_producer_enabled() || !local_active_)
    return {};
  const auto key = fixture_visual_key(texture);
  const auto *definition = mw34::native_fixtures::match(key);
  if (!definition)
    return {};

  const auto &context = native_context_;
  const auto *model = context.model;
  if (!context.fixture_eligible || !context.material_active || !context.node ||
      context.node->model != model || !model || context.material.model != model ||
      !model->polygons || !model->vertices || !model->count(0x10) || model->count(0x10) > 4096 ||
      context.material.polygon >= model->count(0x10) || !model->count(0x14) ||
      model->count(0x14) > 1048576 || model->count(0x1c)) {
    fixture_reject("missing supported original model/material scope");
    return {};
  }
  const auto &polygon = model->polygons[context.material.polygon];
  const auto *material = polygon.material;
  if (!material || context.material.material != material || !(material->flags & 1) ||
      material->alpha != 255 || !material->texture ||
      context.material.texture_entry != material->texture || !material->texture->surface ||
      !polygon.uvs || !polygon.vertex_indices) {
    fixture_reject("original fixture polygon/material mismatch");
    return {};
  }
  const auto *surface = static_cast<const zvid::D3DTexture *>(material->texture->surface);
  if (surface->handle != texture || surface->type != 1) {
    fixture_reject("original fixture texture handle/type mismatch");
    return {};
  }
  // Cycled material identity and scrolling/animated UVs have no retained
  // island contract. A current supported cycle can still be visible-only.
  const bool retainable = !(material->flags & 6) && !material->cycle && !material->file_cycle &&
      !(model->count(8) & 0x1c);
  if(!retainable) fixture_reject("cycled/animated material is per-view only; vehicle retention unsupported");
  auto receipt=fixture_source_receipt(texture, context.material.polygon, retainable);
  if(definition->classification == mw34::native_fixtures::Classification::vehicle_headlamp &&
      (!retainable || !receipt)) return fixture_observation(key, {});
  const unsigned corners = polygon.flags & 255;
  if (corners < 3 || corners > mw34::native_fixtures::maximum_polygon_corners) {
    fixture_reject("unsupported original fixture polygon size");
    return {};
  }
  std::vector<mw34::native_fixtures::UvPoint> points;
  points.reserve(corners);
  const auto &world = context.fixture_world;
  for (unsigned corner = 0; corner < corners; ++corner) {
    const unsigned index = polygon.vertex_indices[corner];
    if (index >= model->count(0x14)) {
      fixture_reject("original fixture position index outside model");
      return {};
    }
    const auto *position = model->vertices + std::size_t(index) * 3;
    mw34::native_fixtures::UvPoint point{};
    for (unsigned row = 0; row < 3; ++row)
      point.position[row] = float(world[row * 4] * position[0] + world[row * 4 + 1] * position[1] +
                                  world[row * 4 + 2] * position[2] + world[row * 4 + 3]);
    point.u = polygon.uvs[corner * 2];
    point.v = polygon.uvs[corner * 2 + 1];
    points.push_back(point);
  }
  try {
    return fixture_observation(key, mw34::native_fixtures::triangulate_polygon(points,
        polygon.flags & 0x400 ? mw34::native_fixtures::Topology::strip
                              : mw34::native_fixtures::Topology::fan), false, std::move(receipt));
  } catch (const std::invalid_argument &error) {
    fixture_reject(error.what());
    return {};
  }
}

std::shared_ptr<const mw34::native_fixtures::Observation> capture_fixture_range(
    const cc::geometry::Resource &resource, const ::platform::ModelDrawContext &context,
    const cc::geometry::Range &range, int texture) {
  const bool tracing = fixture_trace_run().open();
  const bool may_be_fixture = fixture_producer_enabled() && local_active_ &&
      mw34::native_fixtures::match(fixture_visual_key(texture));
  if (!tracing && !may_be_fixture)
    return {}; // Nearly every surface of the world.
  VisualFloatScope guard;
  if (tracing) {
    const auto* node=static_cast<const zcls::Node*>(context.node);
    const auto* model=node ? node->model:nullptr;
    const auto* material=model && model->polygons && range.polygon<model->count(0x10) && model->count(0x10)<=4096
        ? model->polygons[range.polygon].material:nullptr;
    fixture_trace_native("native-direct",{model,material,material ? material->texture:nullptr,range.polygon},
        texture,&context,model && model->render_geometry.get()==&resource);
  }
  if (!may_be_fixture)
    return {};
  struct Restore {
    NativeBindingContext &destination;
    NativeBindingContext saved;
    ~Restore() { destination = std::move(saved); }
  } restore{native_context_, native_context_};
  native_context_ = {};
  const auto *node = static_cast<const zcls::Node *>(context.node);
  const auto *model = node ? node->model : nullptr;
  if (!model || model->render_geometry.get() != &resource || !model->polygons ||
      range.polygon >= model->count(0x10) || resource.source_polygons != model->count(0x10) ||
      resource.source_vertices != model->count(0x14)) {
    fixture_reject("direct geometry is not its current original fixture resource");
    return {};
  }
  const auto *material = model->polygons[range.polygon].material;
  native_context_.node = node;
  native_context_.model = model;
  native_context_.material = {model, material, material ? material->texture : nullptr, range.polygon};
  native_context_.material_active = true;
  fixture_model_scope(context);
  return capture_fixture_polygon(texture);
}

std::shared_ptr<const mw34::native_fixtures::Observation>
capture_fixture_prepared(const PreparedBatchDraw &source, int texture) {
  VisualFloatScope guard;
  if(fixture_trace_run().open()) fixture_trace_prepared(source,texture);
  if (!fixture_producer_enabled() || !local_active_ || !source.batch || !source.texture ||
      (source.batch->color >> 24) != 255)
    return {};
  const auto key = fixture_visual_key(texture);
  if (const auto *material = source.emission) {
    if (material->strength <= 0.f) return {};
    auto observation = std::make_shared<mw34::native_fixtures::Observation>();
    observation->key = key;
    observation->intensity = material->strength;
    observation->regions = material->regions;

    // Batch-local anchors use the same pose as the rendered triangles.
    for (std::size_t index = 0; index < material->anchors.size(); ++index) {
      const auto &anchor = material->anchors[index];
      if (anchor.radius <= 0.f || anchor.intensity <= 0.f) continue;

      const auto world_position = [&] {
        std::array<double, 3> position{};
        for (unsigned row = 0; row < position.size(); ++row) {
          const auto column = row * 4;
          position[row] = source.world[column] * anchor.position[0] +
                          source.world[column + 1] * anchor.position[1] +
                          source.world[column + 2] * anchor.position[2] +
                          source.world[column + 3];
        }
        return position;
      }();
      if (!std::all_of(world_position.begin(), world_position.end(), [](double coordinate) {
            return std::isfinite(coordinate) && std::abs(coordinate) <= 1e6;
          }))
        continue;
      const auto x = float(world_position[0]);
      const auto y = float(world_position[1]);
      const auto z = float(world_position[2]);
      mw34::effects::Light light;
      light.start = {x, y, z, anchor.radius};
      light.end = {x, y, z, 0.f};
      light.color = {anchor.color[0], anchor.color[1], anchor.color[2], anchor.intensity};

      observation->physical_lights.push_back({index, light});
    }

    return observation;
  }
  if (!mw34::native_fixtures::match(key))
    return {};
  const auto &vertices = source.cpu_vertices();
  if (vertices.size() % 3 || vertices.size() > mw34::native_fixtures::maximum_triangles * 3) {
    fixture_reject("prepared fixture exceeds triangle-list contract");
    return {};
  }
  std::vector<mw34::native_fixtures::UvPoint> triangles;
  triangles.reserve(vertices.size());
  for (const auto &vertex : vertices) {
    mw34::native_fixtures::UvPoint point{};
    for (unsigned row = 0; row < 3; ++row)
      point.position[row] = float(source.world[row * 4] * vertex[0] +
          source.world[row * 4 + 1] * vertex[1] + source.world[row * 4 + 2] * vertex[2] +
          source.world[row * 4 + 3]);
    point.u = vertex[6];
    point.v = vertex[7];
    triangles.push_back(point);
  }
  // Prepared batches can carry donor-bone attachment transforms that the
  // native ancestry receipt does not describe. Observe per-view; do not retain.
  auto receipt = source.batch->donor_indices.empty()
      ? fixture_source_receipt(texture, 0xffffffffU, false) : nullptr;
  return fixture_observation(key, triangles, true, std::move(receipt));
}

void apply_fixture_observation(vk::Draw &draw,
    const std::shared_ptr<const mw34::native_fixtures::Observation> &observation) {
  VisualFloatScope guard;
  if (!fixture_producer_enabled() || !local_active_ || !observation || !draw.count ||
      scene_.hud || scene_.frontend_canvas || draw.depth_only || draw.native_sky)
    return;
  const auto current=fixture_current_observation(*observation);
  if(!current) return;
  // Capture after the path's fog initialization and after copying any cached
  // draw. The returned index belongs to exactly this Scene, never its cache.
  apply_fixture_observation_emission(draw.push.fog, observation->intensity);
  draw.emission_index = scene_.emissions.capture(
      {float(observation->regions.size()), observation->intensity, 0, 0}, observation->regions);
  fixture_remember(observation);
  ++fixture_observations_;
}

std::shared_ptr<const mw34::native_fixtures::Observation> deferred_fixture_observation(int texture) {
  VisualFloatScope guard;
  if (!fixture_producer_enabled() || !local_active_ || texture < 0 ||
      std::size_t(texture) >= textures_.size())
    return {};
  if (!deferred_material_binding_)
    return capture_fixture_polygon(texture);
  const auto *binding = validated_deferred_binding(textures_[texture].surface_key, texture);
  return binding ? binding->fixture : nullptr;
}

// Producer-owned local light state; packets receive only the fixed Uniform.
mw34::effects::Catalog local_catalog_;
// Visual-only enhanced explosions catalog (#1049); empty when sharing
// local_catalog_ or when enhanced explosions are inactive.
mw34::effects::Catalog blast_own_catalog_;
bool blast_shares_local_catalog_{};
const char *blast_fallback_reason_{"none"};
bool blast_logged_state_valid_{};
bool blast_logged_requested_{};
bool blast_logged_effective_{};
const char *blast_logged_reason_{"none"};
mw34::effects::ObservedLights local_observed_;
// Big blasts seen starting, waiting for the game side (#939).
mw34::blasts::BlastTracker blast_tracker_;
// The wrecks burning now, for the game side's modern flames (#939).
mw34::blasts::FireTracker fire_tracker_;
// Effect scripts the game started over the run, by name (#939's exit log).
std::map<std::string, std::uint64_t> effect_scripts_;
// [BLAST] lines written so far; the log stops at 400 so a long fight cannot flood it.
unsigned blast_lines_logged_ = 0;
// The explosion flipbook sheets (#939, #1049): decoded asynchronously on valid
// request, prepared into texture handles on mission load, and ready only once
// all seven handles have completed GPU upload receipts.
enum class BlastSheetsState : std::uint8_t { not_started, loading, prepared, ready, failed };
BlastSheetsState blast_sheets_state_ = BlastSheetsState::not_started;
std::future<mw34::blasts::BlastSheetImages> blast_sheet_loading_;
std::array<int32_t, ::platform::kBlastSheetCount> blast_sheet_textures_{};
// Each fire animation frame's brightness, measured once per frame (#921).
mw34::effects::FlameBrightness local_flame_brightness_;
std::vector<mw34::effects::Candidate> local_native_;
std::vector<mw34::headlights::StockProfile> headlight_catalog_;
std::vector<mw34::effects::Candidate> headlight_candidates_;
// Ours (#895): the main world view's rocket nozzles, the frame they were
// seen, and the ids that keep each body's light steady while it flies.
std::vector<mw34::missile_exhaust::Nozzle> missile_nozzles_;
std::uint64_t missile_nozzles_frame_{};
mw34::missile_exhaust::StableIds missile_light_ids_;
mw34::headlights::PlayerState headlight_player_;
struct LiveHeadlightLensReceipt {
  std::uint64_t generation{};
  std::uintptr_t root{};
  std::string asset_name;
  std::string asset_sha256;
  std::string mesh_sha256;
  double fade{};
  std::vector<mw34::headlights::LiveLensMount> entries;
  bool active() const noexcept {
    return generation != 0 && root != 0 && fade > 0.0 && !entries.empty();
  }
  void clear() {
    generation = 0;
    root = 0;
    asset_name.clear();
    asset_sha256.clear();
    mesh_sha256.clear();
    fade = 0.0;
    entries.clear();
  }
} headlight_lens_receipt_;
unsigned headlight_key_{};
unsigned headlight_mouse_{};
bool headlight_key_suppressed_latch_{};
bool headlight_mouse_suppressed_latch_{};
std::size_t headlight_peak_{}, prepared_lens_peak_{};
bool replay_headlights_warned_{};
std::array<float, 6> local_projection_{};
std::array<float, 12> local_camera_{};
bool local_active_{};
double local_time_{};
std::uint64_t local_observations_{}, local_native_peak_{}, local_packet_peak_{};
// Weapon-glow draws left out because a vertex couldn't be placed (#859). Producer thread
// only, like the counters above; never reset, so each texture warns once per run.
mw34::effects::SkipReport local_skips_;

mw34::effects::Catalog compose_effect_catalog(const std::string &catalog_path) const {
  std::ifstream stream(std::filesystem::u8path(catalog_path), std::ios::binary);
  if (!stream)
    throw std::runtime_error("effect light catalog missing");
  auto composed = mw34::effects::read_catalog(stream);
  std::set<std::filesystem::path> catalog_paths{
      std::filesystem::u8path(catalog_path).lexically_normal()};
  if (environment_) {
    for (const auto &[region, resources] : environment_->resources) {
      const auto effects = resources.find(::platform::prepared::EnvironmentRole::effects);
      if (effects == resources.end())
        continue;
      const auto path = std::filesystem::u8path(effects->second).lexically_normal();
      if (!catalog_paths.insert(path).second)
        continue;
      std::ifstream pack(path, std::ios::binary);
      if (!pack)
        throw std::runtime_error("Selected pack effect light catalog missing");
      composed = mw34::effects::merge_catalogs(
          composed, mw34::effects::read_catalog(pack));
    }
  }
  return composed;
}

const mw34::effects::Catalog *active_blast_catalog() const {
  if (blast_shares_local_catalog_)
    return local_catalog_.empty() ? nullptr : &local_catalog_;
  return blast_own_catalog_.empty() ? nullptr : &blast_own_catalog_;
}

void local_lights_load() {
  if (bridge_config_.effect_lights) {
    VisualFloatScope guard;
    if (!lighting_.enabled || bridge_config_.effect_light_catalog.empty())
      throw std::runtime_error("Local lights require lighting and a catalog");
    local_catalog_ = compose_effect_catalog(bridge_config_.effect_light_catalog);
    local_flame_brightness_.clear();
    if (bridge_config_.mech_headlights) {
      if (bridge_config_.stock_headlights.empty()) {
        MW3_LOG(I, "[HEADLIGHTS] inactive: no stock catalog selected\n");
      } else {
        std::ifstream catalog(std::filesystem::u8path(bridge_config_.stock_headlights),
                              std::ios::binary);
        if (!catalog)
          throw std::runtime_error("Headlights: cannot open stock catalog");
        headlight_catalog_ = mw34::headlights::read_stock_catalog(catalog);
        if (bridge_config_.headlight_bindings.empty()) {
          MW3_LOG(I, "[HEADLIGHTS] inactive: no input binding selected\n");
        } else {
          std::ifstream bindings(std::filesystem::u8path(bridge_config_.headlight_bindings));
          const auto binding = ::platform::HeadlightBinding::read(bindings, zin::kKeys);
          headlight_key_ = binding.key;
          headlight_mouse_ = binding.mouse;
          if ((!headlight_key_ && !headlight_mouse_) || headlight_catalog_.empty())
            MW3_LOG(I, "[HEADLIGHTS] inactive: no keyboard or mouse binding, or no stock profile\n");
        }
      }
    }
  } else if (bridge_config_.mech_headlights) {
    MW3_LOG(I, "[HEADLIGHTS] inactive: local lights disabled\n");
  }

  // Enhanced explosions (#1049): optional visual consumer, independent of
  // dynamic lighting. Share the composed lighting catalog when the normalized
  // paths agree; otherwise compose separately and retain stock on failure
  // without disabling working effect lights.
  blast_own_catalog_.clear();
  blast_shares_local_catalog_ = false;
  blast_fallback_reason_ = "none";
  if (bridge_config_.enhanced_explosions_catalog.empty())
    return;
  VisualFloatScope guard;
  try {
    const auto visual_path =
        std::filesystem::u8path(bridge_config_.enhanced_explosions_catalog).lexically_normal();
    blast_shares_local_catalog_ =
        bridge_config_.effect_lights && !local_catalog_.empty() &&
        std::filesystem::u8path(bridge_config_.effect_light_catalog).lexically_normal() == visual_path;
    if (!blast_shares_local_catalog_) {
      std::ifstream probe(visual_path, std::ios::binary);
      if (!probe) {
        blast_fallback_reason_ = "catalog-missing";
        return;
      }
      probe.close();
      blast_own_catalog_ = compose_effect_catalog(bridge_config_.enhanced_explosions_catalog);
    }
    const auto &catalog = blast_shares_local_catalog_ ? local_catalog_ : blast_own_catalog_;
    if (std::none_of(catalog.begin(), catalog.end(), [](const auto &entry) {
          return mw34::blasts::is_blast(entry.second);
        })) {
      blast_shares_local_catalog_ = false;
      blast_own_catalog_.clear();
      blast_fallback_reason_ = "catalog-no-blasts";
    }
  } catch (const std::exception &) {
    blast_own_catalog_.clear();
    blast_fallback_reason_ = "catalog-invalid";
  }
}

uint32_t headlight_wheel_mask() const override {
  return ::platform::HeadlightBinding::wheel_mask(headlight_mouse_);
}

bool wants_player_headlight_ticks() const override {
  return (headlight_key_ || headlight_mouse_) && !headlight_catalog_.empty() && !current_mission_id_.empty();
}

bool headlight_lens_producer_enabled() const {
  return lighting_.enabled && bridge_config_.effect_lights &&
         bridge_config_.mech_headlights && !headlight_catalog_.empty();
}

mw34::headlights::LensPayload
capture_headlight_lenses(const ::platform::ModelDrawContext &context,
                         std::string_view mesh_sha256 = {}) {
  VisualFloatScope guard;
  if (!headlight_lens_producer_enabled() || !local_active_ || scene_.hud ||
      scene_.frontend_canvas || geometry_debug_ || lab_preview_lighting_ ||
      !headlight_lens_receipt_.active() || mesh_sha256 != headlight_lens_receipt_.mesh_sha256)
    return {};
  if (producer_view_.present &&
      producer_view_.purpose != ::platform::ProducerPurpose::MainWorld)
    return {};
  if (headlight_lens_receipt_.generation != headlight_player_.owner.generation ||
      headlight_lens_receipt_.root != headlight_player_.owner.root)
    return {};
  const double fade = headlight_player_.owner.envelope.current;
  if (!(fade > 0.0 && fade <= 1.0))
    return {};
  if (!context.ordinary || context.morphing || context.overlay ||
      context.opacity != 1.f || !context.model_to_world)
    return {};
  for (unsigned index = 0; index < 12; ++index)
    if (!std::isfinite(context.model_to_world[index]))
      return {};
  const auto *node = static_cast<const zcls::Node *>(context.node);
  if (!node || !node->source_asset ||
      node->source_asset->name != headlight_lens_receipt_.asset_name ||
      node->source_asset->member_sha256 != headlight_lens_receipt_.asset_sha256)
    return {};

  std::vector<std::uintptr_t> live_ancestry;
  live_ancestry.reserve(8);
  const zcls::Node *curr = node;
  while (curr) {
    const auto id = reinterpret_cast<std::uintptr_t>(curr);
    if (std::find(live_ancestry.begin(), live_ancestry.end(), id) != live_ancestry.end())
      return {};
    live_ancestry.push_back(id);
    if (id == headlight_lens_receipt_.root) {
      if (!curr->source_asset_root)
        return {};
      break;
    }
    if (live_ancestry.size() >= 64 || curr->source_asset_root ||
        curr->parent_count() != 1 || !curr->parents || !curr->parents[0])
      return {};
    const zcls::Node *parent = curr->parents[0];
    if (parent->source_asset != node->source_asset)
      return {};
    curr = parent;
  }
  if (live_ancestry.empty() || live_ancestry.back() != headlight_lens_receipt_.root)
    return {};

  if (!mesh_sha256.empty()) {
    std::vector<mw34::headlights::LensEmitter> lenses;
    for (const auto &mount : headlight_lens_receipt_.entries)
      if (mount.prepared_lens && !headlight_player_.owner.retired_emitters.count(mount.lamp.id))
        lenses.push_back(*mount.prepared_lens);
    const auto payload = mw34::headlights::pack_lens_payload(lenses, true);
    return payload ? *payload : mw34::headlights::LensPayload{};
  }

  const auto matched = mw34::headlights::match_live_lens_mounts(
      live_ancestry, headlight_lens_receipt_.root, headlight_lens_receipt_.entries,
      headlight_player_.owner.retired_emitters);
  if (matched.empty())
    return {};

  std::map<std::string, std::optional<::platform::prepared::Matrix>> attachment_poses;
  std::vector<mw34::headlights::LensEmitter> lenses;
  lenses.reserve(matched.size());
  for (std::size_t index : matched) {
    const auto &entry = headlight_lens_receipt_.entries[index];
    auto pose_it = attachment_poses.find(entry.lamp.attachment);
    if (pose_it == attachment_poses.end()) {
      pose_it = attachment_poses
                    .emplace(entry.lamp.attachment,
                             original_headlight_socket(context, entry.lamp.attachment, nullptr))
                    .first;
    }
    if (!pose_it->second)
      continue;
    if (auto emitter = mw34::headlights::lens_emitter(entry.lamp, *pose_it->second, fade,
                                                      entry.stable_id))
      lenses.push_back(*emitter);
  }
  const auto packed = mw34::headlights::pack_lens_payload(lenses);
  return packed ? *packed : mw34::headlights::LensPayload{};
}

void capture_native_headlight_lenses(const ::platform::ModelDrawContext &context) {
  native_context_.headlight_lenses = capture_headlight_lenses(context);
  if (!native_context_.headlight_lenses.empty()) {
    native_context_.headlight_lens_generation = headlight_lens_receipt_.generation;
    native_context_.headlight_lens_root = headlight_lens_receipt_.root;
    native_context_.headlight_lens_view = producer_view_;
  }
}

mw34::headlights::LensPayload deferred_headlight_lens_payload(int texture) {
  VisualFloatScope guard;
  if (!headlight_lens_producer_enabled() || !local_active_ ||
      !headlight_lens_receipt_.active() || texture < 0 ||
      std::size_t(texture) >= textures_.size())
    return {};
  if (producer_view_.present &&
      producer_view_.purpose != ::platform::ProducerPurpose::MainWorld)
    return {};
  if (!deferred_material_binding_) {
    if (native_context_.headlight_lenses.empty())
      return {};
    if (native_context_.headlight_lens_generation != headlight_lens_receipt_.generation ||
        native_context_.headlight_lens_root != headlight_lens_receipt_.root ||
        !::platform::same_producer_view_bits(native_context_.headlight_lens_view,
                                             producer_view_))
      return {};
    return native_context_.headlight_lenses;
  }
  // Deferred path validates only actual lens receipts and never falls back to
  // an unrelated model scope on rejection or absence.
  const auto *raw = dynamic_cast<const NativeDeferredBinding *>(
      deferred_material_binding_.get());
  if (!raw || raw->headlight_lenses.empty())
    return {};
  const auto *binding =
      validated_deferred_binding(textures_[texture].surface_key, texture);
  if (!binding || binding->headlight_lenses.empty())
    return {};
  if (binding->headlight_lens_generation != headlight_lens_receipt_.generation ||
      binding->headlight_lens_root != headlight_lens_receipt_.root ||
      !::platform::same_producer_view_bits(binding->headlight_lens_view,
                                           producer_view_))
    return {};
  return binding->headlight_lenses;
}

void apply_headlight_lens_payload(vk::Draw &draw,
                                  const mw34::headlights::LensPayload &payload,
                                  bool prepared = false) {
  if (payload.empty())
    return;
  VisualFloatScope guard;
  if (!headlight_lens_producer_enabled() || !local_active_ ||
      !draw.count || scene_.hud || scene_.frontend_canvas || draw.depth_only ||
      draw.native_sky || (draw.prepared_model && !prepared) || draw.geometry_debug_normals ||
      geometry_debug_ || lab_preview_lighting_)
    return;
  if (draw.producer_view.present &&
      draw.producer_view.purpose != ::platform::ProducerPurpose::MainWorld)
    return;
  // Existing UV fixture observation executes first and wins its slot.
  if (draw.emission_index != mw34::submission::DrawEmissions::none ||
      draw.push.fog[3] > 1.f)
    return;
  if (!draw.model && !draw.sun_tl)
    return;
  if (draw.model && (!draw.model->sun_eligible || draw.model->world))
    return;
  if (payload.count > mw34::headlights::max_lens_count ||
      payload.params[0] != 0.f || payload.params[1] != 0.f ||
      payload.params[2] <= 0.5f || payload.params[3] != (prepared ? 1.f : 0.f))
    return;
  draw.emission_index = scene_.emissions.capture(
      payload.params,
      std::span<const mw34::submission::DrawEmissions::Float4>(
          payload.rows.data(), payload.row_count()));
  if (prepared && draw.emission_index != mw34::submission::DrawEmissions::none)
    prepared_lens_peak_ = std::max(prepared_lens_peak_, payload.count);
}

std::optional<::platform::prepared::Matrix>
resolve_headlight_pose(const ::platform::ModelDrawContext &context,
                       const mw34::headlights::Lamp &lamp,
                       std::vector<std::uintptr_t> *ancestry) {
  if (lamp.space == "donor_bone")
    return prepared_.donor_headlight_socket(context, lamp.attachment, ancestry);
  if (lamp.space == "mesh_batch") {
    // The catalog reader bounds and validates the decimal batch index.
    std::size_t batch = 0;
    for (const auto digit : lamp.attachment)
      batch = batch * 10 + std::size_t(digit - '0');
    return prepared_.batch_headlight_socket(context, batch, ancestry);
  }
  return original_headlight_socket(context, lamp.attachment, ancestry);
}

void player_headlight_tick(const ::platform::PlayerHeadlightTick &tick) override {
  VisualFloatScope guard;
  headlight_candidates_.clear();
  headlight_lens_receipt_.clear();
  const auto *node = static_cast<const zcls::Node *>(tick.node);
  const auto *asset = node && node->source_asset_root ? node->source_asset.get() : nullptr;
  const auto mesh_sha256 = asset ? prepared_.headlight_mesh_identity(asset->name) : std::string_view{};
  const auto *profile = asset ? mw34::headlights::match_headlight_profile(
      headlight_catalog_, asset->name, asset->member_sha256, mesh_sha256) : nullptr;
  const auto &input = zin::state();
  const bool key_ready = headlight_key_ && input.kbd_ready;
  const bool mouse_ready = headlight_mouse_ && input.mouse_ready && input.di;
  const bool allowed = profile && tick.dt >= 0 && (key_ready || mouse_ready) && !input.char_callback;
  if (!allowed || tick.shutdown || tick.generation != headlight_player_.owner.generation) {
    headlight_key_suppressed_latch_ = false;
    headlight_mouse_suppressed_latch_ = false;
  }
  bool pressed = false;
  if (allowed && !tick.shutdown) {
    const auto key = key_ready ? zin::key_state(headlight_key_) : 0;
    const bool key_raw = (key & (zin::kPressed | zin::kHeld)) && !(key & zin::kReleased);
    const bool key_down = ::platform::headlight_input_down(
        key_raw, input.di && input.di->key_suppressed(headlight_key_ & 255),
        headlight_key_suppressed_latch_) && input.modifiers == (headlight_key_ & 0x700);
    const bool mouse_down = ::platform::headlight_input_down(
        mouse_ready && input.di->mouse_input_down(headlight_mouse_),
        mouse_ready && input.di->mouse_suppressed(headlight_mouse_),
        headlight_mouse_suppressed_latch_);
    pressed = key_down || mouse_down;
  }
  headlight_player_.update(tick.generation, reinterpret_cast<std::uintptr_t>(node),
                           tick.tick, std::max(0.0f, tick.dt), tick.shutdown, pressed,
                           allowed);
  const auto intensity = headlight_player_.owner.envelope.current;
  if (!profile || intensity <= 0)
    return;
  zmth::Mat34 world;
  zmth::push(&world);
  zmth::load_identity();
  const auto transformed = zcls::node_to_world(const_cast<zcls::Node *>(node), 1);
  zmth::pop();
  if (transformed)
    return;
  ::platform::ModelDrawContext context{};
  context.node = node;
  context.model_to_world = world.m;
  context.ordinary = true;
  const bool lens_profile =
      headlight_lens_producer_enabled() &&
      profile->lamps.size() <= mw34::headlights::max_lens_count &&
      headlight_player_.owner.generation != 0 && headlight_player_.owner.root != 0 && asset;
  for (std::size_t i = 0; i < profile->lamps.size(); ++i) {
    const auto &lamp = profile->lamps[i];
    if (headlight_player_.owner.retired_emitters.count(lamp.id))
      continue;
    std::vector<std::uintptr_t> ancestry;
    const auto pose = resolve_headlight_pose(context, lamp, &ancestry);
    if (!pose)
      continue;
    std::uintptr_t mount_node = 0;
    bool ancestry_rooted = false;
    if (context.ordinary && !ancestry.empty()) {
      mount_node = ancestry.front();
      ancestry_rooted = ancestry.back() == headlight_player_.owner.root;
      headlight_player_.owner.source_ancestry[lamp.id] = std::move(ancestry);
    }
    const std::uint64_t stable_id = (1ULL << 63) + i;
    // Native fixture IDs occupy the low range, while weapons have a separate namespace.
    if (auto candidate = mw34::headlights::spotlight(lamp, *pose, intensity, stable_id)) {
      if (lens_profile && (profile->replacement || lamp.space == "guest_node") &&
          mount_node != 0 && ancestry_rooted &&
          headlight_lens_receipt_.entries.size() < mw34::headlights::max_lens_count) {
        candidate->cone[3] = profile->replacement ? 2.f : 1.f;
        std::optional<mw34::headlights::LensEmitter> prepared_lens;
        if (profile->replacement)
          prepared_lens = mw34::headlights::lens_emitter(
              lamp, *pose, intensity, stable_id, mw34::headlights::lens_radius,
              mw34::headlights::lens_depth_tolerance, true);
        headlight_lens_receipt_.entries.push_back({lamp, mount_node, stable_id, prepared_lens});
      }
      headlight_candidates_.push_back(*candidate);
    }
  }
  if (!headlight_lens_receipt_.entries.empty()) {
    headlight_lens_receipt_.generation = headlight_player_.owner.generation;
    headlight_lens_receipt_.root = headlight_player_.owner.root;
    headlight_lens_receipt_.asset_name = asset->name;
    headlight_lens_receipt_.asset_sha256 = asset->member_sha256;
    headlight_lens_receipt_.mesh_sha256 = mesh_sha256;
    headlight_lens_receipt_.fade = intensity;
  }
  headlight_peak_ = std::max(headlight_peak_, headlight_candidates_.size());
}

void replay_headlights(const void *const *nodes, std::size_t count) override {
  VisualFloatScope guard;
  headlight_candidates_.clear();
  headlight_lens_receipt_.clear();
  // Unlike the player's lamps this needs no campaign mission id: arena maps have none.
  if (headlight_catalog_.empty()) {
    if (count && !replay_headlights_warned_) {
      std::fprintf(stderr, "[HEADLIGHTS] replay: no stock headlight catalog loaded\n");
      replay_headlights_warned_ = true;
    }
    return;
  }
  // Player lamps use ids from 1 << 63 + lamp; each replayed mech gets its own
  // block of 64 so no two mechs' lamps share an id.
  constexpr std::uint64_t kReplayLampBase = (1ULL << 63) + (1ULL << 32);
  for (std::size_t mech = 0; mech < count; ++mech) {
    const auto *node = static_cast<const zcls::Node *>(nodes[mech]);
    if (!node)
      continue;
    const auto *asset = node->source_asset_root ? node->source_asset.get() : nullptr;
    const auto mesh_sha256 = asset ? prepared_.headlight_mesh_identity(asset->name) : std::string_view{};
    const auto *profile = asset ? mw34::headlights::match_headlight_profile(
        headlight_catalog_, asset->name, asset->member_sha256, mesh_sha256) : nullptr;
    if (!profile)
      continue;
    zmth::Mat34 world;
    zmth::push(&world);
    zmth::load_identity();
    const auto transformed = zcls::node_to_world(const_cast<zcls::Node *>(node), 1);
    zmth::pop();
    if (transformed)
      continue;
    ::platform::ModelDrawContext context{};
    context.node = node;
    context.model_to_world = world.m;
    context.ordinary = true;
    for (std::size_t i = 0; i < profile->lamps.size() && i < 64; ++i) {
      const auto &lamp = profile->lamps[i];
      const auto pose = resolve_headlight_pose(context, lamp, nullptr);
      if (!pose)
        continue;
      if (auto candidate =
              mw34::headlights::spotlight(lamp, *pose, 1.0f, kReplayLampBase + mech * 64 + i))
        headlight_candidates_.push_back(*candidate);
    }
  }
  headlight_peak_ = std::max(headlight_peak_, headlight_candidates_.size());
}

void retire_headlight_node(std::uintptr_t node) override {
  headlight_player_.owner.retire_node(node, headlight_player_.owner.generation);
  if (!headlight_lens_receipt_.active())
    return;
  if (headlight_lens_receipt_.generation != headlight_player_.owner.generation ||
      headlight_player_.owner.root == 0 || node == headlight_lens_receipt_.root) {
    headlight_lens_receipt_.clear();
    return;
  }
  auto &entries = headlight_lens_receipt_.entries;
  entries.erase(
      std::remove_if(entries.begin(), entries.end(),
                     [&](const mw34::headlights::LiveLensMount &entry) {
                       return entry.mount_node == node ||
                              headlight_player_.owner.retired_emitters.count(entry.lamp.id) != 0;
                     }),
      entries.end());
  if (entries.empty())
    headlight_lens_receipt_.clear();
}

void local_lights_clear() {
  fixture_retained_.clear();
  fixture_view_.clear();
  local_fixture_sources_.clear();
  headlight_player_ = {};
  headlight_lens_receipt_.clear();
  headlight_key_suppressed_latch_ = false;
  headlight_mouse_suppressed_latch_ = false;
  headlight_candidates_.clear();
  local_observed_.clear();
  blast_tracker_.clear();
  fire_tracker_.clear();
  local_native_.clear();
  local_active_ = false;
  local_camera_ = {};
  local_projection_ = {};
  local_time_ = 0.0;
}

void local_lights_begin() {
  fixture_view_.clear();
  local_fixture_sources_.clear();
  local_active_ = false;
  local_native_.clear();
  sync_freed_texture_receipts();
  // The strict warm-up views populate render resources only. Their camera
  // and wall-clock time must not seed the tick-zero lighting selection.
  if (benchmark_run_ && benchmark_run_->strict() && !benchmark_run_->armed())
    return;
  // A multiplayer or IA map has no campaign profile. Admit its camera's
  // world pass, since the preceding fade and tint passes have no projection.
  const bool need_lights = bridge_config_.effect_lights;
  const bool need_blasts = wants_modern_blasts();
  if ((!need_lights && !need_blasts) ||
      (current_mission_id_.empty() &&
       !(mission_world_loaded_ && zvid::capture_producer_view().present)))
    return;
  VisualFloatScope guard;
  const auto p = zmth::projection();
  local_projection_ = {p.near_z, p.fx_near, p.fy_near, p.cx, p.cy, p.far_z};
  if (!std::isfinite(local_projection_[0]) ||
      !std::isfinite(local_projection_[1]) ||
      !std::isfinite(local_projection_[2]) ||
      !std::isfinite(local_projection_[3]) ||
      !std::isfinite(local_projection_[4]) ||
      !std::isfinite(local_projection_[5]))
    throw std::runtime_error("Local lights: non-finite projection");
  if (local_projection_[0] <= 0.0f || local_projection_[1] <= 0.0f ||
      local_projection_[2] <= 0.0f || local_projection_[5] <= 0.0f)
    throw std::runtime_error("Local lights: invalid projection");
  const float *m = zmth::view().camera.m;
  local_camera_ = {m[0], m[3],  m[6], m[9], m[1], m[4],
                   m[7], m[10], m[2], m[5], m[8], m[11]};
  for (float v : local_camera_)
    if (!std::isfinite(v))
      throw std::runtime_error("Local lights: invalid camera");
  local_time_ = benchmark_time_.value_or(ztimer::state().total_scaled);
  if (!std::isfinite(local_time_) || local_time_ < 0.0)
    throw std::runtime_error("Local lights: invalid time");
  if (need_lights && bridge_config_.fixture_lights) {
    local_native_ = mw34::effects::collect_native_lights(zmod::light_list());
    local_native_peak_ = std::max(local_native_peak_,
                                  static_cast<uint64_t>(local_native_.size()));
  }
  local_active_ = true;
}

// Observes one world sprite draw for lighting and/or enhanced explosions (#939, #1049).
// Returns true only when the sprite is an accepted blast or wreck-fire replacement
// that the caller should suppress from the stock draw list.
bool local_lights_observe(const TLVertex *vertices, int count,
                          const DrawState &state) {
  // These come first: they rule out most draws, and wants_modern_blasts looks up every
  // explosion sheet.
  if (!local_active_ || state.sharp || state.texture < 0 ||
      state.texture >= static_cast<int>(textures_.size()) || count <= 0)
    return false;
  const bool lights_on = bridge_config_.effect_lights && !local_catalog_.empty();
  const bool blasts_on = wants_modern_blasts();
  if (!lights_on && !blasts_on) return false;
  const auto &slot = textures_[state.texture];
  const mw34::effects::Emitter *light_emitter = nullptr;
  if (lights_on) {
    const auto it = local_catalog_.find(slot.surface_key);
    if (it != local_catalog_.end())
      light_emitter = &it->second;
  }
  const mw34::effects::Emitter *blast_emitter = nullptr;
  if (blasts_on) {
    if (const auto *catalog = active_blast_catalog()) {
      const auto it = catalog->find(slot.surface_key);
      if (it != catalog->end() &&
          (mw34::blasts::is_blast(it->second) ||
           mw34::blasts::is_burning_fire(it->second)))
        blast_emitter = &it->second;
    }
  }
  if (!light_emitter && !blast_emitter) {
    return false;
  }
  if (!vertices || count > 1024) {
    throw std::runtime_error("local_lights_observe: invalid vertex buffer");
  }
  VisualFloatScope guard;
  std::vector<mw34::effects::Point> points;
  points.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    mw34::effects::Point point{};
    const auto failure = mw34::effects::try_reconstruct(
        vertices[i].sx, vertices[i].sy, vertices[i].sz, local_projection_,
        local_camera_, point);
    if (failure != mw34::effects::PlaceFailure::none) {
      // One unplaceable vertex leaves this draw's glow out instead of ending the
      // game (#859); the warning names the texture so the cause can be found.
      // Unnamed textures fall back to their handle, so each still warns once.
      if (light_emitter) {
        const std::string &name = slot.name;
        const std::string texture_name =
            name.empty() ? "handle " + std::to_string(state.texture) : name;
        // SkipReport already deduplicates; a call-site throttle would lose first warnings.
        if (local_skips_.first(texture_name))
          sdlfe::log::line(sdlfe::log::Level::warn, "%s",
                          mw34::effects::skip_message("weapon-glow", texture_name, i, count,
                                                     vertices[i].sx, vertices[i].sy,
                                                     vertices[i].sz, failure)
                              .c_str());
      }
      return false;
    }
    points.push_back(point);
  }
  if (light_emitter) {
    // A fire's or explosion's light follows how bright the frame now showing
    // is (#921). The slot holds that frame's pixels; its key names the frame.
    double flame_share = 1.0;
    if (light_emitter->kind == mw34::effects::kFlameCatalogKind) {
      // Unpacking the texels costs a copy, and only a frame's first draw reads them.
      std::vector<std::uint32_t> texels;
      if (local_flame_brightness_.needs_pixels(slot.surface_key))
        texels = slot.pixels.expand();
      flame_share = local_flame_brightness_.share(slot.surface_key, *light_emitter, texels);
    }
    local_observed_.observe(*light_emitter, points, local_time_, flame_share);
    ++local_observations_;
  }
  if (blast_emitter) {
    // A big blast or wreck-fire frame: track and suppress only when accepted (#939, #1049).
    const auto sprite = mw34::blasts::sprite_size(points);
    blast_tracker_.count_look(*blast_emitter, sprite);
    if (mw34::blasts::is_blast(*blast_emitter))
      return blast_tracker_.observe(sprite, local_time_);
    if (mw34::blasts::is_burning_fire(*blast_emitter))
      return fire_tracker_.observe(sprite, local_time_);
  }
  return false;
}

void local_lights_attach(vk::Scene &target) {
  target.effect_lights = {};
  if (!bridge_config_.effect_lights || !local_active_ || target.hud ||
      target.frontend_canvas) {
    return;
  }
  VisualFloatScope guard;
  std::vector<mw34::effects::Candidate> sources = local_native_;
  auto candidates = local_observed_.candidates(local_time_);
  sources.insert(sources.end(), headlight_candidates_.begin(), headlight_candidates_.end());
  // Ours (#895): the nearest rocket nozzles, while the world view still
  // reports them (this frame or the last; a menu or a mission change ends it).
  if (bridge_config_.missile_exhaust && !missile_nozzles_.empty() &&
      presented_frames_.load() - missile_nozzles_frame_ <= 1) {
    const mw34::effects::Point nozzle_eye = {local_camera_[3], local_camera_[7], local_camera_[11]};
    const auto rockets = mw34::missile_exhaust::nozzle_lights(missile_nozzles_, nozzle_eye);
    sources.insert(sources.end(), rockets.begin(), rockets.end());
  }
  // Keep within the ranker's 384-source cap without unsigned wraparound.
  const std::size_t room = sources.size() < 384 ? 384 - sources.size() : 0;
  const auto observed_count = std::min(candidates.size(), room);
  sources.insert(sources.end(), candidates.begin(), candidates.begin() + observed_count);
  fixture_refresh_sources(); // Revalidate lifetime/pose after all late producers.
  mw34::effects::Point eye = {local_camera_[3], local_camera_[7], local_camera_[11]};
  // At most48 fixtures can enter64 slots with the existing16-slot weapon
  // reserve. Preselect them with the same ranker; discarded fixtures cannot
  // enter the combined result. A full weapon frame leaves no fixture slots.
  if (candidates.size() < mw34::effects::capacity) {
    const auto fixtures = mw34::effects::rank_frame_lights(
        local_fixture_sources_.candidates(), eye, mw34::effects::capacity,
        mw34::effects::kWeaponReserve);
    const auto fixture_room = sources.size() < 384 ? 384 - sources.size() : 0;
    const auto count = std::min(std::size_t(fixtures.params[0]), fixture_room);
    for (std::size_t index = 0; index < count; ++index) {
      mw34::effects::Candidate fixture{};
      fixture.source = (1ULL << 62) + index + 1;
      fixture.light = fixtures.lights[index];
      fixture.cone = fixtures.cones[index];
      sources.push_back(fixture);
    }
  }
  target.effect_lights = mw34::effects::rank_frame_lights(
      sources, eye, mw34::effects::capacity, mw34::effects::kWeaponReserve);
  if (benchmark_run_ && benchmark_run_->armed()) {
    // Use the weapon prefix, so steady fixture lights cannot mask a missing effect.
    benchmark_effects_.lights = std::max(benchmark_effects_.lights,
                                        static_cast<unsigned>(target.effect_lights.params[1]));
  }
  local_packet_peak_ =
      std::max(local_packet_peak_,
               static_cast<std::uint64_t>(target.effect_lights.params[0]));
}

void local_lights_report() {
  if (!bridge_config_.effect_lights) {
    return;
  }
  MW3_LOG(
      I,
      "[LOCAL_LIGHTS] observations=%llu native_peak=%llu packet_peak=%llu "
      "skipped=%llu\n",
      static_cast<unsigned long long>(local_observations_),
      static_cast<unsigned long long>(local_native_peak_),
      static_cast<unsigned long long>(local_packet_peak_),
      static_cast<unsigned long long>(local_skips_.count()));
  MW3_LOG(I, "[NATIVE_FIXTURES] observations=%llu rejected=%llu vehicle_pending=%llu\n",
      (unsigned long long)fixture_observations_, (unsigned long long)fixture_rejections_,
      (unsigned long long)fixture_vehicle_pending_);
  MW3_LOG(I, "[NATIVE_FIXTURE_LIFETIME] retained_peak=%llu expired=%llu evicted=%llu\n",
      (unsigned long long)fixture_retained_peak_,(unsigned long long)fixture_expired_,
      (unsigned long long)fixture_evictions_);
  if (bridge_config_.mech_headlights)
    MW3_LOG(I, "[HEADLIGHTS] candidate_peak=%zu\n", headlight_peak_);
  if (prepared_lens_peak_)
    MW3_LOG(I, "[HEADLIGHTS] replacement_lens_peak=%zu\n", prepared_lens_peak_);
}
