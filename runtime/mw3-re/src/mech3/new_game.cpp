// A second game in one process (ours; new_game.h). The exe's process ends with its game, so its exit frees what holds
// memory and leaves the rest as it was. Each value below is one that a later game would go on with.
#include "mech3/new_game.h"

#include "gamez/zclass/camera.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zeffect/zeff_anim_save.h"
#include "gamez/zentity/zent_manager.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zinterp/zinterp.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_puff.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app_vehicle.h"
#include "mech3/controls_cfg.h"
#include "mech3/hud.h"
#include "mech3/mech_control.h"
#include "mech3/mech_salvage.h"
#include "mech3/mission_map.h"
#include "mech3/net_save.h"
#include "mech3/pilot.h"
#include "mech3/zai_anim_owner.h"
#include "mech3/zrdrainet.h"

namespace mech3 {

void hit_globals_reset();  // mech_parts.h (its Handle clashes with mission.h's)

// zSound: the exe's shutdown (0x00570510) never clears `initialized` (0x0072c2c0) and its init returns early while it
// is set, so a second game would get no sound queue. zEffect needs nothing: the app's start (0x0050d270) and end
// (0x0050d2b0) free it.
// The texture libraries likewise: the unload frees them (0x00518b70), the start (0x005184e0) does not touch them.
void forget_closed_game() {
  if (!zsnd::state().open) zsnd::state() = zsnd::State{};
  for (int l = 0; l < 2; ++l) zimg::free_all(l);  // closed and freed: a cleared list kept its files open (Windows has 512)
  // The HUD's pictures and fonts, each loaded once a process (0x0043afc0, 0x00447c40, 0x00445760), and the coolant
  // bar's level.
  damage_set() = DamageSet{};
  equipment_set() = EquipmentSet{};
  weapon_set() = WeaponSet{};
  coolant_shown() = 1.0f;
  // The mission animations' random cursor and range-test stagger: the
  // exe's start (0x00508fc0) refills the table but neither, so they run on
  // from mission to mission (0x0060c5f4, 0x0060c1d8: 0 in a new process).
  zeff::anim().random_index = 0, zeff::anim().stagger = 0;
  // The animation owners' records go with the world (0x004d4740), which a
  // test that resets the missions never unloads.
  ai::anim_owner_free();
  // The AI net files by name (0x0060b5a8): each keeps its header after its last user let go of it, so a mod's
  // would be used for the same net without that mod. One still in use is left alone.
  auto& net_files = ai::net_files();
  for (auto it = net_files.begin(); it != net_files.end();) {
    ai::NetFile* file = it->second;
    const bool in_use = file && file->refs > 0;
    if (in_use) {
      ++it;
      continue;
    }
    delete file;
    it = net_files.erase(it);
  }
  // And the interp's ScrollAlways list and holder, freed by the world's
  // unload (0x005964c0(1)): a new process's (0x005962a0).
  zint::scroll_list_init();
  // A new process has no player controls ([0x006056ec]): their first making
  // (0x00427280) puts the command callbacks on zInput's map, which each
  // start makes anew. Kept from the last game, E (a callback command) then does
  // nothing. The old ones stay allocated (0x160 bytes), as in the round server: closed objects may still name them.
  player_controls_instance() = nullptr;
  // The mission maps' list and read flag ([0x00605acc], [0x00605ad8]): the
  // exit's 0x004584e0 empties the list but keeps the flag, so a second start
  // in one process would read nothing; a new process has neither.
  maps_free();
  mission_maps() = MissionMaps{};
  // The hit factors 0x00413e60 sets at the mechs' set-up: the exe's data.
  hit_globals_reset();
  // The mission's salvage ([0x00609990]): a real launch empties it (0x00491150),
  // the tests' debug launches don't, so an earlier kill's rows hid a later one's.
  mission_salvage().clear();
  // The scripts' tolerances (doubles in zModel's data) and the skipped calls' count.
  zmod::tolerances_reset();
  zint::null_calls().clear();
  // Where the editor's saves go: Shift+F12 in a custom campaign's mission sets
  // the campaign's mod (editor_from_level), which a later test's editor, opened
  // another way, would save into.
  ai::net_save_into_mod().clear();
  // What the start-up and the Core state's start change (item 13): the data's.
  zeff::anim_log().save_on = zeff::anim_log().net_on = 1;
  zvid::display().clear_on = 1;
  zcls::scene_walk().hidden_surface = 1;
  // zInput's power-on globals, while it is stopped: the joystick's ready flag
  // (0x0063c4a4) is only ever set, so a test whose input had a stick left one
  // to every later test (the c3m5 homing fight played the stick's axes).
  if (zin::state().window == 0) zin::reset_state();
  // zEntity's update walk ([0x00736558]+0x10): where the next frame starts,
  // a pointer into the last mission's freed list. A new list put over it
  // started the walk part-way, so the mechs updated in another order (W61:
  // the c3m5 homing fight changed after two other missions).
  zent::budget() = zent::Budget{};
  // The stealth object outlives a mission's cleanup, for a restart on the same
  // world; in a test it outlives stop_game too, whose node pool is freed, and
  // the next mission read and deleted it through that freed node.
  program_vehicles_new_process();
  // The puffers' tick node: stop_game frees the node pool, and puff_shutdown
  // only ran if animations were still loaded, so a test that cleaned up first
  // kept the freed node, and the next test's stop_game wrote through it (the
  // Windows crash after the Escape test). The exe exits after its stop_game.
  zmod::puff_state().tick_node = nullptr;
  // The axis table ([0x006040d0]): a test that bound the throttle to a slider
  // left it there, and with no stick an axis reads its offset, so the player
  // of every later mission walked at full throttle (the c2m4 lancemate tests).
  axis_table() = AxisTable{};
  for (AxisBinding& a : axis_table().axes) a = AxisBinding{};
}

}  // namespace mech3
