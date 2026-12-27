#include "upgrades/clock/clock_check.h"

#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <map>

#include "crt/msvc_rand.h"
#include <vector>

#include "mech3/app_mech.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/weapon.h"
#include "upgrades/clock/fixed_clock.h"

// sensors.h and app_sensors.h name zgame's Handle in mech3, which mech.h names otherwise.
namespace mech3 {
void* chain_object(uint32_t h);
namespace ai {
std::vector<uint32_t>& entity_list();
}  // namespace ai
}  // namespace mech3

namespace fclock {

namespace {
void put(std::string& out, float f) {
  uint32_t b;
  std::memcpy(&b, &f, 4);
  char s[12];
  std::snprintf(s, sizeof s, " %08x", b);
  out += s;
}
}  // namespace

std::string state_digest(float mission_clock) {
  std::string out;
  char line[96];
  std::snprintf(line, sizeof line, "steps %llu seed %08x clock", static_cast<unsigned long long>(state().steps),
                crt::rand_state());
  out += line;
  put(out, mission_clock);
  out += '\n';
  int k = 0;
  for (const uint32_t e : mech3::ai::entity_list()) {
    auto* m = static_cast<mech3::Mech*>(mech3::chain_object(e));
    if (!m || !mech3::entity_is_mech(m)) continue;
    std::snprintf(line, sizeof line, "mech %d:", k++);
    out += line;
    if (m->transform)
      for (int i = 0; i < 12; ++i) put(out, m->transform[i]);
    put(out, m->velocity.x), put(out, m->velocity.y), put(out, m->velocity.z);
    put(out, m->heat), put(out, m->jet_fuel), put(out, m->coolant);
    if (m->controls) put(out, m->controls->throttle), put(out, m->controls->throttle_target);
    if (m->torso) put(out, m->torso->yaw), put(out, m->torso->pitch);
    if (const float* l = m->controls ? m->controls->look_position() : nullptr) put(out, l[0]), put(out, l[1]);
    out += " parts";
    for (const mech3::MechPart* p : m->parts) put(out, p->armor), put(out, p->internal);
    out += " reload";
    if (const auto* w = static_cast<const mech3::WeaponManager*>(m->ammo))
      for (uint32_t i = 0; i < w->count && i < 16; ++i)
        if (w->weapons[i]) put(out, w->weapons[i]->reload);
    out += '\n';
  }
  uint64_t h = 1469598103934665603ull;
  for (const char c : out) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  std::snprintf(line, sizeof line, "hash %016llx\n", static_cast<unsigned long long>(h));
  return out + line;
}

namespace {
struct Track {
  bool seen = false, dead = false;
  float at[3] = {}, hp = 0, dead_time = 0;
  double path = 0;
  std::vector<float> reload;
};
struct Fight {
  std::map<const mech3::Mech*, Track> mechs;
  float first_ai_shot = -1, first_player_hit = -1;
  int ai_shots = 0, player_shots = 0, player_hits = 0, ai_hits = 0;
  double player_damage = 0, ai_damage = 0;
  bool player_dead = false;
  int ai_dead = 0;
} g_fight;
}  // namespace

void fight_sample(float t) {
  const void* player = mech3::mech_mission_player();
  for (const uint32_t e : mech3::ai::entity_list()) {
    auto* m = static_cast<mech3::Mech*>(mech3::chain_object(e));
    if (!m || !mech3::entity_is_mech(m) || !m->transform) continue;
    const bool me = m == player;
    Track& k = g_fight.mechs[m];
    float hp = 0;
    for (const mech3::MechPart* p : m->parts) hp += p->armor + p->internal;
    std::vector<float> reload;
    if (const auto* w = static_cast<const mech3::WeaponManager*>(m->ammo))
      for (uint32_t i = 0; i < w->count && i < 16; ++i) reload.push_back(w->weapons[i] ? w->weapons[i]->reload : 0.0f);
    const float* at = m->transform + 9;
    if (k.seen) {
      k.path += std::sqrt(double(at[0] - k.at[0]) * (at[0] - k.at[0]) + double(at[1] - k.at[1]) * (at[1] - k.at[1]) +
                          double(at[2] - k.at[2]) * (at[2] - k.at[2]));
      if (hp < k.hp) {
        (me ? g_fight.player_hits : g_fight.ai_hits) += 1;
        (me ? g_fight.player_damage : g_fight.ai_damage) += k.hp - hp;
        if (me && g_fight.first_player_hit < 0) g_fight.first_player_hit = t;
      }
      for (size_t i = 0; i < reload.size() && i < k.reload.size(); ++i)
        if (reload[i] > k.reload[i]) {
          (me ? g_fight.player_shots : g_fight.ai_shots) += 1;
          if (!me && g_fight.first_ai_shot < 0) g_fight.first_ai_shot = t;
        }
      if (!k.dead && m->dead_time != k.dead_time) {
        k.dead = true;
        if (me) g_fight.player_dead = true;
        else ++g_fight.ai_dead;
      }
    } else {
      k.seen = true, k.dead_time = m->dead_time;
    }
    std::memcpy(k.at, at, sizeof k.at);
    k.hp = hp, k.reload = std::move(reload);
  }
}

bool fight_player_dead() { return g_fight.player_dead; }

std::string fight_report(float t) {
  const Fight& f = g_fight;
  const void* player = mech3::mech_mission_player();
  double ai_path = 0, player_path = 0;
  int ai = 0;
  for (const auto& [m, k] : f.mechs) {
    if (m == player) player_path = k.path;
    else ai_path += k.path, ++ai;
  }
  char line[512];
  std::snprintf(line, sizeof line,
                "fight after %.1f s: first AI shot at %.2f s, AI shots %d, hits on the player %d (damage %.1f, the first "
                "at %.2f s), player shots %d, hits on the AI %d (damage %.1f), dead: the player %s, AI mechs %d of %d; "
                "paths: the AI's %.0f m, the player's %.0f m\n",
                t, f.first_ai_shot, f.ai_shots, f.player_hits, f.player_damage, f.first_player_hit, f.player_shots,
                f.ai_hits, f.ai_damage, f.player_dead ? "yes" : "no", f.ai_dead, ai, ai_path, player_path);
  return line;
}

}  // namespace fclock
