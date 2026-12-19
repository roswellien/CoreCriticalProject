// Uses the same authored payloads as the registration/draw fixtures.
const auto explicit_regression = [&] {
    write_pack("legacy", Json::array({model, skin}));
    const auto legacy_path = [&](const std::string &name) {
        return (directory / "legacy" / name).generic_string();
    };
    sdlfe::CoreCriticalAssets legacy;
    legacy.models.push_back({"authored", "0", legacy_path("model.mesh"), legacy_path("model.tex")});
    legacy.normals.push_back({"authored", "0", legacy_path("model.nrm")});
    legacy.materials.push_back({"authored", "0", legacy_path("model.sfm")});
    legacy.skins.push_back({"authored", "0", legacy_path("skin.tex"), 1});
    platform::prepared::configured_skin_catalog() =
        std::make_shared<const platform::prepared::SkinCatalog>(
            platform::prepared::SkinCatalog{{"legacy:paint",
                                             "Paint",
                                             "authored",
                                             {legacy_path("skin.tex"), legacy_path("skin.tex")}}});
    std::vector<std::string> messages;
    // Even a losing schema 3 candidate must not impose restrictions on the
    // explicit winner, including its catalogue and retail skin selections.
    register_selected_pack_visuals(directory.string(), {"legacy"}, {}, legacy, messages);
    const auto load_legacy = [&] {
        cc_mw3_re::PreparedModels loaded(legacy, legacy.materials);
        const auto counts = loaded.loaded_assets();
        require(counts.lods == 1 && counts.normals == 1 && counts.materials == 1,
                "Explicit model through junction lost its registered payloads");
        require(loaded.resolve_skin("mech_authored.flt", 1) &&
                    loaded.resolve_skin("mech_authored.flt", -2),
                "Explicit retail/catalogue skins through junction did not load");
    };
    std::string before_info;
    const auto before = capture_visual_stderr([&] {
        before_info = capture_visual_stream(stdout, load_legacy);
    });
    const std::string expected_info =
        "Prepared normals loaded: mech_authored.flt, 1 images\n"
        "Prepared surface materials loaded: mech_authored.flt, 1 records\n"
        "Prepared model loaded: mech_authored.flt, BWMESH2, 1 batches, 1 materials\n"
        "Prepared skin selected: mech_authored.flt index 1\n"
        "Prepared skin selected: mech_authored.flt index -2\n";
    require(before.empty() && before_info == expected_info,
            "Explicit loader differs from merged develop's stdout/stderr messages");
    fs::rename(directory / "legacy", directory / "legacy-real");
#if defined(_WIN32)
    make_visual_test_junction(directory / "legacy", directory / "legacy-real");
#else
    fs::create_directory_symlink(directory / "legacy-real", directory / "legacy");
#endif
    std::string junction_info;
    const auto through_junction = capture_visual_stderr([&] {
        junction_info = capture_visual_stream(stdout, load_legacy);
    });
    require(through_junction == before && junction_info == before_info,
            "Explicit junction route changed loader messages");
    fs::rename(directory / "legacy/skin.tex", directory / "legacy/skin-hidden.tex");
    {
        VisualLogMarkers markers;
        const auto fallback = capture_visual_stderr([&] {
            capture_visual_stream(stdout, [&] {
                cc_mw3_re::PreparedModels loaded(legacy, legacy.materials);
                require(!loaded.resolve_skin("mech_authored.flt", 1) &&
                            !loaded.resolve_skin("mech_authored.flt", -2),
                        "Missing explicit skins did not use the primary texture");
            });
        });
        require(fallback == std::string{sdlfe::log::kMarker, 'W'} +
                                "Prepared skin fallback: mech_authored.flt index 1 missing or invalid; using primary\n",
                "Explicit skin fallback differs from merged develop's exact warning");
    }
    fs::rename(directory / "legacy/skin-hidden.tex", directory / "legacy/skin.tex");
    const auto must_throw = [&](const std::string &message, const std::string &expected_log = "") {
        bool failed = false;
        const auto diagnostics = capture_visual_stderr([&] {
            try {
                cc_mw3_re::PreparedModels loaded(legacy, legacy.materials);
            } catch (const std::exception &error) {
                failed = true;
                require(error.what() == message, "Explicit failure message changed");
            }
        });
        require(failed && diagnostics == expected_log,
                "Explicit failure was converted into pack fallback");
    };
    std::ofstream(directory / "legacy/model.mesh", std::ios::binary)
        << std::string(mesh_bytes.size(), '?');
    must_throw("Prepared visuals: unsupported mesh format");
    fs::remove(directory / "legacy/model.mesh");
    must_throw("platform::integrity::sha256_file: cannot open file: " +
               fs::u8path(legacy_path("model.mesh")).string());
    std::ofstream(directory / "legacy/model.mesh", std::ios::binary) << mesh_bytes;
    fs::remove(directory / "legacy/model.tex");
    must_throw("Cannot open prepared visual payload: " + legacy_path("model.tex"));
    std::ofstream(directory / "legacy/model.tex", std::ios::binary) << payloads.at("model.tex");
    // Normal and material open failures must also retain the old error text.
    fs::remove(directory / "legacy/model.nrm");
    must_throw("Cannot open prepared visual payload: " + legacy_path("model.nrm"));
    std::ofstream(directory / "legacy/model.nrm", std::ios::binary) << payloads.at("model.nrm");
    fs::remove(directory / "legacy/model.sfm");
    std::string material_error;
    try {
        fs::file_size(fs::u8path(legacy_path("model.sfm")));
    } catch (const fs::filesystem_error &error) {
        material_error = error.what();
    }
    require(!material_error.empty(), "Material metadata fixture was not missing");
    std::string material_info;
    material_info = capture_visual_stream(stdout, [&] { must_throw(material_error); });
    require(material_info == "Prepared normals loaded: mech_authored.flt, 1 images\n",
            "Explicit material failure changed merged develop's informational line");
    reset_catalog();

    write_pack("mixed-origin", Json::array({model}));
    sdlfe::CoreCriticalAssets mixed;
    const auto absent_normal = (directory / "explicit-absent.nrm").generic_string();
    mixed.normals.push_back({"authored", "0", absent_normal});
    register_selected_pack_visuals(directory.string(), {"mixed-origin"}, {}, mixed, messages);
    bool explicit_normal_failed = false;
    const auto mixed_log = capture_visual_stderr([&] {
        try {
            cc_mw3_re::PreparedModels loaded(mixed, mixed.materials);
        } catch (const std::exception &error) {
            explicit_normal_failed =
                error.what() == "Cannot open prepared visual payload: " + absent_normal;
        }
    });
    require(explicit_normal_failed && mixed_log.empty(),
            "Explicit normal override on a schema 3 model was turned into fallback");
};

