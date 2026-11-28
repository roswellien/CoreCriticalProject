// Asset-free schema 3 registration checks beside the prepared draw checks.
#include "../../../third_party/nlohmann-json/json.hpp"
#include "platform/prepared_pack_visuals.h"
#include "platform/sha256.hpp"
#include "frontend/sdl/log_lines.h"
#if defined(_WIN32)
#include <io.h>

// Junctions exercise Windows reparse protection without administrator or
// Developer Mode privileges. Both ends belong to this fixture's temporary tree.
static void make_visual_test_junction(const std::filesystem::path &link,
                                      const std::filesystem::path &target) {
    const auto substitute = L"\\??\\" + target.native();
    const auto display = target.native();
    struct Header {
        DWORD tag;
        WORD length, reserved, substitute_offset, substitute_length, display_offset, display_length;
    };
    const auto path_bytes = (substitute.size() + display.size() + 2) * sizeof(wchar_t);
    std::vector<char> bytes(sizeof(Header) + path_bytes, 0);
    Header header{IO_REPARSE_TAG_MOUNT_POINT,
                  static_cast<WORD>(8 + path_bytes),
                  0,
                  0,
                  static_cast<WORD>(substitute.size() * sizeof(wchar_t)),
                  static_cast<WORD>((substitute.size() + 1) * sizeof(wchar_t)),
                  static_cast<WORD>(display.size() * sizeof(wchar_t))};
    std::memcpy(bytes.data(), &header, sizeof header);
    std::memcpy(bytes.data() + sizeof header, substitute.data(), header.substitute_length);
    std::memcpy(bytes.data() + sizeof header + header.display_offset, display.data(),
                header.display_length);
    std::filesystem::create_directory(link);
    const auto handle =
        CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Cannot open fixture junction");
    DWORD returned = 0;
    const bool created =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, bytes.data(),
                        static_cast<DWORD>(bytes.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    require(created, "Cannot create fixture junction");
}

// A non-Microsoft GUID reparse point is legal on a regular NTFS file without
// symlink privilege. It exercises the same mandatory refusal of file reparse
// points; no unsupported symlink attempt can become a missing-file test.
static void make_visual_test_file_reparse(const std::filesystem::path &file) {
    struct Buffer {
        DWORD tag = 0x42;
        WORD length = 0, reserved = 0;
        GUID identity{0x3823fb63, 0xe206, 0x4d78, {0xb4, 0x60, 0x27, 0x4f, 0x01, 0x57, 0x66, 0x82}};
    } buffer;
    const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Cannot open file-reparse fixture");
    DWORD returned = 0;
    const auto created = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &buffer,
        sizeof buffer, nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    const auto attributes = GetFileAttributesW(file.c_str());
    require(created && attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) && !(attributes & FILE_ATTRIBUTE_DIRECTORY),
            "Cannot create required regular-file reparse fixture");
}
#endif

template <typename Action> static std::string capture_visual_stream(std::FILE *stream, Action action) {
    auto *output = std::tmpfile();
    require(output != nullptr, "Cannot create stderr capture");
#if defined(_WIN32)
    const auto descriptor = ::_fileno(stream);
    const auto saved = ::_dup(descriptor);
    const auto capture = ::_fileno(output);
    const auto redirect = [&](int from) { return ::_dup2(from, descriptor); };
    const auto close_saved = [&] { ::_close(saved); };
#else
    const auto descriptor = ::fileno(stream);
    const auto saved = ::dup(descriptor);
    const auto capture = ::fileno(output);
    const auto redirect = [&](int from) { return ::dup2(from, descriptor); };
    const auto close_saved = [&] { ::close(saved); };
#endif
    require(saved >= 0, "Cannot save stderr");
    std::fflush(stream);
    require(redirect(capture) >= 0, "Cannot redirect stderr");
    try {
        action();
    } catch (...) {
        std::fflush(stream);
        redirect(saved);
        close_saved();
        std::fclose(output);
        throw;
    }
    std::fflush(stream);
    redirect(saved);
    close_saved();
    std::rewind(output);
    std::string result;
    char buffer[4096];
    while (const auto count = std::fread(buffer, 1, sizeof buffer, output)) result.append(buffer, count);
    std::fclose(output);
    return result;
}

