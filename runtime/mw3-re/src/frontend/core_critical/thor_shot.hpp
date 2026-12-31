#pragma once

#include "frontend/sdl/log.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "live_hierarchy.hpp"
#include "mech3/shot_presentation.h"
#include "platform/float_state.hpp"
#include "prepared_models.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

namespace cc_mw3_re {

// Presentation-only Thor LB10X muzzle-flash and tracer alignment (#1231).
// Owned by FrameRenderer on the game thread after PreparedModels setup.
class ThorShotObserver final : public mech3::shot_presentation::Observer {
  public:
    static constexpr std::size_t kMaxTracers = 64;
    static constexpr std::size_t kMaxFlashes = 64;
    static constexpr float kMinSegmentLengthSq = 1e-8f;

    explicit ThorShotObserver(const PreparedModels &prepared) noexcept
        : prepared_(prepared), scope_(this) {}

    ~ThorShotObserver() noexcept override = default;

    ThorShotObserver(const ThorShotObserver &) = delete;
    ThorShotObserver &operator=(const ThorShotObserver &) = delete;

    void reset() noexcept { on_reset(); }

    std::size_t active_tracer_count() const noexcept {
        std::size_t count = 0;
        for (const auto &slot : tracers_)
            if (slot.active)
                ++count;
        return count;
    }

    std::size_t active_flash_count() const noexcept {
        std::size_t count = 0;
        for (const auto &slot : flashes_)
            if (slot.active)
                ++count;
        return count;
    }

    void on_fire_begin(const mech3::shot_presentation::FireContext &ctx) noexcept override {
        active_fire_ = {};
        if (!ctx.has_attached_fire || !ctx.mount_node)
            return;
        if (!is_lb10x_weapon(ctx.weapon_key, ctx.weapon_name) ||
            !is_firepoint03(ctx.firepoint_name))
            return;
        if (!finite_vec3(ctx.native_muzzle) || !finite_vec3(ctx.firepoint_offset))
            return;

        ::platform::FloatStateScope fp_scope;
        try {
            const auto *mount_node = static_cast<const zcls::Node *>(ctx.mount_node);
            const std::uint64_t mount_life = mount_node->fixture_life;
            std::uint64_t owner_life = 0;
            if (ctx.owner_node) {
                const auto *owner_node = static_cast<const zcls::Node *>(ctx.owner_node);
                owner_life = owner_node->fixture_life;
                const auto owner_proof = zcls::fixture_source_proof(owner_life);
                if (!owner_proof || !owner_proof->active || owner_proof->destroyed_path ||
                    owner_proof->destroyed_branch)
                    return;
            }

            std::array<float, 12> mount_world{};
            std::uint64_t pool_epoch = 0;
            std::uint64_t load_epoch = 0;
            if (!compute_live_world_matrix(mount_node, mount_life, 0, 0, false, mount_world,
                                           owner_life, &pool_epoch, &load_epoch))
                return;

            const auto muzzle = resolve_thor_muzzle(mount_node, mount_world);
            if (!muzzle)
                return;

            active_fire_.eligible = true;
            active_fire_.mount_node = mount_node;
            active_fire_.mount_life = mount_life;
            active_fire_.owner_life = owner_life;
            active_fire_.pool_epoch = pool_epoch;
            active_fire_.load_epoch = load_epoch;
            active_fire_.socket_world_at_fire = *muzzle;
            active_fire_.native_muzzle = {ctx.native_muzzle[0], ctx.native_muzzle[1],
                                          ctx.native_muzzle[2]};
            active_fire_.started_anim = 0;

            if (!logged_first_fire_) {
                logged_first_fire_ = true;
                const std::array<float, 3> delta{(*muzzle)[0] - ctx.native_muzzle[0],
                                                 (*muzzle)[1] - ctx.native_muzzle[1],
                                                 (*muzzle)[2] - ctx.native_muzzle[2]};
                sdlfe::log::line(
                    sdlfe::log::Level::info,
                    "[THOR_SHOT] first_fire native=(%.3f,%.3f,%.3f) "
                    "corrected=(%.3f,%.3f,%.3f) delta=(%.3f,%.3f,%.3f)\n",
                    ctx.native_muzzle[0], ctx.native_muzzle[1], ctx.native_muzzle[2], (*muzzle)[0],
                    (*muzzle)[1], (*muzzle)[2], delta[0], delta[1], delta[2]);
            }
        } catch (...) {
            active_fire_ = {};
        }
    }

