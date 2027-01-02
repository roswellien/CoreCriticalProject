#pragma once

#include "prepared_model_nodes.hpp"
#include "renderer/donor_retarget.hpp"

#include "gamez/zclass/cls_data.h"

#include <array>
#include <cfenv>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace cc_mw3_re::live_hierarchy {

using ::platform::prepared::Matrix;
using zcls::Node;
using Poses = std::map<std::string, Matrix>;

// Where every part of a live mech is, relative to its root.
struct Hierarchy {
    Poses poses;
    std::map<const Node *, Matrix> nodes;
    std::map<std::string, const Node *> targets;
};

inline std::string_view source_node_name(const Node *node, const Node *root) {
    if (node == root && root->source_asset_root && !root->source_asset_root_name.empty())
        return root->source_asset_root_name;
    return node->name();
}

// A part's own transform as the game stores it. The game marks some as identity.
struct LocalTransform {
    bool identity{true};
    std::array<float, 12> values{};

    bool same_bits(const LocalTransform &other) const {
        return identity == other.identity &&
               std::memcmp(values.data(), other.values.data(), sizeof values) == 0;
    }
    Matrix matrix() const {
        return identity ? mw34::donor::identity() : prepared_nodes::from_native(values.data());
    }
};

inline LocalTransform object_transform(const Node &node) {
    const auto *data = static_cast<const zcls::Object3d *>(node.data);
    if (!data)
        throw std::runtime_error("Prepared source control has no class data");
    LocalTransform transform;
    if (data->get<uint32_t>(0) & 8)
        return transform;
    transform.identity = false;
    std::memcpy(transform.values.data(), data->raw + 0x30, sizeof transform.values);
    return transform;
}

inline LocalTransform child_transform(const Node &child) {
    if (child.cls() == 5)
        return object_transform(child);
    if (child.cls() != 6)
        throw std::runtime_error("Prepared source hierarchy contains an "
                                 "unsupported transform class");
    return {};
}

inline bool belongs_to(const Node &child, const Node &root) {
    return child.source_asset == root.source_asset && !child.source_asset_root;
}

// One part, in the breadth-first order the hierarchy is walked in. The pointers lead into
// the Hierarchy's maps, whose entries never move.
struct Step {
    const Node *node{};
    std::size_t parent{};
    std::string name;
    LocalTransform local;
    Matrix *position{};
    Matrix *pose{}; // Null for a part whose name does not identify it.
};

inline Hierarchy build(const Node *root, std::vector<Step> *steps = nullptr) {
    Hierarchy output;
    struct Pending {
        const Node *node;
        std::size_t parent;
        LocalTransform local;
        Matrix *position;
    };
    auto &root_position = output.nodes.emplace(root, mw34::donor::identity()).first->second;
    std::vector<Pending> pending{{root, 0, {}, &root_position}};
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (i >= 4096)
            throw std::runtime_error("Prepared source hierarchy exceeds its node limit");
        const auto [node, parent, local, position] = pending[i];
        const std::string name(source_node_name(node, root));
        const auto canonical = root->source_asset->nodes.find(name);
        Matrix *pose = nullptr;
        if (canonical != root->source_asset->nodes.end() && canonical->second == 1) {
            const auto [entry, inserted] = output.poses.emplace(name, *position);
            if (inserted)
                pose = &entry->second;
            output.targets.emplace(name, node);
        }
        if (steps)
            steps->push_back({node, parent, name, local, position, pose});
        for (int child = 0; child < node->child_count(); ++child) {
            const auto *next = node->children[child];
            if (!belongs_to(*next, *root))
                continue;
            const auto transform = child_transform(*next);
            const auto [entry, inserted] =
                output.nodes.emplace(next, mw34::donor::product(*position, transform.matrix()));
            if (!inserted)
                throw std::runtime_error("Prepared source hierarchy is shared or cyclic");
            pending.push_back({next, i, transform, &entry->second});
        }
    }
    return output;
}

