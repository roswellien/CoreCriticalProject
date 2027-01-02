#include "upgrades/mods/mech_donor_export.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <nlohmann-json/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

#include "crt/msvc_string.h"
#include "gamez/zclass/cls_mechlib_json.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsiscript/si_script_json.h"
#include "gamez/zutil/zutl_zar.h"
#include "mech3/mech_names.h"
#include "mech3/patch_import.h"
#include "mech3/patch12.h"
#include "platform/sha256.hpp"
#include "upgrades/mods/content_io.h"
#include "upgrades/mods/mech_stock_shares.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr int kMaxBankMembers = 4096;
constexpr size_t kMaxMemberBytes = 64 * 1024 * 1024;
constexpr size_t kMaxTotalDecodedBytes = 128 * 1024 * 1024;
constexpr size_t kMaxTotalOutputBytes = 128 * 1024 * 1024;
constexpr int kMaxDepth = 64;
constexpr int kDeadlineSeconds = 120;
constexpr uint64_t kSchemaMaxFileBytes = 536870912ull;
constexpr uint64_t kSchemaMaxArchiveBytes = 9007199254740991ull;
constexpr uint32_t kMechLibVersion = 27;
constexpr uint32_t kMechLibFormat = 1;
thread_local mech_donor_export_detail::WriteFileHook g_write_file_hook = nullptr;
std::string text_hash(const std::string &text) {
    return sha256_hex(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

constexpr const char *kGaits[6] = {"stand", "step", "walk", "trot", "run", "limp"};

void require(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct Deadline {
    std::chrono::steady_clock::time_point limit =
        std::chrono::steady_clock::now() + std::chrono::seconds(kDeadlineSeconds);
    void check() const {
        if (std::chrono::steady_clock::now() > limit)
            throw std::runtime_error("donor export exceeded the 120-second deadline");
    }
};

struct ByteBudget {
    size_t decoded_bytes = 0;
    size_t output_bytes = 0;

    void take_decoded(size_t bytes) {
        require(bytes <= kMaxTotalDecodedBytes - decoded_bytes,
                "donor export exceeds the 128 MiB total decoded byte limit");
        decoded_bytes += bytes;
    }

    void take_output(size_t bytes) {
        require(bytes <= kMaxTotalOutputBytes - output_bytes,
                "donor export exceeds the 128 MiB total output byte limit");
        output_bytes += bytes;
    }
};

bool is_valid_model_id(const std::string &name) {
    if (name.empty() || name.size() > 15 || name == "soil" || name == "icon")
        return false;
    if (name[0] < 'a' || name[0] > 'z')
        return false;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok)
            return false;
    }
    return true;
}

bool is_valid_stable_id(const std::string &id) {
    if (id.empty() || id.size() > 128)
        return false;
    const auto first_ok = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    if (!first_ok(id[0]))
        return false;
    for (char c : id) {
        if (!first_ok(c) && c != '.' && c != '-')
            return false;
    }
    return true;
}

bool is_valid_relative_path(const std::string &path) {
    if (path.empty() || path.size() > 1024)
        return false;
    if (path.front() == '/' || path.back() == '/')
        return false;
    if (path.find("//") != std::string::npos)
        return false;
    for (unsigned char c : path) {
        if (c == '\\' || c == ':' || c < 0x20)
            return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const size_t len = (slash == std::string::npos ? path.size() : slash) - start;
        if ((len == 1 && path[start] == '.') ||
            (len == 2 && path[start] == '.' && path[start + 1] == '.'))
            return false;
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return true;
}

// Reject unsafe paths (`..`, UNC/device prefixes, control chars, non-drive `:`)
// BEFORE any normalization, then check every path component for links/reparse.
void reject_linked_path_and_ancestors(const fs::path &path, const char *label) {
    require(!path.empty(), std::string(label) + " path is empty");
    std::string raw_utf8;
    require(content_io::utf8(path, &raw_utf8) && !raw_utf8.empty(),
            std::string(label) + " path cannot be represented as UTF-8");
    for (unsigned char c : raw_utf8) {
        require(c >= 0x20, std::string(label) + " path contains control characters");
    }
    const auto &native = path.native();
    const bool unc_or_device =
        (raw_utf8.size() >= 2 && raw_utf8[0] == '/' && raw_utf8[1] == '/') ||
        (native.size() >= 2 && (native[0] == '/' || native[0] == '\\') &&
         (native[1] == '/' || native[1] == '\\'));
    require(!unc_or_device, std::string(label) + " must not be a UNC or device path");

    // Check raw slash-delimited segments for `..` before any normalization.
    size_t seg_start = 0;
    while (seg_start <= raw_utf8.size()) {
        const size_t slash = raw_utf8.find('/', seg_start);
        const size_t seg_len =
            (slash == std::string::npos ? raw_utf8.size() : slash) - seg_start;
        require(!(seg_len == 2 && raw_utf8[seg_start] == '.' && raw_utf8[seg_start + 1] == '.'),
                std::string(label) + " must not contain '..' path components");
        if (slash == std::string::npos)
            break;
        seg_start = slash + 1;
    }

    const fs::path root_name = path.root_name();
#if defined(_WIN32)
    if (path.has_root_name()) {
        std::string root_utf8;
        require(content_io::utf8(root_name, &root_utf8) && root_utf8.size() == 2 &&
                    ((root_utf8[0] >= 'A' && root_utf8[0] <= 'Z') ||
                     (root_utf8[0] >= 'a' && root_utf8[0] <= 'z')) &&
                    root_utf8[1] == ':' && path.has_root_directory(),
                std::string(label) + " has an unsupported drive or device prefix");
    }
#endif
    bool first_part = true;
    for (const auto &part : path) {
        require(part != "..", std::string(label) + " must not contain '..' path components");
        std::string part_utf8;
        require(content_io::utf8(part, &part_utf8),
                std::string(label) + " path component cannot be represented as UTF-8");
        const bool is_drive_root =
#if defined(_WIN32)
            first_part && path.has_root_name() && part == root_name;
#else
            false;
#endif
        if (!is_drive_root) {
            require(part_utf8.find(':') == std::string::npos,
                    std::string(label) + " must not contain stream or alias ':' components");
        }
        first_part = false;
    }

    auto check_components = [&](const fs::path &target, fs::path prefix) {
        const fs::path target_root_name = prefix.empty() ? target.root_name() : prefix.root_name();
        const fs::path target_root_path = prefix.empty() ? target.root_path() : prefix.root_path();
        fs::path current = std::move(prefix);
        for (const auto &part : target) {
            if (part.empty() || part == ".")
                continue;
            current /= part;
            if (current == target_root_name || current == target_root_path)
                continue;
            if (content_io::is_link(current))
                throw std::runtime_error(std::string(label) + " or an ancestor is a link");
        }
    };
    if (!path.is_absolute()) {
        std::error_code cwd_ec;
        const fs::path cwd = fs::current_path(cwd_ec);
        require(!cwd_ec, std::string(label) + ": cannot read current working directory");
        check_components(cwd, {});
        check_components(path, cwd);
    } else {
        check_components(path, {});
    }
}

fs::path strip_trailing_separators(fs::path path) {
    while (!path.empty() && path.filename().empty() && path != path.root_path())
        path = path.parent_path();
    return path;
}

std::string normalize_component_for_compare(const fs::path &part) {
    std::string text;
    require(content_io::utf8(part, &text), "path component cannot be represented as UTF-8");
#if defined(_WIN32)
    return content_io::lower(std::move(text));
#else
    return text;
#endif
}

// Resolve `output` against its nearest existing canonical ancestor so we can
// reliably check whether `output` equals or sits inside `stock_canonical`.
fs::path resolve_nonexistent_path(const fs::path &path) {
    const fs::path normalized = strip_trailing_separators(fs::absolute(path).lexically_normal());
    std::vector<fs::path> missing_tail;
    fs::path cursor = normalized;
    std::error_code ec;
    while (!cursor.empty() && cursor != cursor.root_path() && !fs::exists(cursor, ec)) {
        missing_tail.push_back(cursor.filename());
        cursor = cursor.parent_path();
    }
    fs::path resolved = fs::weakly_canonical(cursor, ec);
    require(!ec, "cannot resolve output ancestor path");
    for (auto it = missing_tail.rbegin(); it != missing_tail.rend(); ++it)
        resolved /= *it;
    return resolved.lexically_normal();
}

bool is_same_or_within(const fs::path &candidate, const fs::path &base) {
    std::vector<std::string> base_parts;
    std::vector<std::string> cand_parts;
    for (const auto &part : base.lexically_normal())
        if (!part.empty() && part != ".")
            base_parts.push_back(normalize_component_for_compare(part));
    for (const auto &part : candidate.lexically_normal())
        if (!part.empty() && part != ".")
            cand_parts.push_back(normalize_component_for_compare(part));
    if (cand_parts.size() < base_parts.size())
        return false;
    for (size_t i = 0; i < base_parts.size(); ++i) {
        if (cand_parts[i] != base_parts[i])
            return false;
    }
    return true;
}

struct FileDigest {
    std::string sha256;
    uint64_t bytes = 0;
};

FileDigest hash_file_streaming(const fs::path &path, const Deadline &deadline, uint64_t max_bytes) {
    std::ifstream file(path, std::ios::binary);
    require(file.is_open(), "cannot open file for hashing");
    platform::integrity::Sha256 hasher;
    std::array<char, 64 * 1024> buffer;
    uint64_t total = 0;
    while (file) {
        deadline.check();
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = file.gcount();
        if (got > 0) {
            const uint64_t chunk = static_cast<uint64_t>(got);
            require(chunk <= max_bytes - total, "file exceeds maximum allowed byte size");
            hasher.update(buffer.data(), static_cast<size_t>(chunk));
            total += chunk;
        }
    }
    require(!file.bad() && (file.eof() || !file.fail()), "read error while hashing file");
    return {hasher.hex(), total};
}

// Tracks only files and directories created by this export and removes them
// in reverse order on failure. Pre-existing directories are never removed.
class OutputRollback {
  public:
    ~OutputRollback() {
        if (committed_)
            return;
        std::error_code ec;
        for (auto it = created_files_.rbegin(); it != created_files_.rend(); ++it)
            fs::remove(*it, ec);
        for (auto it = created_dirs_.rbegin(); it != created_dirs_.rend(); ++it)
            fs::remove(*it, ec);
    }

    void create_new_tree(const fs::path &dir) {
        const fs::path normalized =
            strip_trailing_separators(fs::absolute(dir).lexically_normal());
        std::vector<fs::path> to_create;
        fs::path cursor = normalized;
        std::error_code ec;
        while (!cursor.empty() && cursor != cursor.root_path()) {
            const fs::file_status st = fs::symlink_status(cursor, ec);
            if (!ec && st.type() != fs::file_type::not_found) {
                require(!content_io::is_link(cursor) && fs::is_directory(st),
                        "output ancestor is not a regular directory");
                break;
            }
            to_create.push_back(cursor);
            cursor = cursor.parent_path();
        }
        require(!to_create.empty(), "output directory already exists");
        for (auto it = to_create.rbegin(); it != to_create.rend(); ++it) {
            const bool created = fs::create_directory(*it, ec);
            require(created && !ec, "cannot create output directory");
            created_dirs_.push_back(*it);
        }
    }

    void write_new_file(const fs::path &path, const std::string &bytes) {
        if (g_write_file_hook)
            g_write_file_hook(path);
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(path, ec);
        require(!content_io::is_link(path) && st.type() == fs::file_type::not_found,
                "output file already exists");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        require(out.is_open(), "cannot create output file");
        created_files_.push_back(path);
        if (!bytes.empty())
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        require(out.good(), "failed writing output file");
    }

    void commit() { committed_ = true; }

  private:
    std::vector<fs::path> created_dirs_;
    std::vector<fs::path> created_files_;
    bool committed_ = false;
};

struct StockArchiveInfo {
    fs::path host_path;
    std::string relative_path;
    FileDigest container_digest;
};

StockArchiveInfo locate_stock_archive(const fs::path &stock_canonical, const char *logical,
                                      const Deadline &deadline) {
    deadline.check();
    const std::string resolved_utf8 = stock_file(logical);
    require(!resolved_utf8.empty(), std::string("missing stock archive: ") + logical);
    const fs::path host_path = fs::u8path(resolved_utf8);
    reject_linked_path_and_ancestors(host_path, logical);
    std::error_code ec;
    require(fs::is_regular_file(host_path, ec) && !ec,
            std::string("stock archive is not a regular file: ") + logical);
    const fs::path canonical_file = fs::weakly_canonical(host_path, ec);
    require(!ec && is_same_or_within(canonical_file, stock_canonical),
            std::string("stock archive escapes stock root: ") + logical);
    const fs::path rel = fs::relative(canonical_file, stock_canonical, ec);
    require(!ec, std::string("cannot compute relative path for stock archive: ") + logical);
    std::string rel_utf8;
    require(content_io::utf8(rel, &rel_utf8) && is_valid_relative_path(rel_utf8),
            std::string("invalid relative path for stock archive: ") + logical);
    FileDigest digest = hash_file_streaming(canonical_file, deadline, kSchemaMaxArchiveBytes);
    return {canonical_file, std::move(rel_utf8), std::move(digest)};
}

class ValidatedArchive {
  public:
    ValidatedArchive(const fs::path &host_path, const std::string &label) : label_(label) {
        zutl_zar::init(archive_);
        struct FailureCleanup {
            zutl_zar::Archive &archive;
            bool committed = false;
            ~FailureCleanup() { if (!committed) zutl_zar::destroy(archive); }
        } cleanup{archive_};
        std::ifstream footer(host_path, std::ios::binary | std::ios::ate);
        require(footer && footer.tellg() >= 8, label_ + ": missing archive footer");
        footer.seekg(-8, std::ios::end);
        uint32_t version = 0, count = 0;
        footer.read(reinterpret_cast<char *>(&version), 4);
        footer.read(reinterpret_cast<char *>(&count), 4);
        require(footer && version == 1 && count <= kMaxBankMembers,
                label_ + ": archive footer version/member count limit");
        std::string utf8_path;
        require(content_io::utf8(host_path, &utf8_path), label_ + ": unrepresentable archive path");
        require(zutl_zar::open_resolved(archive_, utf8_path),
                label_ + ": invalid or unreadable ZBD archive (expected version 1)");
        require(archive_.count >= 0 && archive_.count <= kMaxBankMembers,
                label_ + ": archive member count exceeds 4096 limit");
        const int64_t end = zutl_zar::data_end(archive_);
        for (int i = 0; i < archive_.count; ++i) {
            const zutl_zar::Entry &entry = archive_.entries[i];
            const void *nul = std::memchr(entry.name, '\0', sizeof(entry.name));
            require(nul != nullptr && nul != entry.name, label_ + ": invalid archive member name");
            const int64_t start = static_cast<int64_t>(entry.start);
            const int64_t length = static_cast<int64_t>(entry.length);
            require(start >= 0 && length >= 0 && start <= end && length <= end - start,
                    label_ + ": archive member bounds exceed archive data");
        }
        cleanup.committed = true;
    }

    ~ValidatedArchive() { zutl_zar::destroy(archive_); }
    ValidatedArchive(const ValidatedArchive &) = delete;
    ValidatedArchive &operator=(const ValidatedArchive &) = delete;

    std::vector<uint8_t> read_unique_member(const std::string &member_name, ByteBudget &budget,
                                            const Deadline &deadline, std::string *sha256_out) {
        deadline.check();
        int match = -1;
        for (int i = 0; i < archive_.count; ++i) {
            if (crt::msvc_stricmp(member_name.c_str(), archive_.entries[i].name) == 0) {
                require(match < 0, label_ + ": ambiguous duplicate member: " + member_name);
                match = i;
            }
        }
        require(match >= 0, label_ + ": missing required member: " + member_name);
        const uint32_t length = archive_.entries[match].length;
        require(length <= kMaxMemberBytes,
                label_ + ": member exceeds 64 MiB limit: " + member_name);
        budget.take_decoded(length);
        std::vector<uint8_t> bytes(length);
        if (length > 0) {
            uint32_t size_in_out = length;
            const uint32_t status = zutl_zar::read(archive_, match, bytes.data(), &size_in_out);
            require(status == 0 && size_in_out == length,
                    label_ + ": failed reading member: " + member_name);
        }
        if (sha256_out)
            *sha256_out = sha256_hex(bytes.data(), bytes.size());
        return bytes;
    }

  private:
    std::string label_;
    zutl_zar::Archive archive_{};
};

// Bounded binary zrdr reader operating strictly within one verified member
// buffer. Avoids mutating global zrdr::state() or relying on lenient/unbounded
// legacy reads while producing a native zrdr::Node tree for zrdr::to_json.
struct ZrdrGuard {
    zrdr::Node *root = nullptr;
    ZrdrGuard() = default;
    ZrdrGuard(const ZrdrGuard &) = delete;
    ZrdrGuard &operator=(const ZrdrGuard &) = delete;
    ZrdrGuard(ZrdrGuard &&other) noexcept : root(std::exchange(other.root, nullptr)) {}
    ~ZrdrGuard() { zrdr::free_node(root); }
};

void parse_zrdr_node(const uint8_t *bytes, size_t size, size_t &cursor, int depth,
                     const Deadline &deadline, zrdr::Node *out) {
    require(depth < kMaxDepth, "definition tree nesting exceeds 64");
    require(4 <= size - cursor, "truncated definition node");
    int32_t type = 0;
    std::memcpy(&type, bytes + cursor, 4);
    cursor += 4;
    switch (type) {
    case zrdr::Int: {
        require(4 <= size - cursor, "truncated definition integer");
        int32_t value = 0;
        std::memcpy(&value, bytes + cursor, 4);
        cursor += 4;
        out->type = zrdr::Int;
        out->i = value;
        return;
    }
    case zrdr::Float: {
        require(4 <= size - cursor, "truncated definition float");
        float value = 0.0f;
        std::memcpy(&value, bytes + cursor, 4);
        cursor += 4;
        require(std::isfinite(value), "nonfinite float in definition");
        out->type = zrdr::Float;
        out->f = value;
        return;
    }
    case zrdr::String: {
        require(4 <= size - cursor, "truncated definition string length");
        uint32_t length = 0;
        std::memcpy(&length, bytes + cursor, 4);
        cursor += 4;
        require(length <= size - cursor, "truncated definition string bytes");
        require(std::memchr(bytes + cursor, '\0', length) == nullptr,
                "embedded NUL in definition string");
        char *copy = static_cast<char *>(std::malloc(static_cast<size_t>(length) + 1));
        require(copy != nullptr, "out of memory reading definition string");
        if (length > 0)
            std::memcpy(copy, bytes + cursor, length);
        copy[length] = '\0';
        cursor += length;
        out->type = zrdr::String;
        out->s = copy;
        return;
    }
    case zrdr::List: {
        deadline.check();
        require(4 <= size - cursor, "truncated definition list count");
        int32_t count = 0;
        std::memcpy(&count, bytes + cursor, 4);
        cursor += 4;
        require(count >= 1, "invalid definition list count");
        // Every child node is at least 8 bytes on disk (4-byte type + 4-byte payload).
        require(static_cast<size_t>(count - 1) <= (size - cursor) / 8,
                "definition list count exceeds remaining member bytes");
        out->type = zrdr::List;
        out->list = zrdr::alloc_list(count);
        out->list[0].type = zrdr::Int;
        out->list[0].i = count;
        for (int32_t i = 1; i < count; ++i) {
            out->list[i].type = zrdr::Int;
            out->list[i].i = 0;
        }
        for (int32_t i = 1; i < count; ++i)
            parse_zrdr_node(bytes, size, cursor, depth + 1, deadline, &out->list[i]);
        return;
    }
    default:
        throw std::runtime_error("unsupported definition node type");
    }
}

ZrdrGuard parse_definition_member(const std::vector<uint8_t> &bytes, const Deadline &deadline) {
    ZrdrGuard guard;
    guard.root = zrdr::new_nodes(zrdr::Int, 1);
    guard.root->i = 0;
    size_t cursor = 0;
    parse_zrdr_node(bytes.data(), bytes.size(), cursor, 0, deadline, guard.root);
    require(guard.root->type == zrdr::List, "definition root is not a list");
    require(cursor == bytes.size(), "trailing bytes after definition root");
    return guard;
}

uint32_t read_u32_exact(const std::vector<uint8_t> &bytes, const char *label) {
    require(bytes.size() == 4, std::string(label) + ": expected 4 bytes");
    uint32_t value = 0;
    std::memcpy(&value, bytes.data(), 4);
    return value;
}

Json make_file_record(const std::string &path, const std::string &sha256, uint64_t bytes) {
    require(is_valid_relative_path(path), "invalid relative path: " + path);
    require(bytes <= kSchemaMaxFileBytes, "file exceeds schema byte limit: " + path);
    return {{"path", path}, {"sha256", sha256}, {"bytes", bytes}};
}

Json make_archive_record(const std::string &path, const std::string &sha256, uint64_t bytes) {
    require(is_valid_relative_path(path), "invalid relative archive path: " + path);
    require(bytes <= kSchemaMaxArchiveBytes, "archive exceeds schema byte limit: " + path);
    return {{"path", path}, {"sha256", sha256}, {"bytes", bytes}};
}

Json make_member_record(const std::string &path, const std::string &sha256, uint64_t bytes,
                        const std::string &container) {
    require(is_valid_relative_path(path), "invalid relative member path: " + path);
    require(is_valid_stable_id(container), "invalid container id: " + container);
    require(bytes <= kSchemaMaxFileBytes, "member exceeds schema byte limit: " + path);
    return {{"path", path}, {"sha256", sha256}, {"bytes", bytes}, {"container", container}};
}

} // namespace

std::string export_mech_donor(const std::string &roster, const std::filesystem::path &stock,
                              const std::filesystem::path &output,
                              const std::filesystem::path &runtime) {
    const Deadline deadline;
    patch12::FileVersionScope version_scope;
    ByteBudget budget;

    // Only built-in stock roster models are admitted for donor snapshots.
    const int32_t roster_index = mech_index(roster.c_str());
    require(roster_index >= 0 && roster_index < kBuiltinMechs && roster == mech_name(roster_index),
            "only built-in stock roster models are allowed: " + roster);
    const std::string model = mech_model_name(roster_index);
    require(is_valid_model_id(model), "invalid built-in donor model name: " + model);

    require(!stock.empty() && !output.empty() && !runtime.empty(),
            "stock, output, and runtime paths are required");
    reject_linked_path_and_ancestors(stock, "stock root");
    reject_linked_path_and_ancestors(runtime, "runtime executable");
    reject_linked_path_and_ancestors(output, "output directory");

    const fs::path clean_output = strip_trailing_separators(output);
    std::error_code ec;
    require(fs::is_directory(stock, ec) && !ec, "stock path is not an existing directory");
    require(fs::is_regular_file(runtime, ec) && !ec, "runtime path is not a regular file");
    const fs::file_status output_status = fs::symlink_status(clean_output, ec);
    require(!content_io::is_link(clean_output) && output_status.type() == fs::file_type::not_found,
            "output directory already exists");

    const fs::path stock_canonical = fs::weakly_canonical(stock, ec);
    require(!ec, "cannot resolve stock directory");
    const fs::path output_resolved = resolve_nonexistent_path(clean_output);
    require(!is_same_or_within(output_resolved, stock_canonical),
            "output directory must not be inside stock directory");

    std::string runtime_filename;
    require(content_io::utf8(runtime.filename(), &runtime_filename) &&
                is_valid_relative_path(runtime_filename),
            "runtime executable filename is not a valid relative path");
    const FileDigest runtime_digest = hash_file_streaming(runtime, deadline, kSchemaMaxFileBytes);

    std::string stock_utf8;
    require(content_io::utf8(stock_canonical, &stock_utf8),
            "stock directory path cannot be represented as UTF-8");

    StockArchiveInfo reader_archive;
    StockArchiveInfo mechlib_archive;
    StockArchiveInfo motion_archive;
    {
        StockReadScope scope({stock_utf8});
        reader_archive = locate_stock_archive(stock_canonical, "zbd/reader.zbd", deadline);
        mechlib_archive = locate_stock_archive(stock_canonical, "zbd/mechlib.zbd", deadline);
        motion_archive = locate_stock_archive(stock_canonical, "zbd/motion.zbd", deadline);
    }

    // 1. Read and serialize dfn_<roster>.zrd from reader.zbd.
    const std::string dfn_member_name = "dfn_" + roster + ".zrd";
    std::string dfn_member_sha256;
    std::vector<uint8_t> dfn_bytes;
    {
        ValidatedArchive reader(reader_archive.host_path, "reader.zbd");
        dfn_bytes = reader.read_unique_member(dfn_member_name, budget, deadline, &dfn_member_sha256);
    }
    ZrdrGuard dfn_tree = parse_definition_member(dfn_bytes, deadline);
    {
        StockReadScope scope({stock_utf8});
        patch12::on_load("zbd/reader.zbd", dfn_member_name.c_str(), dfn_tree.root);
    }
    std::string definition_json;
    require(zrdr::to_json(*dfn_tree.root, &definition_json),
            "definition contains nonfinite or unsupported values");
    require(definition_json.size() <= kMaxMemberBytes, "definition JSON exceeds 64 MiB limit");
    budget.take_decoded(definition_json.size());

    // Resolve gait overrides from animations/motion/<gait>/anim or default <model>_<gait>.
    zrdr::Node *animations_node = zrdr::find(dfn_tree.root, "animations");
    zrdr::Node *motion_node = zrdr::find(animations_node, "motion");
    std::array<std::string, 6> resolved_motions;
    for (size_t i = 0; i < 6; ++i) {
        const char *gait = kGaits[i];
        zrdr::Node *gait_node = zrdr::find(motion_node, gait);
        const char *override_anim = zrdr::get_string(gait_node, "anim");
        const std::string resolved =
            override_anim ? std::string(override_anim) : (model + "_" + gait);
        require(!resolved.empty() && resolved.size() <= 63 && is_valid_relative_path(resolved) &&
                    resolved.find('/') == std::string::npos,
                std::string("invalid resolved gait motion name for ") + gait + ": " + resolved);
        resolved_motions[i] = resolved;
    }

    // 2. Read and serialize mech_<model>.flt and mech_<model>_1.flt from mechlib.zbd.
    const std::string ctrl0_member_name = "mech_" + model + ".flt";
    const std::string ctrl1_member_name = "mech_" + model + "_1.flt";
    std::string ctrl0_member_sha256;
    std::string ctrl1_member_sha256;
    std::vector<uint8_t> ctrl0_bytes;
    std::vector<uint8_t> ctrl1_bytes;
    {
        ValidatedArchive mechlib(mechlib_archive.host_path, "mechlib.zbd");
        const auto version_bytes = mechlib.read_unique_member("version", budget, deadline, nullptr);
        const auto format_bytes = mechlib.read_unique_member("format", budget, deadline, nullptr);
        require(read_u32_exact(version_bytes, "mechlib.zbd version") == kMechLibVersion &&
                    read_u32_exact(format_bytes, "mechlib.zbd format") == kMechLibFormat,
                "mechlib.zbd has unsupported version or format (expected version 27, format 1)");
        ctrl0_bytes =
            mechlib.read_unique_member(ctrl0_member_name, budget, deadline, &ctrl0_member_sha256);
        ctrl1_bytes =
            mechlib.read_unique_member(ctrl1_member_name, budget, deadline, &ctrl1_member_sha256);
    }

    std::string ctrl0_json;
    std::string ctrl1_json;
    std::string why;
    require(zcls::mechlib_model_to_json(ctrl0_bytes.data(), ctrl0_bytes.size(), &ctrl0_json, &why),
            ctrl0_member_name + ": " + why);
    require(ctrl0_json.size() <= kMaxMemberBytes, "controller-0 JSON exceeds 64 MiB limit");
    budget.take_decoded(ctrl0_json.size());
    require(zcls::mechlib_model_to_json(ctrl1_bytes.data(), ctrl1_bytes.size(), &ctrl1_json, &why),
            ctrl1_member_name + ": " + why);
    require(ctrl1_json.size() <= kMaxMemberBytes, "controller-1 JSON exceeds 64 MiB limit");
    budget.take_decoded(ctrl1_json.size());
    // Collect DFN-declared firepoints (case-insensitive match) alongside the
    // firepoint* naming fallback so non-prefix and mixed-case emitters survive.
    std::set<std::string> declared_firepoints;
    if (zrdr::Node *firepoints = zrdr::find(dfn_tree.root, "firepoints");
        firepoints && firepoints->type == zrdr::List && firepoints->list) {
        for (int32_t i = 1; i + 1 < firepoints->list[0].i; i += 2) {
            if (firepoints->list[i].type == zrdr::String && firepoints->list[i].s &&
                firepoints->list[i].s[0] != '\0') {
                declared_firepoints.insert(content_io::lower(firepoints->list[i].s));
            }
        }
    }

    // The native node records keep their named row-vector Mat34 fields. The
    // versioned basis applies to the column-vector reference matrices fitted
    // later by the authoring tools; decoding does not invent fitted references.
    const auto version_controller = [&](const std::string &text, int lod) {
        auto doc = Json::parse(text);
        doc["version"] = 1;
        doc["lod"] = lod;
        doc["basis"] = {{"forward", "-Z"}, {"up", "+Y"}, {"storage", "row-major"},
                        {"vectors", "column"}, {"units", 1}};
        doc["controls"] = Json::array();
        doc["emitters"] = Json::array();
        doc["references"] = Json::object();
        const std::vector<std::string> controls = {"hip", "torso", "head", "larm", "rarm", "lhand", "rhand",
                                                   "lthigh", "rthigh", "lcalf", "rcalf", "lfoot", "rfoot"};
        for (const auto &node : doc.at("nodes")) {
            const std::string name = node.at("name");
            if (std::find(controls.begin(), controls.end(), name) != controls.end()) doc["controls"].push_back(name);
            const std::string lower_name = content_io::lower(name);
            if (declared_firepoints.count(lower_name) != 0 || lower_name.rfind("firepoint", 0) == 0)
                doc["emitters"].push_back(name);
        }
        const auto result = doc.dump();
        require(result.size() <= kMaxMemberBytes, "versioned controller JSON byte limit");
        return result;
    };
    ctrl0_json = version_controller(ctrl0_json, 0);
    ctrl1_json = version_controller(ctrl1_json, 1);

    // 3. Read and serialize resolved gait motions from motion.zbd.
    struct DecodedMotion {
        std::string member_sha256;
        uint64_t member_bytes = 0;
        std::string json;
    };
    std::map<std::string, DecodedMotion> decoded_motions;
    {
        ValidatedArchive motions(motion_archive.host_path, "motion.zbd");
        for (const std::string &motion_name : resolved_motions) {
            const std::string key = content_io::lower(motion_name);
            if (decoded_motions.count(key) != 0)
                continue;
            std::string member_sha256;
            const auto member_bytes =
                motions.read_unique_member(motion_name, budget, deadline, &member_sha256);
            std::string motion_json;
            require(zsis::motion_to_json(member_bytes.data(), member_bytes.size(), &motion_json),
                    "motion.zbd: failed decoding motion member: " + motion_name);
            require(motion_json.size() <= kMaxMemberBytes,
                    "motion JSON exceeds 64 MiB limit: " + motion_name);
            budget.take_decoded(motion_json.size());
            decoded_motions.emplace(
                key, DecodedMotion{std::move(member_sha256), member_bytes.size(),
                                   std::move(motion_json)});
        }
    }

    // Bind member decoding to the containers actually hashed, even if another
    // process changes an installation or runtime during this synchronous read.
    for (const auto *archive : {&reader_archive, &mechlib_archive, &motion_archive}) {
        const auto current = hash_file_streaming(archive->host_path, deadline, kSchemaMaxArchiveBytes);
        require(current.sha256 == archive->container_digest.sha256 && current.bytes == archive->container_digest.bytes,
                "stock archive changed during donor export");
    }
    const auto current_runtime = hash_file_streaming(runtime, deadline, kSchemaMaxFileBytes);
    require(current_runtime.sha256 == runtime_digest.sha256 && current_runtime.bytes == runtime_digest.bytes,
            "runtime changed during donor export");

    // Reserve output budget before creating any files on disk.
    budget.take_output(definition_json.size());
    budget.take_output(ctrl0_json.size());
    budget.take_output(ctrl1_json.size());
    for (size_t i = 0; i < 6; ++i)
        budget.take_output(decoded_motions.at(content_io::lower(resolved_motions[i])).json.size());

    // 4. Write snapshot outputs into the new directory with rollback on failure.
    OutputRollback rollback;
    rollback.create_new_tree(clean_output);
    rollback.create_new_tree(clean_output / "motions");

    rollback.write_new_file(clean_output / "definition.json", definition_json);
    rollback.write_new_file(clean_output / "controller-0.json", ctrl0_json);
    rollback.write_new_file(clean_output / "controller-1.json", ctrl1_json);

    Json motions_summary = Json::object();
    Json members_summary = Json::object();
    members_summary["definition"] =
        make_member_record(dfn_member_name, dfn_member_sha256, dfn_bytes.size(), "reader");
    members_summary["controller_0"] =
        make_member_record(ctrl0_member_name, ctrl0_member_sha256, ctrl0_bytes.size(), "mechlib");
    members_summary["controller_1"] =
        make_member_record(ctrl1_member_name, ctrl1_member_sha256, ctrl1_bytes.size(), "mechlib");

    for (size_t i = 0; i < 6; ++i) {
        const std::string gait = kGaits[i];
        const std::string &motion_name = resolved_motions[i];
        const auto &decoded = decoded_motions.at(content_io::lower(motion_name));
        const std::string rel_out = "motions/" + gait + ".json";
        rollback.write_new_file(clean_output / "motions" / (gait + ".json"), decoded.json);
        motions_summary[gait] = make_file_record(
            rel_out, text_hash(decoded.json), decoded.json.size());
        members_summary["motion_" + gait] =
            make_member_record(motion_name, decoded.member_sha256, decoded.member_bytes, "motion");
    }

    const std::string run_seed = roster + "|" + reader_archive.container_digest.sha256 + "|" +
                                 mechlib_archive.container_digest.sha256 + "|" +
                                 motion_archive.container_digest.sha256 + "|" +
                                 runtime_digest.sha256;
    const std::string run_id =
        "donor-" + roster + "-" + text_hash(run_seed).substr(0, 16);
    require(is_valid_stable_id(run_id), "invalid generated run identifier");

    const Json archive_records = {
        {"reader", make_archive_record(reader_archive.relative_path,
                                       reader_archive.container_digest.sha256,
                                       reader_archive.container_digest.bytes)},
        {"mechlib", make_archive_record(mechlib_archive.relative_path,
                                        mechlib_archive.container_digest.sha256,
                                        mechlib_archive.container_digest.bytes)},
        {"motion", make_archive_record(motion_archive.relative_path,
                                       motion_archive.container_digest.sha256,
                                       motion_archive.container_digest.bytes)},
    };

    const Json summary = {
        {"version", 1},
        {"run", run_id},
        {"motion_donor", model},
        {"stock_build", "content-hashed"},
        {"runtime", make_file_record(runtime_filename, runtime_digest.sha256, runtime_digest.bytes)},
        {"stock_inputs", archive_records},
        {"containers", archive_records},
        {"members", members_summary},
        {"definition", make_file_record("definition.json",
                                        text_hash(definition_json),
                                        definition_json.size())},
        {"controllers",
         Json::array({
             make_file_record("controller-0.json",
                              text_hash(ctrl0_json), ctrl0_json.size()),
             make_file_record("controller-1.json",
                              text_hash(ctrl1_json), ctrl1_json.size()),
         })},
        {"motions", motions_summary},
    };

    deadline.check();
    rollback.commit();
    return summary.dump();
}

namespace mech_donor_export_detail {
void validate_local_path(const fs::path &path, const char *label) {
    reject_linked_path_and_ancestors(path, label);
}
ScopedWriteHook::ScopedWriteHook(WriteFileHook hook) : previous_(g_write_file_hook) {
    g_write_file_hook = hook;
}
ScopedWriteHook::~ScopedWriteHook() { g_write_file_hook = previous_; }
} // namespace mech_donor_export_detail

} // namespace mech3
