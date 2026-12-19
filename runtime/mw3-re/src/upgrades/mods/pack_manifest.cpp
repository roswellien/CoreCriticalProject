#include "upgrades/mods/pack_manifest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>

#include <nlohmann-json/json.hpp>

#include "mech3/mods.h"
#include "platform/sha256.hpp"
#include "upgrades/mods/content_io.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

bool matches(const std::string &text, const char *pattern) {
    return std::regex_match(text, std::regex(pattern));
}

std::string lower(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return text;
}

void problem(PackManifest &pack, const char *code, const char *message) {
    pack.problems.push_back({code, "error", message, "pack.json"});
}

// Keep diagnostics independent of authored values. A bad key or path may itself
// contain an absolute path, and must not leak it through a problem message.
bool fields(PackManifest &pack, const Json &object, std::initializer_list<const char *> allowed,
            std::initializer_list<const char *> required) {
    if (!object.is_object()) {
        problem(pack, "manifest-invalid", "A manifest object has the wrong form.");
        return false;
    }
    bool valid = true;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::none_of(allowed.begin(), allowed.end(),
                         [&](const char *key) { return it.key() == key; })) {
            problem(pack, "manifest-unknown-field", "A manifest object has an unknown field.");
            valid = false;
        }
    }
    for (const char *key : required) {
        if (!object.contains(key)) {
            problem(pack, "manifest-invalid", "A required manifest field is missing.");
            valid = false;
        }
    }
    return valid;
}

bool string_field(PackManifest &pack, const Json &object, const char *key, size_t most,
                  bool nonempty = false, const char *pattern = nullptr) {
    if (!object.contains(key))
        return true;
    const auto &value = object[key];
    if (!value.is_string()) {
        problem(pack, "manifest-invalid", "A manifest string has the wrong form.");
        return false;
    }
    const auto &text = value.get_ref<const std::string &>();
    // Count Unicode characters, as the schema does, rather than UTF-8 bytes.
    const size_t length = static_cast<size_t>(std::count_if(
        text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; }));
    if (length > most || (nonempty && text.empty()) || (pattern && !matches(text, pattern))) {
        problem(pack, "manifest-invalid",
                "A manifest string is outside its allowed form or length.");
        return false;
    }
    return true;
}

std::string string_value(const Json &object, const char *key) {
    return object.contains(key) && object[key].is_string() ? object[key].get<std::string>() : "";
}

constexpr const char *kId = "[a-z0-9][a-z0-9_-]{0,39}";
constexpr const char *kVersion = "[0-9]{1,5}\\.[0-9]{1,5}\\.[0-9]{1,5}";

bool array_field(PackManifest &pack, const Json &document, const char *key, size_t most,
                 size_t least = 0) {
    const auto &value = document[key];
    if (!value.is_array() || value.size() > most || value.size() < least) {
        problem(pack, "manifest-invalid", "A manifest list has the wrong form or length.");
        return false;
    }
    return true;
}

