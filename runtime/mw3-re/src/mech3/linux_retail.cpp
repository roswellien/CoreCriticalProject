#include "mech3/linux_retail.h"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <system_error>

#include "gamez/zutil/zutl_json.h"
#include "rekit/hash.h"

namespace mech3::linux_retail {
namespace {
namespace fs = std::filesystem;
using zutl_json::Value;

constexpr char kManifest[] =
#include "linux_retail_manifest.inc"
    ;

struct File {
    std::string target, sha, component;
    uint32_t bytes = 0;
};

struct Profile {
    std::string base_cab, base_hdr, package, wrapper, patch_cab, patch_hdr;
    uint32_t offset = 0, length = 0;
    std::map<std::string, File> closure, patch;
};

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return s;
}

bool fail(std::string *error, const std::string &message) {
    *error = message;
    return false;
}

std::string string(const Value &v, const char *key) {
    const Value *field = v.get(key);
    return field && field->kind == Value::String ? field->text : std::string{};
}

bool number(const Value &v, const char *key, uint32_t *out) {
    const Value *field = v.get(key);
    zutl_json::Reader reader;
    return field && reader.u32(*field, key, out);
}

bool hash_pin(const std::string &value) {
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool relative_file(const std::string &value) {
    if (value.empty() || value.find_first_of("\\:\r\n") != std::string::npos ||
        value.find('\0') != std::string::npos)
        return false;
    const fs::path path(value);
    if (path.is_absolute())
        return false;
    for (const auto &part : path)
        if (part.empty() || part == "." || part == "..")
            return false;
    return true;
}

bool load(Profile *p, std::string *error) {
    Value v;
    if (!zutl_json::parse(kManifest, &v, error) || string(v, "profile") != "mw3-us-1-2-retail")
        return fail(error, "The build has no supported retail media manifest.");
    p->base_cab = string(v, "baseCabinet"), p->base_hdr = string(v, "baseHeader");
    p->package = string(v, "patchPackage"), p->wrapper = string(v, "patchWrapperCabinet");
    p->patch_cab = string(v, "patchCabinet"), p->patch_hdr = string(v, "patchHeader");
    for (const std::string *h :
         {&p->base_cab, &p->base_hdr, &p->package, &p->wrapper, &p->patch_cab, &p->patch_hdr})
        if (!hash_pin(*h))
            return fail(error, "A retail media fingerprint is missing from this build.");
    if (!number(v, "patchWrapperOffset", &p->offset) ||
        !number(v, "patchWrapperBytes", &p->length) || !p->length)
        return fail(error, "The retail patch wrapper metadata is incomplete.");
    for (const char *key : {"baseFiles", "patchFiles"}) {
        const bool patch = std::string(key) == "patchFiles";
        const Value *list = v.get(key);
        if (!list || list->kind != Value::Array || list->items.empty())
            return fail(error, "The retail file manifest is incomplete.");
        std::set<std::string> seen;
        for (const Value &row : list->items) {
            File f;
            f.target = string(row, "target"), f.sha = string(row, "sha256");
            const std::string source = string(row, "source");
            f.component = source.substr(0, source.find('/'));
            const std::string id = lower(f.target);
            if (f.component.empty() || !relative_file(f.target) || !hash_pin(f.sha) ||
                !number(row, "bytes", &f.bytes) || !f.bytes || !seen.insert(id).second)
                return fail(error, "A retail file entry in this build is invalid.");
            if (patch) {
                if (const auto earlier = p->closure.find(id); earlier != p->closure.end())
                    f.component = earlier->second.component;
                p->patch.emplace(id, f);
            }
            p->closure[id] = std::move(f);
        }
    }
    return true;
}

// Resolve each component without following a link or accepting two case-folded matches.
enum class Find { missing, found, unsafe };
Find find_file(const fs::path &root, const std::string &relative, fs::path *out) {
    *out = root;
    std::error_code ec;
    for (const auto &part : fs::path(relative)) {
        fs::path match;
        const std::string wanted = lower(part.string());
        for (fs::directory_iterator it(*out, ec), end; !ec && it != end; it.increment(ec)) {
            if (lower(it->path().filename().string()) != wanted)
                continue;
            if (!match.empty())
                return Find::unsafe;
            match = it->path();
        }
        if (ec)
            return Find::unsafe;
        if (match.empty())
            return Find::missing;
        if (fs::is_symlink(fs::symlink_status(match, ec)) || ec)
            return Find::unsafe;
        *out = match;
    }
    return Find::found;
}

bool root_ok(const fs::path &root) {
    std::error_code ec;
    // Ancestors may be mount aliases (e.g. /home on SteamOS), but the selected root must be a real
    // directory.
    return fs::is_directory(fs::symlink_status(root, ec)) && !ec;
}

bool read_package(const fs::path &path, const Profile &p, std::vector<uint8_t> *bytes,
                  std::string *error) {
    constexpr uint64_t kMaxPackage = 32 * 1024 * 1024;
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec)
        return fail(error, "Select the original, unmodified MW3 1.2 patch .exe.");
    const uint64_t length = fs::file_size(path, ec);
    if (ec || length < uint64_t{p.offset} + p.length || length > kMaxPackage)
        return fail(error, "The selected file is not the supported MW3 1.2 patch.");
    bytes->resize(static_cast<size_t>(length));
    std::ifstream stream(path, std::ios::binary);
    if (!stream.read(reinterpret_cast<char *>(bytes->data()), bytes->size()) ||
        rekit::sha256_hex(bytes->data(), bytes->size()) != p.package)
        return fail(error, "The selected file does not match the official MW3 1.2 patch.");
    return true;
}

bool unpack_wrapper(const uint8_t *bytes, size_t length, std::vector<uint8_t> *hdr,
                    std::vector<uint8_t> *cab, std::string *error) {
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(),
                                                                  archive_read_free);
    if (!reader || archive_read_support_format_cab(reader.get()) != ARCHIVE_OK ||
        archive_read_open_memory(reader.get(), bytes, length) != ARCHIVE_OK)
        return fail(error, "The official patch cabinet could not be opened.");
    archive_entry *entry = nullptr;
    int status;
    while ((status = archive_read_next_header(reader.get(), &entry)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(entry);
        std::string path = name ? lower(name) : std::string{};
        std::replace(path.begin(), path.end(), '\\', '/');
        // If the path is not empty and starts with a '/', remove the first character
        if (!path.empty() && path.front() == '/') {
            path.erase(path.begin());
        }
        auto *out = path == "disk1/data1.hdr" ? hdr : path == "disk1/data1.cab" ? cab : nullptr;
        if (!out)
            continue;
        const auto size = archive_entry_size(entry);
        if (!out->empty() || archive_entry_filetype(entry) != AE_IFREG || size <= 0 ||
            size > 32 * 1024 * 1024)
            return fail(error, "An inner cabinet entry in the official patch is invalid.");
        out->resize(static_cast<size_t>(size));
        for (size_t n = 0; n < out->size();) {
            const auto got = archive_read_data(reader.get(), out->data() + n, out->size() - n);
            if (got <= 0)
                return fail(error, "The official patch cabinet could not be read.");
            n += static_cast<size_t>(got);
        }
    }
    return (status == ARCHIVE_EOF && !hdr->empty() && !cab->empty()) ||
           fail(error, "The official patch is missing its inner cabinet.");
}

} // namespace

