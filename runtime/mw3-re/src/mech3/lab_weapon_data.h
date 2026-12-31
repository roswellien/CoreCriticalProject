#pragma once

// Ours (#1151): the weights, slots and ammunition of the weapons, for a MechLab that is
// open while no map is loaded.
//
// They come with a map. From a multiplayer lobby the lab opens without one, because the
// game has no world of its own for the lab (docs/interp.md, lab.gs). Then every weapon
// weighs nothing, and nobody can tell whether a mech is too heavy.
namespace mech3 {

// While it exists, weapon_weight(), weapon_slots() and ammo_weight() have the real numbers.
// It does nothing while a map is loaded. No map may be loaded or left meanwhile, and there
// may be only one at a time.
class LabWeaponData {
 public:
  LabWeaponData();
  ~LabWeaponData();
  LabWeaponData(const LabWeaponData&) = delete;
  LabWeaponData& operator=(const LabWeaponData&) = delete;

 private:
  bool is_used_ = false;
};

}  // namespace mech3
