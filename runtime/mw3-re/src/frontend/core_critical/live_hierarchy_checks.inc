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
    add(root.get(), "pair");
    add(torso, "pair");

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
    gun->source_asset_root = false;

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
}

// The scope must put back exactly what it found: flags, rounding and exception masks.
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
