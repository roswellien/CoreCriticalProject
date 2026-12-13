#pragma once

// Ours (#971): native-tree helpers shared by prepared models and prepared cockpits.
// Both walk the same live mech tree, so they keep one copy of each rule.

#include "gamez/zclass/cls_node.h"
#include "platform/prepared_visuals.h"

#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace cc_mw3_re::prepared_nodes {

// The highest node of the same source asset above `node`: the mech instance
// root for a part of a mech. Nothing when the walk leaves the asset or the
// tree is shared, unless a detached subtree is allowed.
inline const zcls::Node *source_root(const zcls::Node *node, bool allow_detached_subtree = false) {
    const zcls::Node *root = node;
    for (unsigned depth = 0; !root->source_asset_root; ++depth) {
        if (depth >= 64 || root->parent_count() > 1)
            return nullptr;
        // Destroyed parts are attached below the world node after leaving the
        // mech tree. Their highest same-asset node is still a usable visual root.
        if (root->parent_count() == 0)
            return allow_detached_subtree ? root : nullptr;
        if (!root->parents || !root->parents[0])
            return nullptr;
        if (root->parents[0]->source_asset != node->source_asset)
            return allow_detached_subtree ? root : nullptr;
        root = root->parents[0];
    }
    return root;
}

struct MechAssetKey {
    std::string_view chassis;
    bool distance_lod{};
};

// "mech_<chassis>.flt" or the distance LOD "mech_<chassis>_1.flt" to its roster
// model. The view points into `asset`.
inline std::optional<MechAssetKey> mech_asset_key(const std::string &asset) {
    constexpr std::string_view prefix = "mech_";
    constexpr std::string_view extension = ".flt";
    const std::string_view name(asset);
    if (!name.starts_with(prefix) || !name.ends_with(extension))
        return std::nullopt;

    auto chassis = name.substr(prefix.size(), name.size() - prefix.size() - extension.size());
    bool distance_lod = false;
    constexpr std::string_view distance_suffix = "_1";
    if (chassis.ends_with(distance_suffix)) {
        chassis.remove_suffix(distance_suffix.size());
        distance_lod = true;
    }
    if (chassis.empty())
        return std::nullopt;
    return MechAssetKey{chassis, distance_lod};
}

// The native 3x4 matrix (row vectors, translation last) as a column-major 4x4.
inline ::platform::prepared::Matrix from_native(const float *m) {
    if (!m)
        throw std::runtime_error("Prepared model has no native transform");
    for (int i = 0; i < 12; ++i)
        if (!std::isfinite(m[i]))
            throw std::runtime_error("Prepared model has a nonfinite native transform");
    return {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10], m[2], m[5], m[8], m[11], 0, 0, 0, 1};
}

} // namespace cc_mw3_re::prepared_nodes