template <typename Action> static std::string capture_visual_stderr(Action action) {
    return capture_visual_stream(stderr, action);
}

// Simulate an open RunLog without threads or files, then exercise its real
// stamper. Raw stderr alone would miss a warning accidentally stamped as info.
struct VisualLogMarkers {
    decltype(sdlfe::log::g_drain.load()) previous = sdlfe::log::g_drain.load();
    VisualLogMarkers() { sdlfe::log::g_drain = +[](unsigned, bool) {}; }
    ~VisualLogMarkers() { sdlfe::log::g_drain = previous; }
};

template <typename Action> static std::string capture_visual_warning(Action action) {
    VisualLogMarkers markers;
    const auto raw = capture_visual_stderr(action);
    require(raw.rfind(std::string{sdlfe::log::kMarker, 'W'}, 0) == 0,
            "Pack warning lacks merged develop's warning marker");
    sdlfe::LogOutput output;
    sdlfe::LineStamper('I').feed(raw.data(), raw.size(), 1.0, output);
    require(!output.problems.empty() && output.log == output.problems,
            "Pack warning did not reach the problems log at warning level");
    return output.console;
}

static void check_pack_visuals(const std::string &rework_case = "") {
    using Json = nlohmann::json;
    namespace fs = std::filesystem;
    using platform::prepared::register_pack_visuals;
    const auto directory =
        fs::temp_directory_path() /
        ("mw3_pack_visuals_" +
         std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    fs::create_directories(directory);
    const auto previous_catalog = platform::prepared::configured_skin_catalog();
    struct Cleanup {
        fs::path directory;
        std::shared_ptr<const platform::prepared::SkinCatalog> catalog;
        ~Cleanup() {
            platform::prepared::configured_skin_catalog() = catalog;
            std::error_code error;
            fs::remove_all(directory, error);
        }
    } cleanup{directory, previous_catalog};
    const auto reset_catalog = [] {
        platform::prepared::configured_skin_catalog() =
            std::make_shared<const platform::prepared::SkinCatalog>();
    };
    reset_catalog();
    auto model = Json{{"kind", "model"},
                      {"target", "mech-model:authored"},
                      {"lod", 0},
                      {"files",
                       {{"mesh", "model.mesh"},
                        {"textures", "model.tex"},
                        {"normals", "model.nrm"},
                        {"materials", "model.sfm"}}}};
    auto skin = Json{{"kind", "skin"},
                     {"target", "mech-model:authored"},
                     {"name", "Paint"},
                     {"files", {{"textures", "skin.tex"}, {"normals", "model.nrm"}}}};
    const auto mesh_bytes = prepared_fixture::mesh(2);
    std::istringstream mesh_input(mesh_bytes);
    const auto mesh = platform::prepared::read_mesh(mesh_input);
    const auto materials = build_single_batch_bwsfm1(
        mw34::materials::compute_mesh_uv_hash(mesh.batches, 0, mesh.batches.size()),
        "authored:close", "authored", 0.f, 0.f, 0.5f);
    const std::map<std::string, std::string> payloads{{"model.mesh", mesh_bytes},
                                                      {"model.tex", prepared_fixture::textures()},
                                                      {"model.nrm", prepared_fixture::normals()},
                                                      {"model.sfm", materials},
                                                      {"skin.tex", prepared_fixture::textures()},
                                                      {"registry.json", "{}"},
                                                      {"gameplay/mod.txt", "name=Example\n"}};
    const auto write_pack = [&](const std::string &id, const Json &visuals) {
        const auto folder = directory / id;
        Json manifest{{"schema_version", 3},
                      {"game_id", "mw3"},
                      {"id", id},
                      {"name", "Example"},
                      {"version", "1.0.0"},
                      {"min_engine_version", "0.0.0"},
                      {"gameplay", {{"root", "gameplay"}}},
                      {"files", Json::object()},
                      {"visuals", visuals}};
        for (const auto &[name, bytes] : payloads) {
            fs::create_directories((folder / name).parent_path());
            std::ofstream(folder / name, std::ios::binary) << bytes;
            platform::integrity::Sha256 sha;
            sha.update(bytes.data(), bytes.size());
            manifest["files"][name] = {{"sha256", sha.hex()}, {"bytes", bytes.size()}};
        }
        std::ofstream(folder / "pack.json") << manifest.dump();
        return manifest;
    };
    const auto log_count = [](const auto &log, const std::string &text) {
        return std::count_if(log.begin(), log.end(), [&](const auto &line) {
            return line.find(text) != std::string::npos;
        });
    };
#include "pack_visual_rework_checks.inc"
#include "pack_visual_review_checks.inc"
    write_pack("first", Json::array({model, skin}));
    write_pack("second", Json::array({model}));
    std::vector<std::string> log;
    sdlfe::CoreCriticalAssets pack_options;
    register_pack_visuals(directory.string(), {}, {}, pack_options, log);
    require(pack_options.empty() && log.empty(), "Library alone enabled visuals");
    register_pack_visuals("", {}, {}, pack_options, log);
    require(pack_options.empty() && log.empty(), "Plain start changed prepared state");

    register_pack_visuals(directory.string(), {"first", "second", "second"}, {}, pack_options, log);
    require(pack_options.models.size() == 1 && pack_options.normals.size() == 1 &&
                pack_options.materials.size() == 1,
            "Pack did not register every model role");
    const auto path = [&](const std::string &pack, const std::string &name) {
        return (directory / pack / name).generic_string();
    };
    sdlfe::CoreCriticalAssets explicit_options;
    explicit_options.models.push_back(
        {"authored", "0", path("first", "model.mesh"), path("first", "model.tex")});
    explicit_options.normals.push_back({"authored", "0", path("first", "model.nrm")});
    explicit_options.materials.push_back({"authored", "0", path("first", "model.sfm")});
    const auto &actual = pack_options.models.front();
    const auto &expected = explicit_options.models.front();
    require(std::tie(actual.chassis, actual.lod, actual.mesh, actual.textures) ==
                    std::tie(expected.chassis, expected.lod, expected.mesh, expected.textures) &&
                pack_options.normals.front().path == explicit_options.normals.front().path &&
                pack_options.materials.front().path == explicit_options.materials.front().path,
            "Schema 3 state differs from --cc-model/--cc-model-normals/--cc-model-materials state");
    require(log_count(log, "second:") == 1 &&
                log_count(log, "first selection from first wins") == 1,
            "Losing pack was not logged exactly once");
    require(log_count(log, "catalogue has no per-skin normal slot") == 1,
            "Skin normal gap was silently accepted");
    const auto catalog = platform::prepared::configured_skin_catalog();
    require(catalog->size() == 1 && catalog->front().chassis == "authored" &&
                catalog->front().name == "Paint" &&
                catalog->front().textures[0] == path("first", "skin.tex") &&
                catalog->front().textures[1] == path("first", "skin.tex"),
            "Pack skins did not use the shared model-keyed catalogue");
    register_pack_visuals("", {}, {}, explicit_options, log);
    auto explicit_catalog = *catalog;
    for (auto &record : explicit_catalog) record.pack_files.reset();
    platform::prepared::configured_skin_catalog() =
        std::make_shared<const platform::prepared::SkinCatalog>(std::move(explicit_catalog));
    const auto pack_files = pack_options.models.front().pack_source->files;
    require(pack_files->payload_reads == 0, "Equivalence fixture performed premature pack reads");
    cc_mw3_re::PreparedModels explicit_models(explicit_options, explicit_options.materials);
    require(pack_files->payload_reads == 0, "Explicit equivalence side performed strict pack I/O");
    platform::prepared::configured_skin_catalog() = catalog;
    cc_mw3_re::PreparedModels pack_models(pack_options, pack_options.materials);
    require(explicit_models.loaded_assets().pack_lods == 0 &&
                pack_models.loaded_assets().pack_lods == 1,
            "Equivalence test did not compare distinct explicit and pack loaders");
    const auto loaded = pack_models.loaded_assets();
    require(loaded.lods == 1 && loaded.normals == 1 && loaded.materials == 1,
            "Prepared renderer did not decode schema 3 payloads");
    prepared_fixture::DonorTree tree("", false);
    tree.asset->name = "mech_authored.flt";
    auto context = tree.context();
    const auto pack_draw = pack_models.draw(context);
    const auto explicit_draw = explicit_models.draw(context);
    require(pack_draw.replace && explicit_draw.replace && pack_draw.batches.size() == 1 &&
                pack_draw.batches[0].batch->vertices == explicit_draw.batches[0].batch->vertices &&
                pack_draw.batches[0].texture->pixels == explicit_draw.batches[0].texture->pixels,
            "Pack route changed prepared draw data");
    int visits = 0;
    platform::prepared::for_each_model_skin(
        *catalog, "authored", [&](const auto &, int32_t identity) {
            ++visits;
            tree.controls.at("panel")->prepared_skin_index = identity;
            require(pack_models.draw(context).batches.size() == 1 &&
                        pack_models.resolve_skin("mech_authored.flt", identity),
                    "Catalogue selection did not reach the renderer");
        });
    require(visits == 1, "Model-keyed Lab catalogue did not expose pack skin");

    log.clear();
    auto explicit_wins = explicit_options;
    register_pack_visuals(directory.string(), {"second"}, {}, explicit_wins, log);
    require(explicit_wins.models.size() == 1 &&
                explicit_wins.models.front().mesh == expected.mesh &&
                log_count(log, "explicit --cc-model wins") == 1,
            "Explicit model precedence changed");
    auto distance = model;
    distance["lod"] = 1;
    distance["files"].erase("materials");
    write_pack("distance", Json::array({distance}));
    sdlfe::CoreCriticalAssets per_lod;
    register_pack_visuals(directory.string(), {"first", "distance"}, {}, per_lod, log);
    require(per_lod.models.size() == 2, "Pack precedence incorrectly claimed the whole model");
    cc_mw3_re::PreparedModels both_lods(per_lod, per_lod.materials);
    require(both_lods.loaded_assets().lods == 2, "Distance model binding did not decode");
    auto hyphen = distance;
    hyphen["target"] = "mech-model:custom-model";
    write_pack("hyphen", Json::array({hyphen}));
    sdlfe::CoreCriticalAssets hyphen_options;
    register_pack_visuals(directory.string(), {"hyphen"}, {}, hyphen_options, log);
    cc_mw3_re::PreparedModels hyphen_model(hyphen_options, hyphen_options.materials);
    require(hyphen_model.loaded_assets().lods == 1, "Contract model name with hyphen was rejected");
    auto bare = distance;
    bare["files"].erase("normals");
    write_pack("bare", Json::array({bare}));
    sdlfe::CoreCriticalAssets bare_options;
    bare_options.lighting = "normal";
    register_pack_visuals(directory.string(), {"bare"}, {}, bare_options, log);
    cc_mw3_re::PreparedModels bare_model(bare_options, bare_options.materials);
    require(bare_model.loaded_assets().lods == 1,
            "A pack without optional normals stopped normal-lighting startup");

    model["needs_gameplay"] = true;
    write_pack("gated", Json::array({model}));
    sdlfe::CoreCriticalAssets gated;
    log.clear();
    register_pack_visuals(directory.string(), {"gated"}, {path("second", "gameplay")}, gated, log);
    require(gated.models.empty() && log_count(log, "needs_gameplay root is not mounted") == 1,
            "Unrelated mounted mod enabled needs_gameplay");
    register_pack_visuals(directory.string(), {"gated"}, {path("gated", "gameplay")}, gated, log);
    require(gated.models.size() == 1, "Mounted gameplay root did not enable its visual");

    const Json registry{{"registry", "registry.json"}};
    write_pack("deferred",
               Json::array({{{"kind", "environment"}, {"target", "world:c1"}, {"files", registry}},
                            {{"kind", "ui"}, {"target", "game:mw3"}, {"files", registry}},
                            {{"kind", "music"}, {"target", "game:mw3"}, {"files", registry}},
                            {{"kind", "cinematic"}, {"target", "game:mw3"}, {"files", registry}}}));
    sdlfe::CoreCriticalAssets deferred;
    log.clear();
    register_pack_visuals(directory.string(), {"deferred"}, {}, deferred, log);
    require(deferred.models.empty() && log_count(log, "not handled here yet") == 4,
            "Deferred kinds were not recognised and logged");
    model.erase("needs_gameplay");
    model["options"] = {{"headlights", Json::object()}};
    write_pack("options", Json::array({model}));
    log.clear();
    register_pack_visuals(directory.string(), {"options"}, {}, deferred, log);
    require(log_count(log, "options ignored") == 1, "Model options were silently ignored");
    model.erase("options");

    auto noisy = write_pack("noisy", Json::array());
    for (int index = 0; index < 100; ++index)
        noisy["unexpected" + std::to_string(index)] = true;
    std::ofstream(directory / "noisy/pack.json") << noisy.dump();
    sdlfe::CoreCriticalAssets noisy_options;
    log.clear();
    register_pack_visuals(directory.string(), {"noisy"}, {}, noisy_options, log);
    require(noisy_options.empty() && log.size() == 1 &&
                log_count(log, "further manifest problems") == 1,
            "An invalid manifest could flood startup diagnostics");

    // Each broken source must leave the next healthy pack available.
    for (const std::string fault : {"missing", "unreadable", "invalid", "file-missing",
                                    "undeclared", "outside", "oversize", "symlink"}) {
        auto document = write_pack("broken", Json::array({model}));
        if (fault == "missing")
            fs::remove_all(directory / "broken");
        if (fault == "unreadable") {
            fs::remove(directory / "broken/pack.json");
            fs::create_directory(directory / "broken/pack.json");
        }
        if (fault == "invalid")
            std::ofstream(directory / "broken/pack.json") << "{";
        if (fault == "file-missing")
            fs::remove(directory / "broken/model.mesh");
        if (fault == "undeclared")
            document["files"].erase("model.mesh");
        if (fault == "outside")
            document["visuals"][0]["files"]["mesh"] = "../first/model.mesh";
        if (fault == "oversize") {
            fs::resize_file(directory / "broken/model.mesh", 512ULL * 1024 * 1024 + 1);
            document["files"]["model.mesh"]["bytes"] = 512ULL * 1024 * 1024 + 1;
        }
        if (fault == "symlink") {
            fs::remove(directory / "broken/model.mesh");
            // Directory junctions are tested below even on Windows accounts
            // without symbolic-link privileges.
            std::error_code error;
            fs::create_symlink(directory / "first/model.mesh", directory / "broken/model.mesh",
                               error);
#if defined(_WIN32)
            if (error) {
                std::ofstream(directory / "broken/model.mesh", std::ios::binary) << mesh_bytes;
                make_visual_test_file_reparse(directory / "broken/model.mesh");
            }
#else
            require(!error, "Cannot create required file-link fixture");
#endif
        }
        if (fault == "undeclared" || fault == "outside" || fault == "oversize")
            std::ofstream(directory / "broken/pack.json") << document.dump();
        sdlfe::CoreCriticalAssets fallback;
        reset_catalog();
        log.clear();
        register_pack_visuals(directory.string(), {"broken", "second"}, {}, fallback, log);
        require(fallback.models.size() == 1 &&
                    fallback.models.front().mesh == path("second", "model.mesh") &&
                    log_count(log, "broken") >= 1,
                "Broken pack hid a healthy pack or had no diagnostic");
        if (fault == "symlink")
            require(!log.empty() && log.front().rfind("path-unsafe:", 0) == 0,
                    "File link fixture degraded to a missing-file test");
        fs::remove_all(directory / "broken");
    }
    sdlfe::CoreCriticalAssets missing_library;
    log.clear();
    register_pack_visuals("", {"first"}, {}, missing_library, log);
    require(missing_library.empty() && log_count(log, "missing --pack-library") == 1,
            "Missing library did not fail visibly");
    std::vector<std::string> too_many;
    for (int index = 0; index < 129; ++index)
        too_many.push_back("missing" + std::to_string(index));
    register_pack_visuals(directory.string(), too_many, {}, missing_library, log);
    require(log_count(log, "pack count exceeds 128") == 1, "Requested pack count was unbounded");
    sdlfe::CoreCriticalAssets unsafe;
    log.clear();
    register_pack_visuals(directory.string(), {"../first", "C:/first"}, {}, unsafe, log);
    require(unsafe.models.empty() && log.size() == 2, "Unsafe CLI pack id was used");

    write_pack("corrupt", Json::array({model}));
    sdlfe::CoreCriticalAssets corrupt;
    register_pack_visuals(directory.string(), {"corrupt"}, {}, corrupt, log);
    std::ofstream(directory / "corrupt/model.mesh", std::ios::binary)
        << std::string(mesh_bytes.size(), '?');
    cc_mw3_re::PreparedModels failed_model(corrupt, corrupt.materials);
    require(failed_model.empty(), "Corrupt pack model stopped startup or drew invalid data");
    fs::remove(directory / "corrupt/model.mesh");
    cc_mw3_re::PreparedModels deleted_model(corrupt, corrupt.materials);
    require(deleted_model.empty(), "Deleted pack payload stopped startup");

#if defined(_WIN32)
    write_pack("late", Json::array({model}));
    sdlfe::CoreCriticalAssets late;
    register_pack_visuals(directory.string(), {"late"}, {}, late, log);
    fs::rename(directory / "late", directory / "late-real");
    make_visual_test_junction(directory / "late", directory / "late-real");
    cc_mw3_re::PreparedModels linked_model(late, late.materials);
    require(linked_model.empty(), "A junction inserted after registration was followed");
    log.clear();
    sdlfe::CoreCriticalAssets linked_pack;
    register_pack_visuals(directory.string(), {"late", "second"}, {}, linked_pack, log);
    require(linked_pack.models.size() == 1 && log_count(log, "link") >= 1,
            "Pack root junction was followed or hid another pack");
    make_visual_test_junction(directory / "alias-library", directory);
    sdlfe::CoreCriticalAssets linked_library;
    log.clear();
    register_pack_visuals((directory / "alias-library").string(), {"first"}, {}, linked_library,
                          log);
    // Remove the self-referential alias before any assertion can unwind cleanup.
    fs::remove(directory / "alias-library");
    require(linked_library.models.empty() && log_count(log, "link") >= 1,
            "Library ancestor junction was followed");
#endif

    // Existing PR 653 fixtures exercise full Mech Lab definitions for variants
    // with a shared base model; the catalogue populated here is that same table.
    std::puts("Pack visuals: registration equivalence, draw, order, gating, fallback and path "
              "checks passed");
}
