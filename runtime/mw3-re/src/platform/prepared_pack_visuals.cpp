#include "platform/prepared_pack_visuals.h"

#include "platform/sha256.hpp"
#include "upgrades/mods/content_io.h"

#include <array>
#include <iterator>
#include <sstream>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace platform::prepared {
namespace {
namespace fs = std::filesystem;
constexpr uint64_t payload_limit = 512ULL * 1024 * 1024;
constexpr uint64_t session_limit = 64ULL * 1024 * 1024 * 1024;
struct Resource {
    uint64_t bytes;
    std::string pack;
};
std::map<std::string, Resource> resources;
using ModelKey = std::tuple<std::string, std::string, std::string, std::string>;
std::map<ModelKey, PackModelSource> model_sources;

std::string absolute_name(const std::string &path) {
    return mech3::content_io::utf8(fs::absolute(fs::u8path(path)).lexically_normal());
}

bool pack_id_valid(const std::string &id) {
    return !id.empty() && id.size() <= 40 && id.front() != '_' && id.front() != '-' &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

// Hold every ancestor while using the manifest reader. Windows denies writes
// and renames on these handles, including junction replacement during reads.
// Payloads are opened separately with the same no-follow walk below.
class DirectoryGuard {
  public:
    explicit DirectoryGuard(const fs::path &directory) {
        try {
            fs::path current = directory.root_path();
            check(current);
            for (const auto &part : directory.relative_path()) {
                current /= part;
                check(current);
            }
        } catch (...) {
            close();
            throw;
        }
    }
    ~DirectoryGuard() { close(); }
    DirectoryGuard(const DirectoryGuard &) = delete;
    DirectoryGuard &operator=(const DirectoryGuard &) = delete;

  private:
    void check(const fs::path &path) {
#if defined(_WIN32)
        HANDLE handle =
            CreateFileW(path.c_str(), 0, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw PackVisualError("file-missing", "A pack ancestor is unreadable or busy");
        handles_.push_back(handle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info))
            throw PackVisualError("file-missing", "A pack ancestor cannot be inspected");
        if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            throw PackVisualError("path-unsafe", "A pack ancestor is a link");
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            throw PackVisualError("path-unsafe", "A pack ancestor is not a directory");
#else
        if (mech3::content_io::is_link(path))
            throw PackVisualError("path-unsafe", "A pack ancestor is a link");
        if (!fs::is_directory(path))
            throw PackVisualError("file-missing", "A pack ancestor is not a readable directory");
#endif
    }
    void close() {
#if defined(_WIN32)
        for (auto handle : handles_)
            CloseHandle(handle);
        handles_.clear();
#endif
    }
#if defined(_WIN32)
    std::vector<HANDLE> handles_;
#endif
};

std::string read_resource(const std::string &name, uint64_t expected_bytes) {
    const auto path = fs::u8path(name);
    std::string bytes;
#if defined(_WIN32)
    DirectoryGuard guard(path.parent_path());
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw PackVisualError("file-missing", "Pack visual file cannot be opened");
    struct CloseFile {
        HANDLE file;
        ~CloseFile() { CloseHandle(file); }
    } close{file};
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(file, &info))
        throw PackVisualError("file-missing", "Pack visual file cannot be inspected");
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        throw PackVisualError("path-unsafe", "Pack visual file is a link");
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        throw PackVisualError("file-missing", "Pack visual file is not a regular file");
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        uint64_t(size.QuadPart) != expected_bytes)
        throw PackVisualError("file-hash-mismatch", "Pack visual file changed size");
    if (expected_bytes > payload_limit)
        throw std::runtime_error("Pack visual file exceeds the byte limit");
    bytes.resize(static_cast<size_t>(expected_bytes));
    for (size_t offset = 0; offset < bytes.size();) {
        DWORD got = 0;
        const DWORD wanted = static_cast<DWORD>(std::min<size_t>(65536, bytes.size() - offset));
        if (!ReadFile(file, bytes.data() + offset, wanted, &got, nullptr) || got != wanted)
            throw PackVisualError("file-missing", "Pack visual file read failed");
        offset += got;
    }
#else
    // openat pins each directory even if its name changes concurrently.
    int descriptor = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0)
        throw PackVisualError("file-missing", "Pack visual root cannot be opened");
    struct CloseFile {
        int &descriptor;
        ~CloseFile() { ::close(descriptor); }
    } close{descriptor};
    const auto relative = path.relative_path();
    for (auto part = relative.begin(); part != relative.end(); ++part) {
        const bool directory = std::next(part) != relative.end();
        const int next = ::openat(descriptor, part->c_str(),
                                  O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK |
                                      (directory ? O_DIRECTORY : 0));
        if (next < 0) {
            struct stat status {};
            if (!::fstatat(descriptor, part->c_str(), &status, AT_SYMLINK_NOFOLLOW) &&
                S_ISLNK(status.st_mode))
                throw PackVisualError("path-unsafe", "Pack visual path is a link");
            throw PackVisualError("file-missing", "Pack visual path is unreadable");
        }
        ::close(descriptor);
        descriptor = next;
    }
    struct stat info {};
    if (::fstat(descriptor, &info) || !S_ISREG(info.st_mode))
        throw PackVisualError("file-missing", "Pack visual file is not readable or regular");
    if (info.st_size < 0 || uint64_t(info.st_size) != expected_bytes)
        throw PackVisualError("file-hash-mismatch", "Pack visual file changed size");
    if (expected_bytes > payload_limit)
        throw std::runtime_error("Pack visual file exceeds the byte limit");
    bytes.resize(static_cast<size_t>(expected_bytes));
    for (size_t offset = 0; offset < bytes.size();) {
        const auto got = ::read(descriptor, bytes.data() + offset,
                                std::min<size_t>(65536, bytes.size() - offset));
        if (got <= 0)
            throw PackVisualError("file-missing", "Pack visual file read failed");
        offset += static_cast<size_t>(got);
    }
    char extra;
    if (::read(descriptor, &extra, 1) != 0)
        throw PackVisualError("file-hash-mismatch", "Pack visual file grew during read");