bool verify_base(const std::vector<uint8_t> &header, uint64_t bytes, const rekit::CabRead &read,
                 const std::function<bool()> &keep_going, std::string *error) {
    Profile p;
    if (!load(&p, error))
        return false;
    if (rekit::sha256_hex(header.data(), header.size()) != p.base_hdr ||
        bytes > (uint64_t{1} << 30))
        return fail(error, "This disc is not the supported U.S. retail MW3 disc.");
    rekit::Sha256 hash;
    std::vector<uint8_t> buf(1024 * 1024);
    for (uint64_t offset = 0; offset < bytes;) {
        const size_t n = std::min<uint64_t>(buf.size(), bytes - offset);
        if ((keep_going && !keep_going()) || !read(offset, n, buf.data()))
            return fail(error, "The retail disc verification was interrupted.");
        hash.add(buf.data(), n);
        offset += n;
    }
    return hash.hex() == p.base_cab ||
           fail(error, "The disc cabinet does not match the supported U.S. retail MW3 disc.");
}

bool verify_patch_package(const fs::path &package, std::string *error) {
    Profile p;
    std::vector<uint8_t> bytes;
    return load(&p, error) && read_package(package, p, &bytes, error);
}

bool apply_patch(const fs::path &package, const fs::path &staged_install, std::string *error) {
    Profile p;
    std::vector<uint8_t> bytes, hdr, cab;
    if (!load(&p, error) || !read_package(package, p, &bytes, error))
        return false;
    const uint8_t *wrapper = bytes.data() + p.offset;
    if (rekit::sha256_hex(wrapper, p.length) != p.wrapper)
        return fail(error, "The official patch wrapper failed verification.");
    if (!unpack_wrapper(wrapper, p.length, &hdr, &cab, error))
        return false;
    if (rekit::sha256_hex(hdr.data(), hdr.size()) != p.patch_hdr ||
        rekit::sha256_hex(cab.data(), cab.size()) != p.patch_cab)
        return fail(error, "The official patch inner cabinet failed verification.");
    std::vector<rekit::CabFile> files;
    if (!rekit::read_installshield(hdr, cab, &files, error))
        return false;
    std::map<std::string, const rekit::CabFile *> verified;
    for (const auto &f : files) {
        const auto wanted = p.patch.find(lower(f.path));
        if (wanted == p.patch.end())
            continue;
        const auto &pin = wanted->second;
        if (f.data.size() != pin.bytes ||
            rekit::sha256_hex(f.data.data(), f.data.size()) != pin.sha ||
            !verified.emplace(wanted->first, &f).second)
            return fail(error,
                        "A file within the official patch failed verification: " + pin.target);
    }
    if (verified.size() != p.patch.size())
        return fail(error, "The official patch does not contain every required update file.");
    for (const auto &[key, f] : verified) {
        const std::string &name = p.patch.at(key).target;
        fs::path target;
        auto found = find_file(staged_install, name, &target);
        if (found == Find::unsafe)
            return fail(error, "Unsafe staged patch path: " + name);
        // A new patch entry can add a file, but all game directory names already exist in the
        // verified disc.
        if (found == Find::missing) {
            const fs::path relative(name);
            const fs::path parent = relative.parent_path();
            target = staged_install;
            if (!parent.empty() &&
                find_file(staged_install, parent.generic_string(), &target) != Find::found)
                return fail(error, "A staged patch folder is missing: " + parent.generic_string());
            target /= relative.filename();
        }
        std::ofstream stream(target, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char *>(f->data.data()), f->data.size());
        stream.close();
        if (!stream)
            return fail(error, "Could not write the staged patch file " + name + ".");
    }
    return true;
}

