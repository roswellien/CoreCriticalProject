#include "upgrades/mods/named_overlays.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <stdexcept>

#include <nlohmann-json/json.hpp>

#include "gamez/zutil/zutl_path.h"
#include "upgrades/mods/content_io.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr size_t kRegistryLimit = 1024 * 1024;
constexpr size_t kSoundLimit = 8 * 1024 * 1024;
constexpr size_t kImageLimit = 16 + 1024 * 1024 * 3 + 512;

void require(bool condition, const char* why) {
    if (!condition)
        throw std::runtime_error(why);
}

bool identifier(const std::string& name) {
    return !name.empty() && name.size() <= 63 &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

bool safe_path(const std::string& path) {
    if (path.empty() || path.size() > 240 ||
        path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-") != std::string::npos)
        return false;
    for (const auto& part : fs::path(path)) {
        const std::string name = content_io::lower(part.string());
        const std::string stem = name.substr(0, name.find('.'));
        if (name.empty() || name == "." || name == ".." || name.back() == '.' ||
            stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
            (stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") &&
             stem[3] >= '0' && stem[3] <= '9'))
            return false;
    }
    return path.front() != '/' && path.back() != '/' && path.find("//") == std::string::npos;
}

fs::path owned_file(const fs::path& root, const std::string& relative) {
    require(safe_path(relative), "unsafe resource path");
    // The mounted root is the trust boundary. Its ancestors may legitimately be
    // profile junctions or volume mounts; links at or below it are refused.
    fs::path at = root;
    require(!content_io::is_link(at), "resource root is a link or reparse point");
    for (const auto& part : fs::path(relative)) {
        at /= part;
        require(!content_io::is_link(at), "resource path contains a link or reparse point");
    }
    require(fs::is_regular_file(at), "resource is missing or not a regular file");
    return at;
}

std::string read_bytes(const fs::path& file, size_t limit) {
    std::string bytes, why;
    require(content_io::read_text(file, limit, &bytes, &why), "file is unreadable or exceeds its byte limit");
    return bytes;
}

uint32_t word(const std::string& bytes, size_t offset, size_t count = 4) {
    uint32_t value = 0;
    for (size_t i = 0; i < count; ++i)
        value |= uint32_t(static_cast<unsigned char>(bytes.at(offset + i))) << (8 * i);
    return value;
}

// Validate headers without decoding or allocating from their declared sizes.
void validate_media(const std::string& header, uint64_t size, bool sound) {
    if (sound) {
        require(header.substr(0, 4) == "RIFF" && header.substr(8, 8) == "WAVEfmt " &&
                    header.substr(36, 4) == "data" && word(header, 16) == 16 && word(header, 20, 2) == 1,
                "sound requires a canonical 44-byte PCM WAV header");
        const uint32_t channels = word(header, 22, 2), rate = word(header, 24), bits = word(header, 34, 2);
        const uint32_t align = channels * (bits / 8), samples = word(header, 40);
        require((channels == 1 || channels == 2) && (bits == 8 || bits == 16) &&
                    rate >= 8000 && rate <= 48000 && word(header, 32, 2) == align &&
                    word(header, 28) == rate * align && samples > 0 && samples % align == 0 &&
                    size == uint64_t(samples) + 44 && word(header, 4) == size - 8,
                "invalid PCM WAV format or exact byte size");
    } else {
        const uint32_t flags = word(header, 0), width = word(header, 4, 2), height = word(header, 6, 2);
        const uint32_t palette = word(header, 12, 2);
        require((flags & 1) && !(flags & ~15u) && width >= 1 && width <= 1024 &&
                    height >= 1 && height <= 1024 && palette <= 256 && word(header, 14, 2) <= 3,
                "invalid zimg dimensions, flags, palette or stretch");
        const uint64_t pixels = uint64_t(width) * height;
        const uint64_t need = 16 + pixels * (palette ? 1 : 2) + ((flags & 8) ? pixels : 0) + palette * 2;
        require(size == need, "zimg must contain exactly its pixels, alpha and inline palette");
    }
}

uint64_t media_size(const fs::path& file, bool sound) {
    const uint64_t size = fs::file_size(file);
    require(size <= (sound ? kSoundLimit : kImageLimit), "media exceeds its file byte limit");
    const size_t header_size = sound ? 44 : 16;
    std::string header(header_size, '\0');
    std::ifstream input(file, std::ios::binary);
    require(bool(input.read(header.data(), static_cast<std::streamsize>(header.size()))), "truncated media header");
    validate_media(header, size, sound);
    return size;
}

void shape(const Json& value, std::initializer_list<const char*> allowed,
           std::initializer_list<const char*> required) {
    require(value.is_object(), "expected an object");
    for (auto it = value.begin(); it != value.end(); ++it)
        require(std::find(allowed.begin(), allowed.end(), it.key()) != allowed.end(), "unknown registry field");
    for (const char* key : required)
        require(value.contains(key), "missing registry field");
}

std::string text(const Json& value, const char* key, bool path = false) {
    require(value.at(key).is_string(), "expected a string");
    const auto result = value.at(key).get<std::string>();
    // Stock set identifiers include uppercase MENU. Preserve their spelling:
    // find_set is deliberately case-sensitive, unlike image lookup.
    const bool set = std::string(key) == "set";
    require(path ? safe_path(result) : identifier(set ? content_io::lower(result) : result),
            "invalid name or unsafe resource path");
    return result;
}

Json document(const std::string& bytes) {
    std::vector<std::set<std::string>> keys;
    Json result = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 8, "registry nesting exceeds 8");
        if (event == Json::parse_event_t::object_start)
            keys.emplace_back();
        if (event == Json::parse_event_t::key)
            require(keys.back().insert(value.get<std::string>()).second, "duplicate JSON key");
        if (event == Json::parse_event_t::object_end)
            keys.pop_back();
        return true;
    });
    shape(result, {"version", "sounds", "images"}, {"version", "sounds", "images"});
    require(result["version"].is_number_integer() && result["version"] == 1, "unsupported overlay version");
    for (const char* kind : {"sounds", "images"})
        require(result[kind].is_array() && result[kind].size() <= 256, "overlay record count exceeds 256 or is not an array");
    return result;
}

