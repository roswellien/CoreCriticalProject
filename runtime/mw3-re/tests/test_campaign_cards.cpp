// Campaign chooser card data, bounded MW3H-v1 picture loading/cache, and
// chooser session/failure rules (#1017 PR 2, steps 2a, 2b and 2d).
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_states.h"
#include "mech3/campaign_chooser.h"
#include "mech3/mainmenu.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods.h"
#include "mech3/mods_menu.h"
#include "mech3/mods_tables.h"
#include "platform/prepared_hud.h"
#include "upgrades/mods/campaign_cards.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/entry_run.h"

namespace {
namespace fs = std::filesystem;

std::string tmp(const char* name) {
    const std::string dir = std::string(MW3_TEST_TMP) + "/" + name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

void put(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream(path, std::ios::binary) << text;
}

void write_u32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xffu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xffu));
}

void write_f32(std::vector<uint8_t>& out, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    write_u32(out, bits);
}

void write_mw3h(const fs::path& path, uint32_t width, uint32_t height,
                float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f,
                const char* magic = "MW3H", int extra_bytes = 0) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::vector<uint8_t> bytes;
    const size_t pixel_bytes = static_cast<size_t>(width) * height * 4;
    const size_t total = 28 + pixel_bytes + (extra_bytes > 0 ? static_cast<size_t>(extra_bytes) : 0);
    bytes.reserve(total);
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(magic[i]));
    write_u32(bytes, width);
    write_u32(bytes, height);
    write_f32(bytes, u0);
    write_f32(bytes, v0);
    write_f32(bytes, u1);
    write_f32(bytes, v1);
    const size_t body = extra_bytes < 0 && static_cast<size_t>(-extra_bytes) <= pixel_bytes
                            ? pixel_bytes - static_cast<size_t>(-extra_bytes)
                            : pixel_bytes + (extra_bytes > 0 ? static_cast<size_t>(extra_bytes) : 0);
    bytes.insert(bytes.end(), body, 0x80u);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

const mech3::CampaignCard* find_card(const std::vector<mech3::CampaignCard>& cards,
                                     const std::string& entry) {
    for (const mech3::CampaignCard& card : cards)
        if (card.entry == entry)
            return &card;
    return nullptr;
}

struct PackLibraryGuard {
    std::string saved = mech3::mods_pack_library();
    explicit PackLibraryGuard(const std::string& path = "") { mech3::mods_pack_library() = path; }
    ~PackLibraryGuard() { mech3::mods_pack_library() = saved; }
};

struct RuntimeStateGuard {
    zutl::Mounts saved_mounts = zutl::mounts();
    mech3::EntryRun saved_entry = mech3::entry_run();
    mech3::ChooserRun saved_chooser = mech3::chooser_run();
    std::vector<mech3::ModCampaign> saved_campaigns = mech3::mod_campaigns();
    ~RuntimeStateGuard() {
        zutl::mounts() = saved_mounts;
        mech3::entry_run() = saved_entry;
        mech3::chooser_run() = saved_chooser;
        mech3::mod_campaigns() = saved_campaigns;
        mech3::campaign_card_picture_cache_clear();
    }
};
}  // namespace

TEST(campaign_cards_plain_whole_mod_and_pack_precedence) {
    const fs::path wd = tmp("cards_plain_pack");
    const fs::path library = wd / "packs";
    PackLibraryGuard pack_guard(library.generic_string());

    // Loose mod with two campaigns: one with card keys, one without.
    put(wd / "mods/camp/mod.txt",
        "name=Camp Mod\nauthor=Mod Author\nversion=1.4\n"
        "campaign=full.txt\ncampaign=bare.txt\n");
    put(wd / "mods/camp/full.txt",
        "name=Full Campaign\ndescription=Rain on every world.\n"
        "picture=art/card.rgba\nauthor=Campaign Author\n"
        "mission=c1 1\nmission=c1 2\nmission=c2 1\n");
    put(wd / "mods/camp/bare.txt", "name=Bare Campaign\nmission=c1 1\n");

    // Whole-mod campaign over the original (kind=campaign, no campaign= file).
    put(wd / "mods/rewrite/mod.txt",
        "name=Rewrite\nkind=campaign\nauthor=Rewriter\nversion=2.0\n");

    // Schema 3 pack whose pack.json author/version differ from its mod.txt.
    put(library / "pack-camp/pack.json",
        "{\n"
        "  \"schema_version\": 3,\n"
        "  \"game_id\": \"mw3\",\n"
        "  \"id\": \"pack-camp\",\n"
        "  \"name\": \"Pack Camp\",\n"
        "  \"version\": \"3.2.1\",\n"
        "  \"author\": \"Pack Author\",\n"
        "  \"gameplay\": {\"root\": \"mod\"},\n"
        "  \"files\": {}\n"
        "}\n");
    put(library / "pack-camp/mod/mod.txt",
        "name=Pack Mod\nauthor=ModTxt Author\nversion=0.9\n"
        "campaign=from_pack.txt\ncampaign=own_author.txt\n");
    put(library / "pack-camp/mod/from_pack.txt",
        "name=From Pack\ndescription=Uses pack author.\nmission=c1 1\nmission=c1 2\n");
    put(library / "pack-camp/mod/own_author.txt",
        "name=Own Author\nauthor=Card Author\nmission=c1 1\n");

    // Pack without pack.json author falls back to mod.txt author.
    put(library / "pack-no-author/pack.json",
        "{\n"
        "  \"schema_version\": 3,\n"
        "  \"game_id\": \"mw3\",\n"
        "  \"id\": \"pack-no-author\",\n"
        "  \"name\": \"Pack No Author\",\n"
        "  \"version\": \"1.0.0\",\n"
        "  \"gameplay\": {\"root\": \"mod\"},\n"
        "  \"files\": {}\n"
        "}\n");
    put(library / "pack-no-author/mod/mod.txt",
        "name=Fallback Mod\nauthor=ModTxt Fallback\nversion=0.5\ncampaign=fallback.txt\n");
    put(library / "pack-no-author/mod/fallback.txt", "name=Fallback\nmission=c1 1\n");

    const auto rows = mech3::mods_entry_rows(wd.string());
    const auto cards = mech3::campaign_cards(wd.string());
    EXPECT(cards.size() == rows.size());
    for (size_t i = 0; i < cards.size() && i < rows.size(); ++i)
        EXPECT(cards[i].entry == rows[i].entry);

    const auto* orig = find_card(cards, "mw3");
    EXPECT(orig && orig->original && orig->title == "MechWarrior 3");
    EXPECT(orig && orig->mission_count == 20 && orig->picture_from_background &&
           orig->picture_path.empty() && orig->author.empty() && orig->version.empty() &&
           orig->problem.empty());

    const auto* full = find_card(cards, "camp~full");
    EXPECT(full && !full->original && full->title == "Full Campaign" &&
           full->description == "Rain on every world." &&
           full->author == "Campaign Author" && full->version == "1.4" &&
           full->mission_count == 3 && !full->picture_from_background &&
           full->picture_path == (wd / "mods/camp/art/card.rgba").generic_string() &&
           full->problem.empty());

    const auto* bare = find_card(cards, "camp~bare");
    EXPECT(bare && bare->author == "Mod Author" && bare->version == "1.4" &&
           bare->mission_count == 1 && bare->picture_path.empty() &&
           !bare->picture_from_background && bare->description.empty());

    const auto* rewrite = find_card(cards, "rewrite");
    EXPECT(rewrite && !rewrite->original && rewrite->mission_count == 20 &&
           !rewrite->picture_from_background && rewrite->picture_path.empty() &&
           rewrite->author == "Rewriter" && rewrite->version == "2.0" &&
           rewrite->problem.empty());

    // Pack metadata wins over mod.txt for cards, while campaign author= wins over pack.json.
    const auto* from_pack = find_card(cards, "pack-camp~from_pack");
    EXPECT(from_pack && from_pack->author == "Pack Author" &&
           from_pack->version == "3.2.1" && from_pack->mission_count == 2);
    const auto* own_author = find_card(cards, "pack-camp~own_author");
    EXPECT(own_author && own_author->author == "Card Author" &&
           own_author->version == "3.2.1" && own_author->mission_count == 1);
    const auto* fallback = find_card(cards, "pack-no-author~fallback");
    EXPECT(fallback && fallback->author == "ModTxt Fallback" &&
           fallback->version == "1.0.0");

    // MODS rows continue using mod.txt author/version unchanged.
    for (const auto& row : rows) {
        if (row.entry == "pack-camp~from_pack")
            EXPECT(row.author == "ModTxt Author" && row.version == "0.9");
    }
}

