const auto review_path = [&](const std::string &id, const std::string &file) {
    return (directory / id / file).generic_string();
};
const auto review_store = [&](Json &document, const std::string &id, const std::string &file,
                              const std::string &bytes) {
    fs::create_directories((directory / id / file).parent_path());
    std::ofstream(directory / id / file, std::ios::binary) << bytes;
    platform::integrity::Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    document["files"][file] = {{"bytes", bytes.size()}, {"sha256", hash.hex()}};
    std::ofstream(directory / id / "pack.json") << document.dump();
};
const auto review_error = [&](sdlfe::CoreCriticalAssets &options, const std::string &expected) {
    bool thrown = false;
    capture_visual_stderr([&] {
        try {
            cc_mw3_re::PreparedModels loaded(options, options.materials);
        } catch (const std::exception &error) {
            thrown = true;
            require(error.what() == expected, "Explicit error differs from develop");
        }
    });
    require(thrown, "Explicit error was swallowed by pack fallback");
};
auto bare_review_model = model;
bare_review_model["files"].erase("normals");
bare_review_model["files"].erase("materials");
const auto review_sparse = [&](const std::string &id, Json &document, const std::string &file,
                               uint64_t bytes) {
    const auto path = directory / id / file;
    std::ofstream(path, std::ios::binary).close();
#if defined(_WIN32)
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Cannot open sparse bound fixture");
    DWORD returned = 0;
    const auto sparse =
        DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    require(sparse, "Cannot create sparse bound fixture");
#endif
    fs::resize_file(path, bytes);
    document["files"][file] = {{"bytes", bytes}, {"sha256", std::string(64, '0')}};
};
const auto run_review_case = [&](int finding) {
    std::vector<std::string> messages;
    if (finding == 1) {
        auto document = write_pack("skeleton", Json::array({bare_review_model}));
        auto healthy = bare_review_model;
        healthy["target"] = "mech-model:healthy";
        healthy["files"]["mesh"] = "healthy.mesh";
        document["visuals"].push_back(healthy);
        review_store(document, "skeleton", "healthy.mesh", mesh_bytes);
        review_store(document, "skeleton", "model.mesh",
                     prepared_fixture::mesh(2, 0xffffffff, {0, 0, 1}, false, false, false,
                                            "missing_part", "panel"));
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"skeleton"}, {}, options, messages);
        cc_mw3_re::PreparedModels loaded(options, options.materials);
        prepared_fixture::DonorTree tree("", false);
        tree.asset->name = "mech_authored.flt";
        const auto context = tree.context();
        const auto diagnostics = capture_visual_warning([&] {
            require(!loaded.draw(context).replace, "Skeleton mismatch replaced the base model");
            require(!loaded.draw(context).replace && !loaded.has_binding(context),
                    "Failed skeleton model was not disabled for the session");
        });
        require(diagnostics.rfind("visual-skeleton-mismatch:", 0) == 0 &&
                    std::count(diagnostics.begin(), diagnostics.end(), '\n') == 1,
                "Skeleton mismatch did not report one coded warning");
        tree.asset->name = "mech_healthy.flt";
        require(loaded.draw(context).replace, "A skeleton failure disabled another prepared model");
        tree.asset->name = "mech_authored.flt";
        sdlfe::CoreCriticalAssets explicit_bad;
        explicit_bad.models.push_back({"authored", "0", review_path("skeleton", "model.mesh"),
                                       review_path("skeleton", "model.tex")});
        cc_mw3_re::PreparedModels explicit_loaded(explicit_bad);
        bool explicit_threw = false;
        try {
            explicit_loaded.draw(context);
        } catch (const std::exception &error) {
            explicit_threw = std::string(error.what())
                                 .find("Prepared source mech_authored.flt [batch 0.owner]") == 0;
        }
        require(explicit_threw, "Explicit skeleton mismatch stopped throwing");
        for (const std::string path : {"reference", "draw-donor", "headlight-donor"}) {
            auto donor_doc = write_pack("donor-" + path, Json::array({bare_review_model}));
            review_store(donor_doc, "donor-" + path, "model.mesh",
                         prepared_fixture::build_valid_v4_mesh());
            sdlfe::CoreCriticalAssets donor_options;
            register_selected_pack_visuals(directory.string(), {"donor-" + path}, {}, donor_options,
                                  messages);
            cc_mw3_re::PreparedModels donor_models(donor_options);
            prepared_fixture::DonorTree donor_tree("", true);
            donor_tree.asset->name = "mech_authored.flt";
            if (path == "reference")
                donor_tree.asset->nodes["larm"] = 2;
            else
                donor_tree.controls.at("torso")->source_asset =
                    std::make_shared<zcls::SourceAsset>();
            const auto warning = capture_visual_warning([&] {
                if (path == "headlight-donor")
                    require(
                        !donor_models.donor_headlight_socket(donor_tree.context(), "Torso_Twist"),
                        "Donor headlight mismatch did not fall back");
                else
                    require(!donor_models.draw(donor_tree.context()).replace,
                            "Donor mismatch did not fall back");
                require(!donor_models.has_binding(donor_tree.context()),
                        "Donor mismatch did not disable its model");
            });
            require(warning.rfind("visual-skeleton-mismatch:", 0) == 0 &&
                        std::count(warning.begin(), warning.end(), '\n') == 1,
                    "Donor mismatch warning was not singular and coded");
        }
    }
    if (finding == 2) {
        write_pack("origin", Json::array({bare_review_model}));
        sdlfe::CoreCriticalAssets pack;
        register_selected_pack_visuals(directory.string(), {"origin"}, {}, pack, messages);
        sdlfe::CoreCriticalAssets explicit_options;
        explicit_options.models.push_back({"authored", "0", review_path("origin", "model.mesh"),
                                           review_path("origin", "model.tex")});
        register_selected_pack_visuals("", {}, {}, explicit_options, messages);
        std::ofstream(directory / "origin/model.mesh", std::ios::binary)
            << std::string(mesh_bytes.size(), '?');
        review_error(explicit_options, "Prepared visuals: unsupported mesh format");
    }
    if (finding == 3) {
        write_pack("explicit-errors", Json::array({model}));
        for (const std::string fault :
             {"duplicate-skin", "invalid-skin", "empty-normal", "empty-material", "lost-normal",
              "lost-material", "lighting"}) {
            sdlfe::CoreCriticalAssets options;
            std::string expected;
            if (fault == "duplicate-skin" || fault == "invalid-skin") {
                const auto texture = review_path("explicit-errors", "skin.tex");
                options.skins.push_back(
                    {"authored", "0", texture, fault == "invalid-skin" ? 0 : 1});
                if (fault == "duplicate-skin")
                    options.skins.push_back(options.skins.front());
                expected = "Invalid or duplicate prepared skin selection";
            }
            if (fault == "empty-normal" || fault == "lost-normal") {
                options.normals.push_back(
                    {"authored", "0", fault == "empty-normal" ? "" : "absent.nrm"});
                expected = fault == "empty-normal"
                               ? "Cannot open prepared visual payload: "
                               : "A prepared normal-map selection has no matching model/LOD";
            }
            if (fault == "empty-material" || fault == "lost-material") {
                options.materials.push_back(
                    {"authored", "0", fault == "empty-material" ? "" : "absent.sfm"});
                expected = "A prepared surface-material selection has no matching model/LOD";
            }
            register_selected_pack_visuals(directory.string(), {"explicit-errors"}, {}, options, messages);
            if (fault == "lost-normal" || fault == "lost-material")
                std::ofstream(directory / "explicit-errors/model.mesh", std::ios::binary)
                    << std::string(mesh_bytes.size(), '?');
            if (fault == "lighting") {
                options.models.push_back({"other", "0",
                                          review_path("explicit-errors", "model.mesh"),
                                          review_path("explicit-errors", "model.tex")});
                options.normals.clear();
                options.materials.clear();
                options.lighting = "normal";
                expected = "Normal lighting requires --cc-model-normals";
            }
            if (fault == "empty-material") {
                bool failed = false;
                capture_visual_stderr([&] {
                    try {
                        cc_mw3_re::PreparedModels loaded(options, options.materials);
                    } catch (const fs::filesystem_error &) {
                        failed = true;
                    }
                });
                require(failed, "Empty explicit material path was swallowed");
            } else
                review_error(options, expected);
            std::ofstream(directory / "explicit-errors/model.mesh", std::ios::binary) << mesh_bytes;
        }
    }
    if (finding == 4) {
        write_pack("once", Json::array({model}));
        sdlfe::CoreCriticalAssets once;
        register_selected_pack_visuals(directory.string(), {"once"}, {}, once, messages);
        const auto once_source = once.models.front().pack_source;
        once_source->files->on_open_for_test = [&](const std::string &path) {
            if (path == review_path("once", "model.tex"))
                fs::remove(directory / "once/model.mesh");
        };
        cc_mw3_re::PreparedModels once_models(once, once.materials);
        once_source->files->on_open_for_test = {};
        require(once_models.loaded_assets().lods == 1 && once_source->files->payload_reads == 4,
                "A prepared pack mesh/sidecar was read more than once");

        auto document = write_pack("sidecar", Json::array({model}));
        fs::create_directory(directory / "sidecar/sub");
        fs::rename(directory / "sidecar/model.sfm", directory / "sidecar/sub/model.sfm");
        document["files"]["sub/model.sfm"] = document["files"]["model.sfm"];
        document["files"].erase("model.sfm");
        document["visuals"][0]["files"]["materials"] = "sub/model.sfm";
        std::ofstream(directory / "sidecar/pack.json") << document.dump();
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"sidecar"}, {}, options, messages);
        fs::rename(directory / "sidecar/sub", directory / "sidecar/original");
        fs::create_directory(directory / "outside-sidecar");
        std::ofstream(directory / "outside-sidecar/model.sfm") << "x";