    void on_fire_end() noexcept override { active_fire_ = {}; }

    void on_attached_anim(const mech3::shot_presentation::AttachedAnimEvent &ev) noexcept override {
        if (ev.anim_instance == 0)
            return;
        if (!active_fire_.eligible || ev.attach_node != active_fire_.mount_node) {
            evict_flash_by_anim(ev.anim_instance);
            return;
        }
        active_fire_.started_anim = ev.anim_instance;
        register_flash(ev.anim_instance);
    }

    void
    on_projectile_spawn(const mech3::shot_presentation::ProjectileSpawnEvent &ev) noexcept override {
        evict_tracer(ev.projectile, ev.projectile_node);
        if (!active_fire_.eligible || ev.is_instant || ev.projectile == 0 || !ev.projectile_node)
            return;
        if (!finite_vec3(ev.native_start))
            return;

        if (ev.fire_anim_instance != 0 && ev.attach_node == active_fire_.mount_node &&
            active_fire_.started_anim == 0) {
            active_fire_.started_anim = ev.fire_anim_instance;
            register_flash(ev.fire_anim_instance);
        }

        ::platform::FloatStateScope fp_scope;
        try {
            const auto *proj_node = static_cast<const zcls::Node *>(ev.projectile_node);
            const std::uint64_t node_life = proj_node->fixture_life;
            const auto proof = zcls::fixture_source_proof(node_life);
            if (!proof || proof->node_class != 5 || proof->pool_epoch != active_fire_.pool_epoch ||
                proof->load_epoch != active_fire_.load_epoch)
                return;

            const std::array<float, 3> start_offset{
                active_fire_.socket_world_at_fire[0] - ev.native_start[0],
                active_fire_.socket_world_at_fire[1] - ev.native_start[1],
                active_fire_.socket_world_at_fire[2] - ev.native_start[2]};
            if (!finite_vec3(start_offset.data()))
                return;

            TracerRecord *slot = allocate_tracer_slot();
            if (!slot) {
                log_overflow("tracer");
                return;
            }
            *slot = {};
            slot->active = true;
            slot->projectile = ev.projectile;
            slot->node = proj_node;
            slot->node_life = node_life;
            slot->pool_epoch = active_fire_.pool_epoch;
            slot->load_epoch = active_fire_.load_epoch;
            slot->native_start = {ev.native_start[0], ev.native_start[1], ev.native_start[2]};
            slot->start_offset = start_offset;
            slot->segment_sampled = false;
            slot->segment_start = slot->native_start;
            slot->segment_end = slot->native_start;
            slot->commit_count = 0;
            may_have_records_ = true;
        } catch (...) {
        }
    }

    void on_projectile_commit(
        const mech3::shot_presentation::ProjectileCommitEvent &ev) noexcept override {
        if (ev.projectile == 0)
            return;
        for (auto &slot : tracers_) {
            if (!slot.active || slot.projectile != ev.projectile)
                continue;
            if (slot.node != ev.projectile_node) {
                slot = {};
                return;
            }
            ++slot.commit_count;
            if (!slot.segment_sampled) {
                if (!finite_vec3(ev.segment_start) || !finite_vec3(ev.segment_end)) {
                    slot = {};
                    return;
                }
                slot.segment_start = {ev.segment_start[0], ev.segment_start[1],
                                      ev.segment_start[2]};
                slot.segment_end = {ev.segment_end[0], ev.segment_end[1], ev.segment_end[2]};
                slot.segment_sampled = true;
            }
            // commit_one trails by one step: commit 1 sets P0, commit 2 sets P1 (interp blends
            // P0->P1), commit 3 moves past P1 so the first segment is finished.
            if (slot.commit_count >= 3u)
                slot = {};
            return;
        }
    }

    void on_projectile_retire(
        const mech3::shot_presentation::ProjectileRetireEvent &ev) noexcept override {
        evict_tracer(ev.projectile, ev.projectile_node);
    }