TEST(campaign_cards_copies_chains_loops_and_broken_bases) {
    const fs::path wd = tmp("cards_copies");
    PackLibraryGuard pack_guard("");

    put(wd / "mods/camp/mod.txt",
        "name=Camp\nauthor=Origin Author\nversion=1.0\ncampaign=night.txt\ncampaign=bad.txt\n");
    put(wd / "mods/camp/night.txt",
        "name=Long Night\ndescription=Dark skies.\npicture=art/night.rgba\n"
        "author=Night Writer\nmission=c1 1\nmission=c1 2\nmission=c2 1\nmission=c3 1\n");
    put(wd / "mods/camp/bad.txt", "name=Broken\nbogus line\n");

    // Copy of the original.
    put(wd / "mods/copy_orig/mod.txt",
        "name=My MW3\nbase=mw3\nauthor=Player\nversion=0.1\n");
    // Copy of a copy of the original.
    put(wd / "mods/copy_orig2/mod.txt",
        "name=My MW3 Two\nbase=copy_orig\nauthor=Player Two\nversion=0.2\n");

    // Copy of a custom campaign.
    put(wd / "mods/copy_custom/mod.txt",
        "name=My Night\nbase=camp~night\nauthor=Remixer\nversion=0.3\n");
    // Copy of a copy of a custom campaign.
    put(wd / "mods/copy_custom2/mod.txt",
        "name=My Night Two\nbase=copy_custom\nauthor=Remixer Two\nversion=0.4\n");

    // Base loop: loop_a <-> loop_b.
    put(wd / "mods/loop_a/mod.txt", "name=Loop A\nbase=loop_b\n");
    put(wd / "mods/loop_b/mod.txt", "name=Loop B\nbase=loop_a\n");

    // Copy of an unreadable campaign.
    put(wd / "mods/copy_bad/mod.txt", "name=Copy Bad\nbase=camp~bad\n");
    // Copy of a gone base.
    put(wd / "mods/copy_gone/mod.txt", "name=Copy Gone\nbase=nowhere~x\n");

    const auto cards = mech3::campaign_cards(wd.string());

    const auto* copy_orig = find_card(cards, "copy_orig");
    EXPECT(copy_orig && !copy_orig->original && copy_orig->copy_of == "MechWarrior 3" &&
           copy_orig->mission_count == 20 && copy_orig->picture_from_background &&
           copy_orig->picture_path.empty() && copy_orig->author == "Player" &&
           copy_orig->version == "0.1" && copy_orig->problem.empty());

    const auto* copy_orig2 = find_card(cards, "copy_orig2");
    EXPECT(copy_orig2 && copy_orig2->copy_of == "My MW3" &&
           copy_orig2->mission_count == 20 && copy_orig2->picture_from_background &&
           copy_orig2->author == "Player Two" && copy_orig2->version == "0.2" &&
           copy_orig2->problem.empty());

    const std::string night_pic = (wd / "mods/camp/art/night.rgba").generic_string();
    const auto* copy_custom = find_card(cards, "copy_custom");
    EXPECT(copy_custom && copy_custom->copy_of == "Long Night" &&
           copy_custom->description == "Dark skies." &&
           copy_custom->picture_path == night_pic && !copy_custom->picture_from_background &&
           copy_custom->mission_count == 4 && copy_custom->author == "Remixer" &&
           copy_custom->version == "0.3" && copy_custom->problem.empty());

    const auto* copy_custom2 = find_card(cards, "copy_custom2");
    EXPECT(copy_custom2 && copy_custom2->copy_of == "My Night" &&
           copy_custom2->description == "Dark skies." &&
           copy_custom2->picture_path == night_pic && !copy_custom2->picture_from_background &&
           copy_custom2->mission_count == 4 && copy_custom2->author == "Remixer Two" &&
           copy_custom2->version == "0.4" && copy_custom2->problem.empty());

    for (const char* broken_id : {"loop_a", "loop_b", "copy_bad", "copy_gone"}) {
        const auto* broken = find_card(cards, broken_id);
        EXPECT(broken && !broken->problem.empty() && broken->mission_count == -1 &&
               broken->picture_path.empty() && !broken->picture_from_background &&
               broken->description.empty());
    }
}

