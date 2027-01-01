#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zutl_zar.h"
#include "mech3/mech_config.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"

// Ours (#1346): the map-loadout gate and reader are declared in mech3/mission.h and
// mech3/mission_launch.h, which cannot both be included here (the two Handle types
// clash), so the few declarations the tests use are repeated. The briefing gate is
// mech3/briefing.h's, repeated here for the same reason.
namespace mech3 {
std::vector<std::string>& mod_worlds();
int32_t mission_dir_count();
bool launch_reads_map_loadout(int32_t world_index, int32_t type);
void set_launch_keep_pilot(bool keep_pilot);
bool launch_world_is_added(int32_t index);
bool briefing_allows_map_section(int32_t world_index, int32_t game_kind, bool campaign_names_briefing);
zrdr::Node* load_map_briefing(int32_t world_index, int32_t game_kind, bool campaign_names_briefing,
                              zrdr::Node** map_tree);
}  // namespace mech3

namespace {
struct Bytes {
  std::string b;
  Bytes& u32(uint32_t v) { b.append(reinterpret_cast<const char*>(&v), 4); return *this; }
  Bytes& i(int32_t v) { return u32(1).u32(static_cast<uint32_t>(v)); }
  Bytes& f(float v) { u32(2); b.append(reinterpret_cast<const char*>(&v), 4); return *this; }
  Bytes& s(const std::string& v) { u32(3).u32(static_cast<uint32_t>(v.size())); b += v; return *this; }
  Bytes& list(uint32_t items) { return u32(4).u32(items + 1); }
};

std::string write_archive(const std::string& name, const std::string& body) {
  zutl_zar::Entry e{};
  e.length = static_cast<uint32_t>(body.size());
  std::strncpy(e.name, name.c_str(), sizeof e.name - 1);
  std::string data = body;
  data.append(reinterpret_cast<const char*>(&e), sizeof e);
  data += Bytes().u32(1).u32(1).b;
  std::string path = std::string(MW3_TEST_TMP) + "/test_dfn.zbd";
  std::FILE* f = std::fopen(path.c_str(), "wb");
  std::fwrite(data.data(), 1, data.size(), f);
  std::fclose(f);
  return path;
}

std::vector<mech3::ConfigList*> g_saved;
}  // namespace

// The exe's dtor saves loadouts that a bad version never made and crashes;
// the port skips the save (docs/fixes.md).
TEST(mech_dfn_bad_version_does_not_save) {
  mech3::set_save_all([](mech3::ConfigList* c) { g_saved.push_back(c); });
  for (const std::string& body : {Bytes().list(2).s("version").i(3).b, Bytes().list(2).s("chicken").i(1).b}) {
    zrdr::init();
    EXPECT(zrdr::open_archive(write_archive(std::string("dfn_") + mech3::mech_name(4) + ".zrd", body).c_str(), true));
    g_saved.clear();
    EXPECT(mech3::load_dfn(4) == nullptr);
    EXPECT(g_saved.empty());
    zrdr::close_archives(true);
  }
  auto* d = new mech3::MechDfn(4, nullptr);
  d->configs = new mech3::ConfigList(4, 0);
  mech3::ConfigList* want = d->configs;
  g_saved.clear();
  delete d;
  EXPECT(g_saved.size() == 1 && g_saved[0] == want);
  mech3::set_save_all([](mech3::ConfigList* c) { c->save_all(); });
}

