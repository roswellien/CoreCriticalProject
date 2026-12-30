#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cc::geometry {

// Authoritative primary reason a 3D model or draw stayed on the CPU path.
// A model can satisfy multiple blockers simultaneously; the recorded reason is
// the first blocker hit in the producer's actual decision order, not
// necessarily the sole unsupported feature on that model.
enum class CpuReason : std::uint8_t {
    none = 0,
    // Model-level routes (gmod_draw.cpp / gmod_geometry.cpp):
    no_matrix,
    native_sky,
    point_model,
    billboard_model,
    other_model_type,
    morph_model,
    model_lights,
    missing_geometry,
    overlay_model,
    second_pass_model,
    model_opacity,
    uv_scroll,
    missing_material,
    material_alpha,
    texture_cycle,
    material_priority,
    polygon_arity,
    missing_texture,
    missing_uvs,
    texture_alpha_type,
    invalid_texture_handle,
    unsupported_texture_addressing,
    transparent_queue_capacity,
    transparent_clip_capacity,
    transparent_native_lighting,
    transparent_native_fog,
    transparent_native_colour_clip,
    transparent_native_cache,
    transparent_native_state,
    transparent_native_arithmetic,
    transparent_vertex_colour,
    far_plane,
    prepared_binding_deferred,
    backend_invalid_context,
    backend_refusal,
    carved_detail_remainder,
    // Prepared CPU fallback (frame_renderer.cpp emit_prepared):
    prepared_cpu_deformation,
    // Non-model CPU 3D producers:
    particle_sprite,
    sprite_billboard,
    lens_flare,
    effect_missile_exhaust,
    effect_missile_trail,
    effect_blast_fire,
    effect_blast_smoke,
    effect_blast_sheet,
    weather_rain,
    clear_fan,
    tint_quad,
    // Screen-space 2D canvas and HUD panel draws:
    screen_2d_canvas_rectangle,
    screen_2d_canvas_stroke,
    screen_2d_hud_panel,
    // Unlabelled fallback buckets (never silently dropped):
    unlabelled_points,
    unlabelled_overlay,
    unlabelled_transparent,
    unlabelled_tl_draw,
    count
};

inline constexpr std::size_t kCpuReasonCount = static_cast<std::size_t>(CpuReason::count);

inline constexpr std::size_t cpu_reason_index(CpuReason reason) noexcept {
    const auto index = static_cast<std::size_t>(reason);
    return index < kCpuReasonCount ? index : 0;
}