TEST(campaign_cards_gone_unreadable_and_original_missing_tick) {
    const fs::path wd = tmp("cards_gone_and_orig_tick");
    PackLibraryGuard pack_guard("");

    put(wd / "mods/camp/mod.txt",
        "name=Camp\nauthor=Someone\nversion=1.0\ncampaign=bad.txt\n");
    put(wd / "mods/camp/bad.txt", "mission=c1\n");
    put(wd / "campaigns/gone~far/mw3-campaign.txt",
        "\"Far Away\" (gone~far): its mods, pilots and saves, made by the game.\n");

    // Put a missing tick on the original campaign entry (mw3).
    const auto all = mech3::campaign_entries(wd.string());
    const auto* mw3 = mech3::find_entry(all, "mw3");
    EXPECT(mw3 && mech3::entry_save_ticks(wd.string(), *mw3, {"missing_mod"}));

    // MODS marks mw3 with an error; the chooser never marks the original.
    const auto rows = mech3::mods_entry_rows(wd.string());
    EXPECT(!rows.empty() && rows.front().entry == "mw3" && !rows.front().error.empty());

    const auto cards = mech3::campaign_cards(wd.string());
    const auto* orig = find_card(cards, "mw3");
    EXPECT(orig && orig->original && orig->problem.empty() && orig->mission_count == 20 &&
           orig->picture_from_background);

    // Gone row: title, drawn panel and reason only.
    const auto* gone = find_card(cards, "gone~far");
    EXPECT(gone && gone->title == "Far Away" && !gone->problem.empty() &&
           gone->mission_count == -1 && gone->picture_path.empty() &&
           !gone->picture_from_background && gone->description.empty() &&
           gone->author.empty() && gone->version.empty());

    // Unreadable campaign file: filename title, drawn panel and reason only.
    const auto* bad = find_card(cards, "camp~bad");
    EXPECT(bad && bad->title == "bad.txt" && !bad->problem.empty() &&
           bad->mission_count == -1 && bad->picture_path.empty() &&
           !bad->picture_from_background && bad->description.empty() &&
           bad->author.empty() && bad->version.empty());
}