    void
    on_anim_translate(const mech3::shot_presentation::AnimTranslateEvent &ev) noexcept override {
        if (ev.target_node_life != 0) {
            for (auto &slot : flashes_) {
                if (slot.active && slot.target_life == ev.target_node_life &&
                    slot.anim_instance != ev.anim_instance)
                    slot = {};
            }
        }
        if (ev.anim_instance == 0)
            return;
        for (auto &slot : flashes_) {
            if (!slot.active || slot.anim_instance != ev.anim_instance)
                continue;
            if (ev.ref_id != -200 || ev.attach_node != slot.mount_node ||
                ev.attach_node_life != slot.mount_life || !ev.target_node ||
                ev.target_node_life == 0 || !finite_vec3(ev.event_offset)) {
                slot = {};
                return;
            }
            const auto proof = zcls::fixture_source_proof(ev.target_node_life);
            if (!proof || proof->node_class != 5 || proof->pool_epoch != slot.pool_epoch ||
                proof->load_epoch != slot.load_epoch) {
                slot = {};
                return;
            }
            slot.target_node = static_cast<const zcls::Node *>(ev.target_node);
            slot.target_life = ev.target_node_life;
            slot.event_offset = {ev.event_offset[0], ev.event_offset[1], ev.event_offset[2]};
            return;
        }
    }

    void on_reset() noexcept override {
        active_fire_ = {};
        for (auto &slot : tracers_)
            slot = {};
        for (auto &slot : flashes_)
            slot = {};
        may_have_records_ = false;
    }

    bool resolve_render_offset(const void *node_ptr, mech3::shot_presentation::NodeId node_life,
                               float out_world_offset[3]) noexcept override {
        if (!may_have_records_ || !node_ptr || node_life == 0 || !out_world_offset)
            return false;

        bool any_active = false;
        TracerRecord *matched_tracer = nullptr;
        for (auto &slot : tracers_) {
            if (!slot.active)
                continue;
            any_active = true;
            if (slot.node_life == node_life) {
                matched_tracer = &slot;
                break;
            }
        }
        FlashRecord *matched_flash = nullptr;
        if (!matched_tracer) {
            for (auto &slot : flashes_) {
                if (!slot.active)
                    continue;
                any_active = true;
                if (slot.target_life == node_life) {
                    matched_flash = &slot;
                    break;
                }
            }
        }
        if (!matched_tracer && !matched_flash) {
            if (!any_active)
                may_have_records_ = false;
            return false;
        }

        ::platform::FloatStateScope fp_scope;
        try {
            if (matched_tracer)
                return resolve_tracer_offset(*matched_tracer, node_ptr, out_world_offset);
            return resolve_flash_offset(*matched_flash, node_ptr, out_world_offset);
        } catch (...) {
            if (matched_tracer)
                *matched_tracer = {};
            if (matched_flash)
                *matched_flash = {};
            return false;
        }
    }

  private:
    struct ActiveFire {
        bool eligible{};
        const zcls::Node *mount_node{};
        std::uint64_t mount_life{};
        std::uint64_t owner_life{};
        std::uint64_t pool_epoch{};
        std::uint64_t load_epoch{};
        std::array<float, 3> socket_world_at_fire{};
        std::array<float, 3> native_muzzle{};
        mech3::shot_presentation::OpaqueHandle started_anim{};
    };

    struct TracerRecord {
        bool active{};
        mech3::shot_presentation::OpaqueHandle projectile{};
        const zcls::Node *node{};
        std::uint64_t node_life{};
        std::uint64_t pool_epoch{};
        std::uint64_t load_epoch{};
        std::array<float, 3> native_start{};
        std::array<float, 3> start_offset{};
        bool segment_sampled{};
        std::array<float, 3> segment_start{};
        std::array<float, 3> segment_end{};
        std::uint32_t commit_count{};
    };

    struct FlashRecord {
        bool active{};
        mech3::shot_presentation::OpaqueHandle anim_instance{};
        const zcls::Node *mount_node{};
        std::uint64_t mount_life{};
        std::uint64_t owner_life{};
        std::uint64_t pool_epoch{};
        std::uint64_t load_epoch{};
        const zcls::Node *target_node{};
        std::uint64_t target_life{};
        std::array<float, 3> event_offset{};
    };

    static bool finite_vec3(const float v[3]) noexcept {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    }

