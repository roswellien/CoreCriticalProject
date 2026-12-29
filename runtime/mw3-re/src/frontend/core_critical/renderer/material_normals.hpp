#pragma once
#include "normal_codec.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <istream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace mw34::materials {

inline constexpr std::uint32_t no_normal = 0xffffffffU;
inline constexpr std::uint64_t authored_normal_budget = 1536ULL * 1024 * 1024;
inline constexpr std::uint64_t world_normal_catalog_budget = 4096ULL * 1024 * 1024;
inline constexpr std::uint64_t world_normal_page_file_limit = 16ULL * 1024 * 1024;
inline constexpr std::uint64_t world_normal_lru_resident_limit = 512ULL * 1024 * 1024;
inline constexpr std::uint64_t max_normal_stream_bytes = 256ULL * 1024 * 1024;
inline constexpr std::size_t max_world_normal_pages = 512;
inline constexpr std::size_t max_authored_catalog_pages = 16;
inline constexpr std::size_t max_normal_batches = 256;
inline constexpr std::size_t max_normal_images = 64;

// FNV-1a over the entire byte sequence, shared with the Python sidecar writer.
// This is a format/content key, not a cryptographic publisher-admission check.
inline std::uint64_t normal_hash(const void *data, std::size_t size) {
    auto *bytes = static_cast<const unsigned char *>(data);
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    // A world page image can be tens of MiB, so let the loading display pump
    // between chunks; outside a load checkpoint() returns at once. The hash
    // itself is the same byte-by-byte FNV-1a as before.
    constexpr std::size_t checkpoint_bytes = 4u << 20;
    for (std::size_t start = 0; start < size; start += checkpoint_bytes) {
        const std::size_t end = size - start < checkpoint_bytes ? size : start + checkpoint_bytes;
        for (std::size_t i = start; i < end; ++i) {
            hash ^= bytes[i];
            hash *= 0x100000001b3ULL;
        }
        platform::loading::checkpoint();
    }
    return hash;
}

// Owns decoded linear RGBA8 pixels. On the supported little-endian Windows
// host, each uint32_t stores the four source channel bytes without colour
// conversion.
struct NormalImage {
    std::string name;
    std::uint32_t width{}, height{};
    std::uint64_t hash{};
    // Empty when the reader was asked for other images only.
    std::vector<std::uint32_t> pixels;
};

struct NormalPack {
    // One image index per material batch, or no_normal for explicit absence.
    // Indices refer to this pack's images, never global renderer texture IDs.
    std::vector<std::uint32_t> bindings;
    std::vector<NormalImage> images;
};

