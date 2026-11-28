#include "check.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

#include <nlohmann-json/json.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "gamez/zutil/zutl_path.h"
#include "mech3/mods.h"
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
    EXPECT(report["report_version"] == "1.0");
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
              {{"mod/mod.txt", "name=Provider\nworld=custom\ncampaign=story.txt\nmech=custommech "
                               "tech=sphere mass=50 class=medium model=custommodel\n"},
               {"mod/story.txt", "name=Custom story\nmission=custom 1\n"},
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