    static bool is_ascii_iequals(const char *text, std::string_view expected) noexcept {
        if (!text)
            return false;
        const std::string_view actual(text);
        if (actual.size() != expected.size())
            return false;
        for (std::size_t i = 0; i < actual.size(); ++i) {
            char a = actual[i];
            char b = expected[i];
            if (a >= 'A' && a <= 'Z')
                a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z')
                b = static_cast<char>(b - 'A' + 'a');
            if (a != b)
                return false;
        }
        return true;
    }

    static bool is_lb10x_weapon(const char *key, const char *name) noexcept {
        return is_ascii_iequals(key, "lb10xac") || is_ascii_iequals(name, "lb10xac");
    }

    static bool is_firepoint03(const char *name) noexcept {
        return is_ascii_iequals(name, "firepoint03");
    }

    static bool compute_live_world_matrix(const zcls::Node *node, std::uint64_t expected_life,
                                          std::uint64_t expected_pool_epoch,
                                          std::uint64_t expected_load_epoch, bool require_epochs,
                                          std::array<float, 12> &out_world,
                                          std::uint64_t required_ancestor_life = 0,
                                          std::uint64_t *out_pool_epoch = nullptr,
                                          std::uint64_t *out_load_epoch = nullptr) {
        if (!node || expected_life == 0)
            return false;
        const auto leaf_proof = zcls::fixture_source_proof(expected_life);
        if (!leaf_proof || leaf_proof->node_class != 5 || !leaf_proof->active ||
            leaf_proof->destroyed_path || leaf_proof->destroyed_branch)
            return false;
        if (require_epochs && (leaf_proof->pool_epoch != expected_pool_epoch ||
                               leaf_proof->load_epoch != expected_load_epoch))
            return false;

        const std::uint64_t pool_epoch = leaf_proof->pool_epoch;
        const std::uint64_t load_epoch = leaf_proof->load_epoch;
        if (node->fixture_life != expected_life || node->cls() != 5 || (node->flags() & 4u) == 0u)
            return false;

        std::array<const zcls::Node *, 64> chain{};
        std::size_t depth = 0;
        bool found_required_ancestor = (required_ancestor_life == 0);
        const zcls::Node *current = node;
        while (current) {
            if (depth >= chain.size())
                return false;
            for (std::size_t i = 0; i < depth; ++i) {
                if (chain[i] == current)
                    return false;
            }
            const auto proof = zcls::fixture_source_proof(current->fixture_life);
            if (!proof || proof->pool_epoch != pool_epoch || proof->load_epoch != load_epoch)
                return false;
            if (required_ancestor_life != 0 && current->fixture_life == required_ancestor_life)
                found_required_ancestor = true;

            const int cls = current->cls();
            if (cls == 5) {
                if (!current->data || (current->flags() & 4u) == 0u || proof->destroyed_path ||
                    proof->destroyed_branch)
                    return false;
            } else if (cls == 2) {
                chain[depth++] = current;
                break;
            } else if (cls == 6 || cls == 7 || cls == 11) {
                if ((current->flags() & 4u) == 0u || proof->destroyed_path ||
                    proof->destroyed_branch)
                    return false;
            } else {
                return false;
            }

            chain[depth++] = current;
            const int32_t parent_count = current->parent_count();
            if (parent_count == 0)
                break;
            if (parent_count != 1 || !current->parents || !current->parents[0])
                return false;
            current = current->parents[0];
        }
        if (!found_required_ancestor)
            return false;

        ::platform::prepared::Matrix world = mw34::donor::identity();
        for (std::size_t i = depth; i-- > 0;) {
            if (chain[i]->cls() == 5) {
                const auto local = live_hierarchy::object_transform(*chain[i]);
                world = mw34::donor::product(world, local.matrix());
            }
        }
        out_world = {static_cast<float>(world[0]),  static_cast<float>(world[4]),
                     static_cast<float>(world[8]),  static_cast<float>(world[1]),
                     static_cast<float>(world[5]),  static_cast<float>(world[9]),
                     static_cast<float>(world[2]),  static_cast<float>(world[6]),
                     static_cast<float>(world[10]), static_cast<float>(world[3]),
                     static_cast<float>(world[7]),  static_cast<float>(world[11])};
        for (const float v : out_world) {
            if (!std::isfinite(v))
                return false;
        }
        if (out_pool_epoch)
            *out_pool_epoch = pool_epoch;
        if (out_load_epoch)
            *out_load_epoch = load_epoch;
        return true;
    }