namespace {
// Ours (#1346): an archive of several entries, in the same layout write_archive makes:
// the entries' data, then one table entry each, then version and count.
std::string write_archive_many(const std::vector<std::pair<std::string, std::string>>& entries) {
  std::string data, table;
  for (const auto& e : entries) {
    zutl_zar::Entry t{};
    t.start = static_cast<uint32_t>(data.size());
    t.length = static_cast<uint32_t>(e.second.size());
    std::strncpy(t.name, e.first.c_str(), sizeof t.name - 1);
    data += e.second;
    table.append(reinterpret_cast<const char*>(&t), sizeof t);
  }
  data += table;
  data += Bytes().u32(1).u32(static_cast<uint32_t>(entries.size())).b;
  std::string path = std::string(MW3_TEST_TMP) + "/test_loadout.zbd";
  std::FILE* f = std::fopen(path.c_str(), "wb");
  std::fwrite(data.data(), 1, data.size(), f);
  std::fclose(f);
  return path;
}

// Ours (#1346): one made-up loadout body in a dfn's own form. The stock definition
// and the map's record below share it, so the two are read by the same code and a
// test of one is a test of the other. Mass 60.0 t on a 75 t Mad Cat: 9.5 engine
// (rating 300 XL), 3 extra heat sinks, 4 endo structure, 12 armor, 6 weapons,
// 20 ammo, 3 cockpit, 3 engine shielding, -0.5 for the Mad Cat.
std::string loadout_body() {
  Bytes b;
  b.list(10)
      .s("engine").list(4).s("rating").list(1).i(300).s("xl").list(1).s("true")
      .s("internal").list(1).s("endosteel")
      .s("weapons").list(2)
      .list(6).s("LRM20").s("firepoint05").s("group").list(1).i(1).s("ammo").list(3).i(120).s("part").list(1).s("rtorso")
      .list(4).s("ERLaser_Medium").s("firepoint03").s("group").list(1).i(2)
      .s("equipment").list(5)
      .list(2).s("dsink").s("rarm")
      .list(2).s("dsink").s("larm")
      .list(2).s("dsink").s("rtorso")
      .list(2).s("case").s("rtorso")
      .list(2).s("case").s("ltorso")
      .s("armor").list(14)
      .s("ferro-fibrous").list(1).s("true")
      .s("mass").list(1).f(12.0f)
      .s("head").list(1).i(9)
      .s("torso").list(2).i(45).i(20)
      .s("torsolr").list(2).i(22).i(22)
      .s("arms").list(1).i(24)
      .s("legs").list(1).i(32);
  return b.b;
}

// Ours (#1346): a made-up madcat definition holding that one loadout, with the six
// firepoints the body's weapons sit on.
std::string madcat_dfn() {
  Bytes b;
  b.list(6)
      .s("version").list(1).i(2)
      .s("firepoints").list(12)
      .s("firepoint01").list(2).s("part").list(1).s("rarm")
      .s("firepoint02").list(2).s("part").list(1).s("rarm")
      .s("firepoint03").list(2).s("part").list(1).s("larm")
      .s("firepoint04").list(2).s("part").list(1).s("larm")
      .s("firepoint05").list(2).s("part").list(1).s("rtorso")
      .s("firepoint06").list(2).s("part").list(1).s("ltorso")
      .s("configurations").list(2).s("Primary");
  b.b += loadout_body();
  return b.b;
}

// Ours (#1346): the map's own record around that body, in the document form the
// builder writes: one flat record of names and values.
std::string map_loadout_record(const char* mech, int32_t version, const std::string& body = loadout_body()) {
  Bytes b;
  b.list(1).list(6).s("version").list(1).i(version).s("mech").list(1).s(mech).s("configuration");
  b.b += body;
  return b.b;
}

// Ours (#1346): the weapons' lab masses the made-up body expects, asset-free.
const mech3::WeaponLab* test_weapon_lab(const char* name) {
  static const mech3::WeaponLab kLrm20{{5.0f, 10.0f}, {4, 5}, 1.0f / 6.0f};
  static const mech3::WeaponLab kErLaser{{1.0f, 2.0f}, {1, 1}, 0.0f};
  if (std::strcmp(name, "LRM20") == 0) return &kLrm20;
  if (std::strcmp(name, "ERLaser_Medium") == 0) return &kErLaser;
  return nullptr;
}
}  // namespace

// Ours (#1346): only an added world's Instant Action or single mission reads the
// map's own drop loadout; a stock world, the network, the lab and a campaign do not.
TEST(map_loadout_gate) {
  auto& worlds = mech3::mod_worlds();
  const size_t before = worlds.size();
  worlds.push_back("testworld");
  mech3::set_launch_keep_pilot(true);
  EXPECT(mech3::mission_dir_count() == 10);
  EXPECT(!mech3::launch_reads_map_loadout(0, 2));   // a stock world never reads it
  EXPECT(!mech3::launch_reads_map_loadout(8, 2));
  EXPECT(mech3::launch_reads_map_loadout(9, 2));    // Instant Action on an added world
  EXPECT(!mech3::launch_reads_map_loadout(9, 3));   // never over the network
  EXPECT(!mech3::launch_reads_map_loadout(9, 4));   // nor in the training lab
  EXPECT(!mech3::launch_reads_map_loadout(9, 1));   // a campaign keeps the pilot's mech
  mech3::set_launch_keep_pilot(false);
  EXPECT(mech3::launch_reads_map_loadout(9, 1));    // a single mission launches at once
  mech3::set_launch_keep_pilot(true);
  worlds.resize(before);
  EXPECT(mech3::mission_dir_count() == 9);
  EXPECT(!mech3::launch_reads_map_loadout(9, 2));   // no world 9 without the added world
}

