#include "upgrades/lance/repair_wait.h"

#include <cmath>
#include <cstdio>

#include "gamez/zutil/zfix.h"
#include "mech3/zai_brain.h"
#include "mech3/zai_steps.h"

namespace upgrades {

std::vector<std::string>& repair_wait_said() {
  static std::vector<std::string> said;
  return said;
}

void repair_wait_frame(RepairWait& w, zgame::Handle v, const float pos[3], const float dock[3], float dt) {
  if (!zfix::options().small_fixes || w.said || !dock) return;
  const float mx = pos[0] - w.mark[0], mz = pos[2] - w.mark[2];
  if (w.held == 0 || mx * mx + mz * mz > 4.0f) {  // moving: the count starts again from here
    w.mark[0] = pos[0], w.mark[1] = pos[1], w.mark[2] = pos[2];
    w.held = dt > 0 ? dt : 1e-6f;
    return;
  }
  w.held += dt;
  if (w.held < 5.0f) return;
  mech3::ai::BrainHooks& h = mech3::ai::brain_hooks();
  const zgame::Handle me = h.player_vehicle();
  if (!me) return;
  float p[3];
  h.position(me, p);
  const float dx = p[0] - dock[0], dz = p[2] - dock[2];
  if (dx * dx + dz * dz > 30.0f * 30.0f) return;
  mech3::ai::Pilot pilot;
  h.pilot_of(v, &pilot);
  std::string name = pilot.name ? pilot.name : "Lancemate";  // the mech's name, Alan_Mattila
  for (char& c : name)
    if (c == '_') c = ' ';
  char line[128];
  std::snprintf(line, sizeof line, "%s: waiting for the field base point to clear", name.c_str());
  h.hud_line(line);
  repair_wait_said().emplace_back(line);
  w.said = true;
}

}  // namespace upgrades