TEST(campaign_card_picture_validation_cache_and_mod_check) {
    RuntimeStateGuard guard;
    PackLibraryGuard pack_guard("");
    const fs::path wd = tmp("cards_pictures");

    put(wd / "mods/pics/mod.txt",
        "name=Pics\n"
        "campaign=good.txt\n"
        "campaign=missing.txt\n"
        "campaign=dir.txt\n"
        "campaign=magic.txt\n"
        "campaign=trunc.txt\n"
        "campaign=uvs.txt\n"
        "campaign=wide.txt\n"
        "campaign=tall.txt\n"
        "campaign=huge.txt\n");
    put(wd / "mods/pics/good.txt", "name=Good\npicture=art/good.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/missing.txt", "name=Missing\npicture=art/missing.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/dir.txt", "name=Dir\npicture=art/folder.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/magic.txt", "name=Magic\npicture=art/magic.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/trunc.txt", "name=Trunc\npicture=art/trunc.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/uvs.txt", "name=UVs\npicture=art/uvs.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/wide.txt", "name=Wide\npicture=art/wide.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/tall.txt", "name=Tall\npicture=art/tall.rgba\nmission=c1 1\n");
    put(wd / "mods/pics/huge.txt", "name=Huge\npicture=art/huge.rgba\nmission=c1 1\n");

    write_mw3h(wd / "mods/pics/art/good.rgba", 4, 4);
    std::error_code ec;
    fs::create_directories(wd / "mods/pics/art/folder.rgba", ec);
    write_mw3h(wd / "mods/pics/art/magic.rgba", 2, 2, 0, 0, 1, 1, "NOPE");
    write_mw3h(wd / "mods/pics/art/trunc.rgba", 2, 2, 0, 0, 1, 1, "MW3H", -4);
    write_mw3h(wd / "mods/pics/art/uvs.rgba", 2, 2, 0.8f, 0.0f, 0.2f, 1.0f);
    write_mw3h(wd / "mods/pics/art/wide.rgba", 1025, 1);  // under 4 MiB, over 1024px wide
    write_mw3h(wd / "mods/pics/art/tall.rgba", 1, 1025);  // under 4 MiB, over 1024px tall
    write_mw3h(wd / "mods/pics/art/huge.rgba", 1025, 1025);  // over 4 MiB and over 1024px

    const auto cards = mech3::campaign_cards(wd.string());
    const auto* good = find_card(cards, "pics~good");
    EXPECT(good && good->problem.empty());
    auto loaded = mech3::campaign_card_picture(*good);
    EXPECT(loaded && loaded->width == 4 && loaded->height == 4 && loaded->pixels.size() == 16);

    // Every bad picture falls back to nullptr (drawn panel) while the row stays playable.
    for (const char* id : {"pics~missing", "pics~dir", "pics~magic", "pics~trunc",
                           "pics~uvs", "pics~wide", "pics~tall", "pics~huge"}) {
        const auto* card = find_card(cards, id);
        EXPECT(card && card->problem.empty());
        if (card) EXPECT(mech3::campaign_card_picture(*card) == nullptr);
    }

    // Linked file and linked parent directory are refused (when symlinks can be created).
    const fs::path outside = wd / "outside.rgba";
    write_mw3h(outside, 2, 2);
    const fs::path linked_file = wd / "mods/pics/art/linked.rgba";
    fs::create_symlink(outside, linked_file, ec);
    if (!ec) {
        mech3::CampaignCard linked_card;
        linked_card.picture_root = (wd / "mods/pics").generic_string();
        linked_card.picture_path = linked_file.generic_string();
        EXPECT(mech3::campaign_card_picture(linked_card) == nullptr);
    }
    ec.clear();
    const fs::path outside_dir = wd / "outside_art";
    write_mw3h(outside_dir / "card.rgba", 2, 2);
    const fs::path linked_dir = wd / "mods/pics/linked_art";
    fs::create_directory_symlink(outside_dir, linked_dir, ec);
    if (!ec) {
        mech3::CampaignCard linked_dir_card;
        linked_dir_card.picture_root = (wd / "mods/pics").generic_string();
        linked_dir_card.picture_path = (linked_dir / "card.rgba").generic_string();
        EXPECT(mech3::campaign_card_picture(linked_dir_card) == nullptr);
    }

    // LRU cache cap: of five 1024x1024 (4 MiB) images the oldest are let go to stay within it.
    EXPECT(mech3::kCampaignCardPictureCacheLimitBytes == 8ULL * 1024 * 1024);
    mech3::campaign_card_picture_cache_clear();
    EXPECT(mech3::campaign_card_picture_cache_bytes() == 0);
    for (int i = 0; i < 5; ++i) {
        const fs::path big = wd / "mods/pics/art" / ("big_" + std::to_string(i) + ".rgba");
        write_mw3h(big, 1024, 1024);
        mech3::CampaignCard big_card;
        big_card.picture_root = (wd / "mods/pics").generic_string();
        big_card.picture_path = big.generic_string();
        auto img = mech3::campaign_card_picture(big_card);
        EXPECT(img && img->width == 1024 && img->height == 1024);
        EXPECT(mech3::campaign_card_picture_cache_bytes() <=
               mech3::kCampaignCardPictureCacheLimitBytes);
    }
    EXPECT(mech3::campaign_card_picture_cache_bytes() ==
           mech3::kCampaignCardPictureCacheLimitBytes);
    mech3::campaign_card_picture_cache_clear();
    EXPECT(mech3::campaign_card_picture_cache_bytes() == 0);

    // --check-mod warns on a bad loose-mod picture (0 errors) and stays clean on a valid one.
    std::string escape_why;
    EXPECT(!mech3::campaign_card_picture_check((wd / "mods/pics").string(), "art/../../outside.rgba",
                                               &escape_why));
    const fs::path loose_good = wd / "loose_good";
    put(loose_good / "mod.txt", "name=Loose Good\ncampaign=c.txt\n");
    put(loose_good / "c.txt", "name=C\npicture=card.rgba\nmission=c1 1\n");
    write_mw3h(loose_good / "card.rgba", 4, 4);
    int errors = -1;
    std::string report;
    for (const std::string& line : mech3::mod_check(loose_good.string(), "", &errors))
        report += line + "\n";
    EXPECT(errors == 0 && report.find("warning:") == std::string::npos);

    const fs::path loose_bad = wd / "loose_bad";
    put(loose_bad / "mod.txt", "name=Loose Bad\ncampaign=c.txt\n");
    put(loose_bad / "c.txt", "name=C\npicture=card.rgba\nmission=c1 1\n");
    write_mw3h(loose_bad / "card.rgba", 1025, 1);
    report.clear();
    for (const std::string& line : mech3::mod_check(loose_bad.string(), "", &errors))
        report += line + "\n";
    EXPECT(errors == 0 && report.find("warning: campaign c.txt: picture card.rgba:") != std::string::npos);
}

TEST(chooser_failure_codes_validation_and_open_selection) {
    RuntimeStateGuard guard;
    PackLibraryGuard pack_guard("");
    const fs::path wd = tmp("chooser_session");

    // Fixed failure codes and general fallback for unknown codes.
    EXPECT(mech3::chooser_failure_message("").empty());
    const std::string storage_msg = mech3::chooser_failure_message(mech3::kChooserFailedStorage);
    const std::string missing_msg = mech3::chooser_failure_message(mech3::kChooserFailedModsMissing);
    const std::string mount_msg = mech3::chooser_failure_message(mech3::kChooserFailedMountRefused);
    const std::string unavail_msg =
        mech3::chooser_failure_message(mech3::kChooserFailedCampaignUnavailable);
    const std::string unknown_msg = mech3::chooser_failure_message("unrecognized-code");
    EXPECT(!storage_msg.empty() && !missing_msg.empty() && !mount_msg.empty() &&
           !unavail_msg.empty() && !unknown_msg.empty());
    EXPECT(storage_msg != unknown_msg && missing_msg != unknown_msg &&
           mount_msg != unknown_msg && unavail_msg != unknown_msg);

    // With no custom campaign row, chooser_apply_open does not open the chooser.
    mech3::chooser_apply_open(wd.string(), "mw3", mech3::kChooserFailedStorage);
    EXPECT(!mech3::chooser_run().open && !mech3::chooser_run().session &&
           mech3::chooser_run().entry.empty() && mech3::chooser_run().failed.empty());

    // Add campaigns covering every validation failure code and a playable one.
    put(wd / "mods/camp/mod.txt", "name=Camp\ncampaign=ok.txt\ncampaign=bad.txt\n");
    put(wd / "mods/camp/ok.txt", "name=Ok\nmission=c1 1\n");
    put(wd / "mods/camp/bad.txt", "name=Bad\nbogus\n");
    put(wd / "campaigns/gone~x/mw3-campaign.txt", "\"Gone\" (gone~x): ours\n");

    mech3::CampaignEntry out;
    std::string why;
    EXPECT(mech3::entry_validate_for_start(wd.string(), "no_such~id", &out, &why) ==
           mech3::kChooserFailedCampaignUnavailable);
    EXPECT(mech3::entry_validate_for_start(wd.string(), "gone~x", &out, &why) ==
           mech3::kChooserFailedCampaignUnavailable);
    EXPECT(mech3::entry_validate_for_start(wd.string(), "camp~bad", &out, &why) ==
           mech3::kChooserFailedCampaignUnavailable);

    // Missing ticked mod -> mods-missing.
    const auto all = mech3::campaign_entries(wd.string());
    const auto* ok_entry = mech3::find_entry(all, "camp~ok");
    EXPECT(ok_entry && mech3::entry_save_ticks(wd.string(), *ok_entry, {"absent_mod"}));
    EXPECT(mech3::entry_validate_for_start(wd.string(), "camp~ok", &out, &why) ==
           mech3::kChooserFailedModsMissing);

    // Clear the missing tick -> valid.
    EXPECT(mech3::entry_save_ticks(wd.string(), *ok_entry, {}));
    EXPECT(mech3::entry_validate_for_start(wd.string(), "camp~ok", &out, &why).empty() &&
           out.id == "camp~ok");

    // Foreign file without marker -> storage failure.
    put(wd / "mods/blocked/mod.txt", "name=Blocked\ncampaign=b.txt\n");
    put(wd / "mods/blocked/b.txt", "name=Blocked\nmission=c1 1\n");
    put(wd / "campaigns/blocked~b/foreign.txt", "not ours");
    EXPECT(mech3::entry_validate_for_start(wd.string(), "blocked~b", &out, &why) ==
           mech3::kChooserFailedStorage);

    // chooser_apply_open selects existing row, or falls back to original when gone.
    mech3::chooser_apply_open(wd.string(), "camp~ok", mech3::kChooserFailedMountRefused);
    EXPECT(mech3::chooser_run().open && !mech3::chooser_run().session &&
           mech3::chooser_run().entry == "camp~ok" &&
           mech3::chooser_run().failed == mech3::kChooserFailedMountRefused);

    mech3::chooser_apply_open(wd.string(), "deleted~row", mech3::kChooserFailedCampaignUnavailable);
    EXPECT(mech3::chooser_run().open && mech3::chooser_run().entry == "mw3" &&
           mech3::chooser_run().failed == mech3::kChooserFailedCampaignUnavailable);
}