// Ours: only an added world's briefing uses the map's own map_briefing.zrd section;
// a stock world, multiplayer, or a campaign line naming its own briefing block never does.
TEST(map_briefing_gate) {
  auto& worlds = mech3::mod_worlds();
  const size_t before = worlds.size();
  worlds.push_back("testworld");
  EXPECT(mech3::mission_dir_count() == 10);
  EXPECT(!mech3::briefing_allows_map_section(0, 2, false));  // a stock world never
  EXPECT(!mech3::briefing_allows_map_section(8, 1, false));
  EXPECT(mech3::briefing_allows_map_section(9, 2, false));   // Instant Action on an added world
  EXPECT(mech3::briefing_allows_map_section(9, 1, false));   // a single mission on one
  EXPECT(!mech3::briefing_allows_map_section(9, 3, false));   // multiplayer uses mpinfo.zrd
  EXPECT(!mech3::briefing_allows_map_section(9, 1, true));    // a campaign line's own block
  worlds.resize(before);
  EXPECT(mech3::mission_dir_count() == 9);
  EXPECT(!mech3::briefing_allows_map_section(9, 2, false));   // no world 9 without the world
}

// Ours: the record is read from the world's own archive, and a briefing line holding
// one of the reader's field names (stored with a space after it) is not that field.
TEST(map_briefing_section_is_read_from_the_record) {
  auto& worlds = mech3::mod_worlds();
  const size_t before = worlds.size();
  worlds.push_back("testworld");
  zrdr::init();
  Bytes record;
  record.list(1).list(2).s("map_briefing").list(2).s("BACKGROUND_TEXT").list(2);
  record.list(4).s("SOUND ").i(40).i(40).i(1);
  record.list(4).s("Hold && defend").i(40).i(58).i(1);
  EXPECT(zrdr::open_archive(write_archive_many({{"map_briefing.zrd", record.b}}).c_str(), true));
  zrdr::Node* map_tree = nullptr;
  zrdr::Node* section = mech3::load_map_briefing(9, 2, false, &map_tree);
  EXPECT(section != nullptr);
  if (section) {
    zrdr::Node* text = zrdr::find(section, "BACKGROUND_TEXT");
    EXPECT(text != nullptr);
    if (text) EXPECT(text->list[0].i == 3);  // two lines, and the count itself
    EXPECT(zrdr::find(section, "SOUND") == nullptr);
  }
  zrdr::free_node(map_tree);
  // A stock world and a campaign line with its own briefing leave the record unread.
  EXPECT(mech3::load_map_briefing(0, 2, false, &map_tree) == nullptr);
  EXPECT(map_tree == nullptr);
  EXPECT(mech3::load_map_briefing(9, 1, true, &map_tree) == nullptr);
  EXPECT(map_tree == nullptr);
  zrdr::close_archives(true);
  // A map without the record keeps the screen's own section.
  EXPECT(mech3::load_map_briefing(9, 2, false, &map_tree) == nullptr);
  EXPECT(map_tree == nullptr);
  worlds.resize(before);
}

// Ours (#1346): the record reads as one of the mech's own loadout bodies, and the
// faults name the record's wrong parts.
TEST(map_loadout_record_reads_or_names_its_fault) {
  mech3::set_save_all([](mech3::ConfigList*) {});  // the made definition's dtor saves nothing here
  mech3::set_weapon_lab(test_weapon_lab);
  zrdr::init();
  EXPECT(zrdr::open_archive(
      write_archive_many({{"dfn_madcat.zrd", madcat_dfn()}, {"player_loadout.zrd", map_loadout_record("madcat", 1)}})
          .c_str(),
      true));
  EXPECT(mech3::map_loadout_record_exists());
  std::string fault;
  mech3::Config* c = mech3::read_map_loadout(&fault);
  EXPECT(c != nullptr);
  EXPECT(fault.empty());
  if (c) {
    EXPECT(c->mech == 9);
    EXPECT(c->weapon_count() == 2);
    EXPECT(std::fabs(c->weight(-1) - 60.0) < 1e-6);
    delete c;
  }
  // The chassis's firepoint list is what it was: a made-up body cannot add to it.
  EXPECT(mech3::mech_dfn(9)->firepoints->size() == 6);
  mech3::free_dfns();
  zrdr::close_archives(true);

  // A record whose version is not 1 is refused, naming the version.
  zrdr::init();
  EXPECT(zrdr::open_archive(
      write_archive_many({{"player_loadout.zrd", map_loadout_record("madcat", 2)}}).c_str(), true));
  fault = "untouched";
  EXPECT(mech3::read_map_loadout(&fault) == nullptr);
  EXPECT(fault.find("version") != std::string::npos);
  zrdr::close_archives(true);

  // So is one naming a mech that is not one of the game's own.
  zrdr::init();
  EXPECT(zrdr::open_archive(
      write_archive_many({{"player_loadout.zrd", map_loadout_record("clown", 1)}}).c_str(), true));
  fault.clear();
  EXPECT(mech3::read_map_loadout(&fault) == nullptr);
  EXPECT(fault.find("clown") != std::string::npos);
  zrdr::close_archives(true);

  // And the Elemental, though it is a game mech.
  zrdr::init();
  EXPECT(zrdr::open_archive(
      write_archive_many({{"player_loadout.zrd", map_loadout_record("elemental", 1)}}).c_str(), true));
  fault.clear();
  EXPECT(mech3::read_map_loadout(&fault) == nullptr);
  EXPECT(fault.find("elemental") != std::string::npos);
  zrdr::close_archives(true);

  // An archive without the record has none to read.
  zrdr::init();
  EXPECT(zrdr::open_archive(write_archive_many({{"dfn_madcat.zrd", madcat_dfn()}}).c_str(), true));
  EXPECT(!mech3::map_loadout_record_exists());
  EXPECT(mech3::read_map_loadout(nullptr) == nullptr);
  mech3::free_dfns();
  zrdr::close_archives(true);
  mech3::set_weapon_lab(nullptr);
  mech3::set_save_all([](mech3::ConfigList* c) { c->save_all(); });
}

