// Included by prepared_staging_checks.cpp. The kept hierarchy of a live mech must equal one
// built from scratch, bit for bit, whatever happens to the mech in between.
void check_live_hierarchy_cache() {
    namespace lh = cc_mw3_re::live_hierarchy;
    using OwnedNode = std::unique_ptr<zcls::Node, int (*)(zcls::Node *)>;
    auto asset = std::make_shared<zcls::SourceAsset>();
    asset->name = "mech_authored.flt";
    asset->nodes = {{"actor", 1}, {"torso", 1}, {"larm", 1}, {"lgun", 1}, {"pair", 2}};

    float angle = 0.1f;
    const auto place = [&angle](zcls::Node *node) {
        auto *data = static_cast<zcls::Object3d *>(node->data);
        angle += 0.37f;
        const float values[12]{std::cos(angle), std::sin(angle), 0, -std::sin(angle),
                               std::cos(angle), 0,               0, 0,
                               1,               angle,           2, -angle};
        data->put<std::uint32_t>(0, data->get<std::uint32_t>(0) & ~8u);
        std::memcpy(data->raw + 0x30, values, sizeof values);
    };
    const auto add = [&](zcls::Node *parent, const char *name) {
        auto *node = zcls::object3d_create();
        require(node && zcls::object3d_add_child(parent, node) == 0, "Hierarchy fixture failed");
        zcls::node_set_name(node, name);
        node->source_asset = asset;
        place(node);
        return node;
    };
    OwnedNode root(zcls::object3d_create(), zcls::tree_destroy);
    require(bool(root), "Hierarchy fixture failed");
    zcls::node_set_name(root.get(), "actor");
    root->source_asset = asset;
    root->source_asset_root = true;
    auto *torso = add(root.get(), "torso");
    auto *arm = add(torso, "larm");
    auto *gun = add(arm, "lgun");
    auto *pair = add(root.get(), "pair");
    auto *torso_pair = add(torso, "pair");

    lh::Cache cache;
    std::uint64_t structure = 0;
    const auto expect = [&](bool same_structure, const char *message) {
        const auto fresh = lh::build(root.get());
        const auto &kept = cache.resolve(root.get());
        const auto same_bits = [](const auto &a, const auto &b) {
            return a.size() == b.size() &&
                   std::equal(a.begin(), a.end(), b.begin(), [](const auto &x, const auto &y) {
                       return x.first == y.first &&
                              std::memcmp(x.second.data(), y.second.data(),
                                          sizeof(x.second)) == 0;
                   });
        };
        require(same_bits(kept.live.nodes, fresh.nodes) && same_bits(kept.live.poses, fresh.poses) &&
                    kept.live.targets == fresh.targets,
                message);
        require((kept.structure == structure) == same_structure,
                "Hierarchy cache kept or rebuilt its structure at the wrong time");
        structure = kept.structure;
    };
    expect(false, "First hierarchy differs");
    require(cache.resolve(root.get()).live.poses.size() == 4,
            "A name used twice was taken for one part");
    expect(true, "Unchanged hierarchy differs");
    place(gun);
    expect(true, "Hierarchy missed a moved part");
    place(torso);
    expect(true, "Hierarchy missed the parts carried by a moved one");
    auto *gun_data = static_cast<zcls::Object3d *>(gun->data);
    gun_data->put<std::uint32_t>(0, gun_data->get<std::uint32_t>(0) | 8u);
    expect(true, "Hierarchy missed a part becoming identity");

    const int rounding = std::fegetround();
    std::fesetround(FE_UPWARD);
    expect(false, "Hierarchy kept matrices from another rounding mode");
    std::fesetround(rounding);
    expect(false, "Hierarchy kept matrices from another rounding mode");

    zcls::node_set_name(gun, "larm");
    expect(false, "Hierarchy missed a renamed part");
    zcls::node_set_name(gun, "lgun");
    expect(false, "Hierarchy missed a renamed part");
    auto *extra = add(arm, "extra");
    expect(false, "Hierarchy missed a new part");
    require(zcls::node_remove_child(arm, extra) == 0 &&
                zcls::object3d_add_child(root.get(), extra) == 0,
            "Hierarchy fixture failed");
    expect(false, "Hierarchy missed a part changing parents");
    OwnedNode lost(gun, zcls::tree_destroy);
    require(zcls::node_remove_child(arm, gun) == 0, "Hierarchy fixture failed");
    expect(false, "Hierarchy kept a lost part");

    arm->source_asset_root = true;
    expect(false, "Hierarchy kept a part that became its own model");
    arm->source_asset_root = false;
    expect(false, "Hierarchy missed a part rejoining the mech");
    // Two parts trading places keep their count and parent.
    std::swap(root->children[0], root->children[1]);
    expect(false, "Hierarchy missed parts trading places");
    root->source_asset_root_name = "torso";
    expect(false, "Hierarchy missed the root's visual name changing");
    root->source_asset_root_name.clear();
    expect(false, "Hierarchy missed the root's visual name changing");

    // The same parts under another asset, where one name no longer identifies a part.
    const auto other_asset = std::make_shared<zcls::SourceAsset>(*asset);
    other_asset->nodes["torso"] = 2;
    const auto use_asset = [&](const std::shared_ptr<zcls::SourceAsset> &source) {
        for (auto *node : {root.get(), torso, arm, extra, pair, torso_pair})
            node->source_asset = source;
    };
    use_asset(other_asset);
    expect(false, "Hierarchy kept names from another asset");
    use_asset(asset);
    expect(false, "Hierarchy kept names from another asset");

    // What was found out about a model is dropped with the parts it was found for.
    cache.resolve(root.get()).checks.push_back({&cache, false, false, true});
    require(cache.resolve(root.get()).checks.size() == 1, "Hierarchy forgot a model check");
    zcls::node_set_name(arm, "rarm");
    require(cache.resolve(root.get()).checks.empty(), "Hierarchy kept an outdated model check");
    zcls::node_set_name(arm, "larm");
    structure = cache.resolve(root.get()).structure;

    // A failed update must not leave half of its matrices behind.
    place(torso);
    void *arm_data = std::exchange(arm->data, nullptr);
    bool refused = false;
    try {
        (void)cache.resolve(root.get());
    } catch (const std::runtime_error &) {
        refused = true;
    }
    arm->data = arm_data;
    require(refused, "Hierarchy accepted a part without data");
    expect(false, "Hierarchy differs after a failed update");
    cache.clear();
    expect(false, "Cleared hierarchy differs");

    // The layout is kept over the scenes, whatever moves between them.
    cache.start_scene();
    place(torso);
    expect(true, "Hierarchy of the scene before hid a moved part");
    cache.start_scene();
    zcls::node_set_name(arm, "rarm");
    expect(false, "Hierarchy of the scene before hid a renamed part");
    zcls::node_set_name(arm, "larm");
    expect(false, "Hierarchy missed a renamed part");

    // A part is destroyed between two scenes. The next part made may get its address.
    const auto destroy = [](zcls::Node *parent, zcls::Node *node) {
        require(zcls::node_remove_child(parent, node) == 0, "Hierarchy fixture failed");
        zcls::tree_destroy(node);
    };
    auto *first_gun = add(arm, "lgun");
    expect(false, "Hierarchy missed a new part");
    destroy(arm, first_gun);
    cache.start_scene();
    auto *second_gun = add(arm, "lgun");
    expect(second_gun == first_gun, "Hierarchy kept a destroyed part's place");
    destroy(arm, second_gun);
    cache.start_scene();
    auto *third_gun = add(torso, "lgun");
    expect(false, "Hierarchy kept a destroyed part's parent");
    destroy(torso, third_gun);
    cache.start_scene();
    expect(false, "Hierarchy kept a destroyed part");

    cache.resolve(root.get()).checks.push_back({&cache, false, false, true});
    cache.start_scene();
    require(cache.resolve(root.get()).checks.size() == 1,
            "Hierarchy forgot a model check in the next scene");
    for (std::uint64_t scene = 0; scene < lh::Cache::kScenesKept; ++scene)
        cache.start_scene();
    expect(true, "Hierarchy was forgotten too early");
    for (std::uint64_t scene = 0; scene <= lh::Cache::kScenesKept; ++scene)
        cache.start_scene();
    expect(false, "Hierarchy of a mech that is no longer drawn was kept");
}

// The scope must put back the flags and rounding it found.
void check_float_state_scope() {
    std::fenv_t outside;
    std::fegetenv(&outside);
    std::feclearexcept(FE_ALL_EXCEPT);
    std::fesetround(FE_DOWNWARD);
    volatile double zero = 0.0, third = 3.0, result = 0.0;
    result = 1.0 / third;
    const int flags = std::fetestexcept(FE_ALL_EXCEPT);
    {
        platform::FloatStateScope preserve;
        result = 1.0 / zero;
        std::fesetround(FE_UPWARD);
        require(std::fetestexcept(FE_DIVBYZERO) != 0, "Division fixture raised no flag");
    }
    (void)result;
    const bool restored = std::fetestexcept(FE_ALL_EXCEPT) == flags && (flags & FE_INEXACT) &&
                          std::fegetround() == FE_DOWNWARD;
    std::fesetenv(&outside);
    require(restored, "Float state scope did not restore flags and rounding");
}
