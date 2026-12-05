#pragma once
#include "check.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/mods.h"
#include "platform/silent_sound.h"
#include "upgrades/mods/named_overlays.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
namespace named_resource_fixture {
namespace fs = std::filesystem;
struct PackTest {
    const std::string library_before = mech3::mods_pack_library();
    const zutl::Mounts mounts_before = zutl::mounts(); // includes the global write directory
    const fs::path root = fs::path(MW3_TEST_TMP) / "pack-library";
    const fs::path library = root / "library";
    const std::string write = (root / "write").generic_string();

    PackTest() {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(library);
        mech3::mods_pack_library() = library.generic_string();
        zutl::mounts() = {};
        zutl::set_write_dir(write);
    }
    ~PackTest() {
        mech3::mods_pack_library() = library_before;
        zutl::mounts() = mounts_before;
    }
};

inline void put(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

inline std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// The snapshot includes names and bytes, so an added cache or renamed file is a failure too.
inline std::map<std::string, std::string> snapshot(const fs::path &folder) {
    std::map<std::string, std::string> files;
    for (const auto &entry : fs::recursive_directory_iterator(folder))
        if (entry.is_regular_file())
            files.emplace(fs::relative(entry.path(), folder).generic_string(), read(entry.path()));
    return files;
}

inline bool contains(const std::vector<std::string> &log, const std::string &text) {
    return std::any_of(log.begin(), log.end(), [&](const std::string &line) {
        return line.find(text) != std::string::npos;
    });
}

inline void manifest(const fs::path &folder, const std::string &id,
                     const std::string &root = "mod") {
    put(folder / "pack.json", "{\"schema_version\":3,\"game_id\":\"mw3\",\"id\":\"" + id +
                                  "\",\"gameplay\":{\"root\":\"" + root + "\"}}");
}

inline void overlay_word(std::string &bytes, uint32_t value, size_t count = 4) {
    for (size_t i = 0; i < count; ++i)
        bytes += static_cast<char>(value >> (8 * i));
}
inline std::string overlay_wave(uint8_t sample) {
    std::string bytes = "RIFF";
    overlay_word(bytes, 38);
    bytes += "WAVEfmt ";
    overlay_word(bytes, 16);
    overlay_word(bytes, 1, 2);
    overlay_word(bytes, 1, 2);
    overlay_word(bytes, 8000);
    overlay_word(bytes, 8000);
    overlay_word(bytes, 1, 2);
    overlay_word(bytes, 8, 2);
    bytes += "data";
    overlay_word(bytes, 2);
    bytes += static_cast<char>(sample);
    bytes += static_cast<char>(sample);
    return bytes;
}
inline std::string overlay_image(uint16_t color, bool indexed = false) {
    std::string bytes;
    overlay_word(bytes, 9); // RGB565 plus a full alpha plane, no global palette
    overlay_word(bytes, 1, 2);
    overlay_word(bytes, 1, 2);
    overlay_word(bytes, 0);
    overlay_word(bytes, indexed ? 1 : 0, 2);
    overlay_word(bytes, 0, 2);
    if (indexed)
        bytes += '\0';
    else
        overlay_word(bytes, color, 2);
    bytes += static_cast<char>(255);
    if (indexed)
        overlay_word(bytes, color, 2);
    return bytes;
}
inline std::string overlay_registry(const std::string &model, const std::string &sound = "") {
    std::string json =
        "{\"version\":1,\"sounds\":[{\"name\":\"" + (sound.empty() ? "mech_" + model : sound) +
        "\",\"set\":\"mech\",\"file\":\"audio/voice.wav\",\"voice\":true}],\"images\":[";
    for (const char *color : {"red", "green", "yellow", "grey"}) {
        if (json.back() != '[')
            json += ',';
        json += "{\"name\":\"icon_" + model + "_" + color + "\",\"file\":\"icons/own.zimg\"}";
    }
    return json + "]}";
}
struct OverlayTest {
    PackTest pack;
    const zimg::State images_before = zimg::state();
    const zsnd::Hooks sound_hooks_before = zsnd::hooks();
    platform::SilentSoundOutput output;
    const fs::path stock = pack.root / "stock";
    const fs::path alpha = pack.library / "alpha/mod", beta = pack.library / "beta/mod";
    OverlayTest() {
        for (const auto &item :
             std::vector<std::pair<fs::path, std::string>>{{alpha, "alpha"}, {beta, "beta"}}) {
            manifest(item.first.parent_path(), item.second);
            put(item.first / "mod.txt", "name=" + item.second + "\n");
            put(item.first / mech3::kNamedOverlayFile, overlay_registry(item.second));
            put(item.first / "audio/voice.wav", overlay_wave(item.second == "alpha" ? 31 : 63));
            put(item.first / "icons/own.zimg",
                overlay_image(item.second == "alpha" ? 0xf800 : 0x7e0, true));
        }
        put(stock / "zbd/sounds.zrd",
            "\"SYNTAX\" (2) \"SOUND_PATH\" (\"zbd\") \"SETS\" "
            "(\"mech\" ((\"mech_thor\" \"stock.wav\") (\"mech_engine\" \"stock.wav\")) "
            "\"common\" ((\"menu_select\" \"stock.wav\")) \"MENU\" ((\"menu_upper\" "
            "\"stock.wav\"))) "
            "\"SOUND_GROUPS\" ((\"group_stock\" (\"mech_thor\")))");
        put(stock / "zbd/stock.wav", overlay_wave(127));
        // Tiny stock image bank with one inline-palette texture.
        std::string bank(24, '\0');
        bank[4] = 1;
        bank[12] = 1;
        bank += std::string("icon_thor_green") + std::string(32 - 15, '\0');
        overlay_word(bank, 64);
        overlay_word(bank, 0xffffffff);
        bank += overlay_image(0x1f, true);
        put(stock / "zbd/rimage.zbd", bank);
        zsnd::state() = {};
        zsnd::hooks() = {};
        zsnd::hooks().output = &output;
        zrdr::init();
        zimg::state().dir = "zbd/";
        mount();
    }
    void mount(bool reverse = false, bool only_beta = false) {
        zutl::mounts() = {};
        zutl::set_write_dir(pack.write);
        if (!only_beta)
            zutl::mount_mod((reverse ? beta : alpha).generic_string());
        zutl::mount_mod((reverse && !only_beta ? alpha : beta).generic_string());
        zutl::mount(stock.generic_string());
        zutl::mounts().confined = true;
    }
    void start() {
        EXPECT(zsnd::init(0));
        zsnd::set_archives(0);
        EXPECT(zsnd::load(0, "zbd/sounds.zrd", nullptr, 0));
        zimg::register_image_library(1);
    }
    void stop() {
        zsnd::shutdown();
        zsnd::state() = {};
        zimg::free_all(1);
    }
    ~OverlayTest() {
        stop();
        zrdr::shutdown();
        zsnd::hooks() = sound_hooks_before;
        zimg::state() = images_before;
    }
    uint16_t image(const std::string &name) {
        auto *texture = zimg::find_in_list(1, name.c_str());
        EXPECT(texture != nullptr);
        if (!texture)
            return 0;
        EXPECT(texture->palette_count == 1 && (texture->flags & zimg::kPaletteOwned));
        const uint16_t color = texture->palette ? texture->palette[0] : 0;
        EXPECT(texture->alpha && texture->alpha[0] == 255);
        zimg::free_texture(texture);
        return color;
    }
    uint8_t sample(const char *name) { return sample_object(zsnd::find(name)); }
    uint8_t sample_object(zsnd::Object *object) {
        EXPECT(object && object->kind == 0);
        if (!object || object->kind != 0)
            return 0;
        auto *sound = static_cast<zsnd::Sound *>(object);
        void *data = nullptr;
        uint32_t size = 0;
        output.lock(sound->voice.buffer, 0, 2, &data, &size, nullptr, nullptr);
        EXPECT(data && size == 2);
        return data && size ? static_cast<uint8_t *>(data)[0] : 0;
    }
};

} // namespace named_resource_fixture
