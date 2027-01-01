#include "mech3/lab_weapon_data.h"

#include <map>
#include <memory>
#include <string>

#include "gamez/zreader/zreader.h"
#include "gamez/zweapon/zwep_init.h"
#include "mech3/mech_names.h"
#include "mech3/weapon.h"

namespace mech3 {
namespace {

using WeaponLabs = std::map<std::string, WeaponLab>;

WeaponLabs g_labs;  // of the last LabWeaponData

// Without a map there are no sounds, models and animations to look up.
class NoWeaponHooks {
 public:
  NoWeaponHooks() { zwep::init_hooks() = zwep::InitHooks{}; }
  ~NoWeaponHooks() { zwep::init_hooks() = saved_; }
  NoWeaponHooks(const NoWeaponHooks&) = delete;
  NoWeaponHooks& operator=(const NoWeaponHooks&) = delete;

 private:
  zwep::InitHooks saved_ = zwep::init_hooks();
};

WeaponLabs read_weapon_labs() {
  WeaponLabs labs;
  zrdr::Node* tree = zrdr::load("weapons.zrd");
  if (tree == nullptr) return labs;
  const NoWeaponHooks no_hooks;
  zrdr::Node* weapons = zrdr::find(tree, "BALLISTICS");
  // A list's first item is its size, itself included. Then a name and a body in turn.
  const int32_t size = weapons != nullptr && weapons->type == zrdr::List ? weapons->list[0].i : 0;
  for (int32_t i = 1; i + 1 < size; i += 2) {
    const char* name = weapons->list[i].s;
    // Found by name as zwep::init does it, so that a repeated name means the same here.
    zrdr::Node* body = zrdr::find(weapons, name);
    if (body == nullptr) continue;
    zwep::WeaponDef definition;
    definition.name = name;
    const WeaponType type(body, &definition);
    WeaponLab lab{};
    for (int32_t tech = 0; tech < 2; ++tech) {
      lab.weight[tech] = type.lab[tech].tons;
      lab.slots[tech] = type.lab[tech].slots;
    }
    lab.ammo_weight = type.tons_per_round;
    labs[name] = lab;
  }
  zrdr::free_node(tree);
  return labs;
}

const WeaponLab* find_weapon_lab(const char* name) {
  const auto found = name != nullptr ? g_labs.find(name) : g_labs.end();
  return found != g_labs.end() ? &found->second : nullptr;
}

}  // namespace

LabWeaponData::LabWeaponData() {
  const bool has_map = weapon_type(weapon_name(0)) != nullptr;
  if (has_map) return;
  g_labs = read_weapon_labs();
  is_used_ = !g_labs.empty();
  if (is_used_) set_weapon_lab(find_weapon_lab);
}

LabWeaponData::~LabWeaponData() {
  if (is_used_) set_weapon_lab(nullptr);
}

}  // namespace mech3
