#pragma once
#include <string>

// Ours (BT-47), for the tests: the game's state as text, to compare runs drawn at different frame rates under the
// fixed clock (`mw3 --step-state N`, docs/fixed-clock.md).
namespace fclock {

// The steps run, the mission clock, the game's random seed, then each mech on zEntity's list: its node's matrix,
// velocity, heat, jet fuel, coolant, throttle, the torso's yaw and pitch, the pointer's place, every part's armour and structure and every weapon's reload, the
// floats as hex bits. The last line is an FNV-1a hash of the rest.
std::string state_digest(float mission_clock);  // the Core state's +0x14

// The fight's measure (BT-48, docs/fixed-clock.md, The AI): sampled at each game update (a step under the clock, a
// frame without it), at the mission clock `t`. Every mech on zEntity's list: its path, its weapons' fire (a reload
// that rises), the hits it takes (its parts' armour and structure falling) and its death (its dead time set).
void fight_sample(float t);
// The totals so far, split between the player and the AI's mechs, as one line.
std::string fight_report(float t);
bool fight_player_dead();

}  // namespace fclock
