#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "gamez/zutil/zutl_json.h"

// Contracts 1 and 4, both version 1.1: shared by discovery and the content
// report. This reader checks metadata and optionally hashes files; it never decodes assets,
// mounts a payload or writes to the pack. Problems never contain machine paths.
namespace mech3 {
namespace content_io {
struct Budget;
}

struct ContentProblem {
    std::string code, severity, message;
    std::string file;
    int line = 0;
};

struct PackDependency {
    std::string id, min_version;
    bool optional = false;
};

struct PackVisual {
    std::string target, kind, name;
    int lod = -1;
    bool needs_gameplay = false;
    std::map<std::string, std::string> files;
    zutl_json::Value options;
    // Original array position, including earlier rejected bindings, for report labels.
    size_t manifest_index = 0;
};

struct PackManifest {
    std::string id, name, version, gameplay_root;
    // Contract 2's installed classification: false only when there is no
    // pack.json or the manifest explicitly declares schema 1 or 2. A broken
    // schema 3 manifest keeps true, so its own problems are reported and it is
    // not also reported as pack-visuals-unknown.
    bool installed = true;
    // Validated declared sizes let payload consumers avoid another path-based stat.
    std::map<std::string, std::uint64_t> file_bytes;
    std::map<std::string, std::string> file_formats;
    std::vector<PackDependency> dependencies;
    std::vector<PackVisual> visuals;
    std::vector<ContentProblem> problems;
    bool usable() const { return problems.empty(); }
};

bool pack_relative_path_valid(const std::string &path);

// Contract 4: registration and the selected report describe the same fallback.
std::string skin_lod_fallback_message(const std::string &model,
                                      int missing_lod, const std::string &pack);

// Count directories as well as files, so empty directory trees cannot evade the
// walk bound. Callers can request a stricter limit, never a larger one.
constexpr size_t kPackDirectoryEntryLimit = 65536;
struct PackManifestReadOptions {
    bool verify_payload_hashes = false;
    size_t directory_entry_limit = kPackDirectoryEntryLimit;
    content_io::Budget *budget = nullptr; // optional report-wide source accounting
};

// folder is one installed pack, not the library. A broken manifest is returned
// with problems, so callers can list it even when none of its fields can be read.
// By default only file presence, regular-file status, links and sizes are checked.
PackManifest read_pack_manifest(const std::string &folder,
                                const PackManifestReadOptions &options = {});

} // namespace mech3