// BWNRM1..4 reader.
// BWNRM2/3 is little-endian RGBA8, linear OpenGL tangent normals.
// Neutral flat normal is (128, 128, 255, 255).
// BWNRM1 remains readable; its glass exception uses its material name, not
// slot 3.
//
// wanted_batches, when given, holds one flag per material batch. Only the images
// those batches use, and the images they take colour data from, are decoded and
// hash-checked. The rest keep their name, size and hash but have no pixels.
inline NormalPack read_normals(std::istream &input, const std::vector<std::string> &materials,
                               unsigned expected_version = 0,
                               const std::vector<bool> *wanted_batches = nullptr) {
    auto fail = [] { throw std::runtime_error("Invalid normal-map sidecar"); };
    auto bytes = [&](void *out, std::size_t count) {
        if (!input.read(static_cast<char *>(out), static_cast<std::streamsize>(count)))
            fail();
    };
    auto u32 = [&] {
        unsigned char b[4];
        bytes(b, 4);
        return std::uint32_t(b[0]) | (std::uint32_t(b[1]) << 8) | (std::uint32_t(b[2]) << 16) |
               (std::uint32_t(b[3]) << 24);
    };
    auto u64 = [&] {
        auto lo = u32();
        return std::uint64_t(lo) | (std::uint64_t(u32()) << 32);
    };

    char magic[8];
    bytes(magic, 8);
    const bool shared_rgb = std::memcmp(magic, "BWNRM4\0\0", 8) == 0;
    const bool compressed = shared_rgb || std::memcmp(magic, "BWNRM3\0\0", 8) == 0;
    const bool version2 = compressed || std::memcmp(magic, "BWNRM2\0\0", 8) == 0;
    if (!version2 && std::memcmp(magic, "BWNRM1\0\0", 8) != 0)
        fail();

    const unsigned version = shared_rgb ? 4 : compressed ? 3 : version2 ? 2 : 1;
    if (expected_version && version != expected_version)
        fail();

    const auto batches = u32(), count = u32();
    if (batches != materials.size() || batches > max_normal_batches || count > max_normal_images)
        fail();
    if (wanted_batches && wanted_batches->size() != batches)
        throw std::invalid_argument("One wanted flag is needed per normal-map batch");

    NormalPack pack;
    for (unsigned i = 0; i < batches; ++i) {
        const auto index = u32();
        if (index >= count && !(version2 && index == no_normal))
            fail();
        pack.bindings.push_back(index);
    }

    // Each image's stored bytes, kept only until the image is decoded or skipped.
    std::vector<std::vector<unsigned char>> stored(count);
    // The earlier image each one takes its colour data from, or no_normal.
    std::vector<std::uint32_t> references(count, no_normal);

    const auto decode_image = [&](unsigned i) {
        auto &image = pack.images[i];
        const auto size = std::size_t(image.width) * image.height * 4;
        image.pixels.resize(size / 4);
        auto *pixels = reinterpret_cast<unsigned char *>(image.pixels.data());
        if (compressed) {
            decode_normal_pixels(stored[i], pixels, size);
            if (references[i] != no_normal) {
                const auto *prior = reinterpret_cast<const unsigned char *>(
                    pack.images[references[i]].pixels.data());
                for (std::size_t p = 0; p < size; p += 4)
                    for (unsigned c = 0; c < 3; ++c) {
                        if (pixels[p + c] != 0)
                            fail();
                        pixels[p + c] = prior[p + c];
                    }
            }
        } else {
            std::memcpy(pixels, stored[i].data(), size);
        }
        if (version2 && normal_hash(pixels, size) != image.hash)
            fail();
        std::vector<unsigned char>().swap(stored[i]);
    };

    std::set<std::string> names;
    std::uint64_t total{};
    pack.images.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        char name[32];
        bytes(name, 32);
        if (!name[0] || name[31])
            fail();
        NormalImage image;
        image.name = name;
        if (!names.insert(image.name).second)
            fail();
        image.width = u32();
        image.height = u32();
        image.hash = u64();
        if (!image.width || !image.height || image.width > 4096 || image.height > 4096)
            fail();
        const auto size = std::uint64_t(image.width) * image.height * 4ULL;
        total += size;
        if (total > max_normal_stream_bytes)
            fail();
        auto stored_size = size;
        if (compressed) {
            const auto reference = shared_rgb ? u32() : no_normal;
            if (reference != no_normal &&
                (reference >= i || pack.images[reference].width != image.width ||
                 pack.images[reference].height != image.height))
                fail();
            references[i] = reference;
            stored_size = u64();
            if (!stored_size || stored_size > size * 2)
                fail();
        }
        stored[i].resize(static_cast<std::size_t>(stored_size));
        bytes(stored[i].data(), stored[i].size());
        pack.images.push_back(std::move(image));
        // Decoding at once keeps only one image's stored bytes in memory.
        if (!wanted_batches)
            decode_image(i);
        // Skipped images don't reach the decoder's own checkpoints, so let the
        // loading display pump here too.
        platform::loading::checkpoint();
    }

    if (wanted_batches) {
        std::vector<bool> wanted_images(count, false);
        for (unsigned batch = 0; batch < batches; ++batch)
            if ((*wanted_batches)[batch] && pack.bindings[batch] != no_normal)
                wanted_images[pack.bindings[batch]] = true;
        // A reference always names an earlier image, so walking backwards also
        // collects references of references.
        for (unsigned i = count; i-- > 0;)
            if (wanted_images[i] && references[i] != no_normal)
                wanted_images[references[i]] = true;
        for (unsigned i = 0; i < count; ++i)
            if (wanted_images[i])
                decode_image(i);
    }
    if (input.peek() != std::char_traits<char>::eof())
        fail();

    for (unsigned i = 0; i < batches; ++i) {
        auto &index = pack.bindings[i];
        if (index == no_normal)
            continue;
        const auto &name = pack.images[index].name;
        if (name != materials[i])
            fail();
        if (!version2 && (name == "Window" || name == "Glass"))
            index = no_normal;
    }
    return pack;
}

