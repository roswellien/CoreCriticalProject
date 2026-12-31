#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>

// Opt-in diagnostics only. CPU totals are independent of the GPU query clock.
namespace cc::geometry::alpha::profile {
inline bool enabled() {
    static const bool value = [] {
        const char *setting = std::getenv("MW34_ALPHA_PROFILE");
        return setting && *setting == '1';
    }();
    return value;
}
enum Stage {
    packing, validate, measure, prelude, queue, prepare, record, retirement,
    arena_allocate, upload, table_build, draw_record_alpha, draw_record_other, emit,
    texture_snapshot, count
};
inline std::array<std::atomic<unsigned long long>, count> nanoseconds{}, calls{};
inline constexpr const char *names[] = {"packing", "validate", "measure", "prelude", "queue",
                                       "prepare", "record", "retirement", "arena_allocate", "upload",
                                       "table_build", "draw_record_alpha", "draw_record_other", "emit",
                                       "texture_snapshot"};
struct Scope {
    Stage stage;
    bool active;
    std::chrono::steady_clock::time_point start;
    explicit Scope(Stage value, bool relevant = true)
        : Scope(value, relevant, relevant && enabled()) {}
    Scope(Stage value, bool relevant, bool enabled_for_scene)
        : stage(value), active(relevant && enabled_for_scene) {
        if (active)
            start = std::chrono::steady_clock::now();
    }
    ~Scope() {
        if (active) {
            nanoseconds[stage].fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start).count(), std::memory_order_relaxed);
            calls[stage].fetch_add(1, std::memory_order_relaxed);
        }
    }
};
} // namespace cc::geometry::alpha::profile
