#include "hud_records.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace mech3 {
HudResolution resolve_hud_records(const std::vector<HudPack> &packs,
                                  const PackVisualsSelection &selection, HudMode mode,
                                  const HudLegacyBudget &legacy, std::uint64_t decoded_limit) {
    HudResolution result;
    // Clamp injectable test limits so a caller cannot raise the contract ceiling.
    const auto limit = std::min(decoded_limit, kHudDecodedLimit);
    std::map<std::string, size_t> selected_order;
    if (selection.present)
        for (const auto &id : selection.ids)
            selected_order.emplace(id, selected_order.size());
    std::vector<const HudPack *> ordered;
    for (const auto &pack : packs)
        ordered.push_back(&pack);
    std::sort(ordered.begin(), ordered.end(), [&](const auto *a, const auto *b) {
        const auto left = selected_order.find(a->manifest.id), right = selected_order.find(b->manifest.id);
        const bool left_selected = left != selected_order.end();
        const bool right_selected = right != selected_order.end();
        if (left_selected != right_selected)
            return left_selected;
        if (left_selected && left->second != right->second)
            return left->second < right->second;
        return a->manifest.id < b->manifest.id;
    });
    if (mode != HudMode::original) {
        if (legacy.standalone_bytes <= limit)
            result.decoded_bytes = legacy.standalone_bytes;
        else
            result.problems.push_back({"hud-limit-exceeded", "error",
                "The standalone HUD charges exceed the decoded byte limit.", ""});
    }
    std::map<std::string, HudArtworkResolution> rows;
    for (const auto &name : hud_artwork_catalogue())
        rows.emplace(name, HudArtworkResolution{name});
    const auto add_problem = [&](const char *code, const char *severity, const char *message,
                                 const std::string &file) {
        result.problems.push_back({code, severity, message,
            pack_relative_path_valid(file) ? file : std::string{}});
    };
    for (const auto *pack : ordered) {
        const auto &manifest = pack->manifest;
        result.problems.insert(result.problems.end(), manifest.problems.begin(), manifest.problems.end());
        const bool pack_selected = selected_order.count(manifest.id) && manifest.usable() && pack->eligible;
        std::set<std::string> charged_paths;
        std::vector<const HudRegistry *> registries;
        for (const auto &registry : pack->registries)
            registries.push_back(&registry);
        std::sort(registries.begin(), registries.end(), [](const auto *a, const auto *b) {
            return a->binding_index < b->binding_index;
        });
        for (const auto *registry : registries) {
            result.problems.insert(result.problems.end(), registry->problems.begin(), registry->problems.end());
            const bool binding_exists = registry->binding_index < manifest.visuals.size();
            const bool gameplay_eligible = binding_exists &&
                (!manifest.visuals[registry->binding_index].needs_gameplay || pack->gameplay_mounted);
            const bool selected = pack_selected && gameplay_eligible;
            std::vector<const HudRecord *> records;
            for (const auto &record : registry->records)
                records.push_back(&record);
            std::sort(records.begin(), records.end(), [](const auto *a, const auto *b) {
                return std::tie(a->name, a->image) < std::tie(b->name, b->image);
            });
            for (const auto *record : records) {
                auto row = rows.find(record->name);
                if (row == rows.end())
                    continue; // Reader already attached hud-name-unknown.
                bool valid = manifest.usable() && pack->eligible && registry->valid && record->valid && binding_exists;
                if (valid && selected && mode != HudMode::original && !charged_paths.count(record->image)) {
                    if (record->decoded_bytes > limit - result.decoded_bytes) {
                        valid = false;
                        add_problem("hud-limit-exceeded", "error", "The HUD record exceeds the decoded byte limit.", record->image);
                    } else {
                        result.decoded_bytes += record->decoded_bytes;
                        charged_paths.insert(record->image);
                        result.charged_images.push_back({manifest.id, record->image});
                    }
                }
                HudCandidate candidate{manifest.id, registry->binding_index, valid, selected, "available"};
                if (!valid)
                    candidate.reason = "invalid";
                else if (!selected)
                    candidate.reason = "not-selected";
                else if (mode == HudMode::original) {
                    candidate.reason = "original";
                    add_problem("hud-mode-original", "warning", "The selected HUD record is inactive in original mode.", record->image);
                } else if (row->second.named_winner) {
                    candidate.reason = "shadowed";
                    add_problem("hud-shadowed", "warning", "An earlier selected HUD record provisionally wins this name.", record->image);
                } else
                    row->second.named_winner = HudWinner{manifest.id, registry->binding_index};
                row->second.candidates.push_back(std::move(candidate));
            }
        }
        // Task 5 supplies legacy header/decode facts in binding/identity order;
        // matching them to a native image remains entirely in that draw adapter.
        if (pack_selected && mode != HudMode::original) {
            for (const auto &source : legacy.packs) {
                if (source.pack_id != manifest.id)
                    continue;
                for (const auto &image : source.images) {
                    if (charged_paths.count(image.image))
                        continue;
                    if (image.decoded_bytes > limit - result.decoded_bytes)
                        add_problem("hud-limit-exceeded", "error", "The legacy HUD record exceeds the decoded byte limit.", image.image);
                    else {
                        result.decoded_bytes += image.decoded_bytes;
                        charged_paths.insert(image.image);
                        result.charged_images.push_back({manifest.id, image.image});
                    }
                }
            }
        }
    }
    for (auto &[name, row] : rows) {
        std::stable_sort(row.candidates.begin(), row.candidates.end(), [&](const auto &a, const auto &b) {
            if (a.selected != b.selected)
                return a.selected;
            if (a.selected && selected_order.at(a.pack_id) != selected_order.at(b.pack_id))
                return selected_order.at(a.pack_id) < selected_order.at(b.pack_id);
            return std::tie(a.pack_id, a.binding_index) < std::tie(b.pack_id, b.binding_index);
        });
        result.artwork.push_back(std::move(row));
    }
    return result;
}
} // namespace mech3
