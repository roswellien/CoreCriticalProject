#pragma once

#include "platform/prepared_skins.h"
#include "upgrades/mods/pack_manifest.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>

namespace platform::prepared {

class PackVisualError : public std::runtime_error {
  public:
    PackVisualError(std::string problem_code, const std::string &message)
        : std::runtime_error(message), code(std::move(problem_code)) {}
    std::string code;
};

struct PackFileSet {
    std::map<std::string, uint64_t> files;
    mutable std::atomic_size_t payload_reads{0};
    // Host-only fault injection for deterministic admission/swap checks.
    // A manifest can never supply a callback.
    mutable std::function<void(const std::string &)> on_open_for_test;
};
struct PackModelSource {
    std::string pack;
    std::optional<std::string> normals, materials, emission;
    std::shared_ptr<const PackFileSet> files;
};
struct PackVisualBinding {
    std::string pack;
    mech3::PackVisual visual;
    std::shared_ptr<const PackFileSet> files;
};
struct PackPayload {
    uint64_t bytes{};
    std::string sha256;
    std::shared_ptr<std::istream> input;
};
struct PackVisualBudget {
    size_t bindings{};
    uint64_t bytes{};
    std::set<std::string> files;
};
std::vector<PackVisualBinding>
select_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                    const std::vector<std::string> &mounted_mod_roots,
                    std::vector<std::string> &log,
                    const std::map<std::string, int> &selection_lines = {});
bool admit_pack_visual(const PackVisualBinding &binding, PackVisualBudget &budget,
                       std::vector<std::string> &log);
void log_pack_visuals(const std::vector<std::string> &log);
PackPayload read_pack_payload(const PackFileSet &files, const std::string &path);
std::unique_ptr<std::istream> open_pack_visual_payload(const PackFileSet &files,
                                                       const std::string &path);