void read_visuals(PackManifest &pack, const Json &document) {
    if (!document.contains("visuals") || !array_field(pack, document, "visuals", 512, 1))
        return;
    std::set<std::string> bindings;
    bool seen_hud_profile = false;
    const Json empty_files = Json::object();
    const Json &declared = document.contains("files") && document["files"].is_object()
                               ? document["files"]
                               : empty_files;
    for (const auto &value : document["visuals"]) {
        // The option selects the closed typed schema even on a non-UI binding.
        // Profile support precedes shape, and failed typed bindings never fall back
        // to the open legacy options path (contract 1, Typed HUD binding).
        const bool typed_hud = value.is_object() && value.contains("options") &&
                               value["options"].is_object() &&
                               value["options"].contains("hud_profile");
        if (typed_hud) {
            if (value["options"]["hud_profile"] != "modular-hud-v1") {
                problem(pack, "hud-profile-unsupported", "The HUD profile is unsupported.");
                continue;
            }
            const bool duplicate = seen_hud_profile;
            seen_hud_profile = true;
            const std::set<std::string> allowed = {"target", "kind", "files", "options",
                                                   "needs_gameplay"};
            bool binding_shape_is_valid = true;
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (!allowed.count(it.key()))
                    binding_shape_is_valid = false;
            }
            const bool target_and_kind_are_valid = value.contains("target") &&
                                                   value["target"] == "game:mw3" &&
                                                   value.contains("kind") && value["kind"] == "ui";
            const bool registry_role_is_valid =
                value.contains("files") && value["files"].is_object() &&
                value["files"].size() == 1 && value["files"].contains("registry") &&
                value["files"]["registry"].is_string();
            binding_shape_is_valid = binding_shape_is_valid && target_and_kind_are_valid &&
                                     registry_role_is_valid && value["options"].size() == 1;
            if (binding_shape_is_valid) {
                const auto registry_path = value["files"]["registry"].get<std::string>();
                const auto character_count = std::count_if(
                    registry_path.begin(), registry_path.end(),
                    [](unsigned char character) { return (character & 0xc0) != 0x80; });
                binding_shape_is_valid = !registry_path.empty() && character_count <= 240;
            }
            const bool gameplay_flag_is_valid =
                !value.contains("needs_gameplay") || value["needs_gameplay"].is_boolean();
            binding_shape_is_valid = binding_shape_is_valid && gameplay_flag_is_valid;
            if (!binding_shape_is_valid) {
                problem(pack, "hud-binding-invalid",
                        "The HUD binding has an invalid field or shape.");
                continue;
            }
            if (duplicate) {
                problem(pack, "visual-duplicate-binding", "The typed HUD profile is repeated.");
                continue;
            }
        }
        if (!fields(pack, value,
                    {"target", "kind", "files", "lod", "name", "needs_gameplay", "options"},
                    {"target", "kind", "files"}))
            continue;
        string_field(pack, value, "target", 80, true);
        string_field(pack, value, "kind", 40, true);
        string_field(pack, value, "name", 64, true);
        PackVisual visual;
        visual.target = string_value(value, "target");
        visual.kind = string_value(value, "kind");
        visual.name = string_value(value, "name");
        // Where a binding-rule fault goes. A cockpit only decorates a mech that
        // already has its native cockpit, so a bad cockpit binding is dropped on
        // its own and the rest of the pack loads (contract 4, Cockpits). Every
        // other kind keeps the rule that any fault refuses the whole pack. Shape,
        // path and file-table faults always refuse the pack, whatever the kind.
        const bool faults_drop_only_this_binding = visual.kind == "cockpit";
        const auto fault = [&](const char *code, const char *message) {
            if (faults_drop_only_this_binding)
                visual.binding_problems.push_back({code, "error", message, "pack.json"});
            else
                problem(pack, code, message);
        };
        if (value.contains("lod")) {
            if (value["lod"].is_number_integer() && (value["lod"] == 0 || value["lod"] == 1))
                visual.lod = value["lod"].get<int>();
            else
                problem(pack, "manifest-invalid", "A visual LOD must be zero or one.");
        }
        if (value.contains("needs_gameplay")) {
            if (value["needs_gameplay"].is_boolean())
                visual.needs_gameplay = value["needs_gameplay"].get<bool>();
            else
                problem(pack, "manifest-invalid", "A visual needs_gameplay field must be boolean.");
        }
        if (value.contains("options")) {
            if (!value["options"].is_object())
                problem(pack, "manifest-invalid", "Visual options must be an object.");
            else {
                std::string why;
                zutl_json::parse(value["options"].dump(), &visual.options, &why);
            }
        }
        const bool target_valid =
            matches(visual.target, "(mech-model|world):[a-z0-9][a-z0-9_-]{0,31}") ||
            matches(visual.target, "mission:[a-z0-9][a-z0-9_-]{0,31}/[0-9]{1,2}") ||
            visual.target == "game:mw3";
        if (!target_valid)
            problem(pack, "visual-target-invalid",
                    "A visual target does not follow the target grammar.");
        if (visual.needs_gameplay && !document.contains("gameplay"))
            problem(pack, "visual-needs-gameplay",
                    "A visual needs a gameplay payload the pack does not have.");
        std::set<std::string> required, allowed, targets;
        if (visual.kind == "model") {
            required = {"mesh", "textures"};
            allowed = {"mesh", "textures", "normals", "materials", "emission"};
            targets = {"mech-model"};
            if (!value.contains("lod"))
                problem(pack, "visual-field-missing", "A model visual needs a LOD.");
        } else if (visual.kind == "skin") {
            required = {"textures"};
            allowed = {"textures", "normals"};
            targets = {"mech-model"};
            if (!value.contains("name"))
                problem(pack, "visual-field-missing", "A skin visual needs a name.");
        } else if (visual.kind == "cockpit") {
            required = {"mesh", "textures", "marks"};
            allowed = {"mesh", "textures", "marks", "normals", "materials"};
            targets = {"mech-model"};
            // One cockpit per mech model: it has no LOD and no Mech Lab name.
            if (value.contains("lod"))
                fault("visual-field-forbidden", "A cockpit visual must not have a LOD.");
            if (value.contains("name"))
                fault("visual-field-forbidden", "A cockpit visual must not have a name.");
        } else if (visual.kind == "environment" || visual.kind == "ui" || visual.kind == "music" ||
                   visual.kind == "cinematic") {
            required = allowed = {"registry"};
            targets = visual.kind == "environment" ? std::set<std::string>{"world", "mission"}
                                                   : std::set<std::string>{"game"};
        } else
            problem(pack, "manifest-invalid", "A visual kind is unknown.");
        if (target_valid && !targets.empty() &&
            !targets.count(visual.target.substr(0, visual.target.find(':'))))
            fault("visual-kind-target-mismatch",
                  "The visual kind cannot dress this kind of target.");
        if (visual.kind == "skin" || visual.kind == "model") {
            const std::string key =
                visual.target + "/" + visual.kind + "/" +
                (visual.kind == "model" ? std::to_string(visual.lod) : visual.name);
            bool repeated = false;
            if (visual.kind == "skin") {
                for (int lod = 0; lod != 2; ++lod) {
                    if (visual.lod == -1 || visual.lod == lod)
                        repeated = !bindings.insert(key + "/" + std::to_string(lod)).second ||
                                   repeated;
                }
            } else
                repeated = !bindings.insert(key).second;
            if (repeated)
                fault("visual-duplicate-binding",
                      "Two visuals in the pack have the same binding key.");
        } else if (visual.kind == "cockpit") {
            // The first cockpit on a target is kept; a later one is dropped.
            if (!bindings.insert(visual.target + "/cockpit").second)
                fault("visual-duplicate-binding", "A mech model has more than one cockpit visual.");
        }
        if (!value["files"].is_object())
            problem(pack, "manifest-invalid", "A visual file table must be an object.");
        else {
            for (const auto &role : required)
                if (!value["files"].contains(role))
                    fault("visual-role-missing", "A visual is missing a required file role.");
            for (auto it = value["files"].begin(); it != value["files"].end(); ++it) {
                if (!allowed.count(it.key()))
                    fault("visual-role-unknown", "A visual file role is unknown for its kind.");
                if (!it.value().is_string()) {
                    problem(pack, "manifest-invalid", "A visual file path must be a string.");
                    continue;
                }
                const std::string path = it.value().get<std::string>();
                if (!pack_relative_path_valid(path))
                    problem(pack, "path-unsafe", "A visual file path is unsafe.");
                if (!declared.contains(path))
                    problem(pack, "visual-file-undeclared",
                            "A visual file is absent from the pack file table.");
                visual.files.emplace(it.key(), path);
            }
        }
        pack.visuals.push_back(std::move(visual));
    }
}

