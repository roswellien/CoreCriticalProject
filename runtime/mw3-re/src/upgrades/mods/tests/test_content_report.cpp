#include "check.h"
#include "command_capture.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <thread>

#include <nlohmann-json/json.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "gamez/zutil/zutl_path.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods.h"
#include "mech3/mods_menu.h"
#include "platform/sha256.hpp"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/content_report.h"
#include "upgrades/mods/pack_manifest.h"

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

void put(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct Library {
    const fs::path root = fs::path(MW3_TEST_TMP) / "content-report";
    const fs::path library = root / "library", install = root / "install", write = root / "write";

    Library() {
        fs::remove_all(root);
        fs::create_directories(library);
        fs::create_directories(install);
        // Only names and file tables are inspected. These are invented placeholders,
        // deliberately not decodable meshes or world archives.
        put(install / "zbd/mechlib/mech_thor.flt.json", "{}\n");
        put(install / "zbd/c1/gamez.zbd", "made-up world\n");
        put(install / "zbd/c1/readerm2.zbd", "made-up mission\n");
    }

    void pack(const std::string &id, Json manifest, std::map<std::string, std::string> files) {
        manifest["schema_version"] = 3;
        manifest["game_id"] = "mw3";
        manifest["id"] = id;
        manifest["name"] = "Pack " + id;
        manifest["version"] = "1.0.0";
        manifest["files"] = Json::object();
        for (const auto &[name, text] : files) {
            put(library / id / name, text);
            platform::integrity::Sha256 hash;
            hash.update(text.data(), text.size());
            manifest["files"][name] = {{"sha256", hash.hex()}, {"bytes", text.size()}};
        }
        put(library / id / "pack.json", manifest.dump());
    }

    std::string report() const {
        return mech3::content_report(install.generic_string(), write.generic_string(),
                                     library.generic_string(), "test-1.0");
    }
};

Json skin(const std::string &target = "mech-model:thor") {
    return {{"kind", "skin"},
            {"target", target},
            {"name", "Stripe"},
            {"files", {{"textures", "stripe.txt"}}}};
}

// The report never opens visual files, so one placeholder serves every role.
Json cockpit(const std::string &target = "mech-model:thor") {
    return {{"kind", "cockpit"},
            {"target", target},
            {"files", {{"mesh", "stripe.txt"}, {"textures", "stripe.txt"},
                       {"marks", "stripe.txt"}}}};
}

const Json &source(const Json &report, const std::string &id, const std::string &origin = "pack") {
    for (const auto &value : report["sources"])
        if (value["id"] == id && value["origin"] == origin)
            return value;
    static const Json missing = Json::object();
    EXPECT(false);
    return missing;
}

bool has_code(const Json &value, const std::string &code) {
    for (const auto &problem : value["problems"])
        if (problem["code"] == code)
            return true;
    return false;
}

std::map<std::string, std::string> snapshot(const fs::path &root) {
    std::map<std::string, std::string> files;
    for (const auto &entry : fs::recursive_directory_iterator(root)) {
        const auto path = entry.path().lexically_relative(root).generic_string();
        files[path] = entry.is_regular_file() ? read(entry.path()) : "<directory>";
    }
    return files;
}

// Walk the actual shared schema's object boundaries. This catches both missing
// required fields and accidental new output fields, including nested items.
void shape(const Json &value, const Json &schema, const Json &root) {
    if (schema.contains("$ref")) {
        shape(value, root.at(Json::json_pointer(schema["$ref"].get<std::string>().substr(1))),
              root);
        return;
    }
    if (schema.contains("type")) {
        const std::string type = schema["type"];
        EXPECT((type == "object" && value.is_object()) || (type == "array" && value.is_array()) ||
               (type == "string" && value.is_string()) ||
               (type == "boolean" && value.is_boolean()) ||
               (type == "integer" && value.is_number_integer()));
    }
    if (schema.contains("enum")) {
        bool found = false;
        for (const auto &choice : schema["enum"])
            found = found || choice == value;
        EXPECT(found);
    }
    if (value.is_object()) {
        if (value.contains("file") && value["file"].is_string())
            EXPECT(mech3::pack_relative_path_valid(value["file"].get<std::string>()));
        for (const auto &key : schema.value("required", Json::array()))
            EXPECT(value.contains(key.get<std::string>()));
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!schema.contains("properties") || !schema["properties"].contains(it.key())) {
                EXPECT(schema.value("additionalProperties", true));
                continue;
            }
            shape(it.value(), schema["properties"][it.key()], root);
        }
    }
    if (value.is_array() && schema.contains("items"))
        for (const auto &item : value)
            shape(item, schema["items"], root);
}
} // namespace

TEST(content_report_inventory_ticks_order_shape_and_read_only) {
    Library test;
    const std::string mod =
        "name=Gameplay\nmech=testmech tech=sphere mass=50 class=medium model=thor title=Test Mech\n"
        "weapon=ztestgun ammo=no tech=any title=Last Gun\n"
        "weapon=testgun ammo=no tech=any title=Test Gun\nia_world=c1 Map One\ncampaign=story.txt\n";
    test.pack("gameplay", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", mod},
               {"mod/zbd/dfn_testmech.zrd", "made-up definition"},
               {"mod/story.txt", "name=Story\nmission=c1 2\n"}});
    test.pack("visuals", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "made-up texture"}});
    test.pack("both", {{"gameplay", {{"root", "mod"}}}, {"visuals", Json::array({skin()})}},
              {{"mod/mod.txt", "name=Both\n"}, {"stripe.txt", "made-up texture"}});
    put(test.write / "mods/player/mod.txt",
        "name=Player \"quoted\"\nversion=2\nia_world=c1 Player Map\n");
    put(test.write / "mods/player/data.bin", "authored gameplay data");
    put(test.write / "campaigns/ia/mods.txt", "mod=gameplay\nmod=both\nmod=player\nmod=gameplay\n");
    put(test.write / "campaigns/mp/mods.txt", "mod=gameplay\n");
    put(test.write / "campaigns/gameplay~story/mods.txt", "mod=both\n");
    const auto before = snapshot(test.root);
    const auto mounts = zutl::mounts();
    const auto previous_library = mech3::mods_pack_library();
    const std::string bytes = test.report();
    const auto report = Json::parse(bytes);
    EXPECT(report["report_version"] == "1.4");
    EXPECT(report["sources"].size() == 4);
    EXPECT(source(report, "gameplay")["adds"]["mechs"][0]["name"] == "testmech");
    EXPECT(source(report, "gameplay")["adds"]["weapons"][0]["name"] == "testgun");
    EXPECT(source(report, "gameplay")["adds"]["campaigns"][0]["name"] == "gameplay~story");
    EXPECT(source(report, "gameplay")["adds"]["missions"][0]["name"] == "c1/2");
    EXPECT(source(report, "gameplay")["ticked_for"] == Json::array({"ia", "mp"}));
    EXPECT(source(report, "both")["ticked_for"] == Json::array({"gameplay~story", "ia"}));
    EXPECT(source(report, "visuals")["adds"]["skins"][0]["used"] == true);
    EXPECT(source(report, "visuals")["counts_for_multiplayer"] == false);
    EXPECT(source(report, "gameplay")["counts_for_multiplayer"] == true);
    EXPECT(source(report, "player", "player-mod")["counts_for_multiplayer"] == true);
    EXPECT(source(report, "player", "player-mod")["name"] == "Player \"quoted\"");
    EXPECT(report["sources"][0]["id"] == "both");
    EXPECT(report["sources"][3]["origin"] == "player-mod");
    EXPECT(bytes == test.report());
    EXPECT(snapshot(test.root) == before);
    EXPECT(zutl::mounts().mods == mounts.mods && zutl::mounts().write == mounts.write);
    EXPECT(mech3::mods_pack_library() == previous_library);
    const fs::path schema_path = fs::path(MW3_SOURCE_DIR).parent_path().parent_path() /
                                 "docs/packs/schemas/content-report-v1.schema.json";
    const auto schema = Json::parse(read(schema_path));
    shape(report, schema, schema);
}

TEST(content_report_errors_dependencies_targets_and_private_paths) {
    Library test;
    test.pack("clash", {{"gameplay", {{"root", "mod"}}}}, {{"mod/mod.txt", "name=Pack\n"}});
    put(test.write / "mods/clash/mod.txt", "name=Player\n");
    test.pack(
        "missing",
        {{"dependencies", Json::array({{{"id", "absent"}}})}, {"visuals", Json::array({skin()})}},
        {{"stripe.txt", "texture"}});
    test.pack("unknown",
              {{"visuals", Json::array({skin("mech-model:no_such_model"),
                                        {{"kind", "environment"},
                                         {"target", "world:nowhere"},
                                         {"files", {{"registry", "stripe.txt"}}}},
                                        {{"kind", "environment"},
                                         {"target", "mission:nowhere/1"},
                                         {"files", {{"registry", "stripe.txt"}}}}})}},
              {{"stripe.txt", "texture"}});
    test.pack("off", {{"gameplay", {{"root", "mod"}}}}, {{"mod/mod.txt", "name=Off\n"}});
    test.pack("needs-off", {{"dependencies", Json::array({{{"id", "off"}}})}}, {});
    test.pack("too-old",
              {{"dependencies", Json::array({{{"id", "off"}, {"min_version", "2.0.0"}}})}}, {});
    put(test.write / "mods/broken/mod.txt",
        "name=Broken\ncampaign=C:/private/player/secret.txt\nneeds=C:/private/dependency\n");
    auto report = Json::parse(test.report());
    EXPECT(has_code(source(report, "clash"), "pack-id-clash"));
    EXPECT(source(report, "clash")["used"] == false);
    EXPECT(source(report, "clash", "player-mod")["used"] == true);
    for (const auto &id : {"missing", "needs-off", "too-old"}) {
        EXPECT(has_code(source(report, id), "pack-dependency-missing"));
        EXPECT(source(report, id)["used"] == false);
    }
    EXPECT(has_code(source(report, "unknown"), "visual-target-unknown"));
    EXPECT(source(report, "unknown")["used"] == true);
    EXPECT(source(report, "unknown")["adds"]["skins"][0]["used"] == false);
    EXPECT(source(report, "unknown")["adds"]["visuals"][0]["used"] == false);
    EXPECT(source(report, "unknown")["adds"]["visuals"][0]["name"] ==
           "mission:nowhere/1/environment");
    EXPECT(has_code(source(report, "broken", "player-mod"), "mod-campaign-invalid"));
    for (const auto &value : report["sources"])
        for (const auto &problem : value["problems"]) {
            const std::string message = problem["message"];
            EXPECT(message.find("C:") == std::string::npos &&
                   message.find(test.root.generic_string()) == std::string::npos);
            EXPECT(message.find("/private") == std::string::npos);
        }
    put(test.write / "campaigns/ia/mods.txt", "mod=off\n");
    report = Json::parse(test.report());
    EXPECT(source(report, "needs-off")["used"] == true);
    EXPECT(source(report, "too-old")["used"] == false);

    test.pack("provider", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Provider\nworld=custom\nmech=custommech "
                               "tech=sphere mass=50 class=medium model=custommodel\n"},
               {"mod/zbd/custom/gamez.zbd", "invented world"},
               {"mod/zbd/custom/readerm2.zbd", "invented mission archive table placeholder"},
               {"mod/zbd/dfn_custommech.zrd", "invented definition"},
               {"mod/zbd/mechlib/mech_custommodel.flt.json", "{}"}});
    test.pack("dress",
              {{"visuals", Json::array({skin("mech-model:custommodel"),
                                        {{"kind", "environment"},
                                         {"target", "world:custom"},
                                         {"files", {{"registry", "stripe.txt"}}}},
                                        {{"kind", "environment"},
                                         {"target", "mission:custom/2"},
                                         {"files", {{"registry", "stripe.txt"}}}}})}},
              {{"stripe.txt", "registry"}});
    test.pack("chain", {{"dependencies", Json::array({{{"id", "missing"}}})}}, {});
    put(test.write / "campaigns/ia/mods.txt", "mod=provider\n");
    report = Json::parse(test.report());
    EXPECT(source(report, "dress")["adds"]["skins"][0]["used"] == true);
    for (const auto &item : source(report, "dress")["adds"]["visuals"])
        EXPECT(item["used"] == true);
    EXPECT(source(report, "chain")["used"] == false);
    put(test.write / "campaigns/ia/mods.txt", "");
    report = Json::parse(test.report());
    EXPECT(has_code(source(report, "dress"), "visual-target-unknown"));
    EXPECT(source(report, "dress")["adds"]["skins"][0]["used"] == false);
}

TEST(content_report_all_contract_examples_remain_reportable) {
    Library test;
    const fs::path fixtures =
        fs::path(MW3_SOURCE_DIR).parent_path().parent_path() / "tests/fixtures/packs";
    const auto expected = Json::parse(read(fixtures / "expected.json"));
    // Preserve each fixture's installed id; use a separate library when examples
    // reuse an id so the original defect is not obscured by a folder-name mismatch.
    for (const auto &group : {"valid", "broken"}) {
        for (const auto &fixture : fs::directory_iterator(fixtures / group)) {
            fs::remove_all(test.library);
            fs::create_directories(test.library);
            std::string id = "broken-json";
            try {
                id = Json::parse(read(fixture.path() / "pack.json")).value("id", id);
            } catch (const Json::exception &) {
            }
            fs::copy(fixture.path(), test.library / id, fs::copy_options::recursive);
            const auto report = Json::parse(test.report());
            EXPECT(report["sources"].size() == 1);
            if (std::string(group) == "broken") {
                const std::string name = fixture.path().filename().string();
                const std::string code = expected["broken"][name]["code"];
                if (code == "file-hash-mismatch") {
                    // The report checks sizes; install-time validation also hashes.
                    const auto manifest = Json::parse(read(fixture.path() / "pack.json"));
                    bool size_mismatch = false;
                    for (auto it = manifest["files"].begin(); it != manifest["files"].end(); ++it)
                        size_mismatch = size_mismatch || fs::file_size(fixture.path() / it.key()) !=
                                                             it.value()["bytes"].get<uint64_t>();
                    EXPECT(has_code(report["sources"][0], code) == size_mismatch);
                } else if (code == "cockpit-marks-invalid" ||
                           code == "cockpit-min-engine-missing") {
                    // Only the pack checks open the marks file and require
                    // min_engine_version; the runtime reads neither.
                    EXPECT(!has_code(report["sources"][0], code));
                } else if (code == "visual-field-forbidden") {
                    // A broken cockpit binding is dropped on its own; the pack is used.
                    EXPECT(has_code(report["sources"][0], code));
                    EXPECT(report["sources"][0]["used"] == true);
                } else if (code == "hud-artwork-duplicate" || code == "hud-name-unknown" ||
                           code == "hud-registry-invalid" || code == "hud-registry-unsupported" ||
                           code == "hud-resource-invalid") {
                    EXPECT(report["report_version"] == "1.4");
                    EXPECT(report.contains("hud"));
                    EXPECT(has_code(report["sources"][0], code));
                    EXPECT(report["sources"][0]["used"] == true);
                } else {
                    EXPECT(has_code(report["sources"][0], code));
                }
            }
        }
    }
}

TEST(content_report_rejects_missing_library_and_missing_arguments) {
    Library test;
    fs::remove_all(test.library);
    bool rejected = false;
    try {
        test.report();
    } catch (const std::exception &) {
        rejected = true;
    }
    EXPECT(rejected);
    rejected = false;
    try {
        mech3::content_report(test.install.generic_string(), "", "missing", "test");
    } catch (const std::exception &) {
        rejected = true;
    }
    EXPECT(rejected);
}

TEST(content_report_leaves_payload_hashing_to_install) {
    Library test;
    test.pack("metadata-only",
              {{"visuals", Json::array({skin()})}, {"gameplay", {{"root", "mod"}}}},
              {{"stripe.txt", "original"},
               {"mod/mod.txt",
                "name=Metadata\nmech=metadata_mech tech=sphere mass=50 class=medium model=thor\n"},
               {"mod/zbd/mechlib.zbd", "invented model archive"}});
    // Keep the declared size while changing every byte. Opening and hashing the
    // payload here would reject it, whereas the report must only inspect metadata.
    put(test.library / "metadata-only/stripe.txt", "modified");
    const auto report = Json::parse(test.report());
    EXPECT(!has_code(source(report, "metadata-only"), "file-hash-mismatch"));
    EXPECT(source(report, "metadata-only")["used"] == true);
    EXPECT(source(report, "metadata-only")["adds"]["mechs"][0]["used"] == true);
#if defined(_WIN32)
    {
        // Exclusive handles permit metadata queries but refuse attempts by the
        // report to open texture or model payload contents.
        struct PayloadLock {
            HANDLE handle;
            explicit PayloadLock(const fs::path &path)
                : handle(CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr)) {}
            ~PayloadLock() {
                if (handle != INVALID_HANDLE_VALUE)
                    CloseHandle(handle);
            }
        } texture(test.library / "metadata-only/stripe.txt"),
            archive(test.library / "metadata-only/mod/zbd/mechlib.zbd");
        EXPECT(texture.handle != INVALID_HANDLE_VALUE && archive.handle != INVALID_HANDLE_VALUE);
        const auto locked_report = Json::parse(test.report());
        EXPECT(source(locked_report, "metadata-only")["used"] == true);
        EXPECT(source(locked_report, "metadata-only")["adds"]["mechs"][0]["used"] == true);
        EXPECT(source(locked_report, "metadata-only")["problems"].empty());
    }