// The binding carries its immutable origin across options copies. Explicit
// bindings never acquire an origin merely because another session used a path.
template <typename Assets>
void register_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                           const std::vector<std::string> &mounted_mod_roots, Assets &assets,
                           std::vector<std::string> &log, bool supported_backend = true,
                           const std::map<std::string, int> &selection_lines = {}) {
    const bool stale =
        std::any_of(configured_skin_catalog()->begin(), configured_skin_catalog()->end(),
                    [](const auto &skin) {
                        return bool(skin.pack_files[0]) || bool(skin.pack_files[1]);
                    });
    if (ids.empty() && !stale)
        return;
    auto catalog = *configured_skin_catalog();
    catalog.erase(std::remove_if(catalog.begin(), catalog.end(),
                                 [](const auto &skin) {
                                     return bool(skin.pack_files[0]) || bool(skin.pack_files[1]);
                                 }),
                  catalog.end());
    if (stale)
        configured_skin_catalog() = std::make_shared<const SkinCatalog>(catalog);
    if (ids.empty())
        return;
    if (!supported_backend) {
        log.push_back("Pack visuals: skipped; renderer backend does not support prepared visuals");
        return;
    }
    std::map<std::pair<std::string, std::string>, std::string> owners;
    for (const auto &model : assets.models)
        owners.emplace(std::make_pair(model.chassis, model.lod), "explicit --cc-model");
    std::map<size_t, std::array<std::string, 2>> skin_owners;
    // Ours (#971): one HD cockpit per roster model; the first pack listed wins, as for models.
    std::map<std::string, std::string> cockpit_owners;
    PackVisualBudget budget;
    for (auto binding : select_pack_visuals(library, ids, mounted_mod_roots, log, selection_lines)) {
        auto &visual = binding.visual;
        const auto model = visual.target.substr(std::string("mech-model:").size());
        const auto lod = std::to_string(visual.lod);
        if (visual.kind == "model") {
            const auto key = std::make_pair(model, lod);
            const auto found = owners.find(key);
            if (found != owners.end()) {
                log.push_back("Pack visuals " + binding.pack + ": " + visual.target + " LOD " +
                              lod + " skipped; first selection from " + found->second + " wins");
                continue;
            }
            const auto has_auxiliary = [&](const auto &records) {
                return std::any_of(records.begin(), records.end(), [&](const auto &record) {
                    return record.chassis == model && record.lod == lod;
                });
            };
            if (has_auxiliary(assets.normals))
                visual.files.erase("normals");
            if (has_auxiliary(assets.materials))
                visual.files.erase("materials");
            if (!admit_pack_visual(binding, budget, log))
                continue;
            auto source = std::make_shared<PackModelSource>();
            source->pack = binding.pack;
            source->files = binding.files;
            if (const auto emission = visual.files.find("emission"); emission != visual.files.end())
                source->emission = emission->second;
            if (visual.files.count("normals")) {
                source->normals = visual.files.at("normals");
                assets.normals.push_back({model, lod, *source->normals});
            }
            if (visual.files.count("materials")) {
                source->materials = visual.files.at("materials");
                assets.materials.push_back({model, lod, *source->materials});
            }
            assets.models.push_back({model, lod, visual.files.at("mesh"),
                                     visual.files.at("textures"), std::move(source)});
            owners.emplace(key, binding.pack);
        } else if (visual.kind == "cockpit") {
            const auto found = cockpit_owners.find(model);
            if (found != cockpit_owners.end()) {
                log.push_back("Pack visuals " + binding.pack + ": " + visual.target +
                              " cockpit skipped; first selection from " + found->second + " wins");
                continue;
            }
            if (!admit_pack_visual(binding, budget, log))
                continue;
            auto source = std::make_shared<PackModelSource>();
            source->pack = binding.pack;
            source->files = binding.files;
            const auto optional_role = [&](const char *role) -> std::optional<std::string> {
                const auto file = visual.files.find(role);
                if (file == visual.files.end())
                    return std::nullopt;
                return file->second;
            };
            source->normals = optional_role("normals");
            source->materials = optional_role("materials");
            assets.cockpits.push_back({model, visual.files.at("mesh"), visual.files.at("textures"),
                                       visual.files.at("marks"), source->normals,
                                       source->materials, std::move(source)});
            cockpit_owners.emplace(model, binding.pack);
        } else {
            auto found = std::find_if(catalog.begin(), catalog.end(), [&](const auto &skin) {
                return skin.chassis == model && skin.name == visual.name;
            });
            std::array<bool, 2> wins{};
            for (int slot = 0; slot != 2; ++slot)
                wins[slot] = (visual.lod == -1 || visual.lod == slot) &&
                             (found == catalog.end() || found->textures[slot].empty());
            if (!wins[0] && !wins[1]) {
                log.push_back("Pack visuals " + binding.pack + ": skin " + visual.name +
                              " skipped; first model/name/LOD selection wins");
                continue;
            }
            if (found == catalog.end() && catalog.size() >= 128) {
                log.push_back("Pack visuals " + binding.pack + ": skin " + visual.name +
                              " skipped; 128-skin catalogue limit exceeded");
                continue;
            }
            if (!admit_pack_visual(binding, budget, log))
                continue;
            if (found == catalog.end()) {
                const auto id = binding.pack + ":" + model + ":" + std::to_string(catalog.size());
                catalog.push_back({id, visual.name, model, {}, {}});
                found = std::prev(catalog.end());
            }
            const auto index = static_cast<size_t>(found - catalog.begin());
            for (int slot = 0; slot != 2; ++slot) {
                if (wins[slot]) {
                    found->textures[slot] = visual.files.at("textures");
                    found->pack_files[slot] = binding.files;
                    // A won slot always starts empty, but clearing it keeps a skin without
                    // normals on the model's normals even if that invariant changes.
                    const auto normals = visual.files.find("normals");
                    found->normals[slot] =
                        normals == visual.files.end() ? std::string{} : normals->second;
                    skin_owners[index][slot] = binding.pack;
                }
            }
        }
    }
    // Fallback must wait until later packs have offered their unclaimed LODs.
    for (const auto &[index, packs] : skin_owners) {
        auto &skin = catalog[index];
        for (int slot = 0; slot != 2; ++slot) {
            if (skin.textures[slot].empty()) {
                const int source = 1 - slot;
                skin.textures[slot] = skin.textures[source];
                skin.pack_files[slot] = skin.pack_files[source];
                skin.normals[slot] = skin.normals[source];
                log.push_back("visual-skin-lod-fallback: " + mech3::skin_lod_fallback_message(
                    skin.chassis, slot, packs[source]));
                break;
            }
        }
    }
    // Preserve explicit identities, pack priority and manifest order verbatim.
    configured_skin_catalog() = std::make_shared<const SkinCatalog>(std::move(catalog));
}
} // namespace platform::prepared