#if defined(_WIN32)
        make_visual_test_junction(directory / "sidecar/sub", directory / "outside-sidecar");
#else
        fs::create_directory_symlink(directory / "outside-sidecar", directory / "sidecar/sub");
#endif
        const auto diagnostics = capture_visual_stderr([&] {
            cc_mw3_re::PreparedModels loaded(options, options.materials);
            require(loaded.empty(), "Linked sidecar model was not refused");
        });
        require(diagnostics.find("path-unsafe:") != std::string::npos,
                "Sidecar size was followed before strict open");
    }
    if (finding == 5) {
        write_pack("backend", Json::array({bare_review_model, skin}));
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"backend"}, {}, options, messages, false);
        require(options.empty() && platform::prepared::configured_skin_catalog()->empty() &&
                    messages.size() == 1 && messages.front().find("backend") != std::string::npos,
                "Unsupported backend admitted pack visuals and would stop SDL startup");
    }
    if (finding == 6) {
        write_pack("sharing", Json::array({bare_review_model}));
#if defined(_WIN32)
        const auto writer =
            CreateFileW(directory.c_str(), GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        require(writer != INVALID_HANDLE_VALUE, "Cannot create ancestor writer fixture");
#endif
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"sharing"}, {}, options, messages);
#if defined(_WIN32)
        CloseHandle(writer);