void check_files(PackManifest &pack, const fs::path &folder, const Json &table,
                 const PackManifestReadOptions &options) {
    if (!table.is_object()) {
        problem(pack, "manifest-invalid", "The pack file table must be an object.");
        return;
    }
    std::set<std::string> on_disk;
    std::error_code ec;
    size_t visited = 0;
    const size_t entry_limit = std::min(options.directory_entry_limit, kPackDirectoryEntryLimit);
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (options.budget)
            options.budget->metadata();
        if (visited == entry_limit) {
            problem(pack, "manifest-invalid",
                    "The pack folder cannot be read within the directory entry limit.");
            return;
        }
        ++visited;
        if (content_io::is_link(it->path())) {
            it.disable_recursion_pending();
            problem(pack, "path-unsafe", "The pack contains a link.");
            continue;
        }
        if (!content_io::runtime_path_supported(it->path())) {
            problem(pack, "path-unsafe", "The runtime cannot represent a pack filename.");
            return;
        }
        if (it->is_regular_file(ec)) {
            std::string relative;
            if (!content_io::utf8(it->path().lexically_relative(folder), &relative)) {
                problem(pack, "path-unsafe", "A pack filename cannot be represented as UTF-8.");
                return;
            }
            if (relative != "pack.json")
                on_disk.insert(relative);
        }
    }
    if (ec)
        problem(pack, "manifest-invalid", "The pack folder cannot be read completely.");
    const std::set<std::string> executables = {".bat", ".cmd", ".com", ".dll", ".dylib", ".exe",
                                               ".jar", ".js",  ".lua", ".msi", ".ps1",   ".py",
                                               ".scr", ".sh",  ".so",  ".vbs"};
    for (const auto &path : on_disk) {
        if (!table.contains(path))
            problem(pack, "file-undeclared", "A pack file is absent from the file table.");
        if (!pack_relative_path_valid(path))
            problem(pack, "path-unsafe", "A pack file path is unsafe.");
        if (executables.count(lower(content_io::utf8(fs::u8path(path).extension()))))
            problem(pack, "payload-executable", "The pack contains a program, script or library.");
    }
    for (auto it = table.begin(); it != table.end(); ++it) {
        if (!fields(pack, it.value(), {"sha256", "bytes", "format"}, {"sha256", "bytes"}))
            continue;
        const auto &entry = it.value();
        const bool valid_hash = string_field(pack, entry, "sha256", 64, true, "[0-9a-f]{64}");
        string_field(pack, entry, "format", 40);
        if (!entry["bytes"].is_number_integer() || entry["bytes"] < 0) {
            problem(pack, "manifest-invalid", "A pack file size must be a nonnegative integer.");
            continue;
        }
        if (!pack_relative_path_valid(it.key())) {
            problem(pack, "path-unsafe", "A file table path is unsafe.");
            continue;
        }
        if (executables.count(lower(content_io::utf8(fs::u8path(it.key()).extension()))))
            problem(pack, "payload-executable", "A declared file is a program, script or library.");
        pack.file_bytes.emplace(it.key(), entry["bytes"].get<uint64_t>());
        const bool format_is_declared = entry.contains("format") && entry["format"].is_string();
        if (format_is_declared)
            pack.file_formats.emplace(it.key(), entry["format"].get<std::string>());
        if (!on_disk.count(it.key())) {
            problem(pack, "file-missing", "A declared pack file is missing or unreadable.");
            continue;
        }
        try {
            if (options.budget)
                options.budget->metadata();
            const auto path = folder / fs::u8path(it.key());
            if (content_io::is_link(path) || !fs::is_regular_file(path)) {
                problem(pack, "file-missing",
                        "A declared pack file is not a regular non-link file.");
                continue;
            }
            if (fs::file_size(path) != entry["bytes"].get<uint64_t>() ||
                (options.verify_payload_hashes && valid_hash &&
                 platform::integrity::sha256_file(path) != entry["sha256"].get<std::string>()))
                problem(pack, "file-hash-mismatch",
                        "A pack file differs from its declared size or SHA-256.");
        } catch (const content_io::Limit &) {
            throw;
        } catch (const std::exception &) {
            problem(pack, "file-missing", "A declared pack file cannot be read.");
        }
    }
}
} // namespace

