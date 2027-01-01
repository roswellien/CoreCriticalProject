#include "upgrades/mods/campaign_cards.h"

#include <cstdio>
#include <filesystem>
#include <list>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "mech3/mods.h"
#include "mech3/mods_tables.h"
#include "mech3/pilot.h"
#include "upgrades/mods/campaign_entries.h"
// Include content_io.h after mech3 headers so <windows.h> macros cannot affect them.
#include "upgrades/mods/content_io.h"

namespace fs = std::filesystem;

namespace mech3 {
namespace {

constexpr int kMaxBaseWalkSteps = 32;

const ModInfo* find_mod(const std::vector<ModInfo>& mods, const std::string& folder) {
    for (const ModInfo& mod : mods)
        if (mod.folder == folder)
            return &mod;
    return nullptr;
}

int32_t original_mission_count() {
    int32_t total = 0;
    for (int32_t op = 1; op <= 4; ++op)
        total += pilot_hooks().campaign_missions(op);
    return total;
}

void clear_inherited_campaign_data(CampaignCard& card) {
    card.description.clear();
    card.picture_path.clear();
    card.picture_root.clear();
    card.picture_from_background = false;
    card.mission_count = -1;
}

void resolve_campaign_data(const CampaignEntry& entry,
                           const std::vector<CampaignEntry>& all,
                           const std::vector<ModInfo>& mods,
                           CampaignCard& card) {
    std::set<std::string> visited{entry.id};
    const CampaignEntry* current = &entry;
    int steps = 0;

    for (;;) {
        if (current->missing) {
            clear_inherited_campaign_data(card);
            if (card.problem.empty()) {
                card.problem = current->error.empty() ? "its base campaign is missing"
                                                      : current->error;
            }
            return;
        }
        if (!current->error.empty()) {
            clear_inherited_campaign_data(card);
            if (card.problem.empty())
                card.problem = current->error;
            return;
        }
        if (!current->campaign.empty()) {
            card.description = current->description;
            card.mission_count = current->mission_count;
            if (!current->picture.empty()) {
                if (const ModInfo* source_mod = find_mod(mods, current->mod)) {
                    card.picture_root = source_mod->path;
                    card.picture_path =
                        (fs::path(source_mod->path) / fs::path(current->picture)).generic_string();
                }
            }
            return;
        }
        if (current->kind == CampaignEntry::kOfficial) {
            card.mission_count = original_mission_count();
            // A copy of the original inherits the main menu background; a whole-mod
            // campaign over the original uses the drawn panel.
            card.picture_from_background = (entry.kind == CampaignEntry::kCopy);
            return;
        }
        if (current->base.empty()) {
            clear_inherited_campaign_data(card);
            if (card.problem.empty())
                card.problem = "its base campaign is missing";
            return;
        }
        const CampaignEntry* next = find_entry(all, current->base);
        if (!next) {
            clear_inherited_campaign_data(card);
            if (card.problem.empty())
                card.problem = "its base campaign is missing: " + current->base;
            return;
        }
        if (!visited.insert(next->id).second || ++steps > kMaxBaseWalkSteps) {
            clear_inherited_campaign_data(card);
            if (card.problem.empty())
                card.problem = "its base campaign loops";
            return;
        }
        current = next;
    }
}

std::shared_ptr<const platform::HudImage> load_picture_uncached(const fs::path& file,
                                                                const fs::path& root,
                                                                std::string* why) {
    if (!root.empty()) {
        fs::path clean_root = root.lexically_normal();
        while (!clean_root.empty() && clean_root.filename().empty() &&
               clean_root != clean_root.root_path())
            clean_root = clean_root.parent_path();
        if (content_io::is_link(clean_root)) {
            if (why) *why = "the mod folder is a link";
            return nullptr;
        }
        const fs::path normalized = file.lexically_normal();
        const fs::path relative = normalized.lexically_relative(clean_root);
        if (relative.empty() || relative == "." || relative.is_absolute() ||
            *relative.begin() == "..") {
            if (why) *why = "the picture path leaves the mod folder";
            return nullptr;
        }
        fs::path walked = clean_root;
        for (const fs::path& part : relative) {
            if (part == ".")
                continue;
            if (part == "..") {
                if (why) *why = "the picture path leaves the mod folder";
                return nullptr;
            }
            walked /= part;
            if (content_io::is_link(walked)) {
                if (why) *why = "the picture path contains a link";
                return nullptr;
            }
        }
    } else if (content_io::is_link(file)) {
        if (why) *why = "the picture is a link";
        return nullptr;
    }

    std::error_code status_error;
    const fs::file_status status = fs::symlink_status(file, status_error);
    if (status_error || !fs::is_regular_file(status)) {
        if (why) *why = "the picture is missing or not a regular file";
        return nullptr;
    }

    std::shared_ptr<platform::HudImage> image;
    try {
        image = platform::load_hud_image(file, kCampaignCardPictureMaxBytes);
    } catch (const std::exception& error) {
        if (why) *why = error.what();
        return nullptr;
    }

    // platform::load_hud_image allows up to 8192px per side; cards cap at 1024x1024.
    if (!image || image->width == 0 || image->height == 0 ||
        image->width > kCampaignCardPictureMaxSide ||
        image->height > kCampaignCardPictureMaxSide) {
        if (why) *why = "the picture exceeds 1024 x 1024 pixels";
        return nullptr;
    }
    return image;
}

struct PictureCacheEntry {
    std::string path;
    std::shared_ptr<const platform::HudImage> image;
    uint64_t bytes = 0;
};

struct PictureCache {
    std::list<PictureCacheEntry> entries;
    uint64_t total_bytes = 0;
    std::set<std::string> logged_failures;
};

PictureCache& picture_cache() {
    static PictureCache cache;
    return cache;
}

void log_picture_failure_once(const std::string& path, const std::string& reason) {
    if (picture_cache().logged_failures.insert(path).second) {
        std::fprintf(stderr, "mw3: campaign card picture %s: %s\n", path.c_str(), reason.c_str());
    }
}

}  // namespace

std::vector<CampaignCard> campaign_cards(const std::string& write_dir) {
    const std::vector<ModInfo> mods = mods_found(write_dir);
    const std::vector<CampaignEntry> all = campaign_entries_from(write_dir, mods);
    const std::vector<ModsCampaignRow> rows = mods_entry_rows_from(write_dir, all, mods);

    std::vector<CampaignCard> cards;
    cards.reserve(rows.size());
    for (const ModsCampaignRow& row : rows) {
        const CampaignEntry* entry = find_entry(all, row.entry);
        CampaignCard card;
        card.entry = row.entry;
        card.title = row.name;
        if (!entry) {
            card.problem = row.error;
            cards.push_back(std::move(card));
            continue;
        }
        if (entry->kind == CampaignEntry::kOfficial) {
            card.original = true;
            card.picture_from_background = true;
            card.mission_count = original_mission_count();
            cards.push_back(std::move(card));
            continue;
        }
        if (entry->missing || !entry->error.empty()) {
            // Gone or unreadable rows show only their title, drawn panel and reason.
            card.problem = row.error;
            cards.push_back(std::move(card));
            continue;
        }

        card.copy_of = row.copy_of;
        card.problem = row.error;
        const ModInfo* own_mod = find_mod(mods, entry->mod);
        if (!entry->author.empty()) {
            card.author = entry->author;
        } else if (own_mod && !own_mod->pack_author.empty()) {
            card.author = own_mod->pack_author;
        } else if (own_mod) {
            card.author = own_mod->author;
        }
        if (own_mod && !own_mod->pack_version.empty()) {
            card.version = own_mod->pack_version;
        } else if (own_mod) {
            card.version = own_mod->version;
        }

        resolve_campaign_data(*entry, all, mods, card);
        cards.push_back(std::move(card));
    }
    return cards;
}

std::shared_ptr<const platform::HudImage> campaign_card_picture(const CampaignCard& card) {
    if (card.picture_path.empty() || card.picture_from_background)
        return nullptr;

    PictureCache& cache = picture_cache();
    for (auto it = cache.entries.begin(); it != cache.entries.end(); ++it) {
        if (it->path == card.picture_path) {
            cache.entries.splice(cache.entries.begin(), cache.entries, it);
            return it->image;
        }
    }

    std::string why;
    const fs::path file(card.picture_path);
    const fs::path root = card.picture_root.empty() ? fs::path() : fs::path(card.picture_root);
    auto image = load_picture_uncached(file, root, &why);
    if (!image) {
        log_picture_failure_once(card.picture_path, why.empty() ? "cannot load picture" : why);
        return nullptr;
    }

    const uint64_t bytes = static_cast<uint64_t>(image->width) * image->height * 4;
    while (!cache.entries.empty() && cache.total_bytes + bytes > kCampaignCardPictureCacheLimitBytes) {
        cache.total_bytes -= cache.entries.back().bytes;
        cache.entries.pop_back();
    }
    if (bytes <= kCampaignCardPictureCacheLimitBytes) {
        cache.entries.push_front({card.picture_path, image, bytes});
        cache.total_bytes += bytes;
    }
    return image;
}

void campaign_card_picture_cache_clear() {
    PictureCache& cache = picture_cache();
    cache.entries.clear();
    cache.total_bytes = 0;
}

uint64_t campaign_card_picture_cache_bytes() {
    return picture_cache().total_bytes;
}

bool campaign_card_picture_check(const std::string& mod_root,
                                 const std::string& picture_relative,
                                 std::string* why) {
    const fs::path root(mod_root);
    const fs::path file = root / fs::path(picture_relative);
    return load_picture_uncached(file, root, why) != nullptr;
}

}  // namespace mech3