#endif
    mech3::PackManifestReadOptions options;
    options.verify_payload_hashes = true;
    const auto checked =
        mech3::read_pack_manifest((test.library / "metadata-only").generic_string(), options);
    bool hash_mismatch = false;
    for (const auto &problem : checked.problems)
        hash_mismatch = hash_mismatch || problem.code == "file-hash-mismatch";
    EXPECT(hash_mismatch);

    // A size mismatch must remain visible even with hashing off.
    put(test.library / "metadata-only/stripe.txt", "different length");
    EXPECT(has_code(source(Json::parse(test.report()), "metadata-only"), "file-hash-mismatch"));
}

TEST(content_report_manifest_directory_walk_is_bounded) {
    Library test;
    test.pack("bounded", Json::object(), {{"one.dat", "one"}, {"two.dat", "two"}});
    const auto folder = (test.library / "bounded").generic_string();
    mech3::PackManifestReadOptions options;
    options.directory_entry_limit = 3; // pack.json and the two payload files
    EXPECT(mech3::read_pack_manifest(folder, options).usable());
    // Empty directories count too: otherwise an enormous empty tree could hang
    // the report despite containing only a small number of actual files.
    fs::create_directories(test.library / "bounded/empty");
    const auto limited = mech3::read_pack_manifest(folder, options);
    EXPECT(!limited.usable());
    EXPECT(limited.problems.size() == 1);
    if (!limited.problems.empty()) {
        EXPECT(limited.problems[0].code == "manifest-invalid");
        EXPECT(limited.problems[0].message.find("directory entry limit") != std::string::npos);
    }
}

TEST(content_report_campaign_items_use_runtime_entry_ids) {
    Library test;
    test.pack("campaign-pack", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Pack campaign\ncampaign=First.txt\n"},
               {"mod/First.txt", "name=The First Campaign\nmission=c1 2\n"}});
    test.pack("broken-campaign", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Broken Campaign\ncampaign=Missing.txt\n"}});
    put(test.write / "mods/whole/mod.txt", "name=Whole Mod Campaign\nkind=campaign\n");
    put(test.write / "mods/copy/mod.txt", "name=Copied Campaign\nbase=mw3\n");
    put(test.write / "mods/both/mod.txt", "name=Both Kinds\nkind=campaign\nbase=mw3\n");
    put(test.write / "campaigns/campaign-pack~First/mods.txt", "mod=whole\nmod=campaign-pack\n");
    put(test.write / "campaigns/whole/mods.txt", "mod=campaign-pack\n");
    const auto report = Json::parse(test.report());
    const auto &pack_campaigns = source(report, "campaign-pack")["adds"]["campaigns"];
    EXPECT(pack_campaigns[0]["name"] == "campaign-pack~First");
    EXPECT(pack_campaigns[0]["title"] == "The First Campaign");
    EXPECT(source(report, "campaign-pack")["adds"]["missions"][0]["name"] == "c1/2");
    for (const auto &id : {"whole", "copy", "both"}) {
        const auto &value = source(report, id, "player-mod");
        const auto campaigns = value["adds"].value("campaigns", Json::array());
        EXPECT(campaigns.size() == 1);
        if (!campaigns.empty()) {
            EXPECT(campaigns[0]["name"] == id);
            EXPECT(campaigns[0]["title"] == value["name"]);
            EXPECT(campaigns[0]["used"] == true);
        }
    }
    EXPECT(source(report, "copy", "player-mod")["ticked_for"].empty());
    EXPECT(source(report, "both", "player-mod")["ticked_for"].empty());
    const auto &broken = source(report, "broken-campaign");
    EXPECT(broken["adds"]["campaigns"][0]["name"] == "broken-campaign~Missing");
    EXPECT(broken["adds"]["campaigns"][0]["title"] == "Broken Campaign");
    EXPECT(broken["adds"]["campaigns"][0]["used"] == false);
    EXPECT(has_code(broken, "mod-campaign-invalid"));

    struct RestoreLibrary {
        std::string before = mech3::mods_pack_library();
        ~RestoreLibrary() { mech3::mods_pack_library() = before; }
    } restore;
    mech3::mods_pack_library() = test.library.generic_string();
    const auto runtime_entries = mech3::campaign_entries(test.write.generic_string());

    std::set<std::string> entry_ids = {"mw3", "ia", "mp"};
    for (const auto &value : report["sources"])
        for (const auto &campaign : value["adds"].value("campaigns", Json::array())) {
            entry_ids.insert(campaign["name"].get<std::string>());
            const auto *entry =
                mech3::find_entry(runtime_entries, campaign["name"].get<std::string>());
            EXPECT(entry != nullptr);
            if (entry) {
                EXPECT(campaign["title"] == entry->name);
                EXPECT(campaign["used"] == entry->error.empty());
            }
        }
    for (const auto &value : report["sources"]) {
        if (!value["adds"].contains("campaigns"))
            continue;
        for (const auto &tick : value["ticked_for"])
            EXPECT(entry_ids.count(tick.get<std::string>()) == 1);
    }
}

TEST(content_report_limits_untrusted_text) {
    Library test;
    const std::string oversized = "#" + std::string(1024 * 1024, 'x') + "\n";
    put(test.write / "mods/big-mod/mod.txt", "name=Big mod\n" + oversized);
    put(test.write / "mods/big-campaign/mod.txt", "name=Big campaign\ncampaign=story.txt\n");
    put(test.write / "mods/big-campaign/story.txt", "name=Story\nmission=c1 2\n" + oversized);
    test.pack("big-pack-campaign", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Big pack campaign\ncampaign=story.txt\n"},
               {"mod/story.txt", "name=Story\nmission=c1 2\n" + oversized}});
    put(test.write / "mods/big-ticks/mod.txt", "name=Big ticks\nkind=campaign\n");
    put(test.write / "campaigns/big-ticks/mods.txt", "mod=big-ticks\n" + oversized);
    const auto report = Json::parse(test.report());
    EXPECT(source(report, "big-mod", "player-mod")["used"] == false);
    EXPECT(has_code(source(report, "big-mod", "player-mod"), "mod-text-unreadable"));
    for (const auto &id : {"big-campaign", "big-pack-campaign"}) {
        const auto &value =
            source(report, id, std::string(id) == "big-campaign" ? "player-mod" : "pack");
        EXPECT(has_code(value, "mod-campaign-invalid"));
        EXPECT(value["adds"]["campaigns"][0]["used"] == false);
    }
    EXPECT(has_code(source(report, "big-ticks", "player-mod"), "mod-ticks-unreadable"));
    EXPECT(source(report, "big-ticks", "player-mod")["used"] == false);
    EXPECT(source(report, "big-ticks", "player-mod")["ticked_for"].empty());
    const std::string prefix = "name=Boundary\n#";
    put(test.write / "mods/big-mod/mod.txt",
        prefix + std::string(1024 * 1024 - prefix.size(), 'x'));
    const auto boundary = Json::parse(test.report());
    EXPECT(source(boundary, "big-mod", "player-mod")["used"] == true);
    EXPECT(!has_code(source(boundary, "big-mod", "player-mod"), "mod-text-unreadable"));
}

TEST(content_report_bounds_player_directory_walk) {
    Library test;
    put(test.write / "mods/tree/mod.txt", "name=Tree\n");
    for (size_t i = 0; i < mech3::kPackDirectoryEntryLimit; ++i)
        fs::create_directory(test.write / "mods/tree" / ("empty-" + std::to_string(i)));
    const auto report = Json::parse(test.report());
    EXPECT(has_code(source(report, "tree", "player-mod"), "mod-unreadable"));
    EXPECT(source(report, "tree", "player-mod")["used"] == false);
}

TEST(content_report_refuses_player_directory_links) {
    Library test;
    put(test.write / "mods/linked/mod.txt", "name=Linked\n");
    put(test.root / "outside/payload.bin", "invented external payload");
    const fs::path junction = test.write / "mods/linked/alias";
    const fs::path target = test.root / "outside";
#if defined(_WIN32)
    // A directory junction needs no symbolic-link privilege. Both paths belong
    // to this test's private scratch tree, and cleanup removes only the junction.
    const std::string command =
        "mklink /J \"" + junction.string() + "\" \"" + target.string() + "\" >nul";
    const bool created = std::system(command.c_str()) == 0;
#else
    std::error_code link_error;
    fs::create_directory_symlink(target, junction, link_error);
    const bool created = !link_error;
#endif
    EXPECT(created);
    if (!created)
        return;
    struct Unlink {
        fs::path path;
        ~Unlink() {
#if defined(_WIN32)
            RemoveDirectoryW(path.c_str());
#else
            std::error_code error;
            fs::remove(path, error);
#endif
        }
    } cleanup{junction};
    const auto report = Json::parse(test.report());
    EXPECT(has_code(source(report, "linked", "player-mod"), "mod-unreadable"));
    EXPECT(source(report, "linked", "player-mod")["used"] == false);
    EXPECT(read(target / "payload.bin") == "invented external payload");
}

TEST(content_report_unicode_paths_stay_source_local) {
    Library test;
    const auto unicode_mod = test.write / "mods" / fs::u8path("mod-\xce\xb1-\xf0\x9f\x8c\x9e");
    put(unicode_mod / "mod.txt", "name=Unicode\nkind=campaign\n");
    test.pack("unicode-pack", Json::object(), {{"payload.dat", "data"}});
    put(test.library / "unicode-pack" / fs::u8path("\xf0\x9f\x8c\x9e.dat"), "undeclared");
    auto report = Json::parse(test.report());
    EXPECT(source(report, "mod-\xce\xb1-\xf0\x9f\x8c\x9e", "player-mod")["used"] == true);
    EXPECT(has_code(source(report, "unicode-pack"), "file-undeclared"));
#if defined(_WIN32)
    std::printf("content-report test active code page: %u\n", GetACP());
    std::wstring invalid = L"invalid-";
    invalid.push_back(static_cast<wchar_t>(0xd800));
    invalid += L".dat";
    put(unicode_mod / invalid, "unrepresentable filename");
    put(test.library / "unicode-pack" / invalid, "unrepresentable pack filename");
    bool completed = false;
    try {
        report = Json::parse(test.report());
        completed = true;
    } catch (const std::exception &) {
    }
    EXPECT(completed);
    if (completed) {
        EXPECT(has_code(source(report, "mod-\xce\xb1-\xf0\x9f\x8c\x9e", "player-mod"),
                        "mod-path-unrepresentable"));
        EXPECT(has_code(source(report, "unicode-pack"), "path-unsafe"));
        EXPECT(source(report, "unicode-pack")["used"] == false);
    }
#endif
}

TEST(content_report_campaign_owner_enables_its_visuals) {
    Library test;
    const Json visual = {{"kind", "environment"},
                         {"target", "world:custom"},
                         {"needs_gameplay", true},
                         {"files", {{"registry", "visual.txt"}}}};
    test.pack("owner", {{"gameplay", {{"root", "mod"}}}, {"visuals", Json::array({visual})}},
              {{"mod/mod.txt", "name=Owner\nkind=campaign\nworld=custom\n"},
               {"mod/zbd/custom/gamez.zbd", "invented world"},
               {"visual.txt", "registry"}});
    auto dependent_visual = visual;
    dependent_visual.erase("needs_gameplay");
    test.pack("dress-owner",
              {{"dependencies", Json::array({{{"id", "owner"}}})},
               {"visuals", Json::array({dependent_visual})}},
              {{"visual.txt", "registry"}});
    put(test.write / "mods/copy-owner/mod.txt", "name=Copied owner\nbase=mw3\nworld=copied\n");
    put(test.write / "mods/copy-owner/zbd/copied/gamez.zbd", "invented world");
    dependent_visual["target"] = "world:copied";
    test.pack("dress-copy", {{"visuals", Json::array({dependent_visual})}},
              {{"visual.txt", "registry"}});
    // Visual-only dependency cycles are explicitly accepted, not an error.
    test.pack("cycle-a", {{"dependencies", Json::array({{{"id", "cycle-b"}}})}}, {});
    test.pack("cycle-b", {{"dependencies", Json::array({{{"id", "cycle-a"}}})}}, {});
    const auto report = Json::parse(test.report());
    const auto &owner = source(report, "owner");
    EXPECT(owner["ticked_for"].empty());
    EXPECT(owner["adds"]["visuals"][0]["used"] == true);
    EXPECT(!has_code(owner, "visual-target-unknown"));
    EXPECT(source(report, "dress-owner")["used"] == true);
    EXPECT(source(report, "dress-owner")["adds"]["visuals"][0]["used"] == true);
    EXPECT(source(report, "dress-copy")["adds"]["visuals"][0]["used"] == true);
    EXPECT(source(report, "copy-owner", "player-mod")["ticked_for"].empty());
    EXPECT(source(report, "cycle-a")["used"] == true &&
           source(report, "cycle-a")["problems"].empty());
    EXPECT(source(report, "cycle-b")["used"] == true &&
           source(report, "cycle-b")["problems"].empty());
}

TEST(content_report_declared_missing_executable_is_rejected) {
    Library test;
    test.pack("missing-executable", Json::object(), {{"helper.cmd", "not executable content"}});
    fs::remove(test.library / "missing-executable/helper.cmd");
    const auto value = source(Json::parse(test.report()), "missing-executable");
    EXPECT(has_code(value, "payload-executable"));
    EXPECT(has_code(value, "file-missing"));
}

TEST(content_report_needs_gameplay_and_mod_row_problems_are_enforced) {
    Library test;
    auto visual = skin();
    visual["needs_gameplay"] = true;
    test.pack("assets", {{"gameplay", {{"root", "mod"}}}, {"visuals", Json::array({visual})}},
              {{"mod/mod.txt", "name=Assets\n"}, {"stripe.txt", "texture"}});
    put(test.write / "mods/broken-rows/mod.txt",
        "name=Broken rows\nmech=invalid\nweapon=invalid\nworld=../bad\nia_world=missing Bad Map\n");
    auto report = Json::parse(test.report());
    EXPECT(source(report, "assets")["adds"]["skins"][0]["used"] == false);
    for (const auto &code :
         {"mod-mech-invalid", "mod-weapon-invalid", "mod-world-invalid", "mod-map-invalid"})
        EXPECT(has_code(source(report, "broken-rows", "player-mod"), code));
    put(test.write / "campaigns/ia/mods.txt", "mod=assets\n");
    report = Json::parse(test.report());
    EXPECT(source(report, "assets")["adds"]["skins"][0]["used"] == true);
}

TEST(content_report_source_row_and_text_totals_are_bounded) {
    Library test;
    const std::map<std::string, std::string> rows = {{"campaign", "x.txt"},
                                                     {"world", "custom"},
                                                     {"ia_world", "c1 Map"},
                                                     {"mech", "invalid"},
                                                     {"weapon", "invalid"}};
    for (const auto &[key, value] : rows) {
        std::string text = "name=Too many rows\n";
        for (int i = 0; i < 1025; ++i)
            text += key + "=" + value + "\n";
        put(test.write / "mods" / ("rows-" + key) / "mod.txt", text);
        put(test.write / "mods" / ("rows-" + key) / "x.txt", "name=Small\nmission=c1 2\n");
    }
    std::string declarations = "name=Too much text\n";
    for (int i = 0; i < 17; ++i) {
        const auto name = "story" + std::to_string(i) + ".txt";
        declarations += "campaign=" + name + "\n";
        const std::string prefix = "name=Story\nmission=c1 2\n#";
        put(test.write / "mods/text-total" / name,
            prefix + std::string(1024 * 1024 - prefix.size(), 'x'));
    }
    put(test.write / "mods/text-total/mod.txt", declarations);
    const auto report = Json::parse(test.report());
    for (const auto &[key, value] : rows) {
        const auto &item = source(report, "rows-" + key, "player-mod");
        EXPECT(item["used"] == false);
        EXPECT(item["problems"].size() == 1);
        EXPECT(has_code(item, "mod-report-limit"));
        if (!item["problems"].empty())
            EXPECT(item["problems"][0]["message"].get<std::string>().find("1024") !=
                   std::string::npos);
    }
    const auto &total = source(report, "text-total", "player-mod");
    EXPECT(total["used"] == false);
    EXPECT(total["problems"].size() == 1);
    EXPECT(has_code(total, "mod-report-limit"));
    if (!total["problems"].empty())
        EXPECT(total["problems"][0]["message"].get<std::string>().find("16 MiB") !=
               std::string::npos);
}

TEST(content_report_repeated_rows_are_removed_before_items) {
    Library test;
    std::string text = "name=Repeated campaign\n";
    for (int i = 0; i < 16; ++i)
        text += "campaign=story.txt\n";
    put(test.write / "mods/repeats/mod.txt", text);
    const std::string prefix = "name=Story\nmission=c1 2\n#";
    put(test.write / "mods/repeats/story.txt",
        prefix + std::string(1024 * 1024 - prefix.size(), 'x'));
    const auto item = source(Json::parse(test.report()), "repeats", "player-mod");
    EXPECT(item["used"] == true);
    EXPECT(item["adds"]["campaigns"].size() == 1);
    EXPECT(item["adds"]["missions"].size() == 1);
    EXPECT(item["problems"].empty());
}

