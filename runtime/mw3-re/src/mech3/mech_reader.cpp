#include "mech3/mech_reader.h"
#include "platform/prepared_skins.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "crt/msvc_math.h"
#include "crt/msvc_string.h"
#include "gamez/zerror/zerr.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_msg.h"
#include "mech3/mech_config.h"
#include "mech3/mech_names.h"
#include "mech3/mech_skin.h"

namespace mech3 {

// Mech3.exe 1.2 @ 0x0046b890. The defaults every mech starts from.
MechDfn::MechDfn(int32_t i, zrdr::Node* tree) : index(i), reader(tree) {
  put<int32_t>(0x10, 10), put<int32_t>(0x14, 400);
  static const struct { int off; uint32_t bits; } kDefaults[] = {
      {0x148, 0x3f800000}, {0x14c, 0x42be0000}, {0x150, 0x42aa0000}, {0x154, 0x3edf66f3},
      {0x158, 0x3f800000}, {0x15c, 0x3f800000}, {0x160, 0x3efa35dd}, {0x164, 0x3edf66f3},
      {0x168, 0x3e61307a}, {0x16c, 0x41600000}, {0x170, 0x4039999a}, {0x180, 0x3f000000},
      {0x188, 0x3eb2b8c2}, {0x18c, 0x40400000}, {0x190, 0xbfb2b8c2}, {0x194, 0x3f9c61aa},
      {0x198, 0xbfb2b8c2}, {0x19c, 0x3fb2b8c2}, {0x1a0, 0x3e99999a}};
  for (const auto& d : kDefaults) put(d.off, d.bits);
}

// Mech3.exe 1.2 @ 0x0046ba20. The node is never read.
bool PartSlot::set(int32_t part, zrdr::Node*) {
  name = part_name(part);
  id = part;
  return true;
}

namespace {
constexpr double kRad = 0.01745329251994;  // 0x005c3398

// A float key into the image; the getters write only on success.
bool float_key(MechDfn& d, zrdr::Node* node, const char* key, int off) {
  float v = d.get<float>(off);
  const bool ok = zrdr::get_float(node, key, &v);
  d.put(off, v);
  return ok;
}

void angle_key(MechDfn& d, zrdr::Node* node, const char* key, int off) {
  if (float_key(d, node, key, off)) d.put(off, static_cast<float>(d.get<float>(off) * kRad));
}
}  // namespace

// The movement, torso, lean, recoil and aim settings (docs/mechdef-head.md).
// Angles are degrees in the file, radians here; the file's engine maximum is
// replaced by 400.
bool read_head(MechDfn& d, HeadValues* out) {
  zrdr::Node* tree = d.reader;
  out->tech = mech_tech(d.index);
  int32_t version = d.get<int32_t>(0xc);
  const bool has_version = zrdr::get_int(tree, "version", &version);
  d.put(0xc, version);
  if (!has_version || version != 2) return false;
  bool chicken = d.raw[0x18] != 0;
  zrdr::get_bool(tree, "chicken", &chicken);
  d.raw[0x18] = chicken;
  out->half_turn_rate = 1.25663686f;  // 72 degrees, 0x3fa0d97a
  out->accel_rate = 0.5f, out->decel_rate = 1.3f, out->turn_accel_factor = 1.5f;
  zrdr::get_float(tree, "max_turn_rate", &out->half_turn_rate);
  zrdr::get_float(tree, "accel_rate", &out->accel_rate);
  zrdr::get_float(tree, "decel_rate", &out->decel_rate);
  zrdr::get_float(tree, "turn_accel_factor", &out->turn_accel_factor);
  out->half_turn_rate *= 0.5f;
  float_key(d, tree, "crouch_height", 0x148);
  int32_t engine[2] = {d.get<int32_t>(0x10), d.get<int32_t>(0x14)};
  zrdr::get_ivec2(tree, "engine_minmax", engine);
  d.put(0x10, engine[0]), d.put(0x14, 400);
  // Uninitialised stack in the exe; only a wrongly typed component would show it.
  float torso[3] = {};
  if (zrdr::get_vec3(tree, "torso_limits", torso)) {
    d.put(0x174, static_cast<float>(torso[0] * kRad));
    d.put(0x17c, static_cast<float>(torso[1] * kRad));
    d.put(0x178, static_cast<float>(torso[2] * kRad));
  }
  if (zrdr::Node* shake = zrdr::find(tree, "torso_shake")) {
    angle_key(d, shake, "pitch_amp", 0x160);
    angle_key(d, shake, "yaw_amp", 0x164);
    angle_key(d, shake, "roll_amp", 0x168);
    float_key(d, shake, "freq", 0x16c);
    float_key(d, shake, "damp_freq", 0x170);
  }
  float lod[2] = {};
  if (zrdr::get_vec2(tree, "lod_range", lod)) d.put(0x14c, lod[0]), d.put(0x150, lod[1]);
  angle_key(d, tree, "lean_angle", 0x154);
  float_key(d, tree, "lean_factor", 0x158);
  float_key(d, tree, "lean_speed", 0x15c);
  if (float_key(d, tree, "recoil_bend", 0x180))
    d.put(0x180, static_cast<float>(std::sin(d.get<float>(0x180) * kRad)));
  // FIX (bug): the Strider's is text, "1.5.0", so it kept none; its number
  // read, the 1.5 of the mechs beside it (fixes.md).
  if (!float_key(d, tree, "recoil_slide", 0x184) && zfix::options().small_fixes)
    if (zrdr::Node* n = zrdr::find(tree, "recoil_slide"); n && n->type == zrdr::List && n->list[0].i > 1 && n->list[1].type == zrdr::String && n->list[1].s)
      d.put(0x184, std::strtof(n->list[1].s, nullptr));
  angle_key(d, tree, "recoil_twist", 0x188);
  float_key(d, tree, "aim_slerp_freq", 0x18c);
  angle_key(d, tree, "aim_min_pitch", 0x190);
  angle_key(d, tree, "aim_max_pitch", 0x194);
  angle_key(d, tree, "aim_min_yaw", 0x198);
  angle_key(d, tree, "aim_max_yaw", 0x19c);
  float_key(d, tree, "aim_arm_pitch_factor", 0x1a0);
  bool ignore = d.raw[0x1a4] != 0;
  zrdr::get_bool(tree, "aim_ignore_arms", &ignore);
  d.raw[0x1a4] = ignore;
  return true;
}

// The list is always made, empty when the file has no firepoints. Missing
// radius or share read as 0.
void read_firepoints(MechDfn& dfn) {
  zrdr::Node* found = zrdr::find(dfn.reader, "firepoints");
  dfn.firepoints = new std::vector<Firepoint*>();
  if (!found) return;
  zrdr::Node* list = found->list;
  const int32_t pairs = (list[0].i - 1) / 2;
  if (pairs > 0) dfn.firepoints->reserve(pairs);
  for (int32_t i = 0; i < pairs; ++i) {
    zrdr::Node* body = &list[2 + 2 * i];
    float radius = 0, share = 0;
    zrdr::get_float(body, "radius", &radius);
    zrdr::get_float(body, "share", &share);
    const int32_t part = part_id(zrdr::get_string(body, "part"));
    dfn.firepoints->push_back(new Firepoint{list[1 + 2 * i].s, radius, share, part});
  }
}

// The file's "parts" (no shipped file has one) is looked up and ignored: every
// mech gets the same 13 slots, and the side torsos (7, 8) none.
void read_part_slots(MechDfn& dfn) {
  zrdr::Node* node = zrdr::find(dfn.reader, "parts");
  for (int32_t id : {15, 1, 2, 3, 9, 10, 4, 5, 11, 12, 13, 14, 6}) dfn.parts[id].set(id, node);
}

namespace {
const char kFile[] = "C:\\zipper\\Mech3\\mech_reader.cpp";

int32_t int_key(zrdr::Node* node, const char* key) {
  int32_t v = 0;
  zrdr::get_int(node, key, &v);
  return v;
}

void read_equipment(Config& c, zrdr::Node* body, const HeadValues& head) {
  zrdr::Node* eq = zrdr::find(body, "equipment");
  if (!eq) return;
  int32_t tech = 0;  // not reset per item: a tech given once sticks
  for (int32_t k = 1; k < eq->list[0].i; ++k) {
    const zrdr::Node& e = eq->list[k];
    const char* kname = nullptr;
    int32_t part = -1;
    if (e.type == zrdr::String) {
      kname = e.s;
    } else if (e.type == zrdr::List) {
      kname = e.list[1].s;
      part = part_id(e.list[2].s);
      if (e.list[0].i > 3) tech = tech_id(e.list[3].s);
    }
    const int32_t kind = equip_kind(kname);
    if (tech == 0) tech = head.tech;
    if (kind != -1 && !equipment_restricted(c.mech, kind, tech)) {
      EquipmentItem tmp;
      tmp.count = 1, tmp.equipment = kind, tmp.tech = tech;
      // The exe calls SetPart on a null result (n <= 0 sinks); never with n = 1.
      if (ConfigItem* added = c.add_item(&tmp, 1)) added->set_part(part);
    }
  }
}

void read_armor(Config& c, zrdr::Node* body, const HeadValues& head) {
  zrdr::Node* a = zrdr::find(body, "armor");
  if (!a) return;
  bool ff = false;
  float mass = 0;
  zrdr::get_bool(a, "ferro-fibrous", &ff);
  zrdr::get_float(a, "mass", &mass);
  c.add_equipment(ff ? 2 : 1, head.tech, crt::msvc_ftol(std::floor(2.0 * mass + 0.5)));
  const int32_t legs = int_key(a, "legs"), arms = int_key(a, "arms"), headp = int_key(a, "head");
  int32_t torso[2] = {}, lr[2] = {};
  zrdr::get_ivec2(a, "torso", torso);
  zrdr::get_ivec2(a, "torsolr", lr);
  int32_t* p = c.armor;  // +0x38
  p[10] = p[9] = legs, p[8] = p[7] = arms, p[6] = headp;
  p[0] = torso[0], p[3] = torso[1], p[2] = p[1] = lr[0], p[5] = p[4] = lr[1];
  const int32_t computed = armor_points(c.armor_tech, c.ferro != 0, c.armor_tons);
  int32_t assigned = 0;
  for (int32_t v : c.armor) assigned += v;
  if (!(mass > 0) || computed != assigned) {
    char msg[600];
    std::snprintf(msg, sizeof msg,
                  "***ARMOR ALLOCATION ERROR***\n  Armor Allocation Error (%s: %s configuration)\n"
                  "  Mass %.2f tons of %s armor\n  Computed Factor (%d), Assigned Factor (%d)\n"
                  "    Head               :  %d\n    Center Torso       :  %d\n"
                  "    Center Torso (rear):  %d\n    R/L Torso          :  %d\n"
                  "    R/L Torso (rear)   :  %d\n    R/L Arm            :  %d\n    R/L Leg            :  %d",
                  mech_name(c.mech), c.name, mass, ff ? "ferro-fibrous" : "standard", computed, assigned,
                  headp, torso[0], torso[1], lr[0], lr[1], arms, legs);
    zerr::report(0x400, kFile, 362, msg);
  }
}

void read_weapons(MechDfn& dfn, Config& c, zrdr::Node* body, const HeadValues& head) {
  zrdr::Node* w = zrdr::find(body, "weapons");
  if (!w) return;
  int32_t n = w->list[0].i - 1;
  if (n > 16) {
    char msg[120];
    std::snprintf(msg, sizeof msg, "Too Many Weapons (%d>%d) in (%s:%s)", n, 16, mech_name(c.mech), c.name);
    zerr::report(0x400, kFile, 392, msg);
    n = 16;
  }
  for (int32_t k = 1; k <= n; ++k) {
    zrdr::Node* e = &w->list[k];
    const char* wname = e->list[1].s;
    const int32_t idx = weapon_index(wname);
    if (idx == -1) {
      char msg[120];
      std::snprintf(msg, sizeof msg, "Unrecognized Weapon (%s)", wname);
      zerr::report(0x200, kFile, 400, msg);
      continue;
    }
    if (equipment_restricted(c.mech, idx, mech_tech(c.mech))) continue;
    const char* fpname = e->list[2].s;
    std::vector<Firepoint*>& fps = *dfn.firepoints;
    int32_t fp = 0;
    while (fp < static_cast<int32_t>(fps.size()) && std::strcmp(fps[fp]->name, fpname) != 0) ++fp;
    if (fp == static_cast<int32_t>(fps.size())) fps.push_back(new Firepoint{fpname, 0.0f, -1.0f, -1});
    int32_t rounds = 0, apart = -1, extra[3] = {};
    if (zrdr::Node* am = zrdr::find(e, "ammo")) {
      rounds = am->list[1].i;
      apart = part_id(zrdr::get_string(am, "part"));
      zrdr::Node* x = zrdr::find(am, "extra");
      // FIX (bug): the Sunder's Alternate B has its LRM 20's extra beside
      // `ammo`, not in it: 240 missiles never loaded (fixes.md).
      if (!x && zfix::options().small_fixes) x = zrdr::find(e, "extra");
      if (x) {
        const int32_t nx = x->list[0].i - 1 < 3 ? x->list[0].i - 1 : 3;
        for (int32_t j = 0; j < nx; ++j)
          if (x->list[1 + j].type == zrdr::Int) extra[j] = x->list[1 + j].i;
      }
    }
    int32_t g = 0;
    zrdr::get_int(e, "group", &g);
    g = g - 1 < 0 ? 0 : g - 1 > 4 ? 4 : g - 1;
    auto* wi = new WeaponItem;
    wi->count = 1, wi->group = g, wi->part = fp, wi->weapon = idx, wi->tech = head.tech;
    c.items.push_back(wi);
    if (rounds == 0) continue;  // the extras go with it
    for (int32_t r : {rounds, extra[0], extra[1], extra[2]}) {
      if (r == 0) continue;
      auto* ai = new AmmoItem;
      ai->count = r, ai->weapon = idx;
      c.items.push_back(ai);
      ai->set_part(apart);
    }
  }
}
}  // namespace

// Ours (#1346): the loop's body is a helper of its own, so a map's own record is
// read by exactly the same code as a stock one. The Config goes into the list where
// the loop put it, before the body is read, as the exe did.
namespace {
void read_one_configuration(MechDfn& dfn, const HeadValues& head, Config* c, const char* name,
                            zrdr::Node* body) {
  c->accel_rate = head.accel_rate, c->decel_rate = head.decel_rate;
  c->turn_rate = head.half_turn_rate, c->turn_accel = head.turn_accel_factor;
  if (std::strncmp(name, "train", 5) == 0) c->training = 1;
  read_equipment(*c, body, head);
  zrdr::Node* internal = zrdr::find(body, "internal");
  if (internal && internal->list[1].type == zrdr::String && crt::msvc_stricmp(internal->list[1].s, "endosteel") == 0)
    c->endo_steel = 1;
  int32_t rating = 200;
  bool xl = false;
  if (zrdr::Node* e = zrdr::find(body, "engine")) {
    zrdr::get_int(e, "rating", &rating);
    zrdr::get_bool(e, "xl", &xl);
    zrdr::get_float(e, "max_turn_rate", &c->turn_rate);  // not halved, unlike the mech's
  }
  c->set_engine(rating);
  c->xl = xl;
  read_armor(*c, body, head);
  read_weapons(dfn, *c, body, head);
}
}  // namespace

// Each loadout: its equipment, internal structure, engine, armor and weapons.
bool read_configurations(MechDfn& dfn, const HeadValues& head) {
  zrdr::Node* found = zrdr::find(dfn.reader, "configurations");
  if (!found) return false;
  zrdr::Node* list = found->list;
  const int32_t pairs = (list[0].i - 1) / 2;
  dfn.configs = new ConfigList(dfn.index, pairs);
  for (int32_t i = 0; i < pairs; ++i) {
    const char* name = zutl::localize(list[1 + 2 * i].s);
    zrdr::Node* body = &list[2 + 2 * i];
    auto* c = new Config(dfn.index, name);
    dfn.configs->configs.push_back(c);
    read_one_configuration(dfn, head, c, name, body);
  }
  return true;
}

namespace {
// Ours (#1346): what the stock reader takes for granted in a loadout body. A stock definition
// always has it; a map's record is someone's own file, and reading a wrong one would crash.
// Empty when the body can be read, else what is wrong with it.
std::string map_loadout_body_fault(zrdr::Node* body) {
  const auto is_text = [](const zrdr::Node& node) { return node.type == zrdr::String && node.s; };
  const auto has_items = [](const zrdr::Node& node, int32_t items) {
    return node.type == zrdr::List && zrdr::list_count(&node) > items;
  };
  if (const zrdr::Node* internal = zrdr::find(body, "internal"); internal && !has_items(*internal, 1)) {
    return "its internal structure can't be read";
  }
  if (const zrdr::Node* equipment = zrdr::find(body, "equipment")) {
    if (equipment->type != zrdr::List) return "its equipment is not a list";
    for (int32_t k = 1; k < zrdr::list_count(equipment); ++k) {
      const zrdr::Node& item = equipment->list[k];
      const bool is_kind_and_part = has_items(item, 2) && is_text(item.list[1]) && is_text(item.list[2]);
      const bool has_readable_tech = !has_items(item, 3) || is_text(item.list[3]);
      if (!is_text(item) && !(is_kind_and_part && has_readable_tech)) {
        return "a piece of its equipment can't be read";
      }
    }
  }
  const zrdr::Node* weapons = zrdr::find(body, "weapons");
  if (!weapons) return "";
  if (weapons->type != zrdr::List) return "its weapons are not a list";
  for (int32_t k = 1; k < zrdr::list_count(weapons); ++k) {
    zrdr::Node& weapon = weapons->list[k];
    if (!has_items(weapon, 2) || !is_text(weapon.list[1]) || !is_text(weapon.list[2])) {
      return "a weapon of it can't be read";
    }
    // The stock reader leaves an unknown weapon out; the map's mech would be short of it unseen.
    if (weapon_index(weapon.list[1].s) == -1) {
      return std::string("this game has no weapon '") + weapon.list[1].s + "'";
    }
    zrdr::Node* ammo = zrdr::find(&weapon, "ammo");
    if (!ammo) continue;
    const bool has_rounds = has_items(*ammo, 1) && ammo->list[1].type == zrdr::Int;
    const zrdr::Node* extra = zrdr::find(&weapon, "extra");
    if (!has_rounds || (extra && extra->type != zrdr::List)) return "a weapon's ammunition can't be read";
  }
  return "";
}
}  // namespace

// Ours (#1346): whether an open archive holds the map's own drop loadout record.
bool map_loadout_record_exists() {
  zrdr::Node* tree = zrdr::load(kMapLoadoutRecord);
  if (tree == nullptr) return false;
  zrdr::free_node(tree);
  return true;
}

// Ours (#1346): the map's own drop loadout, read as one of a mech's loadout bodies.
// Only the game's own mechs (not the Elemental) can be named. The body is read with
// the stock reader's code; a firepoint the chassis does not have would be appended
// to its list by that code, so the list is rolled back to what it was and the
// loadout check then refuses the weapon's place.
Config* read_map_loadout(std::string* fault) {
  zrdr::Node* tree = zrdr::load(kMapLoadoutRecord);
  if (!tree) return nullptr;
  if (fault) fault->clear();
  if (tree->type != zrdr::List || zrdr::list_count(tree) < 2 || tree->list[1].type != zrdr::List) {
    if (fault) *fault = "its record is not a list of names and values";
    zrdr::free_node(tree);
    return nullptr;
  }
  zrdr::Node* record = &tree->list[1];
  int32_t version = 0;
  const bool has_version = zrdr::get_int(record, "version", &version);
  const char* mech = zrdr::get_string(record, "mech");
  zrdr::Node* body = zrdr::find(record, "configuration");
  if (!has_version || version != 1) {
    if (fault) *fault = "its version is not 1";
  } else if (!mech || !body || body->type != zrdr::List) {
    if (fault) *fault = "it has no mech and loadout body";
  } else if (const std::string body_fault = map_loadout_body_fault(body); !body_fault.empty()) {
    if (fault) *fault = body_fault;
  } else {
    constexpr int32_t kElemental = 7;  // as in dedicated_loadout.cpp
    const int32_t roster = mech_index(mech);
    MechDfn* dfn = roster >= 0 && roster < kBuiltinMechs && roster != kElemental ? mech_dfn(roster) : nullptr;
    if (dfn == nullptr || !dfn->loaded || !dfn->configs || dfn->configs->configs.empty() ||
        !dfn->firepoints) {
      if (fault) *fault = std::string("its mech '") + mech + "' is not one of the game's own";
    } else {
      // The head the mech's own loadouts were read with: its tech, and the movement
      // of its first loadout (a made Config takes the movement of its base anyway).
      HeadValues head;
      head.tech = mech_tech(roster);
      const Config* first = dfn->configs->configs.front();
      head.half_turn_rate = first->turn_rate;
      head.accel_rate = first->accel_rate;
      head.decel_rate = first->decel_rate;
      head.turn_accel_factor = first->turn_accel;
      const size_t firepoints_before = dfn->firepoints->size();
      auto* c = new Config(roster, "map");
      read_one_configuration(*dfn, head, c, "map", body);
      // A body tells the sinks' type only by the ones outside the engine. With the engine's ten
      // alone the record says it, or double sinks would turn into single ones.
      bool has_double_sinks = false;
      if (zrdr::get_bool(record, "double_sinks", &has_double_sinks) && has_double_sinks) c->double_sinks = 1;
      if (dfn->firepoints->size() > firepoints_before) {
        for (size_t i = firepoints_before; i < dfn->firepoints->size(); ++i) delete (*dfn->firepoints)[i];
        dfn->firepoints->resize(firepoints_before);
      }
      zrdr::free_node(tree);
      return c;
    }
  }
  zrdr::free_node(tree);
  return nullptr;
}

namespace {
LoadSaved g_load_saved = [](ConfigList* c) { c->load_saved(); };
SaveAll g_save_all = [](ConfigList* c) { c->save_all(); };
}  // namespace

void set_load_saved(LoadSaved fn) { g_load_saved = fn; }
void set_save_all(SaveAll fn) { g_save_all = fn; }

// Mech3.exe 1.2 @ 0x0046b9b0. Every cached definition is destroyed at shutdown,
// which is when the player's loadouts are written. FIX (bug): the exe saves
// without checking for loadouts and crashes when a bad `version` stopped the
// read before they were made; skipped here (docs/fixes.md).
MechDfn::~MechDfn() {
  if (configs && g_save_all) g_save_all(configs);
  delete skins;
  delete configs;
  if (firepoints) {
    for (Firepoint*& f : *firepoints) delete f, f = nullptr;
    delete firepoints;
  }
  skins = nullptr, configs = nullptr, firepoints = nullptr;
  zrdr::free_node(reader);
  reader = nullptr;
}

// Mech3.exe 1.2 @ 0x0046ba40
bool read_dfn(MechDfn& dfn) {
  if (!dfn.reader) return false;
  if (dfn.loaded) return true;
  HeadValues head;
  if (!read_head(dfn, &head)) return false;
  dfn.skins = read_skins(dfn.reader);
  // Host-only stable identity for each native skin: scoped to this stock definition,
  // its exact name and its duplicate occurrence (the name last), whatever the packs.
  if (dfn.skins) {
    const char* mech = mech_name(dfn.index);
    std::map<std::string, int32_t> seen;
    for (Skin* native : dfn.skins->skins) {
      if (!native) continue;
      const std::string label = native->name ? native->name : "";
      native->selection_id = std::string("native:") + (mech ? mech : "") + ":" +
                             std::to_string(seen[label]++) + ":" + label;
    }
  }
  // A mod row can borrow another mech's model while keeping its own skin list.
  platform::prepared::for_each_model_skin(
      *platform::prepared::configured_skin_catalog(), mech_model_name(dfn.index),
      [&](const auto& skin, int32_t prepared_index) {
        if (!dfn.skins || dfn.skins->skins.empty()) {
          std::fprintf(stderr,
                       "Prepared skin unavailable: mech %s model %s skin %s has no base skin\n",
                       mech_name(dfn.index), mech_model_name(dfn.index), skin.id.c_str());
          return;
        }
        const std::string selection_id = prepared_skin_selection_id(skin.chassis, skin.name);
        const auto& rows = dfn.skins->skins;
        // The first prepared record for a model and authored name wins.
        if (std::any_of(rows.begin(), rows.end(), [&](const Skin* existing) {
              return existing && existing->selection_id == selection_id;
            })) return;
        const Skin* primary = dfn.skins->skins.front();
        auto* added = new Skin(skin.name.c_str(), static_cast<uint32_t>(primary->entries.size()));
        // The native material slots retain their original resources. The prepared
        // renderer consumes the shared identity instead of inventing bank names.
        for (SkinEntry* entry : primary->entries) added->push(entry, false);
        added->prepared_skin_index = prepared_index;
        added->selection_id = selection_id;
        // Catalogue display names are literal; "damage" is only special in the
        // original definition and must not replace its damage mask here.
        const auto row = dfn.skins->skins.size();
        dfn.skins->skins.push_back(added);
        std::fprintf(stderr, "Prepared skin registered: mech=%s model=%s row=%zu index=%d id=%s\n",
                     mech_name(dfn.index), mech_model_name(dfn.index), row, prepared_index,
                     skin.id.c_str());
      });
  read_firepoints(dfn);
  read_part_slots(dfn);
  if (read_configurations(dfn, head) && g_load_saved) g_load_saved(dfn.configs);
  dfn.loaded = 1;
  return true;
}

// Mech3.exe 1.2 @ 0x0046b7a0
MechDfn* load_dfn(int32_t mech) {
  char name[64];
  std::snprintf(name, sizeof name, "dfn_%s.zrd", mech_name(mech));
  zrdr::Node* tree = zrdr::load(name);  // the exe also passes ..\data\common\zrdr\mechs
  if (!tree) return nullptr;
  auto* dfn = new MechDfn(mech, tree);
  if (!read_dfn(*dfn)) {
    delete dfn;
    return nullptr;
  }
  return dfn;
}

// Mech3.exe 1.2 @ 0x004846a0. Cached in the mech table (0x005e60b0 + 0x3c * i);
// a failed load is tried again next time.
namespace {
// The mech table's +0x38 (0x005e60b0, 0x3c apart); ours: as long as the
// table with the mods' rows.
std::vector<MechDfn*> g_dfns(kBuiltinMechs);
}  // namespace

MechDfn* mech_dfn(int32_t mech) {
  if (mech < 0 || mech >= mech_count() || mech == kNoMech) return nullptr;
  if (g_dfns.size() < static_cast<size_t>(mech_count())) g_dfns.resize(mech_count());
  if (!g_dfns[mech]) g_dfns[mech] = load_dfn(mech);
  // Ours: a mod's mech whose definition does not load (broken, its files
  // found at the mount) is said once, so its modder sees why the lab is empty.
  static std::vector<bool> said;
  if (!g_dfns[mech] && mech >= kFirstModMech) {
    if (said.size() <= static_cast<size_t>(mech)) said.resize(mech + 1);
    if (!said[mech]) std::printf("mw3: mech %s: dfn_%s.zrd did not load\n", mech_name(mech), mech_name(mech)), said[mech] = true;
  }
  return g_dfns[mech];
}

MechDfn*& mech_dfn_slot(int32_t mech) {
  if (g_dfns.size() <= static_cast<size_t>(mech)) g_dfns.resize(mech + 1);
  return g_dfns[mech];
}

void free_dfns_above(int32_t count) {
  for (size_t i = static_cast<size_t>(count); i < g_dfns.size(); ++i) delete g_dfns[i], g_dfns[i] = nullptr;
  if (g_dfns.size() > static_cast<size_t>(count)) g_dfns.resize(count);
}

// The loop of 0x004844b0.
void free_dfns() {
  for (MechDfn*& d : g_dfns) {
    delete d;
    d = nullptr;
  }
}

}  // namespace mech3