#endif
        require(options.models.size() == 1, "An ancestor writer blocked a valid pack");
        const auto files = options.models.front().pack_source->files;
        bool moved = false;
        files->on_open_for_test = [&](const std::string &) {
            if (moved)
                return;
            moved = true;
#if defined(_WIN32)
            const auto concurrent_writer =
                CreateFileW(directory.c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            require(concurrent_writer != INVALID_HANDLE_VALUE, "Guard blocked an ancestor writer");
            CloseHandle(concurrent_writer);
#endif
            fs::rename(directory / "sharing", directory / "sharing-original");
#if defined(_WIN32)
            make_visual_test_junction(directory / "sharing", directory / "sharing-original");
#else
            fs::create_directory_symlink(directory / "sharing-original", directory / "sharing");
#endif
        };
        const auto swapped = capture_visual_stderr([&] {
            cc_mw3_re::PreparedModels changed(options);
            require(changed.empty(), "Namespace swap did not reject pack snapshot");
        });
        if (swapped.find("path-unsafe:") == std::string::npos)
            std::printf("Swap diagnostic: %s", swapped.c_str());
        require(moved && swapped.find("path-unsafe:") != std::string::npos,
                "Ancestor swap was not detected while reads were shareable");
        files->on_open_for_test = {};
    }
    if (finding == 7) {
        platform::prepared::configured_skin_catalog() =
            std::make_shared<const platform::prepared::SkinCatalog>(platform::prepared::SkinCatalog{
                {"zz:explicit",
                 "Explicit",
                 "authored",
                 {review_path("order-z", "skin.tex"), review_path("order-z", "skin.tex")}}});
        auto many = Json::array();
        for (int i = 0; i < 12; ++i) {
            auto row = skin;
            row["name"] = "Paint " + std::to_string(i);
            many.push_back(row);
        }
        write_pack("order-z", many);
        auto last = skin;
        last["name"] = "Last";
        write_pack("order-a", Json::array({last}));
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"order-z", "order-a"}, {}, options, messages);
        const auto &catalog = *platform::prepared::configured_skin_catalog();
        require(catalog.size() == 14 && catalog.front().id == "zz:explicit" &&
                    catalog.back().name == "Last",
                "Pack skins shifted explicit identities or pack priority");
        for (int i = 0; i < 12; ++i)
            require(catalog[i + 1].name == "Paint " + std::to_string(i),
                    "Manifest skin order changed");
    }
    if (finding == 8) {
        auto first = Json::array();
        for (int i = 0; i < 350; ++i) {
            auto row = bare_review_model;
            row["target"] = "mech-model:m" + std::to_string(i);
            first.push_back(row);
        }
        write_pack("priority-first", first);
        auto tail = bare_review_model;
        tail["target"] = "mech-model:tail";
        first.push_back(tail);
        write_pack("priority-lower", first);
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"priority-first", "priority-lower"}, {}, options,
                              messages);
        require(options.models.size() == 351 && options.models.back().chassis == "tail",
                "Losing bindings exhausted the winning binding budget");
    }
    if (finding == 9) {
        write_pack("material-override", Json::array({model}));
        sdlfe::CoreCriticalAssets options;
        options.materials.push_back({"authored", "0", ""});
        register_selected_pack_visuals(directory.string(), {"material-override"}, {}, options, messages);
        bool thrown = false;
        capture_visual_stderr([&] {
            try {
                cc_mw3_re::PreparedModels loaded(options, options.materials);
            } catch (const fs::filesystem_error &) {
                thrown = true;
            }
        });
        require(thrown, "Explicit material override coverage: empty path was swallowed");
        const auto material_path = (directory / "explicit-material.sfm").generic_string();
        std::ofstream(fs::u8path(material_path), std::ios::binary) << materials;
        sdlfe::CoreCriticalAssets valid_override;
        valid_override.materials.push_back({"authored", "0", material_path});
        register_selected_pack_visuals(directory.string(), {"material-override"}, {}, valid_override,
                              messages);
        require(valid_override.materials.size() == 1 &&
                    valid_override.materials.front().path == material_path &&
                    !valid_override.models.front().pack_source->materials,
                "Pack material replaced an explicit override");
        cc_mw3_re::PreparedModels override_loaded(valid_override, valid_override.materials);
        require(override_loaded.loaded_assets().materials == 1 &&
                    valid_override.models.front().pack_source->files->payload_reads == 3,
                "Explicit material override was read through strict pack I/O");
        reset_catalog();
        write_pack("skin-first", Json::array({skin}));
        auto other_skin = skin;
        other_skin["files"]["textures"] = "other.tex";
        auto other_document = write_pack("skin-second", Json::array({other_skin}));
        review_store(other_document, "skin-second", "other.tex", prepared_fixture::textures());
        sdlfe::CoreCriticalAssets skins;
        messages.clear();
        register_selected_pack_visuals(directory.string(), {"skin-first", "skin-second"}, {}, skins,
                              messages);
        require(platform::prepared::configured_skin_catalog()->size() == 1 &&
                    platform::prepared::configured_skin_catalog()->front().textures[0] ==
                        review_path("skin-first", "skin.tex") &&
                    log_count(messages, "first model/name/LOD selection wins") == 1,
                "Skin conflict did not keep first file and name loser once");
        auto explicit_catalog = *platform::prepared::configured_skin_catalog();
        explicit_catalog.front().pack_files = {};
        explicit_catalog.front().textures = {review_path("skin-second", "other.tex"),
                                             review_path("skin-second", "other.tex")};
        platform::prepared::configured_skin_catalog() =
            std::make_shared<const platform::prepared::SkinCatalog>(explicit_catalog);
        register_selected_pack_visuals(directory.string(), {"skin-first"}, {}, skins, messages);
        require(platform::prepared::configured_skin_catalog()->size() == 1 &&
                    platform::prepared::configured_skin_catalog()->front().textures ==
                        explicit_catalog.front().textures,
                "A pack skin replaced an explicit catalogue winner");
        reset_catalog();
        auto rows = Json::array();
        for (int i = 0; i < 512; ++i) {
            auto row = bare_review_model;
            row["target"] = "mech-model:limit" + std::to_string(i);
            rows.push_back(row);
        }
        write_pack("binding-limit", rows);
        auto extra = bare_review_model;
        extra["target"] = "mech-model:overflow";
        write_pack("binding-overflow", Json::array({extra}));
        sdlfe::CoreCriticalAssets count;
        messages.clear();
        register_selected_pack_visuals(directory.string(), {"binding-limit", "binding-overflow"}, {}, count,
                              messages);
        require(count.models.size() == 512 &&
                    log_count(messages, "512-binding limit exceeded") == 1,
                "512-binding limit did not fail visibly");
        rows = Json::array();
        for (int i = 0; i < 129; ++i) {
            auto row = skin;
            row["name"] = "Limit " + std::to_string(i);
            rows.push_back(row);
        }
        write_pack("skin-limit", rows);
        sdlfe::CoreCriticalAssets skin_count;
        messages.clear();
        register_selected_pack_visuals(directory.string(), {"skin-limit"}, {}, skin_count, messages);
        require(platform::prepared::configured_skin_catalog()->size() == 128 &&
                    log_count(messages, "128-skin catalogue limit exceeded") == 1,
                "128-skin limit did not fail visibly");
        reset_catalog();
        rows = Json::array();
        auto large_document = write_pack("byte-limit", rows);
        for (int i = 0; i < 129; ++i) {
            const auto filename = "sparse-" + std::to_string(i) + ".tex";
            review_sparse("byte-limit", large_document, filename, 512ULL * 1024 * 1024);
            auto row = bare_review_model;
            row["target"] = "mech-model:bytes" + std::to_string(i);
            row["files"]["textures"] = filename;
            rows.push_back(row);
        }
        large_document["visuals"] = rows;
        std::ofstream(directory / "byte-limit/pack.json") << large_document.dump();
        sdlfe::CoreCriticalAssets byte_count;
        messages.clear();
        register_selected_pack_visuals(directory.string(), {"byte-limit"}, {}, byte_count, messages);
        require(byte_count.models.size() == 127 &&
                    log_count(messages, "64 GiB selected byte limit exceeded") == 2,
                "64 GiB limit did not fail visibly");
        // The same large lower-priority bindings must not consume any budget.
        auto winning_rows = rows;
        for (auto &row : winning_rows)
            row["files"]["textures"] = "model.tex";
        write_pack("byte-winners", winning_rows);
        auto tail = bare_review_model;
        tail["target"] = "mech-model:byte-tail";
        rows.push_back(tail);
        large_document["visuals"] = rows;
        std::ofstream(directory / "byte-limit/pack.json") << large_document.dump();
        sdlfe::CoreCriticalAssets byte_winners;
        messages.clear();
        register_selected_pack_visuals(directory.string(), {"byte-winners", "byte-limit"}, {}, byte_winners,
                              messages);
        require(byte_winners.models.size() == 130 &&
                    byte_winners.models.back().chassis == "byte-tail" &&
                    log_count(messages, "64 GiB selected byte limit exceeded") == 0,
                "Losing byte-heavy bindings exhausted the winning byte budget");
        write_pack("file-link", Json::array({bare_review_model}));
        sdlfe::CoreCriticalAssets file_link;
        register_selected_pack_visuals(directory.string(), {"file-link"}, {}, file_link, messages);
#if defined(_WIN32)
        make_visual_test_file_reparse(directory / "file-link/model.mesh");
#else
        fs::remove(directory / "file-link/model.mesh");
        fs::create_symlink(directory / "file-link/model.tex", directory / "file-link/model.mesh");
#endif
        const auto file_warning = capture_visual_stderr([&] {
            cc_mw3_re::PreparedModels linked(file_link);
            require(linked.empty(), "File reparse point was loaded");
        });
        require(file_warning.rfind("path-unsafe:", 0) == 0 &&
                    file_warning.find("file-missing") == std::string::npos,
                "File-link case degraded to missing-file coverage");
    }
};
if (rework_case.empty() || rework_case.rfind("review", 0) == 0) {
    for (int finding = 1; finding <= 9; ++finding) {
        if (!rework_case.empty() && rework_case != "review" + std::to_string(finding))
            continue;
        reset_catalog();
        run_review_case(finding);
    }
    reset_catalog();
    if (!rework_case.empty())
        return;
}