// Main thread only. The game draws a mech one part at a time, and every part needs the
// whole mech's hierarchy. This keeps it between the parts of one scene, and from one scene
// to the next. A kept node is only read after the walk from the live root has reached it, so
// one that was freed in between is never touched. Each use walks the live mech again: a
// moved part gets its new matrix, worked out exactly as build() does, and any other
// difference builds the hierarchy anew. A SourceAsset's own name counts are not compared:
// they are fixed once the asset is loaded.
class Cache {
  public:
    struct Entry {
        Hierarchy live;
        // Changes whenever the parts or their names do, and is never reused.
        std::uint64_t structure{};

        // What was found out about one model against this structure.
        struct ModelCheck {
            const void *model{};
            bool missing_rig_frame{}, missing_batch_frame{}, sources_valid{};
        };
        std::vector<ModelCheck> checks;

      private:
        friend class Cache;
        std::vector<Step> steps;
        std::vector<bool> moved; // Scratch for refresh().
        // Keeps the asset's address from being reused by another one.
        std::shared_ptr<const zcls::SourceAsset> asset;
        unsigned rounding{};
        std::uint64_t last_used_scene{};
    };

    Entry &resolve(const Node *root) {
        auto &entry = entries_[root];
        const unsigned rounding = float_control();
        bool current = false;
        if (!entry.steps.empty() && entry.rounding == rounding) {
            try {
                current = refresh(entry, root);
            } catch (...) {
                entry = {}; // Only some matrices were updated.
                throw;
            }
        }
        if (!current) {
            entry = {};
            std::vector<Step> steps;
            entry.live = build(root, &steps);
            entry.asset = root->source_asset;
            entry.rounding = rounding;
            entry.structure = ++last_structure_;
            entry.steps = std::move(steps);
        }
        entry.last_used_scene = scene_;
        return entry;
    }

    // Forgets the mechs that have not been drawn for a while: they may be gone. A frame has
    // several scenes, and some of them draw no mech.
    void start_scene() {
        ++scene_;
        std::erase_if(entries_, [&](const auto &entry) {
            return scene_ - entry.second.last_used_scene > kScenesKept;
        });
    }

    // When the chosen models change: what was found out about them no longer holds.
    void clear() noexcept { entries_.clear(); }

    // A few frames. Too few would only cost a rebuild.
    static constexpr std::uint64_t kScenesKept = 64;

  private:
    // Matrices are only kept while the rounding and other control bits stay the same.
    static unsigned float_control() {
#if defined(__SSE__) || defined(_M_X64)
        return _mm_getcsr() & ~0x3fu;
#else
        return unsigned(std::fegetround());
#endif
    }

    // False when the mech is no longer made of the same parts. Some matrices may have been
    // updated by then, so the caller must build it anew.
    static bool refresh(Entry &entry, const Node *root) {
        auto &steps = entry.steps;
        if (root->source_asset != entry.asset)
            return false;
        entry.moved.assign(steps.size(), false);
        std::size_t found = 1; // The root is the first step.
        for (std::size_t i = 0; i < found; ++i) {
            // This node was just reached from the live mech, so it is safe to read.
            const auto *node = steps[i].node;
            if (steps[i].name != source_node_name(node, root))
                return false;
            for (int child = 0; child < node->child_count(); ++child) {
                const auto *next = node->children[child];
                if (!belongs_to(*next, *root))
                    continue;
                if (found == steps.size() || steps[found].node != next || steps[found].parent != i)
                    return false;
                auto &step = steps[found];
                const auto local = child_transform(*next);
                if (entry.moved[i] || !step.local.same_bits(local)) {
                    step.local = local;
                    *step.position = mw34::donor::product(*steps[i].position, local.matrix());
                    if (step.pose)
                        *step.pose = *step.position;
                    entry.moved[found] = true;
                }
                ++found;
            }
        }
        return found == steps.size();
    }

    std::map<const Node *, Entry> entries_;
    std::uint64_t last_structure_{};
    std::uint64_t scene_{};
};

} // namespace cc_mw3_re::live_hierarchy
