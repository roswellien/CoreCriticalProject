#include "frontend/sdl/hud_selection_adapter.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "upgrades/mods/content_io.h"

namespace sdlfe {
HudArtworkSelection build_hud_artwork_selection(const mech3::HudStartupResult& startup) {
  HudArtworkSelection selection;
  if (!startup.has_context || startup.mode != mech3::HudMode::core_critical) return selection;

  selection.decoded_limit_bytes =
      std::min<uint64_t>(startup.decoded_limit, platform::kHudDecodeLimitBytes);

  // Index each pack's named record paths by (installed_folder, binding_index, key).
  std::map<std::tuple<std::string, size_t, std::string>, std::pair<std::string, std::string>>
      named_paths;
  std::map<std::string, std::vector<const mech3::HudPackRecords*>> packs_by_id;
  for (const auto& pack : startup.packs) {
    if (!pack.eligible || pack.pack_id.empty()) continue;
    packs_by_id[pack.pack_id].push_back(&pack);
    const std::filesystem::path pack_root =
        std::filesystem::absolute(std::filesystem::u8path(pack.folder));
    for (const auto& registry : pack.named_registries) {
      if (!registry.valid) continue;
      for (const auto& record : registry.records) {
        std::string open_path;
        if (!mech3::content_io::utf8(pack_root / std::filesystem::u8path(record.image), &open_path))
          continue;
        named_paths.emplace(std::make_tuple(pack.installed_folder, registry.binding_index,
                                            record.name),
                            std::make_pair(std::move(open_path), record.image));
      }
    }
  }
  for (auto& [pack_id, entries] : packs_by_id) {
    std::sort(entries.begin(), entries.end(),
              [](const mech3::HudPackRecords* left, const mech3::HudPackRecords* right) {
                return left->installed_folder < right->installed_folder;
              });
  }

  // Preserve every selected named candidate (not only the provisional winner) so
  // draw-time decode failures fall through to the next selected pack in order.
  std::map<std::string, std::vector<HudNamedCandidate>> named_by_folder;
  for (const auto& row : startup.resolution.artwork) {
    for (const auto& candidate : row.candidates) {
      if (!candidate.selected.value_or(false)) continue;
      const auto path_it = named_paths.find(
          std::make_tuple(candidate.installed_folder, candidate.binding_index, row.name));
      if (path_it == named_paths.end()) continue;
      HudNamedCandidate entry;
      entry.key = row.name;
      entry.path = path_it->second.first;
      entry.image_path = path_it->second.second;
      entry.binding = candidate.binding_index;
      entry.valid = candidate.valid;
      named_by_folder[candidate.installed_folder].push_back(std::move(entry));
    }
  }

  for (const auto& pack_id : startup.pack_order) {
    const auto found = packs_by_id.find(pack_id);
    if (found == packs_by_id.end()) continue;
    for (const mech3::HudPackRecords* pack : found->second) {
      HudSelectedPackInput pack_input;
      pack_input.source = pack_id;
      const auto named_it = named_by_folder.find(pack->installed_folder);
      if (named_it != named_by_folder.end()) pack_input.named = named_it->second;
      for (const auto& legacy_binding : pack->legacy_hud) {
        if (!legacy_binding.valid || legacy_binding.ui_kind != "hud") continue;
        HudLegacyBindingInput legacy_input;
        legacy_input.binding = legacy_binding.binding_index;
        for (const auto& sprite : legacy_binding.sprites) {
          legacy_input.files.push_back({sprite.identity, sprite.open_path, sprite.image_path});
        }
        if (!legacy_input.files.empty()) pack_input.legacy.push_back(std::move(legacy_input));
      }
      if (!pack_input.named.empty() || !pack_input.legacy.empty())
        selection.packs.push_back(std::move(pack_input));
    }
  }
  return selection;
}
}  // namespace sdlfe