// Surface keys identify every source pixel, not a map name, allocation address
// or a short prefix that can alias unrelated textures on another mission.
struct SurfaceKey {
    std::uint32_t width{}, height{}, format{}; // 1 RGB565, 2 ARGB1555, 3 ARGB4444
    std::uint64_t hash{};
    bool operator<(const SurfaceKey &other) const {
        return std::tie(width, height, format, hash) <
               std::tie(other.width, other.height, other.format, other.hash);
    }
    bool operator==(const SurfaceKey &other) const {
        return std::tie(width, height, format, hash) ==
               std::tie(other.width, other.height, other.format, other.hash);
    }
};

struct SurfaceNormals {
    NormalPack pack;
    std::map<SurfaceKey, std::uint32_t> bindings;
};

// Authored surface normal catalog (MW34SNA1 or single BWSNR2/3/4)
inline std::vector<std::filesystem::path>
surface_normal_catalog_paths(const std::filesystem::path &path) {
    auto fail = [] { throw std::runtime_error("Invalid authored surface-normal catalog"); };
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Configured surface normal sidecar is missing");
    char magic[8];
    if (!input.read(magic, 8))
        fail();
    if (!std::memcmp(magic, "BWSNR2\0\0", 8) || !std::memcmp(magic, "BWSNR3\0\0", 8) ||
        !std::memcmp(magic, "BWSNR4\0\0", 8))
        return {path};
    if (std::memcmp(magic, "MW34SNA1", 8) != 0)
        fail();
    if (std::filesystem::file_size(path) > 4096)
        fail();
    if (input.peek() == '\r')
        input.get();
    if (input.get() != '\n')
        fail();

    std::vector<std::filesystem::path> paths;
    std::set<std::string> names;
    std::uint64_t total{};
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const std::filesystem::path entry(line);
        const bool absolute = entry.is_absolute();
        if (line.empty() || line.size() > 512 || line == "." || line == ".." ||
            (!absolute && line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRST"
                                                 "UVWXYZ0123456789-_.") != std::string::npos) ||
            !names.insert(line).second || names.size() > max_authored_catalog_pages)
            fail();

        auto page = absolute ? entry : path.parent_path() / entry;
        if (!std::filesystem::is_regular_file(page))
            fail();
        for (const auto &previous : paths)
            if (std::filesystem::equivalent(previous, page))
                fail();
        const auto size = std::filesystem::file_size(page);
        total += size;
        if (size > max_normal_stream_bytes || total > authored_normal_budget)
            fail();
        paths.push_back(std::move(page));
    }
    if (!input.eof() || paths.empty())
        fail();
    return paths;
}