NamedOverlays records(const fs::path& root, const Json& doc, bool resources) {
    NamedOverlays result;
    uint64_t bytes = 0;
    for (const char* kind : {"sounds", "images"}) {
        std::set<std::string> names;
        const bool sound = std::string(kind) == "sounds";
        for (const auto& value : doc[kind]) {
            if (sound)
                shape(value, {"name", "set", "file", "voice", "looped", "volume"}, {"name", "set", "file"});
            else
                shape(value, {"name", "file"}, {"name", "file"});
            NamedSound item;
            item.root = root;
            item.name = text(value, "name");
            item.file = text(value, "file", true);
            require(names.insert(item.name).second, "duplicate overlay name");
            require(fs::path(item.file).extension() == (sound ? ".wav" : ".zimg"), "wrong media file extension");
            if (sound) {
                item.set = text(value, "set");
                for (const char* flag : {"voice", "looped"})
                    require(!value.contains(flag) || value[flag].is_boolean(), "sound flag must be boolean");
                item.voice = value.value("voice", false);
                item.looped = value.value("looped", false);
                if (value.contains("volume")) {
                    require(value["volume"].is_number(), "volume must be a number");
                    const double volume = value["volume"].get<double>();
                    require(std::isfinite(volume) && volume >= 0 && volume <= 1, "volume must be finite and in 0..1");
                    item.volume = static_cast<float>(volume);
                }
            }
            if (resources) {
                item.bytes = media_size(owned_file(root, item.file), sound);
                bytes += item.bytes;
                require(bytes <= kNamedMediaLimit, "registry exceeds 64 MiB media budget");
            }
            if (sound)
                result.sounds.push_back(std::make_shared<const NamedSound>(std::move(item)));
            else
                result.images.push_back(std::move(item));
        }
    }
    return result;
}
} // namespace

