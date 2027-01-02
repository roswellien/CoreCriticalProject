// The launcher's ammo multiplier (#1446, mech3/ammo_multiplier.h): the setting
// as a whole number of halves, the rounding of the stock conversions, and the
// scaling of a manager's bins and an AMS's rounds. The weapons are hand-built
// the way test_fixes.cpp builds one on a manager (a def carrying its WeaponType),
// so no game files are needed.
#include <cmath>
#include <cstdint>
#include <memory>

#include "check.h"
#include "gamez/zweapon/zwep_init.h"
#include "mech3/ammo_multiplier.h"
#include "mech3/mech.h"
#include "mech3/mech_names.h"
#include "mech3/weapon.h"

namespace {
// A manager with hand-built weapons on it. The weapon calls are cleared while
// the fixture stands (a hand-built weapon needs none) and put back after, the
// way test_salvage_chance.cpp's Rules keeps the salvage rules. Index 0 is the
// AC2, which uses ammo (mech_names.cpp's table); no game files are read.
struct ManagerFixture {
  mech3::WeaponCalls saved_calls = mech3::weapon_calls();
  mech3::WeaponType type;
  zwep::WeaponDef def;
  std::unique_ptr<mech3::WeaponManager> manager;
  ManagerFixture() {
    mech3::weapon_calls() = mech3::WeaponCalls{};
    type.fire_time = 2.0f;  // a beam's charge is fire_time * period rounds
    def.type = &type;       // the Weapon constructor's shot_rating reads def->type
    def.damage = 1.0f;
    def.period = 1.0f;
    manager.reset(new mech3::WeaponManager(nullptr));
  }
  ~ManagerFixture() { mech3::weapon_calls() = saved_calls; }
  mech3::Weapon* add_weapon(int32_t index) {
    auto* w = new mech3::Weapon(&def, nullptr, manager.get(), false);
    w->index = index;
    manager->weapons[manager->count++] = w;
    return w;
  }
  mech3::BeamWeapon* add_beam(int32_t index) {
    def.flags |= zwep::kBeam;
    auto* w = new mech3::BeamWeapon(&def, nullptr, manager.get());
    def.flags = def.flags & ~zwep::kBeam;
    w->index = index;
    manager->weapons[manager->count++] = w;
    return w;
  }
};
}  // namespace

TEST(ammo_multiplier_setting_texts) {
  const struct {
    const char* text;
    int32_t halves;
  } accepted[] = {{"0.5", 1}, {"1", 2}, {"1.5", 3}, {"2", 4}, {"3", 6}};
  for (const auto& c : accepted) {
    EXPECT(mech3::set_ammo_multiplier(c.text));
    EXPECT(mech3::ammo_multiplier_halves() == c.halves);
  }
  // Anything else is refused and leaves the setting alone.
  const char* const rejected[] = {"4", "abc", "", "2.0", " 2", nullptr};
  for (const char* bad : rejected) {
    EXPECT(mech3::set_ammo_multiplier("3"));
    EXPECT(!mech3::set_ammo_multiplier(bad));
    EXPECT(mech3::ammo_multiplier_halves() == 6);
  }
  mech3::reset_ammo_multiplier();
  EXPECT(mech3::ammo_multiplier_halves() == 2);
}

