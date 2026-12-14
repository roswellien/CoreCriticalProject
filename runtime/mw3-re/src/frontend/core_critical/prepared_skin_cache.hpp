#pragma once

#include "platform/prepared_visuals.h"
#include "platform/prepared_pack_visuals.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <tuple>

namespace cc_mw3_re {

// Only requested liveries are decoded. Draws retain shared ownership while the
// LRU bounds retained albedo and normal planes; a single oversized set is kept
// to avoid rereading it for every batch. GPU slots observe the same ownership.
struct PreparedSkinVisual {
    platform::prepared::Textures textures;
    platform::prepared::Normals normals;
};

class PreparedSkinCache {
  public:
    explicit PreparedSkinCache(std::size_t budget = 1024ULL * 1024 * 1024) : budget_(budget) {}

    static std::string normalize_key(const std::string &path) {
        return std::filesystem::absolute(std::filesystem::u8path(path))
            .lexically_normal().generic_string();
    }

    std::shared_ptr<const platform::prepared::Textures>
    resolve(const std::string &path, const platform::prepared::Mesh &mesh) {
        return resolve_normalized(normalize_key(path), mesh);
    }

    std::shared_ptr<const platform::prepared::Textures>
    resolve_normalized(const std::string &normalized_key,
                       const platform::prepared::Mesh &mesh, const platform::prepared::PackFileSet *files = nullptr) {
        const auto visual = resolve_visual_normalized(normalized_key, mesh, files);
        return {visual, &visual->textures};
    }

    std::shared_ptr<const PreparedSkinVisual>
    resolve_visual_normalized(const std::string &texture_path,
                              const platform::prepared::Mesh &mesh,
                              const platform::prepared::PackFileSet *files,
                              const std::string &normal_path = {}) {
        // Normal identity and admission origin are part of the key: two LODs
        // may share albedo while declaring different surface detail.
        const CacheKey cache_key{texture_path, normal_path, files};
        const auto failed = failed_.find(cache_key);
        if (failed != failed_.end())
            std::rethrow_exception(failed->second);
        auto found = entries_.find(cache_key);
        if (found != entries_.end()) {
            platform::prepared::validate_bindings(mesh, found->second.visual->textures);
            found->second.used = ++clock_;
            return found->second.visual;
        }
        auto visual = std::make_shared<PreparedSkinVisual>();
        auto &textures = visual->textures;
        try {
            if (files) {
                auto input = platform::prepared::open_pack_visual_payload(*files, texture_path);
                textures = platform::prepared::read_textures(*input);
            } else {
                std::ifstream input(std::filesystem::u8path(texture_path), std::ios::binary);
                if (!input)
                    throw std::runtime_error("Cannot open prepared skin texture payload");
                textures = platform::prepared::read_textures(input);
            }
            if (!normal_path.empty()) {
                if (!files)
                    throw std::runtime_error("Prepared skin normals require pack admission");
                auto input = platform::prepared::open_pack_visual_payload(*files, normal_path);
                visual->normals = platform::prepared::read_normals(*input, textures);
                for (size_t batch = 0; batch != visual->normals.bindings.size(); ++batch) {
                    const auto binding = visual->normals.bindings[batch];
                    if (binding == platform::prepared::no_normal) continue;
                    const auto &normal = visual->normals.images.at(binding);
                    const auto &albedo = textures.images.at(textures.bindings.at(batch));
                    if (normal.width != albedo.width || normal.height != albedo.height)
                        throw std::runtime_error("normal-map/albedo dimensions mismatch");
                }
            }
            ++loads_;
        } catch (...) {
            if (failed_.size() < 512)
                failed_.emplace(cache_key, std::current_exception());
            throw;
        }
        // A valid payload incompatible with one LOD must not poison another.
        platform::prepared::validate_bindings(mesh, textures);
        std::size_t bytes = textures.bindings.size() * sizeof(std::uint32_t);
        for (const auto &image : textures.images)
            bytes += image.pixels.size() * sizeof(std::uint16_t);
        bytes += visual->normals.bindings.size() * sizeof(std::uint32_t);
        for (const auto &image : visual->normals.images)
            bytes += image.pixels.size() * sizeof(std::uint32_t);
        while (!entries_.empty() && (bytes > budget_ || bytes_ > budget_ - bytes)) {
            const auto oldest = std::min_element(entries_.begin(), entries_.end(),
                [](const auto &a, const auto &b) { return a.second.used < b.second.used; });
            bytes_ -= oldest->second.bytes;
            entries_.erase(oldest);
            ++evictions_;
        }
        entries_.emplace(cache_key, Entry{visual, bytes, ++clock_});
        bytes_ += bytes;
        return visual;
    }

    void clear() { entries_.clear(); failed_.clear(); bytes_ = 0; }
    // Checks only: a tiny budget forces eviction between two draws of one scene.
    void set_budget(std::size_t budget) { budget_ = budget; }
    std::size_t budget() const { return budget_; }
    std::size_t bytes() const { return bytes_; }
    // Loads and evictions are cumulative counters across clear().
    std::size_t loads() const { return loads_; }
    std::size_t evictions() const { return evictions_; }

  private:
    // Pack-backed callers must retain admissions while keys are cached.
    // PreparedModels::Model::skin_sources owns every admission until after
    // skin_cache_ is destroyed, preventing address reuse in entries_ and failed_.
    using CacheKey = std::tuple<std::string, std::string, const platform::prepared::PackFileSet *>;
    struct Entry {
        std::shared_ptr<const PreparedSkinVisual> visual;
        std::size_t bytes{};
        std::uint64_t used{};
    };
    std::size_t budget_, bytes_{}, loads_{}, evictions_{};
    std::uint64_t clock_{};
    std::map<CacheKey, Entry> entries_;
    std::map<CacheKey, std::exception_ptr> failed_;
};

} // namespace cc_mw3_re