    std::optional<std::array<float, 3>>
    resolve_thor_muzzle(const zcls::Node *mount_node,
                        const std::array<float, 12> &mount_world) const {
        ::platform::ModelDrawContext draw_ctx{};
        draw_ctx.node = mount_node;
        draw_ctx.ordinary = true;
        draw_ctx.opacity = 1.f;
        draw_ctx.model_to_world = mount_world.data();
        return prepared_.thor_muzzle(draw_ctx);
    }

    void evict_tracer(mech3::shot_presentation::OpaqueHandle projectile,
                      const void *projectile_node) noexcept {
        for (auto &slot : tracers_) {
            if (!slot.active)
                continue;
            if ((projectile != 0 && slot.projectile == projectile) ||
                (projectile_node && slot.node == projectile_node))
                slot = {};
        }
    }

    void evict_flash_by_anim(mech3::shot_presentation::OpaqueHandle anim_instance) noexcept {
        for (auto &slot : flashes_) {
            if (slot.active && slot.anim_instance == anim_instance)
                slot = {};
        }
    }

    void register_flash(mech3::shot_presentation::OpaqueHandle anim_instance) noexcept {
        FlashRecord *slot = nullptr;
        for (auto &entry : flashes_) {
            if (entry.active && entry.anim_instance == anim_instance) {
                slot = &entry;
                break;
            }
        }
        if (!slot)
            slot = allocate_flash_slot();
        if (!slot) {
            log_overflow("flash");
            return;
        }
        *slot = {};
        slot->active = true;
        slot->anim_instance = anim_instance;
        slot->mount_node = active_fire_.mount_node;
        slot->mount_life = active_fire_.mount_life;
        slot->owner_life = active_fire_.owner_life;
        slot->pool_epoch = active_fire_.pool_epoch;
        slot->load_epoch = active_fire_.load_epoch;
        may_have_records_ = true;
    }

    TracerRecord *allocate_tracer_slot() noexcept {
        for (auto &slot : tracers_) {
            if (!slot.active)
                return &slot;
        }
        for (auto &slot : tracers_) {
            const auto proof = zcls::fixture_source_proof(slot.node_life);
            if (!proof || proof->pool_epoch != slot.pool_epoch ||
                proof->load_epoch != slot.load_epoch || !proof->active) {
                slot = {};
                return &slot;
            }
        }
        return nullptr;
    }

    FlashRecord *allocate_flash_slot() noexcept {
        for (auto &slot : flashes_) {
            if (!slot.active)
                return &slot;
        }
        for (auto &slot : flashes_) {
            const auto mount_proof = zcls::fixture_source_proof(slot.mount_life);
            const bool mount_dead = !mount_proof || mount_proof->pool_epoch != slot.pool_epoch ||
                                    mount_proof->load_epoch != slot.load_epoch ||
                                    !mount_proof->active;
            bool target_dead = false;
            if (slot.target_life != 0) {
                const auto target_proof = zcls::fixture_source_proof(slot.target_life);
                target_dead = !target_proof || target_proof->pool_epoch != slot.pool_epoch ||
                              target_proof->load_epoch != slot.load_epoch || !target_proof->active;
            }
            if (mount_dead || target_dead) {
                slot = {};
                return &slot;
            }
        }
        return nullptr;
    }