TEST(content_report_caps_distinct_mission_items) {
    Library test;
    std::string declarations = "name=Many missions\n";
    for (int i = 0; i < 42; ++i) {
        const auto name = "story" + std::to_string(i) + ".txt";
        declarations += "campaign=" + name + "\n";
        std::string text = "name=Story\n";
        for (int mission = 1; mission <= 99; ++mission)
            text += "mission=w" + std::to_string(i) + " " + std::to_string(mission) + "\n";
        put(test.write / "mods/items" / name, text);
    }
    put(test.write / "mods/items/mod.txt", declarations);
    const auto item = source(Json::parse(test.report()), "items", "player-mod");
    EXPECT(item["used"] == false);
    EXPECT(item["problems"].size() == 1);
    EXPECT(has_code(item, "mod-report-limit"));
    if (!item["problems"].empty())
        EXPECT(item["problems"][0]["message"].get<std::string>().find("4096") != std::string::npos);
}

TEST(content_report_bounds_total_metadata_lookups) {
    Library test;
    std::string text = "name=Many missing worlds\n";
    for (int i = 0; i < 1024; ++i)
        text += "world=w" + std::to_string(i) + "\n";
    put(test.write / "mods/lookups/mod.txt", text);
    for (int i = 0; i < 512; ++i)
        put(test.write / "mods/lookups/zbd" / ("unused" + std::to_string(i)), "placeholder");
    const auto item = source(Json::parse(test.report()), "lookups", "player-mod");
    EXPECT(item["used"] == false);
    EXPECT(item["adds"].empty());
    EXPECT(item["problems"].size() == 1);
    EXPECT(has_code(item, "mod-report-limit"));
    if (!item["problems"].empty())
        EXPECT(item["problems"][0]["message"].get<std::string>().find("131072") !=
               std::string::npos);
}

TEST(content_report_campaign_cache_keeps_invalid_paths_invalid) {
    Library test;
    put(test.write / "mods/aliases/mod.txt",
        "name=Aliases\ncampaign=folder/../story.txt\ncampaign=story.txt\n");
    put(test.write / "mods/aliases/story.txt", "name=Story\nmission=c1 2\n");
    const auto item = source(Json::parse(test.report()), "aliases", "player-mod");
    EXPECT(has_code(item, "mod-campaign-invalid"));
    EXPECT(item["adds"].contains("missions"));
    if (item["adds"].contains("missions") && !item["adds"]["missions"].empty())
        EXPECT(item["adds"]["missions"][0]["used"] == true);
}

TEST(content_report_accepts_all_runtime_mission_archive_forms) {
    Library test;
    for (const auto &suffix : {".zbd", ".zbd.entries", ".zip"}) {
        fs::remove(test.install / "zbd/c1/readerm2.zbd");
        fs::remove(test.install / "zbd/c1/readerm2.zbd.entries");
        fs::remove(test.install / "zbd/c1/readerm2.zip");
        put(test.install / (std::string("zbd/c1/readerm2") + suffix), "invented archive metadata");
        test.pack("mission-visual",
                  {{"visuals", Json::array({{{"kind", "environment"},
                                             {"target", "mission:c1/2"},
                                             {"files", {{"registry", "environment.txt"}}}}})}},
                  {{"environment.txt", "registry"}});
        const auto item = source(Json::parse(test.report()), "mission-visual");
        EXPECT(item["adds"]["visuals"][0]["used"] == true);
        EXPECT(!has_code(item, "visual-target-unknown"));
    }
}

// Contract 3, "Missions": campaigns are judged whole, and a source without a complete one
// lists the missions in its own worlds. World archives are never opened, so "x" stands in.
namespace {
// A player mod: its mod.txt, then placeholder files by path.
void mission_mod(const Library &test, const std::string &id, const std::string &rows,
                 const std::vector<std::string> &placeholders = {}) {
    const fs::path folder = test.write / "mods" / id;
    put(folder / "mod.txt", "name=" + id + "\n" + rows);
    for (const auto &file : placeholders)
        put(folder / fs::u8path(file), "x");
}

// What a world needs to load: its world file and a loose build script, then its missions.
std::vector<std::string> world_files(const std::string &world, const std::vector<int> &missions) {
    std::vector<std::string> files = {world + ".gs", "zbd/" + world + "/gamez.zbd"};
    for (const int number : missions)
        files.push_back("zbd/" + world + "/readerm" + std::to_string(number) + ".zbd");
    return files;
}

void campaign_file(const Library &test, const std::string &id, const std::string &file,
                   const std::vector<std::string> &missions) {
    std::string text = "name=Story\n";
    for (const auto &mission : missions)
        text += "mission=" + mission + "\n";
    put(test.write / "mods" / id / file, text);
}

// One kind of item as "name+|" when used and "name-|" when not, in the report's order. A
// repeated item shows twice.
std::string items_text(const Json &value, const std::string &kind) {
    std::string text;
    for (const auto &item : value["adds"].value(kind, Json::array()))
        text += item["name"].get<std::string>() + (item["used"].get<bool>() ? "+|" : "-|");
    return text;
}

Json problems_with(const Json &value, const std::string &code) {
    Json found = Json::array();
    for (const auto &problem : value["problems"])
        if (problem["code"] == code)
            found.push_back(problem);
    return found;
}

// The message of the source's only broken campaign.
std::string campaign_message(const Json &value) {
    const auto problems = problems_with(value, "mod-campaign-invalid");
    EXPECT(problems.size() == 1);
    if (problems.size() != 1)
        return "";
    EXPECT(problems[0]["severity"] == "error");
    return problems[0]["message"];
}

Json mod_report(const Library &test, const std::string &id = "m") {
    return source(Json::parse(test.report()), id, "player-mod");
}

// interp.zbd's name table: a signature, a version, the script count, then 128 bytes a name.
std::string interp_table(const std::vector<std::string> &names, uint32_t count,
                         uint32_t signature = 0x08971119u) {
    const uint32_t header[3] = {signature, 7, count};
    std::string bytes(reinterpret_cast<const char *>(header), sizeof header);
    for (const auto &name : names) {
        std::string entry = name;
        entry.resize(128, '\0');
        bytes += entry;
    }
    return bytes;
}

// A directory link inside the test's scratch tree. A junction needs no Windows privilege.
struct DirectoryLink {
    fs::path link;
    bool created = false;
    DirectoryLink(const fs::path &at, const fs::path &target) : link(at) {
        fs::create_directories(at.parent_path());
        fs::create_directories(target);
#if defined(_WIN32)
        const std::string command =
            "mklink /J \"" + at.string() + "\" \"" + target.string() + "\" >nul";
        created = std::system(command.c_str()) == 0;
#else
        std::error_code error;
        fs::create_directory_symlink(target, at, error);
        created = !error;
#endif
    }
    ~DirectoryLink() {
        if (!created)
            return;
#if defined(_WIN32)
        RemoveDirectoryW(link.c_str());
#else
        std::error_code error;
        fs::remove(link, error);
#endif
    }
};

struct NoMountedCampaigns {
    std::vector<mech3::ModCampaign> saved = mech3::mod_campaigns();
    NoMountedCampaigns() { mech3::mod_campaigns().clear(); }
    ~NoMountedCampaigns() { mech3::mod_campaigns() = saved; }
};
} // namespace

TEST(content_report_world_missions_without_a_campaign) {
    Library test;
    test.pack("maps", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Maps\nworld=coast\nworld=ridge\nworld=noscript\n"
                               "world=dirscript\n"},
               {"mod/coast.gs", "x"},
               {"mod/zbd/coast/gamez.zbd", "x"},
               {"mod/zbd/coast/readerm1.zbd", "x"},
               {"mod/zbd/coast/readerm4.zbd", "x"},
               {"mod/zbd/coast/ReaderM12.ZBD", "x"},
               // Not mission files: bad numbers, another archive form and a folder.
               {"mod/zbd/coast/readerm0.zbd", "x"},
               {"mod/zbd/coast/readerm02.zbd", "x"},
               {"mod/zbd/coast/readerm100.zbd", "x"},
               {"mod/zbd/coast/readerm5.zip", "x"},
               {"mod/zbd/coast/readermp1.zbd", "x"},
               {"mod/zbd/coast/readerm7.zbd/inside.dat", "x"},
               {"mod/ridge.gs", "x"},
               {"mod/zbd/ridge/gamez.zbd", "x"},
               {"mod/zbd/ridge/readerm4.zbd", "x"},
               {"mod/zbd/noscript/gamez.zbd", "x"},
               {"mod/zbd/noscript/readerm1.zbd", "x"},
               {"mod/dirscript.gs/inside.dat", "x"},
               {"mod/zbd/dirscript/gamez.zbd", "x"},
               {"mod/zbd/dirscript/readerm1.zbd", "x"},
               // Has every file, but no world= row.
               {"mod/stray.gs", "x"},
               {"mod/zbd/stray/gamez.zbd", "x"},
               {"mod/zbd/stray/readerm1.zbd", "x"}});
    const auto before = snapshot(test.root);
    const auto mounts = zutl::mounts();
    const auto report = Json::parse(test.report());
    const auto &maps = source(report, "maps");
    EXPECT(maps["used"] == true);
    EXPECT(maps["problems"].empty());
    EXPECT(items_text(maps, "missions") == "coast/1+|coast/12+|coast/4+|ridge/4+|");
    EXPECT(report["report_version"] == "1.4");
    EXPECT(snapshot(test.root) == before);
    EXPECT(zutl::mounts().mods == mounts.mods && zutl::mounts().write == mounts.write);
    const fs::path schema_path = fs::path(MW3_SOURCE_DIR).parent_path().parent_path() /
                                 "docs/packs/schemas/content-report-v1.schema.json";
    const auto schema = Json::parse(read(schema_path));
    shape(report, schema, schema);
}

// Ours (#1345): inheriting resources keeps maps usable and bad base rows stay visible.
TEST(content_report_names_a_worlds_stock_base) {
    Library test;
    test.pack("maps", {{"gameplay", {{"root", "mod"}}}},
              {{"mod/mod.txt", "name=Maps\nworld=coast\nworld=ridge\n"
                               "world_base=COAST C1\nworld_base=ridge lab\n"},
               {"mod/coast.gs", "set DB coast\n"},
               {"mod/zbd/coast/gamez.zbd", "authored world"},
               {"mod/zbd/coast/readerm1.zbd", "authored mission"},
               {"mod/ridge.gs", "set DB ridge\n"},
               {"mod/zbd/ridge/gamez.zbd", "authored world"}});
    const auto report = Json::parse(test.report());
    const auto &maps = source(report, "maps");
    EXPECT(maps["used"] == true);
    EXPECT(has_code(maps, "mod-world-base"));
    EXPECT(has_code(maps, "mod-world-base-invalid"));
    EXPECT(!has_code(maps, "mod-world-invalid"));
    EXPECT(items_text(maps, "missions") == "coast/1+|");
    bool base_named = false;
    for (const auto &problem : maps["problems"])
        base_named = base_named ||
                     (problem["code"] == "mod-world-base" &&
                      problem["message"] ==
                          "The world coast uses c1's textures, sounds and lighting.");
    EXPECT(base_named);
    bool bad_row_named = false;
    for (const auto &problem : maps["problems"])
        bad_row_named = bad_row_named ||
                        (problem["code"] == "mod-world-base-invalid" &&
                         problem["message"] ==
                             "world_base=ridge lab (the base must be c1, c2, c3, c4, c4b or t1)");
    EXPECT(bad_row_named);
}

TEST(content_report_complete_campaign_replaces_world_missions) {
    Library test;
    mission_mod(test, "m", "world=coast\ncampaign=story.txt\n", world_files("coast", {1, 3}));
    campaign_file(test, "m", "story.txt", {"coast 1", "c1 2"});
    auto item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~story+|");
    EXPECT(items_text(item, "missions") == "c1/2+|coast/1+|");
    EXPECT(item["problems"].empty());

    // A file that does not load supplies nothing: the world's missions, as in MODS.
    put(test.write / "mods/m/story.txt", "mission=coast\n");
    item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~story-|");
    EXPECT(items_text(item, "missions") == "coast/1+|coast/3+|");
    EXPECT(has_code(item, "mod-campaign-invalid"));
    const NoMountedCampaigns none;
    std::string menu;
    for (const auto &mod : mech3::mods_found(test.write.generic_string()))
        if (mod.folder == "m")
            for (const auto &row : mech3::mods_edit_rows(mod))
                menu += row.world + "/" + std::to_string(row.number) + "+|";
    EXPECT(menu == items_text(item, "missions"));
}

TEST(content_report_incomplete_campaign_is_left_out_whole) {
    // Mission 3 is in the folder but in no campaign, so it shows whether the worlds were read.
    const auto files = world_files("coast", {1, 3});
    Library test;
    mission_mod(test, "m", "world=coast\ncampaign=part.txt\n", files);
    campaign_file(test, "m", "part.txt", {"coast 1", "coast 2"});
    auto item = mod_report(test);
    EXPECT(item["used"] == true);
    EXPECT(items_text(item, "campaigns") == "m~part-|");
    EXPECT(items_text(item, "missions") == "coast/1+|coast/2-|coast/3+|");
    EXPECT(campaign_message(item) == "Mission 2 of world coast has no mission file.");

    // Beside a complete campaign, in either order: no world missions, and a mission both name
    // is one used item.
    for (const std::string order : {"campaign=part.txt\ncampaign=whole.txt\n",
                                    "campaign=whole.txt\ncampaign=part.txt\n"}) {
        mission_mod(test, "m", "world=coast\n" + order);
        campaign_file(test, "m", "whole.txt", {"coast 1", "c1 2"});
        item = mod_report(test);
        EXPECT(items_text(item, "campaigns") == "m~part-|m~whole+|");
        EXPECT(items_text(item, "missions") == "c1/2+|coast/1+|coast/2-|");
        EXPECT(campaign_message(item) == "Mission 2 of world coast has no mission file.");
    }
}

TEST(content_report_campaign_error_names_the_first_faulty_mission) {
    const struct Row {
        std::vector<std::string> missions;
        std::string names, items;
        bool script; // what is missing is the build script
    } rows[] = {
        {{"coast 1", "nowhere 2"}, "Mission 2 of world nowhere ", "coast/1+|nowhere/2-|", false},
        {{"coast 1", "bare 2"}, "Mission 2 of world bare ", "bare/2-|coast/1+|", true},
        // The game's own world still needs its mission file, but no script.
        {{"c1 2", "c1 9"}, "Mission 9 of world c1 ", "c1/2-|c1/9-|coast/1+|", false},
        {{"coast 1", "coast 5", "nowhere 2", "bare 2"},
         "Mission 5 of world coast ",
         "bare/2-|coast/1+|coast/5-|nowhere/2-|",
         false}};
    for (const auto &row : rows) {
        Library test;
        auto files = world_files("coast", {1});
        files.insert(files.end(), {"zbd/bare/gamez.zbd", "zbd/bare/readerm2.zbd"});
        mission_mod(test, "m", "world=coast\nworld=bare\ncampaign=story.txt\n", files);
        campaign_file(test, "m", "story.txt", row.missions);
        const auto item = mod_report(test);
        const auto message = campaign_message(item);
        EXPECT(message.rfind(row.names, 0) == 0);
        EXPECT((message.find("script") != std::string::npos) == row.script);
        EXPECT(items_text(item, "campaigns") == "m~story-|");
        EXPECT(items_text(item, "missions") == row.items);
    }
}

TEST(content_report_campaign_accepts_every_mission_archive_form) {
    for (const std::string form : {".zbd", ".zbd.entries", ".zip"}) {
        Library test;
        auto files = world_files("coast", {});
        files.push_back("zbd/coast/readerm6" + form);
        mission_mod(test, "m", "world=coast\ncampaign=story.txt\n", files);
        campaign_file(test, "m", "story.txt", {"coast 6"});
        const auto item = mod_report(test);
        EXPECT(items_text(item, "campaigns") == "m~story+|");
        EXPECT(items_text(item, "missions") == "coast/6+|");
        EXPECT(item["problems"].empty());
    }
}

TEST(content_report_campaign_worlds_must_be_registered) {
    {
        // Every file is there, but no world= row names the world.
        Library test;
        auto files = world_files("coast", {1});
        const auto ridge = world_files("ridge", {4});
        files.insert(files.end(), ridge.begin(), ridge.end());
        mission_mod(test, "m", "world=ridge\ncampaign=story.txt\n", files);
        campaign_file(test, "m", "story.txt", {"coast 1"});
        const auto item = mod_report(test);
        EXPECT(items_text(item, "campaigns") == "m~story-|");
        EXPECT(items_text(item, "missions") == "coast/1-|ridge/4+|");
        EXPECT(campaign_message(item).rfind("Mission 1 of world coast ", 0) == 0);
    }
    // Another source registers it, whether it is reported before or after the campaign's.
    for (const std::string provider : {"a-provider", "z-provider"}) {
        Library test;
        mission_mod(test, provider, "world=coast\n", world_files("coast", {1}));
        // A row's world matches whatever its case, as when the game mounts it.
        mission_mod(test, "m", "campaign=story.txt\n");
        campaign_file(test, "m", "story.txt", {"COAST 1"});
        auto report = Json::parse(test.report());
        EXPECT(items_text(source(report, "m", "player-mod"), "campaigns") == "m~story-|");
        // Off, the provider's own world still counts for itself.
        EXPECT(items_text(source(report, provider, "player-mod"), "missions") == "coast/1+|");

        put(test.write / "campaigns/ia/mods.txt", "mod=" + provider + "\n");
        report = Json::parse(test.report());
        EXPECT(items_text(source(report, "m", "player-mod"), "campaigns") == "m~story+|");
        EXPECT(source(report, "m", "player-mod")["problems"].empty());
        EXPECT(items_text(source(report, provider, "player-mod"), "missions") == "coast/1+|");
    }
}