const auto contract_regression = [&] {
    check_pack_visuals_selection_file();
    write_pack("order-first", Json::array({model}));
    write_pack("order-second", Json::array({model}));
    for (const bool bom_only : {false, true}) {
        fs::remove(directory / "visuals.txt");
        if (bom_only)
            write_visual_selection_bytes(directory / "visuals.txt", "\xef\xbb\xbf");
        const auto selection = mech3::read_pack_visuals_selection(directory.string());
        require(selection.present == bom_only && selection.ids.empty() &&
                    selection.problems.empty(),
                "Missing or BOM-only start selection was not empty");
        sdlfe::CoreCriticalAssets assets;
        std::vector<std::string> warnings;
        platform::prepared::register_pack_visuals(directory.string(), selection.ids, {}, assets,
                                                 warnings, true, selection.first_lines);
        require(assets.empty() && warnings.empty(), "Missing or BOM-only file enabled visuals");
    }
    write_pack("Alpha", Json::array({model}));
    bool case_preserved = false;
    for (const auto &entry : fs::directory_iterator(directory))
        case_preserved |= entry.path().filename() == "Alpha";
    if (case_preserved) {
        write_visual_selection_bytes(directory / "visuals.txt", "pack=alpha\n");
        const auto selection = mech3::read_pack_visuals_selection(directory.string());
        sdlfe::CoreCriticalAssets assets;
        std::vector<std::string> warnings;
        platform::prepared::register_pack_visuals(directory.string(), selection.ids, {}, assets,
                                                 warnings, true, selection.first_lines);
        require(assets.empty() && warnings.size() == 1 &&
                    warnings.front().rfind("pack-visuals-unknown:", 0) == 0 &&
                    warnings.front().find("(visuals.txt:1)") != std::string::npos,
                "Selection matched a folder with different case");
    } else
        std::puts("SKIP pack_visuals case: filesystem did not preserve Alpha");
#if defined(_WIN32)
    const std::string invalid_library(40000, 'x');
#else
    const std::string invalid_library;
#endif
    std::error_code absolute_error;
    (void)fs::absolute(fs::u8path(invalid_library), absolute_error);
    if (!invalid_library.empty() && absolute_error) {
        std::vector<std::string> warnings;
        const auto bindings = platform::prepared::select_pack_visuals(
            invalid_library, {"order-first"}, {}, warnings);
        require(bindings.empty() && warnings == std::vector<std::string>{
                    "mod-unreadable: Pack visuals: the pack library cannot be inspected; "
                    "no pack visuals selected"},
                "Absolute path failure escaped or leaked its path");
    } else
        std::puts("SKIP pack_visuals absolute: no unprivileged failure fixture on this host");
    auto gameplay_only = write_pack("gameplay-only", Json::array());
    gameplay_only.erase("visuals");
    std::ofstream(directory / "gameplay-only/pack.json") << gameplay_only.dump();
    auto bad = write_pack("bad-contract", Json::array({model}));
    bad["unknown-one"] = true;
    bad["unknown-two"] = true;
    std::ofstream(directory / "bad-contract/pack.json") << bad.dump();
    std::vector<std::string> messages;
    sdlfe::CoreCriticalAssets ordered;
    register_selected_pack_visuals(directory.string(), {"order-first", "order-second", "order-first"}, {},
                          ordered, messages);
    require(ordered.models.size() == 1 &&
                ordered.models.front().mesh ==
                    (directory / "order-first/model.mesh").generic_string() &&
                messages.size() == 1,
            "Repeated pack id did not retain its first place");
    messages.clear();
    sdlfe::CoreCriticalAssets none;
    register_selected_pack_visuals(directory.string(), {"gameplay-only"}, {}, none, messages);
    require(none.empty() && messages.empty(), "A pack without visuals produced a problem");
    messages.clear();
    register_selected_pack_visuals(directory.string(), {"bad-contract", "bad-contract"}, {}, none, messages);
    const bool one_problem =
        messages.size() == 1 && messages.front().rfind("manifest-unknown-field:", 0) == 0;
    messages.clear();
    register_selected_pack_visuals(directory.string(), {"absent-contract", "absent-contract"}, {}, none,
                          messages);
    const bool unknown =
        messages.size() == 1 && messages.front().rfind("pack-visuals-unknown:", 0) == 0 &&
        messages.front().find("(visuals.txt:1)") != std::string::npos;
    require(one_problem && unknown, "Contract 2: broken pack must log its own problem once; absent "
                                    "pack must use pack-visuals-unknown once");
    // A valid manifest whose gameplay mod.txt would not load: the content report clears the
    // source's `used` and the HUD selection leaves it out, so model/skin registration must
    // also skip it, name it once and let the next listed pack win.
    {
        auto document = write_pack("gameplay-broken", Json::array({model}));
        const std::string broken_text = "version=1.0\n";
        std::ofstream(directory / "gameplay-broken/gameplay/mod.txt", std::ios::binary)
            << broken_text;
        platform::integrity::Sha256 sha;
        sha.update(broken_text.data(), broken_text.size());
        document["files"]["gameplay/mod.txt"] = {{"sha256", sha.hex()},
                                                 {"bytes", broken_text.size()}};
        std::ofstream(directory / "gameplay-broken/pack.json") << document.dump();
    }
    messages.clear();
    sdlfe::CoreCriticalAssets gameplay_fallback;
    register_selected_pack_visuals(directory.string(), {"gameplay-broken", "order-second"}, {},
                                   gameplay_fallback, messages);
    require(gameplay_fallback.models.size() == 1 &&
                gameplay_fallback.models.front().mesh ==
                    (directory / "order-second/model.mesh").generic_string() &&
                messages.size() == 1 &&
                log_count(messages, "mod-invalid: Pack visuals gameplay-broken: skipped; its "
                                    "gameplay payload would not load") == 1,
            "A pack whose gameplay mod.txt would not load was registered or not named");
    for (const int schema : {0, 1, 2, 3, 4}) {
        const std::string id = "classification-" + std::to_string(schema);
        auto document = write_pack(id, Json::array({model}));
        const auto manifest = directory / id / "pack.json";
        if (schema == 0)
            fs::remove(manifest);
        else if (schema == 1 || schema == 2) {
            document["schema_version"] = schema;
            std::ofstream(manifest) << document.dump();
        } else if (schema == 3)
            std::ofstream(manifest) << "{";
        else {
            fs::remove(manifest);
            fs::create_directory(manifest);
        }
        messages.clear();
        sdlfe::CoreCriticalAssets classified;
        register_selected_pack_visuals(directory.string(), {id, id, "order-second"}, {},
                                       classified, messages);
        require(classified.models.size() == 1,
                "A non-installed or broken pack hid the next usable selection");
        const bool legacy_or_absent = schema <= 2;
        require(messages.size() == 1 &&
                    log_count(messages, "pack-visuals-unknown:") == (legacy_or_absent ? 1 : 0) &&
                    log_count(messages, "manifest-invalid:") == (legacy_or_absent ? 0 : 1),
                "Installed classification duplicated or misclassified a warning");
    }
#if defined(_WIN32)
    write_visual_selection_bytes(directory / "visuals.txt", "pack=order-first\n");
    const auto selection = mech3::read_pack_visuals_selection(directory.string());
    const auto held_directory = CreateFileW(directory.c_str(), FILE_LIST_DIRECTORY, 0, nullptr,
                                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    require(held_directory != INVALID_HANDLE_VALUE, "Cannot hold the library sharing fixture");
    struct CloseDirectory {
        HANDLE handle;
        ~CloseDirectory() { CloseHandle(handle); }
    } close_directory{held_directory};
    messages.clear();
    const auto unavailable = platform::prepared::select_pack_visuals(
        directory.string(), selection.ids, {}, messages);
    require(unavailable.empty() && messages.size() == 1 &&
                log_count(messages, "mod-unreadable:") == 1 &&
                log_count(messages, "pack-visuals-unknown:") == 0,
            "An unreadable library was reported as an unknown pack");
#endif
};

const auto log_regression = [&] {
    std::vector<std::string> selection_problems;
    std::string expected_problems;
    for (int index = 0; index < 14; ++index) {
        selection_problems.push_back("pack-visuals-unknown: Pack visuals absent-" +
                                     std::to_string(index) + ": pack is not installed");
        expected_problems += selection_problems.back() + "\n";
    }
    const auto reported = capture_visual_warning([&] {
        platform::prepared::log_pack_visuals(selection_problems);
    });
    require(reported == expected_problems,
            "Distinct pack problems were changed or counted as repeated messages");
    VisualLogMarkers markers;
    for (const auto &fault : {"invalid", "missing", "undeclared", "unsafe"}) {
        auto document = write_pack("code-check", Json::array({model}));
        std::string code;
        if (std::string(fault) == "invalid") {
            std::ofstream(directory / "code-check/pack.json") << "{";
            code = "manifest-invalid";
        } else if (std::string(fault) == "missing") {
            fs::remove(directory / "code-check/model.mesh");
            code = "file-missing";
        } else {
            if (std::string(fault) == "undeclared") {
                document["visuals"][0]["files"]["mesh"] = "not-in-file-table.mesh";
                code = "visual-file-undeclared";
            } else {
                document["visuals"][0]["files"]["mesh"] = "../escape.mesh";
                code = "path-unsafe";
            }
            std::ofstream(directory / "code-check/pack.json") << document.dump();
        }
        std::vector<std::string> messages;
        sdlfe::CoreCriticalAssets result;
        register_selected_pack_visuals(directory.string(), {"code-check"}, {}, result, messages);
        require(result.empty() && messages.size() == 1 &&
                    messages.front().rfind(code + ":", 0) == 0,
                "Refused pack diagnostic does not start with its manifest problem code");
        fs::remove_all(directory / "code-check");
    }
    write_pack("missing-material", Json::array({model}));
    std::vector<std::string> messages;
    sdlfe::CoreCriticalAssets missing_material;
    register_selected_pack_visuals(directory.string(), {"missing-material"}, {}, missing_material, messages);
    fs::remove(directory / "missing-material/model.sfm");
    const auto material_log = capture_visual_stderr([&] {
        cc_mw3_re::PreparedModels loaded(missing_material, missing_material.materials);
        require(loaded.empty(), "Missing pack material did not fall back");
    });
    require(material_log.rfind(std::string{sdlfe::log::kMarker, 'W'} +
                                  "file-missing: Pack visuals missing-material:", 0) == 0,
            "Missing pack material fallback lacks develop's warning level and problem code");
    sdlfe::LogOutput stamped;
    sdlfe::LineStamper('I').feed(material_log.data(), material_log.size(), 1.0, stamped);
    require(stamped.console.rfind("file-missing:", 0) == 0 &&
                stamped.problems.rfind("[1.000] W file-missing:", 0) == 0,
            "Pack problem code was lost from the console or stamped problems log");

#if defined(_WIN32)
    auto document = write_pack("late-skin", Json::array({model, skin}));
    fs::create_directory(directory / "late-skin/paint");
    fs::rename(directory / "late-skin/skin.tex", directory / "late-skin/paint/skin.tex");
    document["files"]["paint/skin.tex"] = document["files"]["skin.tex"];
    document["files"].erase("skin.tex");
    document["visuals"][1]["files"]["textures"] = "paint/skin.tex";
    std::ofstream(directory / "late-skin/pack.json") << document.dump();
    reset_catalog();
    sdlfe::CoreCriticalAssets late_skin;
    register_selected_pack_visuals(directory.string(), {"late-skin"}, {}, late_skin, messages);
    fs::rename(directory / "late-skin/paint", directory / "late-skin/paint-real");
    make_visual_test_junction(directory / "late-skin/paint", directory / "late-skin/paint-real");
    const auto skin_log = capture_visual_stderr([&] {
        cc_mw3_re::PreparedModels loaded(late_skin, late_skin.materials);
        require(!loaded.resolve_skin("mech_authored.flt", -2),
                "Schema 3 lazy skin followed a junction");
    });
    require(skin_log.rfind(std::string{sdlfe::log::kMarker, 'W'} +
                              "path-unsafe: Prepared skin fallback:", 0) == 0,
            "Refused pack skin lacks develop's warning level and path-unsafe prefix");
#endif
};

const auto size_regression = [&] {
    const auto folder = directory / "multi-gigabyte";
    auto document = write_pack("multi-gigabyte", Json::array());
    for (int index = 0; index < 9; ++index) {
        const auto name = "large-" + std::to_string(index) + ".tex";
        const auto file = folder / name;
        std::ofstream(file, std::ios::binary).close();
#if defined(_WIN32)
        const auto handle =
            CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        require(handle != INVALID_HANDLE_VALUE, "Cannot open sparse fixture");
        DWORD returned = 0;
        const auto sparse =
            DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
        CloseHandle(handle);
        require(sparse, "Cannot make sparse fixture");
#endif
        const uint64_t bytes = 300ULL * 1024 * 1024;
        fs::resize_file(file, bytes);
        document["files"][name] = {{"sha256", std::string(64, '0')}, {"bytes", bytes}};
        document["visuals"].push_back({{"kind", "model"},
                                       {"target", "mech-model:large" + std::to_string(index)},
                                       {"lod", 0},
                                       {"files", {{"mesh", "model.mesh"}, {"textures", name}}}});
    }
    std::ofstream(folder / "pack.json") << document.dump();
    std::vector<std::string> messages;
    sdlfe::CoreCriticalAssets selected;
    register_selected_pack_visuals(directory.string(), {"multi-gigabyte"}, {}, selected, messages);
    require(selected.models.size() == 9 && messages.empty(),
            "Multi-gigabyte pack with 300 MiB textures was refused by selection limits");
};

// Exact explicit log comparisons run before other fixtures consume develop's
// per-call-site repeat allowance. Production counters are never reset in tests.
for (const std::string name : {"explicit", "contract", "logs", "limits"}) {
    if (!rework_case.empty() && rework_case != name)
        continue;
    if (name == "explicit")
        explicit_regression();
    if (name == "contract")
        contract_regression();
    if (name == "logs")
        log_regression();
    if (name == "limits")
        size_regression();
    reset_catalog();
}
if (!rework_case.empty() && rework_case.rfind("review", 0) != 0 &&
    rework_case.rfind("skin_lod_", 0) != 0)
    return;
