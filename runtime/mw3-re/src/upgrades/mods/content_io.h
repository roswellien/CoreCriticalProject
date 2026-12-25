#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// Report-only filesystem admission. Never use the active code page to display
// a native path, and never allocate from an untrusted file's declared length.
namespace mech3::content_io {
namespace fs = std::filesystem;
constexpr size_t kTextLimit = 1024 * 1024;
constexpr size_t kDirectoryLimit = 65536;
constexpr size_t kSourceTextLimit = 16 * 1024 * 1024;
constexpr size_t kSourceMetadataLimit = 131072;

inline bool pack_id_valid(const std::string &id) {
    return !id.empty() && id.size() <= 40 && id.front() != '_' && id.front() != '-' &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

struct Limit : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct Budget {
    size_t text_bytes = 0, metadata_steps = 0;
    std::map<std::pair<fs::path, std::string>, bool> metadata_results;
    bool cached_queries_only = false;
    size_t remaining_text() const { return kSourceTextLimit - text_bytes; }
    void text(size_t bytes) {
        if (bytes > remaining_text())
            throw Limit("The source exceeds the 16 MiB total text read limit.");
        text_bytes += bytes;
    }
    void metadata() {
        if (metadata_steps == kSourceMetadataLimit)
            throw Limit("The source exceeds the 131072 total metadata step limit.");
        ++metadata_steps;
    }
};

inline bool utf8(const fs::path &path, std::string *out) {
    try {
        const auto bytes = path.generic_u8string();
        out->assign(bytes.begin(), bytes.end());
        return true;
    } catch (const std::exception &) {
        // Distinguish malformed native names without attempting another lossy
        // code-page conversion. The caller must still attach a path problem.
        uint64_t identity = 1469598103934665603ull;
        for (const auto unit : path.native()) {
            identity ^= static_cast<uint64_t>(unit);
            identity *= 1099511628211ull;
        }
        *out = "unrepresentable-path-" + std::to_string(identity);
        return false;
    }
}

inline std::string utf8(const fs::path &path) {
    std::string text;
    utf8(path, &text);
    return text;
}

inline bool is_link(const fs::path &path) {
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
#endif
    std::error_code error;
    return fs::is_symlink(fs::symlink_status(path, error));
}

inline bool runtime_path_supported(const fs::path &path) {
#if defined(_WIN32)
    if (GetACP() != CP_UTF8) {
        BOOL substituted = FALSE;
        const auto &native = path.native();
        const int count =
            WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, native.data(),
                                static_cast<int>(native.size()), nullptr, 0, nullptr, &substituted);
        if (!count || substituted)
            return false;
    }
#endif
    std::string ignored;
    return utf8(path, &ignored);
}

inline bool read_text(const fs::path &path, size_t limit, std::string *text, std::string *why,
                      Budget *budget = nullptr) {
    text->clear();
    std::error_code error;
    if (is_link(path) || !fs::is_regular_file(path, error) || error) {
        *why = "The text file is missing, unreadable, a link or not a regular file.";
        return false;
    }
    const auto bytes = fs::file_size(path, error);
    if (error || bytes > limit) {
        *why = "The text file is unreadable or exceeds " + std::to_string(limit) + " bytes.";
        return false;
    }
    size_t reserved = static_cast<size_t>(bytes);
    if (budget)
        budget->text(reserved);
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        *why = "The text file cannot be opened.";
        return false;
    }
    char buffer[8192];
    while (file) {
        // Read one extra byte to detect a file growing after the size query.
        auto wanted = std::min(sizeof buffer, limit - text->size() + 1);
        if (budget) {
            wanted = std::min(wanted, reserved - text->size() + budget->remaining_text());
            if (!wanted) {
                // A fully reserved file need not be read past its EOF merely to
                // discover EOF. A growing file must not exceed the source quota.
                const auto current = fs::file_size(path, error);
                if (!error && current <= text->size())
                    break;
                throw Limit("The source exceeds the 16 MiB total text read limit.");
            }
        }
        file.read(buffer, static_cast<std::streamsize>(wanted));
        text->append(buffer, static_cast<size_t>(file.gcount()));
        if (budget && text->size() > reserved) {
            budget->text(text->size() - reserved);
            reserved = text->size();
        }
        if (text->size() > limit) {
            text->clear();
            *why = "The text file exceeds " + std::to_string(limit) + " bytes.";
            return false;
        }
    }
    if (file.bad()) {
        text->clear();
        *why = "The text file cannot be read.";
        return false;
    }
    return true;
}

inline std::string lower(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return text;
}

// Like the runtime's case-insensitive lookup, but every fallback enumeration
// has a ceiling and refuses links. No payload contents are opened. True, with
// the path as the disk spells it, when something of any kind is there.
inline bool metadata_path(const fs::path &root, const std::string &relative, Budget *budget,
                          fs::path *found_path) {
    fs::path at = root;
    if (is_link(at))
        throw std::runtime_error("A content root is a link.");
    for (const auto &part : fs::u8path(relative)) {
        if (budget)
            budget->metadata();
        if (part == ".." || part == "." || part.has_root_path())
            return false;
        fs::path next = at / part;
        std::error_code error;
        if (!fs::exists(next, error)) {
            bool found = false;
            size_t count = 0;
            for (fs::directory_iterator it(at, error), end; !error && it != end;
                 it.increment(error)) {
                if (budget)
                    budget->metadata();
                if (++count > kDirectoryLimit)
                    throw std::runtime_error("A content directory exceeds the entry limit.");
                std::string name;
                if (!utf8(it->path().filename(), &name))
                    throw std::runtime_error("A content path cannot be represented.");
                if (lower(name) == lower(utf8(part))) {
                    next = it->path();
                    found = true;
                    break;
                }
            }
            if (!found)
                return false;
        }
        if (is_link(next))
            throw std::runtime_error("A content path is a link.");
        at = next;
    }
    *found_path = at;
    return true;
}

// Whether a regular file is there. The budget remembers each answer.
inline bool metadata_file(const fs::path &root, const std::string &relative,
                          Budget *budget = nullptr) {
    const auto key = std::make_pair(root, relative);
    if (budget) {
        if (!budget->cached_queries_only)
            budget->metadata();
        const auto known = budget->metadata_results.find(key);
        if (known != budget->metadata_results.end())
            return known->second;
        if (budget->cached_queries_only)
            throw std::runtime_error("A target lookup was not in its bounded metadata plan.");
    }
    fs::path at;
    std::error_code error;
    const bool found = metadata_path(root, relative, budget, &at) &&
                       fs::is_regular_file(at, error) && !error;
    if (budget)
        budget->metadata_results.emplace(key, found);
    return found;
}
} // namespace mech3::content_io
