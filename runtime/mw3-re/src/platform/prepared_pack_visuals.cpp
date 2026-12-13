#include "platform/prepared_pack_visuals.h"

#include "platform/sha256.hpp"
#include "upgrades/hud/hud_records.h"
#include "upgrades/mods/content_io.h"
#include "upgrades/mods/mod_declaration.h"
#include "frontend/sdl/log.h"

#include <array>
#include <iterator>
#include <sstream>
#if defined(_WIN32)
#include <winternl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace platform::prepared {
namespace {
namespace fs = std::filesystem;
constexpr uint64_t payload_limit = 512ULL * 1024 * 1024;
constexpr uint64_t session_limit = 64ULL * 1024 * 1024 * 1024;
// Directory handles are shared with writers and renames. Relative single-component
// opens bypass reparse processing; identity rechecks reject observed namespace swaps.
// These handles pin objects, not names, and never claim to prevent concurrent writes.
class DirectoryGuard {
  public:
    explicit DirectoryGuard(const fs::path &directory) : path_(directory) {
        try {
#if defined(_WIN32)
            auto handle = CreateFileW(
                directory.root_path().c_str(),
                FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE, sharing, nullptr,
                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            inspect(handle);
            for (const auto &part : directory.relative_path())
                inspect(open_child(handles_.back(), part, true));
#else
            // Metadata guard only: POSIX retains identities, but no descriptors or locks
            // here. Payload I/O below uses a separate O_NOFOLLOW/openat descriptor walk.
            fs::path current = directory.root_path();
            inspect(current);
            for (const auto &part : directory.relative_path()) {
                current /= part;
                inspect(current);
            }
#endif
        } catch (...) {
            close();
            throw;
        }
    }
    ~DirectoryGuard() { close(); }
    DirectoryGuard(const DirectoryGuard &) = delete;
    DirectoryGuard &operator=(const DirectoryGuard &) = delete;
    void verify() const {
        DirectoryGuard current(path_);
        if (identities_ != current.identities_)
            throw PackVisualError("path-unsafe", "A pack ancestor changed during admission");
    }
#if defined(_WIN32)
    HANDLE open_file(const fs::path &name) const {
        return open_child(handles_.back(), name, false);
    }
#endif
  private:
    fs::path path_;
#if defined(_WIN32)
    // A directory may be in normal use by another program. Protection comes
    // from relative no-follow opens and identity checks, not denial of sharing.
    static constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    std::vector<HANDLE> handles_;
    std::vector<std::tuple<DWORD, DWORD, DWORD>> identities_;
    static HANDLE open_child(HANDLE parent, const fs::path &part, bool directory) {
        // https://learn.microsoft.com/windows/win32/api/winternl/nf-winternl-ntcreatefile
        using Open = decltype(&NtCreateFile);
        const auto native_open =
            reinterpret_cast<Open>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile"));
        if (!native_open)
            throw PackVisualError("path-unsafe", "Relative no-follow opens are unavailable");
        const auto &name = part.native();
        UNICODE_STRING text{};
        text.Length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
        text.MaximumLength = text.Length;
        text.Buffer = const_cast<wchar_t *>(name.data());
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = sizeof attributes;
        attributes.RootDirectory = parent;
        attributes.ObjectName = &text;
        attributes.Attributes = OBJ_CASE_INSENSITIVE;
        IO_STATUS_BLOCK status{};
        HANDLE handle = INVALID_HANDLE_VALUE;
        const ACCESS_MASK access =
            directory ? FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                      : GENERIC_READ | SYNCHRONIZE;
        const auto result =
            native_open(&handle, access, &attributes, &status, nullptr, 0, sharing, FILE_OPEN,
                        FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
        if (result < 0)
            throw PackVisualError("file-missing",
                                  "A pack path cannot be opened relative to its parent");
        return handle;
    }
    void inspect(HANDLE handle) {
        if (handle == INVALID_HANDLE_VALUE)
            throw PackVisualError("file-missing", "A pack ancestor cannot be opened");
        handles_.push_back(handle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info))
            throw PackVisualError("file-missing", "A pack ancestor cannot be inspected");
        if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            throw PackVisualError("path-unsafe", "A pack ancestor is a link");
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            throw PackVisualError("path-unsafe", "A pack ancestor is not a directory");
        identities_.emplace_back(info.dwVolumeSerialNumber, info.nFileIndexHigh,
                                 info.nFileIndexLow);
    }
#else
    std::vector<std::pair<dev_t, ino_t>> identities_;
    void inspect(const fs::path &path) {
        struct stat info {};
        if (::lstat(path.c_str(), &info))
            throw PackVisualError("file-missing", "A pack ancestor cannot be inspected");
        if (S_ISLNK(info.st_mode))
            throw PackVisualError("path-unsafe", "A pack ancestor is a link");
        if (!S_ISDIR(info.st_mode))
            throw PackVisualError("file-missing", "A pack ancestor is not a directory");
        identities_.emplace_back(info.st_dev, info.st_ino);
    }
#endif
    void close() {
#if defined(_WIN32)
        for (auto handle : handles_)
            CloseHandle(handle);
        handles_.clear();
#endif
    }
};

std::string read_resource(const PackFileSet &files, const std::string &name,
                          uint64_t expected_bytes) {
    const auto path = fs::u8path(name);
    std::string bytes;
    DirectoryGuard guard(path.parent_path());
    if (files.on_open_for_test)
        files.on_open_for_test(name);
    guard.verify();
#if defined(_WIN32)
    const HANDLE file = guard.open_file(path.filename());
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
    ++files.payload_reads;
    guard.verify();
    BY_HANDLE_FILE_INFORMATION checked{};
    if (!GetFileInformationByHandle(file, &checked) ||
        (checked.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw PackVisualError("path-unsafe", "Pack visual file changed to a link");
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
    ++files.payload_reads;
    guard.verify();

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
    guard.verify();
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION after{};
    if (!GetFileInformationByHandle(file, &after) || after.nFileSizeHigh != info.nFileSizeHigh ||
        after.nFileSizeLow != info.nFileSizeLow ||
        after.ftLastWriteTime.dwHighDateTime != info.ftLastWriteTime.dwHighDateTime ||
        after.ftLastWriteTime.dwLowDateTime != info.ftLastWriteTime.dwLowDateTime)
        throw PackVisualError("file-hash-mismatch", "Pack visual file changed while reading");
#endif
    return bytes;
}
} // namespace

std::unique_ptr<std::istream> open_pack_visual_payload(const PackFileSet &files,
                                                       const std::string &path) {
    const auto found = files.files.find(path);
    if (found == files.files.end())
        throw PackVisualError("visual-file-undeclared", "Schema 3 payload was not admitted");
    return std::make_unique<std::istringstream>(read_resource(files, path, found->second),
                                                std::ios::binary | std::ios::in);
}

void log_pack_visuals(const std::vector<std::string> &log) {
    // Selection already deduplicates these diagnostics. A shared repeat counter
    // would hide distinct refused packs/bindings after the first ten messages.
    for (const auto &line : log)
        sdlfe::log::line(sdlfe::log::Level::warn, "%s\n", line.c_str());
}

PackPayload read_pack_payload(const PackFileSet &files, const std::string &path) {
    const auto found = files.files.find(path);
    if (found == files.files.end())
        throw PackVisualError("visual-file-undeclared", "Schema 3 payload was not admitted");
    auto bytes = read_resource(files, path, found->second);
    platform::integrity::Sha256 sha;
    sha.update(bytes.data(), bytes.size());
    return {
        static_cast<uint64_t>(bytes.size()), sha.hex(),
        std::make_shared<std::istringstream>(std::move(bytes), std::ios::binary | std::ios::in)};
}

bool admit_pack_visual(const PackVisualBinding &binding, PackVisualBudget &budget,
                       std::vector<std::string> &log) {
    uint64_t additional = 0;
    std::set<std::string> unique;
    const auto fail = [&](const std::string &why) {
        log.push_back("Pack visuals " + binding.pack + ": " + binding.visual.target + " skipped; " +
                      why);
        return false;
    };
    for (const auto &[role, path] : binding.visual.files) {
        const auto found = binding.files->files.find(path);
        if (found == binding.files->files.end()) {
            log.push_back("visual-file-undeclared: Pack visuals " + binding.pack + ": " +
                          binding.visual.target + " skipped; role file was not admitted");
            return false;
        }
        if (found->second > payload_limit)
            return fail("512 MiB file limit exceeded");
        if (!budget.files.count(path) && unique.insert(path).second)
            additional += found->second;
    }
    if (budget.bindings >= 512)
        return fail("512-binding limit exceeded");
    if (additional > session_limit - budget.bytes)
        return fail("64 GiB selected byte limit exceeded");
    budget.bytes += additional;
    ++budget.bindings;
    budget.files.insert(unique.begin(), unique.end());
    return true;
}

std::vector<PackVisualBinding>
select_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                    const std::vector<std::string> &mounted_mod_roots,
                    std::vector<std::string> &log,
                    const std::map<std::string, int> &selection_lines) {
    std::vector<PackVisualBinding> result;
    if (library.empty() || ids.empty())
        return result;
    std::set<std::string> seen;
    const auto unknown_pack = [&](const std::string &id) {
        std::string location;
        const auto line = selection_lines.find(id);
        if (line != selection_lines.end())
            location = " (visuals.txt:" + std::to_string(line->second) + ")";
        log.push_back("pack-visuals-unknown: Pack visuals " + id +
                      ": not an installed pack" + location);
    };
    // The selection ids are compared exactly, character for character, with the
    // library's actual folder names: Windows' case-insensitive path resolution
    // must not let a differently spelled folder match.
    std::set<std::string> folder_names;
    fs::path library_path;
    try {
        std::error_code error;
        library_path = fs::absolute(fs::u8path(library), error).lexically_normal();
        while (library_path.has_relative_path() && library_path.filename().empty())
            library_path = library_path.parent_path();
        if (error || mech3::content_io::is_link(library_path)) {
            log.push_back("mod-unreadable: Pack visuals: the pack library cannot be inspected; "
                          "no pack visuals selected");
            return result;
        }
        size_t entries = 0;
        for (fs::directory_iterator it(library_path, error), end;
             !error && it != end; it.increment(error)) {
            if (++entries > mech3::content_io::kDirectoryLimit) {
                log.push_back("mod-unreadable: Pack visuals: the pack library exceeds 65536 "
                              "entries; no pack visuals selected");
                return result;
            }
            std::string name;
            if (mech3::content_io::utf8(it->path().filename(), &name))
                folder_names.insert(name);
        }
        if (error) {
            log.push_back("mod-unreadable: Pack visuals: the pack library cannot be inspected; "
                          "no pack visuals selected");
            return result;
        }
    } catch (const std::exception &) {
        log.push_back("mod-unreadable: Pack visuals: the pack library cannot be inspected; "
                      "no pack visuals selected");
        return result;
    }
    for (const auto &id : ids) {
        if (!seen.insert(id).second)
            continue;
        if (seen.size() > 128) {
            log.push_back("Pack visuals: pack count exceeds 128; remaining packs skipped");
            break;
        }
        if (!mech3::content_io::pack_id_valid(id)) {
            log.push_back("path-unsafe: Pack visuals: invalid pack id; selection skipped");
            continue;
        }
        if (!folder_names.count(id)) {
            unknown_pack(id);
            continue;
        }
        try {
            const auto folder = library_path / fs::u8path(id);
            std::error_code status_error;
            const auto status = fs::symlink_status(folder, status_error);
            if (status.type() == fs::file_type::not_found ||
                (!status_error && !fs::is_directory(status) &&
                 !mech3::content_io::is_link(folder))) {
                unknown_pack(id);
                continue;
            }
            DirectoryGuard guard(folder);
            const auto pack = mech3::read_pack_manifest(mech3::content_io::utf8(folder));
            guard.verify();
            if (!pack.installed) {
                // No pack.json, or an explicit schema 1 or 2 manifest: not an
                // installed pack for the selection rule.
                unknown_pack(id);
                continue;
            }
            auto files = std::make_shared<PackFileSet>();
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
            // A pack whose gameplay mod.txt would not load is left out and named, as in
            // the content report (whose source `used` is then false) and the HUD
            // selection (upgrades/hud/hud_startup), which read it with the same reader.
            mech3::PackGameplayFault gameplay_fault;
            try {
                gameplay_fault = mech3::pack_gameplay_fault(folder, pack.gameplay_root);
            } catch (const std::exception &) {
                // Not a manifest fault: name it as the payload's, as HUD startup does.
                gameplay_fault = {"mod-unreadable",
                                  "The gameplay payload could not be inspected safely."};
            }
            // The payload read follows a path under the pack folder; recheck the folder
            // is still the one the manifest came from before trusting any of it.
            guard.verify();
            if (!gameplay_fault.code.empty()) {
                log.push_back(
                    gameplay_fault.code + ": Pack visuals " + id +
                    ": skipped; its gameplay payload would not load: " + gameplay_fault.message);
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
                // Typed HUD bindings are read by the HUD startup path (upgrades/hud/hud_startup),
                // which logs its own problems; saying "not handled" here would be wrong.
                if (mech3::is_named_hud_binding(visual))
                    continue;
                // A binding the manifest reader dropped on its own (today only a
                // cockpit, contract 4 Cockpits) is never used; say why, so the log
                // explains the native cockpit the player sees instead.
                if (!visual.binding_problems.empty()) {
                    for (const auto &fault : visual.binding_problems)
                        log.push_back("Pack visuals " + id + ": " + visual.target + " " +
                                      visual.kind + " dropped: " + fault.code + ": " +
                                      fault.message);
                    continue;
                }
                if (visual.kind != "model" && visual.kind != "skin" && visual.kind != "cockpit") {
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
                    for (auto &[role, relative] : visual.files) {
                        // read_pack_manifest has established membership in files.
                        const auto path = folder / fs::u8path(relative);
                        const auto bytes = pack.file_bytes.at(relative);
                        relative = mech3::content_io::utf8(path);
                        files->files.emplace(relative, bytes);
                    }
                    guard.verify();
                    result.push_back({id, std::move(visual), files});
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