inline std::vector<std::pair<SurfaceKey, std::string>>
read_surface_normal_header(std::istream &input, unsigned *version = nullptr) {
    auto fail = [] { throw std::runtime_error("Invalid surface-normal sidecar"); };
    auto bytes = [&](void *out, std::size_t count) {
        if (!input.read(static_cast<char *>(out), static_cast<std::streamsize>(count)))
            fail();
    };
    auto u32 = [&] {
        unsigned char b[4];
        bytes(b, 4);
        return std::uint32_t(b[0]) | (std::uint32_t(b[1]) << 8) | (std::uint32_t(b[2]) << 16) |
               (std::uint32_t(b[3]) << 24);
    };

    char magic[8];
    bytes(magic, 8);
    if (std::memcmp(magic, "BWSNR2\0\0", 8) != 0 && std::memcmp(magic, "BWSNR3\0\0", 8) != 0 &&
        std::memcmp(magic, "BWSNR4\0\0", 8) != 0)
        fail();
    if (version)
        *version = !std::memcmp(magic, "BWSNR4\0\0", 8)   ? 4
                   : !std::memcmp(magic, "BWSNR3\0\0", 8) ? 3
                                                          : 2;
    const auto count = u32();
    if (!count || count > max_normal_batches)
        fail();

    std::vector<std::pair<SurfaceKey, std::string>> header;
    std::set<SurfaceKey> unique;
    for (unsigned i = 0; i < count; ++i) {
        SurfaceKey key;
        key.width = u32();
        key.height = u32();
        key.format = u32();
        const auto lo = u32();
        key.hash = std::uint64_t(lo) | (std::uint64_t(u32()) << 32);
        if (!key.width || !key.height || key.width > 4096 || key.height > 4096 || key.format < 1 ||
            key.format > 3 || !unique.insert(key).second)
            fail();
        char name[32];
        bytes(name, 32);
        if (!name[0] || name[31])
            fail();
        header.emplace_back(key, name);
    }
    return header;
}

// wanted_keys, when given, limits decoding to the images those keys use; see
// read_normals(). Every key's binding is still returned.
inline SurfaceNormals read_surface_normals(std::istream &input,
                                           const std::set<SurfaceKey> *wanted_keys = nullptr) {
    unsigned version{};
    const auto header = read_surface_normal_header(input, &version);
    std::vector<std::string> materials;
    materials.reserve(header.size());
    std::vector<bool> wanted_batches;
    for (const auto &entry : header) {
        materials.push_back(entry.second);
        if (wanted_keys)
            wanted_batches.push_back(wanted_keys->count(entry.first) != 0);
    }
    SurfaceNormals result;
    result.pack = read_normals(input, materials, version, wanted_keys ? &wanted_batches : nullptr);
    for (std::size_t i = 0; i < header.size(); ++i)
        result.bindings.emplace(header[i].first, result.pack.bindings[i]);
    return result;
}

// World normal catalog with 512 MiB decoded resident LRU cache and authored
// precedence.
class WorldNormalCache {
  public:
    struct TextureRecord {
        std::string name;
        unsigned width{}, height{};
        std::uint64_t hash{};
        std::vector<std::uint32_t> pixels32;
    };

    struct Page {
        std::filesystem::path path;
        std::set<SurfaceKey> keys;
        // Read since it was last evicted. Only the images asked for so far have
        // pixels, so check image_is_resident() before using one.
        bool loaded{false};
        std::vector<int> normal_indices;
        std::map<SurfaceKey, std::uint32_t> local_bindings;
        std::uint64_t pixel_bytes{0}; // decoded pixels resident now
        std::uint64_t last_use{0};
        bool initialized{false};
    };

    std::vector<TextureRecord> textures;
    std::map<SurfaceKey, int> bindings;
    std::set<SurfaceKey> authored;
    std::vector<Page> pages;
    std::map<SurfaceKey, std::size_t> world_bindings;
    std::map<int, std::size_t> world_images;
    std::uint64_t world_bytes{0};
    std::uint64_t world_package_bytes{0};
    std::uint64_t world_clock{0};
    // Pages actually read and decoded from disk (not already-resident hits).
    // Large missions need more decoded pages than the resident limit holds,
    // so this is the number that shows whether pages are being re-decoded.
    std::uint64_t page_loads{0};

    bool normal_maps_enabled{true};

    explicit WorldNormalCache(bool normal_maps_enabled = true)
        : normal_maps_enabled(normal_maps_enabled) {}

    void register_authored(const SurfaceKey &key, int index) {
        authored.insert(key);
        bindings[key] = index;
        world_bindings.erase(key);
    }

    void load_world_manifest(const std::filesystem::path &manifest_path) {
        std::ifstream list(manifest_path);
        if (!list)
            throw std::runtime_error("Configured world-normal manifest is missing");
        std::string line;
        if (!std::getline(list, line))
            throw std::runtime_error("Empty world-normal manifest");
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line != "MW34SNP1")
            throw std::runtime_error("Invalid world-normal manifest version");