NamedOverlays load_named_overlays() {
    NamedOverlays result;
    size_t text_bytes = 0, record_count = 0, root_count = 0;
    uint64_t media_bytes = 0;
    for (const auto& root : zutl::mounts().mods) {
        if (++root_count > 64) {
            std::printf("mw3: named overlays: mounted root limit 64 exceeded, remaining roots refused\n");
            break;
        }
        try {
            const fs::path file = fs::path(root) / kNamedOverlayFile;
            if (!fs::exists(file) && !content_io::is_link(file))
                continue;
            const auto bytes = read_bytes(owned_file(fs::path(root), kNamedOverlayFile), kRegistryLimit);
            text_bytes += bytes.size();
            require(text_bytes <= 4 * kRegistryLimit, "combined registry text exceeds 4 MiB");
            auto added = records(fs::path(root), document(bytes), true);
            size_t count = added.sounds.size() + added.images.size();
            uint64_t size = 0;
            for (const auto& sound : added.sounds)
                size += sound->bytes;
            for (const auto& image : added.images)
                size += image.bytes;
            require(count <= 4096 - record_count, "combined record count exceeds 4096");
            require(size <= kNamedMediaLimit - media_bytes, "combined media exceeds 64 MiB");
            record_count += count;
            media_bytes += size;
            result.sounds.insert(result.sounds.end(), added.sounds.begin(), added.sounds.end());
            result.images.insert(result.images.end(), added.images.begin(), added.images.end());
        } catch (const std::exception& error) {
            std::printf("mw3: %s: named overlays refused (%s)\n", root.c_str(), error.what());
        }
        if (text_bytes > 4 * kRegistryLimit)
            break;
    }
    return result;
}

std::string read_named_resource(const NamedResource& resource, bool sound) {
    const fs::path file = owned_file(resource.root, resource.file);
    const uint64_t size = media_size(file, sound);
    require(size == resource.bytes, "media size changed since registration");
    auto bytes = read_bytes(file, sound ? kSoundLimit : kImageLimit);
    require(bytes.size() == size, "media changed while reading");
    validate_media(bytes, bytes.size(), sound);
    if (!sound) {
        const uint32_t palette = word(bytes, 12, 2);
        if (palette) {
            const size_t pixels = size_t(word(bytes, 4, 2)) * word(bytes, 6, 2);
            for (size_t i = 0; i < pixels; ++i)
                require(static_cast<unsigned char>(bytes[16 + i]) < palette, "zimg pixel index exceeds its inline palette");
        }
    }
    return bytes;
}

std::string named_overlay_gameplay_part(const fs::path& root) {
    try {
        const auto doc = document(read_bytes(owned_file(root, kNamedOverlayFile), kRegistryLimit));
        const auto parsed = records(root, doc, false);
        Json sounds = Json::array();
        for (const auto& sound : parsed.sounds)
            sounds.push_back({{"name", sound->name}, {"set", sound->set}, {"file", sound->file},
                              {"voice", sound->voice}, {"looped", sound->looped}, {"volume", sound->volume}});
        return sounds.empty() ? std::string() : sounds.dump();
    } catch (const std::exception&) {
        // Invalid registries cannot supply gameplay records. The runtime emits
        // their admission diagnostic when it snapshots the mounted overlays.
        return {};
    }
}

std::vector<std::string> named_overlay_file_keys(const fs::path& root) {
    try {
        const auto parsed = records(root, document(read_bytes(owned_file(root, kNamedOverlayFile), kRegistryLimit)), false);
        std::vector<std::string> keys;
        for (const auto& sound : parsed.sounds)
            keys.push_back(std::string(kNamedOverlayFile) + ": sound " + sound->name);
        // Registry names are lowercase; this is also the case-insensitive stock
        // image lookup key, regardless of the caller's requested spelling.
        for (const auto& image : parsed.images)
            keys.push_back(std::string(kNamedOverlayFile) + ": image " + content_io::lower(image.name));
        return keys;
    } catch (const std::exception&) {
        // A malformed registry cannot provide usable per-record names.
        return {kNamedOverlayFile};
    }
}
} // namespace mech3