TEST(content_report_campaign_script_in_the_first_interp_zbd) {
    Library test;
    mission_mod(test, "m", "world=coast\ncampaign=story.txt\n",
                {"zbd/coast/gamez.zbd", "zbd/coast/readerm1.zbd", "zbd/coast/readerm3.zbd"});
    campaign_file(test, "m", "story.txt", {"coast 1"});
    const auto interp = test.write / "mods/m/zbd/interp.zbd";
    put(interp, interp_table({"other.gs", "Coast.GS"}, 2));
    auto item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~story+|");
    EXPECT(items_text(item, "missions") == "coast/1+|");

    // Tables that cannot be read name no scripts: a wrong signature, a count the file cannot
    // hold, and a header cut short.
    const std::string good = interp_table({"coast.gs"}, 1);
    for (const auto &bad : {interp_table({"coast.gs"}, 1, 0), interp_table({"coast.gs"}, 1000000),
                            good.substr(0, 8), std::string()}) {
        put(interp, bad);
        item = mod_report(test);
        EXPECT(item["used"] == true);
        EXPECT(items_text(item, "campaigns") == "m~story-|");
        EXPECT(campaign_message(item).find("script") != std::string::npos);
        // The standalone list asks for a loose script, so nothing replaces the campaign.
        EXPECT(items_text(item, "missions") == "coast/1-|");
    }
    // A whole table past one MiB is refused, although it names the script.
    put(interp, interp_table(std::vector<std::string>(8200, "coast.gs"), 8200));
    item = mod_report(test);
    EXPECT(item["used"] == false && item["adds"].empty());
    EXPECT(has_code(item, "mod-report-limit"));
}

// A start of m~story reads one interp.zbd: the first in entry_mount_list's order (its own mod,
// its bases, what those need, its own ticks), then the 1.2 patch's, then the game's. Names
// starting a- and z- sort before and after m, so the order in the report never decides.
namespace {
const std::string kStoryTicks = "campaigns/m~story/mods.txt";
const std::string kActionTicks = "campaigns/ia/mods.txt"; // Instant Action's, not the campaign's

void script_archive(const fs::path &root, const std::string &script) {
    put(root / "zbd/interp.zbd", interp_table({script}, 1));
}

void script_mod(const Library &test, const std::string &id, const std::string &script,
                const std::string &rows = "") {
    mission_mod(test, id, rows);
    script_archive(test.write / "mods" / id, script);
}

// The campaign's own mod, complete but for a build script.
void story_mod(const Library &test, const std::string &rows = "") {
    mission_mod(test, "m", "world=coast\ncampaign=story.txt\n" + rows,
                {"zbd/coast/gamez.zbd", "zbd/coast/readerm1.zbd"});
    campaign_file(test, "m", "story.txt", {"coast 1"});
}

void expect_story(const Library &test, bool complete) {
    const auto item = mod_report(test);
    EXPECT(item["used"] == true);
    EXPECT(items_text(item, "campaigns") == (complete ? "m~story+|" : "m~story-|"));
    if (!complete)
        EXPECT(campaign_message(item) == "Mission 1 of world coast has no build script.");
}
} // namespace

TEST(content_report_campaign_reads_its_own_script_archive_first) {
    for (const std::string &ticks : {kStoryTicks, kActionTicks})
        for (const std::string other : {"a-first", "z-last"})
            for (const bool owner_has_script : {true, false}) {
                Library test;
                story_mod(test);
                script_archive(test.write / "mods/m", owner_has_script ? "Coast.GS" : "other.gs");
                script_mod(test, other, owner_has_script ? "other.gs" : "coast.gs");
                put(test.write / ticks, "mod=" + other + "\n");
                expect_story(test, owner_has_script);
            }
}

TEST(content_report_campaign_script_archive_without_one_of_its_own) {
    for (const std::string other : {"a-first", "z-last"}) {
        // Only a mod ticked for the campaign itself supplies its archive.
        Library test;
        story_mod(test);
        script_mod(test, other, "coast.gs");
        put(test.write / kActionTicks, "mod=" + other + "\n");
        expect_story(test, false);
        put(test.write / kStoryTicks, "mod=" + other + "\n");
        expect_story(test, true);

        // The game's archive is read unless a mod the start mounts has one.
        script_archive(test.install, "coast.gs");
        script_mod(test, other, "other.gs");
        expect_story(test, false);
        fs::remove(test.write / kStoryTicks);
        expect_story(test, true);
        // The imported 1.2 patch comes before the game's own files.
        script_archive(test.write / "patch12", "other.gs");
        expect_story(test, false);
    }
}

TEST(content_report_campaign_script_archive_follows_the_mount_order) {
    for (const bool first_has_script : {true, false}) {
        const std::string first = first_has_script ? "coast.gs" : "other.gs";
        const std::string second = first_has_script ? "other.gs" : "coast.gs";
        {
            // Ticks win in the order of the entry's own file.
            Library test;
            story_mod(test);
            script_mod(test, "z-last", first);
            script_mod(test, "a-first", second);
            put(test.write / kStoryTicks, "mod=z-last\nmod=a-first\n");
            expect_story(test, first_has_script);
        }
        {
            // What the campaign's mod needs, ticked or not, comes before its ticks. A mod is
            // needed by its folder or by its name.
            for (const std::string need : {"Z-LAST", "Shared Scripts"}) {
                Library test;
                story_mod(test, "needs=" + need + "\n");
                script_mod(test, "z-last", first);
                put(test.write / "mods/z-last/mod.txt", "name=Shared Scripts\n");
                script_mod(test, "a-first", second);
                put(test.write / kStoryTicks, "mod=a-first\n");
                expect_story(test, first_has_script);
            }
        }
        {
            // The campaign it was copied from comes before what either needs.
            Library test;
            story_mod(test, "base=z-base\nneeds=a-first\n");
            script_mod(test, "z-base", first, "kind=campaign\n");
            script_mod(test, "a-first", second);
            expect_story(test, first_has_script);
        }
        {
            // What the base needs is mounted too.
            Library test;
            story_mod(test, "base=z-base\n");
            mission_mod(test, "z-base", "kind=campaign\nneeds=z-last\n");
            script_mod(test, "z-last", first);
            script_mod(test, "a-first", second);
            put(test.write / kStoryTicks, "mod=a-first\n");
            expect_story(test, first_has_script);
        }
    }
}

TEST(content_report_campaigns_of_one_source_have_their_own_script_archive) {
    Library test;
    story_mod(test, "campaign=second.txt\n");
    campaign_file(test, "m", "second.txt", {"coast 1"});
    script_mod(test, "a-first", "other.gs");
    script_mod(test, "z-last", "coast.gs");
    put(test.write / kStoryTicks, "mod=a-first\n");
    put(test.write / "campaigns/m~second/mods.txt", "mod=z-last\n");
    const auto item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~second+|m~story-|");
    EXPECT(items_text(item, "missions") == "coast/1+|");
    EXPECT(campaign_message(item) == "Mission 1 of world coast has no build script.");
}

TEST(content_report_campaign_ids_ignore_case) {
    Library test;
    mission_mod(test, "m", "world=coast\ncampaign=one.txt\ncampaign=again/ONE.txt\n",
                world_files("coast", {1}));
    campaign_file(test, "m", "again/ONE.txt", {"c1 2"});
    // The first loads, so it holds the id although it is incomplete.
    campaign_file(test, "m", "one.txt", {"coast 1", "coast 2"});
    auto item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~ONE-|m~one-|");
    EXPECT(items_text(item, "missions") == "c1/2-|coast/1+|coast/2-|");
    // The first does not load, so the second gets the id.
    put(test.write / "mods/m/one.txt", "mission=coast\n");
    item = mod_report(test);
    EXPECT(items_text(item, "campaigns") == "m~ONE+|m~one-|");
    EXPECT(items_text(item, "missions") == "c1/2+|");
}

TEST(content_report_mission_names_that_cannot_be_reported) {
    // Longest name allowed: 78 characters, "/" and one digit. At 79 characters, cutting to 80
    // would give missions 1 and 12 one name.
    const std::string fits(78, 'x'), too_long(79, 'x');
    const struct Row {
        std::string world, listed;
        int omitted;
    } rows[] = {{"arena+", "", 2}, {too_long, "", 2}, {fits, fits + "/1+|", 1}};
    for (const auto &row : rows)
        for (const bool from_campaign : {true, false}) {
            Library test;
            std::string text = "world=" + row.world + "\n";
            std::vector<int> missions = {1, 12};
            if (from_campaign) {
                text += "campaign=story.txt\ncampaign=again.txt\n";
                missions.push_back(9); // in no campaign: counted only if the worlds are read
            }
            mission_mod(test, "m", text, world_files(row.world, missions));
            if (from_campaign)
                for (const std::string file : {"story.txt", "again.txt"})
                    campaign_file(test, "m", file, {row.world + " 1", row.world + " 12"});
            mission_mod(test, "other", "world=coast\n", world_files("coast", {1}));
            const auto report = Json::parse(test.report());
            const auto &item = source(report, "m", "player-mod");
            EXPECT(item["used"] == true);
            EXPECT(items_text(item, "missions") == row.listed);
            EXPECT(items_text(item, "maps") == row.world + "+|");
            if (from_campaign)
                EXPECT(items_text(item, "campaigns") == "m~again+|m~story+|");
            EXPECT(item["problems"].size() == 1);
            const auto warnings = problems_with(item, "mod-mission-name-omitted");
            EXPECT(warnings.size() == 1);
            if (warnings.size() == 1) {
                const std::string message = warnings[0]["message"];
                EXPECT(warnings[0]["severity"] == "warning");
                EXPECT(!warnings[0].contains("file"));
                EXPECT(message.find(std::to_string(row.omitted)) != std::string::npos);
                EXPECT(message.find(row.world) == std::string::npos);
                EXPECT(message.find_first_of("/\\:") == std::string::npos);
            }
            const auto &other = source(report, "other", "player-mod");
            EXPECT(items_text(other, "missions") == "coast/1+|" && other["problems"].empty());
        }

    // The limit is in characters, not bytes; a name that is not UTF-8 is never listed.
    Library test;
    std::string accented;
    for (int i = 0; i < 77; ++i)
        accented += "\xc3\xa9";
    accented += "x";
    mission_mod(test, "m", "world=coast\ncampaign=long.txt\ncampaign=bytes.txt\n",
                world_files("coast", {1}));
    campaign_file(test, "m", "long.txt", {accented + " 1"});
    campaign_file(test, "m", "bytes.txt", {"bad\xff 1"});
    const auto item = mod_report(test);
    EXPECT(item["used"] == true);
    EXPECT(items_text(item, "missions") == "coast/1+|" + accented + "/1-|");
    EXPECT(problems_with(item, "mod-mission-name-omitted").size() == 1);
}

TEST(content_report_campaign_error_hides_unsafe_world_names) {
    for (const std::string world : {std::string("arena+"), std::string(79, 'x')}) {
        Library test;
        mission_mod(test, "m", "world=" + world + "\ncampaign=story.txt\n",
                    world_files(world, {1}));
        campaign_file(test, "m", "story.txt", {world + " 1", world + " 2"});
        const auto item = mod_report(test);
        EXPECT(campaign_message(item) == "Mission 2 of a campaign has no mission file.");
        EXPECT(items_text(item, "campaigns") == "m~story-|");
        // Mission 1 from the world and mission 2 from the campaign.
        const auto warnings = problems_with(item, "mod-mission-name-omitted");
        EXPECT(warnings.size() == 1);
        if (warnings.size() == 1)
            EXPECT(warnings[0]["message"].get<std::string>().find("2") != std::string::npos);
    }
    // This name can be listed, but a message with ":" would be replaced as a whole.
    Library test;
    mission_mod(test, "m", "campaign=story.txt\n");
    campaign_file(test, "m", "story.txt", {"ab:c 2"});
    const auto item = mod_report(test);
    EXPECT(campaign_message(item).rfind("Mission 2 of a campaign ", 0) == 0);
    EXPECT(items_text(item, "missions") == "ab:c/2-|");
}

TEST(content_report_shared_world_falls_back_per_source) {
    Library test;
    for (const std::string id : {"first", "second"})
        mission_mod(test, id, "world=coast\n", world_files("coast", {1, 3}));
    auto report = Json::parse(test.report());
    for (const std::string id : {"first", "second"})
        EXPECT(items_text(source(report, id, "player-mod"), "missions") == "coast/1+|coast/3+|");
    mission_mod(test, "second", "world=coast\ncampaign=story.txt\n");
    campaign_file(test, "second", "story.txt", {"coast 1"});
    report = Json::parse(test.report());
    EXPECT(items_text(source(report, "first", "player-mod"), "missions") == "coast/1+|coast/3+|");
    EXPECT(items_text(source(report, "second", "player-mod"), "missions") == "coast/1+|");
}

TEST(content_report_world_missions_refuse_links) {
    for (const std::string at : {"zbd/coast", "zbd"}) {
        Library test;
        const fs::path outside = test.root / "outside";
        put(outside / (at == "zbd" ? "coast/gamez.zbd" : "gamez.zbd"), "outside world");
        put(outside / (at == "zbd" ? "coast/readerm1.zbd" : "readerm1.zbd"), "outside mission");
        mission_mod(test, "m", "world=coast\n", {"coast.gs"});
        const DirectoryLink link(test.write / "mods/m" / at, outside);
        EXPECT(link.created);
        if (!link.created)
            return;
        const auto item = mod_report(test);
        EXPECT(item["used"] == false);
        EXPECT(has_code(item, "mod-unreadable"));
        EXPECT(items_text(item, "missions").empty());
    }
    // A linked interp.zbd in the game's folder, reached only by the script lookup.
    Library test;
    mission_mod(test, "m", "world=coast\ncampaign=story.txt\n",
                {"zbd/coast/gamez.zbd", "zbd/coast/readerm1.zbd"});
    campaign_file(test, "m", "story.txt", {"coast 1"});
    mission_mod(test, "other", "world=ridge\n", world_files("ridge", {1}));
    const DirectoryLink link(test.install / "zbd/interp.zbd", test.root / "outside");
    EXPECT(link.created);
    if (!link.created)
        return;
    const auto report = Json::parse(test.report());
    EXPECT(source(report, "m", "player-mod")["used"] == false);
    EXPECT(has_code(source(report, "m", "player-mod"), "mod-unreadable"));
    EXPECT(items_text(source(report, "other", "player-mod"), "missions") == "ridge/1+|");
}

TEST(content_report_large_campaigns_fit_the_metadata_budget) {
    Library test;
    // Every lookup misses here first and walks 300 names. The 99 missions cost about 90,000 of
    // the 131,072 steps once, so looking them up again for each campaign would not fit.
    mission_mod(test, "a-neighbour", "");
    for (int i = 0; i < 300; ++i)
        put(test.write / "mods/a-neighbour/zbd" / ("unused" + std::to_string(i)), "x");
    put(test.write / "campaigns/ia/mods.txt", "mod=a-neighbour\n");
    std::vector<int> numbers;
    std::vector<std::string> missions;
    for (int number = 1; number <= 99; ++number) {
        numbers.push_back(number);
        missions.push_back("coast " + std::to_string(number));
    }
    std::string rows = "world=coast\n";
    for (int i = 0; i < 10; ++i)
        rows += "campaign=story" + std::to_string(i) + ".txt\n";
    mission_mod(test, "m", rows, world_files("coast", numbers));
    for (int i = 0; i < 10; ++i)
        campaign_file(test, "m", "story" + std::to_string(i) + ".txt", missions);
    const auto item = mod_report(test);
    EXPECT(item["used"] == true && item["problems"].empty());
    const auto listed = item["adds"].value("missions", Json::array());
    EXPECT(listed.size() == 99);
    for (const auto &mission : listed)
        EXPECT(mission["used"] == true);
}

TEST(content_report_caps_world_mission_items) {
    Library test;
    std::vector<int> numbers;
    for (int number = 1; number <= 99; ++number)
        numbers.push_back(number);
    std::string rows;
    for (int i = 0; i < 42; ++i) { // 42 worlds of 99 missions: 4158 items
        const std::string world = "w" + std::to_string(i);
        rows += "world=" + world + "\n";
        mission_mod(test, "m", rows, world_files(world, numbers));
    }
    const auto item = mod_report(test);
    EXPECT(item["used"] == false && item["adds"].empty());
    EXPECT(item["problems"].size() == 1);
    EXPECT(has_code(item, "mod-report-limit"));
}

TEST(content_report_manifest_bom_and_parser_guards) {
    Library test;
    test.pack("bom", Json::object(), {});
    put(test.library / "bom/pack.json", "\xef\xbb\xbf" + read(test.library / "bom/pack.json"));
    EXPECT(!mech3::read_pack_manifest((test.library / "bom").generic_string()).usable());
    put(test.library / "duplicate/pack.json",
        "{\"schema_version\":3,\"game_id\":\"mw3\",\"id\":\"duplicate\",\"name\":\"One\",\"name\":"
        "\"Two\",\"version\":\"1.0.0\",\"files\":{}}");
    const auto duplicate = mech3::read_pack_manifest((test.library / "duplicate").generic_string());
    EXPECT(!duplicate.usable());
    EXPECT(!duplicate.problems.empty());
    Json nested = nullptr;
    for (int i = 0; i < 100; ++i)
        nested = Json::array({nested});
    test.pack("deep",
              {{"visuals", Json::array({{{"kind", "ui"},
                                         {"target", "game:mw3"},
                                         {"files", {{"registry", "ui.txt"}}},
                                         {"options", {{"nested", nested}}}}})}},
              {{"ui.txt", "registry"}});
    const auto deep = mech3::read_pack_manifest((test.library / "deep").generic_string());
    EXPECT(!deep.usable());
    EXPECT(!deep.problems.empty());
    if (!deep.problems.empty()) {
        EXPECT(deep.problems[0].message.find("depth") != std::string::npos ||
               deep.problems[0].message.find("nesting") != std::string::npos);
        EXPECT(deep.problems[0].message.find("repeat") == std::string::npos);
    }
}