inline constexpr const char *cpu_reason_name(CpuReason reason) noexcept {
    switch (reason) {
    case CpuReason::none:
        return "none";
    case CpuReason::no_matrix:
        return "no-matrix";
    case CpuReason::native_sky:
        return "native-sky";
    case CpuReason::point_model:
        return "point-model";
    case CpuReason::billboard_model:
        return "billboard-model";
    case CpuReason::other_model_type:
        return "other-model-type";
    case CpuReason::morph_model:
        return "morph-model";
    case CpuReason::model_lights:
        return "model-lights";
    case CpuReason::missing_geometry:
        return "missing-geometry";
    case CpuReason::overlay_model:
        return "overlay-model";
    case CpuReason::second_pass_model:
        return "second-pass-model";
    case CpuReason::model_opacity:
        return "model-opacity";
    case CpuReason::uv_scroll:
        return "uv-scroll";
    case CpuReason::missing_material:
        return "missing-material";
    case CpuReason::material_alpha:
        return "material-alpha";
    case CpuReason::texture_cycle:
        return "texture-cycle";
    case CpuReason::material_priority:
        return "material-priority";
    case CpuReason::polygon_arity:
        return "polygon-arity";
    case CpuReason::missing_texture:
        return "missing-texture";
    case CpuReason::missing_uvs:
        return "missing-uvs";
    case CpuReason::texture_alpha_type:
        return "texture-alpha-type";
    case CpuReason::invalid_texture_handle:
        return "invalid-texture-handle";
    case CpuReason::unsupported_texture_addressing:
        return "unsupported-texture-addressing";
    case CpuReason::transparent_queue_capacity:
        return "transparent-queue-capacity";
    case CpuReason::transparent_clip_capacity:
        return "transparent-clip-capacity";
    case CpuReason::transparent_native_lighting:
        return "transparent-native-lighting";
    case CpuReason::transparent_native_fog:
        return "transparent-native-fog";
    case CpuReason::transparent_native_colour_clip:
        return "transparent-native-colour-clip";
    case CpuReason::transparent_native_cache:
        return "transparent-native-cache";
    case CpuReason::transparent_native_state:
        return "transparent-native-state";
    case CpuReason::transparent_native_arithmetic:
        return "transparent-native-arithmetic";
    case CpuReason::transparent_vertex_colour:
        return "transparent-vertex-colour";
    case CpuReason::far_plane:
        return "far-plane";
    case CpuReason::prepared_binding_deferred:
        return "prepared-binding-deferred";
    case CpuReason::backend_invalid_context:
        return "backend-invalid-context";
    case CpuReason::backend_refusal:
        return "backend-refusal";
    case CpuReason::carved_detail_remainder:
        return "carved-detail-remainder";
    case CpuReason::prepared_cpu_deformation:
        return "prepared-cpu-deformation";
    case CpuReason::particle_sprite:
        return "particle-sprite";
    case CpuReason::sprite_billboard:
        return "sprite-billboard";
    case CpuReason::lens_flare:
        return "lens-flare";
    case CpuReason::effect_missile_exhaust:
        return "effect-missile-exhaust";
    case CpuReason::effect_missile_trail:
        return "effect-missile-trail";
    case CpuReason::effect_blast_fire:
        return "effect-blast-fire";
    case CpuReason::effect_blast_smoke:
        return "effect-blast-smoke";
    case CpuReason::effect_blast_sheet:
        return "effect-blast-sheet";
    case CpuReason::weather_rain:
        return "weather-rain";
    case CpuReason::clear_fan:
        return "clear-fan";
    case CpuReason::tint_quad:
        return "tint-quad";
    case CpuReason::screen_2d_canvas_rectangle:
        return "screen-2d-canvas-rectangle";
    case CpuReason::screen_2d_canvas_stroke:
        return "screen-2d-canvas-stroke";
    case CpuReason::screen_2d_hud_panel:
        return "screen-2d-hud-panel";
    case CpuReason::unlabelled_points:
        return "unlabelled-points";
    case CpuReason::unlabelled_overlay:
        return "unlabelled-overlay";
    case CpuReason::unlabelled_transparent:
        return "unlabelled-transparent";
    case CpuReason::unlabelled_tl_draw:
        return "unlabelled-tl-draw";
    case CpuReason::count:
        break;
    }
    return "unknown";
}

// zcls::Node stores a fixed 36-byte (0x24) name field in raw[0x00..0x23]
// immediately before flags at offset 0x24, so unterminated names must stop
// there rather than reading into adjacent node fields.
inline std::string_view bounded_cpu_name(const char *raw_name,
                                         std::size_t max_length = 0x24) noexcept {
    if (!raw_name || raw_name[0] == '\0')
        return {};
    std::size_t length = 0;
    while (length < max_length && raw_name[length] != '\0')
        ++length;
    return std::string_view(raw_name, length);
}

// Replace ASCII control bytes before storing names or formatting strict errors
// so malformed or binary node bytes cannot corrupt logs.
inline std::string sanitize_cpu_name(std::string_view raw_name) {
    std::string sanitized;
    sanitized.reserve(raw_name.size());
    for (const char ch : raw_name) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool is_ascii_control = byte < 0x20u || byte == 0x7fu;
        sanitized.push_back(is_ascii_control ? '?' : ch);
    }
    return sanitized;
}

inline std::string strict_model_error(CpuReason reason, const char *raw_name) {
    const std::string name = sanitize_cpu_name(bounded_cpu_name(raw_name));
    std::string message = "Strict GPU geometry: unsupported model (reason=";
    message += cpu_reason_name(reason);
    message += ", name=";
    message += name.empty() ? "(unnamed)" : name;
    message += ")";
    return message;
}

inline std::string strict_draw_error(CpuReason reason, std::string_view raw_name) {
    const std::string name = sanitize_cpu_name(raw_name);
    std::string message = "Strict GPU geometry: CPU 3D draw is not implemented (reason=";
    message += cpu_reason_name(reason);
    message += ", name=";
    message += name.empty() ? "(unnamed)" : name;
    message += ")";
    return message;
}

struct CpuNameCount {
    std::string name;
    std::uint64_t models{};
    std::uint64_t draws{};
};

struct CpuReasonSummary {
    CpuReason reason{CpuReason::none};
    std::uint64_t models{};
    std::uint64_t draws{};
    std::vector<CpuNameCount> top_names;
};

struct CpuCensusSnapshot {
    std::uint64_t total_models{};
    std::uint64_t total_draws{};
    std::array<CpuReasonSummary, kCpuReasonCount> reasons{};
    std::size_t interned_names{};
    std::uint64_t name_intern_requests{};
    bool name_table_capped{};

