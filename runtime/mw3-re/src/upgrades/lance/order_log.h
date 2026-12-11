#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Ours (2026-11-29; a play report on c4m1: F10 refused, and the log could not say why): each lance order in the
// game's log, the lancemate it went to, the order, and whether he took it or why not. The original answers a refusal
// with disregard_order alone; nothing in play changes. The game's BrainHooks call it (app_mission.cpp); the probes'
// do not.
namespace mech3::ai {
class Brain;
struct Contact;
}  // namespace mech3::ai

namespace upgrades {

// The dispatcher's order number (0x00469940; 0..12 but 2) as the keys name it: F6 attack my target, F7 defend my
// target, F8 follow me, F9 hold position, F10 repair in MFB.
const char* lance_order_name(int32_t order);

// Why the lancemate's brain (0x004ea000..0x004ea230) refused, read after it answered, nothing changed: no target, the
// target on the wrong side, no field base up or none in the mission, the bases busy or not called, no point.
std::string lance_order_refused_why(mech3::ai::Brain& b, int32_t order, mech3::ai::Contact* c);

// "lance order: <name>: <order> (<n>): taken" or "...: refused: <why>" ("lance order: <order> (<n>): no one heard it:
// <why>" when it reached no lancemate), printed as "mw3: ..." and kept (the tests read it).
void lance_order_answered(mech3::ai::Brain& b, int32_t order, mech3::ai::Contact* c, int32_t answer);
void lance_order_unheard(int32_t order, const char* why);
std::vector<std::string>& lance_order_lines();

}  // namespace upgrades
