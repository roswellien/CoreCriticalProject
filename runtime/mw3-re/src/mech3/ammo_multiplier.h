#pragma once
#include <cstdint>

// The launcher's ammo multiplier (#1446): in a campaign mission the player's
// and lancemates' mechs carry the setting times their rounds (0.5x, 1x, 1.5x,
// 2x, 3x), while the campaign's ammo stock stays in the original's rounds, so a
// bin and the stock convert between the two through the loaded bin's own pair
// (AmmoBin::loaded_unscaled / loaded_scaled). The setting is stored as a whole
// number of halves and every sum here is an integer one.
namespace mech3 {

struct WeaponManager;
struct Ams;
struct Mech;

// The launcher's text ("0.5", "1", "1.5", "2" or "3") stored; false, with the
// setting unchanged, for anything else, null included.
bool set_ammo_multiplier(const char* text);
// The stored setting in halves: 1 is 0.5x, 2 is 1x (the default), 3 is 1.5x,
// 4 is 2x, 6 is 3x.
int32_t ammo_multiplier_halves();
// Back to 1x (the tests).
void reset_ammo_multiplier();

// `rounds` at the setting, rounded up; at least 1 when rounds > 0, rounds <= 0
// unchanged, and 1x leaves rounds alone.
int32_t scaled_rounds(int32_t rounds);
// The original rounds `left` scaled rounds are worth when they go back to the
// campaign stock: left * loaded_unscaled / loaded_scaled, rounded down, never
// more than loaded_unscaled and never negative; loaded_scaled <= 0 (the bin was
// never scaled) returns `left`.
int32_t returned_rounds(int32_t left, int32_t loaded_unscaled, int32_t loaded_scaled);
// The original rounds the stock is charged to put `scaled_need` scaled rounds
// into a bin: scaled_need * loaded_unscaled / loaded_scaled, rounded up;
// loaded_scaled <= 0 charges `scaled_need` as it is, and scaled_need <= 0 is 0.
int32_t store_rounds_for(int32_t scaled_need, int32_t loaded_unscaled, int32_t loaded_scaled);
// The scaled rounds a bin gets for `store_rounds` original rounds:
// store_rounds * loaded_scaled / loaded_unscaled, rounded down; loaded_scaled
// <= 0 or loaded_unscaled <= 0 returns `store_rounds`.
int32_t scaled_rounds_from_store(int32_t store_rounds, int32_t loaded_unscaled,
                                 int32_t loaded_scaled);

// What a field base reload of a scaled bin takes from the campaign stock.
struct StoreReload {
  int32_t taken = 0;  // scaled rounds the bin gets
  int32_t cost = 0;   // original rounds the stock is charged, never more than it holds
};
// A scaled bin that needs `scaled_need` scaled rounds, reloaded from a stock
// holding `store_rounds` original ones. With enough stock the bin gets the
// whole need; with less it gets what the stock's rounds are worth, rounded
// down. Either way the stock is charged only for the rounds the bin gets
// (rounded up), so a round the bin could not use stays in the stock.
StoreReload reload_from_store(int32_t scaled_need, int32_t store_rounds, int32_t loaded_unscaled,
                              int32_t loaded_scaled);

// Scales every not-yet-scaled ammo bin of the manager, then the AMS's rounds;
// at 1x nothing happens. Each scaled bin's loaded_unscaled / loaded_scaled is
// set and its max follows the scaled amount. Returns the number of bins scaled.
int32_t apply_ammo_multiplier(WeaponManager& manager, Ams* ams);
// The same for a mech (its +0xd4 manager and +0x3f0 AMS), with one log line
// when anything was scaled. The AMS is scaled only when the mech carries one
// (equipment[0] > 0): every mech is built with an Ams object holding 100 rounds.
int32_t apply_ammo_multiplier(Mech& mech);

}  // namespace mech3