    const CpuReasonSummary &at(CpuReason reason) const noexcept {
        return reasons[cpu_reason_index(reason)];
    }
};

// Bounded, owned per-reason CPU geometry census.
// Model invocations are cumulative (matching Statistics::unsupported_models).
// Names are copied/interned at most once per model identity within a load epoch;
// draw-path updates touch only integer counters with no per-frame scans or sorts.
class CpuCensus {
  public:
    // kNoNameId (0) identifies an unnamed model only; kStaticNameId requests the
    // renderer's preinterned static producer name for non-model or overridden draws.
    static constexpr std::uint32_t kNoNameId = 0;
    static constexpr std::uint32_t kOverflowNameId = 1;
    static constexpr std::uint32_t kStaticNameId = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::size_t kMaxInternedNames = 2048;
    static constexpr std::size_t kMaxIdentityCache = 8192;
    static constexpr std::size_t kTopNamesLimit = 5;

    CpuCensus() {
        interned_names_.reserve(64);
        interned_names_.emplace_back("(unnamed)");
        interned_names_.emplace_back("(other)");
    }

    void reset_identity_cache() noexcept { identity_to_name_id_.clear(); }

    std::uint32_t intern_static_name(std::string_view name) {
        if (name.empty())
            return kNoNameId;
        return intern_owned_name(name);
    }

    std::uint32_t intern_model_name(std::uint64_t epoch, std::uintptr_t node_ptr,
                                    std::uint32_t node_serial, std::uintptr_t model_ptr,
                                    const char *raw_name) {
        const bool has_identity = node_ptr != 0 || model_ptr != 0;
        if (!has_identity)
            return kNoNameId;
        const IdentityKey key{epoch, node_ptr, node_serial, model_ptr};
        if (const auto found = identity_to_name_id_.find(key);
            found != identity_to_name_id_.end())
            return found->second;
        // Saturation must not turn every subsequent frame into another name
        // scan. Count unknown identities under an explicit overflow name.
        if (identity_to_name_id_.size() >= kMaxIdentityCache) {
            name_table_capped_ = true;
            return kOverflowNameId;
        }
        const auto name = bounded_cpu_name(raw_name);
        const std::uint32_t name_id = name.empty() ? kNoNameId : intern_owned_name(name);
        identity_to_name_id_.emplace(key, name_id);
        return name_id;
    }

    std::uint32_t note_model(CpuReason reason, std::uint64_t epoch, std::uintptr_t node_ptr,
                             std::uint32_t node_serial, std::uintptr_t model_ptr,
                             const char *raw_name) {
        const std::uint32_t name_id =
            intern_model_name(epoch, node_ptr, node_serial, model_ptr, raw_name);
        auto &bucket = reasons_[cpu_reason_index(reason)];
        ++bucket.models;
        ++total_models_;
        ++name_slot(bucket, name_id).first;
        return name_id;
    }

    void note_draw(CpuReason reason, std::uint32_t name_id) {
        auto &bucket = reasons_[cpu_reason_index(reason)];
        ++bucket.draws;
        ++total_draws_;
        const std::uint32_t safe_id =
            name_id < interned_names_.size() ? name_id : kNoNameId;
        ++name_slot(bucket, safe_id).second;
    }

    std::string_view name_for(std::uint32_t name_id) const noexcept {
        if (name_id < interned_names_.size())
            return interned_names_[name_id];
        return "(unnamed)";
    }

    CpuCensusSnapshot snapshot() const {
        CpuCensusSnapshot out{};
        out.total_models = total_models_;
        out.total_draws = total_draws_;
        out.interned_names = interned_names_.size() >= 2 ? interned_names_.size() - 2 : 0;
        out.name_intern_requests = name_intern_requests_;
        out.name_table_capped = name_table_capped_;
        for (std::size_t index = 0; index < kCpuReasonCount; ++index) {
            const auto &bucket = reasons_[index];
            auto &summary = out.reasons[index];
            summary.reason = static_cast<CpuReason>(index);
            summary.models = bucket.models;
            summary.draws = bucket.draws;
            if (bucket.models == 0 && bucket.draws == 0)
                continue;
            std::vector<CpuNameCount> entries;
            entries.reserve(interned_names_.size());
            const auto add = [&](std::uint32_t name_id, const auto &counts) {
                if (counts.first || counts.second)
                    entries.push_back({std::string(name_for(name_id)), counts.first,
                                       counts.second});
            };
            add(kNoNameId, bucket.unnamed);
            add(kOverflowNameId, bucket.overflow);
            for (std::size_t name_index = 0; name_index < bucket.named.size(); ++name_index)
                add(static_cast<std::uint32_t>(name_index + 2), bucket.named[name_index]);
            const auto rank = [](const CpuNameCount &left, const CpuNameCount &right) {
                if (left.draws != right.draws)
                    return left.draws > right.draws;
                if (left.models != right.models)
                    return left.models > right.models;
                return left.name < right.name;
            };
            if (entries.size() > kTopNamesLimit) {
                std::partial_sort(entries.begin(), entries.begin() + kTopNamesLimit,
                                  entries.end(), rank);
                entries.resize(kTopNamesLimit);
            } else {
                std::sort(entries.begin(), entries.end(), rank);
            }
            summary.top_names = std::move(entries);
        }
        return out;
    }