#endif
    return bytes;
}
} // namespace

void remember_pack_model(const std::string &model, const std::string &lod, const std::string &mesh,
                         const std::string &textures, PackModelSource source) {
    model_sources.emplace(ModelKey{model, lod, mesh, textures}, std::move(source));
}

std::optional<PackModelSource> pack_model_source(const std::string &model, const std::string &lod,
                                                 const std::string &mesh,
                                                 const std::string &textures) {
    const auto found = model_sources.find(ModelKey{model, lod, mesh, textures});
    if (found == model_sources.end())
        return std::nullopt;
    return found->second;
}

std::unique_ptr<std::istream> open_pack_visual_payload(const std::string &path) {
    const auto name = absolute_name(path);
    const auto found = resources.find(name);
    if (found == resources.end())
        throw PackVisualError("visual-file-undeclared", "Schema 3 payload was not admitted");
    return std::make_unique<std::istringstream>(read_resource(name, found->second.bytes),
                                                std::ios::binary | std::ios::in);
}

std::string pack_visual_sha256(const std::string &path) {
    auto input = open_pack_visual_payload(path);
    platform::integrity::Sha256 sha;
    std::array<char, 65536> buffer{};
    while (*input) {
        input->read(buffer.data(), buffer.size());
        sha.update(buffer.data(), static_cast<size_t>(input->gcount()));
    }
    if (!input->eof())
        throw PackVisualError("file-missing", "Pack visual hash read failed");
    return sha.hex();
}

