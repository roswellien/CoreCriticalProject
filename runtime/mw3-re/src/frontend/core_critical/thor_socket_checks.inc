// thor_socket_checks.inc

void check_thor_socket() {
  namespace ts = cc_mw3_re::thor_socket;

  // 1. CLI option parser: valid values, duplicates, malformed digests and coordinates.
  {
    const std::string sha_a(64, 'a');
    const std::string sha_b(64, 'b');
    const std::string sha_upper = std::string(63, 'a') + 'A';
    const std::string sha_short(63, 'c');
    const std::string sha_long(65, 'c');
    const std::string sha_bad = std::string(63, 'd') + 'g';

    auto parse_args = [](const std::vector<const char *> &args,
                         std::optional<ts::Config> &target,
                         std::string *error = nullptr) {
      int index = 0;
      return ts::parse_cli_option(static_cast<int>(args.size()), args.data(), &index, target,
                                  error) &&
             index == static_cast<int>(args.size()) - 1;
    };

    std::optional<ts::Config> parsed;
    std::string error;
    require(parse_args({"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "+1.25", "-2.5", "0.5"},
                       parsed, &error),
            "Valid --cc-thor-socket option was rejected");
    require(parsed.has_value() && parsed->sha256_lod0 == sha_a && parsed->sha256_lod1 == sha_b &&
                std::abs(parsed->local_offset[0] - 1.25f) < 1e-6f &&
                std::abs(parsed->local_offset[1] + 2.5f) < 1e-6f &&
                std::abs(parsed->local_offset[2] - 0.5f) < 1e-6f,
            "Parsed --cc-thor-socket values did not match input");

    // Duplicate option must be rejected even when Core Critical is disabled.
    require(!parse_args({"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "1", "0", "0"}, parsed,
                        &error),
            "Duplicate --cc-thor-socket option was not rejected");

    // Norm boundary: norm == 10 is accepted, norm == 0 and norm > 10 are rejected.
    {
      std::optional<ts::Config> boundary;
      require(parse_args({"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "10", "0", "0"},
                         boundary),
              "Boundary norm 10 should be accepted by --cc-thor-socket");
    }
    const std::vector<std::vector<const char *>> invalid_cases{
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "1", "2"},
        {"--cc-thor-socket", sha_a.c_str(), sha_a.c_str(), "1", "0", "0"},
        {"--cc-thor-socket", sha_upper.c_str(), sha_b.c_str(), "1", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_short.c_str(), "1", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_long.c_str(), "1", "0", "0"},
        {"--cc-thor-socket", sha_bad.c_str(), sha_b.c_str(), "1", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "0", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "10.01", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "6", "6", "6"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "nan", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "inf", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "-inf", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "1.0x", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "+-1", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "0x1p0", "0", "0"},
        {"--cc-thor-socket", sha_a.c_str(), sha_b.c_str(), "", "0", "0"},
    };
    for (const auto &bad : invalid_cases) {
      std::optional<ts::Config> rejected;
      int idx = 0;
      require(!ts::parse_cli_option(static_cast<int>(bad.size()), bad.data(), &idx, rejected) &&
                  !rejected.has_value(),
              "Malformed --cc-thor-socket option was not rejected");
    }
  }

  // Helpers to build synthetic BWMESH6 Thor close/far meshes and BWTEX1 textures.
  struct BatchSpec {
    std::string owner = "torso";
    std::string visibility = "torso";
    std::uint32_t vertices = 3;
    std::string placement_frame;
    std::array<float, 3> placement_offset{};
  };

  auto build_bwmesh6 = [](const std::vector<BatchSpec> &batches, unsigned version = 6) {
    prepared_fixture::Bytes out;
    out.value = std::string("BWMESH") + static_cast<char>('0' + version) + '\0';
    out.u32(static_cast<std::uint32_t>(batches.size()));
    for (const auto &batch : batches) {
      out.name(batch.owner.c_str());
      if (version != 1)
        out.name(batch.visibility.c_str());
      if (version == 3 || version == 5 || version == 6) {
        out.name(batch.placement_frame.c_str());
        for (const float v : batch.placement_offset)
          out.f32(v);
      }
      if (version == 5 || version == 6) {
        out.name("");
        out.f32(0.f);
        out.f32(0.f);
        out.f32(0.f);
      }
      if (version == 6) {
        out.name("");
        out.f32(0.f);
        out.f32(0.f);
        out.f32(0.f);
      }
      out.u32(batch.vertices);
      out.u32(0xffffffffu);
      for (std::uint32_t v = 0; v < batch.vertices; ++v) {
        const float px = static_cast<float>(v % 3);
        const float py = static_cast<float>((v / 3) % 3);
        out.f32(px);
        out.f32(py);
        out.f32(0.f);
        out.f32(0.f);
        out.f32(0.f);
        out.f32(1.f);
        out.f32(0.f);
        out.f32(0.f);
      }
    }
    return out.value;
  };

  auto build_bwtex1 = [](std::size_t batch_count) {
    prepared_fixture::Bytes out;
    out.value.assign("BWTEX1\0\0", 8);
    out.u32(static_cast<std::uint32_t>(batch_count));
    out.u32(1u);
    for (std::size_t i = 0; i < batch_count; ++i)
      out.u32(0u);
    out.name("thor_mat");
    out.u32(1u);
    out.u32(1u);
    out.u64(0u);
    out.value += static_cast<char>(0xff);
    out.value += static_cast<char>(0xff);
    return out.value;
  };

  auto sha256_bytes = [](const std::string &bytes) {
    platform::integrity::Sha256 sha;
    sha.update(bytes.data(), bytes.size());
    return sha.hex();
  };

  auto make_thor_batches = [](bool distance_lod, std::array<float, 3> weapon_placement = {}) {
    const std::size_t count = distance_lod ? 7u : 17u;
    std::vector<BatchSpec> batches(count);
    const auto &weapon = distance_lod ? ts::kFarWeaponBatchIndices : ts::kCloseWeaponBatchIndices;
    batches[ts::kForearmBatchIndex] = {"lhand", "lhand", 3u, "", {}};
    batches[weapon[0]] = {"lhand", "lhand", ts::kWeaponBatchVertexCounts[0], "lhand",
                          weapon_placement};
    batches[weapon[1]] = {"lhand", "lhand", ts::kWeaponBatchVertexCounts[1], "lhand",
                          weapon_placement};
    return batches;
  };

  struct TempDir {
    std::filesystem::path path;
    TempDir() {
      std::random_device rd;
      const auto stamp = (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
      path = std::filesystem::temp_directory_path() /
             ("mw3_thor_socket_checks_" + std::to_string(stamp));
      std::filesystem::create_directories(path);
    }
    ~TempDir() {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
    std::string write(const std::string &name, const std::string &bytes) const {
      const auto full = path / name;
      std::ofstream out(full, std::ios::binary);
      require(bool(out), "Thor socket check failed to create temp file");
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      out.flush();
      require(bool(out), "Thor socket check failed to write temp file");
      return full.string();
    }
  };

  struct ThorTree {
    std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> root{zcls::object3d_create(),
                                                            zcls::tree_destroy};
    zcls::Node *torso = nullptr;
    zcls::Node *larm = nullptr;
    zcls::Node *lhand = nullptr;
    std::shared_ptr<zcls::SourceAsset> asset = std::make_shared<zcls::SourceAsset>();
    zmod::Model lhand_model{};
    zmod::Model torso_model{};

    explicit ThorTree(const std::string &asset_name) {
      require(root != nullptr, "Thor fixture root allocation failed");
      asset->name = asset_name;
      zcls::node_set_name(root.get(), "thor_root");
      root->source_asset = asset;
      root->source_asset_root = true;
      asset->nodes["thor_root"] = 1;

      auto add = [&](const char *name, zcls::Node *parent) {
        zcls::Node *node = zcls::object3d_create();
        require(node != nullptr && zcls::object3d_add_child(parent, node) == 0,
                "Thor fixture child allocation failed");
        zcls::node_set_name(node, name);
        node->source_asset = asset;
        asset->nodes[name] = 1;
        return node;
      };
      torso = add("torso", root.get());
      larm = add("larm", torso);
      lhand = add("lhand", larm);

      const std::uint32_t verts = 24;
      std::memcpy(lhand_model.header + 0x14, &verts, sizeof verts);
      std::memcpy(torso_model.header + 0x14, &verts, sizeof verts);
      lhand->model = &lhand_model;
      lhand->source_model_vertices = verts;
      torso->model = &torso_model;
      torso->source_model_vertices = verts;
    }

    ~ThorTree() {
      if (lhand)
        lhand->model = nullptr;
      if (torso)
        torso->model = nullptr;
    }

    platform::ModelDrawContext make_context(const zcls::Node *target,
                                            const std::array<float, 12> &world) const {
      platform::ModelDrawContext ctx{};
      ctx.node = target;
      ctx.ordinary = true;
      ctx.opacity = 1.f;
      ctx.model_to_world = world.data();
      // Intentionally leave model_to_camera null to verify synchronous off-camera use.
      return ctx;
    }
  };

  TempDir temp;
  const std::array<float, 3> close_placement{0.25f, -0.5f, 0.75f};
  const std::array<float, 3> far_placement{0.125f, 0.25f, -0.5f};
  const std::string close_mesh = build_bwmesh6(make_thor_batches(false, close_placement));
  const std::string far_mesh = build_bwmesh6(make_thor_batches(true, far_placement));
  const std::string close_tex = build_bwtex1(17u);
  const std::string far_tex = build_bwtex1(7u);
  const std::string close_sha = sha256_bytes(close_mesh);
  const std::string far_sha = sha256_bytes(far_mesh);
  require(close_sha != far_sha, "Thor LOD 0 and LOD 1 fixtures must have distinct digests");

  const std::string close_mesh_path = temp.write("thor_lod0.bwmesh6", close_mesh);
  const std::string far_mesh_path = temp.write("thor_lod1.bwmesh6", far_mesh);
  const std::string close_tex_path = temp.write("thor_lod0.bwtex1", close_tex);
  const std::string far_tex_path = temp.write("thor_lod1.bwtex1", far_tex);

  const std::array<float, 3> local_offset{1.f, 2.f, 3.f};

  // 2. Matching both LODs with lights/materials OFF, active rotation + translation, off-camera.
  {
    sdlfe::CoreCriticalAssets assets{};
    assets.lighting = "off";
    assets.mech_headlights = false;
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", far_mesh_path, far_tex_path, {}});
    assets.thor_socket = ts::Config{close_sha, far_sha, local_offset};

    cc_mw3_re::PreparedModels prepared(assets);

    // 90-degree rotation around +Z in GameZ row-vector form:
    // x' = (0, 1, 0), y' = (-1, 0, 0), z' = (0, 0, 1), translation = (10, 20, 30).
    // Local point (lx, ly, lz) maps to (10 - ly, 20 + lx, 30 + lz).
    const std::array<float, 12> rotated_world{0.f, 1.f, 0.f,  -1.f, 0.f, 0.f,
                                              0.f, 0.f, 1.f,  10.f, 20.f, 30.f};

    ThorTree close_tree("mech_thor.flt");
    const auto close_point =
        prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world));
    require(close_point.has_value(), "Matching Thor LOD 0 lhand did not resolve muzzle");
    const float expected_close_x = 10.f - (local_offset[1] + close_placement[1]);
    const float expected_close_y = 20.f + (local_offset[0] + close_placement[0]);
    const float expected_close_z = 30.f + (local_offset[2] + close_placement[2]);
    require(std::abs((*close_point)[0] - expected_close_x) < 1e-4f &&
                std::abs((*close_point)[1] - expected_close_y) < 1e-4f &&
                std::abs((*close_point)[2] - expected_close_z) < 1e-4f,
            "Thor LOD 0 muzzle rotation/translation mismatch");

    // Updated translation must take effect immediately (no cached last draw).
    const std::array<float, 12> translated_world{1.f, 0.f, 0.f,  0.f, 1.f, 0.f,
                                                 0.f, 0.f, 1.f,  -4.f, 5.f, 6.f};
    const auto moved_point =
        prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, translated_world));
    require(moved_point.has_value() &&
                std::abs((*moved_point)[0] - (-4.f + local_offset[0] + close_placement[0])) <
                    1e-4f &&
                std::abs((*moved_point)[1] - (5.f + local_offset[1] + close_placement[1])) <
                    1e-4f &&
                std::abs((*moved_point)[2] - (6.f + local_offset[2] + close_placement[2])) < 1e-4f,
            "Thor LOD 0 muzzle did not reflect updated live transform");

    // Far LOD must also match and transform accurately.
    ThorTree far_tree("mech_thor_1.flt");
    const auto far_point =
        prepared.thor_muzzle(far_tree.make_context(far_tree.lhand, rotated_world));
    require(far_point.has_value() &&
                std::abs((*far_point)[0] - (10.f - (local_offset[1] + far_placement[1]))) < 1e-4f &&
                std::abs((*far_point)[1] - (20.f + (local_offset[0] + far_placement[0]))) < 1e-4f &&
                std::abs((*far_point)[2] - (30.f + (local_offset[2] + far_placement[2]))) < 1e-4f,
            "Thor LOD 1 muzzle rotation/translation mismatch");

    // Non-lhand node and non-Thor chassis must return nullopt.
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.torso, rotated_world))
                 .has_value(),
            "Non-lhand node must not resolve Thor muzzle");
    ThorTree other_tree("mech_madcat.flt");
    require(!prepared.thor_muzzle(other_tree.make_context(other_tree.lhand, rotated_world))
                 .has_value(),
            "Non-Thor chassis must not resolve Thor muzzle");

    // Hidden weapon, hidden ancestor, stock/invalid model, detached weapon, non-finite matrix.
    zcls::node_set_active(close_tree.lhand, 0);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                 .has_value(),
            "Hidden Thor lhand must return nullopt");
    zcls::node_set_active(close_tree.lhand, 1);

    zcls::node_set_active(close_tree.larm, 0);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                 .has_value(),
            "Hidden Thor ancestor must return nullopt");
    zcls::node_set_active(close_tree.larm, 1);

    const std::uint32_t saved_verts = close_tree.lhand->source_model_vertices;
    close_tree.lhand->source_model_vertices = saved_verts + 1;
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                 .has_value(),
            "Mismatched model vertex count must return nullopt");
    close_tree.lhand->source_model_vertices = saved_verts;

    close_tree.lhand->model = nullptr;
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                 .has_value(),
            "Null weapon model must return nullopt");
    close_tree.lhand->model = &close_tree.lhand_model;

    std::array<float, 12> nan_world = rotated_world;
    nan_world[9] = std::numeric_limits<float>::quiet_NaN();
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, nan_world)).has_value(),
            "Non-finite model_to_world must return nullopt");

    require(zcls::object3d_remove_child(close_tree.larm, close_tree.lhand) == 0,
            "Could not detach Thor lhand for ancestry check");
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                 .has_value(),
            "Detached Thor lhand must return nullopt");
    require(zcls::object3d_add_child(close_tree.larm, close_tree.lhand) == 0,
            "Could not reattach Thor lhand after ancestry check");
    require(prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, rotated_world))
                .has_value(),
            "Restored Thor lhand should resolve muzzle again");
  }

  // 3. Incorrect digest, missing LOD, non-BWMESH6, and bad lhand layouts must reject cleanly.
  const std::array<float, 12> identity_world{1.f, 0.f, 0.f,  0.f, 1.f, 0.f,
                                             0.f, 0.f, 1.f,  0.f, 0.f, 0.f};
  ThorTree close_tree("mech_thor.flt");

  // Absent option -> disabled cleanly.
  {
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", far_mesh_path, far_tex_path, {}});
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Thor muzzle must be nullopt when option is absent");
  }

  // Wrong digest -> rejected without disabling Thor rendering.
  {
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", far_mesh_path, far_tex_path, {}});
    const std::string wrong_sha = (close_sha[0] == '0' ? '1' : '0') + close_sha.substr(1);
    assets.thor_socket = ts::Config{wrong_sha, far_sha, local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Mismatched Thor digest must reject socket");
    require(prepared.has_binding(close_tree.make_context(close_tree.lhand, identity_world)),
            "Rejected Thor socket must not disable prepared Thor model");
  }

  // Missing LOD 1 -> rejected.
  {
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.thor_socket = ts::Config{close_sha, far_sha, local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Missing Thor LOD 1 must reject socket");
  }

  // Extra lhand batch -> rejected.
  {
    auto bad_close_batches = make_thor_batches(false);
    bad_close_batches[0].owner = "lhand";
    const std::string bad_close = build_bwmesh6(bad_close_batches);
    const std::string bad_close_path = temp.write("thor_extra_lhand.bwmesh6", bad_close);
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", bad_close_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", far_mesh_path, far_tex_path, {}});
    assets.thor_socket = ts::Config{sha256_bytes(bad_close), far_sha, local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Extra lhand batch must reject Thor socket");
  }

  // Wrong weapon vertex count -> rejected.
  {
    auto bad_far_batches = make_thor_batches(true);
    bad_far_batches[ts::kFarWeaponBatchIndices[0]].vertices = 231u;
    const std::string bad_far = build_bwmesh6(bad_far_batches);
    const std::string bad_far_path = temp.write("thor_bad_verts.bwmesh6", bad_far);
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", bad_far_path, far_tex_path, {}});
    assets.thor_socket = ts::Config{close_sha, sha256_bytes(bad_far), local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Wrong weapon batch vertex count must reject Thor socket");
  }

  // Non-BWMESH6 version -> rejected.
  {
    const std::string v2_far = build_bwmesh6(make_thor_batches(true), 2u);
    const std::string v2_far_path = temp.write("thor_v2.bwmesh2", v2_far);
    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, {}});
    assets.models.push_back({"thor", "1", v2_far_path, far_tex_path, {}});
    assets.thor_socket = ts::Config{close_sha, sha256_bytes(v2_far), local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Non-BWMESH6 Thor payload must reject socket");
  }

  // 4. Pack Thor must reuse existing PackPayload snapshot without double-reading mesh files.
  {
    auto files = std::make_shared<platform::prepared::PackFileSet>();
    files->files[close_mesh_path] = close_mesh.size();
    files->files[close_tex_path] = close_tex.size();
    files->files[far_mesh_path] = far_mesh.size();
    files->files[far_tex_path] = far_tex.size();
    auto close_source = std::make_shared<platform::prepared::PackModelSource>();
    close_source->pack = "thor-pack";
    close_source->files = files;
    auto far_source = std::make_shared<platform::prepared::PackModelSource>();
    far_source->pack = "thor-pack";
    far_source->files = files;

    sdlfe::CoreCriticalAssets assets{};
    assets.models.push_back({"thor", "0", close_mesh_path, close_tex_path, close_source});
    assets.models.push_back({"thor", "1", far_mesh_path, far_tex_path, far_source});
    assets.thor_socket = ts::Config{close_sha, far_sha, local_offset};
    cc_mw3_re::PreparedModels prepared(assets);
    require(files->payload_reads.load() == 4u,
            "Pack Thor admission should read each mesh and texture payload exactly once");
    require(prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                .has_value(),
            "Pack Thor socket did not resolve muzzle");

    // Broken live transform under root throws inside live_hierarchy::build;
    // thor_muzzle must return nullopt without disabling the shared pack model.
    auto *torso_data = static_cast<zcls::Object3d *>(close_tree.torso->data);
    require(torso_data != nullptr, "Thor fixture torso has no Object3d data");
    const std::uint32_t saved_torso_flags = torso_data->get<std::uint32_t>(0);
    std::array<float, 12> saved_torso_transform{};
    std::memcpy(saved_torso_transform.data(), torso_data->raw + 0x30,
                sizeof saved_torso_transform);
    std::array<float, 12> invalid_torso_transform = identity_world;
    invalid_torso_transform[9] = std::numeric_limits<float>::quiet_NaN();
    torso_data->put<std::uint32_t>(0, saved_torso_flags & ~8u);
    std::memcpy(torso_data->raw + 0x30, invalid_torso_transform.data(),
                sizeof invalid_torso_transform);
    require(!prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                 .has_value(),
            "Broken live transform under root must return nullopt from thor_muzzle");
    torso_data->put<std::uint32_t>(0, saved_torso_flags);
    std::memcpy(torso_data->raw + 0x30, saved_torso_transform.data(),
                sizeof saved_torso_transform);
    require(prepared.has_binding(close_tree.make_context(close_tree.lhand, identity_world)),
            "Read-only thor_muzzle failure must not disable pack Thor model");
    require(prepared.thor_muzzle(close_tree.make_context(close_tree.lhand, identity_world))
                .has_value(),
            "Pack Thor socket must remain active after restoring live transform");
  }

  std::puts("Thor socket: parser, LOD0/LOD1 identity, layout, ancestry and transform checks passed");
}