TEST(chooser_main_state_late_failures_and_normal_leave) {
    RuntimeStateGuard guard;
    PackLibraryGuard pack_guard("");
    const fs::path wd = tmp("chooser_main_state");
    zutl::mounts() = zutl::Mounts{};
    zutl::set_write_dir(wd.string());

    mech3::Engine engine;
    mech3::Mech3App* previous_app = mech3::app_if_any();
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    app.set_defaults();

    int leaves = 0;
    std::string recorded_code;
    auto setup_run = [&](const std::string& mod, const std::string& campaign, bool opened) {
        mech3::EntryRun& run = mech3::entry_run();
        run = {};
        run.screen = mech3::EntryRun::kPlay;
        run.id = mod + "~" + campaign;
        run.mod = mod;
        run.campaign = campaign;
        run.from_chooser = true;
        run.opened = opened;
        run.leave = [&] {
            ++leaves;
            recorded_code = mech3::entry_run().chooser_failed;
        };
    };

    // 1. Campaign not mounted -> mount-refused.
    mech3::mod_campaigns().clear();
    setup_run("camp", "night", false);
    mech3::states().main.update();
    EXPECT(leaves == 1 && recorded_code == mech3::kChooserFailedMountRefused &&
           mech3::entry_run().left);

    // 2. Campaign mounted, but its entry folder holds foreign files -> storage.
    mech3::ModCampaign mounted;
    mounted.mod = "camp";
    mounted.id = "night";
    mounted.name = "Night";
    mech3::mod_campaigns().push_back(mounted);
    put(wd / "campaigns/camp~night/theirs.txt", "foreign");
    setup_run("camp", "night", false);
    mech3::states().main.update();
    EXPECT(leaves == 2 && recorded_code == mech3::kChooserFailedStorage &&
           mech3::entry_run().left);

    // 3. Normal leave after pilot screen BACK (opened == true) -> empty failure code.
    setup_run("camp", "night", true);
    mech3::entry_run().chooser_failed = "stale";
    mech3::states().main.update();
    EXPECT(leaves == 3 && recorded_code.empty() && mech3::entry_run().left);

    mech3::set_app(previous_app);
}