    bool resolve_tracer_offset(TracerRecord &record, const void *node_ptr,
                               float out_world_offset[3]) {
        if (record.node != node_ptr) {
            record = {};
            return false;
        }
        std::array<float, 12> node_world{};
        if (!compute_live_world_matrix(record.node, record.node_life, record.pool_epoch,
                                       record.load_epoch, true, node_world)) {
            record = {};
            return false;
        }
        const std::array<float, 3> displayed_pos{node_world[9], node_world[10], node_world[11]};
        float t = 0.0f;
        if (record.segment_sampled) {
            const float sx = record.segment_end[0] - record.segment_start[0];
            const float sy = record.segment_end[1] - record.segment_start[1];
            const float sz = record.segment_end[2] - record.segment_start[2];
            const float seg_len_sq = sx * sx + sy * sy + sz * sz;
            if (!std::isfinite(seg_len_sq) || seg_len_sq <= kMinSegmentLengthSq) {
                t = 1.0f;
            } else {
                const float rx = displayed_pos[0] - record.segment_start[0];
                const float ry = displayed_pos[1] - record.segment_start[1];
                const float rz = displayed_pos[2] - record.segment_start[2];
                const float raw_t = (rx * sx + ry * sy + rz * sz) / seg_len_sq;
                if (!std::isfinite(raw_t)) {
                    record = {};
                    return false;
                }
                t = std::clamp(raw_t, 0.0f, 1.0f);
            }
        }
        const float weight = 1.0f - t;
        if (!(weight > 0.0f))
            return false;
        out_world_offset[0] = record.start_offset[0] * weight;
        out_world_offset[1] = record.start_offset[1] * weight;
        out_world_offset[2] = record.start_offset[2] * weight;
        if (!finite_vec3(out_world_offset)) {
            record = {};
            return false;
        }
        if (!logged_first_tracer_resolve_) {
            logged_first_tracer_resolve_ = true;
            sdlfe::log::line(
                sdlfe::log::Level::info,
                "[THOR_SHOT] first_tracer_resolve native=(%.3f,%.3f,%.3f) "
                "corrected=(%.3f,%.3f,%.3f) offset=(%.3f,%.3f,%.3f) t=%.3f\n",
                displayed_pos[0], displayed_pos[1], displayed_pos[2],
                displayed_pos[0] + out_world_offset[0], displayed_pos[1] + out_world_offset[1],
                displayed_pos[2] + out_world_offset[2], out_world_offset[0], out_world_offset[1],
                out_world_offset[2], t);
        }
        return true;
    }

    bool resolve_flash_offset(FlashRecord &record, const void *node_ptr,
                              float out_world_offset[3]) {
        if (record.target_node != node_ptr) {
            record = {};
            return false;
        }
        std::array<float, 12> target_world{};
        if (!compute_live_world_matrix(record.target_node, record.target_life, record.pool_epoch,
                                       record.load_epoch, true, target_world)) {
            record = {};
            return false;
        }
        std::array<float, 12> mount_world{};
        if (!compute_live_world_matrix(record.mount_node, record.mount_life, record.pool_epoch,
                                       record.load_epoch, true, mount_world, record.owner_life)) {
            record = {};
            return false;
        }
        const auto muzzle = resolve_thor_muzzle(record.mount_node, mount_world);
        if (!muzzle) {
            record = {};
            return false;
        }
        const std::array<float, 3> native_pos{target_world[9], target_world[10], target_world[11]};
        const std::array<float, 3> corrected_pos{(*muzzle)[0] + record.event_offset[0],
                                                 (*muzzle)[1] + record.event_offset[1],
                                                 (*muzzle)[2] + record.event_offset[2]};
        out_world_offset[0] = corrected_pos[0] - native_pos[0];
        out_world_offset[1] = corrected_pos[1] - native_pos[1];
        out_world_offset[2] = corrected_pos[2] - native_pos[2];
        if (!finite_vec3(out_world_offset)) {
            record = {};
            return false;
        }
        if (!logged_first_flash_resolve_) {
            logged_first_flash_resolve_ = true;
            sdlfe::log::line(
                sdlfe::log::Level::info,
                "[THOR_SHOT] first_flash_resolve native=(%.3f,%.3f,%.3f) "
                "corrected=(%.3f,%.3f,%.3f) offset=(%.3f,%.3f,%.3f)\n",
                native_pos[0], native_pos[1], native_pos[2], corrected_pos[0], corrected_pos[1],
                corrected_pos[2], out_world_offset[0], out_world_offset[1], out_world_offset[2]);
        }
        return true;
    }

    void log_overflow(const char *kind) noexcept {
        if (logged_overflow_)
            return;
        logged_overflow_ = true;
        sdlfe::log::line(sdlfe::log::Level::warn,
                         "[THOR_SHOT] capacity_limit kind=%s; retaining original rendering\n",
                         kind);
    }

    const PreparedModels &prepared_;
    ActiveFire active_fire_{};
    std::array<TracerRecord, kMaxTracers> tracers_{};
    std::array<FlashRecord, kMaxFlashes> flashes_{};
    bool may_have_records_{};
    bool logged_first_fire_{};
    bool logged_first_flash_resolve_{};
    bool logged_first_tracer_resolve_{};
    bool logged_overflow_{};
    mech3::shot_presentation::ScopedObserver scope_;
};

} // namespace cc_mw3_re