  private:
    struct IdentityKey {
        std::uint64_t epoch{};
        std::uintptr_t node_ptr{};
        std::uint32_t node_serial{};
        std::uintptr_t model_ptr{};

        bool operator==(const IdentityKey &other) const noexcept {
            return epoch == other.epoch && node_ptr == other.node_ptr &&
                   node_serial == other.node_serial && model_ptr == other.model_ptr;
        }
    };

    struct IdentityKeyHash {
        std::size_t operator()(const IdentityKey &key) const noexcept {
            std::uint64_t hash = key.epoch ^ 0x9e3779b97f4a7c15ULL;
            const auto mix = [&](std::uint64_t value) {
                hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
            };
            mix(static_cast<std::uint64_t>(key.node_ptr));
            mix(static_cast<std::uint64_t>(key.node_serial));
            mix(static_cast<std::uint64_t>(key.model_ptr));
            return static_cast<std::size_t>(hash);
        }
    };

    struct ReasonCounts {
        std::uint64_t models{};
        std::uint64_t draws{};
        std::pair<std::uint64_t, std::uint64_t> unnamed{}, overflow{};
        // Indexed by name ID minus the two reserved IDs. Only name admission
        // grows this storage; a draw touches existing integer counters only.
        std::vector<std::pair<std::uint64_t, std::uint64_t>> named;
    };

    template <typename Vector>
    static void reserve_geometric(Vector &entries, std::size_t required) {
        if (entries.capacity() >= required)
            return;
        const std::size_t doubled =
            entries.capacity() == 0 ? std::size_t{16} : entries.capacity() * 2;
        entries.reserve(std::max(required, doubled));
    }

    std::uint32_t intern_owned_name(std::string_view name) {
        std::string key = sanitize_cpu_name(name);
        ++name_intern_requests_;
        if (const auto found = name_to_id_.find(key); found != name_to_id_.end())
            return found->second;
        if (interned_names_.size() >= kMaxInternedNames + 2) {
            name_table_capped_ = true;
            return kOverflowNameId;
        }
        // Prepare every allocation before mutating logical sizes or the lookup
        // map so an allocation failure cannot leave counter vectors out of sync
        // with interned_names_ or strand an unbacked map entry.
        std::string stored_name = key;
        const std::size_t next_total_names = interned_names_.size() + 1;
        const std::size_t next_named_count = next_total_names - 2;
        reserve_geometric(interned_names_, next_total_names);
        for (auto &reason : reasons_)
            reserve_geometric(reason.named, next_named_count);
        const auto id = static_cast<std::uint32_t>(interned_names_.size());
        name_to_id_.emplace(std::move(key), id);
        interned_names_.push_back(std::move(stored_name));
        for (auto &reason : reasons_)
            reason.named.emplace_back(0, 0);
        return id;
    }

    static std::pair<std::uint64_t, std::uint64_t> &name_slot(ReasonCounts &bucket,
                                                              std::uint32_t name_id) {
        if (name_id == kNoNameId)
            return bucket.unnamed;
        if (name_id == kOverflowNameId)
            return bucket.overflow;
        return bucket.named[name_id - 2];
    }

    std::vector<std::string> interned_names_;
    std::unordered_map<std::string, std::uint32_t> name_to_id_;
    std::unordered_map<IdentityKey, std::uint32_t, IdentityKeyHash> identity_to_name_id_;
    std::array<ReasonCounts, kCpuReasonCount> reasons_{};
    std::uint64_t total_models_{};
    std::uint64_t total_draws_{};
    std::uint64_t name_intern_requests_{};
    bool name_table_capped_{};
};

} // namespace cc::geometry