// Ours (#1346): a map's record is someone's own file. A wrong one is refused with its fault,
// where the stock reader would crash or leave a weapon out unseen.
TEST(map_loadout_record_with_a_wrong_body_is_refused) {
  mech3::set_save_all([](mech3::ConfigList*) {});
  mech3::set_weapon_lab(test_weapon_lab);
  const auto weapons_body = [](const Bytes& weapon) {
    Bytes body;
    body.list(2).s("weapons").list(1);
    return body.b + weapon.b;
  };
  Bytes number_for_equipment;
  number_for_equipment.list(2).s("equipment").list(1).i(5);
  Bytes equipment_without_part;
  equipment_without_part.list(2).s("equipment").list(1).list(1).s("case");
  Bytes empty_internal;
  empty_internal.list(2).s("internal").list(0);
  const struct {
    std::string body;
    const char* fault;
  } cases[] = {
      {number_for_equipment.b, "equipment"},
      {equipment_without_part.b, "equipment"},
      {empty_internal.b, "internal"},
      {weapons_body(Bytes().s("LRM20")), "weapon"},
      {weapons_body(Bytes().list(2).s("LRM20").i(5)), "weapon"},
      {weapons_body(Bytes().list(2).s("Popgun").s("firepoint05")), "Popgun"},
      {weapons_body(Bytes().list(4).s("LRM20").s("firepoint05").s("ammo").i(120)), "ammunition"},
  };
  for (const auto& wrong : cases) {
    zrdr::init();
    EXPECT(zrdr::open_archive(
        write_archive_many({{"dfn_madcat.zrd", madcat_dfn()},
                            {"player_loadout.zrd", map_loadout_record("madcat", 1, wrong.body)}})
            .c_str(),
        true));
    std::string fault;
    EXPECT(mech3::read_map_loadout(&fault) == nullptr);
    EXPECT(fault.find(wrong.fault) != std::string::npos);
    mech3::free_dfns();
    zrdr::close_archives(true);
  }

  // A mech with only the engine's ten heat sinks keeps their type.
  for (const bool is_double : {false, true}) {
    Bytes record;
    record.list(1).list(is_double ? 8 : 6).s("version").list(1).i(1).s("mech").list(1).s("madcat");
    if (is_double) record.s("double_sinks").list(1).s("true");
    record.s("configuration");
    record.b += weapons_body(Bytes().list(2).s("ERLaser_Medium").s("firepoint03"));
    zrdr::init();
    EXPECT(zrdr::open_archive(
        write_archive_many({{"dfn_madcat.zrd", madcat_dfn()}, {"player_loadout.zrd", record.b}}).c_str(), true));
    const mech3::Config* config = mech3::read_map_loadout(nullptr);
    EXPECT(config && (config->double_sinks != 0) == is_double);
    delete config;
    mech3::free_dfns();
    zrdr::close_archives(true);
  }

  // A mount the chassis does not have never stays in the stock definition's list.
  zrdr::init();
  const Bytes unknown_mount = Bytes().list(2).s("ERLaser_Medium").s("nowhere");
  EXPECT(zrdr::open_archive(
      write_archive_many({{"dfn_madcat.zrd", madcat_dfn()},
                          {"player_loadout.zrd", map_loadout_record("madcat", 1, weapons_body(unknown_mount))}})
          .c_str(),
      true));
  delete mech3::read_map_loadout(nullptr);
  EXPECT(mech3::mech_dfn(9)->firepoints->size() == 6);
  mech3::free_dfns();
  zrdr::close_archives(true);
  mech3::set_weapon_lab(nullptr);
  mech3::set_save_all([](mech3::ConfigList* c) { c->save_all(); });
}