std::vector<PackVisualBinding>
select_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                    const std::vector<std::string> &mounted_mod_roots,
                    std::vector<std::string> &log) {
    std::vector<PackVisualBinding> result;
    if (ids.empty())
        return result;
    resources.clear();
    model_sources.clear();
    std::set<std::string> seen;
    uint64_t total_bytes = 0;
    for (const auto &id : ids) {
        if (!seen.insert(id).second)
            continue;
        if (seen.size() > 128) {
            log.push_back("Pack visuals: pack count exceeds 128; remaining packs skipped");
            break;
        }
        if (!pack_id_valid(id)) {
            log.push_back("path-unsafe: Pack visuals: invalid pack id; selection skipped");
            continue;
        }
        if (library.empty()) {
            log.push_back("pack-visuals-unknown: Pack visuals " + id + ": missing --pack-library");
            continue;
        }
        try {
            const auto folder = fs::u8path(absolute_name(library)) / fs::u8path(id);
            std::error_code status_error;
            const auto status = fs::symlink_status(folder, status_error);
            if (status.type() == fs::file_type::not_found ||
                (!status_error && !fs::is_directory(status) &&
                 !mech3::content_io::is_link(folder))) {
                log.push_back("pack-visuals-unknown: Pack visuals " + id +
                              ": not an installed pack");
                continue;
            }
            DirectoryGuard guard(folder);
            const auto pack = mech3::read_pack_manifest(mech3::content_io::utf8(folder));
            if (!pack.usable()) {
                // Name the source's own problem once, including repeated selections.
                const auto &problem = pack.problems.front();
                auto message =
                    problem.code + ": Pack visuals " + id + ": " + problem.message.substr(0, 512);
                if (pack.problems.size() > 1)
                    message += " (" + std::to_string(pack.problems.size() - 1) +
                               " further manifest problems; pack skipped)";
                log.push_back(std::move(message));
                continue;
            }
            const auto gameplay = folder / fs::u8path(pack.gameplay_root);
            const bool mounted =
                !pack.gameplay_root.empty() &&
                std::any_of(mounted_mod_roots.begin(), mounted_mod_roots.end(),
                            [&](const auto &root) {
                                std::error_code error;
                                return fs::equivalent(fs::u8path(root), gameplay, error) && !error;
                            });
            std::set<std::string> unsupported;
            for (auto visual : pack.visuals) {
                if (visual.kind != "model" && visual.kind != "skin") {
                    if (unsupported.insert(visual.kind).second)
                        log.push_back("Pack visuals " + id + ": " + visual.kind +
                                      " not handled here yet");
                    continue;
                }
                const auto label = "Pack visuals " + id + ": " + visual.target + " " + visual.kind;
                if (visual.needs_gameplay && !mounted) {
                    log.push_back(label + " skipped; needs_gameplay root is not mounted");
                    continue;
                }
                if (visual.options.kind != zutl_json::Value::Null)
                    log.push_back(label + " options ignored; not handled here yet");
                try {
                    std::map<std::string, Resource> pending;
                    uint64_t binding_bytes = 0;
                    for (auto &[role, relative] : visual.files) {
                        // read_pack_manifest has established membership in files.
                        const auto path = folder / fs::u8path(relative);
                        const auto bytes = fs::file_size(path);
                        if (bytes > payload_limit || binding_bytes > session_limit - bytes)
                            throw std::runtime_error("visual file byte limit exceeded");
                        relative = mech3::content_io::utf8(path);
                        if (!resources.count(relative) && !pending.count(relative))
                            binding_bytes += bytes;
                        pending.emplace(relative, Resource{bytes, id});
                    }
                    if (result.size() >= 512 || total_bytes > session_limit - binding_bytes)
                        throw std::runtime_error("session visual count or byte limit exceeded");
                    resources.insert(pending.begin(), pending.end());
                    total_bytes += binding_bytes;
                    result.push_back({id, std::move(visual)});
                } catch (const fs::filesystem_error &error) {
                    log.push_back("file-missing: " + label + " skipped; " + error.what());
                } catch (const std::exception &error) {
                    const auto *problem = dynamic_cast<const PackVisualError *>(&error);
                    const auto prefix = problem ? problem->code + ": " : std::string{};
                    log.push_back(prefix + label + " skipped; " + error.what());
                }
            }
        } catch (const std::exception &error) {
            const auto *problem = dynamic_cast<const PackVisualError *>(&error);
            const auto code = problem ? problem->code : "manifest-invalid";
            log.push_back(code + ": Pack visuals " + id + " skipped; " + error.what());
        }
    }
    return result;
}
} // namespace platform::prepared
