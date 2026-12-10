void check_scene_bindings(SDL_Window *window, sdlfe::RendererBackend backend) {
  cc_mw3_re::checks::check_scene_binding_slots();
  const auto folder = std::filesystem::temp_directory_path() /
                      ("cc-scene-bindings-" +
                       std::to_string(SDL_GetPerformanceCounter()));
  require(std::filesystem::create_directory(folder),
          "Cannot create Scene binding fixture directory");
  const auto old_projection = zmth::projection();
  const auto old_view = zmth::view();
  const auto old_fog = zmod::fog();
  struct Restore {
    std::function<void()> action;
    ~Restore() { action(); }
  } restore{[&] {
    zmth::projection() = old_projection;
    zmth::view() = old_view;
    zmod::fog() = old_fog;
    std::error_code ignored;
    for (const auto *name : {"mesh.bin", "textures.bin", "normals.bin",
                             "lights.bin"})
      std::filesystem::remove(folder / name, ignored);
    std::filesystem::remove(folder, ignored);
  }};
  struct Environment {
    const char *name;
    std::optional<std::string> prior;
    explicit Environment(const char *value) : name(value) {
      if (const char *old = std::getenv(name))
        prior = old;
    }
    ~Environment() {
      local_light_test_env(name, prior ? prior->c_str() : nullptr);
    }
  } catalog_env("MW34_EFFECT_LIGHT_CATALOG"),
      enabled_env("MW34_EFFECT_LIGHTS"), fixtures_env("MW34_FIXTURE_LIGHTS");
  prepared_fixture::Bytes catalog;
  catalog.value.assign("MWFX1\0\0\0", 8);
  for (unsigned value : {1U, 1U, 1U, 1U, 2U, 123U, 0U})
    catalog.u32(value);
  for (float value : {10.f, 1.f, 1.f, 1.f, 1.f, 1.f})
    catalog.f32(value);
  std::ofstream(folder / "lights.bin", std::ios::binary) << catalog.value;
  std::ofstream(folder / "mesh.bin", std::ios::binary)
      << prepared_fixture::mesh(2);
  std::ofstream(folder / "textures.bin", std::ios::binary)
      << prepared_fixture::textures();
  std::ofstream(folder / "normals.bin", std::ios::binary)
      << prepared_fixture::normals(0xffd980d9);
  local_light_test_env("MW34_EFFECT_LIGHT_CATALOG",
                       (folder / "lights.bin").string().c_str());
  local_light_test_env("MW34_EFFECT_LIGHTS", "1");
  local_light_test_env("MW34_FIXTURE_LIGHTS", "0");
  zmth::projection() = {};
  auto &projection = zmth::projection();
  projection.near_z = 1;
  projection.fx_near = projection.fy_near = 16;
  projection.cx = projection.cy = 32;
  projection.far_z = 100;
  const float identity_matrix[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  std::memcpy(zmth::view().camera.m, identity_matrix, sizeof identity_matrix);
  zmod::fog() = {};
  require(SDL_SetWindowSize(window, 64, 64) && SDL_SyncWindow(window),
          SDL_GetError());

  {
    constexpr char scenery_env[] = "MW34_SCENERY_PLACEHOLDER";
    auto *env = SDL_GetEnvironment();
    std::optional<std::string> saved;
    if (const auto *value = SDL_GetEnvironmentVariable(env, scenery_env))
      saved = value;
    Restore restore_env{[&] {
      if (saved)
        SDL_SetEnvironmentVariable(env, scenery_env, saved->c_str(), true);
      else
        SDL_UnsetEnvironmentVariable(env, scenery_env);
    }};
    require(SDL_SetEnvironmentVariable(env, scenery_env, "1", true), SDL_GetError());
    namespace scenery = cc_mw3_re::scenery_placeholder;
    const auto slot = scenery::slot_bases.front() + scenery::far_mesh;
    auto &slots = zmod::models().slots;
    require(slots.empty(), "Scenery fixture needs an empty model pool");
    Restore clear_models{[&] { slots.clear(); }};
    slots.resize(slot + 1);
    const auto epoch = zcls::invalidate_world_source_proofs();
    auto identity = std::make_shared<zcls::SourceAsset>();
    identity->world = zcls::WorldSourceIdentity{
        "gamez-zbd-v27", std::string(scenery::member), std::string(scenery::sha256),
        scenery::bytes, epoch, slot};
    zcls::Node facade{};
    facade.model = zmod::model_at(slot);
    facade.source_asset = facade.model->world_source_asset = identity;

    platform::ModelDrawContext scenery_context{};
    scenery_context.node = &facade;
    scenery_context.model_to_camera = scenery_context.model_to_world = identity_matrix;
    scenery_context.near_z = scenery_context.clip_near = 1;
    scenery_context.far_z = 100;
    scenery_context.fx_near = scenery_context.fy_near = 16;
    scenery_context.cx = scenery_context.cy = 32;

    for (const char *mode : {"legacy", "cpu-reference"}) {
      sdlfe::CoreCriticalAssets assets{};
      assets.geometry = mode;
      auto renderer = make_check_renderer(window, backend, {}, assets);
      renderer->set_viewport(0, 0, 64, 64);
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      auto check = [&](bool expected) {
        require(renderer->wants_scenery_facade(scenery_context) == expected,
                "Wrong scenery facade admission");
        if (std::string_view(mode) == "legacy") {
          renderer->begin_model_draw(scenery_context);
          require(renderer->replaces_model_geometry() == expected,
                  "Wrong scenery legacy admission");
          renderer->end_model_draw();
        } else {
          require(renderer->submit_prepared_geometry(scenery_context, {}) ==
                      (expected ? cc::geometry::Submission::submitted
                                : cc::geometry::Submission::unsupported),
                  "Wrong scenery prepared admission");
        }
      };
      scenery_context.second_pass = true;
      check(false);
      scenery_context.second_pass = false;
      identity->world->model_slot = slot - 1; // Stock shadow.
      check(false);
      identity->world->model_slot = slot + 10000;
      check(false);
      identity->world.reset();
      check(false);
      identity->world = zcls::WorldSourceIdentity{
          "gamez-zbd-v27", std::string(scenery::member), std::string(scenery::sha256),
          scenery::bytes, epoch, slot};
      check(true);
      renderer->end_scene();
    }
    std::fprintf(stderr, "scene-bindings: scenery admission controls=10\n");

    // Keep the prototype enabled to ensure a rejected pack placement cannot
    // re-enter through the original model-slot diagnostic.
    char previous_member[0x30];
    std::memcpy(previous_member, zcls::zbd_path(), sizeof previous_member);
    std::snprintf(zcls::zbd_path(), sizeof previous_member, "%s", scenery::member.data());
    struct Tree {
      zcls::Node *root{};
      std::array<zcls::Node *, scenery::slots_per_set> parts{};
    };
    std::array<Tree, 2> trees;
    Restore clear_trees{[&] {
      for (const auto &tree : trees) {
        for (auto *part : tree.parts)
          if (part)
            part->model = nullptr;
        if (tree.root)
          zcls::tree_destroy(tree.root);
      }
      std::memcpy(zcls::zbd_path(), previous_member, sizeof previous_member);
      zcls::invalidate_world_source_proofs();
    }};
    slots.resize(scenery::slot_bases.front() + scenery::slots_per_set);
    const auto prove = [&](zcls::Node *node, int model_slot) {
      const auto index = zcls::node_index_of(node);
      require(index >= 0, "Scenery fixture node must have a canonical pool slot");
      node->model = zmod::model_at(model_slot);
      node->world_node_proof = {epoch, static_cast<unsigned>(index), model_slot, node->model};
    };
    for (auto &tree : trees) {
      tree.root = zcls::object3d_create();
      require(tree.root, "Cannot create scenery fixture root");
      prove(tree.root, -1);
      for (unsigned i = 0; i < tree.parts.size(); ++i) {
        auto *part = tree.parts[i] = zcls::object3d_create();
        require(part && zcls::object3d_add_child(tree.root, part) == 0,
                "Cannot link scenery fixture role");
        prove(part, static_cast<int>(scenery::slot_bases.front() + i));
        if (i == scenery::far_mesh)
          part->source_asset = part->model->world_source_asset = identity;
      }
    }
    std::filesystem::create_directory(folder / "scenery");
    Restore clear_pack{[&] {
      std::error_code ignored;
      std::filesystem::remove(folder / "pack.json", ignored);
      std::filesystem::remove(folder / "scenery" / "scenery.json", ignored);
      std::filesystem::remove(folder / "scenery" / "invalid.bin", ignored);
      std::filesystem::remove(folder / "scenery" / "large.tex", ignored);
      std::filesystem::remove(folder / "scenery", ignored);
    }};
    const auto pin = [&](std::ostream &manifest, std::string_view path, const std::string &bytes) {
      platform::integrity::Sha256 hash;
      hash.update(bytes.data(), bytes.size());
      auto digest = hash.hex();
      for (auto &digit : digest)
        if (digit >= 'a' && digit <= 'f')
          digit = static_cast<char>(digit - 'a' + 'A');
      manifest << '"' << path << "\":{\"bytes\":" << bytes.size()
               << ",\"sha256\":\"" << digest << "\"}";
    };
    const auto mesh = prepared_fixture::mesh(2);
    const auto textures = prepared_fixture::textures();
    enum class PackCase { good, wrong_slot, malformed_role, duplicate_root, invalid_texture,
                          rejected_budget, unused_budget };
    for (const auto test : {PackCase::good, PackCase::wrong_slot, PackCase::malformed_role,
                            PackCase::duplicate_root, PackCase::invalid_texture,
                            PackCase::rejected_budget, PackCase::unused_budget}) {
      // Eight rejected pairs would consume 64 MiB if decoding failures were charged.
      const unsigned rejected_resources = test == PackCase::rejected_budget ? 8 : 0;
      const std::string rejected_payload(rejected_resources ? 4u * 1024u * 1024u : 0u, 'x');
      if (rejected_resources)
        std::ofstream(folder / "scenery" / "invalid.bin", std::ios::binary) << rejected_payload;
      // Sixteen unused valid records can leave too little room for the one used by the trees.
      const unsigned unused_resources = test == PackCase::unused_budget ? 16 : 0;
      prepared_fixture::Bytes large_texture;
      if (unused_resources) {
        constexpr unsigned width = 2047;
        constexpr unsigned height = 1024;
        large_texture.value.assign("BWTEX1\0\0", 8);
        large_texture.u32(1);
        large_texture.u32(1);
        large_texture.u32(0);
        large_texture.name("authored");
        large_texture.u32(width);
        large_texture.u32(height);
        large_texture.u64(0);
        large_texture.value.append(width * height * 2, 'x');
        std::ofstream(folder / "scenery" / "large.tex", std::ios::binary) << large_texture.value;
      }
      std::ostringstream registry;
      registry << R"({"version":1,"archive":{"member":")" << scenery::member
               << R"(","sha256":")" << scenery::sha256 << "\",\"bytes\":" << scenery::bytes
               << R"(},"resources":[)";
      for (unsigned i = 0; i < rejected_resources; ++i)
        registry << R"({"mesh":"scenery/invalid.bin","textures":"scenery/invalid.bin"},)";
      const auto texture_member = unused_resources ? "scenery/large.tex" : "textures.bin";
      for (unsigned i = 0; i <= unused_resources; ++i) {
        if (i)
          registry << ',';
        registry << R"({"mesh":"mesh.bin","textures":")" << texture_member << R"("})";
      }
      registry << R"(],"placements":[)";
      const auto record_count = trees.size() + (test == PackCase::duplicate_root ? 1 : 0);
      for (unsigned t = 0; t < record_count; ++t) {
        if (t)
          registry << ',';
        const auto &tree = trees[t % trees.size()];
        registry << "{\"root\":" << zcls::node_index_of(tree.root) << ",\"roles\":[";
        for (unsigned i = 0; i < tree.parts.size(); ++i) {
          if (i == scenery::shadow)
            continue;
          if (i)
            registry << ',';
          const auto *part = tree.parts[i];
          const bool wrong_slot = (test == PackCase::wrong_slot && t == 0) ||
                                  (test == PackCase::duplicate_root && t == trees.size());
          const auto claimed_slot = wrong_slot && i == scenery::far_mesh
              ? scenery::slot_bases[1] + i : scenery::slot_bases.front() + i;
          registry << "{\"node\":" << zcls::node_index_of(part);
          if (test != PackCase::malformed_role || t != 0 || i != scenery::far_mesh)
            registry << ",\"slot\":" << claimed_slot;
          const auto role_index = i - unsigned(i > scenery::shadow);
          const unsigned resource = t == 0 && rejected_resources
              ? std::min(role_index, rejected_resources - 1)
              : rejected_resources + unused_resources;
          registry << ",\"resource\":" << resource << '}';
        }
        registry << "]}";
      }
      registry << "]}";
      std::ofstream(folder / "scenery" / "scenery.json", std::ios::binary) << registry.str();
      {
        std::ofstream manifest(folder / "pack.json", std::ios::binary);
        manifest << R"({"schema_version":2,"game_id":"mw3","id":"fixture.scenery","native_payload":)"
                    R"({"profile":"prepared-scenery-v1","path_base":"pack-root","registry":"scenery/scenery.json"},"files":{)";
        pin(manifest, "mesh.bin", mesh);
        manifest << ',';
        auto pinned_textures = textures;
        if (test == PackCase::invalid_texture)
          pinned_textures.back() ^= 1;
        pin(manifest, "textures.bin", pinned_textures);
        manifest << ',';
        pin(manifest, "scenery/scenery.json", registry.str());
        if (rejected_resources) {
          manifest << ',';
          pin(manifest, "scenery/invalid.bin", rejected_payload);
        }
        if (unused_resources) {
          manifest << ',';
          pin(manifest, "scenery/large.tex", large_texture.value);
        }
        manifest << "}}";
      }
      for (const char *mode : {"legacy", "cpu-reference"}) {
        sdlfe::CoreCriticalAssets assets{};
        assets.geometry = mode;
        assets.scenery_packs.push_back(folder.string());
        auto renderer = make_check_renderer(window, backend, {}, assets);
        renderer->mission_scene_changed({1, 1}, true);
        renderer->set_viewport(0, 0, 64, 64);
        renderer->clear(true, 0, 0, 0);
        renderer->begin_scene();
        const auto check_tree = [&](const Tree &tree, bool admitted) {
          for (unsigned i = 0; i < tree.parts.size(); ++i) {
            const bool expected = admitted && i != scenery::shadow;
            scenery_context.node = tree.parts[i];
            scenery_context.ordinary = i != scenery::far_mesh;
            if (std::string_view(mode) == "legacy") {
              renderer->begin_model_draw(scenery_context);
              require(renderer->replaces_model_geometry() == expected,
                      "Incorrect placement-wide legacy scenery admission");
              renderer->end_model_draw();
            } else {
              require(renderer->submit_prepared_geometry(scenery_context, {}) ==
                          (expected ? cc::geometry::Submission::submitted : cc::geometry::Submission::unsupported),
                      "Incorrect placement-wide early scenery admission");
            }
          }
        };
        const bool first_admitted = test == PackCase::good || test == PackCase::unused_budget;
        const bool second_admitted = test != PackCase::invalid_texture;
        check_tree(trees[0], first_admitted);
        check_tree(trees[1], second_admitted);
        const auto role_proof = trees[1].parts.back()->world_node_proof;
        trees[1].parts.back()->world_node_proof = {};
        check_tree(trees[1], false);
        trees[1].parts.back()->world_node_proof = role_proof;
        renderer->end_scene();
        renderer->mission_scene_changed({1, 1}, false);
        renderer->begin_scene();
        check_tree(trees[0], false);
        check_tree(trees[1], false);
        renderer->end_scene();
        renderer->mission_scene_changed({1, 1}, true);
        renderer->begin_scene();
        check_tree(trees[0], first_admitted);
        check_tree(trees[1], second_admitted);
        renderer->end_scene();
      }
    }
    std::fprintf(stderr, "scene-bindings: checked per-tree scenery admission across all 11 roles\n");
  }

  std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> root(
      zcls::object3d_create(), zcls::tree_destroy);
  auto *control = zcls::object3d_create(), *panel = zcls::object3d_create();
  require(root && control && panel, "Cannot create Scene binding source nodes");
  require(zcls::object3d_add_child(root.get(), control) == 0 &&
              zcls::object3d_add_child(control, panel) == 0,
          "Cannot link Scene binding source nodes");
  zcls::node_set_name(root.get(), "actor");
  zcls::node_set_name(control, "control");
  zcls::node_set_name(panel, "panel");
  auto source_identity = std::make_shared<zcls::SourceAsset>();
  source_identity->name = "mech_authored.flt";
  source_identity->nodes = {{"actor", 1}, {"control", 1}, {"panel", 1}};
  root->source_asset = control->source_asset = panel->source_asset =
      source_identity;
  root->source_asset_root = true;
  zmod::Model source_model{};
  const uint32_t source_count = 3;
  std::memcpy(source_model.header + 0x14, &source_count, sizeof source_count);
  panel->model = &source_model;
  panel->source_model_vertices = source_count;
  Restore model_pointer{[&] { panel->model = nullptr; }};
  float matrix[12];
  std::memcpy(matrix, identity_matrix, sizeof matrix);
  platform::ModelDrawContext context{};
  context.node = panel;
  context.model_to_camera = context.model_to_world = matrix;
  context.near_z = context.clip_near = .1f;
  context.far_z = 100;
  context.fx_near = context.fy_near = 320;
  context.cx = context.cy = 32;
  context.ordinary = true;

  unsigned scenarios = 0;
  std::vector<std::string> failures;
  for (const char *mode : {"legacy", "cpu-reference"}) {
    try {
    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = mode;
    assets.lighting = "normal";
    assets.textures = (folder / "textures.bin").u8string();
    assets.models.push_back(
        {"authored", "0", (folder / "mesh.bin").u8string(), assets.textures});
    assets.normals.push_back(
        {"authored", "0", (folder / "normals.bin").u8string()});
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->mission_changed({5, 1});
    renderer->set_viewport(0, 0, 64, 64);
    auto *previous_renderer = zvid::render3d();
    Restore render_binding{[&] { zvid::set_render3d(previous_renderer); }};
    zvid::set_render3d(renderer.get());
    auto observe = [&] {
      const auto state = renderer->scene_binding_statistics();
      require(state.supported, "Scene binding observation is unsupported");
      return state;
    };
    auto submit = [&] {
      if (std::string_view(mode) == "legacy") {
        renderer->begin_model_draw(context);
        require(renderer->replaces_model_geometry(),
                "Legacy Scene binding fixture was not admitted");
        renderer->end_model_draw();
      } else {
        require(renderer->submit_prepared_geometry(context, {}) ==
                    cc::geometry::Submission::submitted,
                "CPU-reference Scene binding fixture was not admitted");
      }
    };
    auto read = [&] {
      std::vector<uint32_t> pixels;
      int width = 0, height = 0;
      require(renderer->read_back(&pixels, &width, &height) && width == 64 &&
                  height == 64 && pixels.size() == 64 * 64,
              "Scene binding fixture readback failed");
      return pixels;
    };
    renderer->clear(true, 0, 0, 0);
    renderer->begin_scene();
    submit();
    renderer->end_scene();
    const auto expected = read();
    require((expected.at(20 * 64 + 23) & 0x00ffffff) != 0,
            "Scene binding visible prepared oracle is empty");
    require(renderer->asset_statistics().normal_draws > 0,
            "Scene binding fixture did not reach normal lighting");
    // Draws the same prepared panel in a separate renderer built from `variant`
    // and returns its pixels, so lighting and mech-normal controls can be
    // compared with the oracle above.
    auto render_variant = [&](const sdlfe::CoreCriticalAssets &variant) {
      auto control = make_check_renderer(window, backend, {}, variant);
      control->mission_changed({5, 1});
      control->set_viewport(0, 0, 64, 64);
      zvid::set_render3d(control.get());
      control->clear(true, 0, 0, 0);
      control->begin_scene();
      if (std::string_view(mode) == "legacy") {
        control->begin_model_draw(context);
        require(control->replaces_model_geometry(),
                "Scene binding response control was not admitted");
        control->end_model_draw();
      } else {
        require(control->submit_prepared_geometry(context, {}) ==
                    cc::geometry::Submission::submitted,
                "CPU-reference response control was not admitted");
      }
      control->end_scene();
      std::vector<uint32_t> pixels;
      int width = 0, height = 0;
      require(control->read_back(&pixels, &width, &height) && width == 64 &&
                  height == 64 && pixels.size() == 64 * 64,
              "Scene binding response control readback failed");
      zvid::set_render3d(renderer.get());
      return pixels;
    };
    {
      auto flat_assets = assets;
      flat_assets.lighting = "flat";
      require(render_variant(flat_assets) != expected,
              "Authored normal map did not change visible pixel response");
      ++scenarios;
    }
    {
      // #771: this panel is a prepared draw with no model on both routes, so
      // only the prepared_model flag gives it the mech strength. If any of the
      // vk_scene strength choices fell back to the ground strength (1.0), Off
      // and Ultra would draw the same pixels, and so would Light and Ultra.
      auto off_assets = assets;
      off_assets.mech_normals = "off";
      auto ultra_assets = assets;
      ultra_assets.mech_normals = "ultra";
      const auto off = render_variant(off_assets);
      const auto ultra = render_variant(ultra_assets);
      require(off != ultra, "Mech normal map level did not change the prepared mech draw");
      require(ultra != expected, "Default Light mech normal level drew the same pixels as Ultra");
      ++scenarios;
    }

    const uint8_t green[4] = {0, 255, 0, 255};
    const auto handle = renderer->create_texture(1, 1, green, 1);
    platform::DrawState world{};
    world.texture = handle;
    platform::DrawState sharp = world;
    sharp.sharp = true;
    // Local staging retains all four packets until EndScene. A drain makes
    // their storage available deterministically, regardless of worker timing.
    auto warm = [&] {
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      for (bool hud : {false, true, false, true})
        quad(*renderer, 80, 90, .5f, 0xffffffff, hud ? sharp : world);
      renderer->end_scene();
      const auto warmed = observe();
      require(warmed.recycled_scenes >= 3,
              "Scene binding fixture did not warm reusable packet storage");
    };
    warm();
    renderer->begin_scene(); // Same extent, deliberately no clear.
    const auto before = observe();
    require(before.commands == 0 && before.draws == 0 && before.textures == 0 &&
                before.recycled_scenes >= 2,
            "Scene binding orphan precondition was not reached");
    matrix[11] = 1000; // Every authored vertex lies beyond the far clip.
    submit();
    matrix[11] = 0;
    const auto orphan = observe();
    const unsigned expected_refs = std::string_view(mode) == "legacy" ? 2 : 1;
    require(orphan.commands == 0 && orphan.draws == 0 &&
                orphan.textures == expected_refs,
            "Clipped Scene binding fixture did not create texture-only refs");
    std::fprintf(stderr,
                 "scene-bindings: mode=%s pool=%llu clipped_refs=%llu "
                 "commands=%llu draws=%llu\n",
                 mode, static_cast<unsigned long long>(before.recycled_scenes),
                 static_cast<unsigned long long>(orphan.textures),
                 static_cast<unsigned long long>(orphan.commands),
                 static_cast<unsigned long long>(orphan.draws));
    renderer->end_scene(); // Empty flush, then recycled-storage adoption.
    const auto adopted = observe();
    require(adopted.textures == 0 && adopted.commands == 0 &&
                adopted.draws == 0 &&
                adopted.recycled_scenes < orphan.recycled_scenes,
            "Scene binding fixture did not adopt reusable storage");
    renderer->begin_scene();
    submit(); // Pre-fix: cached slots refer to the discarded orphan Scene.
    renderer->end_scene();
    require(read() == expected,
            "Recycled Scene changed prepared albedo or normal response");
    ++scenarios;

    // BeginScene completes/adopts without flushing when there are no draws.
    // This boundary independently covers adoption's own invalidation instead
    // of letting the empty EndScene flush mask a missing adoption reset.
    warm();
    renderer->begin_scene();
    const auto pool = observe();
    require(pool.recycled_scenes > 0 && pool.commands == 0,
            "Direct adoption fixture has no reusable storage");
    matrix[11] = 1000;
    submit();
    matrix[11] = 0;
    const auto direct_orphan = observe();
    require(direct_orphan.commands == 0 && direct_orphan.draws == 0 &&
                direct_orphan.textures == expected_refs,
            "Direct adoption did not create texture-only refs");
    renderer->begin_scene();
    const auto direct_adopted = observe();
    require(direct_adopted.textures == 0 &&
                direct_adopted.recycled_scenes < direct_orphan.recycled_scenes,
            "Direct orphan adoption precondition was not reached");
    submit();
    renderer->end_scene();
    require(read() == expected,
            "Direct orphan adoption changed albedo or normal response");
    ++scenarios;

    // No-op completion/readback must retain the last frame and be repeatable.
    renderer->drain();
    renderer->drain();
    require(read() == expected, "No-op completion changed Scene pixels");
    require(renderer->hold_frame() && renderer->restore_frame(),
            "Scene binding held-frame restoration failed");
    require(read() == expected, "Held-frame restoration changed Scene pixels");
    ++scenarios;

    // Both numeric slots belong to the packet that captured them. Later
    // same-handle uploads cannot change an older queued packet's pixels.
    const uint8_t red[4] = {255, 0, 0, 255};
    renderer->clear(true, 0, 0, 0);
    renderer->begin_scene();
    quad(*renderer, 2, 12, .5f, 0xffffffff, world);
    renderer->update_texture(handle, 1, 1, red);
    quad(*renderer, 20, 30, .5f, 0xffffffff, sharp);
    renderer->end_scene();
    auto queued = read();
    require(queued.at(6 * 64 + 6) == 0xff00ff00 &&
                queued.at(24 * 64 + 24) == 0xffff0000,
            "Queued old/new texture versions or ordinary/sharp slots changed");
    renderer->begin_scene();
    quad(*renderer, 20, 30, .5f, 0xffffffff, sharp);
    renderer->end_scene();
    require(read() == queued, "Omitted-payload texture reuse changed pixels");
    ++scenarios;

    // Mutation after a command-empty bind must drop that unused snapshot,
    // including its cached slot, before updating or releasing the handle.
    auto clipped = [&] {
      renderer->begin_scene();
      matrix[11] = 1000;
      submit();
      matrix[11] = 0;
      const auto state = observe();
      require(state.commands == 0 && state.draws == 0 && state.textures > 0,
              "Empty-scene mutation precondition was not reached");
    };
    // The authored prepared albedo and this public handle are distinct. Use
    // the CPU-reference native range to bind the mutable public handle.
    if (std::string_view(mode) == "cpu-reference") {
      auto resource = std::make_shared<cc::geometry::Resource>();
      resource->identity = 309;
      resource->source_vertices = 3;
      resource->source_polygons = 1;
      resource->vertices = {{-1, -1, 2, 0, 0, 1, 0, 0},
                            {1, -1, 2, 0, 0, 1, 1, 0},
                            {0, 1, 2, 0, 0, 1, .5f, 1}};
      resource->indices = {0, 1, 2};
      resource->ranges = {{0, 3, 0, true, 0}};
      platform::ModelDrawContext native = context;
      native.node = nullptr;
      cc::geometry::Material material;
      material.texture = handle;
      // The earlier sharp red quad wrote depth .5 at (23,20). This
      // reference triangle projects to (16,16),(48,16),(32,48) at depth .05,
      // so clear the independent mutation oracle before its empty bind.
      renderer->clear(true, 0, 0, 0);
      renderer->flush();
      const auto update_background = read();
      require(update_background.at(20 * 64 + 23) == 0xff000000 &&
                  update_background.at(32 * 64 + 32) == 0xff000000,
              "Empty-scene mutation baseline clear failed");
      auto bind_clipped = [&] {
        renderer->begin_scene();
        matrix[11] = 1000;
        require(renderer->submit_model_geometry(resource, native, {material}, {}) ==
                    cc::geometry::Submission::submitted,
                "Mutable CPU-reference fixture was not admitted");
        matrix[11] = 0;
        const auto state = observe();
        require(state.commands == 0 && state.draws == 0 && state.textures == 1,
                "Mutable texture-only reference was not reached");
      };
      bind_clipped();
      renderer->update_texture(handle, 1, 1, green);
      require(observe().textures == 0,
              "Empty-scene upload retained a stale texture snapshot");
      require(renderer->submit_model_geometry(resource, native, {material}, {}) ==
                  cc::geometry::Submission::submitted,
              "Updated CPU-reference fixture was not admitted");
      renderer->end_scene();
      const auto updated_pixels = read();
      std::fprintf(stderr,
                   "scene-bindings: update pixel23,20 baseline=%08x after=%08x "
                   "pixel32,32=%08x reference_depth=%.3f prior_quad_depth=%.3f\n",
                   update_background.at(20 * 64 + 23),
                   updated_pixels.at(20 * 64 + 23),
                   updated_pixels.at(32 * 64 + 32), context.near_z / 2.f, .5f);
      require((updated_pixels.at(20 * 64 + 23) & 0x00ff00) != 0,
              "Empty-scene update lost current texture pixels");
      bind_clipped();
      renderer->release_texture(handle);
      require(observe().textures == 0,
              "Empty-scene release retained a stale texture snapshot");
      renderer->end_scene();
      ++scenarios;
    }
    clipped();
    renderer->reset_scene_resources();
    renderer->mission_changed({5, 1});
    renderer->clear(true, 0, 0, 0);
    renderer->begin_scene();
    submit();
    renderer->end_scene();
    require(read() == expected,
            "Renderer recreation reused stale Scene bindings or upload receipts");
    ++scenarios;
    } catch (const std::exception &error) {
      failures.push_back(std::string(mode) + ": " + error.what());
      std::fprintf(stderr, "scene-bindings: mode=%s FAIL: %s\n", mode,
                   error.what());
      matrix[11] = 0;
    }
  }
  if (!failures.empty())
    throw std::runtime_error("Scene binding scenarios failed: " +
                             failures.front());
  require(scenarios == 15, "Scene binding fixture lost a scenario");
  std::fprintf(stderr, "scene-bindings: scenarios=%u passed\n", scenarios);
}
