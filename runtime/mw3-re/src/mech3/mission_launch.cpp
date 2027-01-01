#include "mech3/mission_launch.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zutil/zfix.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech3_interp.h"
#include "mech3/mech_build.h"
#include "mech3/mech_config.h"
#include "mech3/mech_control.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
#include "mech3/mech_skin.h"
#include "mech3/weapon.h"
#include "mech3/zrdraiv.h"

// docs/mech-build.md section 8.
namespace mech3 {

void player_clear_60b56c();  // mech3/player.h

namespace {

LaunchHooks g_default_hooks;
LaunchHooks* g_hooks = &g_default_hooks;
Mech* g_launched = nullptr;
bool g_spectator = false;  // ours (#287)
std::optional<DedicatedSpawn> g_dedicated_spawn;  // ours (#1151)
// The launched mech's, if its pilot made it. The mech uses it as long as it is there, so
// it stays until the next such launch.
std::unique_ptr<Config> g_dedicated_config;
// Ours (#1346): a map's own drop loadout, when the launch reads one. The made Config
// outlives the mech, as g_dedicated_config does; the slot is never written, so the
// pilot's own choice is back after the mission.
std::unique_ptr<Config> g_map_config;
bool g_launch_keep_pilot = true;

}  // namespace

void set_launch_keep_pilot(bool keep_pilot) { g_launch_keep_pilot = keep_pilot; }

// Ours (#1346): the launch's world and game type decide whether the map's own drop
// loadout is read (see mission_launch.h). A stock world never has the record read.
bool launch_reads_map_loadout(int32_t world_index, int32_t type) {
  if (!launch_world_is_added(world_index)) return false;
  const bool is_instant_action = type == 2;
  const bool is_single_mission = type == 1 && !g_launch_keep_pilot;
  return is_instant_action || is_single_mission;
}

namespace {
// Ours (#1346): the loadout the map gives its pilot, or null for the pilot's own. A fault
// in the record never stops the mission; the log names it.
Config* map_loadout_config(int32_t type) {
  const int32_t world_index = launch_world_index();
  if (!launch_world_is_added(world_index)) return nullptr;
  const char* world = launch_world_dir(world_index);
  if (!launch_reads_map_loadout(world_index, type)) {
    const bool is_campaign = type == 1;
    if (is_campaign && map_loadout_record_exists()) {
      std::printf("mw3: map loadout: left out, in a campaign the pilot brings a mech (%s)\n", world);
    }
    return nullptr;
  }
  std::string fault;
  const std::unique_ptr<Config> read(read_map_loadout(&fault));
  if (read == nullptr && fault.empty()) return nullptr;  // the map has none
  Config* config = nullptr;
  if (read != nullptr) {
    const std::optional<znet::DedicatedLoadout> loadout = loadout_of(*read);
    fault = loadout ? find_loadout_fault(*loadout) : "it is no loadout a pilot could bring";
    if (fault.empty()) config = config_for(*loadout, &g_map_config);
    if (fault.empty() && config == nullptr) fault = "it could not be made";
  }
  if (config == nullptr) {
    std::printf("mw3: map loadout: not used, %s (%s)\n", fault.c_str(), world);
    return nullptr;
  }
  std::printf("mw3: map loadout: %s, %d weapons (%s)\n", mech_name(config->mech),
              config->weapon_count(), world);
  return config;
}
}  // namespace

void set_launch_hooks(LaunchHooks* h) { g_hooks = h ? h : &g_default_hooks; }
LaunchHooks& launch_hooks() { return *g_hooks; }
Mech* launched_mech() { return g_launched; }
void forget_launched_mech() { g_launched = nullptr; }
void set_launch_spectator(bool spectator) { g_spectator = spectator; }
bool launch_spectator() { return g_spectator; }
void set_dedicated_spawn(const DedicatedSpawn& spawn) { g_dedicated_spawn = spawn; }
void clear_dedicated_spawn() { g_dedicated_spawn.reset(); }

ai::AivRecord* LaunchHooks::aiv_read_named(ai::AivRecord& rec, const char* name) { return rec.read_named(name); }
// The legacy raw row: the slot's +0x10 skin index into the definition's
// skins, bounds-checked; null out of range (or for a null row entry).
Skin* LaunchHooks::slot_skin(Handle slot, const SkinSet& skins) {
  const int32_t skin = static_cast<int32_t>(field32(slot, 0x10));
  const int32_t n = static_cast<int32_t>(skins.skins.size());
  return skin < n && skin >= 0 && skins.skins[skin] ? skins.skins[skin] : nullptr;
}
void LaunchHooks::mech_attach_view(Mech& m) { unported("0x0041ce30", {mech_build_hooks().ref(&m)}); }
void LaunchHooks::pilot_set_mech(Handle pilot, Mech& m) {
  unported("0x004782c0", {low(pilot), mech_build_hooks().ref(&m)});
}
void LaunchHooks::interp_set_mech(Handle interp, Mech& m) {
  unported("0x004108a0", {low(interp), mech_build_hooks().ref(&m)});
}
Handle LaunchHooks::mech_screen(MechData* data) { return h(unported("0x00430aa0", {mech_build_hooks().ref(data)})); }
void LaunchHooks::controls_set_record(MechControls* c, const ai::AivRecord* rec) {
  unported("ictl.vt+0x88", {mech_build_hooks().controls_ref(c), low(rec_ref(rec))});
}
void LaunchHooks::mech_update(Mech& m, float dt) { unported("mech.vt+0x34", {mech_build_hooks().ref(&m), zgame::bits(dt)}); }
void LaunchHooks::target_4d6d20(Mech& m, uint32_t v) { unported("0x004d6d20", {mech_build_hooks().ref(&m), v}); }

// Mech3.exe 1.2 @ 0x004782f0. Detail bit 0 (the sounds) is off for the
// update; the mech then starts the mission powered down, the HUD's saved
// state 1.
int32_t place_pilot_mech(LaunchHooks& h, Handle pilot, Mech& m, const float pos[3], uint32_t yaw) {
  float angle;
  std::memcpy(&angle, &yaw, 4);
  h.mech_place(m, pos, angle);
  m.invincible = h.cheat_invincible() != 0 || h.option_invincible() != 0;
  m.detail &= ~1u;
  h.mech_update(m, 1.0f / 30.0f);  // 0x3d088889
  m.detail |= 1u;
  m.power_down_pending = false;
  m.powered_down = true;
  m.hud_saved = 1;
  if (auto* w = static_cast<WeaponManager*>(m.ammo)) w->mode = static_cast<int32_t>(h.field32(pilot, 0x80));
  return 1;
}

namespace {

// The Instant Action and network launch's pilot save: the file opened, its
// header and record written, closed (pilot +0x10 the file's handle).
void save_launch_pilot(LaunchHooks& h, Handle pilot) {
  h.pilot_478ce0(pilot);
  if (h.pilot_4794f0(pilot)) h.pilot_vt4(pilot);
  const uint32_t handle = h.field32(pilot, 0x10);
  if (handle != 0xffffffff) h.close_handle(handle);
  h.set_field32(pilot, 0x10, 0xffffffff);
}

void finish_launch(LaunchHooks& h, Handle missions);

// Ours (#287): a spectator's network launch. No mech, controls, HUD or
// cockpit; what does not need a mech stays: the view's camera and its
// update, which makes the camera zSound's listener, the camera option, the
// session's player data (multiplayer, which places a mech only when there is
// one), the pilot save and the launch's last steps. The arena attaches the
// view to a bot at the first Core frame.
void launch_spectator_seat(LaunchHooks& h, Handle missions, Handle pilot, int32_t cam) {
  g_launched = nullptr;
  h.view_set_camera(h.view(), static_cast<uint32_t>(cam));
  h.camera_update(h.h(h.field32(h.view(), 0x04)));
  h.set_camera_mode(h.camera_mode());
  h.set_field8(pilot, 0x59, 0);
  h.clear_60b570();
  h.multiplayer(pilot);
  save_launch_pilot(h, pilot);
  finish_launch(h, missions);
}

}  // namespace

// Mech3.exe 1.2 @ 0x00491150. The exe first closes the loader thread's
// handles (+0x68, +0x6c) and gives the game thread its priority back; the
// port loads without a thread (FIX (A), mission-load.md section 4).
bool launch_player() {
  LaunchHooks& h = *g_hooks;
  MechBuildHooks& b = mech_build_hooks();
  const Handle missions = h.missions();
  h.fn_491d20(missions);
  ai::AivRecord rec;
  const ai::AivRecord* r = h.aiv_read_named(rec, "player");
  float pos[3] = {0, 0, 0};  // 0x0063d870
  if (!r) return false;
  pos[0] = r->get<float>(0x08), pos[1] = r->get<float>(0x0c), pos[2] = r->get<float>(0x10);
  const uint32_t yaw = r->get<uint32_t>(0x14);
  const uint32_t team = r->get<uint32_t>(0x18);
  const uint32_t mode = h.use_joystick() == 1 ? 6 : 3;
  const int32_t cam = h.camera_mode();
  const Handle pilot = h.pilot();
  const Handle game = h.h(h.field32(pilot, 0x6c));
  // Ours (#287): a spectator's network launch (the arena's) makes no mech.
  const bool spectator_network_launch = g_spectator && h.game_type(game) == 3;
  if (spectator_network_launch) {
    launch_spectator_seat(h, missions, pilot, cam);
    return true;
  }
  PlayerControls* ctl = player_controls(mode);
  const Handle slot = h.game_slot(game);
  const int32_t type = h.game_type(game);
  // Ours (#1151): a dedicated round has the server's mech, not the pilot's own.
  const bool is_dedicated_launch = g_dedicated_spawn && type == 3;
  // Ours (#1346): the map's own drop loadout, if this launch uses one.
  Config* map_config = is_dedicated_launch ? nullptr : map_loadout_config(type);
  const int32_t slot_roster = is_dedicated_launch ? g_dedicated_spawn->mech.roster
                                                  : static_cast<int32_t>(h.field32(slot, 0x04));
  const int32_t index = map_config ? map_config->mech : slot_roster;
  MechData* data = b.mech_data(index, 1);
  Config* config = nullptr;
  if (!is_dedicated_launch) config = map_config ? map_config : h.config_of(h.field32(slot, 0x08));
  else if (data) config = config_for(g_dedicated_spawn->mech, &g_dedicated_config);
  Mech* m = mech_new(data, ctl, config, "player");
  g_launched = m;
  if (!m) {
    b.message_box(0xf30, mech_name(index));
    return false;
  }
  // The slot's selected skin of the definition's; a definition without skins
  // reads through null in the exe (every shipped one has them). Ours (#1346): when
  // the map's loadout brought its own chassis, that chassis' first skin is used.
  if (const SkinSet* skins = b.dfn(m->pilot->roster)->skins; skins && !is_dedicated_launch) {
    Skin* skin = nullptr;
    const bool is_another_chassis = map_config && map_config->mech != slot_roster;
    if (is_another_chassis && !skins->skins.empty()) {
      skin = skins->skins.front();
    } else {
      skin = h.slot_skin(slot, *skins);
    }
    if (skin) mech_set_skin(*m, skin);
  }
  // The team masks, as player.cpp sets them (0x0049f924).
  m->team = 1u << (team & 31);
  for (uint32_t t = team >> 5; t; t >>= 5) m->team |= 1u << (t & 31);
  m->allies = m->team & ~1u;
  m->enemies = ~m->allies & ~1u;
  player_clear_60b56c();
  mech_control_mode(*m, mode);
  h.mech_attach_view(*m);
  h.view_set_camera(h.view(), static_cast<uint32_t>(cam));
  h.camera_update(h.h(h.field32(h.view(), 0x04)));
  h.pilot_set_mech(pilot, *m);
  if (is_dedicated_launch) place_dedicated_mech(*m, g_dedicated_spawn->position, g_dedicated_spawn->yaw);
  else h.pilot_place(pilot, pos, yaw);
  const int32_t zone = zmod::zones().mode;  // [0x005ea1d0]: every node passes while it attaches again
  zmod::zones().mode = 0;
  h.mech_attach_view(*m);
  zmod::zones().mode = zone;
  h.view_set_camera(h.view(), static_cast<uint32_t>(cam));
  h.camera_update(h.h(h.field32(h.view(), 0x04)));
  h.interp_set_mech(h.interp(), *m);
  h.hud_reset(h.mech_screen(m->pilot));
  h.controls_set_record(m->controls, r);
  h.set_camera_mode(h.camera_mode());
  // The cockpit's animated parts: each cpit_ani<x> node found runs its cycle script.
  if (const CockpitModel* cockpit = m->pilot->cockpit_model) {
    const Handle root = cockpit->node;
    static const char* const kNodes[3] = {"cpit_ania", "cpit_anib", "cpit_anic"};
    static const char* const kScripts[3] = {"support\\cpit_cycleA.gw", "support\\cpit_cycleB.gw",
                                            "support\\cpit_cycleC.gw"};
    bool any = false;
    for (int i = 0; i < 3; ++i) {
      if (const Handle n = b.node_find(root, kNodes[i])) {
        h.interp_set_cycle_node(h.interp(), n);
        h.interp_source(h.interp(), kScripts[i]);
        any = true;
      }
    }
    if (any) h.textures_load();
  }
  h.set_field8(pilot, 0x59, type != 3 && (r->get<uint8_t>(0xcc) & 0x20) ? 1 : 0);
  h.clear_60b570();
  switch (type) {
    case 1:
      h.lancemates();
      h.pilot_478f10(pilot);
      break;
    case 2:
    case 3: {
      if (type == 2) {
        h.instant_action();
        const uint8_t* o = static_cast<const uint8_t*>(missions);
        h.objectives(h.h(h.low(o + 0x7c)), h.h(h.low(o + 0x80)), h.h(h.low(o + 0x84)), h.h(h.low(o + 0x88)));
      } else if (!is_dedicated_launch) {
        h.multiplayer(pilot);
      }
      if (!is_dedicated_launch) save_launch_pilot(h, pilot);
      break;
    }
    case 4: {
      const Handle player = h.h(h.field32(pilot, 0x14));
      const Handle screen = player == h.h(h.field32(h.view(), 0x64)) ? h.mech_screen(m->pilot) : nullptr;
      if (screen) h.hud_zoom(screen, -1.0f);
      break;
    }
    default:
      break;
  }
  h.target_4d6d20(*m, zgame::bits(m->sensor_range));
  {
    const Handle player = h.h(h.field32(pilot, 0x14));
    const Handle screen = player == h.h(h.field32(h.view(), 0x64)) ? h.mech_screen(m->pilot) : nullptr;
    // FIX (bug), behind `fixed`: with the view on another vehicle the exe
    // passes 0x14 (the missing HUD + 0x14) and writes through it (a crash);
    // there is no HUD to reset.
    if (screen || !zfix::options().fixed) h.hud_43d920(h.h(h.low(screen) + 0x14));
  }
  if (is_dedicated_launch) {
    // The server's mech is powered up. Doing it from "down" also shows the HUD.
    m->powered_down = true;
    m->hud_saved = 1;
    m->power(0);
  }
  finish_launch(h, missions);
  return true;
}

namespace {
// The launch's last steps, a spectator's too.
void finish_launch(LaunchHooks& h, Handle missions) {
  // The list at +0xc0: every entry's object freed, then every entry.
  const Handle list = h.h(h.field32(missions, 0xc0));
  const Handle head = h.h(h.field32(list, 0x08));
  for (Handle n = h.h(h.field32(head, 0)); n != head; n = h.h(h.field32(n, 0))) {
    h.free(h.h(h.field32(n, 0x08)));
    h.set_field32(n, 0x08, 0);
  }
  for (Handle n = h.h(h.field32(head, 0)); n != head;) {
    const Handle next = h.h(h.field32(n, 0)), prev = h.h(h.field32(n, 4));
    h.set_field32(prev, 0, h.low(next));
    h.set_field32(next, 4, h.low(prev));
    h.free(n);
    h.set_field32(list, 0x0c, h.field32(list, 0x0c) - 1);
    n = next;
  }
  h.fn_40f0a0();
  h.fn_537520();
}
}  // namespace

}  // namespace mech3