TEST(campaign_chooser_formatting_wrapping_and_raster_helpers) {
    mech3::CampaignCard orig;
    orig.entry = "mw3";
    orig.title = "MechWarrior 3";
    orig.original = true;
    orig.mission_count = 20;
    orig.author = "Ignored";
    orig.version = "9.9";
    orig.problem = "ignored";
    EXPECT(mech3::campaign_chooser_row_text(orig) == "MechWarrior 3");
    EXPECT(mech3::campaign_chooser_meta_line(orig) == "20 missions");

    mech3::CampaignCard custom;
    custom.entry = "camp~night";
    custom.title = "Long Night";
    custom.author = "Ada";
    custom.version = "1.2";
    custom.mission_count = 1;
    EXPECT(mech3::campaign_chooser_row_text(custom) == "Long Night");
    EXPECT(mech3::campaign_chooser_meta_line(custom) == "Ada, version 1.2 - 1 mission");
    custom.problem = "missing mod";
    EXPECT(mech3::campaign_chooser_row_text(custom) == "Long Night !");

    mech3::CampaignCard gone;
    gone.entry = "gone~x";
    gone.title = "Gone";
    gone.problem = "not installed";
    gone.mission_count = -1;
    EXPECT(mech3::campaign_chooser_row_text(gone) == "Gone !");
    EXPECT(mech3::campaign_chooser_meta_line(gone).empty());

    // Wrapping fits within max_lines without ellipsis, and truncates overflow with "...".
    auto fit12 = [](const std::string& s) { return s.size() <= 12; };
    const auto short_lines = mech3::campaign_chooser_wrap_lines("Alpha beta", 3, fit12);
    EXPECT(short_lines.size() == 1 && short_lines[0] == "Alpha beta");
    const auto long_lines = mech3::campaign_chooser_wrap_lines(
        "One two three four five six seven eight nine ten", 3, fit12);
    EXPECT(long_lines.size() == 3);
    for (const std::string& line : long_lines) EXPECT(line.size() <= 12);
    EXPECT(long_lines.back().size() >= 3 &&
           long_lines.back().compare(long_lines.back().size() - 3, 3, "...") == 0);

    // Cover-crop of HudImage: exact 2:1 returns same shared_ptr; tall image crops vertically.
    auto exact = std::make_shared<platform::HudImage>();
    exact->width = 20;
    exact->height = 10;
    exact->pixels.assign(200, 0xff112233u);
    EXPECT(mech3::campaign_chooser_cover_crop_hud_image(exact, 312, 156) == exact);

    auto square = std::make_shared<platform::HudImage>();
    square->width = 8;
    square->height = 8;
    square->pixels.assign(64, 0xff0000ffu);  // red in top/bottom bands (cropped off)
    for (unsigned y = 2; y < 6; ++y)
        for (unsigned x = 0; x < 8; ++x)
            square->pixels[size_t(y) * 8 + x] = 0xff00ff00u;  // pure green in middle 8x4 band
    const auto cropped = mech3::campaign_chooser_cover_crop_hud_image(square, 312, 156);
    EXPECT(cropped && cropped->width == 8 && cropped->height == 4 &&
           cropped->pixels.front() == 0xff00ff00u && cropped->pixels.back() == 0xff00ff00u);

    std::vector<uint16_t> rgb565(8 * 4, 0);
    EXPECT(mech3::campaign_chooser_cover_crop_rgba_to_rgb565(*square, rgb565.data(), 8, 4));
    EXPECT(rgb565.front() == 0x07e0u && rgb565.back() == 0x07e0u);

    // Cover-crop of native zimg::Texture: wide texture crops horizontally to center band.
    zimg::Texture src{};
    src.width = 16;
    src.height = 4;
    src.width_again = 16;
    std::vector<uint16_t> src_px(64, 0xf800u);  // red on left/right wings (cropped off)
    for (int y = 0; y < 4; ++y)
        for (int x = 4; x < 12; ++x) src_px[size_t(y) * 16 + x] = 0x001fu;  // blue center 8x4
    src.pixels = src_px.data();
    std::fill(rgb565.begin(), rgb565.end(), uint16_t(0));
    EXPECT(mech3::campaign_chooser_cover_crop_texture_to_rgb565(src, rgb565.data(), 8, 4));
    EXPECT(rgb565.front() == 0x001fu && rgb565.back() == 0x001fu);

    // Drawn title panel fills opaque RGB565 with distinct border and interior.
    std::vector<uint16_t> panel(32 * 16, 0);
    mech3::campaign_chooser_fill_panel_rgb565(panel.data(), 32, 16);
    EXPECT(panel[0] != 0 && panel[8 * 32 + 16] != 0 && panel[0] != panel[8 * 32 + 16]);
}

namespace {
struct ChooserTestEngine : mech3::Engine {
    std::vector<mech3::Handle> pushed;
    std::vector<uint32_t> popped;
    std::vector<std::string> ops;
    mech3::Handle campaign_handle = 0x1001;
    int input_polls = 0;
    int flips = 0;
    int transient_sets = 0;
    int transient_clears = 0;
    uint64_t last_transient_id = 0;
    std::shared_ptr<const platform::HudImage> last_transient_img;
    std::shared_ptr<const platform::HudImage> hd_bg_crop;
    zimg::Texture* native_bg = nullptr;
    int state_escapes = 0;

    uint32_t peek32(uint32_t addr) override {
        if (addr == mech3::menu_global(mech3::MainMenuButton::kNewCampaign)) return campaign_handle;
        return 0;
    }
    void push_state(mech3::Handle state, uint32_t) override {
        pushed.push_back(state);
        ops.push_back("push:" + std::to_string(state));
    }
    void pop_state(uint32_t arg) override {
        popped.push_back(arg);
        ops.push_back("pop");
    }
    uint32_t vcall(mech3::Handle, uint32_t slot, std::initializer_list<mech3::Arg>) override {
        if (slot == 0x28) {
            ++state_escapes;
            ops.push_back("escape");
        }
        return 0;
    }
    void input_poll(uint8_t) override { ++input_polls; }
    uint32_t key_state(int32_t) override { return 0; }
    void sound_update(int32_t, int32_t) override {}
    void video_lock() override {}
    void video_unlock() override {}
    void video_flip(int32_t, int32_t, int32_t, int32_t) override { ++flips; }
    int32_t fast_menu() override { return 1; }
    mech3::Handle video_back_buffer() override { return 0; }
    mech3::Handle video_buffer_da0() override { return 0; }
    mech3::Handle video_buffer_d90() override { return 0; }
    mech3::Handle video_target() override { return 0; }
    void render_set_target2(mech3::Handle, mech3::Handle, mech3::Handle, mech3::Handle) override {}
    bool main_menu_background(zimg::Texture** image, uint8_t* moving) override {
        if (image) *image = native_bg;
        if (moving) *moving = 0;
        return native_bg != nullptr;
    }
    void set_transient_menu_artwork(uint64_t identity,
                                    std::shared_ptr<const platform::HudImage> image) override {
        ++transient_sets;
        last_transient_id = identity;
        last_transient_img = std::move(image);
    }
    void clear_transient_menu_artwork() override {
        ++transient_clears;
        last_transient_img.reset();
    }
    std::shared_ptr<const platform::HudImage> hd_menu_background_crop(int, int) const override {
        return hd_bg_crop;
    }
};

struct ChooserTestHost : ztwod::Host {
    int live_textures = 0;
    zimg::Texture* image_new(int32_t w, int32_t h) override {
        auto* t = static_cast<zimg::Texture*>(std::calloc(1, sizeof(zimg::Texture)));
        t->flags = zimg::kTwoBytes | zimg::kPixelsOwned;
        t->width = static_cast<int16_t>(w);
        t->height = static_cast<int16_t>(h);
        t->width_again = t->width;
        t->pixel_count = w * h;
        t->pixels = std::calloc(static_cast<size_t>(w > 0 ? w : 1) * (h > 0 ? h : 1), 2);
        ++live_textures;
        return t;
    }
    zimg::Texture* image_release(zimg::Texture* t) override {
        if (t) {
            --live_textures;
            std::free(t->pixels);
            std::free(t->alpha);
            std::free(t->palette);
            std::free(t);
        }
        return nullptr;
    }
};
}  // namespace

