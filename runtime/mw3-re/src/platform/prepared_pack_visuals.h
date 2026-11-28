#pragma once

#include "platform/prepared_skins.h"
#include "upgrades/mods/pack_manifest.h"

#include <istream>
#include <map>
#include <memory>
#include <optional>

namespace platform::prepared {

struct PackVisualBinding {
    std::string pack;
    mech3::PackVisual visual;
};

class PackVisualError : public std::runtime_error {
  public:
    PackVisualError(std::string problem_code, const std::string &message)
        : std::runtime_error(message), code(std::move(problem_code)) {}
    std::string code;
};

struct PackModelSource {
    std::string pack, normals, materials;
};

// Track accepted bindings, not just paths: an explicit winner may use the same
// files as a schema 3 candidate and must retain the legacy loader's behavior.
void remember_pack_model(const std::string &model, const std::string &lod, const std::string &mesh,
                         const std::string &textures, PackModelSource source);
std::optional<PackModelSource> pack_model_source(const std::string &model, const std::string &lod,
                                                 const std::string &mesh,
                                                 const std::string &textures);

// Selection reads metadata only. Paths in the result have passed the shared
// manifest reader and are pinned for bounded, link-free reads at decode time.
std::vector<PackVisualBinding>
select_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                    const std::vector<std::string> &mounted_mod_roots,
                    std::vector<std::string> &log);
std::unique_ptr<std::istream> open_pack_visual_payload(const std::string &path);
std::string pack_visual_sha256(const std::string &path);

// Both launch routes populate the same options and model-keyed catalogue.
// Keeping this generic avoids adding an SDL dependency to the native core.
template <typename Assets>
void register_pack_visuals(const std::string &library, const std::vector<std::string> &ids,
                           const std::vector<std::string> &mounted_mod_roots, Assets &assets,
                           std::vector<std::string> &log) {
    if (ids.empty())
        return;
    const auto bindings = select_pack_visuals(library, ids, mounted_mod_roots, log);
    std::map<std::pair<std::string, std::string>, std::string> owners;
    for (const auto &model : assets.models)
        owners.emplace(std::make_pair(model.chassis, model.lod), "explicit --cc-model");
    auto catalog = *configured_skin_catalog();
    for (const auto &binding : bindings) {
        const auto &visual = binding.visual;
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
            // Explicit auxiliary flags also keep their existing precedence.
            const auto has_auxiliary = [&](const auto &records) {
                return std::any_of(records.begin(), records.end(), [&](const auto &record) {
                    return record.chassis == model && record.lod == lod;
                });
            };
            assets.models.push_back(
                {model, lod, visual.files.at("mesh"), visual.files.at("textures")});
            PackModelSource source{binding.pack, {}, {}};
            if (visual.files.count("normals") && !has_auxiliary(assets.normals)) {
                assets.normals.push_back({model, lod, visual.files.at("normals")});
                source.normals = visual.files.at("normals");
            }
            if (visual.files.count("materials") && !has_auxiliary(assets.materials)) {
                assets.materials.push_back({model, lod, visual.files.at("materials")});
                source.materials = visual.files.at("materials");
            }
            remember_pack_model(model, lod, visual.files.at("mesh"), visual.files.at("textures"),
                                std::move(source));
            owners.emplace(key, binding.pack);
        } else {
            const auto duplicate =
                std::find_if(catalog.begin(), catalog.end(), [&](const auto &skin) {
                    return skin.chassis == model && skin.name == visual.name;
                });
            if (duplicate != catalog.end() || catalog.size() >= 128) {
                log.push_back("Pack visuals " + binding.pack + ": skin " + visual.name +
                              " skipped; duplicate model/name or catalogue limit");
                continue;
            }
            const auto &texture = visual.files.at("textures");
            // Contract 4 has one texture role, not separate close/distance roles.
            // The existing skin cache verifies it against each selected mesh.
            const auto id = binding.pack + ":" + model + ":" + std::to_string(catalog.size());
            catalog.push_back({id, visual.name, model, {texture, texture}, true});
            if (visual.files.count("normals"))
                log.push_back("Pack visuals " + binding.pack + ": skin " + visual.name +
                              " normals ignored; catalogue has no per-skin normal slot");
        }
    }
    std::sort(catalog.begin(), catalog.end(),
              [](const auto &a, const auto &b) { return a.id < b.id; });
    configured_skin_catalog() = std::make_shared<const SkinCatalog>(std::move(catalog));
}
} // namespace platform::prepared
