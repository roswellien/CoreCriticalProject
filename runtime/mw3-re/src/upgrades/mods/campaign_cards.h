#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "platform/prepared_hud.h"

// Ours (#1017): campaign chooser card data and bounded picture loading.
// Cards share MODS's campaign row builder from a single catalog read, resolve
// inherited campaign fields along base= chains, and decode MW3H-v1 card
// pictures through platform::load_hud_image under a 1024x1024 / 4 MiB limit
// and an 8 MiB LRU cache.
namespace mech3 {

constexpr uint32_t kCampaignCardPictureMaxSide = 1024;
constexpr uint64_t kCampaignCardPictureMaxBytes = 4ULL * 1024 * 1024;
// The chooser holds at most 16 MiB of decoded pictures. The cache takes half of it: a picture being
// loaded (4 MiB) and the cropped copies shown before and after it (2 MiB each) are held beside it.
constexpr uint64_t kCampaignCardPictureCacheLimitBytes = 8ULL * 1024 * 1024;

struct CampaignCard {
    std::string entry;
    std::string title;
    std::string description;
    std::string picture_path;
    bool picture_from_background = false;
    std::string author;
    std::string version;
    int32_t mission_count = -1;  // -1 when no campaign mission count applies
    std::string copy_of;
    std::string problem;
    bool original = false;
    // Owning mod root from which picture_path was resolved, so link checks
    // inspect the mod root and each relative component without rejecting
    // symlinked system ancestors (such as /var -> /private/var).
    std::string picture_root;
};

// Builds one card per row of mods_entry_rows, in its order, from one catalog
// read. The original campaign row never carries a problem here because the
// chooser launches it plain with no gameplay mods.
std::vector<CampaignCard> campaign_cards(const std::string& write_dir);

// Loads or fetches from the LRU cache the decoded MW3H-v1 picture for
// `card`. Returns null (drawn panel fallback) when no picture is set or when
// validation/decoding fails; failures are logged once per path per process.
std::shared_ptr<const platform::HudImage> campaign_card_picture(const CampaignCard& card);

// Releases all cached card pictures (called when the chooser closes).
void campaign_card_picture_cache_clear();
uint64_t campaign_card_picture_cache_bytes();

// Offline validation for --check-mod: verifies links, regular file status,
// MW3H-v1 decode and the 1024x1024 / 4 MiB cap without touching the runtime
// picture cache or log-once table.
bool campaign_card_picture_check(const std::string& mod_root,
                                 const std::string& picture_relative,
                                 std::string* why = nullptr);

}  // namespace mech3