std::string skin_lod_fallback_message(const std::string &model,
                                      int missing_lod, const std::string &pack) {
    return "Model " + model + " uses LOD " + std::to_string(1 - missing_lod) +
           " from pack " + pack + " for missing LOD " + std::to_string(missing_lod) + ".";
}

bool pack_relative_path_valid(const std::string &path) {
    if (path.empty() || path.size() > 240 || path.back() == '/')
        return false;
    size_t start = 0;
    while (start < path.size()) {
        const size_t slash = path.find('/', start);
        const std::string part =
            path.substr(start, slash == std::string::npos ? slash : slash - start);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ')
            return false;
        for (unsigned char c : part)
            if (c < 32 || c == 127 || std::string("\\<>:\"|?*").find(c) != std::string::npos)
                return false;
        const std::string device = lower(part.substr(0, part.find('.')));
        if (matches(device, "con|conin\\$|conout\\$|prn|aux|nul|com[0-9]|lpt[0-9]"))
            return false;
        if (slash == std::string::npos)
            return true;
        start = slash + 1;
    }
    return false;
}

PackManifest read_pack_manifest(const std::string &folder_name,
                                const PackManifestReadOptions &options) {
    PackManifest pack;
    const fs::path folder = fs::u8path(folder_name);
    if (content_io::is_link(folder) || content_io::is_link(folder / "pack.json")) {
        problem(pack, "path-unsafe", "The pack folder or manifest is a link.");
        return pack;
    }
    std::string text;
    std::string why;
    constexpr size_t kManifestLimit = 4 * 1024 * 1024;
    if (!content_io::read_text(folder / "pack.json", kManifestLimit, &text, &why, options.budget)) {
        problem(pack, "manifest-invalid",
                "The manifest is missing, not a regular file, unreadable or exceeds four MiB.");
        // No pack.json at all: not an installed pack for contract 2's selection
        // rule. A present but unreadable manifest stays installed: the problem
        // above already says why, and it is not also reported as unknown.
        std::error_code manifest_error;
        const auto manifest_status = fs::symlink_status(folder / "pack.json", manifest_error);
        if (manifest_status.type() == fs::file_type::not_found ||
            manifest_error == std::errc::no_such_file_or_directory)
            pack.installed = false;
        return pack;
    }
    // check_pack.py reads utf-8 (not utf-8-sig), so json.loads rejects a BOM.
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) {
        problem(pack, "manifest-invalid",
                "The manifest must not begin with a UTF-8 byte order mark.");
        return pack;
    }
    Json document;
    bool duplicate = false, too_deep = false;
    std::vector<std::set<std::string>> keys;
    try {
        document = Json::parse(text, [&](int depth, Json::parse_event_t event, Json &value) {
            if (depth > 64) {
                too_deep = true;
                throw std::runtime_error("depth");
            }
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            if (event == Json::parse_event_t::key &&
                !keys.back().insert(value.get<std::string>()).second)
                duplicate = true;
            if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            return true;
        });
    } catch (const std::exception &) {
        problem(pack, "manifest-invalid",
                too_deep ? "The manifest exceeds the 64-level JSON nesting limit."
                         : "The manifest is not a finite, valid JSON document.");
        return pack;
    }
    if (duplicate) {
        problem(pack, "manifest-invalid", "The manifest repeats an object key.");
        return pack;
    }
    // Schema 1 and 2 assets use the launcher planner. Do not judge their fields,
    // ids or preview versions by schema 3, or report false manifest problems.
    if (document.is_object() && document.contains("schema_version") &&
        document["schema_version"].is_number_integer() &&
        (document["schema_version"] == 1 || document["schema_version"] == 2)) {
        pack.installed = false;
        return pack;
    }
    if (!fields(pack, document,
                {"schema_version", "game_id", "id", "name", "version", "author", "homepage",
                 "description", "category", "min_engine_version", "dependencies", "conflicts",
                 "provides", "gameplay", "visuals", "files"},
                {"schema_version", "game_id", "id", "name", "version", "files"}))
        return pack;
    if (document["schema_version"] != 3 || document["game_id"] != "mw3")
        problem(pack, "manifest-invalid", "The report requires schema version 3 for game mw3.");
    if (string_field(pack, document, "id", 40, true, kId))
        pack.id = string_value(document, "id");
    if (string_field(pack, document, "name", 80, true))
        pack.name = string_value(document, "name");
    if (string_field(pack, document, "version", 40, true, kVersion))
        pack.version = string_value(document, "version");
    string_field(pack, document, "author", 80);
    string_field(pack, document, "homepage", 240, false, "https://.*");
    string_field(pack, document, "description", 2000);
    string_field(pack, document, "category", 40);
    string_field(pack, document, "min_engine_version", 40, true, kVersion);
    if (pack.id != content_io::utf8(folder.filename()))
        problem(pack, "manifest-invalid", "The installed folder name differs from the pack id.");
    if (document.contains("dependencies") && array_field(pack, document, "dependencies", 32)) {
        for (const auto &dependency : document["dependencies"]) {
            if (!fields(pack, dependency, {"id", "min_version", "optional"}, {"id"}))
                continue;
            string_field(pack, dependency, "id", 40, true, kId);
            string_field(pack, dependency, "min_version", 40, true, kVersion);
            const bool optional = dependency.contains("optional") && dependency["optional"] == true;
            if (dependency.contains("optional") && !dependency["optional"].is_boolean())
                problem(pack, "manifest-invalid", "A dependency optional field must be boolean.");
            pack.dependencies.push_back({string_value(dependency, "id"),
                                         string_value(dependency, "min_version"), optional});
        }
    }
    if (document.contains("conflicts") && array_field(pack, document, "conflicts", 32)) {
        std::set<std::string> conflicts;
        for (const auto &value : document["conflicts"]) {
            if (!value.is_string() || !matches(value.get<std::string>(), kId) ||
                !conflicts.insert(value.get<std::string>()).second)
                problem(pack, "manifest-invalid", "The conflicts list needs unique pack ids.");
        }
    }
    if (document.contains("provides") &&
        fields(pack, document["provides"],
               {"mechs", "weapons", "skins", "maps", "missions", "campaigns"}, {})) {
        for (auto it = document["provides"].begin(); it != document["provides"].end(); ++it) {
            if (!array_field(pack, document["provides"], it.key().c_str(), 512))
                continue;
            for (const auto &value : it.value())
                string_field(pack, Json{{"name", value}}, "name", 80, true);
        }
    }
    if (document.contains("gameplay") && fields(pack, document["gameplay"], {"root"}, {"root"})) {
        string_field(pack, document["gameplay"], "root", 240, true);
        const std::string root = string_value(document["gameplay"], "root");
        if (!pack_relative_path_valid(root))
            problem(pack, "path-unsafe", "The gameplay root is not a safe relative folder.");
        else {
            pack.gameplay_root = root;
            if (!document["files"].is_object() || !document["files"].contains(root + "/mod.txt"))
                problem(pack, "gameplay-root-invalid",
                        "The gameplay root has no mod.txt in the file table.");
        }
    }
    check_files(pack, folder, document["files"], options);
    read_visuals(pack, document);
    return pack;
}
} // namespace mech3