TEST(campaign_chooser_main_menu_button_and_main_state_update) {
    RuntimeStateGuard guard;
    PackLibraryGuard pack_guard("");
    const fs::path wd = tmp("chooser_button_and_state");
    const std::string saved_wd = mech3::mods_menu_write_dir();
    const mech3::Handle saved_chooser = mech3::campaign_chooser_state();
    const mech3::LauncherRun saved_launcher = mech3::launcher_run();
    mech3::mods_menu_write_dir() = wd.string();
    mech3::campaign_chooser_state() = 0x2002;

    ChooserTestEngine engine;
    mech3::Mech3App* previous_app = mech3::app_if_any();
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    app.set_defaults();

    // 1. No custom campaign: CAMPAIGN runs launcher_run().select then pushes Campaign state.
    int select_calls = 0;
    bool select_from_chooser = true;
    mech3::launcher_run() = {};
    mech3::launcher_run().enabled = true;
    mech3::launcher_run().select = [&](mech3::LauncherRun::Mode mode, bool from_chooser) {
        ++select_calls;
        select_from_chooser = from_chooser;
        EXPECT(mode == mech3::LauncherRun::kCampaign);
        return false;
    };
    mech3::MainMenuButton campaign_btn(engine, mech3::MainMenuButton::kNewCampaign);
    campaign_btn.on_left_up();
    EXPECT(select_calls == 1 && !select_from_chooser);
    EXPECT(engine.pushed.size() == 1 && engine.pushed[0] == engine.campaign_handle);

    // 2. Add a custom campaign: CAMPAIGN opens the chooser BEFORE launcher_run().select runs.
    put(wd / "mods/camp/mod.txt", "name=Camp\ncampaign=night.txt\n");
    put(wd / "mods/camp/night.txt", "name=Long Night\nmission=c1 1\n");
    engine.pushed.clear();
    select_calls = 0;
    campaign_btn.on_left_up();
    EXPECT(select_calls == 0);
    EXPECT(engine.pushed.size() == 1 && engine.pushed[0] == 0x2002);

    // 3. MainState::update opens chooser on open=true (clearing open) before ShellState::update.
    engine.pushed.clear();
    engine.input_polls = 0;
    engine.flips = 0;
    mech3::entry_run() = {};
    mech3::chooser_run() = {};
    mech3::chooser_run().open = true;
    mech3::chooser_run().entry = "camp~night";
    mech3::states().main.update();
    EXPECT(!mech3::chooser_run().open && engine.pushed.size() == 1 && engine.pushed[0] == 0x2002);
    EXPECT(engine.input_polls == 0 && engine.flips == 0);

    // 4. MainState::update opens chooser on session=true (keeping session=true).
    engine.pushed.clear();
    mech3::chooser_run().session = true;
    mech3::states().main.update();
    EXPECT(mech3::chooser_run().session && engine.pushed.size() == 1 && engine.pushed[0] == 0x2002);
    EXPECT(engine.input_polls == 0 && engine.flips == 0);

    // 5. With no custom rows left, MainState::update clears session and shows main menu.
    std::error_code ec;
    fs::remove_all(wd / "mods", ec);
    engine.pushed.clear();
    mech3::chooser_run().session = true;
    mech3::chooser_run().failed = mech3::kChooserFailedStorage;
    mech3::states().main.update();
    EXPECT(!mech3::chooser_run().session && mech3::chooser_run().failed.empty());
    EXPECT(engine.pushed.empty() && engine.input_polls == 1 && engine.flips == 1);

    mech3::set_app(previous_app);
    mech3::launcher_run() = saved_launcher;
    mech3::campaign_chooser_state() = saved_chooser;
    mech3::mods_menu_write_dir() = saved_wd;
}

