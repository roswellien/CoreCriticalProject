#include "hud_records.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace mech3 {
HudResolution resolve_hud_records(const std::vector<HudPack> &packs,
                                  const std::optional<HudContext> &context,
                                  const HudLegacyBudget &legacy, std::uint64_t decoded_limit) {
    HudResolution result;
    // Injectable limits can tighten the contract ceiling, never raise it.
    const auto limit = std::min(decoded_limit, kHudDecodedLimit);
    const bool charge_images = context && context->mode == HudMode::core_critical;
    std::map<std::string, size_t> selected_order;
    if (context) {
        for (size_t index = 0; index < context->pack_order.size(); ++index) {
            // emplace retains the first occurrence, including for direct API callers.
            selected_order.emplace(context->pack_order[index], index);
        }
    }
    const auto add_problem = [&](const HudSource &source, ContentProblem problem) {
        if (!pack_relative_path_valid(problem.file))
            problem.file.clear();
        result.problems.push_back({source, std::move(problem)});
    };
    const auto charge_image = [&](const HudSource &source, const std::string &image,
                                  std::uint64_t bytes) {
        if (bytes > limit - result.decoded_bytes) {
            add_problem(source, {"hud-limit-exceeded", "error",
                                 "The HUD image exceeds the decoded byte limit.", image});
            return false;
        }
        result.decoded_bytes += bytes;
        result.charged_images.push_back({source, image});
        return true;
    };
    if (charge_images) {
        std::vector<HudStandaloneCharge> standalone = legacy.standalone;
        std::sort(standalone.begin(), standalone.end(), [](const auto &left, const auto &right) {
            return std::tie(left.input_index, left.image) <
                   std::tie(right.input_index, right.image);
        });
        std::set<std::pair<size_t, std::string>> standalone_paths;
        for (const auto &image : standalone) {
            const auto identity = std::make_pair(image.input_index, image.image);
            if (standalone_paths.count(identity))
                continue;
            const HudSource source{"", image.input_index, ""};
            const bool accepted = charge_image(source, image.image, image.decoded_bytes);
            if (accepted)
                standalone_paths.insert(identity);
        }
    }
    std::set<std::string> legacy_visited_pack_ids;
    std::vector<const HudPack *> ordered;
    for (const auto &pack : packs)
        ordered.push_back(&pack);
    std::sort(ordered.begin(), ordered.end(), [&](const auto *left, const auto *right) {
        const auto left_order = selected_order.find(left->manifest.id);
        const auto right_order = selected_order.find(right->manifest.id);
        const bool left_selected = left_order != selected_order.end();
        const bool right_selected = right_order != selected_order.end();
        if (left_selected != right_selected)
            return left_selected;
        const bool different_selected_places =
            left_selected && left_order->second != right_order->second;
        if (different_selected_places)
            return left_order->second < right_order->second;
        return std::tie(left->manifest.id, left->installed_folder) <
               std::tie(right->manifest.id, right->installed_folder);
    });
    std::map<std::string, HudArtworkResolution> rows;
    std::set<std::pair<std::string, std::string>> charged_paths;
    for (const auto *pack : ordered) {
        const auto &manifest = pack->manifest;
        const HudSource source{manifest.id, std::nullopt, pack->installed_folder};
        for (const auto &problem : manifest.problems)
            add_problem(source, problem);
        const bool pack_selected = selected_order.count(manifest.id) != 0;
        const bool pack_valid = manifest.usable() && pack->eligible;
        std::vector<const HudRegistry *> registries;
        for (const auto &registry : pack->registries)
            registries.push_back(&registry);
        std::sort(registries.begin(), registries.end(), [](const auto *left, const auto *right) {
            return left->binding_index < right->binding_index;
        });
        for (const auto *registry : registries) {
            for (const auto &problem : registry->problems)
                add_problem(source, problem.problem);
            // Binding faults exclude all its records, just like an unreadable registry.
            if (!registry->valid)
                continue;
            const bool binding_exists = registry->binding_index < manifest.visuals.size();
            const bool gameplay_mounted = context && context->gameplay_mounted.count(manifest.id);
            const bool gameplay_eligible =
                binding_exists &&
                (!manifest.visuals[registry->binding_index].needs_gameplay || gameplay_mounted);
            const bool selected = pack_selected && gameplay_eligible;
            std::vector<const HudRecord *> records;
            for (const auto &record : registry->records)
                records.push_back(&record);
            std::sort(records.begin(), records.end(), [](const auto *left, const auto *right) {
                return std::tie(left->name, left->image) < std::tie(right->name, right->image);
            });
            for (const auto *record : records) {
                const bool known_name = std::binary_search(
                    hud_artwork_catalogue().begin(), hud_artwork_catalogue().end(), record->name);
                if (!known_name)
                    continue; // Unknown names already have a reader problem, not a catalogue row.
                auto &row = rows[record->name];
                row.name = record->name;
                bool valid = pack_valid && record->valid && binding_exists;
                const auto identity = std::make_pair(manifest.id, record->image);
                const bool needs_charge =
                    valid && selected && charge_images && !charged_paths.count(identity);
                if (needs_charge) {
                    valid = charge_image(source, record->image, record->decoded_bytes);
                    if (valid)
                        charged_paths.insert(identity);
                }
                HudCandidate candidate;
                candidate.pack_id = manifest.id;
                candidate.installed_folder = pack->installed_folder;
                candidate.binding_index = registry->binding_index;
                candidate.valid = valid;
                candidate.reason = "available";
                if (context)
                    candidate.selected = selected;
                if (!valid) {
                    candidate.reason = "invalid";
                } else if (context) {
                    // Inventory has no context, so it cannot predict a launch winner.
                    if (!selected) {
                        candidate.reason = "not-selected";
                    } else if (context->mode == HudMode::original) {
                        candidate.reason = "original";
                        add_problem(source,
                                    {"hud-mode-original", "warning",
                                     "The selected HUD record is inactive in original mode.",
                                     record->image});
                    } else if (row.named_winner) {
                        candidate.reason = "shadowed";
                        add_problem(source, {"hud-shadowed", "warning",
                                             "An earlier selected HUD record wins this name.",
                                             record->image});
                    } else {
                        row.named_winner = HudWinner{manifest.id, registry->binding_index,
                                                     record->image, pack->installed_folder};
                    }
                }
                row.candidates.push_back(std::move(candidate));
            }
        }
        // Task 5 validates legacy kind, gameplay eligibility and pixels, and supplies
        // binding/identity order. Actual native matching remains in the draw adapter.
        // Two installed folders can only share an id in a broken library. The legacy
        // charges are keyed by pack id, so they are visited once, with the first folder.
        const bool legacy_already_visited = legacy_visited_pack_ids.count(manifest.id) != 0;
        const bool charge_legacy_pack =
            pack_selected && pack_valid && charge_images && !legacy_already_visited;
        if (charge_legacy_pack) {
            legacy_visited_pack_ids.insert(manifest.id);
            for (const auto &legacy_pack : legacy.packs) {
                if (legacy_pack.pack_id != manifest.id)
                    continue;
                for (const auto &image : legacy_pack.images) {
                    const auto identity = std::make_pair(manifest.id, image.image);
                    if (charged_paths.count(identity))
                        continue;
                    const bool accepted = charge_image(source, image.image, image.decoded_bytes);
                    if (accepted)
                        charged_paths.insert(identity);
                }
            }
        }
    }
    for (auto &[name, row] : rows) {
        std::stable_sort(
            row.candidates.begin(), row.candidates.end(), [&](const auto &left, const auto &right) {
                const bool left_selected = left.selected.value_or(false);
                const bool right_selected = right.selected.value_or(false);
                if (left_selected != right_selected)
                    return left_selected;
                if (left_selected) {
                    const auto left_order = selected_order.find(left.pack_id);
                    const auto right_order = selected_order.find(right.pack_id);
                    if (left_order->second != right_order->second)
                        return left_order->second < right_order->second;
                }
                return std::tie(left.pack_id, left.installed_folder, left.binding_index) <
                       std::tie(right.pack_id, right.installed_folder, right.binding_index);
            });
        result.artwork.push_back(std::move(row));
    }
    return result;
}
} // namespace mech3