TEST(ammo_multiplier_scaled_rounds_table) {
  const struct {
    const char* text;
    int32_t rounds;
    int32_t want;
  } cases[] = {
      {"0.5", 200, 100}, {"0.5", 15, 8}, {"0.5", 1, 1}, {"0.5", 0, 0}, {"1", 15, 15},
      {"1.5", 200, 300}, {"1.5", 1, 2}, {"1.5", 15, 23}, {"2", 120, 240},
      {"3", 1, 3},       {"3", 100, 300},
  };
  for (const auto& c : cases) {
    EXPECT(mech3::set_ammo_multiplier(c.text));
    EXPECT(mech3::scaled_rounds(c.rounds) == c.want);
  }
  for (const char* text : {"0.5", "1", "1.5", "2", "3"}) {  // rounds <= 0 pass through
    EXPECT(mech3::set_ammo_multiplier(text));
    EXPECT(mech3::scaled_rounds(0) == 0 && mech3::scaled_rounds(-7) == -7);
  }
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_returned_rounds_table) {
  // A full bin gives back exactly what was loaded, at every setting.
  EXPECT(mech3::returned_rounds(8, 15, 8) == 15);    // 15 rounds loaded at 0.5x
  EXPECT(mech3::returned_rounds(23, 15, 23) == 15);  // 15 rounds loaded at 1.5x
  // A part-used bin rounds down, never more than loaded, and an unscaled bin
  // (loaded_scaled 0) passes its rounds through.
  EXPECT(mech3::returned_rounds(150, 100, 300) == 50);
  EXPECT(mech3::returned_rounds(1, 15, 23) == 0);
  EXPECT(mech3::returned_rounds(400, 100, 300) == 100);
  EXPECT(mech3::returned_rounds(37, 0, 0) == 37);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_store_rounds_table) {
  EXPECT(mech3::store_rounds_for(300, 100, 300) == 100);
  EXPECT(mech3::store_rounds_for(1, 100, 300) == 1);
  EXPECT(mech3::store_rounds_for(1, 200, 100) == 2);
  EXPECT(mech3::store_rounds_for(0, 100, 300) == 0);
  EXPECT(mech3::store_rounds_for(7, 0, 0) == 7);
  EXPECT(mech3::scaled_rounds_from_store(10, 100, 300) == 30);
  EXPECT(mech3::scaled_rounds_from_store(3, 200, 100) == 1);
  EXPECT(mech3::scaled_rounds_from_store(7, 0, 0) == 7);
  mech3::reset_ammo_multiplier();
}

// A field base reload of a scaled bin: the stock is charged only for the
// rounds the bin gets. Arguments: need, stock, loaded_unscaled, loaded_scaled.
TEST(ammo_multiplier_reload_from_store_table) {
  auto reload = mech3::reload_from_store(200, 500, 100, 200);  // 2x, enough stock
  EXPECT(reload.taken == 200 && reload.cost == 100);
  reload = mech3::reload_from_store(4, 500, 10, 30);  // 3x: 4 rounds cost 2 (rounded up)
  EXPECT(reload.taken == 4 && reload.cost == 2);
  reload = mech3::reload_from_store(200, 30, 100, 200);  // 2x, short stock: all 30 buy 60
  EXPECT(reload.taken == 60 && reload.cost == 30);
  // 0.5x: one stock round buys no scaled round, so it stays in the stock.
  reload = mech3::reload_from_store(1, 1, 200, 100);
  EXPECT(reload.taken == 0 && reload.cost == 0);
  // 0.5x, bin 3 -> 2: two stock rounds buy one scaled round and cost 2.
  reload = mech3::reload_from_store(2, 2, 3, 2);
  EXPECT(reload.taken == 1 && reload.cost == 2);
  // 1.5x, bin 1 -> 2, short by the round-up: nothing is lost.
  reload = mech3::reload_from_store(2, 0, 1, 2);
  EXPECT(reload.taken == 0 && reload.cost == 0);
  reload = mech3::reload_from_store(0, 50, 100, 200);  // a full bin needs nothing
  EXPECT(reload.taken == 0 && reload.cost == 0);
}