TEST(campaign_chooser_screen_play_back_escape_and_picture_identity) {
    RuntimeStateGuard guard;
    PackLibraryGuard pack_guard("");
    const fs::path wd = tmp("chooser_screen");
    const std::string saved_wd = mech3::mods_menu_write_dir();
    const mech3::LauncherRun saved_launcher = mech3::launcher_run();
    const mech3::CampaignChooserPlay saved_play = mech3::campaign_chooser_play();
    mech3::mods_menu_write_dir() = wd.string();

    put(wd / "mods/camp/mod.txt",
        "name=Camp\nauthor=Ada\nversion=1.0\ncampaign=good.txt\ncampaign=bad.txt\ncampaign=nopick.txt\n");
    put(wd / "mods/camp/good.txt",
        "name=Good Campaign\ndescription=A pictured campaign.\npicture=art/card.rgba\nmission=c1 1\n");
    put(wd / "mods/camp/bad.txt", "name=Broken\nbogus\n");
    put(wd / "mods/camp/nopick.txt", "name=Plain Panel\nmission=c1 1\n");
    write_mw3h(wd / "mods/camp/art/card.rgba", 16, 8);

    ChooserTestHost host;
    ztwod::Host* prev_host = &ztwod::host();
    ztwod::set_host(&host);

    ChooserTestEngine engine;
    auto hd_bg = std::make_shared<platform::HudImage>();
    hd_bg->width = 32;
    hd_bg->height = 16;
    hd_bg->pixels.assign(32 * 16, 0xff224466u);
    engine.hd_bg_crop = hd_bg;

    mech3::Mech3App* previous_app = mech3::app_if_any();
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    app.set_defaults();

    mech3::chooser_run() = {};
    mech3::chooser_run().entry = "camp~good";
    mech3::chooser_run().failed = mech3::kChooserFailedMountRefused;
    mech3::launcher_run() = {};

    {
        mech3::CampaignChooserScreen screen(engine, 0x3003);
        EXPECT(screen.cards.size() == 4);
        EXPECT(screen.chosen_card() && screen.chosen_card()->entry == "camp~good");
        EXPECT(screen.active_note ==
               mech3::chooser_failure_message(mech3::kChooserFailedMountRefused));

        // Picture texture is opaque and its exact RGB565 identity was registered.
        EXPECT(screen.picture_tex && screen.picture_tex->alpha == nullptr &&
               (screen.picture_tex->flags & zimg::kAlpha) == 0);
        std::vector<uint16_t> id_pixels(
            static_cast<size_t>(mech3::CampaignChooserScreen::kPicW) *
            mech3::CampaignChooserScreen::kPicH);
        std::memcpy(id_pixels.data(), screen.picture_tex->pixels,
                    id_pixels.size() * sizeof(uint16_t));
        const uint64_t expected_id = platform::hud_identity(
            mech3::CampaignChooserScreen::kPicW, mech3::CampaignChooserScreen::kPicH, id_pixels);
        EXPECT(engine.transient_sets == 1 && engine.last_transient_id == expected_id &&
               engine.last_transient_img != nullptr && !screen.showing_panel);

        // PLAY on custom row calls campaign_chooser_play().
        std::string played_entry;
        mech3::campaign_chooser_play() = [&](const std::string& entry, std::string*) {
            played_entry = entry;
            return true;
        };
        screen.on_button(mech3::CampaignChooserScreen::kPlay, 0, 0);
        EXPECT(played_entry == "camp~good");

        // Selecting a row with no picture clears the failure note and falls back to drawn panel.
        int32_t nopick_idx = -1, bad_idx = -1, orig_idx = -1;
        for (size_t i = 0; i < screen.cards.size(); ++i) {
            if (screen.cards[i].entry == "camp~nopick") nopick_idx = static_cast<int32_t>(i);
            if (screen.cards[i].entry == "camp~bad") bad_idx = static_cast<int32_t>(i);
            if (screen.cards[i].original) orig_idx = static_cast<int32_t>(i);
        }
        EXPECT(nopick_idx >= 0 && bad_idx >= 0 && orig_idx >= 0);

        screen.select_row(nopick_idx, true);
        EXPECT(screen.active_note.empty() && mech3::chooser_run().failed.empty() &&
               screen.showing_panel && engine.last_transient_img == nullptr);

        // PLAY on broken row is refused and explains why in active_note.
        screen.select_row(bad_idx, true);
        played_entry.clear();
        engine.ops.clear();
        screen.on_button(mech3::CampaignChooserScreen::kPlay, 0, 0);
        EXPECT(played_entry.empty() && engine.ops.empty() &&
               screen.active_note.find("Cannot be played:") != std::string::npos);

        // Selecting original registers the HD background crop as transient artwork.
        screen.select_row(orig_idx, true);
        EXPECT(!screen.showing_panel && engine.last_transient_img == hd_bg);

        // PLAY on original in launcher run calls select(kCampaign, true) first; when true, stops.
        int select_calls = 0;
        bool got_from_chooser = false;
        mech3::launcher_run().enabled = true;
        mech3::launcher_run().select = [&](mech3::LauncherRun::Mode mode, bool from_chooser) {
            ++select_calls;
            got_from_chooser = from_chooser;
            EXPECT(mode == mech3::LauncherRun::kCampaign);
            return true;
        };
        engine.ops.clear();
        screen.on_button(mech3::CampaignChooserScreen::kPlay, 0, 0);
        EXPECT(select_calls == 1 && got_from_chooser && engine.ops.empty());

        // When select returns false: sets session, pops chooser, pushes Campaign in exact order.
        mech3::launcher_run().select = [](mech3::LauncherRun::Mode, bool) { return false; };
        engine.ops.clear();
        mech3::chooser_run().session = false;
        screen.on_button(mech3::CampaignChooserScreen::kPlay, 0, 0);
        EXPECT(mech3::chooser_run().session && mech3::chooser_run().entry == "mw3" &&
               engine.ops == std::vector<std::string>({"pop", "push:" + std::to_string(engine.campaign_handle)}));

        // In a run started inside an entry the original starts the program again plain instead.
        int plain_starts = 0;
        mech3::campaign_chooser_play_original() = [&] { return ++plain_starts > 0; };
        engine.ops.clear();
        screen.on_button(mech3::CampaignChooserScreen::kPlay, 0, 0);
        EXPECT(plain_starts == 1 && engine.ops.empty());
        mech3::campaign_chooser_play_original() = nullptr;

        // A wide menu replaces LINES2's texture with a widened one, which the screen must release too.
        if (!screen.own_lines) screen.own_lines = host.image_new(8, 8);
        screen.lines2.set_image(host.image_new(16, 8));

        // BACK ends the chooser session and invokes state escape.
        engine.ops.clear();
        screen.on_button(mech3::CampaignChooserScreen::kBack, 0, 0);
        EXPECT(!mech3::chooser_run().session && !mech3::chooser_run().open &&
               mech3::chooser_run().failed.empty() && engine.state_escapes == 1);
    }

    // Destructor cleared transient artwork, picture cache, and released all owned textures.
    EXPECT(host.live_textures == 0 && mech3::campaign_card_picture_cache_bytes() == 0 &&
           engine.last_transient_img == nullptr);

    // CampaignChooserState::escape() also clears chooser_run().session.
    mech3::chooser_run().session = true;
    mech3::chooser_run().open = true;
    mech3::chooser_run().failed = mech3::kChooserFailedStorage;
    mech3::CampaignChooserState state(0x3003);
    state.escape();
    EXPECT(!mech3::chooser_run().session && !mech3::chooser_run().open &&
           mech3::chooser_run().failed.empty());

    mech3::set_app(previous_app);
    ztwod::set_host(prev_host);
    mech3::campaign_chooser_play() = saved_play;
    mech3::launcher_run() = saved_launcher;
    mech3::mods_menu_write_dir() = saved_wd;
}