        std::set<std::string> page_names;
        std::set<SurfaceKey> registered_keys;
        std::uint64_t package_bytes{};

        while (std::getline(list, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line.size() > 80 || line == "." || line == ".." ||
                line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRS"
                                       "TUVWXYZ0123456789-_.") != std::string::npos ||
                !page_names.insert(line).second || page_names.size() > max_world_normal_pages)
                throw std::runtime_error("Invalid world-normal page name/count");

            Page page;
            page.path = manifest_path.parent_path() / line;
            if (!std::filesystem::is_regular_file(page.path))
                throw std::runtime_error("World-normal page is missing");

            const auto size = std::filesystem::file_size(page.path);
            package_bytes += size;
            if (size > world_normal_page_file_limit ||
                package_bytes >
                    world_normal_catalog_budget - world_package_bytes ||
                pages.size() >= max_world_normal_pages)
              throw std::runtime_error(
                  "World-normal package exceeds byte budget");

            std::ifstream input(page.path, std::ios::binary);
            if (!input)
                throw std::runtime_error("World-normal page cannot be opened");
            auto header = read_surface_normal_header(input);
            for (const auto &entry : header) {
                if (!registered_keys.insert(entry.first).second || registered_keys.size() > 16384)
                    throw std::runtime_error("Duplicate/excess world-normal texture keys");
                page.keys.insert(entry.first);
                // Authored catalog bindings/exclusions take precedence.
                if (!authored.count(entry.first))
                    world_bindings.emplace(entry.first, pages.size());
            }
            pages.push_back(std::move(page));
        }
        if (!list.eof() || page_names.empty())
          throw std::runtime_error("Incomplete world-normal manifest");
        world_package_bytes += package_bytes;
    }

    // Reads one page and decodes the images wanted_keys use (nullptr: all of
    // them). Images that are already resident are kept as they are.
    void load_page(std::size_t page_index,
                   std::uint64_t pixel_budget = world_normal_lru_resident_limit,
                   const std::set<SurfaceKey> *wanted_keys = nullptr) {
        if (page_index >= pages.size())
            throw std::runtime_error("Page index out of bounds");
        auto &page = pages[page_index];
        page.last_use = ++world_clock;
        if (pixel_budget > world_normal_lru_resident_limit)
            throw std::runtime_error("World-normal resident pixel budget exceeds limit");
        if (page.loaded && keys_are_resident(page, wanted_keys)) {
            if (world_bytes > pixel_budget)
                throw std::runtime_error("Loaded world normals exceed requested pixel budget");
            return;
        }

        ++page_loads;
        std::ifstream input(page.path, std::ios::binary);
        if (!input)
            throw std::runtime_error("World-normal page disappeared");
        auto parsed = read_surface_normals(input, wanted_keys);
        if (parsed.bindings.size() != page.keys.size())
            throw std::runtime_error("World-normal page keys changed");
        for (const auto &entry : parsed.bindings)
            if (!page.keys.count(entry.first))
                throw std::runtime_error("World-normal page identity changed");

        if (page.initialized) {
            if (page.normal_indices.size() != parsed.pack.images.size())
                throw std::runtime_error("World-normal page payload changed after first read");
            for (std::size_t i = 0; i < parsed.pack.images.size(); ++i) {
                const auto &before = textures.at(static_cast<std::size_t>(page.normal_indices[i]));
                const auto &after = parsed.pack.images[i];
                if (before.name != after.name || before.width != after.width ||
                    before.height != after.height || before.hash != after.hash)
                    throw std::runtime_error("World-normal image changed after first read");
            }
            for (const auto &[key, index] : parsed.bindings)
                if (page.local_bindings.at(key) != index)
                    throw std::runtime_error("World-normal binding changed after first read");
        }

        std::uint64_t added_pixel_bytes{};
        for (std::size_t i = 0; i < parsed.pack.images.size(); ++i) {
            auto &image = parsed.pack.images[i];
            // An image decoded again only because another one refers to it.
            if (page.initialized && image_is_resident(page.normal_indices[i]))
                std::vector<std::uint32_t>().swap(image.pixels);
            added_pixel_bytes += std::uint64_t(image.pixels.size()) * 4ULL;
        }
        if (page.pixel_bytes + added_pixel_bytes > pixel_budget)
            throw std::runtime_error("World-normal page exceeds resident pixel budget");

        // Evict LRU pages if needed to fit under pixel_budget
        while (world_bytes > pixel_budget - added_pixel_bytes) {
            std::size_t victim = pages.size();
            for (std::size_t i = 0; i < pages.size(); ++i) {
                const auto &candidate = pages[i];
                if (i != page_index && candidate.loaded && candidate.pixel_bytes &&
                    (victim == pages.size() || candidate.last_use < pages[victim].last_use))
                    victim = i;
            }
            if (victim == pages.size())
                throw std::runtime_error("World-normal resident byte accounting is inconsistent");
            auto &old = pages[victim];
            for (int index : old.normal_indices)
                std::vector<std::uint32_t>().swap(
                    textures.at(static_cast<std::size_t>(index)).pixels32);
            world_bytes -= old.pixel_bytes;
            old.pixel_bytes = 0;
            old.loaded = false;
        }

        if (!page.initialized) {
            if (textures.size() + parsed.pack.images.size() >
                static_cast<std::size_t>(std::numeric_limits<int>::max()))
                throw std::runtime_error("World-normal index overflow");
            for (const auto &image : parsed.pack.images) {
                const int index = static_cast<int>(textures.size());
                TextureRecord record{};
                record.name = image.name;
                record.width = image.width;
                record.height = image.height;
                record.hash = image.hash;
                textures.push_back(std::move(record));
                page.normal_indices.push_back(index);
                world_images.emplace(index, page_index);
            }
            page.local_bindings = parsed.bindings;
            page.initialized = true;
        }

        for (std::size_t i = 0; i < parsed.pack.images.size(); ++i)
            if (!parsed.pack.images[i].pixels.empty())
                textures.at(static_cast<std::size_t>(page.normal_indices[i])).pixels32 =
                    std::move(parsed.pack.images[i].pixels);

        for (const auto &[key, normal_index] : parsed.bindings) {
            // Authored bindings and explicit exclusions take precedence!
            const auto owner = world_bindings.find(key);
            if (!authored.count(key) && owner != world_bindings.end() && owner->second == page_index)
                bindings[key] =
                    (normal_index == no_normal) ? -1 : page.normal_indices.at(normal_index);
        }

        page.pixel_bytes += added_pixel_bytes;
        world_bytes += added_pixel_bytes;
        page.loaded = true;
    }

    int resolve_surface_normal(
        const SurfaceKey &key, bool enabled,
        std::uint64_t pixel_budget = world_normal_lru_resident_limit) {
        if (!enabled || !normal_maps_enabled)
            return -1;
        const auto existing_binding = bindings.find(key);
        if (existing_binding != bindings.end()) {
            if (existing_binding->second >= 0)
                require_image(existing_binding->second, pixel_budget);
            return existing_binding->second;
        }
        const auto world_binding = world_bindings.find(key);
        if (world_binding != world_bindings.end()) {
            load_page(world_binding->second, pixel_budget);
            const auto loaded_binding = bindings.find(key);
            if (loaded_binding != bindings.end())
                return loaded_binding->second;
            return -1;
        }
        return -1;
    }

    void preload_surface(
        const SurfaceKey &key, bool enabled = true,
        std::uint64_t pixel_budget = world_normal_lru_resident_limit) {
        (void)resolve_surface_normal(key, enabled, pixel_budget);
    }

    int surface_normal_index(const SurfaceKey &key, bool enabled = true) {
        return resolve_surface_normal(key, enabled);
    }

    void require_image(
        int index,
        std::uint64_t pixel_budget = world_normal_lru_resident_limit) {
        if (index < 0 || !normal_maps_enabled)
            return;
        const auto found = world_images.find(index);
        if (found == world_images.end())
            return;
        if (image_is_resident(index)) {
            pages.at(found->second).last_use = ++world_clock;
            if (world_bytes > pixel_budget)
                throw std::runtime_error("Loaded world normals exceed requested pixel budget");
            return;
        }
        // Decode the whole page. Draws ask for one image at a time, so decoding
        // only this one could read the same file again for each of its images.
        load_page(found->second, pixel_budget);
    }

    // Like surface_normal_index(), but never reloads an evicted page. Draws only
    // need the index (their GPU texture is uploaded once per index), and
    // reloading here evicted other pages on every draw once a mission's pages
    // outgrew the resident limit. A page that was never read is still loaded
    // once, because that first read is what creates its index records.
    int resident_normal_index(const SurfaceKey &key, bool enabled = true) {
        if (!enabled || !normal_maps_enabled)
            return -1;
        const auto existing_binding = bindings.find(key);
        if (existing_binding != bindings.end())
            return existing_binding->second;
        const auto world_binding = world_bindings.find(key);
        if (world_binding == world_bindings.end())
            return -1;
        if (!pages.at(world_binding->second).initialized)
            load_page(world_binding->second);
        const auto loaded_binding = bindings.find(key);
        return loaded_binding != bindings.end() ? loaded_binding->second : -1;
    }

    // Name, size and hash of a normal image. These stay valid after its page is
    // evicted (only pixels32 is released), and the hash was checked when the
    // page was read, so identity checks don't need the page resident.
    const TextureRecord &normal_record(int index) const {
        return textures.at(static_cast<std::size_t>(index));
    }

    // Resolves many keys while reading each world page at most once and decoding
    // only the images those keys need. Keys are grouped by page, pages keep the
    // order of their first key, and on_resolved(index) runs for each key while its
    // page is still resident, so the caller can upload the pixels without a reload.
    // Excluded and unknown keys are skipped; authored keys resolve at once with no
    // page read. should_stop() is checked before each page read, so a preload
    // stopped for lack of memory doesn't go on decoding pages nobody will upload.
    template <class OnResolved, class ShouldStop>
    void preload_keys_grouped(const std::vector<SurfaceKey> &keys, OnResolved on_resolved,
                              ShouldStop should_stop,
                              std::uint64_t pixel_budget = world_normal_lru_resident_limit) {
        if (!normal_maps_enabled)
            return;
        std::vector<std::size_t> page_order;
        std::map<std::size_t, std::vector<SurfaceKey>> keys_by_page;
        for (const auto &key : keys) {
            if (authored.count(key)) {
                const auto binding = bindings.find(key);
                if (binding != bindings.end() && binding->second >= 0)
                    on_resolved(binding->second);
                continue;
            }
            const auto world_binding = world_bindings.find(key);
            if (world_binding == world_bindings.end())
                continue;
            auto &page_keys = keys_by_page[world_binding->second];
            if (page_keys.empty())
                page_order.push_back(world_binding->second);
            page_keys.push_back(key);
        }
        for (const auto page_index : page_order) {
            if (should_stop())
                return;
            const auto &page_keys = keys_by_page[page_index];
            const std::set<SurfaceKey> wanted_keys(page_keys.begin(), page_keys.end());
            load_page(page_index, pixel_budget, &wanted_keys);
            for (const auto &key : page_keys) {
                const auto binding = bindings.find(key);
                if (binding != bindings.end() && binding->second >= 0)
                    on_resolved(binding->second);
            }
        }
    }

  private:
    bool image_is_resident(int index) const {
        return !textures.at(static_cast<std::size_t>(index)).pixels32.empty();
    }

    // Whether every image the given keys use (nullptr: every image) has its
    // pixels. The page must have been read before.
    bool keys_are_resident(const Page &page, const std::set<SurfaceKey> *keys) const {
        if (!keys)
            return std::all_of(page.normal_indices.begin(), page.normal_indices.end(),
                               [this](int index) { return image_is_resident(index); });
        return std::all_of(keys->begin(), keys->end(), [&](const SurfaceKey &key) {
            const auto image = page.local_bindings.at(key);
            return image == no_normal || image_is_resident(page.normal_indices.at(image));
        });
    }
};

} // namespace mw34::materials

namespace mw34::normals {
using namespace mw34::materials;
} // namespace mw34::normals
