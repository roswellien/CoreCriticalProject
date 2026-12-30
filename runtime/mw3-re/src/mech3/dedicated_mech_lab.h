#pragma once
#include <string>

#include "gamez/znetwork/dedicated_loadout.h"

// Ours (#1151): the mech that this pilot brings to a dedicated server's rounds. It is
// the one of the pilot's own multiplayer game, chosen in the MechLab as before a
// player-hosted game, but within the server's rules. The server checks it again.
//
// The lab stays open while the server's start timer runs. When a round begins, it closes
// by itself, and the pilot has the mech that was last accepted.
namespace mech3 {

struct Config;
class MultiplayerGame;

// Before joining a server: tells it which mech this pilot wants to have.
void offer_dedicated_mech();

// Called each frame in the lobby. Once the server has told its rules, a mech that they
// do not allow is replaced, and the server is told.
void keep_dedicated_mech_allowed(MultiplayerGame& game);
// Why that happened, for the pilot. Empty if it did not.
std::string dedicated_replacement_text();
// For example "Your mech: Mad Cat Prime".
std::string dedicated_mech_text(const MultiplayerGame& game);

// ---- the MechLab ----

// The server's rules are known and no round is running.
bool can_open_dedicated_lab();
// Call these two before the lab opens, and when the lobby is back.
void begin_dedicated_lab(MultiplayerGame& game, const znet::DedicatedMechRules& rules);
void end_dedicated_lab(MultiplayerGame& game);
bool dedicated_lab_is_open();

// Whether the lab lists this variant.
bool dedicated_lab_offers(const Config& variant);
// ACCEPT was pressed. Returns why the mech cannot be accepted, empty if it is.
std::string accept_in_dedicated_lab();
// The lobby is needed: a round begins, or the connection is gone.
bool dedicated_lab_must_close();
// The time until the round, over the lab's own screen.
void draw_dedicated_lab_start(float seconds_passed);

}  // namespace mech3