TEST(content_report_manifest_does_not_open_special_files) {
    Library test;
    std::atomic<bool> stop{false}, opened{false};
#if defined(_WIN32)
    const std::wstring folder = L"\\\\.\\pipe\\cc670-" + std::to_wstring(GetCurrentProcessId());
    const std::wstring name = folder + L"\\pack.json";
    HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE | PIPE_NOWAIT,
                                   1, 4096, 4096, 0, nullptr);
    EXPECT(pipe != INVALID_HANDLE_VALUE);
    if (pipe == INVALID_HANDLE_VALUE)
        return;
    const std::string location(folder.begin(), folder.end());
    std::thread writer([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!stop && std::chrono::steady_clock::now() < deadline) {
            ConnectNamedPipe(pipe, nullptr);
            DWORD sent = 0;
            if (WriteFile(pipe, "{}", 2, &sent, nullptr)) {
                opened = true;
                DisconnectNamedPipe(pipe);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
#else
    const auto folder = test.library / "special";
    fs::create_directories(folder);
    EXPECT(mkfifo((folder / "pack.json").c_str(), 0600) == 0);
    const auto location = folder.string();
    std::thread writer([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!stop && std::chrono::steady_clock::now() < deadline) {
            const int file = open((folder / "pack.json").c_str(), O_WRONLY | O_NONBLOCK);
            if (file >= 0) {
                opened = true;
                write(file, "{}", 2);
                close(file);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
#endif
    const auto manifest = mech3::read_pack_manifest(location);
    stop = true;
    writer.join();
#if defined(_WIN32)
    CloseHandle(pipe);
#endif
    EXPECT(!manifest.usable());
    EXPECT(!opened);
}

namespace {
using check::CommandCapture;
struct CommandResult {
    int status;
    std::string output, error;
};
CommandResult report_command(const fs::path &root, std::vector<std::string> arguments) {
    std::vector<char *> argv;
    for (auto &argument : arguments)
        argv.push_back(argument.data());
    CommandCapture output(stdout, root / "command-out.txt");
    CommandCapture error(stderr, root / "command-error.txt");
    const int status =
        mech3::content_report_command(static_cast<int>(argv.size()), argv.data(), "test-version");
    return {status, output.text(), error.text()};
}
} // namespace

TEST(content_report_command_validates_arguments_and_exit_codes) {
    Library test;
    const std::vector<std::string> valid = {
        "mw3",         "--content-report",  "--install",      test.install.string(),
        "--write-dir", test.write.string(), "--pack-library", test.library.string()};
    auto result = report_command(test.root, valid);
    EXPECT(result.status == 0);
    EXPECT(result.error.empty());
    EXPECT(Json::parse(result.output)["report_version"] == "1.4");
    result = report_command(test.root, {"mw3", "--version"});
    EXPECT(result.status == -1);
    EXPECT(result.output.empty() && result.error.empty());
    std::vector<std::vector<std::string>> invalid = {
        {"mw3", "--content-report"},
        {"mw3", "--content-report", "--install"},
        {"mw3", "--content-report", "--install", "--write-dir", "somewhere"}};
    auto duplicate = valid;
    duplicate.insert(duplicate.end(), {"--install", test.install.string()});
    invalid.push_back(duplicate);
    auto unknown = valid;
    unknown.push_back("--unknown");
    invalid.push_back(unknown);
    auto missing = valid;
    missing.back() = (test.root / "absent-library").string();
    invalid.push_back(missing);
    for (const auto &arguments : invalid) {
        result = report_command(test.root, arguments);
        EXPECT(result.status == 2);
        EXPECT(result.output.empty());
        EXPECT(!result.error.empty());
    }
}

Json selection_report(const Library &test) {
    const auto report = Json::parse(test.report());
    const fs::path schema_path = fs::path(MW3_SOURCE_DIR).parent_path().parent_path() /
                                 "docs/packs/schemas/content-report-v1.schema.json";
    const auto schema = Json::parse(read(schema_path));
    shape(report, schema, schema);
    EXPECT(report["report_version"] == "1.4");
    return report;
}

TEST(content_report_visuals_file_selection_order_and_schema) {
    const struct Row {
        const char *text;
        bool a_visual;
        bool b_visual;
    } rows[] = {
            {nullptr, true, true},
            {"", false, false},
            {"pack=b\n", false, true},
            {"pack=a\npack=b\n", true, false},
            {"pack=b\npack=a\n", false, true},
    };
    for (const auto &row : rows) {
        Library test;
        test.pack("a", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
        test.pack("b", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
        if (row.text != nullptr) {
            put(test.library / "visuals.txt", row.text);
        }
        const auto report = selection_report(test);
        EXPECT(source(report, "a")["used"] == true);
        EXPECT(source(report, "b")["used"] == true);
        EXPECT(source(report, "a")["adds"]["skins"][0]["used"] == row.a_visual);
        EXPECT(source(report, "b")["adds"]["skins"][0]["used"] == row.b_visual);
        EXPECT(source(report, "a")["problems"].empty());
        EXPECT(source(report, "b")["problems"].empty());
        EXPECT(report["problems"].empty());
        EXPECT(report["sources"][0]["id"] == "a");
        EXPECT(report.contains("hud"));
        if (row.text == nullptr) {
            EXPECT(report["hud"]["resolution"] == "unavailable");
            EXPECT(!report["hud"].contains("context"));
        } else {
            EXPECT(report["hud"]["resolution"] == "original");
            EXPECT(report["hud"].contains("context"));
        }
    }
}

TEST(content_report_visuals_file_problems_and_unreadable_schema) {
    Library test;
    test.pack("a", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
    test.pack("b", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
    put(test.library / "visuals.txt", "#comment\npack=Bad Id\npack=ghost\npack=ghost\npack=a");
    {
        const auto report = selection_report(test);
        EXPECT(report["problems"].size() == 2);
        EXPECT(report["problems"][0]["code"] == "pack-visuals-line-invalid");
        EXPECT(report["problems"][0]["file"] == "visuals.txt");
        EXPECT(report["problems"][0]["severity"] == "warning");
        EXPECT(report["problems"][0]["line"] == 2);
        EXPECT(report["problems"][1]["code"] == "pack-visuals-unknown");
        EXPECT(report["problems"][1]["file"] == "visuals.txt");
        EXPECT(report["problems"][1]["severity"] == "warning");
        EXPECT(report["problems"][1]["line"] == 3);
        for (const auto &problem : report["problems"]) {
            EXPECT(problem["message"].get<std::string>().find(test.root.generic_string()) ==
                          std::string::npos);
            EXPECT(problem["file"].get<std::string>().find(test.root.generic_string()) ==
                          std::string::npos);
        }
        EXPECT(source(report, "a")["used"] == true);
        EXPECT(source(report, "b")["used"] == true);
        EXPECT(source(report, "a")["adds"]["skins"][0]["used"] == true);
        EXPECT(source(report, "b")["adds"]["skins"][0]["used"] == false);
    }
    const fs::path state = test.library / "visuals.txt";
    const auto check_unreadable = [&]() {
        const auto report = selection_report(test);
        EXPECT(report["problems"].size() == 1);
        EXPECT(report["problems"][0]["code"] == "pack-visuals-line-invalid");
        EXPECT(report["problems"][0]["file"] == "visuals.txt");
        EXPECT(report["problems"][0]["severity"] == "warning");
        EXPECT(!report["problems"][0].contains("line"));
        EXPECT(source(report, "a")["used"] == true);
        EXPECT(source(report, "b")["used"] == true);
        EXPECT(source(report, "a")["adds"]["skins"][0]["used"] == false);
        EXPECT(source(report, "b")["adds"]["skins"][0]["used"] == false);
    };
    fs::remove(state);
    fs::create_directory(state);
    check_unreadable();
    fs::remove(state);
    put(state, std::string(1024 * 1024 + 1, 'x'));
    check_unreadable();
}

TEST(content_report_visuals_file_binding_keys) {
    const struct Row {
        const char *kind;
        const char *target;
        int second_lod;
        bool duplicate_in_first;
        bool second_used;
    } rows[] = {
        {"environment", "world:c1", 0, true, false},
        {"music", "game:mw3", 0, true, false},
        {"cinematic", "game:mw3", 0, true, false},
        {"model", "mech-model:thor", 1, false, true},
        {"model", "mech-model:thor", 0, false, false},
        {"ui", "game:mw3", 0, false, true},
        {"cockpit", "mech-model:thor", 0, false, false},
    };
    for (const auto &row : rows) {
        Library test;
        Json visual = {{"kind", row.kind}, {"target", row.target},
                       {"files", {{"registry", "registry.json"}}}};
        if (std::string(row.kind) == "model") {
            visual["lod"] = 0;
            visual["files"] = {{"mesh", "registry.json"}, {"textures", "registry.json"}};
        }
        if (std::string(row.kind) == "cockpit")
            visual["files"] = {{"mesh", "registry.json"}, {"textures", "registry.json"},
                               {"marks", "registry.json"}};
        auto first = Json::array({visual});
        if (row.duplicate_in_first)
            first.push_back(visual);
        test.pack("first", {{"visuals", first}}, {{"registry.json", "{}"}});
        if (std::string(row.kind) == "model")
            visual["lod"] = row.second_lod;
        test.pack("second", {{"visuals", Json::array({visual})}}, {{"registry.json", "{}"}});
        put(test.library / "visuals.txt", "pack=first\npack=second\n");
        const auto report = selection_report(test);
        for (const auto &id : {"first", "second"}) {
            const auto &pack = source(report, id);
            EXPECT(pack["used"] == true);
            EXPECT(pack["problems"].empty());
            EXPECT(pack["adds"]["visuals"].size() == 1);
            EXPECT(pack["adds"]["visuals"][0]["used"] ==
                   (std::string(id) == "first" || row.second_used));
        }
    }
}

TEST(content_report_cockpit_binding_is_listed_or_dropped_alone) {
    Library test;
    test.pack("good", {{"visuals", Json::array({cockpit()})}}, {{"stripe.txt", "placeholder"}});
    auto report = Json::parse(test.report());
    const auto &good = source(report, "good");
    EXPECT(good["used"] == true);
    EXPECT(good["problems"].empty());
    EXPECT(good["adds"]["visuals"].size() == 1);
    EXPECT(good["adds"]["visuals"][0]["name"] == "mech-model:thor/cockpit");
    EXPECT(good["adds"]["visuals"][0]["kind"] == "cockpit");
    EXPECT(good["adds"]["visuals"][0]["used"] == true);

    // Each broken cockpit binding is dropped with its own code; the pack and
    // its skin stay used (contract 4, Cockpits).
    auto with_lod = cockpit();
    with_lod["lod"] = 0;
    auto with_name = cockpit();
    with_name["name"] = "Cockpit";
    auto without_marks = cockpit();
    without_marks["files"].erase("marks");
    auto with_unknown_role = cockpit();
    with_unknown_role["files"]["emission"] = "stripe.txt";
    const struct Case {
        const char *code;
        Json broken;
    } cases[] = {
        {"visual-field-forbidden", with_lod},
        {"visual-field-forbidden", with_name},
        {"visual-role-missing", without_marks},
        {"visual-role-unknown", with_unknown_role},
        {"visual-kind-target-mismatch", cockpit("world:c1")},
    };
    for (const auto &item : cases) {
        fs::remove_all(test.library / "broken");
        test.pack("broken", {{"visuals", Json::array({skin(), item.broken})}},
                  {{"stripe.txt", "placeholder"}});
        report = Json::parse(test.report());
        const auto &broken = source(report, "broken");
        EXPECT(broken["used"] == true);
        EXPECT(has_code(broken, item.code));
        EXPECT(broken["adds"]["skins"][0]["used"] == true);
        EXPECT(broken["adds"]["visuals"].size() == 1);
        EXPECT(broken["adds"]["visuals"][0]["kind"] == "cockpit");
        EXPECT(broken["adds"]["visuals"][0]["used"] == false);
    }

    // A second cockpit on the same target is dropped; the first one stays used.
    fs::remove_all(test.library / "broken");
    test.pack("broken", {{"visuals", Json::array({cockpit(), cockpit()})}},
              {{"stripe.txt", "placeholder"}});
    report = Json::parse(test.report());
    EXPECT(source(report, "broken")["used"] == true);
    EXPECT(has_code(source(report, "broken"), "visual-duplicate-binding"));
    EXPECT(source(report, "broken")["adds"]["visuals"][0]["used"] == true);

    // An unsafe path stays a pack problem for a cockpit too: the pack is not used.
    auto unsafe = cockpit();
    unsafe["files"]["mesh"] = "../outside.txt";
    fs::remove_all(test.library / "broken");
    test.pack("broken", {{"visuals", Json::array({unsafe})}}, {{"stripe.txt", "placeholder"}});
    report = Json::parse(test.report());
    EXPECT(source(report, "broken")["used"] == false);
    EXPECT(has_code(source(report, "broken"), "path-unsafe"));
}

TEST(content_report_visuals_file_source_eligibility) {
    for (const std::string reason : {"unusable", "limited", "unknown", "needs-gameplay",
                                     "dependency"}) {
        Library test;
        auto earlier_visual = skin();
        if (reason == "unknown")
            earlier_visual["target"] = "mech-model:unknown";
        if (reason == "needs-gameplay")
            earlier_visual["needs_gameplay"] = true;
        Json manifest = {{"visuals", Json::array({earlier_visual})}};
        std::map<std::string, std::string> files = {{"stripe.txt", "texture"}};
        if (reason == "unusable")
            manifest["gameplay"] = {{"root", "missing"}};
        if (reason == "needs-gameplay") {
            manifest["gameplay"] = {{"root", "mod"}};
            files["mod/mod.txt"] = "name=Unticked\n";
        }
        if (reason == "dependency")
            manifest["dependencies"] = Json::array({{{"id", "absent"}}});
        if (reason == "limited") {
            // The missing dependency disables this source before the metadata
            // pre-pass, so the visual loop records the skin before the missing
            // worlds exhaust its budget. An enabled source's loop is cache-only.
            manifest["dependencies"] = Json::array({{{"id", "absent"}}});
            for (int index = 0; index < 511; ++index)
                manifest["visuals"].push_back(
                    {{"kind", "environment"}, {"target", "world:missing" + std::to_string(index)},
                     {"files", {{"registry", "stripe.txt"}}}});
            for (int index = 0; index < 300; ++index)
                put(test.install / "zbd" / ("unused" + std::to_string(index)), "metadata");
        }
        test.pack("earlier", manifest, files);
        test.pack("later", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
        put(test.library / "visuals.txt", "pack=earlier\npack=later\n");
        const auto report = selection_report(test);
        const auto &earlier = source(report, "earlier");
        EXPECT(source(report, "later")["used"] == true);
        EXPECT(source(report, "later")["adds"]["skins"][0]["used"] == true);
        // The unknown row checks target eligibility on distinct keys; only
        // the other rows exercise fall-through on the shared thor/Stripe key.
        EXPECT(earlier["used"] == (reason == "unknown" || reason == "needs-gameplay"));
        if (reason == "limited") {
            EXPECT(has_code(earlier, "mod-report-limit"));
            EXPECT(earlier["adds"].empty());
        } else {
            EXPECT(earlier["adds"]["skins"][0]["used"] == false);
            if (reason == "unknown")
                EXPECT(has_code(earlier, "visual-target-unknown"));
            if (reason == "dependency")
                EXPECT(has_code(earlier, "pack-dependency-missing"));
        }
    }
}

TEST(content_report_visuals_file_gameplay_and_dependency_eligibility) {
    const struct Row {
        bool listed;
        bool ticked;
    } rows[] = {{true, true}, {true, false}, {false, true}};
    for (const auto &row : rows) {
        Library test;
        auto visual = skin();
        visual["needs_gameplay"] = true;
        test.pack("gated", {{"gameplay", {{"root", "mod"}}},
                            {"visuals", Json::array({visual})}},
                  {{"mod/mod.txt", "name=Gated\n"}, {"stripe.txt", "texture"}});
        put(test.library / "visuals.txt", row.listed ? "pack=gated\n" : "");
        if (row.ticked)
            put(test.write / "campaigns/ia/mods.txt", "mod=gated\n");
        const auto report = selection_report(test);
        const auto &gated = source(report, "gated");
        EXPECT(gated["used"] == true);
        EXPECT(gated["problems"].empty());
        EXPECT(gated["adds"]["skins"][0]["used"] == (row.listed && row.ticked));
    }
    for (const std::string provider : {"unlisted-visual", "listed-visual", "unlisted-gameplay"}) {
        Library test;
        Json manifest = {{"visuals", Json::array({skin()})}};
        std::map<std::string, std::string> files = {{"stripe.txt", "texture"}};
        if (provider == "unlisted-gameplay") {
            manifest["gameplay"] = {{"root", "mod"}};
            files["mod/mod.txt"] = "name=Provider\n";
            put(test.write / "campaigns/ia/mods.txt", "mod=provider\n");
        }
        test.pack("provider", manifest, files);
        test.pack("dependent", {{"dependencies", Json::array({{{"id", "provider"}}})},
                                 {"visuals", Json::array({skin()})}},
                  {{"stripe.txt", "texture"}});
        put(test.library / "visuals.txt", provider == "listed-visual" ? "pack=provider\n" : "");
        const auto report = selection_report(test);
        const auto &dependent = source(report, "dependent");
        const bool available = provider != "unlisted-visual";
        EXPECT(dependent["used"] == available);
        EXPECT(has_code(dependent, "pack-dependency-missing") == !available);
        EXPECT(dependent["adds"]["skins"][0]["used"] == false);
    }
    Library test;
    test.pack("unknown", {{"visuals", Json::array({skin("mech-model:missing")})}},
              {{"stripe.txt", "texture"}});
    put(test.library / "visuals.txt", "");
    const auto report = selection_report(test);
    EXPECT(source(report, "unknown")["used"] == true);
    EXPECT(has_code(source(report, "unknown"), "visual-target-unknown"));
    EXPECT(source(report, "unknown")["adds"]["skins"][0]["used"] == false);
}

TEST(content_report_visuals_file_installed_classification) {
    for (const int schema : {0, 1, 2, 3}) {
        Library test;
        test.pack("listed", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
        const auto path = test.library / "listed/pack.json";
        if (schema == 0)
            fs::remove(path);
        else if (schema <= 2) {
            auto manifest = Json::parse(read(path));
            manifest["schema_version"] = schema;
            put(path, manifest.dump());
        } else
            put(path, "{");
        put(test.library / "visuals.txt", "#first\npack=listed\npack=listed\n");
        const auto report = selection_report(test);
        EXPECT(has_code(report, "pack-visuals-unknown") == (schema <= 2));
        EXPECT(report["problems"].size() == (schema <= 2 ? 1 : 0));
        if (schema <= 2 && !report["problems"].empty()) {
            EXPECT(report["problems"][0]["file"] == "visuals.txt");
            EXPECT(report["problems"][0]["line"] == 2);
        } else if (schema == 3)
            EXPECT(has_code(source(report, "listed"), "manifest-invalid"));
    }
}

TEST(pack_manifest_legacy_assets_are_not_usable) {
    Library test;
    for (const int schema : {1, 2}) {
        const auto folder = test.library / ("legacy" + std::to_string(schema));
        put(folder / "pack.json", Json({{"schema_version", schema}}).dump());
        const auto manifest = mech3::read_pack_manifest(folder.generic_string());
        EXPECT(!manifest.installed);
        EXPECT(manifest.problems.empty());
        EXPECT(!manifest.usable());
    }
}

TEST(content_report_legacy_lookalikes_remain_diagnostic) {
    for (const auto *text : {"{\"schema_version\":\"2\"}", "{\"schema_version\":2.0}",
                             "{\"schema_version\":3,\"schema_version\":2}"}) {
        Library test;
        const auto folder = test.library / "lookalike";
        put(folder / "pack.json", text);
        const auto manifest = mech3::read_pack_manifest(folder.generic_string());
        EXPECT(manifest.installed);
        EXPECT(!manifest.usable());
        bool invalid = false;
        for (const auto &problem : manifest.problems)
            invalid = invalid || problem.code == "manifest-invalid";
        EXPECT(invalid);
        const auto report = Json::parse(test.report());
        EXPECT(report["sources"].size() == 1);
        if (report["sources"].size() == 1) {
            EXPECT(source(report, "lookalike")["used"] == false);
            EXPECT(has_code(source(report, "lookalike"), "manifest-invalid"));
        }
    }
}

TEST(content_report_mixed_legacy_and_runtime_packs) {
    Library test;
    for (const int schema : {1, 2}) {
        const std::string id = "com.corecritical.legacy" + std::to_string(schema);
        const Json manifest = {{"schema_version", schema}, {"game_id", "mw3"}, {"id", id},
                               {"name", "Legacy prepared mech"}, {"version", "0.1.2-preview"},
                               {"description", "Legacy asset pack"},
                               {"native_payload", {{"profile", "prepared-native-v1"},
                                                   {"registry", "models/models.json"},
                                                   {"path_base", "pack-root"}}},
                               {"files", Json::object()}};
        put(test.library / id / "pack.json", manifest.dump());
    }
    test.pack("valid", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "texture"}});
    test.pack("broken", {{"typo", true}}, {});
    put(test.library / "malformed/pack.json", "{\"schema_version\":2,");
    const auto before = snapshot(test.root);
    const auto report = Json::parse(test.report());
    EXPECT(report["sources"].size() == 3);
    for (const auto &item : report["sources"])
        EXPECT(item["id"].get<std::string>().find("com.corecritical.legacy") == std::string::npos);
    EXPECT(source(report, "valid")["used"] == true);
    EXPECT(source(report, "valid")["problems"].empty());
    EXPECT(source(report, "broken")["used"] == false);
    EXPECT(has_code(source(report, "broken"), "manifest-unknown-field"));
    EXPECT(source(report, "malformed")["used"] == false);
    EXPECT(has_code(source(report, "malformed"), "manifest-invalid"));
    EXPECT(report["problems"].empty());
    EXPECT(snapshot(test.root) == before);
}

TEST(content_report_visuals_file_incomplete_library_walk) {
    for (const bool linked : {true, false}) {
        Library test;
        test.pack("aaa-provider", {{"visuals", Json::array({skin()})}},
                  {{"stripe.txt", "texture"}});
        test.pack("aab-dependent", {{"visuals", Json::array({skin()})},
                                    {"dependencies", Json::array({{{"id", "aaa-provider"}}})}},
                  {{"stripe.txt", "texture"}});
        // Listed, valid packs expose retained partial inventories, including
        // a dependent that must not be diagnosed against an empty selection.
        put(test.library / "visuals.txt",
            "pack=aaa-provider\npack=aab-dependent\npack=absent\npack=Bad Id\n");
        const auto target = test.root / "target";
        if (linked) {
            fs::rename(test.library, target);
#if defined(_WIN32)
            const std::string command = "mklink /J \"" + test.library.string() + "\" \"" +
                                        target.string() + "\" >nul";
            const bool created = std::system(command.c_str()) == 0;
            EXPECT(created);
            if (!created)
                return;
#else
            fs::create_directory_symlink(target, test.library);
#endif
        } else {
            for (int index = 0; index < 65536; ++index)
                put(test.library / ("entry" + std::to_string(index)), "");
        }
        struct Unlink {
            fs::path path;
            bool linked;
            ~Unlink() {
                if (linked) {
                    std::error_code error;
                    fs::remove(path, error);
                }
            }
        } cleanup{test.library, linked};
        std::vector<std::string> suffixes = {""};
        if (linked) {
            suffixes.push_back("/");
            suffixes.push_back("/.");
#if defined(_WIN32)
            suffixes.push_back("\\");
#endif
        }
        for (const auto &suffix : suffixes) {
            const auto report = Json::parse(mech3::content_report(
                test.install.generic_string(), test.write.generic_string(),
                test.library.generic_string() + suffix, "test-1.0"));
            EXPECT(has_code(report, "mod-unreadable"));
            EXPECT(!has_code(report, "pack-visuals-unknown"));
            EXPECT(!has_code(report, "pack-visuals-line-invalid"));
            EXPECT(report["problems"].size() == 1);
            EXPECT(report["sources"].empty());
            for (const auto &partial : report["sources"])
                EXPECT(!has_code(partial, "pack-dependency-missing"));
            if (linked && !report["problems"].empty()) {
                const auto &problem = report["problems"][0];
                EXPECT(problem["message"] ==
                       "the pack library cannot be inspected; no pack visuals selected");
                EXPECT(problem["severity"] == "error");
                EXPECT(!problem.contains("file"));
                EXPECT(!problem.contains("line"));
            }
        }
    }
}

// A manifest fault (unsupported profile) excludes the whole pack. A registry fault
// leaves the pack usable and names the record problem, so its artwork names fall
// through to a later pack or the native image (contract 4, "Named HUD registry").
TEST(content_report_typed_hud_fault_excludes_pack_and_registry_fault_keeps_it) {
    Library test;
    const Json typed = {{"kind", "ui"}, {"target", "game:mw3"},
                        {"files", {{"registry", "ui/hud.json"}}},
                        {"options", {{"hud_profile", "future-hud"}}}};
    test.pack("hud", {{"visuals", {typed}}}, {{"ui/hud.json", "not JSON"}});
    auto report = Json::parse(test.report());
    EXPECT(report["report_version"] == "1.4");
    EXPECT(report["hud"]["resolution"] == "unavailable");
    EXPECT(report["hud"]["artwork"].empty());
    EXPECT(source(report, "hud")["used"] == false);
    EXPECT(source(report, "hud")["problems"].size() == 1);
    EXPECT(source(report, "hud")["problems"][0]["code"] == "hud-profile-unsupported");
    auto supported = typed;
    supported["options"]["hud_profile"] = "modular-hud-v1";
    test.pack("hud", {{"visuals", {supported}}}, {{"ui/hud.json", "not JSON"}});
    report = Json::parse(test.report());
    EXPECT(report["report_version"] == "1.4");
    EXPECT(report["hud"]["resolution"] == "unavailable");
    EXPECT(report["hud"]["artwork"].empty());
    EXPECT(source(report, "hud")["used"] == true);
    EXPECT(source(report, "hud")["problems"].size() == 1);
    EXPECT(source(report, "hud")["problems"][0]["code"] == "hud-registry-invalid");
    // The rejected registry leaves the binding out: `used` means available (contract 3).
    EXPECT(source(report, "hud")["adds"]["visuals"][0]["name"] == "game:mw3/ui/0");
    EXPECT(source(report, "hud")["adds"]["visuals"][0]["used"] == false);
}

TEST(pack_manifest_skin_lod_pairs_and_legacy) {
    Library test;
    auto close = skin(), distant_skin = skin();
    close["lod"] = 0;
    distant_skin["lod"] = 1;
    auto other_name = close, other_target = distant_skin;
    other_name["name"] = "Other";
    other_target["target"] = "mech-model:other";
    for (const auto &visuals : {Json::array({close, distant_skin, other_name, other_target}),
                                Json::array({distant_skin, close}), Json::array({skin()})}) {
        test.pack("valid", {{"visuals", visuals}}, {{"stripe.txt", "authored"}});
        const auto pack = mech3::read_pack_manifest((test.library / "valid").generic_string());
        EXPECT(pack.usable());
        EXPECT(pack.visuals.size() == visuals.size());
        if (!pack.visuals.empty())
            EXPECT(pack.visuals[0].lod == (visuals[0].contains("lod") ?
                                          visuals[0]["lod"].get<int>() : -1));
    }
}

TEST(pack_manifest_skin_lod_overlap_refusals) {
    Library test;
    auto close = skin(), distant_skin = skin();
    close["lod"] = 0;
    distant_skin["lod"] = 1;
    for (const auto &visuals : {Json::array({skin(), close}), Json::array({close, skin()}),
                                Json::array({distant_skin, skin()}), Json::array({skin(), distant_skin}),
                                Json::array({skin(), skin()}), Json::array({close, close}),
                                Json::array({distant_skin, distant_skin}), Json::array({close, distant_skin, skin()})}) {
        test.pack("overlap", {{"visuals", visuals}}, {{"stripe.txt", "authored"}});
        const auto pack = mech3::read_pack_manifest((test.library / "overlap").generic_string());
        EXPECT(!pack.usable());
        EXPECT(std::count_if(pack.problems.begin(), pack.problems.end(), [](const auto &problem) {
            return problem.code == "visual-duplicate-binding";
        }) == 1); // A no-LOD overlap is one authored-binding error, even across both slots.
    }
}

TEST(pack_manifest_skin_lod_integer_only) {
    Library test;
    for (const auto &lod : Json::array({0.0, 1.0, true, false, nullptr, "0", "1", -1, 2})) {
        auto visual = skin();
        visual["lod"] = lod;
        test.pack("invalid", {{"visuals", Json::array({visual})}}, {{"stripe.txt", "authored"}});
        const auto pack = mech3::read_pack_manifest((test.library / "invalid").generic_string());
        EXPECT(!pack.usable());
        EXPECT(std::any_of(pack.problems.begin(), pack.problems.end(), [](const auto &problem) {
            return problem.code == "manifest-invalid";
        }));
    }
}

TEST(content_report_skin_lod_inventory_and_pair) {
    Library test;
    auto close = skin(), distant_skin = skin();
    close["lod"] = 0;
    distant_skin["lod"] = 1;
    test.pack("pair", {{"visuals", Json::array({distant_skin, close})}}, {{"stripe.txt", "authored"}});
    auto legacy = skin();
    legacy["name"] = "Legacy";
    test.pack("legacy", {{"visuals", Json::array({legacy})}}, {{"stripe.txt", "authored"}});
    for (const bool selected : {false, true}) {
        if (selected)
            put(test.library / "visuals.txt", "pack=pair\npack=legacy\n");
        const auto report = selection_report(test);
        for (const auto *id : {"pair", "legacy"}) {
            const auto &owner = source(report, id);
            const auto &items = owner["adds"]["skins"];
            EXPECT(items.size() == 2);
            for (int lod = 0; lod != 2 && lod < items.size(); ++lod) {
                const std::string name = std::string(id) == "pair" ? "Stripe" : "Legacy";
                EXPECT(items[lod]["name"] == name);
                EXPECT(items[lod].contains("lod"));
                if (!items[lod].contains("lod"))
                    continue;
                EXPECT(items[lod]["lod"].is_number_integer());
                EXPECT(items[lod]["lod"] == lod);
                EXPECT(!items[lod].contains("title"));
                EXPECT(items[lod]["kind"] == "skin");
                EXPECT(items[lod]["target"] == "mech-model:thor");
                EXPECT(items[lod]["used"] == true);
            }
            EXPECT(!has_code(owner, "visual-skin-lod-fallback"));
        }
    }
}

TEST(content_report_skin_names_display_safety) {
    const std::vector<std::pair<std::string, bool>> names = {
        {R"(C:\Tiger)", false}, {"/Tiger", false}, {R"(\\server\x)", false},
        {"Tiger\x01", false}, {"Tiger\x7f", false}, {"Tiger\xc2\x85", false},
        {"C:Tiger", false}, {"a C:/Tiger", false}, {R"(a \\server\x)", false},
        {"a FiLe:/Tiger", false}, {"a (/Tiger", false}, {"a /Tiger", false},
        {"Desert (Alt)", true}, {"Foo.", true}, {"Stripe!", true}, {"Stripe ", true},
        {"Stripe+", true}, {"Tiger/Stripe", true}, {"Tiger / ", true},
        {"Tiger /\xc2\xa0", true}, {"Tiger /\xe3\x80\x80", true}};
    for (const auto &[name, safe] : names) {
        for (const bool explicit_pair : {false, true}) {
            Library test;
            auto visual = skin();
            visual["name"] = name;
            visual["files"]["textures"] = "skins/close.txt";
            Json visuals = Json::array({{{"kind", "environment"}, {"target", "world:c1"},
                                        {"files", {{"registry", "environment.txt"}}}}, visual});
            if (explicit_pair) {
                // Rejected and non-skin rows must not consume replacement labels.
                visuals[0] = Json::object();
                visuals[1]["lod"] = 0;
                visual["lod"] = 1;
                visual["files"]["textures"] = "skins/distant.txt";
                visuals.push_back(visual);
            }
            test.pack("names", {{"visuals", visuals}},
                      {{"skins/close.txt", "close"}, {"skins/distant.txt", "distant"},
                       {"environment.txt", "authored"}});
            for (const bool selected : {false, true}) {
                if (selected)
                    put(test.library / "visuals.txt", "pack=names\n");
                const auto report = selection_report(test);
                const auto &owner = source(report, "names");
                const auto &items = owner["adds"]["skins"];
                EXPECT(items.size() == 2);
                for (const auto &item : items) {
                    const std::string label = safe ? name : "Skin 1";
                    EXPECT(item["name"] == label);
                    EXPECT(!item.contains("title"));
                    EXPECT(item["used"] == !explicit_pair);
                }
                size_t warnings = 0;
                std::set<std::string> files;
                for (const auto &problem : owner["problems"]) {
                    if (problem["code"] != "visual-skin-name-replaced")
                        continue;
                    ++warnings;
                    EXPECT(problem["severity"] == "warning");
                    EXPECT(problem["message"].get<std::string>().find(name) == std::string::npos);
                    EXPECT(problem["message"] ==
                           "Model thor shows a skin from pack names as Skin 1.");
                    files.insert(problem["file"].get<std::string>());
                }
                EXPECT(warnings == (safe ? 0 : 1));
                if (!safe) {
                    EXPECT(files.count("skins/close.txt") == 1);
                    EXPECT(files.count("skins/distant.txt") == 0);
                }
                EXPECT(!has_code(owner, "visual-skin-lod-fallback"));
            }
        }
    }

    // Contract 3's worked example, plus independent target/source numbering and
    // order that differs from lexical name order. Repeated pairs share one
    // label and one warning, with the first binding's textures path.
    Library test;
    std::map<std::string, std::string> fixture_files;
    const auto binding = [&](const std::string &name, int lod = -1,
                            const std::string &target = "mech-model:thor") {
        auto value = skin(target);
        value["name"] = name;
        const auto file = target.substr(11) + "/" +
                          (name[0] == '/' ? name.substr(1) : name) + std::to_string(lod) + ".txt";
        value["files"]["textures"] = file;
        fixture_files[file] = "authored";
        if (lod != -1)
            value["lod"] = lod;
        return value;
    };
    const auto worked_visuals = Json::array({
        binding("/Tiger", 0), binding("/Tiger", 1), binding("Skin 1"), binding("/Desert"),
        binding("/Tiger", -1, "mech-model:madcat"),
        binding("/Desert", -1, "mech-model:madcat")});
    const auto reset_visuals = Json::array({binding("/Tiger")});
    const auto reverse_visuals = Json::array({binding("/Tiger", 1), binding("/Tiger", 0)});
    const auto order_visuals = Json::array({binding("/Zulu", 0), binding("/Alpha"),
                                          binding("/Zulu", 1), binding("Skin 2")});
    test.pack("worked", {{"visuals", worked_visuals}}, fixture_files);
    test.pack("reset", {{"visuals", reset_visuals}}, fixture_files);
    test.pack("reverse", {{"visuals", reverse_visuals}}, fixture_files);
    test.pack("order", {{"visuals", order_visuals}}, fixture_files);
    for (const bool selected : {false, true}) {
        if (selected)
            put(test.library / "visuals.txt", "pack=worked\npack=reset\npack=reverse\npack=order\n");
        const auto report = selection_report(test);
        const auto &worked = source(report, "worked");
        std::map<std::pair<std::string, std::string>, size_t> counts;
        for (const auto &item : worked["adds"]["skins"]) {
            ++counts[{item["target"], item["name"]}];
            EXPECT(item["used"] == true);
        }
        EXPECT(counts.size() == 5);
        for (const std::string name : {"Skin 1", "Skin 2", "Skin 3"})
            EXPECT((counts[{"mech-model:thor", name}] == 2));
        for (const std::string name : {"Skin 1", "Skin 2"})
            EXPECT((counts[{"mech-model:madcat", name}] == 2));
        const std::map<std::string, std::string> expected_labels = {
            {"thor/Tiger0.txt", "Skin 2"},
            {"thor/Desert-1.txt", "Skin 3"}, {"madcat/Tiger-1.txt", "Skin 1"},
            {"madcat/Desert-1.txt", "Skin 2"}};
        EXPECT(worked["problems"].size() == expected_labels.size());
        for (const auto &problem : worked["problems"]) {
            EXPECT(problem["code"] == "visual-skin-name-replaced");
            const auto file = problem.value("file", "");
            const auto label = expected_labels.find(file);
            EXPECT(label != expected_labels.end());
            if (label == expected_labels.end())
                continue;
            const auto model = file.substr(0, file.find('/'));
            EXPECT(problem["message"] == "Model " + model +
                   " shows a skin from pack worked as " + label->second + ".");
        }
        const auto &reset = source(report, "reset");
        EXPECT(reset["adds"]["skins"].size() == 2);
        for (const auto &item : reset["adds"]["skins"])
            EXPECT(item["name"] == "Skin 1");
        const auto &reverse = source(report, "reverse");
        EXPECT(reverse["problems"].size() == 1);
        if (!reverse["problems"].empty()) {
            EXPECT(reverse["problems"][0]["code"] == "visual-skin-name-replaced");
            EXPECT(reverse["problems"][0]["file"] == "thor/Tiger1.txt");
        }
        const auto &order = source(report, "order");
        const std::map<std::string, std::string> ordered_labels = {
            {"thor/Zulu0.txt", "Skin 1"}, {"thor/Alpha-1.txt", "Skin 3"}};
        EXPECT(order["problems"].size() == ordered_labels.size());
        for (const auto &problem : order["problems"]) {
            const auto label = ordered_labels.find(problem.value("file", ""));
            EXPECT(label != ordered_labels.end());
            if (label != ordered_labels.end())
                EXPECT(problem["message"] ==
                       "Model thor shows a skin from pack order as " + label->second + ".");
        }
    }

    // Problem files follow portable pack paths, independently of free-text safety.
    const std::vector<std::pair<std::string, bool>> paths = {
        {"skins (v2)/stripe.bwtex", true}, {"visuals/\xc3\xa9/x.bwtex", true},
        {"a+b/c.bwtex", true}, {"skins (/stripe.bwtex", true}, {"/x", false},
        {"C:/x", false}, {"a/../x", false}, {"a\\x", false}, {"a//x", false}, {"con/x", false}};
    for (const auto &[path, safe] : paths) {
        Library path_test;
        auto visual = skin();
        visual["name"] = "/Tiger";
        visual["lod"] = 0;
        const std::string declared = safe ? path : "stripe.txt";
        visual["files"]["textures"] = path;
        path_test.pack("paths", {{"visuals", Json::array({visual})}}, {{declared, "authored"}});
        put(path_test.library / "visuals.txt", "pack=paths\n");
        const auto report = selection_report(path_test);
        const auto &owner = source(report, "paths");
        size_t warnings = 0;
        for (const auto &problem : owner["problems"]) {
            if (problem["code"] != "visual-skin-name-replaced" &&
                problem["code"] != "visual-skin-lod-fallback")
                continue;
            ++warnings;
            EXPECT(problem.contains("file") == safe);
            if (safe && problem.contains("file"))
                EXPECT(problem["file"] == path);
        }
        EXPECT(warnings == (safe ? 2 : 1));
    }
}

// Text the launcher refuses anywhere outside `location` and `file`: it then drops the report
// for every source. These are the shapes used below, not a copy of the runtime's own check.
size_t refused_texts(const Json &value) {
    size_t refused = 0;
    if (value.is_string()) {
        const auto text = value.get<std::string>();
        for (const char *shape : {":\\", "\\\\", " /w", "\x01", "\x7f", "\xc2\x85",
                                  "\xc4\xb0/x", "C:/"})
            refused += text.find(shape) != std::string::npos;
        refused += text.rfind("/", 0) == 0;
    }
    if (value.is_array())
        for (const auto &item : value)
            refused += refused_texts(item);
    if (value.is_object())
        for (auto it = value.begin(); it != value.end(); ++it)
            if (it.key() != "location" && it.key() != "file")
                refused += refused_texts(it.value());
    return refused;
}

const std::vector<std::string> kRefusedNames = {
    "Mechs /w extras", "/x", R"(C:\y)", R"(\\server\x)", "Tab\x01", "Del\x7f", "Next\xc2\x85",
    // A letter outside A to Z before the slash does not make it an ordinary separator.
    "\xc4\xb0/x"};

TEST(content_report_leaves_out_unsafe_source_names) {
    for (const auto &name : kRefusedNames) {
        Library test;
        test.pack("named", {{"visuals", Json::array({skin()})}}, {{"stripe.txt", "authored"}});
        auto manifest = Json::parse(read(test.library / "named/pack.json"));
        manifest["name"] = name;
        put(test.library / "named/pack.json", manifest.dump());
        put(test.write / "mods/mine/mod.txt", "name=" + name + "\nversion=" + name + "\n");
        put(test.write / "mods/other/mod.txt", "name=Safe / name\nversion=1.0\n");
        const auto report = selection_report(test);
        EXPECT(refused_texts(report) == 0);
        // Only the text goes: the pack and the mod still work and are still listed.
        const auto &pack = source(report, "named");
        EXPECT(pack["name"] == "" && pack["used"] == true && pack["version"] == "1.0.0");
        EXPECT(pack["adds"]["skins"][0]["name"] == "Stripe");
        EXPECT(has_code(pack, "report-text-omitted"));
        const auto &mod = source(report, "mine", "player-mod");
        EXPECT(mod["name"] == "" && mod["version"] == "" && mod["used"] == true);
        EXPECT(has_code(mod, "report-text-omitted"));
        const auto &other = source(report, "other", "player-mod");
        EXPECT(other["name"] == "Safe / name" && other["version"] == "1.0");
        EXPECT(!has_code(other, "report-text-omitted"));
    }
}

TEST(content_report_leaves_out_unsafe_visual_targets_and_kinds) {
    const std::vector<std::pair<std::string, std::string>> visuals = {
        {"mech-model:\x01", "model"}, {"world:C:/x", "environment"}, {"/abs", "environment"},
        {"world:c1", "bad\x7f"}, {"world:c1", R"(C:\kind)"}};
    for (const auto &[target, kind] : visuals) {
        Library test;
        test.pack("broken",
                  {{"visuals", Json::array({{{"kind", kind},
                                             {"target", target},
                                             {"files", {{"registry", "stripe.txt"}}}},
                                            skin()})}},
                  {{"stripe.txt", "authored"}});
        const auto report = selection_report(test);
        EXPECT(refused_texts(report) == 0);
        const auto &pack = source(report, "broken");
        // The pack stays listed as broken, with its own error and its other visual.
        EXPECT(pack["used"] == false);
        EXPECT(has_code(pack, "visual-target-invalid") || has_code(pack, "manifest-invalid"));
        EXPECT(pack["adds"]["skins"].size() == 2);  // one for each LOD
        EXPECT(pack["adds"].value("visuals", Json::array()).empty());
        EXPECT(has_code(pack, "report-text-omitted"));
    }
}

TEST(content_report_leaves_out_unsafe_titles_and_messages) {
    for (const auto &title : kRefusedNames) {
        Library test;
        put(test.write / "mods/story/mod.txt",
            "name=Story\ncampaign=one.txt\nmech=" + title + "\nneeds=" + title + "\n");
        put(test.write / "mods/story/one.txt", "name=" + title + "\nmission=c1 2\n");
        const auto report = selection_report(test);
        EXPECT(refused_texts(report) == 0);
        const auto &mod = source(report, "story", "player-mod");
        EXPECT(mod["name"] == "Story");
        // The problems about the bad rows stay, whatever their messages quoted.
        EXPECT(has_code(mod, "mod-mech-invalid") && has_code(mod, "mod-needs-warning"));
        // The campaign can still be chosen: a reader shows its id when it has no title.
        const auto &campaigns = mod["adds"]["campaigns"];
        EXPECT(campaigns.size() == 1);
        EXPECT(campaigns[0]["name"] == "story~one" && !campaigns[0].contains("title"));
        EXPECT(has_code(mod, "report-text-omitted"));
    }
}

TEST(content_report_leaves_out_unsafe_fields_but_keeps_the_item) {
    Library test;
    auto dressed = skin("/abs");
    dressed["lod"] = 0;
    // On its own "C:y" is a drive path, but inside "world:c1/C:y" it is not.
    test.pack("fields",
              {{"visuals", Json::array({{{"kind", "C:y"},
                                         {"target", "world:c1"},
                                         {"files", {{"registry", "stripe.txt"}}}},
                                        dressed})}},
              {{"stripe.txt", "authored"}});
    const auto report = selection_report(test);
    const auto &pack = source(report, "fields");
    EXPECT(pack["adds"]["visuals"].size() == 1);
    EXPECT(!pack["adds"]["visuals"][0].contains("kind"));
    EXPECT(pack["adds"]["skins"].size() == 1);
    EXPECT(!pack["adds"]["skins"][0].contains("target"));
    size_t warnings = 0;
    for (const auto &problem : pack["problems"])
        if (problem["code"] == "report-text-omitted") {
            ++warnings;
            EXPECT(problem["message"].get<std::string>().find("details, 2 in") !=
                   std::string::npos);
        }
    EXPECT(warnings == 1);
}

TEST(content_report_leaves_out_unsafe_text_of_ticks_and_limited_sources) {
    Library test;
    const auto entry = fs::u8path("next\xc2\x85line");
    put(test.write / "campaigns" / entry / "mw3-campaign.txt", "");
    put(test.write / "campaigns" / entry / "mods.txt", "mod=ticked\n");
    put(test.write / "campaigns/ia/mods.txt", "mod=ticked\n");
    put(test.write / "mods/ticked/mod.txt", "name=Ticked\n");
    std::string too_many = "name=/x\n";
    for (int row = 0; row < 1100; ++row)
        too_many += "world=w" + std::to_string(row) + "\n";
    put(test.write / "mods/limited/mod.txt", too_many);
    const auto report = selection_report(test);
    EXPECT(refused_texts(report) == 0);
    const auto &ticked = source(report, "ticked", "player-mod");
    EXPECT(ticked["ticked_for"] == Json::array({"ia"}));
    EXPECT(has_code(ticked, "report-text-omitted"));
    const auto &limited = source(report, "limited", "player-mod");
    EXPECT(limited["name"] == "" && limited["used"] == false);
    EXPECT(has_code(limited, "mod-report-limit") && has_code(limited, "report-text-omitted"));
}

TEST(content_report_refuses_an_entry_it_cannot_show) {
    Library test;
    mech3::ContentReportOptions options;
    options.entry = "a /w";
    bool refused = false;
    try {
        mech3::content_report(test.install.generic_string(), test.write.generic_string(),
                              test.library.generic_string(), "test-1.0", options);
    } catch (const std::runtime_error &) {
        refused = true;
    }
    EXPECT(refused);
}

TEST(content_report_leaves_out_unsafe_folder_names) {
    Library test;
    // U+0085 is the one refused character that both Windows and Linux allow in a folder name.
    const auto folder = fs::u8path("next\xc2\x85line");
    put(test.write / "mods" / folder / "mod.txt", "name=Hidden\n");
    put(test.write / "mods/seen/mod.txt", "name=Seen\n");
    const auto report = selection_report(test);
    EXPECT(refused_texts(report) == 0);
    EXPECT(report["sources"].size() == 1);
    EXPECT(source(report, "seen", "player-mod")["name"] == "Seen");
    EXPECT(has_code(report, "report-text-omitted"));
}

TEST(content_report_skin_name_invalid_pack_id) {
    struct Case {
        std::string folder, target, subject;
        bool safe_id, invalid_id;
    };
    std::vector<Case> cases;
    const std::vector<std::pair<std::string, bool>> folders = {
        {"bad-pack", true}, {"a", true}, {"0_skin-1", true}, {std::string(40, 'p'), true},
        {"Bad-Pack", false}, {"_bad", false}, {"bad pack", false}, {"bad!pack", false},
        {std::string(41, 'p'), false}};
    for (const auto &[folder, safe_id] : folders)
        cases.push_back({folder, "mech-model:thor", "Model thor shows a skin", safe_id, true});
    // Rejected targets stay in the manifest's inventory. Their text must not
    // reach warning prose, even when the pack id also needs to be omitted.
    const std::vector<std::string> invalid_targets = {
        "mech-model:Bad/Thing", "mech-model:a:b", "mech-model:\x01", "no-colon",
        "mech-model:", "mech-model:_thor", "mech-model:Thor",
        "mech-model:" + std::string(33, 'm'), "world:thor"};
    for (const auto &target : invalid_targets) {
        cases.push_back({"desert", target, "A skin", true, false});
        cases.push_back({"Bad-Pack", target, "A skin", false, true});
    }
    for (const auto &model : std::vector<std::string>{"0", "a_b-0", std::string(32, 'm')})
        cases.push_back({"desert", "mech-model:" + model,
                         "Model " + model + " shows a skin", true, true});
    for (const auto &[folder, target, subject, safe_id, invalid_id] : cases) {
        Library test;
        auto visual = skin(target);
        visual["name"] = "/Tiger";
        visual["lod"] = 0;
        test.pack(folder, {{"visuals", Json::array({visual})}}, {{"stripe.txt", "authored"}});
        const auto manifest_path = test.library / folder / "pack.json";
        auto manifest = Json::parse(read(manifest_path));
        if (invalid_id)
            manifest["id"] = "BAD_ID";
        put(manifest_path, manifest.dump());
        put(test.library / "visuals.txt", "pack=" + folder + "\n");
        const auto report = selection_report(test);
        const auto &owner = source(report, folder);
        EXPECT(owner["used"] == false);
        if (invalid_id)
            EXPECT(has_code(owner, "manifest-invalid"));
        else
            EXPECT(has_code(owner, target == "world:thor" ? "visual-kind-target-mismatch" :
                                                          "visual-target-invalid"));
        EXPECT(owner["adds"]["skins"].size() == 1);
        for (const auto &item : owner["adds"]["skins"]) {
            EXPECT(item["name"] == "Skin 1");
            EXPECT(item["used"] == false);
            if (target == "mech-model:\x01")
                EXPECT(!item.contains("target"));
            else
                EXPECT(item["target"] == target);
        }
        // An invalid manifest cannot win a LOD, so it cannot emit a fallback.
        EXPECT(!has_code(owner, "visual-skin-lod-fallback"));
        size_t replacements = 0;
        for (const auto &problem : owner["problems"]) {
            if (problem["code"] != "visual-skin-name-replaced")
                continue;
            ++replacements;
            const std::string attribution = safe_id ? " from pack " + folder : "";
            const std::string action = subject == "A skin" ? " is shown as " : " as ";
            EXPECT(problem["message"] ==
                   subject + attribution + action + "Skin 1.");
            EXPECT(problem["severity"] == "warning");
            EXPECT(problem["file"] == "stripe.txt");
        }
        EXPECT(replacements == 1);
    }
}

TEST(content_report_skin_lod_priority) {
    for (const std::string name : {"Stripe", "/Tiger"}) {
        Library test;
        auto legacy = skin();
        legacy["name"] = name;
        auto close = legacy;
        close["lod"] = 0;
        // Different replacement labels across packs must not change authored priority.
        auto reserved = skin();
        reserved["name"] = "Skin 1";
        test.pack("early", {{"visuals", Json::array({reserved, close})}},
                  {{"stripe.txt", "early"}});
        test.pack("later", {{"visuals", Json::array({legacy})}}, {{"stripe.txt", "later"}});
        for (const bool close_first : {true, false}) {
            put(test.library / "visuals.txt", close_first ? "pack=early\npack=later\n" :
                                                         "pack=later\npack=early\n");
            const auto report = selection_report(test);
            const auto &early = source(report, "early"), &later = source(report, "later");
            EXPECT(early["adds"]["skins"].size() == 3);
            for (const auto &item : early["adds"]["skins"])
                if (item["name"] != "Skin 1") {
                    EXPECT(item["name"] == (name == "/Tiger" ? "Skin 2" : name));
                    EXPECT(item["used"] == close_first);
                }
            EXPECT(later["adds"]["skins"].size() == 2);
            if (later["adds"]["skins"].size() == 2) {
                EXPECT(later["adds"]["skins"][0]["used"] == !close_first);
                EXPECT(later["adds"]["skins"][1]["used"] == true);
            }
            EXPECT(!has_code(early, "visual-skin-lod-fallback"));
            EXPECT(!has_code(later, "visual-skin-lod-fallback"));
        }
    }
}

TEST(content_report_skin_lod_fallback_shared_textures) {
    Library test;
    auto tiger = skin();
    tiger["name"] = "Tiger";
    tiger["lod"] = 0;
    tiger["files"]["textures"] = "skins/shared.bwtex";
    auto camo = tiger;
    camo["name"] = "Camo";
    test.pack("desert", {{"visuals", Json::array({tiger, camo})}},
              {{"skins/shared.bwtex", "authored"}});
    // Other repeated problems must still collapse to a single diagnostic.
    tiger["target"] = "mech-model:unknown";
    camo["target"] = "mech-model:unknown";
    test.pack("unknown", {{"visuals", Json::array({tiger, camo})}},
              {{"skins/shared.bwtex", "authored"}});
    put(test.library / "visuals.txt", "pack=desert\npack=unknown\n");
    const auto report = selection_report(test);
    const auto &owner = source(report, "desert");
    EXPECT(owner["adds"]["skins"].size() == 2);
    EXPECT(owner["problems"].size() == 2);
    for (const auto &problem : owner["problems"]) {
        EXPECT(problem["code"] == "visual-skin-lod-fallback");
        EXPECT(problem["severity"] == "warning");
        EXPECT(problem["file"] == "skins/shared.bwtex");
        EXPECT(problem["message"] ==
               "Model thor uses LOD 0 from pack desert for missing LOD 1.");
    }
    EXPECT(source(report, "unknown")["problems"].size() == 1);
    EXPECT(has_code(source(report, "unknown"), "visual-target-unknown"));
}

TEST(content_report_skin_lod_fallback_scope) {
    for (const bool longest : {false, true}) {
        // Maximum identities must survive safe_message intact. Arbitrary skin text
        // belongs only in the inventory, never in the fallback warning.
        const std::string model = longest ? std::string(32, 'm') : "thor";
        const std::string pack_id = longest ? std::string(40, 'p') : "owner";
        const std::string skin_name = longest ? std::string(64, 's') : "Stripe";
        for (int lod = 0; lod != 2; ++lod) {
            Library test;
            if (longest) {
                put(test.write / "mods/model-provider/mod.txt",
                    "name=Model Provider\nmech=longmodel tech=sphere mass=50 class=medium model=" +
                        model + "\n");
                put(test.write / "campaigns/ia/mods.txt", "mod=model-provider\n");
            }
            auto visual = skin("mech-model:" + model);
            visual["name"] = skin_name;
            visual["lod"] = lod;
            const std::string textures = "skins/lod" + std::to_string(lod) + "/stripe.txt";
            visual["files"]["textures"] = textures;
            test.pack(pack_id, {{"visuals", Json::array({visual})}}, {{textures, "authored"}});
            auto ineligible = visual;
            ineligible["name"] = "Gated";
            ineligible["needs_gameplay"] = true;
            test.pack("gated", {{"visuals", Json::array({ineligible})},
                                {"gameplay", {{"root", "mod"}}}},
                      {{textures, "authored"}, {"mod/mod.txt", "name=Gated\n"}});
            auto unknown = visual;
            unknown["target"] = "mech-model:unknown";
            test.pack("unknown", {{"visuals", Json::array({unknown})}}, {{textures, "authored"}});
            for (const std::string selection : {
                     std::string("absent"), std::string(),
                     std::string("pack=gated\npack=unknown\n"),
                     "pack=" + pack_id + "\npack=gated\npack=unknown\n"}) {
                if (selection != "absent")
                    put(test.library / "visuals.txt", selection);
                const auto report = selection_report(test);
                const auto &owner = source(report, pack_id);
                const bool used = selection == "absent" ||
                                  selection.find("pack=" + pack_id) != std::string::npos;
                const bool fallback = selection != "absent" && used;
                EXPECT(owner["adds"]["skins"].size() == 1); // Never invent the fallback slot.
                EXPECT(owner["adds"]["skins"][0]["name"] ==
                       skin_name);
                EXPECT(owner["adds"]["skins"][0]["lod"] == lod);
                EXPECT(!owner["adds"]["skins"][0].contains("title"));
                EXPECT(owner["adds"]["skins"][0]["used"] == used);
                EXPECT(has_code(owner, "visual-skin-lod-fallback") == fallback);
                if (fallback)
                    EXPECT(owner["problems"].size() == 1);
                if (fallback && !owner["problems"].empty()) {
                    const auto &problem = owner["problems"][0];
                    EXPECT(problem["severity"] == "warning");
                    EXPECT(problem["file"] == textures);
                    EXPECT(problem["message"] == "Model " + model + " uses LOD " +
                           std::to_string(lod) + " from pack " + pack_id + " for missing LOD " +
                           std::to_string(1 - lod) + ".");
                }
                EXPECT(!has_code(source(report, "gated"), "visual-skin-lod-fallback"));
                EXPECT(!has_code(source(report, "unknown"), "visual-skin-lod-fallback"));
            }
        }
    }
}

namespace {
std::string make_hud_mw3h(unsigned width = 2, unsigned height = 2) {
    std::string bytes = "MW3H";
    const auto append_u32 = [&](uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<char>(value >> shift));
    };
    const auto append_f32 = [&](float value) {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, 4);
        append_u32(bits);
    };
    append_u32(width);
    append_u32(height);
    append_f32(0.0f);
    append_f32(0.0f);
    append_f32(1.0f);
    append_f32(1.0f);
    bytes.append(size_t(width) * height * 4, '\xff');
    return bytes;
}

void add_named_hud_pack(Library &test, const std::string &id,
                        const std::map<std::string, std::string> &artwork) {
    Json records = Json::array();
    std::map<std::string, std::string> files;
    for (const auto &[key, rel] : artwork) {
        records.push_back({{"name", key}, {"image", rel}});
        files[rel] = make_hud_mw3h();
    }
    Json registry = {{"schema_version", 1}, {"profile", "modular-hud-v1"}, {"artwork", records}};
    files["ui/hud.json"] = registry.dump();
    Json visual = {{"target", "game:mw3"},
                   {"kind", "ui"},
                   {"files", {{"registry", "ui/hud.json"}}},
                   {"options", {{"hud_profile", "modular-hud-v1"}}}};
    test.pack(id, {{"visuals", Json::array({visual})}}, files);
    const auto manifest_path = test.library / id / "pack.json";
    auto manifest = Json::parse(read(manifest_path));
    for (const auto &[key, rel] : artwork)
        manifest["files"][rel]["format"] = "MW3H-v1";
    put(manifest_path, manifest.dump());
}

Json contextual_report(const Library &test, const mech3::ContentReportOptions &options) {
    const auto report = Json::parse(mech3::content_report(
        test.install.generic_string(), test.write.generic_string(),
        test.library.generic_string(), "test-1.0", options));
    const fs::path schema_path = fs::path(MW3_SOURCE_DIR).parent_path().parent_path() /
                                 "docs/packs/schemas/content-report-v1.schema.json";
    const auto schema = Json::parse(read(schema_path));
    shape(report, schema, schema);
    return report;
}
} // namespace

TEST(content_report_hud_contexts_modes_absent_empty_and_schema) {
    Library test;
    add_named_hud_pack(test, "pack-compass", {{"compass/frame", "ui/compass.rgba"}});
    add_named_hud_pack(test, "pack-heat",
                       {{"compass/frame", "ui/compass-b.rgba"}, {"heat/meter", "ui/heat.rgba"}});

    // Absent visuals.txt -> unavailable, no context, inventory rows.
    mech3::ContentReportOptions options;
    options.hud_mode = "core-critical";
    options.entry = "ia";
    {
        const auto report = contextual_report(test, options);
        EXPECT(report["hud"]["resolution"] == "unavailable");
        EXPECT(!report["hud"].contains("context"));
        EXPECT(report["hud"]["artwork"].size() == 2);
        EXPECT(report["hud"]["artwork"][0]["key"] == "compass/frame");
        EXPECT(report["hud"]["artwork"][0]["state"] == "inventory");
        EXPECT(!report["hud"]["artwork"][0].contains("named_winner"));
        EXPECT(!report["hud"]["artwork"][0]["candidates"][0].contains("selected"));
    }

    // Empty present visuals.txt -> context with empty pack_order.
    put(test.library / "visuals.txt", "");
    {
        const auto report = contextual_report(test, options);
        EXPECT(report["hud"]["resolution"] == "pending-draw");
        EXPECT(report["hud"]["context"]["pack_order"].empty());
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["selected"] == false);
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["reason"] == "not-selected");
        EXPECT(!report["hud"]["artwork"][0].contains("named_winner"));
    }

    // Original mode -> resolution original, row state original, no named_winner.
    put(test.library / "visuals.txt", "pack=pack-compass\npack=pack-heat\n");
    {
        mech3::ContentReportOptions original_options;
        original_options.hud_mode = "original";
        original_options.entry = "ia";
        const auto report = contextual_report(test, original_options);
        EXPECT(report["hud"]["resolution"] == "original");
        EXPECT(report["hud"]["context"]["mode"] == "original");
        EXPECT(report["hud"]["context"]["pack_order"] ==
               Json::array({"pack-compass", "pack-heat"}));
        for (const auto &row : report["hud"]["artwork"]) {
            EXPECT(row["state"] == "original");
            EXPECT(!row.contains("named_winner"));
            EXPECT(!row.contains("winner"));
            EXPECT(!row.contains("legacy_input_winner"));
        }
        EXPECT(has_code(source(report, "pack-compass"), "hud-mode-original"));
    }

    // Core-critical mode -> pending-draw, named_winner per key in visuals.txt order.
    {
        const auto report = contextual_report(test, options);
        EXPECT(report["hud"]["resolution"] == "pending-draw");
        EXPECT(report["hud"]["context"]["mode"] == "core-critical");
        EXPECT(report["hud"]["context"]["entry"] == "ia");
        EXPECT(report["hud"]["context"]["game_mode"] == "single");
        const auto &compass = report["hud"]["artwork"][0];
        const auto &heat = report["hud"]["artwork"][1];
        EXPECT(compass["key"] == "compass/frame");
        EXPECT(compass["state"] == "pending-draw");
        EXPECT(compass["named_winner"] ==
               Json({{"pack_id", "pack-compass"}, {"binding", "game:mw3/ui/0"}}));
        EXPECT(!compass.contains("winner"));
        EXPECT(!compass.contains("legacy_input_winner"));
        EXPECT(compass["candidates"].size() == 2);
        EXPECT(compass["candidates"][0]["reason"] == "available");
        EXPECT(compass["candidates"][1]["reason"] == "shadowed");
        EXPECT(heat["key"] == "heat/meter");
        EXPECT(heat["named_winner"] ==
               Json({{"pack_id", "pack-heat"}, {"binding", "game:mw3/ui/0"}}));
        EXPECT(has_code(source(report, "pack-heat"), "hud-shadowed"));
        const auto &compass_visuals = source(report, "pack-compass")["adds"]["visuals"];
        EXPECT(compass_visuals.size() == 2);
        EXPECT(compass_visuals[0]["name"] == "game:mw3/ui/0");
        EXPECT(compass_visuals[0]["ui_profile"] == "modular-hud-v1");
        EXPECT(compass_visuals[0]["ui_kind"] == "hud");
        EXPECT(compass_visuals[1]["name"] == "hud/artwork/compass/frame");
        EXPECT(compass_visuals[1]["binding"] == "game:mw3/ui/0");
    }
}

TEST(content_report_hud_legacy_only_and_broken_fallback) {
    Library test;
    const Json legacy_reg = {
        {"schema_version", 2},
        {"payload_profile", "prepared-ui-v1"},
        {"kind", "hud"},
        {"sprites", {{"0000000000000001", "ui/sprites/0000000000000001.rgba"}}},
        {"background", nullptr}};
    test.pack("legacy-only",
              {{"visuals", Json::array({{{"target", "game:mw3"},
                                         {"kind", "ui"},
                                         {"files", {{"registry", "ui/ui.json"}}}}})}},
              {{"ui/ui.json", legacy_reg.dump()},
               {"ui/sprites/0000000000000001.rgba", make_hud_mw3h()}});
    put(test.library / "visuals.txt", "pack=legacy-only\n");
    mech3::ContentReportOptions options;
    options.hud_mode = "core-critical";
    {
        const auto report = contextual_report(test, options);
        EXPECT(report["hud"]["resolution"] == "pending-draw");
        EXPECT(report["hud"]["artwork"].empty());
        const auto &visuals = source(report, "legacy-only")["adds"]["visuals"];
        EXPECT(visuals.size() == 1);
        EXPECT(visuals[0]["name"] == "game:mw3/ui/0");
        EXPECT(visuals[0]["ui_profile"] == "prepared-ui-v1");
        EXPECT(visuals[0]["ui_kind"] == "hud");
    }

    // Broken HUD pack falls back to later selected pack in visuals.txt order.
    add_named_hud_pack(test, "broken-hud", {{"compass/frame", "ui/compass.rgba"}});
    put(test.library / "broken-hud/ui/compass.rgba",
        std::string("BAD!") + std::string(40, '\0'));
    add_named_hud_pack(test, "fallback-hud", {{"compass/frame", "ui/compass.rgba"}});
    put(test.library / "visuals.txt", "pack=broken-hud\npack=fallback-hud\n");
    {
        const auto report = contextual_report(test, options);
        EXPECT(has_code(source(report, "broken-hud"), "hud-resource-invalid"));
        EXPECT(report["hud"]["artwork"].size() == 1);
        EXPECT(report["hud"]["artwork"][0]["named_winner"]["pack_id"] == "fallback-hud");
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["pack_id"] == "broken-hud");
        EXPECT(report["hud"]["artwork"][0]["candidates"][0]["reason"] == "invalid");
        EXPECT(report["hud"]["artwork"][0]["candidates"][1]["pack_id"] == "fallback-hud");
        EXPECT(report["hud"]["artwork"][0]["candidates"][1]["reason"] == "available");
    }
}

TEST(content_report_hud_command_options_and_legacy_input_cap) {
    Library test;
    put(test.library / "visuals.txt", "");
    std::vector<std::string> base = {"mw3",
                                     "--content-report",
                                     "--install",
                                     test.install.string(),
                                     "--write-dir",
                                     test.write.string(),
                                     "--pack-library",
                                     test.library.string()};

    // Default --cc-hud is original, --entry is mw3, --game-mode is single.
    {
        const auto result = report_command(test.root, base);
        EXPECT(result.status == 0);
        const auto report = Json::parse(result.output);
        EXPECT(report["hud"]["resolution"] == "original");
        EXPECT(report["hud"]["context"]["mode"] == "original");
        EXPECT(report["hud"]["context"]["entry"] == "mw3");
        EXPECT(report["hud"]["context"]["game_mode"] == "single");
        EXPECT(!report["hud"]["context"].contains("legacy_inputs"));
    }

    // Repeated --cc-hud-artwork preserves order and duplicates up to 64.
    {
        auto args = base;
        args.insert(args.end(), {"--cc-hud", "core-critical", "--entry", "mp", "--game-mode",
                                 "network", "--cc-hud-artwork", "alpha", "--cc-hud-artwork",
                                 "beta", "--cc-hud-artwork", "alpha"});
        const auto result = report_command(test.root, args);
        EXPECT(result.status == 0);
        const auto report = Json::parse(result.output);
        EXPECT(report["hud"]["resolution"] == "pending-draw");
        EXPECT(report["hud"]["context"]["mode"] == "core-critical");
        EXPECT(report["hud"]["context"]["entry"] == "mp");
        EXPECT(report["hud"]["context"]["game_mode"] == "network");
        EXPECT(report["hud"]["context"]["legacy_inputs"].size() == 3);
        EXPECT(report["hud"]["context"]["legacy_inputs"][0]["location"] == "alpha");
        EXPECT(report["hud"]["context"]["legacy_inputs"][1]["location"] == "beta");
        EXPECT(report["hud"]["context"]["legacy_inputs"][2]["location"] == "alpha");
    }

    // Exactly 64 legacy inputs accepted; 65th rejected visibly with exit status 2.
    {
        auto args64 = base;
        for (int i = 0; i < 64; ++i)
            args64.insert(args64.end(), {"--cc-hud-artwork", "dir-" + std::to_string(i)});
        const auto ok = report_command(test.root, args64);
        EXPECT(ok.status == 0);
        EXPECT(Json::parse(ok.output)["hud"]["context"]["legacy_inputs"].size() == 64);

        auto args65 = args64;
        args65.insert(args65.end(), {"--cc-hud-artwork", "dir-64"});
        const auto rejected = report_command(test.root, args65);
        EXPECT(rejected.status == 2);
        EXPECT(rejected.output.empty());
        EXPECT(!rejected.error.empty());
    }
}