bool verify_install(const fs::path &install, std::string *error,
                    const std::function<bool()> &keep_going) {
    Profile p;
    if (!load(&p, error))
        return false;
    if (!root_ok(install))
        return fail(error, "Select the folder of a supported MW3 1.2 retail install.");
    unsigned sound_count = 0;
    for (const auto &[key, file] : p.closure) {
        if (keep_going && !keep_going())
            return fail(error, "Verification cancelled.");
        const std::string &part = file.component;
        const bool sound = part == "Sound_High_Fidelity" || part == "Sound_Low_Fidelity";
        const bool optional = sound || part == "Software_Texture_Best" ||
                              part == "Software_Texture_Medium" || part == "Software_Texture_Low" ||
                              part == "Mech_Texture_SW";
        fs::path path;
        const Find found = find_file(install, file.target, &path);
        if (found == Find::missing && optional)
            continue;
        std::error_code ec;
        if (found != Find::found || !fs::is_regular_file(fs::symlink_status(path, ec)) || ec ||
            fs::file_size(path, ec) != file.bytes || ec || rekit::sha256_path_hex(path) != file.sha)
            return fail(error, "Missing or different MW3 1.2 file: " + file.target + ".");
        if (sound)
            ++sound_count;
    }
    return sound_count > 0 || fail(error, "The install must have at least one retail sound bank.");
}

} // namespace mech3::linux_retail
