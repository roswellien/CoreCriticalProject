#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mech3/ammo_multiplier.h"
#include "mech3/mech.h"         // only apply_ammo_multiplier(Mech&) reads the Mech layout
#include "mech3/mech_names.h"   // weapon_uses_ammo
#include "mech3/weapon.h"       // WeaponManager, AmmoBin, Weapon, Ams

namespace mech3 {

namespace {
// The setting in halves: 1 (0.5x), 2 (1x, the default), 3 (1.5x), 4 (2x), 6 (3x).
int32_t g_ammo_multiplier_halves = 2;

// The setting's text for the log line.
const char* halves_text(int32_t halves) {
  switch (halves) {
    case 1: return "0.5";
    case 3: return "1.5";
    case 4: return "2";
    case 6: return "3";
    default: return "1";
  }
}
}  // namespace

bool set_ammo_multiplier(const char* text) {
  if (!text) return false;
  int32_t halves;
  if (std::strcmp(text, "0.5") == 0) halves = 1;
  else if (std::strcmp(text, "1") == 0) halves = 2;
  else if (std::strcmp(text, "1.5") == 0) halves = 3;
  else if (std::strcmp(text, "2") == 0) halves = 4;
  else if (std::strcmp(text, "3") == 0) halves = 6;
  else return false;
  g_ammo_multiplier_halves = halves;
  return true;
}

int32_t ammo_multiplier_halves() { return g_ammo_multiplier_halves; }

void reset_ammo_multiplier() { g_ammo_multiplier_halves = 2; }

int32_t scaled_rounds(int32_t rounds) {
  if (rounds <= 0) return rounds;
  const int32_t halves = g_ammo_multiplier_halves;
  if (halves == 2) return rounds;  // 1x: the original's rounds
  // rounds * halves / 2 rounded up (the +1 floors the odd halves up); the
  // 64-bit product keeps a big bin's sum exact.
  const int64_t product = static_cast<int64_t>(rounds) * halves;
  return static_cast<int32_t>((product + 1) / 2);
}

int32_t returned_rounds(int32_t left, int32_t loaded_unscaled, int32_t loaded_scaled) {
  if (loaded_scaled <= 0) return left;  // the bin was never scaled: these are original rounds
  if (left <= 0) return 0;
  // left * loaded_unscaled / loaded_scaled, rounded down: the stock keeps the
  // remainder of a part-used scaled bin, and never gets back more than loaded.
  const int64_t worth = static_cast<int64_t>(left) * loaded_unscaled / loaded_scaled;
  if (worth <= 0) return 0;  // never negative
  if (worth >= loaded_unscaled) return loaded_unscaled;  // never more than loaded
  return static_cast<int32_t>(worth);
}

int32_t store_rounds_for(int32_t scaled_need, int32_t loaded_unscaled, int32_t loaded_scaled) {
  if (scaled_need <= 0) return 0;
  if (loaded_scaled <= 0) return scaled_need;  // never scaled: scaled rounds are original ones
  // scaled_need * loaded_unscaled / loaded_scaled, rounded up: the stock pays
  // for a whole original round even when the scaled one rounds down.
  const int64_t product = static_cast<int64_t>(scaled_need) * loaded_unscaled;
  return static_cast<int32_t>((product + loaded_scaled - 1) / loaded_scaled);
}

int32_t scaled_rounds_from_store(int32_t store_rounds, int32_t loaded_unscaled,
                                 int32_t loaded_scaled) {
  if (loaded_scaled <= 0 || loaded_unscaled <= 0) return store_rounds;
  // store_rounds * loaded_scaled / loaded_unscaled, rounded down.
  const int64_t product = static_cast<int64_t>(store_rounds) * loaded_scaled;
  return static_cast<int32_t>(product / loaded_unscaled);
}

StoreReload reload_from_store(int32_t scaled_need, int32_t store_rounds, int32_t loaded_unscaled,
                              int32_t loaded_scaled) {
  StoreReload reload;
  if (scaled_need <= 0 || store_rounds <= 0) return reload;
  const int32_t full_cost = store_rounds_for(scaled_need, loaded_unscaled, loaded_scaled);
  if (store_rounds >= full_cost) {
    reload.taken = scaled_need;
    reload.cost = full_cost;
    return reload;
  }
  // Not enough for the whole need: the bin gets what the stock's rounds are
  // worth, and the stock pays for exactly those. Charging the whole stock
  // instead would lose the rounds that rounding down left unused (at 0.5x one
  // stock round buys no scaled round at all).
  const int32_t worth_scaled = scaled_rounds_from_store(store_rounds, loaded_unscaled, loaded_scaled);
  reload.taken = scaled_need < worth_scaled ? scaled_need : worth_scaled;
  reload.cost = store_rounds_for(reload.taken, loaded_unscaled, loaded_scaled);
  if (reload.cost > store_rounds) reload.cost = store_rounds;  // rounding cannot overdraw
  return reload;
}

int32_t apply_ammo_multiplier(WeaponManager& manager, Ams* ams) {
  const int32_t halves = g_ammo_multiplier_halves;
  if (halves == 2) return 0;  // 1x: the original's rounds, nothing to do
  int32_t scaled_bins = 0;
  for (uint32_t i = 0; i < manager.count; ++i) {
    Weapon* w = manager.weapons[i];
    if (!w || !weapon_uses_ammo(w->index) || w->is_beam()) continue;
    AmmoBin* bin = w->bin;
    // Weapons of one type share a bin, so loaded_scaled == 0 is the "not
    // scaled yet" test: each bin is scaled once however many weapons hold it.
    if (!bin || bin->infinite || bin->amount <= 0 || bin->loaded_scaled != 0) continue;
    bin->loaded_unscaled = bin->amount;
    const int32_t scaled = scaled_rounds(bin->amount);
    bin->set_amount(scaled);
    bin->loaded_scaled = scaled;
    // set_amount only raises max, so below 1x the old max would stand over the
    // scaled amount; lower it by hand so max == amount and the HUD gauge and
    // the field base reload treat the scaled amount as a full bin. The
    // manager's ammo_value_inv (1 over the largest ammo_value it has had, the
    // gauge's normaliser) must follow the new max: set_amount's own formula
    // when it raises max, applied with the negative delta.
    if (bin->max > scaled) {
      if (WeaponManager* m = bin->manager) {
        float most = m->ammo_value_inv;
        if (most != 0.0f) most = 1.0f / most;
        most = most + static_cast<float>(scaled - bin->max) * bin->damage;
        m->ammo_value_inv = most <= 0.0f ? 0.0f : 1.0f / most;
      }
      bin->max = scaled;
    }
    ++scaled_bins;
  }
  if (ams && ams->rounds > 0 && !ams->rounds_scaled) {
    ams->rounds = scaled_rounds(ams->rounds);
    ams->rounds_scaled = true;
  }
  return scaled_bins;
}

int32_t apply_ammo_multiplier(Mech& mech) {
  WeaponManager* manager = static_cast<WeaponManager*>(mech.ammo);
  if (!manager) return 0;
  // Every mech is built with an Ams object holding 100 rounds; only a loadout
  // with an AMS item (equipment[0]) really has those rounds to scale.
  Ams* carried_ams = mech.equipment[0] > 0 ? mech.ams : nullptr;
  const bool ams_was_scaled = carried_ams && carried_ams->rounds_scaled;
  const int32_t bins = apply_ammo_multiplier(*manager, carried_ams);
  const bool ams_scaled = carried_ams && carried_ams->rounds_scaled && !ams_was_scaled;
  if (bins > 0 || ams_scaled) {
    const char* text = halves_text(g_ammo_multiplier_halves);
    std::printf("mw3: ammo multiplier %sx: %d bins\n", text, bins);
  }
  return bins;
}

}  // namespace mech3
