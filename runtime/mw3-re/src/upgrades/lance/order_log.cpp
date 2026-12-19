#include "upgrades/lance/order_log.h"

#include <cstdio>

#include "mech3/zai_brain.h"
#include "mech3/zai_target.h"
#include "upgrades/lance/repair_wait.h"

namespace upgrades {

namespace ai = mech3::ai;

std::vector<std::string>& lance_order_lines() {
  static std::vector<std::string> lines;
  return lines;
}

const char* lance_order_name(int32_t order) {
  switch (order) {
    case 0: case 8: return "follow me";
    case 1: return "hold position";
    case 3: case 10: return "attack my target";
    case 4: case 11: return "defend my target";
    case 5: return "go to my target";
    case 7: case 12: return "repair in MFB";
    case 9: return "stop";
    default: return "an order that does nothing";  // 6 (0x0058b380), or none the dispatcher gives
  }
}

namespace {

void keep(const std::string& line) {
  std::printf("mw3: %s\n", line.c_str());
  lance_order_lines().push_back(line);
}

// attack_target's (0x004ea450): the contact's vehicle, its net.
const char* follow_why(ai::Contact* c) {
  ai::BrainHooks& h = ai::brain_hooks();
  const zgame::Handle e = c ? h.contact_entity(c) : 0;
  if (!e) return "no target";
  if (!h.vehicle_net(e)) return "the target is not one to follow";
  return nullptr;
}

}  // namespace

std::string lance_order_refused_why(ai::Brain& b, int32_t order, ai::Contact* c) {
  ai::BrainHooks& h = ai::brain_hooks();
  const zgame::Handle v = b.controls ? b.controls->vehicle() : 0;
  const char* why = nullptr;
  switch (order) {
    case 0: case 5: case 8: why = follow_why(c); break;
    case 3: case 4: case 10: case 11: {  // ally_of's (0x004ea390 / 0x004ea3f0)
      const zgame::Handle e = c ? h.contact_entity(c) : 0;
      const ai::AiTarget* mine = h.targetable(v);
      const ai::AiTarget* theirs = e ? h.targetable(e) : nullptr;
      if (!mine || !theirs) why = "no target";
      else if ((mine->allies & theirs->team) != 0) why = order == 3 || order == 10 ? "the target is an ally" : follow_why(c);
      else why = order == 4 || order == 11 ? "the target is not an ally" : follow_why(c);
      break;
    }
    case 1: why = h.formation_net() ? nullptr : "no formation to take"; break;
    case 6: why = "the order does nothing (as in the original)"; break;
    case 7: case 12:  // refit_order's (0x004ea260) tests in its order
      if (h.bases_alive() <= 0) why = h.has_mcb() ? "no field base is up" : "no field bases in this mission";
      else if (const char* d = h.mfb_refused(v)) why = d;
      else why = "no field base point";
      break;
    default: break;
  }
  return why ? why : "the lancemate's own reasons";
}

void lance_order_answered(ai::Brain& b, int32_t order, ai::Contact* c, int32_t answer) {
  ai::Pilot made;
  const zgame::Handle v = b.controls ? b.controls->vehicle() : 0;
  if (!b.params.pilot || !*b.params.pilot) ai::brain_hooks().pilot_of(v, &made);
  std::string line = "lance order: " + repair_wait_name(b.params.pilot, made.name) + ": " + lance_order_name(order) + " (" +
                     std::to_string(order) + "): ";
  line += answer ? std::string("taken") : "refused: " + lance_order_refused_why(b, order, c);
  keep(line);
}

void lance_order_unheard(int32_t order, const char* why) {
  keep(std::string("lance order: ") + lance_order_name(order) + " (" + std::to_string(order) + "): no one heard it: " +
       (why ? why : "no lancemate"));
}

}  // namespace upgrades
