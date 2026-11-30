#pragma once
#include <string>
#include <vector>

#include "gamez/zgame/unported.h"

// Ours (Small fixes): a lancemate held on his walk to the field base point says why, once. The exe keeps his
// carrot 30 m behind a mech standing on the point (0x004ce860), so he waits there silently until it clears
// (docs/vehicles.md, The AI at the dock).
namespace upgrades {

struct RepairWait {
  float held = 0;        // seconds without 2 m of progress
  float mark[3] = {};    // where he was when the count started
  bool said = false;     // once per repair order
};

// Each frame of the repair state's walk to the dock (phases 3-5): after 5 s held with the player within 30 m
// of the point, "<name>: waiting for the field base point to clear" on the HUD's message line.
// Every line said this run, in order (the tests read it).
// `pilot` is the brain's pilot (AiParams +0xd4, localized), the name the debriefing card shows.
std::vector<std::string>& repair_wait_said();
void repair_wait_frame(RepairWait& w, zgame::Handle v, const char* pilot, const float pos[3], const float dock[3], float dt);
// The name said: the shown pilot name; without one the mech's object name with its underscores as spaces and
// each word capitalized (epona_rhi: Epona Rhi), else "Lancemate".
std::string repair_wait_name(const char* pilot, const char* object);

}  // namespace upgrades