TEST(ammo_multiplier_scales_a_shared_bin_once) {
  ManagerFixture f;
  EXPECT(mech3::weapon_uses_ammo(0));  // the fixture's weapon index uses ammo
  mech3::Weapon* a = f.add_weapon(0);
  mech3::Weapon* b = f.add_weapon(0);  // same def: shares a's bin
  EXPECT(a->bin == b->bin && a->bin->refs == 2);
  a->bin->set_amount(120);
  EXPECT(mech3::set_ammo_multiplier("2"));
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, nullptr) == 1);  // one bin, two weapons
  EXPECT(a->bin->amount == 240 && a->bin->max == 240);
  EXPECT(a->bin->loaded_unscaled == 120 && a->bin->loaded_scaled == 240);
  // The second call finds the bin already scaled (loaded_scaled != 0).
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, nullptr) == 0);
  EXPECT(a->bin->amount == 240 && a->bin->max == 240);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_below_1x_makes_the_scaled_amount_the_full_bin) {
  ManagerFixture f;
  mech3::Weapon* a = f.add_weapon(0);
  a->bin->set_amount(200);
  EXPECT(mech3::set_ammo_multiplier("0.5"));
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, nullptr) == 1);
  // set_amount only raises max, so the old max is lowered by hand and the
  // manager's ammo_value_inv follows the new max (the same formula, negative delta).
  EXPECT(a->bin->amount == 100 && a->bin->max == 100);
  EXPECT(a->bin->loaded_unscaled == 200 && a->bin->loaded_scaled == 100);
  EXPECT(f.manager->ammo_value == 100.0f);
  EXPECT(std::fabs(f.manager->ammo_value_inv - 0.01f) < 1e-6f);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_leaves_infinite_and_beam_bins_alone) {
  ManagerFixture f;
  mech3::Weapon* a = f.add_weapon(0);
  a->bin->set_amount(120);
  a->bin->infinite = true;
  mech3::BeamWeapon* beam = f.add_beam(0);  // an ammo index: only is_beam() saves it
  EXPECT(beam->is_beam() && beam->bin && beam->bin->amount == 2);
  EXPECT(mech3::set_ammo_multiplier("2"));
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, nullptr) == 0);
  EXPECT(a->bin->amount == 120 && a->bin->loaded_scaled == 0);
  EXPECT(beam->bin->amount == 2 && beam->bin->loaded_scaled == 0);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_at_1x_changes_nothing) {
  ManagerFixture f;
  mech3::Weapon* a = f.add_weapon(0);
  a->bin->set_amount(120);
  mech3::Ams ams(150.0f, 0.6f, 100);
  EXPECT(mech3::set_ammo_multiplier("1"));
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, &ams) == 0);
  EXPECT(a->bin->amount == 120 && a->bin->max == 120 && a->bin->loaded_scaled == 0);
  EXPECT(ams.rounds == 100 && !ams.rounds_scaled);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_scales_the_ams_once) {
  ManagerFixture f;
  mech3::Ams ams(150.0f, 0.6f, 100);
  EXPECT(mech3::set_ammo_multiplier("1.5"));
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, &ams) == 0);  // no bins; the AMS still scales
  EXPECT(ams.rounds == 150 && ams.rounds_scaled);
  EXPECT(mech3::apply_ammo_multiplier(*f.manager, &ams) == 0);
  EXPECT(ams.rounds == 150);
  mech3::reset_ammo_multiplier();
}

TEST(ammo_multiplier_on_a_mech) {
  ManagerFixture f;
  mech3::Weapon* a = f.add_weapon(0);
  a->bin->set_amount(120);
  mech3::Ams ams(150.0f, 0.6f, 100);
  mech3::Mech mech{};
  mech.ammo = f.manager.get();  // the vehicle's +0xd4
  mech.ams = &ams;               // +0x3f0
  mech.equipment[0] = 1;         // the loadout carries one AMS
  EXPECT(mech3::set_ammo_multiplier("2"));
  EXPECT(mech3::apply_ammo_multiplier(mech) == 1);  // logs "mw3: ammo multiplier 2x: 1 bins"
  EXPECT(a->bin->amount == 240 && ams.rounds == 200 && ams.rounds_scaled);
  // A mech without an AMS item still has the Ams object every mech is built
  // with; its 100 rounds are not real and stay unscaled.
  ManagerFixture g;
  mech3::Ams unused_ams(150.0f, 0.6f, 100);
  mech3::Mech no_ams{};
  no_ams.ammo = g.manager.get();
  no_ams.ams = &unused_ams;
  EXPECT(mech3::apply_ammo_multiplier(no_ams) == 0);
  EXPECT(unused_ams.rounds == 100 && !unused_ams.rounds_scaled);
  mech3::Mech bare{};  // no manager: nothing to scale
  EXPECT(mech3::apply_ammo_multiplier(bare) == 0);
  mech3::reset_ammo_multiplier();
}
