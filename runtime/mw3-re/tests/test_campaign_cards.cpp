// Campaign chooser card data, bounded MW3H-v1 picture loading/cache, and
// chooser session/failure rules (#1017 PR 2, steps 2a, 2b and 2d).
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_states.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods.h"
#include "mech3/mods_tables.h"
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

    // 16 MiB LRU cache cap: five 1024x1024 (4 MiB) images evict the oldest to stay <= 16 MiB.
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
