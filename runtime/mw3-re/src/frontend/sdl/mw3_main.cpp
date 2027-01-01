// mw3: MechWarrior 3 rebuilt, on SDL3 (docs/program.md). The original's own
// start-up runs (the app constructor, InitInstance, the engine start, the
// main loop zGameApp::Run and its game states) with the platform stand-ins of
// src/frontend/sdl underneath; what it reaches that is not ported is logged
// once by its original address and does nothing.
//
//   mw3 [install-dir] [options] [-nofmv] [-seasick] [-cdN]
//
//   --install DIR        the MW3 folder, any version (default: mw3.cfg's install=, else searched, else asked: sdl_install.h)
//   --indeo-codec FILE   the install's identity-checked Indeo 5 codec (the launcher supplies it)
//   --install-from PATH  install from the disc first (ours, disc_install.h): a drive or folder, a .iso, or a
//                        .cue/.bin (its audio tracks the music); --patch too makes it 1.2
//     --install-to DIR   where (default: the write dir's install/); saved as mw3.cfg's install=
//   --assets DIR         a folder of replacement files searched first (repeatable)
//   --write-dir DIR      where saves and settings go (default: the user's app data)
//   --mission NAME       debug start into a mission through the Load and Core
//                        states: c1, c1m2 (mission 2 of c1), c4b, t1 ...; c1mp1 a
//                        network game on the map with --host/--join (the --net-*
//                        soak options, multiplayer-port.md piece 8b)
//   --fly NAME           debug start: the world alone with a free camera
//     --variant BLOCK    the world.zrd block (default m1 or the first)
//     --pos X Y Z, --look YAW PITCH (degrees): the camera's start
//   --dialog FILE NAME   debug start showing one zTwoD dialog, e.g. dialog.zrd MAINMENU
//   --movie NAME         debug start playing one fmv.zrd block (INTRO, c1m2 ...); with
//                        --nosound on a clock stepping 1/60 s each poll, so each
//                        frame is shown once (--shot F --shot-frame N: the movie's
//                        N-th frame, numbered from 1); a movie's shape on a wide
//                        screen measured before its first frame (docs/fmv.md section 8);
//                        the movies are the importer's (mw3import), in the write dir
//   --shot FILE.bmp      save frame N (--shot-frame N, default 30) and quit; hides the window
//     --shot-any         count every frame shown (the fade's too), not only the 3D scene's
//   --frames N           quit after N frames shown (a debug start's; from the menus each flip counts,
//                        a movie's at its own rate: the intro's 15 a second); also keeps the window
//                        out of fullscreen
//   --action-chain all|cN|cN:S  Instant Action played through, each world and scenario (ours, modes_chain.h)
//   --campaign-chain new:N|resume:N|kills:N|retry:N  a pilot through the campaign as a player (ours,
//                        campaign_chain.h): N missions won, shots in --write-dir
//   --frame-ms N         each frame shown is N ms on the game's clock, however
//                        fast it is drawn (ours: scripted runs keep their timing);
//                        with the network on, no faster than the wall clock; a
//                        mission still runs its fixed 1/30 s steps underneath (#485)
//   --variable-step      one simulation step per frame drawn with the frame's own
//                        time, as before the fixed step (ours, #485, docs/fixed-step.md)
//   --step-log FILE      one line set per simulation step: a hash of every object's
//                        transform and each vehicle's place (ours, #485)
//   --seed N             rand seeded with N where the game seeds it from the clock (ours)
//   --window WxH         window size (default 1280x960; with any_resolution the
//                        frame's shape, and a given size pillarboxes the frame)
//   --nosound            no audio device (a silent DirectSound stand-in; the music silent too)
//   --hd-movie NAME PATH an HD MP4 played in place of the movie NAME (intro, ...),
//                        repeatable; the original plays if it can't stand in
//                        (ours, #559, docs/fmv.md section 9; Windows' decoder only)
//   --hidden             keep the window hidden
//   --windowed           a window, not fullscreen (also --window, or windowed=1 in mw3.cfg)
//   --cc-vulkan          experimental Windows Vulkan/DXGI backend
//   --cc-vulkan-wsi      experimental Vulkan swapchain on an SDL surface
//   --cc-aa MODE         off, fxaa, ssaa2 or ssaa4 on the Core Critical backend
//   --cc-af LEVEL        1, 2, 4, 8 or 16 on the Core Critical backend
//   --cc-world-scale N   development diagnostic: world resolution per dimension, 50..100 percent
//   --pick PATH          the MODS screen's IMPORT picker answered with PATH, no dialog (ours)
//   --save-pick PATH     the MODS screen's EXPORT save box answered with PATH, no dialog (ours)
//   --reference FILE     the modding reference (docs/modding-reference.md) written to FILE (ours)
//   --editor-guide FILE  the editor's guide (docs/editor-guide.md) written to FILE, from its tooltips (ours)
//   --verbose            list every unported function reached at exit
#include "upgrades/mods/mech_stock_shares.h"
#include "upgrades/mods/mech_source.h"
#include "crt/msvc_rand.h"
#include "upgrades/mods/content_report.h"
#include "upgrades/mods/pack_visuals_selection.h"
#include "upgrades/hud/hud_startup.h"
#include "frontend/sdl/hud_selection_adapter.h"
#include "light_invariance.h"
#include "platform/prepared_visuals.h"
#include "platform/prepared_skins.h"
#include "platform/prepared_pack_visuals.h"
#include "platform/derived_cache.hpp"
#include "platform/loading.hpp"
#include "frontend/sdl/sdl_loading.h"
#include <set>
#include <charconv>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <deque>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <functional>
#include <filesystem>
#include <map>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <exception>
#include <typeinfo>

#include "frontend/sdl/system_pickers.h"
#include "frontend/sdl/vulkan_check.h"
#include "frontend/sdl/core_critical_updates.h"  // ours: upstream's updates off in Core Critical builds
#include "frontend/sdl/campaign_chain.h"
#include "frontend/sdl/editor_imgui.h"
#include "rekit/sdl/game_menu.h"
#include "upgrades/settings/reset.h"
#include "upgrades/clock/clock_check.h"
#include "upgrades/clock/fixed_clock.h"
#include "frontend/sdl/modes_chain.h"
#include "frontend/sdl/debug_states.h"
#include "frontend/sdl/first_run_import.h"
#include "frontend/sdl/frontend_lifetime.h"
#include "frontend/sdl/crash_report.h"
#include "frontend/sdl/data_folder_start.h"
#include "frontend/sdl/run_log.h"
#include "frontend/sdl/sdl_restart.h"
#include "upgrades/mods/entry_run.h"
#include "upgrades/mods/entry_pilots.h"
#include "upgrades/mods/ia_mods_menu.h"
#include "upgrades/mods/save_mods.h"
#include "upgrades/settings/rumble.h"
#include "upgrades/valve_map/valve_map.h"
#include "frontend/sdl/sdl_child.h"
#include "frontend/sdl/game_health.h"
#include "frontend/sdl/sdl_focus.h"
#include "frontend/sdl/launcher.h"
#include "frontend/sdl/watch_launch.h"
#include "frontend/sdl/held_keys.h"
#include "frontend/sdl/sdl_games.h"
#include "frontend/sdl/sdl_install.h"
#include "frontend/sdl/movie_import.h"
#include "frontend/sdl/mw3_old_installs.h"
#include "frontend/sdl/mw3_recipe.h"
#include "rekit/sdl/setup_serve.h"
#include "rekit/update.h"  // note_first_setup
#include "rekit/status.h"
#include "rekit/family.h"
#include "rekit/disc_images.h"
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include "upgrades/editor/help.h"
#include "upgrades/mods/anim_defs.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/mod_needs.h"
#include "upgrades/mods/starter_mods.h"
#include "upgrades/mods/mod_report.h"
#include "upgrades/reference/reference.h"
#include "upgrades/settings/upgrades.h"
#include "mech3/game_editor.h"
#include "mech3/campaign_chooser.h"
#include "mech3/mp_connect.h"
#include "mech3/options.h"
#include "mech3/pause_menu.h"
#include "mech3/options_menu.h"
#include "mech3/fixed_step.h"
#include "mech3/step_log.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zutil/ztimer.h"
#include "frontend/sdl/sdl_update.h"
#include "mech3/game_setup.h"
#include "mech3/source_map.h"
#include "frontend/sdl/sdl_force.h"
#include "frontend/sdl/sdl_rawmouse.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_music.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/draw_distance_option.h"
#include "frontend/sdl/sun_test_option.h"
#include "frontend/sdl/sdl_sound.h"
#include "frontend/sdl/sdl_twod_host.h"
#include "frontend/sdl/sdl_vfw.h"
#include "frontend/sdl/indeo_codec_path.h"
#include "frontend/sdl/net_enet.h"
#include "frontend/sdl/net_upnp.h"
#include "frontend/core_critical/render_worker.hpp"
#include "frontend/sdl/frame_trace_output.h"
#include "platform/frame_trace.h"

#ifndef MW3_VERSION
#define MW3_VERSION "unknown"
#endif
// Ours: the build's version in the file, where the launcher reads it without
// running the program (launcher.cpp, program_version); --version prints it.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((used))
#endif
extern "C" const char mw3_version_tag[] = "MW3-PROGRAM-VERSION:" MW3_VERSION;
#include "gamez/znetwork/znet_dplay.h"
#include "gamez/znetwork/znet_session.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zeffect/zeff_anim_save.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/mod_install.h"
#include "mech3/mods.h"
#include "upgrades/game_boxes.h"
#include "mech3/mods_menu.h"
#include "mech3/new_game.h"
#include "frontend/sdl/sdl_mods.h"
#include "mech3/app_engine.h"
#include "mech3/app_hud.h"
#include "mech3/arena.h"
#include "frontend/sdl/photo_mode_view.h"
#include "platform/render3d.h"
#include "mech3/options.h"
#include "mech3/app_keys.h"
#include "mech3/pilot.h"
#include "mech3/app_mech.h"
#include "mech3/app_vehicle.h"
#include "mech3/app_view.h"
#include "mech3/app_states.h"
#include "mech3/briefing.h"
#include "mech3/mech_config.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zweapon/zweapon.h"
#include "mech3/mech_control.h"
#include "mech3/data_version.h"
#include "mech3/patch_import.h"
#include "mech3/mission.h"
#include "mech3/app_sensors.h"
#include "mech3/turret.h"
#include "platform/pointer_hands_off.h"
#include "platform/reg_file.h"
#include "platform/render_record.h"
#include "platform/silent_sound.h"

namespace {

void log_loop_exception(std::exception_ptr failure) noexcept {
  if (!failure) {
    std::fprintf(stderr, "mw3: game loop failed with an empty exception\n");
    std::fflush(stderr);
    return;
  }
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    sdlfe::log::line(sdlfe::log::Level::error, "mw3: game loop exception (%s): %s\n", typeid(error).name(),
                     error.what());
  } catch (...) {
    sdlfe::log::line(sdlfe::log::Level::error, "mw3: game loop exception (non-standard C++ exception)\n");
  }
  std::fflush(stderr);
}

// --step-state N (ours, BT-47's test, docs/fixed-clock.md): the player's controls held by step number, so every
// frame rate gives the same input on the same step; after step N the state digest, then the run ends at the pass's
// end (the run log's thread still to write it). Without the fixed clock (the test's break) the steps are the
// mission clock's 1/30 s.
int g_step_state = 0;
uint64_t g_step = 0;
bool g_step_done = false;
sdlfe::SdlInput* g_step_input = nullptr;
// The mouse moved at the end of these steps (counts), so the drawings before the next step have motion to show
// (the aim preview, BT-50) and that step reads it: the pointer (view 2) to step 360, then the torso's rates (view 0,
// as TOGGLE_TMODE sets it).
void step_mouse(uint64_t s) {
  if (s == 360) mech3::program_controls_view(0);
  if (g_step_input && s >= 340 && s < 400)
    g_step_input->add_motion(s < 360 ? 7.0f : s < 380 ? -25.0f : 10.0f, s % 3 == 0 ? 2.0f : -1.0f);
}
bool step_scripted(int cmd, uint64_t s) {
  struct Hold {
    int cmd;
    uint64_t from, to;
  };
  // Throttle up, turn left, the jump jets, fire, twist right, turn right, throttle down.
  static const Hold kScript[] = {{0x18, 1, 90},    {2, 120, 160},   {0xc, 200, 215}, {0x3d, 260, 300},
                                 {9, 320, 350},    {3, 400, 430},   {0x19, 450, 480}};
  for (const Hold& h : kScript)
    if (h.cmd == cmd && s >= h.from && s <= h.to) return true;
  return false;
}
// Ours (#766): the mission clock --step-state and --fight-report read. On Core Critical's fixed
// step the Core state's elapsed_ (+0x14) runs on drawn frames, so at a given step it is wherever
// the last frame landed; nothing in the simulation reads it. Upstream's clock added one step's
// time to it per step from the mission's start, so the same sum is taken here from the steps run.
// (The timer's total, which the turrets and AMS read, starts from the time loading took on both
// clocks; --pin-start pins it.) The variable step has no steps and keeps elapsed_.
// The sum runs on from its last call (--fight-report reads it every step), and starts again when
// the step count does (a new mission).
float hooks_mission_clock() {
  if (!mech3::fixed_step_enabled()) return mech3::states().core.elapsed_;
  static uint64_t summed_steps = 0;
  static float clock = 0.0f;
  const uint64_t steps = fclock::state().steps;
  if (steps < summed_steps) summed_steps = 0, clock = 0.0f;
  const float step_seconds = static_cast<float>(mech3::FixedStep::kStepSeconds);
  for (; summed_steps < steps; ++summed_steps) clock += step_seconds;
  return clock;
}
void step_state_at(uint64_t s) {
  g_step = s;
  if (g_step_done || s <= static_cast<uint64_t>(g_step_state)) return;
  g_step_done = true;
  std::printf("mw3: aim previews %llu\n", static_cast<unsigned long long>(fclock::state().previewed));
  std::printf("mw3: state after %d steps\n%s", g_step_state, fclock::state_digest(hooks_mission_clock()).c_str());
  std::fflush(stdout);
}
// --fight-report S (ours, BT-48, docs/fixed-clock.md, The AI): the fight measured at each game update (a step under
// the clock, a frame without it); after S seconds of the mission's clock, or the player's death, its totals, and the
// run ends as --step-state's.
float g_fight_secs = 0;
bool g_fight_done = false;
void fight_at() {
  const float t = hooks_mission_clock();
  fclock::fight_sample(t);
  if (g_fight_done || (t < g_fight_secs && !fclock::fight_player_dead())) return;
  g_fight_done = true;
  std::printf("mw3: %s", fclock::fight_report(t).c_str());
  std::fflush(stdout);
}
// --pin-start (ours, BT-51, docs/fixed-clock.md, What a mission starts from): at each mission's start the frame
// counter and ztimer's totals set alike, so runs at two frame rates start the same whatever the menus ran.
void pin_start() {
  zcls::frames().frame = 1000000;
  zcls::frames().step = 1000000;  // ours (#766): Core Critical's simulation counts steps here (#485)
  ztimer::state().total_scaled = ztimer::state().total_raw = 1000.0f;
}
// Ours (#766): whether Core Critical's fixed step (#485, off with
// --variable-step) runs the mission and calls the step hooks above itself;
// upstream's clock never runs here. Without it, --step-state and
// --fight-report fall back to the drawn frame's mission clock.
bool steps_call_hooks() { return mech3::fixed_step_enabled(); }
void step_end(uint64_t s) {
  if (g_step_state > 0) step_mouse(s);
  if (g_fight_secs > 0) fight_at();
}
void step_state_start(int n) {
  g_step_state = n;
  mech3::controls_calls().command = [](int cmd) { return zin::command(cmd) | (step_scripted(cmd, g_step) ? 2u : 0u); };
  fclock::step_hook() = step_state_at;
  fclock::step_end_hook() = step_end;
}

// What the player's game holds (--verbose): its mission, the store and the
// mission's salvage together by item, the player's mech and loadout, the
// lancemates.
std::string campaign_summary() {
  mech3::Pilot* p = mech3::current_pilot();
  auto* c = p ? p->campaign() : nullptr;
  if (!c) return "no campaign";
  std::map<std::pair<int, int32_t>, int32_t> held;
  for (const mech3::Store* st : {&c->store, &c->store3c})
    for (const mech3::ConfigItem* it : st->items) held[{it->kind(), it->id()}] += it->count;
  std::string out = "Op " + std::to_string(c->operation()) + " Mission " + std::to_string(c->mission_number()) +
                    ", " + std::to_string(held.size()) + " kinds held:";
  for (const auto& [k, n] : held)
    out += " " + std::to_string(k.first) + "/" + std::to_string(k.second) + "x" + std::to_string(n);
  const mech3::Config* cf = c->slot.config;
  out += "; mech " + std::to_string(c->slot.mech) + " (" + (cf && cf->name ? cf->name : "-") + ", " +
         std::to_string(cf ? static_cast<int>(cf->items.size()) : 0) + " items)";
  out += "; lancemates " + std::to_string(c->lancemates.size()) + "; field bases " + std::to_string(c->a8);
  return out;
}

struct Args {
  sdlfe::RendererBackend backend = sdlfe::RendererBackend::sdl;
  sdlfe::CoreCriticalQuality quality;
  sdlfe::CoreCriticalAssets cc_assets;
  sdlfe::CoreCriticalAssets given_cc_assets;  // cc_assets before the packs' models are added (mount_mods)
  SDL_Window* launcher_window = nullptr;  // the launcher's, for the game to take (one window; ours)
  std::string install, indeo_codec, write_dir, mission, variant, dialog_file, dialog_name, shot, movie;
  bool write_dir_explicit = false;
  std::string cfg_install;  // mw3.cfg's install= (the command line's wins)
  std::string start_note;   // ours: the menu corner's one-time words (the settle step's leftovers, old installs)
  std::string cfg_mw1_game;  // mw3.cfg's mw1_game= (ours: the launcher's MechWarrior 1989 folder)
  std::string cfg_joystick, cfg_joystick_axes;  // mw3.cfg's joystick=, joystick_axes= (ours, W54: sdl_input.h)
  std::string controller_profile;  // --cc-controller FILE (launcher-exported CC_MW3_CONTROLLER_V1)
  std::string input_bindings;
  bool cfg_joystick_disabled = false;
  int raw_mouse = -1, cfg_raw_mouse = -1;   // --raw-mouse / --no-raw-mouse, mw3.cfg's rawmouse= (rawmouse_mac= on the Mac; ours, issue #15)
  bool send_counts = true;  // mw3.cfg's send_counts= (ours): the install and update counts (docs/in-game-menu.md, Counts)
  int wide_menus = -1, cfg_wide_menus = -1;  // --wide-menus / --no-wide-menus, mw3.cfg's widemenus= (ours)
  int lab_drag = -1, cfg_lab_drag = -1;  // --lab-drag / --no-lab-drag, mw3.cfg's labdrag= (ours)
  int turret_pitch = -1, cfg_turret_pitch = -1;  // --turret-pitch / --no-turret-pitch, mw3.cfg's turretpitch= (ours, BT-67)
  int gyro_aim = -1, cfg_gyro_aim = -1;  // --gyro-aim / --no-gyro-aim, mw3.cfg's gyroaim= (ours, BT-26)
  float gyro_speed = 0, cfg_gyro_speed = 0;  // --gyro-speed X, mw3.cfg's gyrospeed= (ours, BT-26); 0: none given
  int mouse_vector = -1, cfg_mouse_vector = -1;  // --mouse-vector / --no-mouse-vector, mw3.cfg's mousevector= (ours)
  int precise_mouse = -1, cfg_precise_mouse = -1;  // --precise-mouse / --no-precise-mouse, mw3.cfg's precise_mouse= (ours)
  int fixed_clock = -1, cfg_fixed_clock = -1;  // --fixed-clock / --no-fixed-clock, mw3.cfg's fixedclock= (ours, BT-47)
  float fight_report = 0;  // --fight-report S (ours, BT-48): the fight's totals after S mission seconds
  bool pin_start = false;  // --pin-start (ours, BT-51): the frame counter and the clock's total set at each mission's start
  int step_state = 0;  // --step-state N (ours, BT-47's test): scripted controls by step, the state after N steps, quit
  int cfg_rumble = -1;  // mw3.cfg's rumble= (ours, issue #22: upgrades/settings/rumble.h)
  bool debug_camera = false;  // --debug-camera (ours, docs/editor.md S4): the game editor anywhere; developers only
  std::vector<std::string> assets;
  // Mods (ours, docs/modding.md): --mod NAME (repeatable, this run's list),
  // else mw3.cfg's mod= lines, in order; --no-mods none; --mods lists them.
  std::vector<std::string> mods, cfg_mods;
  std::string pack_library;  // launcher-owned gameplay payloads, read as mods; its visuals.txt selects pack visuals
  bool mods_given = false, no_mods = false, list_mods = false;
  // --entry ID (ours, upgrades/mods/campaign_entries.h): a MODS campaign entry's mods and pilots for this run.
  std::string entry;
  std::string entry_test_world;  // --entry-test WORLD N: that mission at once, then MODS's test mode in the entry (entry_run.h)
  int entry_test_number = 0;
  bool entry_edit = false;       // --entry-edit WORLD N: the same mission opened in the editor (save_as.h)
  std::string mods_entry;   // --mods-entry ID: the campaign MODS opens on (with --open-mods)
  std::string entry_pilot;  // --entry-pilot NAME: Instant Action's pilot picked at once (sdl_restart.h)
  // Its screen opened at once (upgrades/mods/entry_run.h), a plain start with MODS open, and a start made by
  // the program itself (sdl_restart.h): no intro movies.
  bool entry_play = false, entry_ia = false, entry_mp = false, open_mods = false, open_ia = false, open_mp = false, restarted = false;
  bool launcher_ticks = false, launcher_stock = false, open_campaign = false, open_training = false;
  bool open_chooser = false, from_chooser = false;
  std::string chooser_entry, chooser_failed;
  std::string check_stock_shares;
  std::string check_mech_source;
  std::string check_mod;  // --check-mod DIR
  std::string valve_map;  // --valve-map DIR with --mission (ours, upgrades/valve_map): the mission's valve map as DIR/<mission>.md
  std::string mod_report;  // --mod-report DIR (ours, upgrades/mods/mod_report.h): the check as sentences
  std::string build_anim;  // --build-anim DIR: its def files merged for the original game (upgrades/mods/anim_defs)
  std::string make_starter;  // --make-starter KIND: a starter mod made in the write dir's mods\ (upgrades/mods/starter_mods)
  std::string reference;  // --reference FILE: the modding reference written (upgrades/reference)
  std::string editor_guide;  // --editor-guide FILE: the editor's guide written (upgrades/editor/help)
  std::string pick;       // --pick PATH: the MODS screen's picker answered with PATH (ours, for scripted runs)
  std::string save_pick;  // --save-pick PATH: EXPORT's save box answered with PATH

  std::string original;  // -nofmv -seasick -cdN, passed on as the command line
  // The Upgrades page's switches (ours, upgrades/settings): mw3.cfg's
  // upgrade_<name>=0/1 (default 1; 1.0.x's bugfixes= read once as all five),
  // --original turns all five off for the run whatever it says.
  bool play_original = false;
  sdlfe::HudOptions hud;
  sdlfe::HudArtworkSelection hud_selection;
  bool hud_mode_given = false, hud_artwork_given = false, hud_text_given = false;
  bool cfg_hud_mode = false;  // mw3.cfg named cc_hud=
  upgrades::Config cfg_upgrades;
  int cfg_throttle_reverse = 1;  // mw3.cfg's throttle_reverse= (ours, W56: zfix.h)
  bool first_start = false;   // the install found by the search, not mw3.cfg's (ours: the first start's notes)
  float pos[3] = {0, 60, 0};
  float look[2] = {0, -2.9f};
  bool have_pos = false, nosound = false, hidden = false, verbose = false, fly = false;
  float vehicle_ahead = 0;  // --vehicle-ahead M (ours): the mission's first (armed) vehicle placed M m before the player
  bool field_base_fixture =
      false; // --field-base-ahead: typed MFB selection, not a name guess
  bool vehicle_hold = false;  // --vehicle-hold (ours): and the player turned to face it each frame (to watch it fire)
  float turret_ahead = 0;  // --turret-ahead M (ours): the player M m from the nearest live turret, facing it
  float mech_ahead = 0;  // --mech-ahead M (ours): the player kept M to 1.5 M m from the nearest enemy mech in play, facing it
  int shot_frame = 30, frames = 0, win_w = 1280, win_h = 960, fire = 0, fire_group = 0, objectives = 0;
  float hurt = -1.0f;  // --hurt F@N: the torso's internal structure set to F at the N-th frame (ours, checks)
  int hurt_at = 0;
  int click = 0, click_up = 0, shot_series = 0;
  bool no_import = false, force_import = false;  // --no-import, --import (ours: first_run_import.h)
  bool no_launcher = false;   // --no-launcher (ours: launcher.h): no find screen, the old dialog if there is no install
  bool status = false, setup = false;  // --status, --setup (ours: the launcher contract, rekit/status.h)
  std::vector<std::string> setup_ask;  // --setup --look X ...: an ask the kit serves (rekit/sdl/setup_serve.h), no screen
  std::string launcher_shot, launcher_screen = "main";  // --launcher-shot F [--launcher-screen S]: the find screen's (checks)
  std::string ready_file;     // --ready-file F (ours, sdl_child.h): written at the first frame shown, for mw3launcher
  std::string other_write_dir, other_install;  // --other-write-dir, --other-install (ours, W15): the other game's, from mw3launcher
  std::string vfw_helper;     // --vfw-helper EXE (ours, sdl_vfw.h): the movies' Video for Windows helper; "-" none
  std::map<std::string, std::string> hd_movies;  // --hd-movie NAME PATH (ours, #559): name (lower case) to MP4
  std::string patch;          // --patch PATH (ours, patch_import.h): the official 1.2 patch into the write dir's overlay
  std::string install_from, install_to;  // --install-from PATH, --install-to DIR (ours, disc_install.h)
  bool window_in_use = false;  // a session before this one played in the window (switch_mods)
  bool windowed = false;      // --windowed (or windowed=1 in mw3.cfg): not fullscreen
  bool window_valid = false, seed_valid = false;
  bool choose_files = false;  // --choose-files (ours): the find screen first, then the game (the in-game menu's CHANGE)
  bool window_given = false;  // --window: kept, the frame pillarboxed in it (else the frame's shape)
  std::string chain;          // --campaign-chain new:N / resume:N (ours, campaign_chain.h)
  std::string modes;          // --action-chain all / c2 / c2:4 (ours, modes_chain.h)
  bool arena_record_every_update = false;
  int frame_ms = 0;           // --frame-ms N: each frame shown N ms on the game's clock (ours)
  std::string step_log;       // --step-log FILE: one record per simulation step (ours, #485, step_log.h)
  int64_t seed = -1;          // --seed N: rand seeded with N wherever the game seeds it from the clock (ours)
  int win = 0;  // --win N (ours): the mission won N frames in, by its Exit Mission
  int lose = 0;  // --lose N (ours): the mission aborted N frames in, a failure
  int frame_times = 0;  // --frame-times N (ours): each frame's wall time from the N-th frame shown, summed up at the end
  int lab_mech = -1;  // --lab-mech N (ours): the lab's 3D view shows chassis N (alone: through c1m2's briefing)
  struct Tap { int down, up, dik, ingame = 0; };
  std::vector<Tap> taps;  // --tap DIK@N[:M]
  // group: a wide menu's left (0), middle (1) or right (2); players: N > 0
  // counts the frame from the first one the session holds N players (ours)
  struct ClickAt { int frame, x, y, group = 0, players = 0, back = 0, ingame = 0, hover = 0, sessions = 0; };
  std::vector<ClickAt> clicks_at;  // --click-at X,Y@N (the game's 640 x 480 pixels)
  // --mouse-at X,Y@N[c] (ours): the system's mouse moved to a window point at
  // frame N, as SDL reports it (through SdlInput, unlike --click-at); c: then
  // a left click there
  struct MouseAt { int frame, x, y, click = 0; };
  std::vector<MouseAt> mouse_at;
  std::string briefing;  // --briefing NAME (ours): a campaign mission's briefing, as the menus reach it
  bool walk = false;  // --walk: full throttle (THROTTLE0's key) at the start (ours)
  // The network (ours, multiplayer-port.md piece 4, until the lobby screens):
  // --host / --join HOST[:PORT] start a session before the game, as the
  // player --net-name; --net-port the port (a host's default 27930, a
  // joiner's the system's), --net-bind the address (127.0.0.1 in tests),
  // --net-say TEXT@N a chat line to everyone at the N-th pass.
  bool net_host = false;
  std::string net_join, net_name = "Pilot", net_bind = "0.0.0.0", net_say;
  int net_port = -1, net_say_at = 0;
  // The soak test's (ours, piece 8b, until the lobby): --mission <dir>mp<N>
  // a network game on the map; --net-wait N the start held until N players
  // are in; --net-minutes M the game's clock; --net-drive SEED the pilot
  // driven by a pattern; --net-soak a line of where every mech is each half
  // second, the scores at the game's end, and a quit at the menu after it.
  int net_wait = 0, net_minutes = 0;
  int net_seconds = 0;  // --net-seconds: a network game the menus start lasts this long (each one)
  int net_kill_at = 0;  // --net-kill-at S: a kill staged on the pilot S seconds (of 30 frames) into each such game
  int blur[2] = {0, 0};  // --blur-ingame N:MS (ours, W45): inactive at game frame N, a focus back MS ms later
  bool fire_probe = false;  // --fire-probe (ours, W40): each menu game frame, the trigger and the reloads, timed
  int net_walk[2] = {0, 0};  // --net-walk A,B: the throttle held up from A to B seconds (of 30 frames) into each
  long long net_drive = -1;
  bool net_staged = true;  // --net-staged 0: the drive stages no kills
  float net_ahead = 0;     // --net-ahead M: the pilot held M m from the nearest remote mech, facing it
  // The multiplayer screens' (ours, for the tests on loopback, where no
  // broadcast arrives): --net-discovery N the LAN search answered on N when
  // hosting, --net-lan IP:PORT the search's LAN probe sent there.
  int net_discovery = sdlfe::kDiscoveryPort;
  std::string net_lan;
  // --net-upnp URL: the router's description there (the tests' fake one);
  // without it a transport bound to loopback asks no router.
  std::string net_upnp;
  bool net_soak = false;
  bool shot_any = false;
  sdlfe::WatchArgs watch;  // ours (#287, #289): --arena and --replay (watch_launch.h)
};

void usage() {
  std::printf(
      "mw3 [install-dir] [--install DIR | --install-from DISC|ISO|CUE [--install-to DIR]] [--indeo-codec FILE] [--assets DIR]... [--write-dir DIR] [--version]\n"
      "    [--mission NAME [--valve-map DIR] | --fly NAME [--variant BLOCK]] [--pos X Y Z] [--look YAW PITCH] [--vehicle-ahead M [--vehicle-hold]] [--field-base-ahead M] [--turret-ahead M] [--mech-ahead M] [--dialog FILE NAME]\n"
      "    [--shot FILE.bmp [--shot-frame N] [--shot-any] [--shot-series K]] [--fire N [--fire-group 1..5]] [--objectives N] [--hurt F@N] [--win N] [--lose N] [--lab-mech N]\n"
      "    [--cc-model CHASSIS LOD MESH BWTEX1]... [--cc-textures BWTEX1]\n"
      "    [--cc-model-skin CHASSIS LOD INDEX BWTEX1]... [--cc-skin-catalog BWSKIN1]\n"
      "    [--cc-skin-bindings BWSKIDX1]\n"
      "    [--cc-environment-pack DIR]... [--cc-environment-packs-explicit]\n"
      "    [--cc-model-materials CHASSIS LOD BWSFM1]...\n"
      "    [--cc-model-normals CHASSIS LOD BWNRM2]... [--cc-lighting off|flat|normal] [--cc-sun AZIMUTH ELEVATION]\n"
      "    [--cc-sun-test STRENGTH AMBIENT DISC_DEGREES (every outdoor mission; strength 0..4, ambient 0..1, disc 0 or 0.01..10)]\n"
      "    [--cc-hemisphere on|off] [--cc-hemisphere-gains SKY GROUND (each 0..8)]\n"
#ifdef MW3_GAME_DIR
      "    [--cc-display-mode hdr|sdr|auto (lighting capture diagnostic)]\n"
      "    [--cc-world-scale N (development diagnostic; integer 50..100, default 100)]\n"
#endif
      "    [--cc-dynamic-lighting 0|1] [--cc-sun-shadows 0|1]\n"
      "    [--cc-water-detail 0|1] [--cc-cloud-detail 0|1] [--cc-missile-exhaust 0|1] [--cc-world-rain 0|1] [--cc-canopy-drops 0|1]\n"
      "    [--cc-night-visibility off|low|medium|high] [--cc-daytime-lighting 0|1]\n"
      "    [--cc-enhanced-explosions CATALOG] [--cc-blast-sheets DIR]\n"
      "    [--cc-effect-lights CATALOG] [--cc-fixture-lights 0|1]\n"
      "    [--cc-mech-headlights STOCK-CATALOG BINDINGS]\n"
      "    [--cc-thor-socket SHA256_LOD0 SHA256_LOD1 X Y Z]\n"
      "    [--cc-hud original|core-critical] [--cc-hud-artwork PACK-ROOT]... [--cc-hud-text 0|1]\n"
      "    [--cc-menu-background FILE] [--cc-menu-background-renderer cpu|gpu (default gpu)]\n"
      "    [--cc-menu-observe]\n"
      "    [--cc-geometry legacy|partial|gpu|cpu-reference] [--cc-geometry-debug normals]\n"
      "    [--cc-terrain-detail FILE (prototype; refined draw-only terrain; repeat once per operation world)]\n"
      "    [--cc-render-thread 0|1] [--cc-pom off|low|high|0|1 (default off; requires Core Critical Vulkan and --cc-lighting normal)]\n"
      "    [--cc-draw-distance 800|1200|1600|2400|3200 (default 800)]\n"
      "    [--cc-lens-flare 0|1 (development override; default follows dynamic lighting)]\n"
      "    [--cc-flare-style VALUE (deprecated, ignored)]\n"
      "    [--cc-mech-normals off|light|normal|strong|ultra (default light)]\n"
      "    [--cc-vsync 0|1 (default 1)] [--cc-performance-monitor 0|1 (default 0)]\n"
      "    [--cc-controller FILE] (launcher-exported controller profile)\n"
      "    [--cc-input FILE] (launcher-exported extended mouse and combo bindings)\n"
      "    [--pack-library DIR] (the library's visuals.txt selects the packs' visuals, first listed wins)\n"
      "    [--launcher-ticks] (load saved IA/MP gameplay ticks at the normal main menu)\n"
      "    [--content-report --install DIR --write-dir DIR --pack-library DIR [--cc-hud original|core-critical] [--entry ID] [--game-mode single|network] [--cc-hud-artwork DIR]...] (JSON inventory, then exit)\n"
      "    [--windowed] [--cc-vulkan | --cc-vulkan-wsi] [--cc-aa MODE] [--cc-af LEVEL] [--original] [--import | --no-import] [--no-launcher] [--status] [--setup] [--launcher-shot F [--launcher-screen S]] [--debug-camera] [--wide-menus | --no-wide-menus] [--raw-mouse | --no-raw-mouse] [--mod NAME]... [--no-mods] [--mods] [--entry ID [--entry-play | --entry-ia | --entry-mission WORLD N [--edit]]] [--entry-pilot NAME] [--open-mods [--mods-entry ID] | --open-chooser ID [--chooser-failed CODE] | --open-ia] [--from-chooser] [--check-mod DIR] [--check-stock-shares DIR --install STOCK] [--check-mech-source SOURCE --install STOCK] [--mod-report DIR] [--build-anim DIR] [--make-starter mech|weapon|translation|mission|salvage] [--reference FILE] [--editor-guide FILE] [--pick PATH] [--save-pick PATH] [--patch ZIP|DIR] [--vfw-helper EXE | --no-vfw-helper] [--hd-movie NAME PATH]... [--briefing c1m2] [--click N[:M]] [--click-at X,Y@N]... [--mouse-at X,Y@N[c]]... [--then ...] [--click-players X,Y@N/P]... [--click-sessions X,Y@N/S]... [--click-return X,Y@N]... [--walk] [--tap DIK@N[:M]]... [--frames N] [--frame-ms N] [--variable-step] [--step-log FILE] [--frame-times N] [--seed N] [--window WxH] [--nosound] [--hidden] [--verbose]\n"
      "    [--benchmark DEF.json --benchmark-scene ID --benchmark-out DIR]\n"
      "    [--benchmark-strict [--benchmark-strict-capture TICK]]\n"
      "    [--arena SETUP.json --seed N --frame-ms N [--arena-record-every-update]] [--replay MATCH.jsonl] [--replay3d MATCH.jsonl]\n"
      "    [-nofmv] [-seasick] [-cdN]\n"
      "See docs/program.md.\n");
}

bool parse(int argc, char** argv, Args& a) {
  bool later = false;
  bool deprecated_flare_style = false;
  for (int i = 1; i < argc; ++i) {
    const std::string s = argv[i];
    auto next = [&](int n) { return i + n < argc; };
    if (s == "--help" || s == "-h") return usage(), false;
    // --then (ours, checks): the scripted input after it is for the run after
    // the next restart (sdl_restart.h keeps it and drops what stood before).
    if (s == "--then") { later = true; continue; }
    if (later && (s == "--click-at" || s == "--tap" || s == "--mouse-at") && next(1)) { ++i; continue; }
    bool parsed_common_option = true;
    if (s == "--version") {  // ours: the build, and (on Windows) that every DLL it needs loaded
      std::printf("mw3 (MechWarrior 3 rebuild) %s\n", mw3_version_tag + 20);
      std::exit(0);
    }
    else if (s == "--install" && next(1)) a.install = argv[++i];
    else if (s == "--indeo-codec" && next(1)) a.indeo_codec = argv[++i];
    else if (s == "--assets" && next(1)) a.assets.emplace_back(argv[++i]);
    else if (s == "--write-dir" && next(1))
      cc_mw3_re::frame_trace::apply_explicit_write_dir(a.write_dir, a.write_dir_explicit, argv[++i]);
    else if (s == "--pack-library") {
      if (!next(1) || !argv[i + 1][0] || std::string(argv[i + 1]).rfind("--", 0) == 0) {
        MW3_LOG(E, "mw3: --pack-library requires a folder\n");
        return false;
      }
      a.pack_library = argv[++i];
    }
    else if (s == "--mod" && next(1)) a.mods.emplace_back(argv[++i]), a.mods_given = true;
    else if (s == "--no-mods") a.no_mods = true;
    else if (s == "--entry" && next(1)) a.entry = argv[++i];
    else if (s == "--entry-pilot" && next(1)) a.entry_pilot = argv[++i];
    // --entry-mission WORLD N [--edit] (MODS's MISSIONS): --entry-test and --entry-edit are its old names.
    else if ((s == "--entry-test" || s == "--entry-mission") && next(2)) a.entry_test_world = argv[++i], a.entry_test_number = std::atoi(argv[++i]);
    else if (s == "--entry-edit" && next(2)) a.entry_test_world = argv[++i], a.entry_test_number = std::atoi(argv[++i]), a.entry_edit = true;
    else if (s == "--edit") a.entry_edit = true;
    else if (s == "--mods-entry" && next(1)) a.mods_entry = argv[++i];
    else if (s == "--entry-play") a.entry_play = true;
    else if (s == "--entry-ia") a.entry_ia = true;
    else if (s == "--entry-mp") a.entry_mp = true;
    else if (s == "--open-mp") a.open_mp = true;
    else if (s == "--open-mods") a.open_mods = true;
    else if (s == "--open-ia") a.open_ia = true;
    else if (s == "--restarted") a.restarted = true;
    else if (s == "--launcher-ticks") a.launcher_ticks = true;
    else if (s == "--launcher-stock") a.launcher_stock = true;
    else if (s == "--open-campaign") a.open_campaign = true;
    else if (s == "--open-training") a.open_training = true;
    else if (s == "--open-chooser" && next(1)) a.open_chooser = true, a.chooser_entry = argv[++i];
    else if (s == "--chooser-failed" && next(1)) a.chooser_failed = argv[++i];
    else if (s == "--from-chooser") a.from_chooser = true;
    else if (s == "--mods") a.list_mods = true;
    else if (s == "--check-stock-shares" && next(1)) a.check_stock_shares = argv[++i];
    else if (s == "--check-mech-source" && next(1)) a.check_mech_source = argv[++i];
    else if (s == "--check-mod" && next(1)) a.check_mod = argv[++i];
    else if (s == "--valve-map" && next(1)) a.valve_map = argv[++i];
    else if (s == "--mod-report" && next(1)) a.mod_report = argv[++i];
    else if (s == "--build-anim" && next(1)) a.build_anim = argv[++i];
    else if (s == "--make-starter" && next(1)) a.make_starter = argv[++i];
    else if (s == "--reference" && next(1)) a.reference = argv[++i];
    else if (s == "--editor-guide" && next(1)) a.editor_guide = argv[++i];
    else if (s == "--pick" && next(1)) a.pick = argv[++i];
    else if (s == "--save-pick" && next(1)) a.save_pick = argv[++i];
    else if (s == "--mission" && next(1)) a.mission = argv[++i];
    else if (s == "--fly" && next(1)) a.mission = argv[++i], a.fly = true;
    else if (s == "--variant" && next(1)) a.variant = argv[++i];
    else if (s == "--dialog" && next(2)) a.dialog_file = argv[++i], a.dialog_name = argv[++i];
    else if (s == "--movie" && next(1)) a.movie = argv[++i];
    else if (s == "--shot" && next(1)) a.shot = argv[++i];
    else if (s == "--shot-frame" && next(1)) a.shot_frame = std::atoi(argv[++i]);
    else if (s == "--shot-any") a.shot_any = true;
    else if (s == "--shot-series" && next(1)) a.shot_series = std::atoi(argv[++i]);
    else if (s == "--frame-times" && next(1)) a.frame_times = std::atoi(argv[++i]);
    else if (s == "--fire" && next(1)) a.fire = std::atoi(argv[++i]);
    else if (s == "--fire-group" && next(1)) a.fire_group = std::atoi(argv[++i]);
    else if (s == "--objectives" && next(1)) a.objectives = std::atoi(argv[++i]);
    else if (s == "--hurt" && next(1)) std::sscanf(argv[++i], "%f@%d", &a.hurt, &a.hurt_at);
    else if (s == "--win" && next(1)) a.win = std::atoi(argv[++i]);
    else if (s == "--lose" && next(1)) a.lose = std::atoi(argv[++i]);
    else if (s == "--lab-mech" && next(1)) a.lab_mech = std::atoi(argv[++i]);
    else if (s == "--frames" && next(1)) a.frames = std::atoi(argv[++i]);
    else if (s == "--host") a.net_host = true;
    else if (s == "--join" && next(1)) a.net_join = argv[++i];
    else if (s == "--net-name" && next(1)) a.net_name = argv[++i];
    else if (s == "--net-port" && next(1)) a.net_port = std::atoi(argv[++i]);
    else if (s == "--net-bind" && next(1)) a.net_bind = argv[++i];
    else if (s == "--net-wait" && next(1)) a.net_wait = std::atoi(argv[++i]);
    else if (s == "--net-minutes" && next(1)) a.net_minutes = std::atoi(argv[++i]);
    else if (s == "--net-seconds" && next(1)) a.net_seconds = std::atoi(argv[++i]);
    else if (s == "--net-kill-at" && next(1)) a.net_kill_at = std::atoi(argv[++i]);
    else if (s == "--fire-probe") a.fire_probe = true;
    else if (s == "--blur-ingame" && next(1)) std::sscanf(argv[++i], "%d:%d", &a.blur[0], &a.blur[1]);
    else if (s == "--net-walk" && next(1)) std::sscanf(argv[++i], "%d,%d", &a.net_walk[0], &a.net_walk[1]);
    else if (s == "--net-drive" && next(1)) a.net_drive = std::strtoll(argv[++i], nullptr, 10);
    else if (s == "--net-soak") a.net_soak = true;
    else parsed_common_option = false;
    // Split at the arena options to stay below MSVC's else-if nesting limit.
    if (parsed_common_option) continue;
    if (s == "--arena-record-every-update") a.arena_record_every_update = true;
    else if (sdlfe::parse_watch_option(a.watch, argc, argv, &i)) continue;
    else if (s == "--net-staged" && next(1)) a.net_staged = std::atoi(argv[++i]) != 0;
    else if (s == "--net-ahead" && next(1)) a.net_ahead = std::strtof(argv[++i], nullptr);
    else if (s == "--net-discovery" && next(1)) a.net_discovery = std::atoi(argv[++i]);
    else if (s == "--net-lan" && next(1)) a.net_lan = argv[++i];
    else if (s == "--net-upnp" && next(1)) a.net_upnp = argv[++i];
    else if (s == "--net-say" && next(1)) {
      const std::string v = argv[++i];
      const size_t atpos = v.rfind('@');
      a.net_say = v.substr(0, atpos), a.net_say_at = atpos == std::string::npos ? 1 : std::atoi(v.c_str() + atpos + 1);
    }
    else if (s == "--campaign-chain" && next(1)) a.chain = argv[++i];
    else if (s == "--action-chain" && next(1)) a.modes = argv[++i];
    else if (s == "--frame-ms" && next(1)) a.frame_ms = std::atoi(argv[++i]);
    else if (s == "--step-log" && next(1)) a.step_log = argv[++i];
    else if (s == "--variable-step") mech3::set_fixed_step_enabled(false);
    else if (s == "--seed" && next(1)) {
      const char* value = argv[++i];
      char* end = nullptr;
      a.seed = std::strtoll(value, &end, 10);
      a.seed_valid = end != value && !*end;
    } else if (s == "--window" && next(1)) {
      const std::string_view value = argv[++i];
      const auto* end = value.data() + value.size();
      const auto [separator, width_error] = std::from_chars(value.data(), end, a.win_w);
      if (width_error == std::errc{} && separator != end && *separator == 'x') {
        const auto [height_end, height_error] = std::from_chars(separator + 1, end, a.win_h);
        a.window_valid = height_error == std::errc{} && height_end == end &&
                         a.win_w > 0 && a.win_h > 0;
      } else {
        a.window_valid = false;
      }
      a.window_given = true;
    }
    else if (s == "--nosound") a.nosound = true;
    else if (s == "--walk") a.walk = true;
    else if (s == "--briefing" && next(1)) a.briefing = argv[++i];
    else if (s == "--click-at" && next(1)) {
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d", &c.x, &c.y, &c.frame) == 3) a.clicks_at.push_back(c);
    }
    else if (s == "--mouse-at" && next(1)) {
      Args::MouseAt m{};
      char c = 0;
      if (std::sscanf(argv[++i], "%d,%d@%d%c", &m.x, &m.y, &m.frame, &c) >= 3) m.click = c == 'c', a.mouse_at.push_back(m);
    }
    else if (s == "--click-sessions" && next(1)) {  // X,Y@N/S: N frames after the connection screen first lists S games
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d/%d", &c.x, &c.y, &c.frame, &c.sessions) == 4 && c.sessions > 0)
        a.clicks_at.push_back(c);
    }
    else if (s == "--click-players" && next(1)) {  // X,Y@N/P: N frames after the session first holds P players
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d/%d", &c.x, &c.y, &c.frame, &c.players) == 4 && c.players > 0)
        a.clicks_at.push_back(c);
    }
    else if ((s == "--tap-ingame" || s == "--hold-ingame") && next(1)) {  // DIK@N[:M] / N:M (the left button), each game's frames
      const bool hold = s == "--hold-ingame";
      const char* v = argv[++i];
      const char* at = hold ? v - 1 : std::strchr(v, '@');
      const char* c = at ? std::strchr(at + 1, ':') : nullptr;
      if (at) a.taps.push_back({std::atoi(at + 1), c ? std::atoi(c + 1) : std::atoi(at + 1) + 1,
                                hold ? -1 : static_cast<int>(std::strtol(v, nullptr, 0)), 1});
    }
    else if (s == "--hover-at" && next(1)) {  // X,Y@N: the cursor there at frame N, no click (a rollover)
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d", &c.x, &c.y, &c.frame) == 3) c.hover = 1, a.clicks_at.push_back(c);
    }
    else if (s == "--click-ingame" && next(1)) {  // X,Y@N: N frames into each game the menus start
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d", &c.x, &c.y, &c.frame) == 3) c.ingame = 1, a.clicks_at.push_back(c);
    }
    else if (s == "--click-return" && next(1)) {  // X,Y@N: N frames after each return to the lobby from a game
      Args::ClickAt c{};
      if (std::sscanf(argv[++i], "%d,%d@%d", &c.x, &c.y, &c.frame) == 3) c.back = 1, a.clicks_at.push_back(c);
    }
    else if (s == "--tap" && next(1)) {
      const char* v = argv[++i];
      const char* at = std::strchr(v, '@');
      const char* c = at ? std::strchr(at, ':') : nullptr;
      if (at) a.taps.push_back({std::atoi(at + 1), c ? std::atoi(c + 1) : std::atoi(at + 1) + 1,
                                static_cast<int>(std::strtol(v, nullptr, 0))});
    }
    else if (s == "--click" && next(1)) {
      const char* v = argv[++i];
      a.click = std::atoi(v);
      const char* c = std::strchr(v, ':');
      a.click_up = c ? std::atoi(c + 1) : a.click + 3;
    }
    else if (s == "--hidden") a.hidden = true;
    else if (s == "--windowed") a.windowed = true;
    else if (s == "--no-import") a.no_import = true;
    else if (s == "--cc-vulkan") a.backend = sdlfe::RendererBackend::core_critical_dxgi, a.no_launcher = true;
    else if (s == "--cc-hud" && next(1)) a.hud.mode = argv[++i], a.hud_mode_given = true;
    else if (s == "--cc-hud-artwork" && next(1)) a.hud.artwork.emplace_back(argv[++i]), a.hud_artwork_given = true;
    else if (s == "--cc-menu-background" && next(1)) a.hud.menu_background = argv[++i];
    else if (s == "--cc-menu-background-renderer" && next(1)) {
      a.hud.menu_background_renderer = argv[++i];
      if (a.hud.menu_background_renderer != "cpu" && a.hud.menu_background_renderer != "gpu")
        return false;
    }
    else if (s == "--cc-menu-observe") a.hud.observe_menu = true;
    else if (s == "--cc-hud-text" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") return false;
      a.hud.text = value == "1", a.hud_text_given = true;
    }
    else if (s == "--cc-vulkan-wsi") a.backend = sdlfe::RendererBackend::core_critical_wsi, a.no_launcher = true;
    else if (s == "--cc-controller" && next(1)) a.controller_profile = argv[++i];
    else if (s == "--cc-controller") return false;
    else if (s == "--cc-input") {
      if (!next(1) || !argv[i + 1][0] || std::string_view(argv[i + 1]).substr(0, 2) == "--") {
        std::fprintf(stderr, "mw3: --cc-input requires a file path\n");
        return false;
      }
      a.input_bindings = argv[++i];
    }
    else if (s == "--cc-aa" && next(1)) a.quality.antialiasing = argv[++i];
    else if (s == "--cc-af" && next(1)) a.quality.anisotropy = argv[++i];
    else if (s == "--cc-lens-flare") {
      if (!next(1) || (std::string_view(argv[i + 1]) != "0" && std::string_view(argv[i + 1]) != "1")) {
        std::fprintf(stderr, "--cc-lens-flare supports 0 or 1\n");
        return false;
      }
      a.cc_assets.lens_flare_explicit = true;
      a.cc_assets.lens_flare = std::string_view(argv[++i]) == "1";
    }
    else if (s == "--cc-flare-style") {
      if (!next(1) || !argv[i + 1][0] || argv[i + 1][0] == '-') {
        std::fprintf(stderr, "mw3: --cc-flare-style requires a value\n");
        return false;
      }
      ++i;
      if (!deprecated_flare_style) {
        std::fprintf(stderr, "mw3: --cc-flare-style is deprecated and ignored\n");
        deprecated_flare_style = true;
      }
    }
    else if (s == "--cc-mech-normals" && next(1)) {
      a.cc_assets.mech_normals = argv[++i];
      const auto &level = a.cc_assets.mech_normals;
      const bool known_level = level == "off" || level == "light" || level == "normal" ||
                               level == "strong" || level == "ultra";
      if (!known_level) {
        std::fprintf(stderr, "--cc-mech-normals supports off, light, normal, strong or ultra\n");
        return false;
      }
    }
    else if (s == "--cc-draw-distance") {
      if (!next(1)) {
        std::fprintf(stderr, "--cc-draw-distance requires 800, 1200, 1600, 2400 or 3200\n");
        return false;
      }
      if (!sdlfe::parse_draw_distance(argv[++i], &a.quality.draw_distance)) {
        std::fprintf(stderr, "--cc-draw-distance supports only 800, 1200, 1600, 2400 or 3200\n");
        return false;
      }
    }
    else if (s == "--cc-textures" && next(1)) a.cc_assets.textures = argv[++i];
    else if (s == "--cc-lighting" && next(1)) a.cc_assets.lighting = argv[++i];
    else if (s == "--cc-pom") {
      if (!next(1)) {
        std::fprintf(stderr, "--cc-pom requires off, low, high, 0, or 1\n");
        return false;
      }
      const std::string value = argv[++i];
      if (value == "0" || value == "off") {
        a.cc_assets.pom = false;
        a.cc_assets.pom_quality = 0;
      } else if (value == "low") {
        a.cc_assets.pom = true;
        a.cc_assets.pom_quality = 1;
      } else if (value == "1" || value == "high") {
        a.cc_assets.pom = true;
        a.cc_assets.pom_quality = 2;
      } else {
        std::fprintf(stderr, "--cc-pom supports off, low, high, 0, or 1\n");
        return false;
      }
    }
    else if (s == "--cc-fog-distance" && next(1)) {
      const std::string_view value = argv[++i];
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                          a.quality.fog_distance);
      if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
          a.quality.fog_distance > 3200) {
        std::fprintf(stderr, "mw3: --cc-fog-distance expects 0..3200\n");
        return false;
      }
    }
    else if (s == "--cc-render-thread" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-render-thread supports 0 or 1\n");
        return false;
      }
      a.cc_assets.render_thread = value == "1";
    } else if (s == "--cc-geometry" && next(1))
      a.cc_assets.geometry = argv[++i];
    else if (s == "--cc-terrain-detail" && next(1))
      a.cc_assets.terrain_detail.push_back(argv[++i]);
    else if (s == "--cc-geometry-debug" && next(1)) {
      if (std::string(argv[++i]) != "normals") {
        std::fprintf(stderr,"--cc-geometry-debug supports normals\n");
        return false;
      }
      a.cc_assets.geometry_debug_normals = true;
    }
    else if (s == "--cc-sun" && next(2)) {
      a.cc_assets.sun_explicit = true;
      a.cc_assets.sun_azimuth = argv[++i], a.cc_assets.sun_elevation = argv[++i];
    } else if (s == "--cc-sun-test") {
      if (!next(3) || !sdlfe::parse_sun_test_values({argv[i + 1], argv[i + 2], argv[i + 3]})) {
        std::fprintf(stderr, "mw3: %s\n", sdlfe::sun_test_usage);
        return false;
      }
      a.cc_assets.sun_test_explicit = true;
      a.cc_assets.sun_test_strength = argv[++i];
      a.cc_assets.sun_test_ambient = argv[++i];
      a.cc_assets.sun_test_disc_degrees = argv[++i];
    } else if (s == "--cc-display-mode") {
#ifdef MW3_GAME_DIR
      const std::string_view value = next(1) ? argv[++i] : "";
      if (value == "hdr") a.cc_assets.display_mode = sdlfe::DisplayMode::hdr;
      else if (value == "sdr") a.cc_assets.display_mode = sdlfe::DisplayMode::sdr;
      else if (value == "auto") a.cc_assets.display_mode = sdlfe::DisplayMode::automatic;
      else {
        std::fprintf(stderr, "--cc-display-mode supports hdr, sdr or auto\n");
        return false;
      }
#else
      std::fprintf(stderr, "--cc-display-mode requires a development build\n");
      return false;
#endif
    } else if (s == "--cc-world-scale") {
#ifdef MW3_GAME_DIR
      const std::string_view value = next(1) ? argv[++i] : "";
      unsigned world_scale_percent = 100;
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                          world_scale_percent);
      if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
          world_scale_percent < 50 || world_scale_percent > 100) {
        std::fprintf(stderr, "--cc-world-scale supports an integer from 50 to 100\n");
        return false;
      }
      a.cc_assets.world_scale_percent = world_scale_percent;
#else
      std::fprintf(stderr, "--cc-world-scale requires a development build\n");
      return false;
#endif
    } else if (s == "--cc-hemisphere") {
      if (!next(1)) {
        std::fprintf(stderr, "--cc-hemisphere supports on or off\n");
        return false;
      }
      const std::string value = argv[++i];
      if (value != "on" && value != "off") {
        std::fprintf(stderr, "--cc-hemisphere supports on or off\n");
        return false;
      }
      a.cc_assets.hemisphere_explicit = true;
      a.cc_assets.hemisphere = value == "on";
    } else if (s == "--cc-hemisphere-gains") {
      if (!next(2)) {
        std::fprintf(stderr, "--cc-hemisphere-gains takes two numbers from 0 to 8\n");
        return false;
      }
      float gains[2]{};
      for (float &gain : gains) {
        const char *value = argv[++i];
        char *end = nullptr;
        const double parsed = std::strtod(value, &end);
        if (end == value || *end != '\0' || !std::isfinite(parsed) ||
            parsed < 0.0 || parsed > 8.0) {
          std::fprintf(stderr, "--cc-hemisphere-gains takes two numbers from 0 to 8\n");
          return false;
        }
        gain = static_cast<float>(parsed);
      }
      a.cc_assets.hemisphere_gains_explicit = true;
      a.cc_assets.hemisphere_sky_gain = gains[0];
      a.cc_assets.hemisphere_ground_gain = gains[1];
    } else if (s == "--cc-dynamic-lighting" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-dynamic-lighting supports 0 or 1\n");
        return false;
      }
      a.cc_assets.dynamic_lighting_explicit = true;
      a.cc_assets.dynamic_lighting = value == "1";
    } else if (s == "--cc-sun-shadows" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-sun-shadows supports 0 or 1\n");
        return false;
      }
      a.cc_assets.sun_shadows_explicit = true;
      a.cc_assets.sun_shadows = value == "1";
    } else if (s == "--cc-vsync" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-vsync supports 0 or 1\n");
        return false;
      }
      a.cc_assets.vsync_explicit = true;
      a.cc_assets.vsync = value == "1";
    } else if (s == "--cc-water-detail" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-water-detail supports 0 or 1\n");
        return false;
      }
      a.cc_assets.water_detail_explicit = true;
      a.cc_assets.water_detail = value == "1";
    } else if (s == "--cc-missile-exhaust" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-missile-exhaust supports 0 or 1\n");
        return false;
      }
      a.cc_assets.missile_exhaust_explicit = true;
      a.cc_assets.missile_exhaust = value == "1";
    } else if (s == "--cc-performance-monitor" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-performance-monitor supports 0 or 1\n");
        return false;
      }
      a.cc_assets.performance_monitor_explicit = true;
      a.cc_assets.performance_monitor = value == "1";
    } else if (s == "--cc-enhanced-explosions") {
      if (!a.cc_assets.enhanced_explosions_catalog.empty()) {
        std::fprintf(stderr, "--cc-enhanced-explosions may only be specified once\n");
        return false;
      }
      if (!next(1) || !argv[i + 1][0] || argv[i + 1][0] == '-') {
        std::fprintf(stderr, "--cc-enhanced-explosions requires a catalog path\n");
        return false;
      }
      a.cc_assets.enhanced_explosions_catalog = argv[++i];
    } else if (s == "--cc-blast-sheets" && next(1)) {
      a.cc_assets.blast_sheets = argv[++i];
    } else if (s == "--cc-night-visibility" && next(1)) {
      const std::string value = argv[++i];
      if (value != "off" && value != "low" && value != "medium" && value != "high") {
        std::fprintf(stderr, "--cc-night-visibility supports off, low, medium or high\n");
        return false;
      }
      a.cc_assets.night_visibility = value;
    } else if (s == "--cc-daytime-lighting" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-daytime-lighting requires 0 or 1\n");
        return false;
      }
      a.cc_assets.daytime_lighting = value == "1";
    } else if (s == "--cc-world-rain" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-world-rain supports 0 or 1\n");
        return false;
      }
      a.cc_assets.world_rain_explicit = true;
      a.cc_assets.world_rain = value == "1";
    } else if (s == "--cc-canopy-drops" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-canopy-drops supports 0 or 1\n");
        return false;
      }
      a.cc_assets.canopy_drops = value == "1";
    } else if (s == "--cc-cloud-detail" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-cloud-detail supports 0 or 1\n");
        return false;
      }
      a.cc_assets.cloud_detail_explicit = true;
      a.cc_assets.cloud_detail = value == "1";
    } else if (s == "--cc-effect-lights" && next(1)) {
      a.cc_assets.effect_lights = true;
      a.cc_assets.effect_light_catalog = argv[++i];
    } else if (s == "--cc-fixture-lights" && next(1)) {
      const std::string value = argv[++i];
      if (value != "0" && value != "1") {
        std::fprintf(stderr, "--cc-fixture-lights supports 0 or 1\n");
        return false;
      }
      a.cc_assets.fixture_lights = value == "1";
    } else if (s == "--cc-mech-headlights" && next(2)) {
      a.cc_assets.mech_headlights = true;
      a.cc_assets.stock_headlights = argv[++i];
      a.cc_assets.headlight_bindings = argv[++i];
    } else if (s == "--cc-thor-socket") {
      std::string error;
      if (!cc_mw3_re::thor_socket::parse_cli_option(argc, argv, &i, a.cc_assets.thor_socket, &error)) {
        std::fprintf(stderr, "mw3: %s\n", error.c_str());
        return false;
      }
    } else if (s == "--cc-environment-pack" && next(1)) {
      a.cc_assets.environment_packs.push_back(argv[++i]);
    } else if (s == "--cc-environment-packs-explicit") {
      a.cc_assets.environment_packs_explicit = true;
    } else if (s == "--cc-skin-bindings" && next(1)) {
      try {
        std::ifstream input(std::filesystem::u8path(argv[++i]), std::ios::binary);
        if (!input) throw std::runtime_error("Cannot open prepared skin binding index");
        const auto bindings = platform::prepared::read_skin_bindings(input);
        for (const auto& binding : bindings)
          a.cc_assets.skins.push_back({binding.chassis, std::to_string(binding.lod), binding.path,
                                      static_cast<int32_t>(binding.index)});
      } catch (const std::exception& error) {
        std::fprintf(stderr, "Prepared skin bindings fallback: %s; using primary textures\n", error.what());
      }
    } else if (s == "--cc-skin-catalog" && next(1)) {
      a.cc_assets.skin_catalog = argv[++i];
    } else if (s == "--cc-model-skin" && next(4)) {
      sdlfe::PreparedSkinBinding binding;
      binding.chassis = argv[++i], binding.lod = argv[++i];
      const std::string index = argv[++i];
      const bool index_is_digits =
          !index.empty() && index.size() <= 3 && index.find_first_not_of("0123456789") == std::string::npos;
      if (!index_is_digits) {
        std::fprintf(stderr, "Invalid --cc-model-skin index: expected an integer from 1 to 7 "
                             "(retail B-H)\n");
        return false;
      }
      binding.index = std::atoi(index.c_str());
      // Explicit bindings cover retail B-H (1-7), as in the compact binding index.
      // The primary set (0) comes from --cc-model; catalogue identities are negative
      // and come from --cc-skin-catalog, independently of the original skin rows.
      if (binding.index < 1 || binding.index > 7) {
        std::fprintf(stderr, "Invalid --cc-model-skin index: expected 1-7 (retail B-H); "
                             "use --cc-skin-catalog for catalogue skins\n");
        return false;
      }
      if (binding.lod != "0" && binding.lod != "1") {
        std::fprintf(stderr, "Invalid --cc-model-skin LOD: expected 0 or 1\n");
        return false;
      }
      binding.path = argv[++i];
      a.cc_assets.skins.push_back(std::move(binding));
    } else if (s == "--cc-model-materials" && next(3)) {
      sdlfe::PreparedMaterialBinding binding;
      binding.chassis = argv[++i], binding.lod = argv[++i],
      binding.path = argv[++i];
      a.cc_assets.materials.push_back(std::move(binding));
    } else if (s == "--cc-model-normals" && next(3)) {
      sdlfe::PreparedNormalBinding binding;
      binding.chassis = argv[++i], binding.lod = argv[++i], binding.path = argv[++i];
      a.cc_assets.normals.push_back(std::move(binding));
    } else if (s == "--cc-model" && next(4)) {
      sdlfe::PreparedModelBinding binding;
      binding.chassis = argv[++i], binding.lod = argv[++i];
      binding.mesh = argv[++i], binding.textures = argv[++i];
      a.cc_assets.models.push_back(std::move(binding));
    } else if (s == "--no-launcher")
      a.no_launcher = true;
    else if (s == "--choose-files") a.choose_files = true;
    else if (s == "--launcher-shot" && next(1)) a.launcher_shot = argv[++i];
    else if (s == "--launcher-screen" && next(1)) a.launcher_screen = argv[++i];
    else if (s == "--status") a.status = true;
    else if (s == "--setup") {
      a.setup = true;
      // A launcher's ask (2026-11-25): its verb, its argument, and a --folder with its folder.
      const std::string verb = next(1) ? argv[i + 1] : "";
      const int with = verb == "--describe" || verb == "--search" || verb == "--copies" ? 1
                       : verb == "--look" || verb == "--install" || verb == "--add" || verb == "--first-run" ? 2 : 0;
      if (with && next(with)) {
        for (int k = 1; k <= with; ++k) a.setup_ask.push_back(argv[i + k]);
        i += with;
        if (next(2) && std::strcmp(argv[i + 1], "--folder") == 0) a.setup_ask.push_back(argv[i + 1]), a.setup_ask.push_back(argv[i + 2]), i += 2;
      }
      // Any other first word the kit takes for a verb (a newer launcher's, e.g. --shared) is the kit's to refuse
      // ("not a setup this game answers"), never this game's find screen opening (2026-11-28).
      else if (!with && rekit::sdl::serves_setup({verb})) a.setup_ask.push_back(verb), ++i;
    }
    else if (s == "--ready-file" && next(1)) a.ready_file = argv[++i];
    else if (s == "--other-write-dir" && next(1)) a.other_write_dir = argv[++i];
    else if (s == "--other-install" && next(1)) a.other_install = argv[++i];
    else if (s == "--wide-menus") a.wide_menus = 1;
    else if (s == "--precise-mouse") a.precise_mouse = 1;
    else if (s == "--no-precise-mouse") a.precise_mouse = 0;
    else if (s == "--gyro-aim") a.gyro_aim = 1;
    else if (s == "--no-gyro-aim") a.gyro_aim = 0;
    else if (s == "--gyro-aim-while-held") a.gyro_aim = 2;
    else if (s == "--gyro-speed" && next(1)) a.gyro_speed = static_cast<float>(std::atof(argv[++i]));
    else if (s == "--mouse-vector") a.mouse_vector = 1;
    else if (s == "--no-mouse-vector") a.mouse_vector = 0;
    else if (s == "--lab-drag") a.lab_drag = 1;
    else if (s == "--no-lab-drag") a.lab_drag = 0;
    else if (s == "--turret-pitch") a.turret_pitch = 1;
    else if (s == "--no-turret-pitch") a.turret_pitch = 0;
    else if (s == "--fixed-clock") a.fixed_clock = 1;
    else if (s == "--no-fixed-clock") a.fixed_clock = 0;
    else if (s == "--no-blend") fclock::state().blend = false;
    else if (s == "--no-aim-preview") fclock::state().preview = false;  // ours (BT-50)  // ours (BT-49): the fixed clock's steps drawn as they are
    else if (s == "--blend-at" && next(1)) fclock::state().blend_at = static_cast<float>(std::atof(argv[++i]));
    else if (s == "--step-state" && next(1)) a.step_state = std::atoi(argv[++i]);
    else if (s == "--fight-report" && next(1)) a.fight_report = static_cast<float>(std::atof(argv[++i]));
    else if (s == "--pin-start") a.pin_start = true;
    else if (s == "--debug-camera") a.debug_camera = true;
    else if (s == "--no-wide-menus") a.wide_menus = 0;
    else if (s == "--raw-mouse") a.raw_mouse = 1;
    else if (s == "--no-raw-mouse") a.raw_mouse = 0;
    else if (s == "--original") a.play_original = true;
    else if (s == "--import") a.force_import = true;
    else if (s == "--patch" && next(1)) a.patch = argv[++i];
    else if (s == "--install-from" && next(1)) a.install_from = argv[++i];
    else if (s == "--install-to" && next(1)) a.install_to = argv[++i];
    else if (s == "--vfw-helper" && next(1)) a.vfw_helper = argv[++i];
    else if (s == "--no-vfw-helper") a.vfw_helper = "-";
    else if (s == "--hd-movie" && next(2)) {
      std::string name = argv[++i];
      std::transform(name.begin(), name.end(), name.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      a.hd_movies[name] = argv[++i];
    }
    else if (s == "--verbose") a.verbose = true;
    else if (s == "--pos" && next(3)) {
      for (float& v : a.pos) v = std::strtof(argv[++i], nullptr);
      a.have_pos = true;
    } else if (s == "--field-base-ahead" && next(1)) {
      a.vehicle_ahead = std::strtof(argv[++i], nullptr);
      a.field_base_fixture = true;
    } else if (s == "--vehicle-ahead" && next(1)) {
      a.vehicle_ahead = std::strtof(argv[++i], nullptr);
    } else if (s == "--turret-ahead" && next(1)) {
      a.turret_ahead = std::strtof(argv[++i], nullptr);
    } else if (s == "--mech-ahead" && next(1)) {
      a.mech_ahead = std::strtof(argv[++i], nullptr);
    } else if (s == "--vehicle-hold") {
      a.vehicle_hold = true;
    } else if (s == "--look" && next(2)) {
      for (float& v : a.look) v = std::strtof(argv[++i], nullptr);
    } else if (s.size() > 1 && s[0] == '-' && s[1] != '-') {
      a.original += " " + s;  // the exe's own switches (startup.md, Command line)
    } else if (s[0] != '-' && a.install.empty()) {
      a.install = s;
    } else {
      std::fprintf(stderr, "mw3: unknown argument %s\n", s.c_str());
      return usage(), false;
    }
  }
  // --replay and --arena (ours, #287, #289): the other options given, for
  // what each refuses (exit 2 before anything starts; watch_launch.h).
  mech3::replay::ReplayFlags replay;
  replay.arena = !a.watch.arena_path.empty(), replay.host = a.net_host, replay.join = !a.net_join.empty();
  replay.net_upnp = !a.net_upnp.empty(), replay.mission = !a.mission.empty(), replay.fly = a.fly;
  replay.replay = !a.watch.replay_path.empty(), replay.replay3d = !a.watch.replay3d_path.empty();
  replay.play_original = a.play_original;
  if (a.arena_record_every_update && a.watch.arena_path.empty()) {
    std::fprintf(stderr, "mw3: --arena-record-every-update requires --arena\n");
    return false;
  }
  mech3::arena::Flags arena;
  arena.record_every_update = a.arena_record_every_update;
  arena.host = a.net_host, arena.join = !a.net_join.empty(), arena.net_upnp = !a.net_upnp.empty();
  arena.original = a.play_original, arena.mission = !a.mission.empty();
  arena.net_minutes = a.net_minutes > 0, arena.net_soak = a.net_soak, arena.net_drive = a.net_drive >= 0;
  arena.frames = a.frames > 0, arena.seed = a.seed >= 0, arena.frame_ms = a.frame_ms > 0;
  arena.fire = a.fire > 0, arena.net_walk = a.net_walk[1] > 0, arena.net_ahead = a.net_ahead > 0;
  arena.briefing = !a.briefing.empty(), arena.lab_mech = a.lab_mech >= 0;
  if (!sdlfe::check_watch_options(a.watch, replay, arena, &a.mission, &a.nosound)) return false;
  // --lab-mech alone (ours): the lab is reached from c1m2's briefing (MECHLAB,
  // which Op 1 Mission 1 greys), so it takes that route and clicks MECHLAB.
  if (a.lab_mech >= 0 && a.briefing.empty() && a.mission.empty()) {
    a.briefing = "c1m2";
    a.clicks_at.push_back({2500, 300, 435, 1});  // MECHLAB (the briefing: one block)
  }
  return true;
}

// mw3.cfg in the write dir: install=DIR and assets=DIR lines.
void read_config(const std::string& dir, Args& a) {
  std::ifstream f(dir + "/mw3.cfg");
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("install=", 0) == 0) a.cfg_install = zutl::path_from_config(line.substr(8));
    else if (line.rfind("mw1_game=", 0) == 0) a.cfg_mw1_game = zutl::path_from_config(line.substr(9));
    else if (line.rfind("assets=", 0) == 0) a.assets.push_back(line.substr(7));
    else if (line.rfind("cc_hud=", 0) == 0 && !a.hud_mode_given) a.hud.mode = line.substr(7), a.cfg_hud_mode = true;
    else if (line.rfind("cc_hud_artwork=", 0) == 0 && !a.hud_artwork_given) a.hud.artwork.emplace_back(line.substr(15));
    else if (line == "cc_hud_text=0" && !a.hud_text_given) a.hud.text = false;
    else if (line == "cc_hud_text=1" && !a.hud_text_given) a.hud.text = true;
    else if (line.rfind("mod=", 0) == 0) a.cfg_mods.push_back(line.substr(4));
    else if (line.rfind("joystick=", 0) == 0) {
      a.cfg_joystick = line.substr(9);
      a.cfg_joystick_disabled = sdlfe::joystick_selection_disabled(a.cfg_joystick);
      if (a.cfg_joystick_disabled) a.cfg_joystick.clear();
    }
    else if (line.rfind("joystick_axes=", 0) == 0) a.cfg_joystick_axes = line.substr(14);
    else if (line == "windowed=1") a.windowed = true;
    else if (upgrades::read_line(line, a.cfg_upgrades)) {
    }
    else if (line == "widemenus=0") a.cfg_wide_menus = 0;
    else if (line == "widemenus=1") a.cfg_wide_menus = 1;
    else if (zfix::precise_mouse_of_line(line) >= 0) a.cfg_precise_mouse = zfix::precise_mouse_of_line(line);
    else if (line == "gyroaim=0") a.cfg_gyro_aim = 0;
    else if (line == "gyroaim=1") a.cfg_gyro_aim = 1;
    else if (line == "gyroaim=2") a.cfg_gyro_aim = 2;  // WHILE HELD (BT-167)
    else if (line.rfind("gyrospeed=", 0) == 0) a.cfg_gyro_speed = static_cast<float>(std::atof(line.c_str() + 10));
    else if (line == "mousevector=0") a.cfg_mouse_vector = 0;
    else if (line == "mousevector=1") a.cfg_mouse_vector = 1;
    else if (line == "labdrag=0") a.cfg_lab_drag = 0;
    else if (line == "labdrag=1") a.cfg_lab_drag = 1;
    else if (line == "turretpitch=0") a.cfg_turret_pitch = 0;
    else if (line == "turretpitch=1") a.cfg_turret_pitch = 1;
    else if (line == "fixedclock=0") a.cfg_fixed_clock = 0;
    else if (line == "fixedclock=1") a.cfg_fixed_clock = 1;
    else if (zfix::raw_mouse_of_line(line) >= 0) a.cfg_raw_mouse = zfix::raw_mouse_of_line(line);  // the Mac's own key
    else if (upgrades::rumble::of_line(line) >= 0) a.cfg_rumble = upgrades::rumble::of_line(line);
    else if (line == "throttle_reverse=0") a.cfg_throttle_reverse = 0;
    else if (line == "throttle_reverse=1") a.cfg_throttle_reverse = 1;
    else if (line == "send_counts=0") a.send_counts = false;
    else if (line == "send_counts=1") a.send_counts = true;
  }
}

// "c1m2" is zbd/c1 with world block m2 and mission number 2; "c4b" is a dir.
void split_mission(const std::string& name, std::string& dir, std::string& variant, int& number) {
  dir = name, number = 1;
  const size_t m = name.rfind('m');
  if (m != std::string::npos && m > 0 && m + 1 < name.size() &&
      name.find_first_not_of("0123456789", m + 1) == std::string::npos && !zutl::exists(("zbd\\" + name + "\\gamez.zbd").c_str())) {
    dir = name.substr(0, m);
    if (variant.empty()) variant = name.substr(m);
    number = std::atoi(name.c_str() + m + 1);
  }
}

int run(const Args& a, platform::VideoForWindows* vfw);
// The startup loading session: begun in program() once SDL is up, ended in run() when the
// app's instance is initialised (the intro or the menu then draws for itself).
std::unique_ptr<platform::loading::Session> startup_loading;

// The network's log until the lobby screens are ported (ours, piece 4): its
// local messages as lines, a chat's text, and the per-pass work.
std::function<void()> g_net_pass;
void net_log(uint32_t from, const uint8_t* m, size_t size) {
  const uint16_t type = static_cast<uint16_t>(m[0] | m[1] << 8);
  // Peers choose names and chat text; a line break in either would start a log line with
  // no "mw3: network:" prefix, which report redaction (PlaytestDiagnostics) can't see.
  const auto one_line = [](const char* text, size_t length) {
    std::string out(text, length);
    for (char& c : out)
      if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = '?';
    return out;
  };
  const char* name = znet::player_name(from);
  const std::string who =
      std::to_string(from) + (name ? std::string(" (") + one_line(name, std::strlen(name)) + ")" : std::string());
  switch (type) {
    case 0x3: std::printf("mw3: network: player %s joined\n", who.c_str()); break;
    case 0x6: std::printf("mw3: network: player %s left\n", who.c_str()); break;
    case 0x7: std::printf("mw3: network: we were kicked out\n"); break;
    case 0xd: std::printf("mw3: network: player %s is the host\n", who.c_str()); break;
    case 0xc: {
      const std::string error = one_line(reinterpret_cast<const char*>(m + 4), size > 4 ? size - 5 : 0);
      std::printf("mw3: network: error: %s\n", error.c_str());
      break;
    }
    case 0x1f:
      if (size > 8) {
        const char* chat = reinterpret_cast<const char*>(m + 8);
        const std::string said = one_line(chat, strnlen(chat, size - 8));
        std::printf("mw3: network: player %s says \"%s\"\n", who.c_str(), said.c_str());
      }
      break;
    default: break;
  }
  std::fflush(stdout);
}
void net_log_handlers() {
  for (uint16_t t : {0x3, 0x6, 0x7, 0xd, 0xc, 0x1f}) znet::on(t, &net_log);
}
// A chat line (0x1f: +4 the team bit, +8 the text) to everyone.
void net_say(const std::string& text) {
  std::vector<uint8_t> m(8 + text.size() + 1, 0);
  const uint16_t type = 0x1f, size = static_cast<uint16_t>(m.size());
  std::memcpy(m.data(), &type, 2);
  std::memcpy(m.data() + 2, &size, 2);
  std::memcpy(m.data() + 8, text.data(), text.size());
  znet::send(m.data(), size, false, 0);
}

// The game's folder L marked and the user folder's install/ moved into it once (ours, 2026-11-28: mw3_recipe.h), on a
// start that names no --install; mw3.cfg's install= follows the move.
void settle_game_folder(Args& a) {
  if (a.write_dir.empty() || !a.install.empty()) return;
  const sdlfe::GameFolderSettle g = sdlfe::mw3_settle_game_folder(a.write_dir, a.cfg_install);
  for (const std::string& line : g.log) std::printf("mw3: %s\n", line.c_str());
  if (!g.install.empty()) a.cfg_install = g.install;
  a.start_note = sdlfe::mw3_settle_note(a.write_dir, g.waiting);
}

#if defined(MW3_PACKAGE_BUILD)
// Old installs no uninstaller points to (ours, 2026-11-29; mw3_old_installs.h), after the settle step has taken an
// earlier folder's install/: a player's package build only. What stayed or waits joins the corner's words, after the
// settle step's.
void clear_old_installs(Args& a) {
  if (a.write_dir.empty() || a.hidden) return;
  rekit::OldInstallGame game;
  std::string why;
  if (!sdlfe::mw3_old_install_game(sdlfe::mw3_old_install_places(), a.write_dir, &game, &why)) {
    std::printf("mw3: old installs: the known-files table refused (%s): none looked for\n", why.c_str());
    return;
  }
  const char* base = SDL_GetBasePath();
  const sdlfe::OldInstallsStart r = sdlfe::mw3_clear_old_installs(game, base ? base : "", a.write_dir);
  for (const std::string& line : r.log) std::printf("mw3: %s\n", line.c_str());
  if (!r.note.empty()) a.start_note += (a.start_note.empty() ? "" : " ") + r.note;
}
#endif

// --install-from (ours, disc_install.h): the disc's files into a folder of
// our own, no Windows installer run, the patch with it when given (then not
// the overlay), the folder saved as mw3.cfg's install=. False: reported.
bool install_from_disc(Args& a) {
  const std::string out = !a.install_to.empty() ? a.install_to : sdlfe::mw3_default_out(a.write_dir);  // L/install
  mech3::setup::Result r;
  if (out.empty()) {
    r.summary = "There is no settings folder: give --install-to DIR.";
  } else {
    std::printf("mw3: installing MechWarrior 3 from %s into %s\n", a.install_from.c_str(), out.c_str());
    std::string stage;
    int tenth = -1;
    r = mech3::setup::install_from_disc(a.install_from, out, a.patch, a.write_dir.empty() ? std::string() : a.write_dir + "/music",
                                        [&](const mech3::setup::Progress& p) {
                                          const int t = static_cast<int>(p.fraction * 10);
                                          if (p.stage != stage || t != tenth)
                                            std::printf("mw3: %s (%d%%)\n", p.stage.c_str(), static_cast<int>(p.fraction * 100));
                                          stage = p.stage, tenth = t;
                                          return true;
                                        });
  }
  if (a.verbose) std::printf("%s", r.detail.c_str());
  for (const std::string& w : r.warnings) std::printf("mw3: %s\n", w.c_str());
  if (!r.ok) {
    std::fprintf(stderr, "mw3: %s\n", r.summary.c_str());
    if (!a.verbose && !r.detail.empty()) std::fprintf(stderr, "%s", r.detail.c_str());
    if (!a.hidden) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", r.summary.c_str(), nullptr);
    return false;
  }
  std::printf("mw3: %s\n", r.summary.c_str());
  a.install = out;
  a.patch.clear();  // in the install now
  if (!a.write_dir.empty() && sdlfe::save_install(a.write_dir, out)) std::printf("mw3: install %s saved to mw3.cfg\n", out.c_str());
  return true;
}

// The places the status and the served asks look (ours): mw3.cfg's install= (read_config), the development copy, the
// user folder's install/, and the launcher's games folder for MW3 (its card's INSTALL), a line it keeps in the same mw3.cfg.
sdlfe::RecipePlaces recipe_places(const Args& a) {
  sdlfe::RecipePlaces at;
  at.write_dir = a.write_dir, at.cfg_install = a.cfg_install;
#ifdef MW3_GAME_DIR
  if (!std::getenv("MW3_FIND_INSTALL")) at.more.push_back(MW3_GAME_DIR);
#endif
  if (!a.write_dir.empty()) {
    at.more.push_back(a.write_dir + "/install");
    std::ifstream f(std::filesystem::path(a.write_dir) / "mw3.cfg");
    for (std::string line; std::getline(f, line);) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind("games_mw3=", 0) == 0) at.games_place = zutl::path_from_config(line.substr(10));
    }
  }
  return at;
}
// The same folder, as written (mw3.cfg's) or as found.
bool same_folder(const std::string& x, const std::string& y) {
  std::error_code ec;
  return !x.empty() && !y.empty() && (x == y || std::filesystem::equivalent(x, y, ec));
}

// No install named on the command line: the copy the launcher's panel shows (the status's order, mw3_status_find:
// the game's own folders, mw3.cfg's, the user folder's, the installer's places, the development copy; launcher split
// b6, decided 2026-11-26), so a plain start and PLAY take the same one; an incomplete one too (the game's own box then
// says what is missing, as the original's). None: the dialog (sdl_install.h; ours, FIX (A)). One not mw3.cfg's (nor
// the development copy) is saved to mw3.cfg. Checks and shots never ask. False: quit (cancelled, or none found with no
// dialog allowed, reported).
bool find_install(Args& a) {
  const bool may_ask = !a.hidden && a.frames == 0 && a.shot.empty() && a.chain.empty() && a.modes.empty();
  std::string dev;
#ifdef MW3_GAME_DIR
  if (!std::getenv("MW3_FIND_INSTALL")) dev = MW3_GAME_DIR;  // a development build's copy (not with MW3_FIND_INSTALL=1)
#endif
  const sdlfe::StatusFind f = sdlfe::mw3_status_find(recipe_places(a));
  bool searched = false;
  if (!f.dir.empty()) {
    a.install = f.dir;
    searched = !same_folder(f.dir, a.cfg_install);
    if (f.own) {  // issue #10: where the player put the game first, ahead of an older place mw3.cfg remembers
      if (searched) std::printf("mw3: the game folder's own files %s, not mw3.cfg's %s\n", f.dir.c_str(), a.cfg_install.c_str());
      return true;
    }
  } else {
    a.install = may_ask ? sdlfe::find_install("", {}, true, &searched) : std::string();  // the dialog
  }
  a.first_start = searched;
  if (a.install.empty()) {
    if (may_ask) std::printf("mw3: no install chosen\n");
    else std::fprintf(stderr, "mw3: No MechWarrior 3 install found (mw3.cfg's install=, the installer's registry "
                                "values and folders). Start mw3 with the folder: mw3 \"DIR\" (README.txt).\n");
    return false;
  }
  if (searched && !same_folder(a.install, dev) && sdlfe::save_install(a.write_dir, a.install))
    std::printf("mw3: install %s saved to mw3.cfg\n", a.install.c_str());
  return true;
}

// The Indeo helper: --vfw-helper's, else on Windows mw3indeo.exe beside mw3.
std::string vfw_helper_path(const std::string& given) {
  if (given == "-") return {};
  if (!given.empty()) return given;
#if defined(_WIN32)
  if (const char* base = SDL_GetBasePath()) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::path(base) / "mw3indeo.exe";
    if (std::filesystem::exists(p, ec)) return p.string();
  }
#endif
  return {};
}

#if defined(_WIN32)
constexpr const char* kImporter = "mw3import.exe";
#else
constexpr const char* kImporter = "mw3import";
#endif

// The notes for a player's start (ours): the data's version when it is not
// 1.2's, and no music. Lines for a box; flat() makes one for the log.
std::vector<std::string> start_notes(const mech3::DataVersion& d, const std::string& write_dir) {
  std::vector<std::string> out;
  auto list = [](const std::vector<std::string>& v) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < 6; ++i) s += (i ? ", " : "") + v[i];
    if (v.size() > 6) s += ", ...";
    return s;
  };
  // 1.0's data and a mix need no note: they load as 1.2 (docs/patch12.md).
  if (d.name == "unknown")
    out.push_back(mech3::mod_note(list(d.unknown)));
  else if (d.name == "incomplete")
    out.push_back("Some MechWarrior 3 files are missing from the install: " + list(d.unknown) +
                  ". Reinstall MechWarrior 3 from its disc.");
  bool music = false;
  for (int t = 2; t <= 20 && !music; ++t)
    for (const char* ext : {"ogg", "flac", "wav", "mp3"}) {
      char name[32];
      std::snprintf(name, sizeof name, "music/track%02d.%s", t, ext);
      if (zutl::exists(name)) music = true;
    }
  if (!music)
    out.push_back(std::string("No music: the original played it from the CD's audio tracks, which an install does not have. "
                              "With a disc image (a .cue and its .bin):\n    ") +
                  kImporter + " --cue \"<the disc's .cue>\" --music-only\nor put your own rip in " +
                  (write_dir.empty() ? std::string("music") : (std::filesystem::path(write_dir) / "music").make_preferred().string()) +
                  " as track02.ogg, track03.ogg and so on (README.txt, Music).");
  return out;
}
std::string flat(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '\n') c = ' ';
    if (c != ' ' || out.empty() || out.back() != ' ') out += c;
  }
  return out;
}

void prepare_benchmark(Args& a, std::optional<double> process_epoch) {
  auto& watch = a.watch;
  if (watch.benchmark_strict_capture && !watch.benchmark_strict)
    throw std::runtime_error("--benchmark-strict-capture requires --benchmark-strict");
  if (watch.benchmark_path.empty() && watch.benchmark_scene.empty() && watch.benchmark_output.empty() &&
      !watch.benchmark_strict)
    return;
  if (watch.benchmark_path.empty() || watch.benchmark_scene.empty() || watch.benchmark_output.empty())
    throw std::runtime_error("--benchmark, --benchmark-scene and --benchmark-out are required together");
  if (a.backend != sdlfe::RendererBackend::core_critical_wsi || !a.cc_assets.render_thread ||
      (a.window_given && !a.window_valid) || a.hidden || a.frames || a.frame_ms || a.frame_times ||
      !a.shot.empty() || a.shot_series || a.shot_any || std::getenv("MW3_BENCHMARK_TIMESTAMPS"))
    throw std::runtime_error("benchmark requires visible --cc-vulkan-wsi --cc-render-thread 1 "
                             "with no fixed step, frame limit or capture");
  {
    cc_mw3_re::frame_trace::TraceAdmissionInput trace_in{};
    trace_in.env_value = std::getenv("MW3_CC_FRAME_TRACE");
    trace_in.benchmark_run = true;
    const auto trace_decision = cc_mw3_re::frame_trace::evaluate_trace_admission(trace_in);
    if (trace_decision.action == cc_mw3_re::frame_trace::TraceAdmissionAction::RejectBenchmark)
      throw std::runtime_error(trace_decision.reason);
  }
  if (!watch.replay3d_path.empty() || !watch.replay_path.empty() || !watch.replay_script.empty() ||
      !watch.arena_path.empty() || !watch.catalog_dir.empty() || !a.mission.empty() ||
      a.net_host || !a.net_join.empty() || !a.net_upnp.empty() || a.fly || a.play_original ||
      !a.entry.empty() || !a.chain.empty() || !a.modes.empty() ||
      !a.dialog_file.empty() || !a.movie.empty() || !a.briefing.empty() ||
      a.open_mods || a.open_ia || a.open_mp || a.debug_camera || a.fire || a.win || a.lose ||
      a.net_drive >= 0 || a.net_ahead || a.net_soak || a.net_minutes || a.net_wait ||
      a.walk || !a.taps.empty() || !a.clicks_at.empty() || !a.mouse_at.empty() ||
      !a.install_from.empty() || !a.check_stock_shares.empty() || !a.check_mech_source.empty() || !a.check_mod.empty() || !a.mod_report.empty() ||
      !a.build_anim.empty() || !a.reference.empty() || !a.editor_guide.empty() ||
      !a.make_starter.empty() || a.list_mods)
    throw std::runtime_error("benchmark must be the only launch mode");

  if (!platform::derived_cache::is_disk_cache_disabled_by_env())
    throw std::runtime_error("benchmark requires MW3_DISK_CACHE=0");
  if (a.no_mods)
    throw std::runtime_error("benchmark uses Play's active packs");
  const auto size = sdlfe::benchmark::parse_resolution(watch.benchmark_resolution);
  sdlfe::benchmark::require_window_mode(watch.benchmark_window_mode, a.windowed || a.window_given,
                                       a.window_given, size, {a.win_w, a.win_h});
  a.win_w = size.width;
  a.win_h = size.height;
  auto definition = sdlfe::benchmark::load_definition(watch.benchmark_path);
  const auto scene = std::find_if(definition.scenes.begin(), definition.scenes.end(),
                                  [&](const auto& item) { return item.id == watch.benchmark_scene; });
  if (scene == definition.scenes.end()) throw std::runtime_error("unknown benchmark scene");
  if (!a.seed_valid || a.seed != scene->seed)
    throw std::runtime_error("--seed must match the benchmark definition");

  sdlfe::benchmark::require_empty_output(watch.benchmark_output);
  watch.replay3d_path = scene->log.string();
  watch.replay3d = std::make_shared<mech3::replay::ReplayRun>();
  std::string error;
  if (!watch.replay3d->load_log(watch.replay3d_path, &error)) throw std::runtime_error(error);
  const auto& log = watch.replay3d->log();
  if (log.map() != scene->map) throw std::runtime_error("benchmark log map mismatch");
  const auto first_state = log.first_state_time();
  const double start = scene->start_seconds.value_or(first_state.value_or(0));
  if (!first_state || !log.covers(start, start + scene->end()))
    throw std::runtime_error("benchmark log needs a terminal end record and ordered states "
                             "covering the selected warm-up and measurement");
  for (const auto& shot : scene->shots)
    if (!log.mech_alive_during(shot.mech, start + shot.start, start + shot.start + shot.duration))
      throw std::runtime_error("benchmark camera subject missing or destroyed during shot: " +
                               std::to_string(shot.mech));
  // The scene's look, set before the mission loads (platform/render3d.h). Every
  // field is written, so a scene without one never inherits an earlier value, and
  // the scope puts the old values back when the run's watch arguments are destroyed.
  std::string lighting;
  if (!scene->time_of_day.empty()) {
    const char* borrowed = mech3::arena::time_of_day_lighting(scene->time_of_day);
    if (!borrowed) throw std::runtime_error("unknown benchmark time_of_day");
    lighting = borrowed;
  }
  watch.benchmark_look =
      std::make_shared<platform::ArenaLookScope>(lighting, scene->weather, scene->headlights);

  watch.benchmark_run = std::make_shared<sdlfe::benchmark::Run>(
      std::move(*scene), start, size.width, size.height, watch.benchmark_output,
      process_epoch);
  if (watch.benchmark_strict)
    watch.benchmark_run->enable_strict(log.state_times(start, start + watch.benchmark_run->scene.end()),
                                       watch.benchmark_strict_capture);
  a.cc_assets.benchmark_run = watch.benchmark_run.get();
  a.nosound = a.no_import = a.no_launcher = true;
  a.original += " -nofmv";
  a.force_import = false;
  watch.benchmark_run->settings["fog_distance"] = std::to_string(a.quality.fog_distance);
  watch.benchmark_run->settings["window_mode_requested"] = watch.benchmark_window_mode;
  a.hud.text = false;
  a.hud_text_given = true;
  if (a.write_dir.empty()) {
    auto output = std::filesystem::absolute(watch.benchmark_output).lexically_normal();
    if (output.filename().empty()) output = output.parent_path();
    a.write_dir = output.string() + "-profile";
  }
  crt::rand_fixed_seed() = static_cast<uint32_t>(a.seed);
  crt::msvc_srand(static_cast<uint32_t>(a.seed));
}

// A watched arena match (ours, #516): one with a window. It runs on the wall
// clock; a hidden one steps by --frame-ms so its log repeats.
bool watched_arena(const Args& a) { return !a.watch.arena_path.empty() && !a.hidden; }

class FrameTraceSession {
 public:
  explicit FrameTraceSession(const Args& a) noexcept {
    namespace ft = cc_mw3_re::frame_trace;
    ft::TraceAdmissionInput in{};
    in.env_value = std::getenv("MW3_CC_FRAME_TRACE");
    in.benchmark_run = static_cast<bool>(a.watch.benchmark_run);
    in.diagnostic_vulkan_wsi = a.backend == sdlfe::RendererBackend::core_critical_wsi;
    in.write_dir_explicit = a.write_dir_explicit;
    in.write_dir = a.write_dir.c_str();
#ifdef _WIN32
    if (in.write_dir_explicit && ft::is_local_windows_drive_path(in.write_dir)) {
      const wchar_t root[4] = {
          static_cast<wchar_t>(static_cast<unsigned char>(in.write_dir[0])), L':', L'\\', L'\0'};
      const UINT drive_type = GetDriveTypeW(root);
      in.local_drive_verified = (drive_type == DRIVE_FIXED || drive_type == DRIVE_RAMDISK ||
                                 drive_type == DRIVE_REMOVABLE);
    }
#endif
    const auto decision = ft::evaluate_trace_admission(in);
    if (decision.action == ft::TraceAdmissionAction::Disabled) return;
    if (decision.action == ft::TraceAdmissionAction::RejectBenchmark) {
      std::fprintf(stderr, "mw3: frame trace refused: %s\n", decision.reason);
      return;
    }
    if (decision.action == ft::TraceAdmissionAction::WarnAndDisable) {
      std::fprintf(stderr, "mw3: frame trace warning: %s\n", decision.reason);
      return;
    }
#ifdef _WIN32
    const auto preflight = output_.preflight_utf8(a.write_dir.c_str());
    if (!preflight.ok) {
      std::fprintf(stderr, "mw3: frame trace warning: %s; running without frame trace\n",
                   preflight.diagnostic);
      return;
    }
    recorder_.reset(new (std::nothrow) ft::Recorder(
        ft::kMaxRecordCapacity, ft::make_windows_clock_source(),
        ft::to_mask(ft::CoverageFlags::CpuOnly)));
    if (!recorder_ || recorder_->is_invalid()) {
      std::fprintf(stderr,
                   "mw3: frame trace warning: recorder allocation failed; running without frame trace\n");
      recorder_.reset();
      output_.close();
      return;
    }
    published_ = ft::publish_active_recorder(recorder_.get());
    if (!published_) {
      recorder_.reset();
      output_.close();
      return;
    }
    main_role_.emplace(ft::ThreadRole::Main);
    ft::record_clock_calibration(recorder_.get(), SDL_GetPerformanceCounter(),
                                 SDL_GetPerformanceFrequency());
#endif
  }

  ~FrameTraceSession() noexcept {
    namespace ft = cc_mw3_re::frame_trace;
#ifdef _WIN32
    if (published_ && recorder_) {
      ft::record_clock_calibration(recorder_.get(), SDL_GetPerformanceCounter(),
                                   SDL_GetPerformanceFrequency());
      ft::unpublish_active_recorder(recorder_.get());
      published_ = false;
      main_role_.reset();
      recorder_->finalize();
      const auto completeness = ft::inspect_trace_completeness(*recorder_);
      if (completeness.is_incomplete()) {
        std::fprintf(stderr,
                     "mw3: frame trace warning: incomplete trace coverage ("
                     "clock_unavailable=%u, missing_gpu_timestamps=%u, "
                     "gpu_timestamp_unavailable=%u, calibration_missing=%u, "
                     "coverage_gap=%u)\n",
                     completeness.clock_unavailable ? 1u : 0u,
                     completeness.missing_gpu_timestamps ? 1u : 0u,
                     completeness.gpu_timestamp_unavailable ? 1u : 0u,
                     completeness.calibration_missing ? 1u : 0u,
                     completeness.coverage_gap ? 1u : 0u);
      }
      const auto res = output_.write_and_close(*recorder_);
      if (!res.ok) std::fprintf(stderr, "mw3: frame trace warning: %s\n", res.diagnostic);
    } else {
      output_.close();
    }
#endif
  }

  FrameTraceSession(const FrameTraceSession&) = delete;
  FrameTraceSession& operator=(const FrameTraceSession&) = delete;

 private:
#ifdef _WIN32
  cc_mw3_re::frame_trace::TraceOutputFile output_;
  std::unique_ptr<cc_mw3_re::frame_trace::Recorder> recorder_;
  std::optional<cc_mw3_re::frame_trace::ScopedThreadRole> main_role_;
  bool published_ = false;
#endif
};

}  // namespace

namespace {
int program(int argc, char** argv);

// The display facts the launcher puts in a report's header (#521). Read once
// the window is shown, which applies fullscreen (before that it's a hidden
// 1280x960 window); a hidden run reports itself as hidden.
void print_display_header(const sdlfe::SdlWindow& window, bool hidden) {
  int width = 0, height = 0;
  SDL_GetWindowSizeInPixels(window.sdl(), &width, &height);
  const char* mode = hidden ? "hidden" : window.fullscreen() ? "borderless" : "windowed";
  const SDL_DisplayMode* display = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window.sdl()));
  const int refresh_hz = display ? int(display->refresh_rate + 0.5f) : 0;
  // The same window property the renderer reads for its own HDR choice.
  const bool hdr = SDL_GetBooleanProperty(SDL_GetWindowProperties(window.sdl()), SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN,
                                          false);
  sdlfe::print_lines(stdout, sdlfe::display_header_lines(width, height, mode, refresh_hz, hdr));
}
}

// Ours (sdl_restart.h): the run, then, when it asked, the program again into
// a MODS campaign entry or back out of one, once everything of the run (its
// log, SDL, its helpers) is gone.

// --status (ours: the launcher contract, re-kit's DESIGN.md): what this
// game has, as one JSON line on stdout, exit 0; no window, no log, nothing
// asked or saved. The search is the launcher's (mw3_status_find: the game's own
// folder first; a find it would offer, not take, noted); anything it prints goes
// to stderr. The start check's notes come first, notes_once of them.
int print_status(Args& a) {
  std::fflush(stdout);
#if defined(_WIN32)
  const int out = _dup(1);
  _dup2(2, 1);
#else
  const int out = dup(1);
  dup2(2, 1);
#endif
  rekit::Status st;
  st.game = "mech3", st.version = MW3_VERSION, st.setup = rekit::kServedSetup;
  if (a.write_dir.empty() && !sdlfe::data_folder_at_start(&a.write_dir, false)) st.note = "the data folder cannot be used";
  if (!a.write_dir.empty()) read_config(a.write_dir, a);
  // The copy: --install's, else the launcher's order (sdlfe::mw3_status_find; docs/launcher-split.md, b2).
  sdlfe::StatusFind f;
  if (!a.install.empty()) {
    const mech3::setup::Result r = mech3::setup::check_install(a.install, a.write_dir);
    f.ok = r.ok, f.dir = r.install_dir.empty() ? a.install : r.install_dir, f.version = r.version, f.summary = r.summary;
  } else {
    f = sdlfe::mw3_status_find(recipe_places(a));
  }
  if (!f.dir.empty()) {
    st.where = f.dir;
    if (f.ok) {
      st.state = rekit::Status::kReady;
      if (f.version != "unknown") st.data = f.version;
      if (f.offered) st.note = "found by the search, not set up yet";  // the kit games' words: offered to be copied in
      if (!a.write_dir.empty()) st.notes = sdlfe::mw3_notes(st.where, f.version, a.write_dir, &st.notes_once);
      st.lacks = sdlfe::mw3_lacks(st.where, f.version, a.write_dir);
#if !defined(_WIN32)
      // Pending as the launcher counted them (b4): the copy's movies and those ADD FROM MY DISC put in the media
      // folder's video\ (the first-run step converts both), and only with the importer beside this program.
      if (!a.no_import && !sdlfe::importer_path().empty()) {
        const std::string md = sdlfe::media_dir(st.where, a.write_dir);
        std::error_code ec;
        const bool same = std::filesystem::equivalent(st.where, md, ec);
        if (sdlfe::movies_missing(st.where, md) + (same ? 0 : sdlfe::movies_missing(md, md)) > 0) st.pending.push_back("movies");
      }
#endif
    } else {
      st.state = rekit::Status::kIncomplete;
      st.missing.push_back(f.summary);
    }
  } else if (a.install.empty()) {
    // No copy where it looks: this game's disc in a drive (2026-11-27; its DATA1.HDR's list, a few KB), offered as the
    // search's finds are, never taken; looked at no further (its version and movies are the setup's look). So the
    // launcher fetches nothing a disc in the drive has.
    for (const mech3::setup::DiscSource& d : mech3::setup::find_discs())
      if (mech3::source::disc_game(d.path) == mech3::source::Found::kMw3) {
        st.state = rekit::Status::kReady, st.where = d.path, st.note = "found by the search, not set up yet";
        break;
      }
  }
  // mw3.cfg's copy uninstalled or moved since (2026-11-28): said, for the launcher's panel.
  if (a.install.empty() && st.state != rekit::Status::kReady)
    if (const std::string g = sdlfe::mw3_install_gone(a.cfg_install, a.write_dir); !g.empty()) st.note = g;
  st.user = a.write_dir;
  st.play = rekit::kPlayOptions;  // --windowed, --window, --nosound, --hidden, --write-dir, --ready-file: mw3's own
  std::fflush(stdout);
#if defined(_WIN32)
  _dup2(out, 1);
  _close(out);
#else
  dup2(out, 1);
  close(out);
#endif
  std::printf("%s\n", rekit::status_json(st).c_str());
  return 0;
}

// --setup with an ask (ours: the launcher contract, rekit/sdl/setup_serve.h; 2026-11-25): MechWarrior 3's recipe
// (mw3_recipe.h) answers it as JSON lines on stdout, no window. The user folder is the start's; the copy a look finds
// in place, or an install puts there, is saved as mw3.cfg's install=. Exit as the setup screen's.
int serve_setup_ask(Args& a) {
  // Ours (2026-11-29): a data folder that comes back empty (the system names none: XDG_DATA_HOME set but empty on
  // Linux) is refused too; served, the install went to ".new" in the working folder and failed at its end.
  if ((a.write_dir.empty() && !sdlfe::data_folder_at_start(&a.write_dir, false)) || a.write_dir.empty()) {
    rekit::SetupMessage m;
    m.done = true, m.summary = "The data folder cannot be used.";
    std::printf("%s\n", rekit::setup_message_json(m).c_str());
    return rekit::kSetupFailed;
  }
  while (a.write_dir.size() > 1 && a.write_dir.back() == '/') a.write_dir.pop_back();
  read_config(a.write_dir, a);
  settle_game_folder(a);
  rekit::sdl::SetupOptions o;
  o.user_folder = a.write_dir, o.default_out = sdlfe::mw3_default_out(a.write_dir);  // L/install (DESIGN.md, Where a game lives)
  o.in_use = a.cfg_install;
  o.program_dir = sdlfe::program_dir();  // as the in-game menu's: the AppImage's $APPDIR, where setup-kit-settings.json is
  o.log_prefix = "mw3: setup: ";
  o.log = [](const std::string& line) { std::fprintf(stderr, "mw3: setup: %s\n", line.c_str()); };
  const rekit::sdl::SetupResult r = rekit::sdl::serve_setup(sdlfe::mw3_recipe(recipe_places(a)), o, a.setup_ask);
  if (!r.install_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(a.write_dir, ec);
    if (sdlfe::save_install(a.write_dir, r.install_dir)) std::fprintf(stderr, "mw3: install %s saved to mw3.cfg\n", r.install_dir.c_str());
  }
  return r.exit;
}

namespace {
// This session's arguments (ours): a restart's come from them. switch_mods keeps them up to date.
std::vector<std::string> g_start_args;
}  // namespace

int main(int argc, char** argv) {
  const int result = program(argc, argv);
  sdlfe::RestartTo to;
  if (!sdlfe::restart_asked(&to)) return result;
  // What the run left open (a library's own; ours are closed): said, and closed at the exec.
  for (int fd : sdlfe::restart_open_handles())
    std::fprintf(stderr, "mw3: starting again: handle %d still open: %s\n", fd, sdlfe::restart_handle_name(fd).c_str());
  std::string why;
  sdlfe::restart_into(argv[0], sdlfe::restart_args(g_start_args, to), &why);
  std::fprintf(stderr, "mw3: could not start again: %s\n", why.c_str());
  return result ? result : 1;
}

namespace {

// The campaign entry this start plays (--entry, or the one the launcher's ticks choose): its mods, pilots
// and saved loadouts. One that is gone or cannot be played: the plain start, said.
void choose_entry(Args& a) {
  mech3::launcher_run().enabled = a.launcher_ticks && !a.entry_play && a.entry_test_world.empty() &&
      (a.entry.empty() || a.entry == mech3::kIaEntry || a.entry == mech3::kMpEntry);
  if (mech3::launcher_run().enabled && a.entry.empty() && !a.launcher_stock &&
      !a.no_mods && !a.mods_given)
    a.entry = mech3::launcher_start_entry(a.write_dir);
  if (!a.entry.empty()) {
    mech3::CampaignEntry validated;
    std::string why;
    const std::string fail_code = mech3::entry_validate_for_start(a.write_dir, a.entry, &validated, &why);
    if (!fail_code.empty()) {
      const std::string failed_entry = a.entry;
      std::printf("mw3: entry %s: %s; the game's own start instead\n", failed_entry.c_str(), why.c_str());
      a.entry.clear();
      if (a.entry_play && a.from_chooser) {
        a.entry_play = false;
        a.from_chooser = false;
        a.open_chooser = true;
        a.chooser_entry = failed_entry;
        a.chooser_failed = fail_code;
        a.launcher_stock = a.launcher_ticks;
        // Recompute launcher policy now that entry_play is cleared; launcher_stock keeps
        // this fallback plain so no Instant Action ticks mount.
        mech3::launcher_run().enabled = a.launcher_ticks && a.entry_test_world.empty();
      }
    } else {
      const mech3::CampaignEntry* e = &validated;
      a.mods = mech3::entry_mount_list(a.write_dir, *e);
      mech3::current_entry() = e->id;  // what the editor's saves and IMPORT turn a mod on for
      // Its own pilots and saved loadouts from the start: the main menu's are never read or written inside an entry.
      mech3::set_pilots_folder(mech3::entry_pilots_folder(e->id));
      mech3::set_configs_folder(mech3::entry_configs_folder(e->id));
      std::printf("mw3: entry %s (%s): %zu mods\n", e->id.c_str(), e->name.c_str(), a.mods.size());
      if (mech3::launcher_run().enabled) {
        mech3::entry_run().id = e->id;
        a.open_ia = a.open_ia || a.entry_ia;
        a.open_mp = a.open_mp || a.entry_mp;
        std::printf("mw3: launcher ticks mounted for %s; normal main menu\n", e->id.c_str());
      }
      // Its screen alone (--entry-play, --entry-ia): the main menu opens it and its BACK leaves.
      const bool test = !a.entry_test_world.empty();
      const bool mp = a.entry_mp || e->kind == mech3::CampaignEntry::kMultiplayer;
      if (!mech3::launcher_run().enabled && (a.entry_play || a.entry_ia || mp || test)) {
        mech3::EntryRun& run = mech3::entry_run();
        const bool ia = a.entry_ia || e->kind == mech3::CampaignEntry::kInstantAction;
        run.screen = test ? (a.entry_edit ? mech3::EntryRun::kEdit : mech3::EntryRun::kTest) : ia ? mech3::EntryRun::kInstantAction : mp ? mech3::EntryRun::kMultiplayer : mech3::EntryRun::kPlay;
        run.id = e->id, run.mod = e->mod, run.campaign = e->campaign;
        run.world = a.entry_test_world, run.number = a.entry_test_number;
        run.from_chooser = a.entry_play && a.from_chooser;
        run.chooser_failed.clear();
      }
    }
    // One that cannot be played: the player back on MODS, where it is listed.
    if (a.entry.empty() && (a.entry_play || a.entry_ia || !a.entry_test_world.empty())) a.open_mods = true;
    if (a.entry.empty() && a.entry_mp) a.open_mp = true;  // multiplayer's came from its own screen: back to it, plain
  }
  mech3::mods_menu_open_entry() = a.mods_entry;
  if (a.open_mods && !a.mods_entry.empty()) std::printf("mw3: MODS opens with the campaign %s chosen (--mods-entry)\n", a.mods_entry.c_str());
  if (a.open_mods) mech3::mods_menu_reopen() = true, std::printf("mw3: the main menu opens on MODS (--open-mods)\n");
}

// The 1.2 patch's files, imported (ours: patch_import.h), searched before the install's.
std::string patch_folder(const Args& a) { return a.write_dir.empty() ? std::string() : a.write_dir + "/patch12"; }

// The mods, and everything the program takes from them before the game starts. `again`: a later session of
// this process (switch_mods), after an earlier one with other mods.
void mount_mods(Args& a, bool again) {
  for (const std::string& d : a.assets) zutl::mount(d);
  const std::string patch_dir = patch_folder(a);
  // The enabled mods, in front of the patch and the install (docs/modding.md).
  mech3::mods_identity_set(a.write_dir, a.mods, a.install);  // for the lobby: the gameplay mods every player must share
  if (!a.mods.empty() || again)  // again, with none: the last session's mechs and weapons taken out
    for (const std::string& line : mech3::mods_mount(a.write_dir, a.mods, {patch_dir, a.install}))
      std::printf("mw3: %s\n", line.c_str());
  // Ours (#682, #710): populate existing prepared options before definitions
  // load. The library's visuals.txt, read once here, selects the packs, first
  // listed wins; registration still waits for actual mod mounts, as
  // needs_gameplay compares mounted roots, not requested ticks.
  std::vector<std::string> visual_log;
  mech3::PackVisualsSelection selection;
  if (!a.pack_library.empty()) {
    selection = mech3::read_pack_visuals_selection(a.pack_library);
    for (const auto& problem : selection.problems) {
      std::string where = problem.file;
      if (problem.line > 0)
        where += ":" + std::to_string(problem.line);
      visual_log.push_back(problem.code + ": Pack visuals: " + problem.message +
                           (where.empty() ? std::string() : " (" + where + ")"));
    }
  }
  a.cc_assets = a.given_cc_assets;
  platform::prepared::register_pack_visuals(a.pack_library, selection.ids,
                                          zutl::mounts().mods, a.cc_assets, visual_log,
                                          a.backend != sdlfe::RendererBackend::sdl,
                                          selection.first_lines);
  a.hud_selection = {};
  if (!a.pack_library.empty() && selection.present) {
    mech3::HudStartupInput hud_input;
    hud_input.pack_library = a.pack_library;
    hud_input.write_dir = a.write_dir;
    hud_input.selection = selection;
    hud_input.mode =
        a.hud.mode == "core-critical" ? mech3::HudMode::core_critical : mech3::HudMode::original;
    hud_input.mounted_mod_roots = zutl::mounts().mods;
    hud_input.entry = a.entry.empty() ? "mw3" : a.entry;
    hud_input.game_mode = (a.net_host || !a.net_join.empty() || a.entry_mp) ? "network" : "single";
    hud_input.standalone_legacy_inputs = a.hud.artwork;
    const auto hud_startup = mech3::prepare_hud_startup(hud_input);
    visual_log.insert(visual_log.end(), hud_startup.log_lines.begin(), hud_startup.log_lines.end());
    a.hud_selection = sdlfe::build_hud_artwork_selection(hud_startup);
  }
  platform::prepared::log_pack_visuals(visual_log);
  if (!a.entry.empty()) {  // a saved game records its entry, bases and ticks (upgrades/mods/save_mods.h)
    const std::vector<mech3::CampaignEntry> all = mech3::campaign_entries(a.write_dir);
    if (const mech3::CampaignEntry* e = mech3::find_entry(all, a.entry)) mech3::save_entry_set(a.write_dir, *e);
  }
  mech3::mods_menu_write_dir() = a.write_dir;  // the MODS screen's (ours)
  mech3::mods_menu_mounted() = a.mods;
  mech3::launcher_run().mounted = a.mods;
}

// The game's own files, searched after the mods.
void mount_game_files(const Args& a) {
  const std::string patch_dir = patch_folder(a);
  std::error_code patch_ec;
  if (!patch_dir.empty() && std::filesystem::is_directory(patch_dir, patch_ec)) zutl::mount(patch_dir);
  zutl::mount(a.install);
  // Ours (2026-11-22): a game's own folder, picked, holds its music and converted movies beside its game
  // files; searched after them (the user folder's as before, for an install without one).
  if (const std::string media = sdlfe::media_dir(a.install, a.write_dir); media != a.write_dir) zutl::mount(media);
  zutl::set_write_dir(a.write_dir);
  zutl::mounts().confined = true;  // ours: names from data and the network stay inside these folders
}

// The upgrades and input options this run plays with: the command line's, else mw3.cfg's, else the defaults.
void apply_play_options(const Args& a) {
  // The five switches from mw3.cfg, all off with --original (ours; the
  // always-on fixes stay: zfix.h's `fixed`, docs/upgrades-sort.md). 1.0.x's
  // bugfixes= becomes the five keys at once.
  sdlfe::apply_upgrades_config(a.write_dir, a.cfg_upgrades, a.play_original);
  // Ours (#287): an arena match always walks the grid (zai_hunt.cpp), whatever
  // this machine's mw3.cfg says, so a setup and seed give the same match on
  // every machine. The arena refuses --original.
  if (!a.watch.arena_path.empty()) zfix::options().improved_ai = true;
  // Tests only (not a player's switch): MW3_EXE_PATHS=1 runs the exe's own
  // path everywhere, the always-on fixes too, for the tests that compare a
  // child mw3 with the original (zfix.h's `fixed`).
  if (const char* x = std::getenv("MW3_EXE_PATHS"); x && std::strcmp(x, "1") == 0) {
    zfix::set_all(false);
    std::printf("mw3: MW3_EXE_PATHS=1: every fix off, the exe's own paths (tests)\n");
  }
  // The menus' 16:9 (a display choice, kept by --original): the command
  // line's, else mw3.cfg's widemenus=, else on.
  zfix::options().wide_menus = a.wide_menus >= 0 ? a.wide_menus != 0 : a.cfg_wide_menus != 0;
  // PRECISE MOUSE (issue #10, the Upgrades page): the command line's, else off with --original (the game as it
  // shipped), else mw3.cfg's precise_mouse=, else on.
  bool precise_mouse = zfix::kPreciseMouseDefault;
  const char* precise_mouse_from = "default";
  if (a.precise_mouse >= 0) precise_mouse = a.precise_mouse != 0, precise_mouse_from = "command line";
  else if (a.play_original) precise_mouse = false, precise_mouse_from = "--original";
  else if (a.cfg_precise_mouse >= 0) precise_mouse = a.cfg_precise_mouse != 0, precise_mouse_from = "mw3.cfg";
  zfix::options().precise_mouse = precise_mouse;
  std::printf("mw3: precise mouse: %s (%s)\n", precise_mouse ? "on" : "off", precise_mouse_from);
  // MOUSE VECTOR (BT-61): the command line's, else mw3.cfg's mousevector=, else off.
  zfix::options().mouse_vector = a.mouse_vector >= 0 ? a.mouse_vector != 0 : a.cfg_mouse_vector == 1;
  // GYRO AIM (BT-26): the command line's, else mw3.cfg's gyroaim=, else off; its speed the same, else 1, kept to 0.1..8.
  zfix::options().gyro_aim = static_cast<uint8_t>(a.gyro_aim >= 0 ? a.gyro_aim : std::max(a.cfg_gyro_aim, 0));
  {
    const float g = a.gyro_speed > 0 ? a.gyro_speed : a.cfg_gyro_speed > 0 ? a.cfg_gyro_speed : 1.0f;
    zfix::options().gyro_speed = std::clamp(g, 0.1f, 8.0f);
  }
  // LAB DRAG (BT-60): the command line's, else mw3.cfg's labdrag=, else off.
  zfix::options().lab_drag = a.lab_drag >= 0 ? a.lab_drag != 0 : a.cfg_lab_drag == 1;
  // TURRET PITCH (BT-67): the command line's, else mw3.cfg's turretpitch=, else off.
  zfix::options().turret_pitch = a.turret_pitch >= 0 ? a.turret_pitch != 0 : a.cfg_turret_pitch == 1;
  // The fixed game clock (BT-47, docs/fixed-clock.md): the command line's, else mw3.cfg's fixedclock=, else on
  // (BT-50); MW3_CLOCK_DEFAULT=0 (the tests' main sets it) makes that last off.
  const char* clock_default = std::getenv("MW3_CLOCK_DEFAULT");
  const bool clock_on = !(clock_default && std::strcmp(clock_default, "0") == 0);
  zfix::options().fixed_clock =
      a.fixed_clock >= 0 ? a.fixed_clock != 0 : a.cfg_fixed_clock >= 0 ? a.cfg_fixed_clock != 0 : clock_on;
  std::printf("mw3: game clock: %s (%s)\n", zfix::options().fixed_clock ? "fixed, 1/30 s steps" : "a step a frame",
              a.fixed_clock >= 0 ? "command line" : a.cfg_fixed_clock >= 0 ? "mw3.cfg" : clock_default ? "MW3_CLOCK_DEFAULT" : "default");
  zfix::options().raw_mouse = a.raw_mouse >= 0 ? a.raw_mouse != 0
                             : a.cfg_raw_mouse >= 0 ? a.cfg_raw_mouse != 0
                                                    : zfix::kRawMouseDefault;  // the same (issue #15)
  upgrades::rumble::set(a.cfg_rumble >= 0 ? a.cfg_rumble != 0 : upgrades::rumble::kDefault);  // RUMBLE (issue #22), kept by --original
  zfix::options().throttle_reverse = a.cfg_throttle_reverse != 0;  // with fixed (lever_reverse_on)
}

// Ours (#1315): whether the mods can change without closing the program, for a request that otherwise starts
// it again (sdl_restart.h). Only the launcher's modes: a check's network, benchmark or replay run, and MODS's
// own entries, set up more than switch_mods sets up again.
bool can_switch_mods(const Args& a, const sdlfe::RestartTo& to) {
  const bool own_run = a.net_host || !a.net_join.empty() || a.watch.benchmark_run || !a.watch.arena_path.empty() ||
                       !a.watch.replay_path.empty() || !a.watch.replay3d_path.empty();
  const bool launcher_mode = to.screen == sdlfe::RestartTo::kNone || to.screen == sdlfe::RestartTo::kInstantAction ||
                             to.screen == sdlfe::RestartTo::kMultiplayer;
  return mech3::launcher_run().enabled && !own_run && launcher_mode && !to.open_mods && !to.choose_files;
}

// Ours (#1315): what the closed session leaves behind; a new process would start without it.
void forget_closed_session() {
  mech3::forget_closed_game();
  // A pilot given at the start (--entry-pilot) is not always known to stop_game. Saved into the folder still set.
  mech3::current_pilot() = nullptr;
  mech3::delete_other_pilots();
  mech3::action_setup() = {};
  // These hold the closed session's objects until the next session sets its own.
  mech3::chooser_run() = {};
  mech3::launcher_run().select = nullptr;
  mech3::campaign_chooser_play() = nullptr;
  mech3::campaign_chooser_play_original() = nullptr;
  mech3::mods_menu_play() = nullptr;
  mech3::mods_menu_test_restart() = nullptr;
  mech3::ia_mods_restart() = nullptr;
  mech3::mp_mods_restart() = nullptr;
  g_step_input = nullptr;
}

// Ours (#1315): what a new start would set up for `to`, set up in this process, once the session before is
// closed: the entry, the mods and the files searched. The options come from the same arguments as the new
// start's, so both ways open the same screen.
void switch_mods(Args& a, const sdlfe::RestartTo& to) {
  forget_closed_session();
  g_start_args = sdlfe::restart_args(g_start_args, to);
  std::vector<char*> argv;
  std::string program_name = "mw3";
  argv.push_back(program_name.data());
  for (std::string& argument : g_start_args) argv.push_back(argument.data());
  Args next;
  if (!parse(static_cast<int>(argv.size()), argv.data(), next)) throw std::runtime_error("the next start's options");
  a.entry = next.entry, a.entry_play = next.entry_play, a.entry_ia = next.entry_ia, a.entry_mp = next.entry_mp;
  a.open_ia = next.open_ia, a.open_mp = next.open_mp;
  a.open_campaign = next.open_campaign, a.open_training = next.open_training;
  a.open_mods = next.open_mods, a.mods_entry = next.mods_entry;
  a.open_chooser = next.open_chooser, a.chooser_entry = next.chooser_entry, a.chooser_failed = next.chooser_failed;
  a.from_chooser = next.from_chooser;
  a.launcher_stock = next.launcher_stock, a.entry_pilot = next.entry_pilot, a.restarted = next.restarted;
  a.taps = next.taps, a.clicks_at = next.clicks_at, a.mouse_at = next.mouse_at;
  a.mods.clear(), a.mods_given = false, a.no_mods = false;  // as restart_args: --mod was the first start's
  a.first_start = false;
  // The options as a new start reads them; the player may have changed or reset them.
  next.write_dir = a.write_dir;
  if (!a.write_dir.empty()) read_config(a.write_dir, next);
  apply_play_options(next);
  a.cfg_joystick = next.cfg_joystick, a.cfg_joystick_axes = next.cfg_joystick_axes;
  a.cfg_joystick_disabled = next.cfg_joystick_disabled;

  mech3::entry_run() = {};
  mech3::save_entry_clear();
  mech3::current_entry() = "mw3";
  mech3::set_pilots_folder("");
  mech3::set_configs_folder("");
  mech3::mod_worlds().clear();
  mech3::mod_ia_worlds().clear();
  zutl::mounts() = {};
  choose_entry(a);
  mount_mods(a, true);
  mount_game_files(a);
}

int program(int argc, char** argv) {
  // A report must bypass every startup side effect, including log files and SDL.
  const int report_status = mech3::content_report_command(argc, argv, MW3_VERSION);
  if (report_status >= 0) return report_status;
  const auto process_epoch = sdlfe::benchmark::process_creation_epoch();
  sdlfe::process_seconds();  // fixes the origin of every health line's t= (#521)
  g_start_args.assign(argv + 1, argv + argc);
  if (sdlfe::crash_box_main(argc, argv)) return 0;
  sdlfe::raise_open_file_limit();
  rekit::use_family(rekit::kBattleTechFamily);  // BT-86: before any folder or family lookup (rekit/family.h)
  rekit::register_disc_images();                // BT-124: rekit_core plus rekit_disc (rekit/disc_images.h)
  sdlfe::portable_at_start();  // first: every folder and family lookup follows it (rekit/portable.h)
  // In order with the log on stderr. Windows' CRT has no line buffering (and takes size 0 as
  // an invalid argument): unbuffered there.
#if defined(_WIN32)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
#endif
  Args a;
  try {
    if (!parse(argc, argv, a)) return 2;
    prepare_benchmark(a, process_epoch);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "mw3: benchmark: %s\n", error.what());
    return 2;
  }
  if (!a.check_mech_source.empty()) {
    if (a.install.empty()) {
      std::fprintf(stderr, "mech-source-v1: --install STOCK is required\n");
      return 1;
    }
    std::vector<std::string> notes;
    const auto why = mech3::check_mech_source(std::filesystem::u8path(a.check_mech_source), {a.install}, &notes);
    for (const auto& note : notes) std::printf("closure: %s\n", note.c_str());
    std::printf("mech-source-v1: %s\n", why.empty() ? "valid" : why.c_str());
    return why.empty() ? 0 : 1;
  }
  if (!a.check_stock_shares.empty()) {
    const auto why = mech3::check_stock_shares(std::filesystem::u8path(a.check_stock_shares), {a.install});
    std::printf("stock-shares-v1: %s\n", why.empty() ? "valid" : why.c_str());
    return why.empty() ? 0 : 1;
  }
  mech3::mods_pack_library() = a.pack_library;
  if (a.cc_assets.skin_catalog.empty())
    if (const char* catalog = std::getenv("MW34_ADDITIONAL_SKINS"))
      a.cc_assets.skin_catalog = catalog;
  platform::prepared::configure_skin_catalog(a.cc_assets.skin_catalog);
  // docs/modding-reference.md, from the readers' registries: nothing else
  // run (no SDL, no write dir, no log), so the player's folder is untouched.
  if (!a.reference.empty()) {
    std::ofstream f(a.reference, std::ios::binary);
    f << upgrades::reference::markdown();
    std::printf("mw3: the modding reference written to %s\n", a.reference.c_str());
    return f ? 0 : 1;
  }
  if (!a.editor_guide.empty()) {  // the same: docs/editor-guide.md from the editor's tips
    std::ofstream f(a.editor_guide, std::ios::binary);
    f << mech3::editor_guide_markdown();
    std::printf("mw3: the editor's guide written to %s\n", a.editor_guide.c_str());
    return f ? 0 : 1;
  }
  // --mod-report DIR: --check-mod's findings as sentences, a line each, against
  // --install (none: the files only counted); the same: no SDL, no write dir,
  // no log (the launcher's MODS reads Pirate's Moon's mods' reports so).
  if (!a.mod_report.empty()) {
    int refused = 0;
    for (const std::string& line : mech3::mod_report(a.mod_report, a.install, "", &refused)) std::printf("%s\n", line.c_str());
    return refused ? 1 : 0;
  }
  if (a.status) return print_status(a);
  if (!a.setup_ask.empty()) return serve_setup_ask(a);
  if (!a.shot.empty() || !a.launcher_shot.empty()) a.hidden = true;
  // Ours (MW1's FIXES 30): a run no player is at never holds or moves the system's pointer (pointer_hands_off.h).
  if (a.hidden || a.frames > 0 || !a.chain.empty() || !a.modes.empty()) platform::set_pointer_hands_off(true);
  mech3::mods_program_version() = MW3_VERSION;  // game_version= in mod.txt (upgrades/mods/mod_needs.h)
  // Ours (#287): a hidden arena run has no player, so it opens no controllers.
  // DirectInput's start with a force feedback wheel's driver attached (a
  // Logitech G920) deadlocked one hidden run in seven while starting up.
  const bool hidden_arena = a.hidden && !a.watch.arena_path.empty();
  const SDL_InitFlags controllers = hidden_arena || a.watch.benchmark_run ? 0 : SDL_INIT_JOYSTICK;
  // Ours (MW1 lead, 2026-11-23): on the Mac a run no player is at stays a background process: SDL's start makes
  // every process a foreground app, which took the keyboard from the app in front at each start and exit.
  if (platform::pointer_hands_off()) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | controllers)) {
    sdlfe::fatal_box(std::string("MechWarrior 3 cannot start: ") + SDL_GetError(), a.hidden);
    if (a.setup) std::printf("{\"error\": \"SDL could not start\"}\n");
    return a.setup ? rekit::kSetupFailed : 1;
  }
  platform::loading::observer = [](const auto& progress) {
    sdlfe::pump_loading_events();
    sdlfe::set_ready_status(progress.active ? progress.text : "");
  };
  // Keep the callback from outliving SDL on every early return.
  struct LoadingObserverOff {
    ~LoadingObserverOff() {
      startup_loading.reset();
      platform::loading::observer = {};
    }
  } observer_off;
  startup_loading = std::make_unique<platform::loading::Session>("native-startup", "Starting MechWarrior 3...");
  if (!a.ready_file.empty()) sdlfe::set_ready_file(a.ready_file);
  // The write dir: saves and settings, outside the install (assets-layer.md).
  // --write-dir wins; else the usual folder, or the one its pointer names (data_folder.h).
  const bool write_dir_given = !a.write_dir.empty();
  if (!write_dir_given && !sdlfe::data_folder_at_start(&a.write_dir, !a.hidden)) {
    SDL_Quit();
    return 1;
  }
  while (a.write_dir.size() > 1 && a.write_dir.back() == '/') a.write_dir.pop_back();
  // A --write-dir that does not exist is made, as SDL_GetPrefPath makes the default.
  if (!a.write_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(a.write_dir, ec);
    if (ec) std::fprintf(stderr, "mw3: cannot make the write dir %s: %s\n", a.write_dir.c_str(), ec.message().c_str());
  }
  // Everything printed from here also goes to <write dir>/mw3.log, the last
  // start's kept as mw3.old.log (ours), each line stamped with its time and
  // level, problems also in mw3-problems.log (run_log.h). With no console (the
  // launcher's runs) the files are the only output.
  sdlfe::RunLog run_log;
  if (!a.write_dir.empty() && run_log.open(a.write_dir))
    std::printf("mw3 (MechWarrior 3 rebuild) %s, log %s\n", MW3_VERSION, run_log.path().c_str());
  std::printf("mw3: timing log-open at %lld ms since process start\n",
              platform::loading::since_process_start_ms());
  // The derived cache holds remembered environment pack hashes
  // (platform/verified_digest.hpp). The write directory isolates profiles. Those hashes
  // outlive a game update; the running binary's hash invalidates everything else.
  try {
    platform::loading::Phase phase("cache-identity");
    if (!platform::derived_cache::is_disk_cache_disabled_by_env()) {
      const auto cache_write_directory = std::filesystem::u8path(a.write_dir);
      if (!cache_write_directory.is_absolute())
        throw std::runtime_error("the user write directory is not absolute");
      // The program's real file. argv[0] can be a bare name found through PATH or another
      // program's path, so without the real file the cache stays off (fail closed).
      const std::string own_path = sdlfe::restart_own_path();
      if (own_path.empty())
        throw std::runtime_error("the program's own file could not be found");
      const auto executable = std::filesystem::u8path(own_path);
      platform::derived_cache::configure_producer_identity(
          platform::integrity::sha256_file(executable));
      platform::derived_cache::configure_write_directory(cache_write_directory);
      std::printf("mw3: disk cache enabled (%llu MiB limit)\n",
          static_cast<unsigned long long>(platform::derived_cache::default_cache().cap() >> 20));
    } else {
      std::printf("mw3: disk cache disabled by MW3_DISK_CACHE\n");
      // Pack digests only (derived_cache.hpp, digest_cache): no decoded asset is reused.
      const auto digests = platform::derived_cache::digest_cache_dir_from_env();
      if (!digests.empty()) {
        platform::derived_cache::digest_cache().reconfigure(digests, 64ull << 20, true);
        std::printf("mw3: pack digest cache at %s\n", digests.u8string().c_str());
      }
    }
  } catch (const std::exception& error) {
    platform::derived_cache::default_cache().reconfigure({}, 0, false);
    platform::derived_cache::digest_cache().reconfigure({}, 0, false);
    std::fprintf(stderr, "mw3: disk cache unavailable: %s; decoding normally\n", error.what());
  }
  zutl::repair_old_names(a.write_dir);
  if (!a.hidden && !a.write_dir.empty()) sdlfe::crash_report_install("mw3", a.write_dir + "/mw3.log", true);
  // Ours (docs/launcher.md, Copies installed without the launcher): where this program is, for the launcher.
  if (!a.hidden) sdlfe::games::record_self(a.write_dir, upgrades::update::Game::kMw3, MW3_VERSION);
  if (!a.write_dir.empty()) read_config(a.write_dir, a);
  if (auto& benchmark = a.watch.benchmark_run) {
    benchmark->settings["sound"] = "off";
    benchmark->settings["disk_cache"] =
        platform::derived_cache::default_cache().is_enabled() ? "enabled" : "disabled";
    benchmark->source_sha = MW3_SOURCE_SHA;
    try {
      benchmark->executable_sha256 =
          platform::integrity::sha256_file(std::filesystem::u8path(sdlfe::restart_own_path()));
    } catch (const std::exception& error) {
      std::fprintf(stderr, "mw3: benchmark identity: %s\n", error.what());
      SDL_Quit();
      return 2;
    }
  }
  sdlfe::watch_default_hud(a.watch, a.hud_mode_given || a.cfg_hud_mode, a.pack_library, &a.hud);  // --replay3d (ours, #289)
  // A Mac app dragged straight into Applications (every Mac install before 1.8.3): moved into BattleTech/MechWarrior 3
  // and started again from there (the kit's move_loose_mac_app_at_start). Only a player's plain start: the restart
  // through `open` takes no arguments, and a run no player is at never moves anything.
  if (argc == 1 && !a.hidden && !platform::pointer_hands_off() &&
      rekit::sdl::move_loose_mac_app_at_start("mw3", "MechWarrior 3", [](const std::string& line) { std::printf("mw3: %s\n", line.c_str()); })) {
    SDL_Quit();
    return 0;  // started again from its game folder
  }
  settle_game_folder(a);
#if defined(MW3_PACKAGE_BUILD)
  clear_old_installs(a);
#endif
  if (const std::string& n = sdlfe::portable_start_note(); !n.empty() && !write_dir_given)  // portable: once, in the corner
    std::printf("mw3: portable: %s\n", n.c_str()), a.start_note += (a.start_note.empty() ? "" : " ") + n;
  // Ours (docs/mods-campaigns-plan.md): a plain start mounts no mods, the main menu plays the original;
  // mw3.cfg's mod= lines are only moved to the campaign entries (entries_migrate), mods mount for --entry
  // (and --mod NAME, for checks and modders).
  if (a.no_mods) a.mods.clear();
  if (!a.build_anim.empty()) {  // the mod's def files merged into the install's anim.zbd files, for the original
    const std::string install = !a.install.empty() ? a.install : a.cfg_install;
    std::vector<std::string> lines;
    const int errors = install.empty() ? 1 : mech3::anim_defs::build_for_original(a.build_anim, install, &lines);
    if (install.empty()) lines.push_back("error: no install to build from (--install DIR)");
    for (const std::string& line : lines) std::printf("%s\n", line.c_str());
    SDL_Quit();
    return errors ? 1 : 0;
  }
  if (!a.make_starter.empty()) {  // a starter mod from the install's files, only ever a new folder
    const std::string install = !a.install.empty() ? a.install : a.cfg_install;
    if (install.empty() || a.write_dir.empty()) {
      std::printf("error: no install or write dir to make it from (--install DIR, --write-dir DIR)\n");
      SDL_Quit();
      return 1;
    }
    const mech3::StarterMade m = mech3::starter_make(a.make_starter, install, a.write_dir + "/mods");
    std::printf("%s\n", m.message.c_str());
    SDL_Quit();
    return m.ok ? 0 : 1;
  }
  if (!a.check_mod.empty()) {  // read the mod as the game would, nothing mounted into play
    int errors = 0;
    const std::string install = !a.install.empty() ? a.install : a.cfg_install;
    for (const std::string& line : mech3::mod_check(a.check_mod, install, &errors)) std::printf("%s\n", line.c_str());
    SDL_Quit();
    return errors ? 1 : 0;
  }
  if (a.list_mods) {
    const std::vector<mech3::ModInfo> found = mech3::mods_found(a.write_dir);
    if (a.pack_library.empty())
      std::printf("mw3: mods in %s/mods: %zu\n", a.write_dir.c_str(), found.size());
    else
      std::printf("mw3: mods in %s/mods and pack library %s: %zu\n", a.write_dir.c_str(), a.pack_library.c_str(), found.size());
    for (const mech3::ModInfo& m : found) {
      const auto at = std::find(a.mods.begin(), a.mods.end(), m.folder);
      std::printf("  %s: %s%s%s%s\n", m.folder.c_str(), m.error.empty() ? (m.name + " " + m.version).c_str() : m.error.c_str(),
                  m.from_pack ? " [pack]" : "",
                  at == a.mods.end() ? "" : ", enabled #", at == a.mods.end() ? "" : std::to_string(at - a.mods.begin() + 1).c_str());
    }
    SDL_Quit();
    return 0;
  }
  // Mods by campaign (ours, docs/mods-campaigns-plan.md): mw3.cfg's mod= lines
  // moved to the campaign entries once; --entry mounts an entry's mods
  // instead of them and keeps its pilots in its own folder. One that is gone
  // or cannot be played: the plain start, said.
  if (!a.write_dir.empty())
    for (const std::string& line : mech3::entries_migrate(a.write_dir)) std::printf("mw3: %s\n", line.c_str());
  choose_entry(a);
  apply_play_options(a);
  if (a.fight_report > 0) g_fight_secs = a.fight_report, fclock::step_end_hook() = step_end;
  if (a.pin_start) fclock::start_hook() = pin_start;
  if (a.step_state > 0) step_state_start(a.step_state);
  // The options' UPGRADES page saves its switches here, beside the rest of mw3.cfg, and the game options RAW MOUSE (ours).
  // --original's five and its PRECISE MOUSE stay off for the run only: nothing of them saved.
  mech3::options_upgrades_saver() = [wd = a.write_dir, original = a.play_original](const char* key, bool on) {
    const bool off_for_this_run = std::strncmp(key, "upgrade_", 8) == 0 || std::strcmp(key, zfix::kPreciseMouseKey) == 0;
    if (original && off_for_this_run) return;
    if (!wd.empty()) sdlfe::save_config_value(wd, key, on ? "1" : "0");
  };
  mech3::options_text_saver() = [wd = a.write_dir](const char* key, const std::string& value) {
    if (!wd.empty()) sdlfe::save_config_value(wd, key, value);
  };
  mech3::app_key_calls().debug_camera = a.debug_camera;
  if (a.debug_camera) std::printf("mw3: --debug-camera: the game editor on Shift+F12 (docs/editor.md)\n");
  if (a.play_original) std::printf("mw3: --original: the five upgrades off, the game as it shipped (the always-on fixes stay)\n");
  // The launcher (ours: launcher.h, docs/launcher.md, games-layout.md): a
  // player's plain start goes straight into the game when an install is
  // found, else to the find screen alone and on into the game once there is
  // one (the launcher's main screen is mw3launcher's). Checks, shots, debug starts and a
  // named install or source go straight on.
  const bool player_start = !a.hidden && a.frames == 0 && a.shot.empty() && a.chain.empty() && a.modes.empty() &&
                            a.mission.empty() && !a.fly && a.dialog_file.empty() && a.movie.empty() &&
                            a.watch.replay_path.empty() && a.watch.replay3d_path.empty() && a.install.empty() &&
                            a.install_from.empty() && a.patch.empty() && a.original.find("-nofmv") == std::string::npos;
  // --setup (the launcher contract): the find screen alone, whatever is found.
  bool setup_only = a.setup || !a.launcher_shot.empty();  // a shot of the find screen: drawn once, then quit
  std::string look_first;  // a find to copy in (below)
  bool offer_download = false;  // no install found at a player's start: the find screen may offer the download
  std::string gone;             // with it: mw3.cfg's copy gone or no longer whole (mw3_install_gone)
  mech3::mods_other_game() = {a.other_write_dir, a.other_install};  // W15: a mod for the other game goes there
  // Shift held at the start (ours, 2026-11-21): the find screen, to choose other game files without a terminal.
  const bool choose_again = !a.no_launcher && !a.setup && (a.choose_files || (player_start && sdlfe::shift_held_now()));
  if (choose_again) {
    setup_only = true;
    std::printf("mw3: %s: the find screen, to choose the game files\n",
                a.choose_files ? "the setup menu's CHANGE (--choose-files)" : "Shift held at the start");
  }
  if (player_start && !a.no_launcher && !a.setup && !choose_again) {
    // The copy the launcher's panel shows (mw3_status_find, as find_install). Offered by the status (an older
    // rebuild's copy found while the game's own folder is set, issue #10): the find screen offers to copy it in.
    // Others, a player's installed copy among them, go straight in where they are (2026-11-28).
    const sdlfe::StatusFind f = sdlfe::mw3_status_find(recipe_places(a));
    // mw3.cfg's copy, a player's read in place, uninstalled or moved since (2026-11-28): said in plain words on the
    // find screen, never a missing file mid-load; another whole copy (the game's own folder's) is taken instead.
    if (const std::string g = sdlfe::mw3_install_gone(a.cfg_install, a.write_dir);
        !g.empty() && (!f.ok || same_folder(f.dir, a.cfg_install))) {
      setup_only = offer_download = true, gone = g;
      std::printf("mw3: %s The find screen.\n", g.c_str());
    } else if (f.ok && f.offered) {
      setup_only = true, look_first = f.dir;
      std::printf("mw3: found %s: the find screen offers to copy it in\n", f.dir.c_str());
    } else if (!f.dir.empty()) {
      find_install(a);  // the same find: taken, saved as find_install does
      // A first start's copy, taken at once: a fresh setup, counted once by the start check (docs/in-game-menu.md, Counts).
      if (a.cfg_install.empty() && !a.install.empty()) rekit::note_first_setup(a.write_dir);
    } else {
      setup_only = offer_download = true;
      std::printf("mw3: no install found: the find screen\n");
    }
  }
  if (setup_only) {
    sdlfe::LauncherOptions lo;
    lo.setup_only = setup_only;
    lo.shot = a.launcher_shot, lo.screen = a.launcher_screen;
    lo.look_first = look_first;
    lo.offer_download = offer_download, lo.gone = gone, lo.game_folder = sdlfe::mw3_game_location().folder;
    lo.choose_again = choose_again;
    lo.write_dir_fixed = write_dir_given;
    lo.write_dir = a.write_dir, lo.cfg_install = a.cfg_install, lo.cfg_mw1_game = a.cfg_mw1_game;
#ifdef MW3_GAME_DIR
    if (!std::getenv("MW3_FIND_INSTALL")) lo.more_installs.push_back(MW3_GAME_DIR);
#endif
    lo.fullscreen = false;  // the launcher's screen windowed, as mw3launcher (launcher_main.cpp); the game goes fullscreen
    lo.sound = !a.nosound;
    lo.no_import = a.no_import;
    lo.window_from(a.window_given, a.win_w, a.win_h);
    const sdlfe::LauncherChoice c = sdlfe::run_launcher(lo);
    // The find screen ended with game files where mw3.cfg named none: a fresh setup (docs/in-game-menu.md, Counts).
    if (c.kind == sdlfe::LauncherChoice::kPlay && !c.install.empty() && a.cfg_install.empty() && !choose_again)
      rekit::note_first_setup(a.write_dir);
    if (a.setup) {  // ready (the install chosen, saved) or cancelled; nothing played
      const bool ready = c.kind == sdlfe::LauncherChoice::kPlay && !c.install.empty();
      if (ready && !a.write_dir.empty()) sdlfe::save_install(a.write_dir, c.install);
      std::printf("mw3: --setup: %s\n", ready ? c.install.c_str() : "cancelled");
      SDL_Quit();
      return ready ? rekit::kSetupReady : rekit::kSetupCancelled;
    }
    if (c.kind != sdlfe::LauncherChoice::kPlay) {
      SDL_Quit();
      return 0;
    }
    a.install = c.install;
    a.launcher_window = c.window;
    if (setup_only) a.first_start = true;
  }
  if (std::getenv("MW3_START_ONLY")) {  // checks: where a start goes, and no further
    std::printf("mw3: start only: install %s\n", a.install.empty() ? "(none yet)" : a.install.c_str());
    SDL_Quit();
    return 0;
  }
  if (!a.install_from.empty() && !install_from_disc(a)) {
    SDL_Quit();
    return 1;
  }
  if (a.install.empty() && !find_install(a)) {
    SDL_Quit();
    return 1;
  }
  a.given_cc_assets = a.cc_assets;
  mount_mods(a, false);
  if (!a.patch.empty()) {
    const mech3::setup::Result r = mech3::setup::apply_patch(a.patch, a.write_dir, nullptr);
    if (a.verbose) std::printf("%s", r.detail.c_str());
    if (!r.ok) {
      std::fprintf(stderr, "mw3: %s\n", r.summary.c_str());
      if (!a.hidden) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", r.summary.c_str(), nullptr);
      SDL_Quit();
      return 1;
    }
    std::printf("mw3: %s\n", r.summary.c_str());
  }
  mount_game_files(a);
  std::error_code ec;
  if (zutl::any_case(a.install, "zbd/reader.zbd").empty()) {
    const std::string msg = "No MechWarrior 3 install at \"" + a.install +
                            "\". Start mw3 with the folder that holds Mech3.exe and zbd (README.txt).";
    std::fprintf(stderr, "mw3: %s\n", msg.c_str());
    if (!a.hidden) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", msg.c_str(), nullptr);
    SDL_Quit();
    return 1;
  }
  std::printf("mw3: install %s, write dir %s\n", a.install.c_str(), a.write_dir.c_str());
  // W15: mods the other game's IMPORT handed over, added now with this game's own check.
  if (!a.write_dir.empty() && !a.install.empty())
    for (const std::string& line : mech3::mods_take_incoming(a.write_dir, a.install)) std::printf("mw3: %s\n", line.c_str());
  // --replay and --arena (ours, #287, #289): with the install mounted, the
  // replay viewer alone, or the match's game files and log (watch_launch.h).
  if (const int code = sdlfe::watch_after_mount(a.watch, a.seed, &a.mission); code >= 0) {
    SDL_Quit();
    return code;
  }
  const mech3::DataVersion data = mech3::detect_data_version();
  std::printf("mw3: %s\n", data.describe().c_str());  // ours: assets.md, Data versions
  // The movies on a first run (ours, FIX (A): first_run_import.h): on a
  // player's plain start, not on checks, shots or debug starts, nor -nofmv.
  const bool plain = !a.hidden && a.frames == 0 && a.shot.empty() && a.chain.empty() && a.modes.empty() && a.mission.empty() && !a.fly &&
                     a.dialog_file.empty() && a.movie.empty() && a.original.find("-nofmv") == std::string::npos;
  // The movies through Windows' own Video for Windows and the install's Indeo
  // 5 codec in the 32-bit helper (ours, FIX (A): sdl_vfw.h); the importer's
  // files only when it is missing or fails.
  std::unique_ptr<sdlfe::SdlVfwHelper> vfw;
  // The codec through safe_codec (2026-11-28): a private copy, and an unknown build never from a folder every user writes.
  // Ours: --indeo-codec, the launcher's copy already checked against the original DLL's pinned identity
  // (indeo_codec_path.h), wins when it is there.
  const std::string helper = vfw_helper_path(a.vfw_helper);
  std::string codec_why;
  std::string codec;
  if (!helper.empty()) {
    codec = sdlfe::indeo_codec_path({}, a.indeo_codec);  // the given file only: no install to search
    if (codec.empty()) codec = sdlfe::safe_codec(a.install, a.write_dir, sdlfe::shared_family_roots(), &codec_why);
  }
  if (!codec_why.empty()) std::printf("mw3: movies: %s\n", codec_why.c_str());
  if (!helper.empty() && !codec.empty()) {
    vfw = std::make_unique<sdlfe::SdlVfwHelper>(helper, codec);
    const bool up = vfw->ready();
    std::printf("mw3: movies %s (%s)\n", up ? "through the Indeo helper" : "not through the Indeo helper", vfw->hello().c_str());
    if (!up) vfw.reset();
  }
  // What a player may want to do about the data and the music: in the log
  // each start, in a box on the first (ours).
  const std::vector<std::string> notes = start_notes(data, sdlfe::media_dir(a.install, a.write_dir));
  for (const std::string& n : notes) std::printf("mw3: note: %s\n", flat(n).c_str());
  if (plain && a.first_start && !notes.empty()) {
    std::string text;
    for (const std::string& n : notes) text += (text.empty() ? "" : "\n\n") + n;
    mech3::first_start_notes() = text;  // W16: in the game's box at the main menu, not a system box before the window
  }
  if (a.force_import || (plain && !a.no_import && !vfw)) sdlfe::first_run_import(a.install, sdlfe::media_dir(a.install, a.write_dir), a.force_import);

  // The network's session, before the game (ours, piece 4).
  std::unique_ptr<sdlfe::EnetTransport> net;
  if (a.net_host || !a.net_join.empty()) {
    sdlfe::NetOptions o;
    o.bind = a.net_bind;
    o.port = static_cast<uint16_t>(a.net_port >= 0 ? a.net_port : (a.net_host ? sdlfe::kDefaultPort : 0));
    net = std::make_unique<sdlfe::EnetTransport>(o);
    if (!net->ok()) {
      std::printf("mw3: network: cannot use port %u on %s\n", o.port, o.bind.c_str());
    } else {
      znet::initialise(net.get());
      net_log_handlers();
      bool ok;
      if (a.net_host) {
        znet::SessionDesc d;
        d.name = a.net_name + "'s game";
        ok = znet::host_session(d, a.net_name.c_str());
      } else {
        ok = znet::join_session(a.net_join, a.net_name.c_str());
      }
      if (ok)
        std::printf("mw3: network: %s on port %u as player %u (%s), the host %u\n",
                    a.net_host ? "hosting" : ("joined " + a.net_join).c_str(), net->port(), znet::local_id(),
                    a.net_name.c_str(), znet::session().host_id);
      else
        std::printf("mw3: network: %s failed\n", a.net_host ? "hosting" : ("joining " + a.net_join).c_str());
      // --net-wait N: the start held (up to two minutes) until N players are in.
      if (ok && a.net_wait > 0) {
        const uint64_t until = SDL_GetTicks() + 120000;
        while (znet::lists().players.size() < static_cast<size_t>(a.net_wait) && SDL_GetTicks() < until) {
          znet::poll(-1);
          SDL_Delay(10);
        }
        std::printf("mw3: network: %zu players in\n", znet::lists().players.size());
      }
      // Each pass: --net-say's line (the transport answers the LAN's search itself).
      g_net_pass = [&a] {
        static int passes = 0;
        ++passes;
        if (!a.net_say.empty() && passes == a.net_say_at) net_say(a.net_say);
      };
    }
  }
  // --arena (ours, #287): a lone host's session on the in-process hub, never
  // the ENet transport above (refused with --host and --join).
  // A watched match runs on the wall clock (below), so its log says 0: no fixed step.
  const int arena_log_frame_ms = watched_arena(a) ? 0 : a.frame_ms;
  if (!sdlfe::open_watch_session(a.watch, a.seed, arena_log_frame_ms, a.hidden && a.shot.empty())) {
    SDL_Quit();
    return 1;
  }
  int result = 1;
  try {
    if (auto& benchmark = a.watch.benchmark_run) {
      const auto fingerprint = [&](const std::string& name, const std::string& path) {
        if (!path.empty())
          benchmark->settings[name] =
              sdlfe::benchmark::content_sha256(std::filesystem::u8path(path));
      };
      benchmark->settings["game_dir"] = a.install;
      fingerprint("base_assets_sha256", a.install);
      const auto ordered = [&](const std::string& name, const std::vector<std::string>& paths) {
        for (size_t index = 0; index < paths.size(); ++index)
          fingerprint(name + "." + std::to_string(index), paths[index]);
      };
      const auto& mounts = zutl::mounts();
      std::vector<std::string> overrides;
      for (const auto& path : mounts.read)
        if (path != a.install) overrides.push_back(path);
      ordered("override_sha256", overrides);
      const auto is_in_pack = [](const std::string& asset, const std::filesystem::path& pack) {
        const auto path = std::filesystem::u8path(asset).lexically_normal();
        const auto relative = path.lexically_relative(pack);
        return !relative.empty() && *relative.begin() != "..";
      };
      std::set<std::string> pack_ids;
      std::vector<std::string> environment_packs;
      for (const auto& directory : a.watch.benchmark_packs) {
        const auto root = std::filesystem::u8path(directory).lexically_normal();
        auto pack = sdlfe::benchmark::read_pack(root);
        if (!pack_ids.insert(pack.id).second)
          throw std::runtime_error("duplicate benchmark pack ID: " + pack.id);
        std::set<std::string> chassis;
        for (const auto& model : a.cc_assets.models)
          if (is_in_pack(model.mesh, root) && is_in_pack(model.textures, root))
            chassis.insert(model.chassis);
        pack.model_chassis = chassis.size();
        if (pack.profile == "prepared-environment-v1")
          environment_packs.push_back(directory);
        benchmark->packs.push_back(std::move(pack));
      }
      for (const auto& pack : benchmark->packs) {
        const bool installed_model = pack.id == "com.mw3remaster.mw5-mechs" ||
                                     pack.id == "com.mw3remaster.updated-mw3-mechs";
        if (installed_model && !pack.model_chassis)
          throw std::runtime_error("active benchmark model pack has no bindings: " + pack.id);
      }
      benchmark->expected_model_lods = a.cc_assets.models.size();
      // The pack digests above already cover the selected environment files.
      auto available_environment = environment_packs.begin();
      for (const auto& active : a.cc_assets.environment_packs) {
        available_environment = std::find(available_environment, environment_packs.end(), active);
        if (available_environment == environment_packs.end())
          throw std::runtime_error("benchmark environment pack order differs from Play plan");
        ++available_environment;
      }
      benchmark->settings["hud"] = a.hud.mode;
      benchmark->settings["hud_text"] = std::to_string(a.hud.text);
      ordered("hud_artwork_sha256", a.hud.artwork);
      fingerprint("menu_background_sha256", a.hud.menu_background);
      fingerprint("effects_catalog_sha256", a.cc_assets.effect_light_catalog);
      fingerprint("headlight_catalog_sha256", a.cc_assets.stock_headlights);
      fingerprint("headlight_bindings_sha256", a.cc_assets.headlight_bindings);
      fingerprint("prepared_textures_sha256", a.cc_assets.textures);
      fingerprint("skin_catalog_sha256", a.cc_assets.skin_catalog);
      for (size_t index = 0; index < a.cc_assets.models.size(); ++index) {
        const auto& model = a.cc_assets.models[index];
        const auto key = "prepared_model." + std::to_string(index);
        benchmark->settings[key + ".binding"] = model.chassis + "/" + model.lod;
        fingerprint(key + ".mesh", model.mesh);
        fingerprint(key + ".textures", model.textures);
      }
      for (size_t index = 0; index < a.cc_assets.materials.size(); ++index) {
        const auto& material = a.cc_assets.materials[index];
        const auto key = "prepared_material." + std::to_string(index);
        benchmark->settings[key + ".binding"] = material.chassis + "/" + material.lod;
        fingerprint(key + ".content", material.path);
      }
      for (size_t index = 0; index < a.cc_assets.normals.size(); ++index) {
        const auto& normal = a.cc_assets.normals[index];
        const auto key = "prepared_normal." + std::to_string(index);
        benchmark->settings[key + ".binding"] = normal.chassis + "/" + normal.lod;
        fingerprint(key + ".content", normal.path);
      }
      for (size_t index = 0; index < a.cc_assets.skins.size(); ++index) {
        const auto& skin = a.cc_assets.skins[index];
        const auto key = "prepared_skin." + std::to_string(index);
        benchmark->settings[key + ".binding"] =
            skin.chassis + "/" + skin.lod + "/" + std::to_string(skin.index);
        fingerprint(key + ".content", skin.path);
      }
    }
    FrameTraceSession frame_trace_session(a);
    result = run(a, vfw.get());
    std::printf("mw3: closed, result %d\n", result);
  } catch (const std::exception& error) {
    sdlfe::log::line(sdlfe::log::Level::error, "mw3: rendering failed: %s\n", error.what());
    if (a.watch.benchmark_run) a.watch.benchmark_run->invalidate({}, error.what());
  }
  if (auto& benchmark = a.watch.benchmark_run) {
    if (result != 0) benchmark->invalidate({}, "game exited with an error");
    try {
      if (!benchmark->write_results()) result = 1;
    } catch (const std::exception& error) {
      std::fprintf(stderr, "mw3: benchmark output failed: %s\n", error.what());
      result = 1;
    }
  }
  sdlfe::close_watch(a.watch);  // the arena's hooks off and its session shut, before SDL goes
  g_net_pass = nullptr;
  vfw.reset();
  SDL_Quit();  // after every SDL object above is gone
  return result;
}
}  // namespace

namespace {

// --- The setup menu inside the game (ours; rekit/sdl/game_menu.h, docs/in-game-menu.md) ---

// Its pause: the original's own, the frame window's deactivation (0x00590c00), as when the window loses the focus
// (the game editor's Pause box is its half, 0x0058fa80): no state updates, so nothing moves and nothing catches up;
// the game's sounds silent as when the window is away. Held while the menu is up (the focus coming back does not
// wake it); the menu's closing gives back what the focus then says.
struct MenuPause {
  rekit::sdl::GameMenu* menu = nullptr;
  bool held = false, was_active = false;
  uint32_t idle_ms = 100;
  uint64_t last_present_ms = 0;
  int game_frames = 0;           // presents the game made (none while held, but in a network game)
  int upgrades_step = 0;  // UPGRADES in a mission, as a player goes: 1 the pause screen up, 2 its OPTIONS pressed, then the page
  // Checks: MW3_MENU_AT=N[:keys] opens it at the game's Nth frame and presses `keys` (d u l r: the arrows, e: Enter);
  // MW3_MENU_AT=notice[:keys] presses the menu's own keys once the kit says its update notice (opening the prompt);
  // MW3_MENU_KEYS=keys@F[;keys@F] presses keys at the menu's Fth frame however it opened (the update prompt);
  // MW3_MENU_SHOT=PATH[@F][;PATH@F] captures at the menu's Fth frame (MW3_MENU_SHOT_AFTER, 10, without @F);
  // MW3_MENU_CLOSE=1 closes it after the last. The clock is said at both ends.
  int open_at = 0, menu_frames = 0;
  bool at_notice = false, notice_said = false;  // MW3_MENU_AT=notice; the kit logged "menu: the update notice:"
  bool in_mission = false;  // MW3_MENU_IN_MISSION=1: N counts the frames of a campaign mission (the core state), not the run's
  int mission_frames = 0;
  bool say_next_dt = false;  // the first frame after the menu: its step said (the time away is not caught up)
  std::string keys;
  struct Timed {
    int frame;
    std::string what;
    bool done = false;
  };
  std::vector<Timed> timed_keys, shots;
  bool close_after = false;
  int frames_at_open = 0;
  float mission_time_at_open = 0, scaled_at_open = 0;
};

rekit::sdl::Theme menu_theme() {
  rekit::sdl::Theme t;
  t.header = "MECHWARRIOR 3";
  // The game's badge beside the header (2026-11-28: every game's menu its launcher medallion), shipped in program_dir
  // as setup-kit-settings.json is; without it the kit draws the header alone.
  const std::filesystem::path badge = std::filesystem::path(sdlfe::program_dir()) / "badge_mw3.png";
  std::error_code ec;
  if (std::filesystem::is_regular_file(badge, ec)) t.badge = badge.string();
  std::printf("mw3: menu: badge %s\n", t.badge.empty() ? "missing (badge_mw3.png not beside the program)" : "badge_mw3.png");
  return t;
}

// UPGRADES: MechWarrior 3's own Upgrades page (the options' UPGRADES, options_menu.h). In the menus it is pushed
// over the screen there; in a mission the way a player reaches it, the pause screen's OPTIONS then UPGRADES (the
// page is made there), so its BACK returns to the options and then the pause screen's RESUME.
// Where UPGRADES can open: a mission (through its pause screen) or wherever the options' Upgrades page exists with no
// state change pending (the main menu's screens); not while the game is still starting or changing screens. The menu
// dims the entry elsewhere.
bool upgrades_reachable(mech3::Mech3App& app) {
  return app.current() == &mech3::states().core || (mech3::options_upgrades_state() && app.pending() == 0);
}

void open_upgrades(MenuPause& mp, mech3::Mech3App& app, mech3::GameEngine& engine) {
  zgame::State* cur = app.current();
  if (cur == &mech3::states().core) {
    mp.upgrades_step = 1;
    app.push(app.state(3), 0);
    std::printf("mw3: menu: UPGRADES: the pause screen, then its Upgrades page\n");
    return;
  }
  if (const zgame::Handle u = mech3::options_upgrades_state(); u && app.pending() == 0) {
    engine.push_state(u, 0);
    std::printf("mw3: menu: UPGRADES: the Upgrades page\n");
    return;
  }
  int at = -1;
  for (int i = 0; i <= 10; ++i)
    if (app.state(i) == cur) at = i;
  std::printf("mw3: menu: UPGRADES: not here (state %d, %d pending; the main menu's options or a mission's pause have it)\n",
              at, app.pending());
}

rekit::sdl::MenuHooks menu_hooks(const Args& a, mech3::Mech3App& app, mech3::GameEngine& engine, sdlfe::SdlWindow& window,
                                 sdlfe::SdlInput& input, platform::SoundOutput* sound, sdlfe::SdlPump& pump,
                                 MenuPause& mp) {
  rekit::sdl::MenuHooks h;
  h.window = window.sdl();
  // Ours: the menu's layer is the SDL GPU renderer's (SdlRender3D::set_layer); Core Critical's Vulkan renderer has none yet.
  h.draw = [&window](const rekit::sdl::MenuImage& im) {
    if (auto* r = dynamic_cast<sdlfe::SdlRender3D*>(window.render())) r->set_layer(im.pixels, im.w, im.h, im.pitch, im.serial);
  };
  // Ours: the editor's ImGui sees each event before the menu (pump.overlay_event), so the menu hands the game's to zInput.
  h.deliver = [&input](const SDL_Event& e) { input.on_event(e); };
  auto* out = dynamic_cast<sdlfe::SdlSoundOutput*>(sound);
  h.pause = [&mp, &app, &input, &engine, out] {
    mp.held = true, mp.was_active = app.active();
    if (mp.was_active) app.on_window_activate(0);
    if (out) out->set_focused(false);
    mp.idle_ms = app.idle_wait_ms_, app.idle_wait_ms_ = 16;
    mp.frames_at_open = mp.game_frames, mp.mission_time_at_open = engine.mission_time();
    mp.scaled_at_open = ztimer::state().total_scaled;
    input.refresh();
  };
  h.resume = [&mp, &app, &input, &engine, &pump, out] {
    mp.held = false, app.idle_wait_ms_ = mp.idle_ms, mp.say_next_dt = true;
    const bool focus = input.focused() || pump.stays_active;
    if (mp.was_active && focus) app.on_window_activate(1);
    if (out) out->set_focused(focus);
    std::printf("mw3: menu: the game resumed: %d game frames and %.3f s of mission time while it was up (mission time "
                "%.3f s; the timer's total %.3f s on)\n", mp.game_frames - mp.frames_at_open,
                engine.mission_time() - mp.mission_time_at_open, engine.mission_time(),
                ztimer::state().total_scaled - mp.scaled_at_open);
    input.refresh();
  };
  h.title = "MechWarrior 3", h.version = MW3_VERSION;
  h.user_folder = a.write_dir;
  h.log_file = a.write_dir.empty() ? std::string() : (std::filesystem::path(a.write_dir) / "mw3.log").string();
  {
    std::error_code ec;
    h.files_in_use = a.install.empty() ? std::string() : std::filesystem::absolute(a.install, ec).lexically_normal().string();
  }
  // A fallback only: assets/setup-kit-settings.json, shipped beside the program (program_dir), names the report page
  // and the catalogs, and wins, as do the signed catalog's live values and a player's copy in the write dir
  // (rekit/settings.h; docs/in-game-menu.md, The kit's settings file). The keys stay compiled in, below.
  h.report_url = "https://github.com/telltaleatheist/mech3-re/issues";
  h.install = sdlfe::install_kind();
  h.program_dir = sdlfe::program_dir();
  // MechWarrior 3's install is read only: everything it writes goes to the write dir (zutl::open), so no file of
  // the install is rewritten (MenuHooks::rewritten stays empty).
  h.check_game_files = [install = h.files_in_use, wd = a.write_dir] { return mech3::setup::own_check(install, wd); };
  h.restart_for_setup = [&pump] {
    sdlfe::RestartTo to;
    to.choose_files = true;
    sdlfe::restart_ask(to);
    pump.post_quit();  // closed as the window's close button does, then started again on the find screen
  };
  if (!a.write_dir.empty()) {
    const std::filesystem::path wd(a.write_dir);
    h.settings = {(wd / "settings.reg").string(), (wd / "mw3.cfg").string(), (wd / "keys").string()};
    h.reset_settings = [&engine, wd = a.write_dir] {
      std::string why;
      const bool ok = upgrades::reset::options_and_controls(engine, &why);
      for (const std::string& k : upgrades::reset::config_keys()) sdlfe::remove_config_value(wd, k);
      upgrades::reset::config_defaults();
      std::printf("mw3: menu: settings reset to their defaults%s%s\n", ok ? "" : ": ", why.c_str());
      return ok;
    };
  }
  // UPDATES (the kit's engine, rekit/sdl/update.h; docs/in-game-menu.md): MechWarrior 3's own releases on the homes
  // the signed catalog lists (GitHub, then the mirror), the catalog asked where the launcher asks it (the hub's
  // assets/launcher/sources.json) and checked against the same key; an update installed in place of this copy, the
  // player's pilots and settings backed up first, then this start's arguments again. Started by the launcher, the
  // game never prompts (the launcher updates it). MW3_UPDATE_WORLD=DIR (checks): a stand-in world of file:/// addresses
  // (DIR/catalog.json, signed by MW3_UPDATE_KEY), and only DIR/install replaced.
  // A development build (no package) has no update source: it cannot be updated, so it never checks or prompts.
  const char* world = SDL_getenv("MW3_UPDATE_WORLD");
  if (h.install != rekit::InstallKind::kDevelopment || (world && *world))
    h.update.recipe = {"mw3", "mech3-re", "v", MW3_VERSION, sdlfe::update_file(h.install), h.install};
  // The family folder (kit DESIGN.md, Where a game lives): a Setup copy in the old default folder moves into
  // <family root>\MechWarrior 3 at its update; any other folder is the player's pick and stays.
  h.update.game_name = "MechWarrior 3", h.update.old_defaults = {"MechWarrior 3 Rebuild"};
  // The catalogs: a fallback too, for a copy without the settings file (it wins; never with MW3_UPDATE_WORLD's file://).
  h.update.catalogs = {"https://reverse-engineered.com/launcher/catalog.json",
                       "https://raw.githubusercontent.com/telltaleatheist/mw3-re/main/catalog/games.json",
                       "https://git.owenmorgan.com/telltaleatheist/mw3-re/raw/branch/main/catalog/games.json"};
  h.update.keys = {"4e2d26a76ab9f92876ca86aa915b9d61de1ed93b854610be07c70179136bfced"};
  // Counts (the kit's docs/counts.md): an install and an update, once each, to the signed catalog's "counts" (this
  // address when the start's check read none); mw3.cfg's send_counts=0 sends nothing.
  h.update.counts_url = "https://reverse-engineered.com/launcher/hit";
  h.update.counts_on = [on = a.send_counts] { return on; };
  if (!a.write_dir.empty())
    for (const char* p : {"pilots", "settings.reg", "mw3.cfg", "keys", "configs"})  // configs: saved controls
      h.update.keep.push_back((std::filesystem::path(a.write_dir) / p).string());
  h.update.restart_args = sdlfe::restart_args(g_start_args, sdlfe::RestartTo{});
  if (world && *world) {
    const std::filesystem::path w(world);
    // file:/// with a drive path too (file:///E:/...): the kit's fetch takes only file:/// (2026-11-28).
    const std::string cat = (w / "catalog.json").generic_string();
    h.update.catalogs = {"file://" + std::string(cat.rfind('/', 0) == 0 ? "" : "/") + cat};
    const char* key = SDL_getenv("MW3_UPDATE_KEY");
    h.update.keys = {key ? key : ""};
    h.update.temp = (w / "temp").string();
    h.update.target = (w / "install").string(), h.update.marker = "mw3";
    h.update.allow_file = true, h.update.no_restart = true;
    // A stand-in world never counts at the site: MW3_COUNTS_TO (a stand-in server) or no address.
    const char* counts_to = SDL_getenv("MW3_COUNTS_TO");
    h.update.counts_url = counts_to ? counts_to : "";
  }
  // Core Critical (core_critical_updates.h): no upstream update source. An empty source is not usable(), so the kit
  // never starts its update check, never sends a count and shows no update in the menu. Cleared here, after
  // upstream's block, so that block stays as upstream wrote it for the weekly merges.
  if constexpr (!sdlfe::kUpstreamUpdates) h.update = rekit::sdl::UpdateSource{};
  h.quit = [&pump] { pump.post_quit(); };  // as the window's close button: the game's own way out
  h.start_note = a.start_note;  // ours: said once in the corner, before the SETUP hint
  // Checks (RE_KIT_TEST) open no page or folder in the player's browser or file manager: the address is logged only.
  h.open_url = [](const std::string& url) {
    if (SDL_getenv("RE_KIT_TEST")) {
      std::printf("mw3: menu: (a check) not opened: %s\n", url.c_str());
      return true;
    }
    return SDL_OpenURL(url.c_str());
  };
  h.runs_on = [&engine] { return engine.run_while_inactive(); };  // a network game runs on under the menu (W45)
  h.entries.push_back({"UPGRADES", [&mp, &app, &engine] { open_upgrades(mp, app, engine); },
                       [&app] { return upgrades_reachable(app); }, "In the main menu or a mission"});
  h.log = [&mp](const std::string& line) {
    std::printf("mw3: %s\n", line.c_str());
    if (line.rfind("menu: the update notice:", 0) == 0) mp.notice_said = true;  // MW3_MENU_AT=notice
  };
  return h;
}

// The checks' keys into the menu, as a player presses them (d u l r: the arrows, e: Enter).
void menu_keys(rekit::sdl::GameMenu& menu, const std::string& keys) {
  for (const char k : keys) {
    const SDL_Scancode sc = k == 'd' ? SDL_SCANCODE_DOWN : k == 'u' ? SDL_SCANCODE_UP : k == 'l' ? SDL_SCANCODE_LEFT
                            : k == 'r' ? SDL_SCANCODE_RIGHT : SDL_SCANCODE_RETURN;
    for (const bool down : {true, false}) {
      SDL_Event ev{};
      ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      ev.key.scancode = sc, ev.key.key = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, false), ev.key.down = down;
      menu.event(ev);
    }
  }
}

// "a@3;b@7" as (3, "a"), (7, "b"); a part without @ at `plain`.
std::vector<MenuPause::Timed> timed_list(const char* v, int plain) {
  std::vector<MenuPause::Timed> out;
  std::string all = v ? v : "";
  for (size_t at = 0; at <= all.size() && !all.empty();) {
    const size_t end = std::min(all.find(';', at), all.size());
    const std::string part = all.substr(at, end - at);
    const size_t m = part.rfind('@');
    if (!part.empty()) out.push_back({m == std::string::npos ? plain : std::max(1, std::atoi(part.c_str() + m + 1)), part.substr(0, m)});
    at = end + 1;
  }
  return out;
}

// Each pass of the app's loop: the checks' opening, the pause screen's Upgrades page once it is up, and the frame
// shown again under the menu while the game is held (the game draws none then).
void menu_pass(MenuPause& mp, rekit::sdl::GameMenu& menu, mech3::Mech3App& app, mech3::GameEngine& engine,
               sdlfe::SdlRender3D* r) {
  if (mp.upgrades_step && app.pending() == 0) {
    mech3::PauseState& pause = mech3::states().pause;
    if (mp.upgrades_step == 1 && app.current() == &pause) {
      auto* p = dynamic_cast<mech3::PauseScreen*>(engine.screen_of(pause.screen_));
      if (p) p->on_button(mech3::PauseScreen::kOptions, 0, 0), mp.upgrades_step = 2;
    } else if (mp.upgrades_step == 2 && app.current() != &pause) {
      mp.upgrades_step = 0;
      if (const zgame::Handle u = mech3::options_upgrades_state()) engine.push_state(u, 0);
    } else if (app.current() != &pause && app.current() != &mech3::states().core) {
      mp.upgrades_step = 0;  // the mission left meanwhile
    }
  }
  const int counted = mp.in_mission ? mp.mission_frames : mp.game_frames;
  if (mp.open_at > 0 && counted >= mp.open_at && !menu.is_open()) {
    mp.open_at = 0;
    menu.show();
    std::printf("mw3: menu: opened at game frame %d (MW3_MENU_AT)\n", mp.game_frames);
    menu_keys(menu, mp.keys);
  }
  if (mp.at_notice && mp.notice_said && !menu.is_open()) {
    mp.at_notice = false;
    std::printf("mw3: menu: its keys pressed at the update notice (MW3_MENU_AT)\n");  // before: the prompt says itself
    for (const bool down : {true, false}) {  // the menu's keys, as a player presses them: the waiting prompt opens
      SDL_Event ev{};
      ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      ev.key.scancode = SDL_SCANCODE_F1, ev.key.key = SDLK_F1, ev.key.mod = rekit::sdl::GameMenu::keys(), ev.key.down = down;
      menu.event(ev);
    }
    menu_keys(menu, mp.keys);
  }
  if (!r || !mp.held || engine.run_while_inactive()) return;
  if (SDL_GetTicks() - mp.last_present_ms < 16) return;
  ++mp.menu_frames;
  for (MenuPause::Timed& k : mp.timed_keys)
    if (!k.done && mp.menu_frames >= k.frame) {
      k.done = true;
      std::printf("mw3: menu: keys %s at its frame %d (MW3_MENU_KEYS)\n", k.what.c_str(), mp.menu_frames);
      menu_keys(menu, k.what);
    }
  bool shots_left = false;
  for (MenuPause::Timed& t : mp.shots) {
    if (!t.done && mp.menu_frames >= t.frame && !shots_left) {
      t.done = true;
      r->capture_next(t.what.c_str());
      std::printf("mw3: menu: wrote %s\n", t.what.c_str());
    }
    shots_left = shots_left || !t.done;
  }
  r->present();
  if (mp.close_after && !mp.shots.empty() && !shots_left) {
    mp.close_after = false;
    menu.hide();
  }
}

// One game session: from the engine's start to its close, in a window that is already open. `left_by_exit`: it
// ended in the game's Exit state, which frees the game's data; the window's close button can end it without.
int play_session(const Args& a, sdlfe::SdlWindow& window, platform::VideoForWindows* vfw, bool* left_by_exit);

int run(const Args& a, platform::VideoForWindows* vfw) {
  sdlfe::SdlWindow window;
  if (a.watch.benchmark_run &&
      !window.open_benchmark(a.win_w, a.win_h, a.watch.benchmark_window_mode != "windowed"))
    throw std::runtime_error(std::string("could not open benchmark window: ") + SDL_GetError());
  if (a.backend == sdlfe::RendererBackend::sdl &&
      (a.quality.antialiasing != "off" || a.quality.anisotropy != "1" || !a.cc_assets.empty()))
    return std::fprintf(stderr, "mw3: Core Critical options require a Core Critical Vulkan backend\n"), 1;
  if (a.watch.benchmark_run)
    std::printf("mw3: benchmark window shown at %lld ms since process start\n",
                platform::loading::since_process_start_ms());
  auto environment_phase = std::make_unique<platform::loading::Phase>("environment-pack-registration");
  auto selected_assets = a.cc_assets;
  if (!selected_assets.environment_packs.empty())
    std::fprintf(stderr, "Environment packs requested: %zu\n",
                 selected_assets.environment_packs.size());
  if (!selected_assets.environment_packs.empty())
    selected_assets.environment =
        std::make_shared<const platform::prepared::EnvironmentSelection>(
            platform::prepared::load_environment_packs(
                selected_assets.environment_packs));
  if (selected_assets.environment)
    std::fprintf(stderr,
                 "Environment packs admitted: %zu regions, %zu banks, %zu "
                 "authored and %zu world catalogs\n",
                 selected_assets.environment->regions.size(),
                 selected_assets.environment->banks.size(),
                 selected_assets.environment->authored_manifests.size(),
                 selected_assets.environment->world_manifests.size());
  struct BankScope {
    std::shared_ptr<const zutl::BankOverrides> previous;
    ~BankScope() { zutl::set_bank_overrides(std::move(previous)); }
  } bank_scope{zutl::set_bank_overrides(
      selected_assets.environment ? std::make_shared<const zutl::BankOverrides>(
                                        selected_assets.environment->banks)
                                  : nullptr)};
  environment_phase.reset();
  auto renderer_phase = std::make_unique<platform::loading::Phase>("window-renderer-init");
  if (!window.init(a.hidden, a.launcher_window, a.backend, a.quality,
                   selected_assets)) {
    if (a.watch.benchmark_run)
      throw std::runtime_error("could not initialize the benchmark window or Vulkan renderer");
    // The reason is in the line before this (SdlWindow::init).
    // Ours (docs/linux.md, Vulkan): SDL's words, then what to install when Vulkan is what is missing.
    const std::string why = SDL_GetError();
    const std::string help = sdlfe::vulkan_help(sdlfe::vulkan_check());
    sdlfe::fatal_box(std::string("MechWarrior 3 could not open its window or graphics (Vulkan on Linux): ") + why +
                         (help.empty() ? "" : "\n\n" + help),
                     a.hidden);
    return 1;
  }
  renderer_phase.reset();
  // A session that asks for other mods ends as on QUIT. Where it can, the next one starts in this window;
  // else the program starts again (main).
  Args session = a;
  for (;;) {
    bool left_by_exit = false;
    const int result = play_session(session, window, vfw, &left_by_exit);
    sdlfe::RestartTo to;
    if (result != 0 || !sdlfe::restart_asked(&to)) return result;
    if (!can_switch_mods(session, to)) {
      sdlfe::restart_ask(to);
      return result;
    }
    if (!left_by_exit) return result;  // the player closed the window just after choosing the mode
    // The closed session's own quit message (SdlPump::post_quit) would end the next one at once. The window's
    // close button sends another one, which stays for the next session.
    SDL_FlushEvent(SDL_EVENT_QUIT);
    // Closed by the next session once its first screen is ready, as a start's is.
    startup_loading = std::make_unique<platform::loading::Session>("mods-switch", "Loading...");
    sdlfe::SdlInput no_input;  // the loading display's: what is pressed meanwhile is dropped
    sdlfe::LoadingDisplay loading_display(window.sdl(), &no_input, a.hidden);
    platform::loading::checkpoint(true);
    const std::vector<std::string> args_before = g_start_args;
    try {
      switch_mods(session, to);
      session.window_in_use = true;
      session.cc_assets.environment = selected_assets.environment;
      if (window.render()) window.render()->select_prepared_assets(session.cc_assets);
      std::printf("mw3: mods switched without a new start: %zu mounted\n", session.mods.size());
    } catch (const std::exception& error) {
      sdlfe::log::line(sdlfe::log::Level::warn, "mw3: the mods could not be switched here: %s; starting again\n",
                       error.what());
      startup_loading.reset();
      g_start_args = args_before;
      sdlfe::restart_ask(to);
      return result;
    }
  }
}

int play_session(const Args& a, sdlfe::SdlWindow& window, platform::VideoForWindows* vfw, bool* left_by_exit) {
  sdlfe::SdlInput input;
  input.joystick_disabled = a.cfg_joystick_disabled;
  input.joystick_want = a.cfg_joystick, input.joystick_axes = a.cfg_joystick_axes;
  input.controller_profile_path = a.controller_profile;
  if (!a.input_bindings.empty()) {
    size_t count = 0;
    input.set_input_bindings(a.input_bindings, &count);
    std::printf("mw3: input bindings: loaded %zu extended bindings\n", count);
  }
  if (auto* r = window.render()) input.set_headlight_wheel(r->headlight_wheel_mask());
  sdlfe::LoadingDisplay loading_display(window.sdl(), &input, a.hidden);
  g_step_input = &input;  // --step-state's mouse
  sdlfe::SdlForceDevice force([&input] { return input.joystick(); });  // FIX (A): IFORCE2 as rumble (sdl_force.h)
  // Ours (issue #22): RUMBLE switched on the game options plays again what is playing, or stops it.
  upgrades::rumble::changed() = [&force] { force.refresh(); };
  struct RumbleUnhook {
    ~RumbleUnhook() { upgrades::rumble::changed() = nullptr; }
  } rumble_unhook;
  input.window = window.sdl();
  int focus_at = 0, focus_passes = 0;  // MW3_FOCUS_AT (checks)
  input.shape = &window.shape();       // any_resolution: the frame's rect, not 640 (sdl_fit.h)
  // Ours (issue #15): RAW MOUSE, the game options' (zfix raw_mouse); on the
  // Mac its counts from GCMouse (sdl_rawmouse.h), not in a hidden run, whose
  // motion is the checks' own SDL events.
  input.raw_mouse = [] { return zfix::options().raw_mouse; };
#if defined(__APPLE__)
  if (!a.hidden && sdlfe::raw_mouse_start()) input.raw_counts = sdlfe::raw_mouse_take;
#endif
  // The MODS screen's ADD MOD (ours, mods_menu.h): SDL's pickers, their
  // answer handed to the screen (it may come on another thread); the mods
  // folder in the system's file browser; which game, when a mod cannot tell.
  mech3::mods_menu_install() = a.install;
  {
    static SDL_Window* parent = nullptr;
    parent = window.sdl();
    mech3::ModsMenuPlatform& mp = mech3::mods_menu_platform();
    static std::string scripted;
    scripted = a.pick;
    mp.pick = [](bool folder) {
      if (!scripted.empty()) return mech3::mods_menu_picked(scripted);
      auto done = [](void*, const char* const* list, int) { mech3::mods_menu_picked(list && list[0] ? list[0] : ""); };
      static const SDL_DialogFileFilter filters[] = {{"Mods (.zip, .7z, .rar), mech loadouts (.m3c)", "zip;7z;rar;m3c"}};
      sdlfe::open_picker({folder ? sdlfe::PickerKind::kOpenFolder : sdlfe::PickerKind::kOpenFile, done, nullptr, parent, filters, 1});
    };
    // EXPORT: the system's save box in the player's documents, the mod's
    // "<name> <version>.zip" offered.
    static std::string scripted_save;
    scripted_save = a.save_pick;
    mp.save = [](const std::string& file_name) {
      if (!scripted_save.empty()) return mech3::mods_menu_picked(scripted_save);
      auto done = [](void*, const char* const* list, int) { mech3::mods_menu_picked(list && list[0] ? list[0] : ""); };
      static const SDL_DialogFileFilter filters[] = {{"Zip archive (.zip)", "zip"}};
      const char* docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
      static std::string start;
      start = docs ? (std::filesystem::path(docs) / file_name).string() : file_name;
      sdlfe::open_picker({sdlfe::PickerKind::kSaveFile, done, nullptr, parent, filters, 1, start.c_str()});
    };
    mp.open_folder = [](const std::string& dir) { return sdlfe::open_folder(dir); };
    // --pick: no box, this game; else unset, and MODS asks in the game's own box (W16).
    if (!scripted.empty()) mp.ask_game = [](const std::string&) { return mech3::mods_game() == "mw3pm" ? 2 : 1; };
  }
  window.set_auto_size(!a.window_given);
  // Fullscreen by default (ours): the desktop's size, the frame fitted in it
  // (sdl_fit.h). Checks and shots stay in a window.
  // A later session in the same window leaves it as the player has it (Alt+Enter).
  if (!a.window_in_use)
    window.set_fullscreen(a.watch.benchmark_run
        ? a.watch.benchmark_window_mode != "windowed"
        : !a.windowed && !a.window_given && !a.hidden && a.frames == 0 && a.chain.empty() && a.modes.empty());
  // FIX (B): a first start's mission at the desktop's size; checks and shots keep 640x480.
  // MW3_FIRST_START=1 keeps it on in a check (sdl_first_start_takes_the_desktop).
  const bool play_run_size = (!a.hidden && a.frames == 0 && a.chain.empty() && a.modes.empty()) ||
                             std::getenv("MW3_FIRST_START") != nullptr;
  // The 3D replay, scripted ones too, plays at the screen's shape (options.cpp, ours #289).
  const bool replay3d = !a.watch.replay3d_path.empty();
  mech3::set_replay_screen(replay3d);
  window.set_first_start_desktop(play_run_size || replay3d);
  // FIX (B): the launcher passes its resolution as --window WxH; a play run's frame (the menus'
  // canvas and the mission) follows it rather than a saved or desktop size (resolution.md).
  if ((a.watch.benchmark_run || (play_run_size && a.window_given)) && a.win_w > 0 && a.win_h > 0)
    window.set_launch_size(a.win_w, a.win_h);
  sdlfe::SdlZinHost zin_host(&input);
  sdlfe::FrontendInputLifetime input_lifetime(zin_host);
  sdlfe::SdlClock clock;
  // A watched arena match (ours, #516) keeps the wall clock, as Play and
  // Training do: the game steps by the real time between frames, so it plays
  // at real speed whatever the frame rate. With the fixed --frame-ms step a
  // slow window was slow motion and a fast one fast-forward. A hidden match
  // keeps the fixed step, so its log repeats byte for byte.
  clock.frame_ms = watched_arena(a) ? 0u : static_cast<uint32_t>(a.frame_ms);
  // A network run's frames keep the wall clock too: the peers' packets come in
  // real time, and a build that draws fast ran its game clock far ahead of them.
  clock.paced = clock.frame_ms > 0 && (a.net_host || !a.net_join.empty() || a.net_port >= 0 || !a.net_lan.empty() || a.net_soak);
  if (!a.step_log.empty() && !mech3::step_log_open(a.step_log)) {
    std::fprintf(stderr, "mw3: --step-log: cannot write %s\n", a.step_log.c_str());
    return 1;
  }
  // --seed: every srand(time()) takes N instead (with --frame-ms a run repeats).
  if (a.seed >= 0) {
    crt::rand_fixed_seed() = static_cast<uint32_t>(a.seed);
    std::printf("mw3: rand seeded with %lld\n", static_cast<long long>(a.seed));
  }
  // --movie with --nosound: the movie's clock steps a quarter frame (1/60 s)
  // each time it is read, the silent sound's cursor follows the same time.
  struct StepClock : platform::Clock {
    double ms = 0;
    uint32_t ticks_ms() override { return static_cast<uint32_t>(ms += 1000.0 / 60.0); }
  } movie_clock;
  struct ReadClock : platform::Clock {
    const StepClock* c = nullptr;
    uint32_t ticks_ms() override { return static_cast<uint32_t>(c->ms); }
  } sound_clock;
  sound_clock.c = &movie_clock;
  const bool stepped = !a.movie.empty() && a.nosound;
  sdlfe::SdlAlert alert(window.sdl(), a.hidden);
  // MW3_R3D_RECORD=<file>:<from>:<to> (ours, checks): presents [from, to) of what the game hands the renderer,
  // written for replay into another (platform/render_record.h; the browser's renderer compared, docs/web-trial.md).
  std::unique_ptr<platform::RecordingRender3D> r3d_record;
  if (const char* rec = std::getenv("MW3_R3D_RECORD")) {
    const std::string spec = rec;
    const size_t c1 = spec.rfind(':', spec.rfind(':') - 1), c2 = spec.rfind(':');
    if (c1 != std::string::npos && c2 != std::string::npos && c1 < c2) {
      r3d_record = std::make_unique<platform::RecordingRender3D>(window.render(), spec.substr(0, c1),
                                                                 std::atoi(spec.c_str() + c1 + 1), std::atoi(spec.c_str() + c2 + 1));
      std::printf("mw3: recording the renderer's calls to %s\n", spec.substr(0, c1).c_str());
    }
  }
  platform::Render3D* const render3d = r3d_record ? static_cast<platform::Render3D*>(r3d_record.get()) : window.render();
  // Ours: the screen takes the frame renderer itself (Core Critical's HUD, menu background and editor calls), so the
  // recording holds the game's calls, not the screen's present.
  sdlfe::SdlScreen2D screen(window.render(), a.hud, window.sdl(), &window.shape(), a.hud_selection);
  std::unique_ptr<platform::SoundOutput> sound;
  if (a.nosound) {
    auto silent = std::make_unique<platform::SilentSoundOutput>();
    silent->clock = stepped ? static_cast<platform::Clock*>(&sound_clock) : &clock;  // the movies' sound sets their frame
    sound = std::move(silent);
  }
  else sound = std::make_unique<sdlfe::SdlSoundOutput>();
  // Ours: --nosound means no audio device for the music too, as for the sounds; so does a run no player is at
  // (pointer_hands_off.h). Its requests are kept (platform::SilentMusicOutput); a player's run is unchanged.
  const std::unique_ptr<platform::MusicOutput> music = sdlfe::music_output_for(a.nosound, platform::pointer_hands_off());
  mech3::MountFiles files;

  mech3::Platform p;
  p.window = &window, p.alert = &alert, p.clock = &clock, p.input = &input, p.force = &force, p.vfw = vfw, p.sound = sound.get();
  p.hd_movies = a.hd_movies;
  if (stepped) p.movie_clock = &movie_clock;
  // Ours (#1303): a --frame-ms clock isn't real time either, so an HD movie
  // must not run on it between the sound's steps (Platform::movie_clock).
  else if (clock.frame_ms) p.movie_clock = &clock;
  p.music = music.get(), p.files = &files, p.render = render3d, p.screen = &screen;
  p.window_width = a.win_w, p.window_height = a.win_h;
  // The registry's keys as a file in the write dir (docs/settings.md).
  platform::RegFile settings(a.write_dir.empty() ? std::string() : a.write_dir + "/settings.reg");
  if (!a.write_dir.empty()) p.settings = &settings;
  p.ram_mb = static_cast<uint32_t>(SDL_GetSystemRAM());
  // The multiplayer screens' transport (FIX (A): DirectPlay's instance): UDP
  // 27930, or a port the system picks when it is taken (another game here).
  std::unique_ptr<sdlfe::EnetTransport> menu_net;
  std::unique_ptr<sdlfe::PortMapper> menu_upnp;  // after menu_net: gone first, the mapping removed
  p.network_open = [&menu_net, &menu_upnp, &a]() -> znet::Transport* {
    sdlfe::NetOptions o;
    o.bind = a.net_bind;
    o.port = static_cast<uint16_t>(a.net_port >= 0 ? a.net_port : sdlfe::kDefaultPort);
    o.discovery_port = a.net_discovery;
    o.dedicated_client = true;
    o.dedicated_rounds = true;
    menu_net = std::make_unique<sdlfe::EnetTransport>(o);
    if (!menu_net->ok()) {
      o.port = 0;
      menu_net = std::make_unique<sdlfe::EnetTransport>(o);
    }
    if (!menu_net->ok()) {
      menu_net.reset();
      return nullptr;
    }
    if (!a.net_lan.empty()) {  // the LAN's probe to this address and port
      const size_t colon = a.net_lan.rfind(':');
      menu_net->lan_address = a.net_lan.substr(0, colon);
      if (colon != std::string::npos) menu_net->search_port = static_cast<uint16_t>(std::atoi(a.net_lan.c_str() + colon + 1));
    }
    std::printf("mw3: network: up on UDP port %u\n", menu_net->port());
    // Internet hosting (piece 9c): the router asked over UPnP, unless this
    // machine is reachable on loopback alone (the tests) and no router is given.
    const bool loopback = a.net_bind.rfind("127.", 0) == 0;
    if (!loopback || !a.net_upnp.empty()) menu_upnp = std::make_unique<sdlfe::PortMapper>(menu_net->port(), a.net_upnp);
    return menu_net.get();
  };
  p.network_close = [&menu_net, &menu_upnp] {
    menu_upnp.reset();
    menu_net.reset();
  };
  p.network_reach = [&menu_net, &menu_upnp, &a]() {
    mech3::Engine::NetReach r;
    r.port = menu_net ? menu_net->port() : sdlfe::kDefaultPort;
    const std::string port = ":" + std::to_string(r.port);
    std::string lan = a.net_bind.rfind("127.", 0) == 0 ? a.net_bind : sdlfe::local_lan_address();
    if (menu_upnp) {
      const sdlfe::UpnpStatus s = menu_upnp->status();
      r.state = static_cast<int32_t>(s.state);  // the same order
      if (!s.lan_ip.empty()) lan = s.lan_ip;
      if (!s.public_ip.empty() && !sdlfe::unreachable_address(s.public_ip)) r.internet = s.public_ip + port;
    } else {
      r.state = mech3::Engine::NetReach::kNoRouter;
    }
    if (!lan.empty()) r.lan = lan + port;
    return r;
  };
  p.network_hosting = [&menu_upnp](bool on) {
    if (!menu_upnp) return;
    if (on) menu_upnp->map();
    else menu_upnp->unmap();
  };
  p.copy_text = [](const char* text) { SDL_SetClipboardText(text); };

  int result = 1;
  {
    mech3::GameEngine engine(p, "mech3.exe" + a.original);
    // Ours: write the next frame drawn. An HD movie's flip with nothing new
    // draws nothing (#1303), so a draw is asked for as well.
    const auto capture_next_frame = [&engine, &window](const char* path) {
      window.render()->capture_next(path);
      engine.hd_movie_redraw_ = true;
    };
    // MW3_BOX_ANSWER=N (checks): every message box answered N at once (1 OK, 2 CANCEL), said with its text;
    // a check's scripted click repeats while a box is up, so it cannot press the box's own buttons.
    if (const char* answer = std::getenv("MW3_BOX_ANSWER"))
      engine.on_message_box = [&engine, n = static_cast<uint32_t>(std::atoi(answer))](int32_t, int32_t, int32_t) {
        std::printf("mw3: box answered %u (MW3_BOX_ANSWER): %s\n", n, engine.last_box_text.c_str());
        return n;
      };
    engine.may_ask = !a.hidden && a.frames == 0 && a.shot.empty() && a.chain.empty() && a.modes.empty();
    sdlfe::SdlTwodHost host(&engine, &input, &window);
    sdlfe::FrontendUiLifetime ui_lifetime(engine, host);
    host.enable_hud_text(a.hud.mode == "core-critical" && a.hud.text);
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    sdlfe::FrontendAppLifetime app_lifetime(ui_lifetime, app, input.in_mission);
    // FIX (A), ours: in a shown window the menus leave the mouse free and a
    // mission's can be let go (sdl_input.h); fullscreen and hidden runs hold it.
    input.windowed = [&window, hidden = a.hidden] { return !hidden && !window.fullscreen(); };
    input.in_mission = [&app] { return app.current() == &mech3::states().core; };
    // Through input: FrontendAppLifetime clears input.in_mission before the app is destroyed,
    // and input outlives the screen.
    screen.in_mission = [&input] { return input.in_mission && input.in_mission(); };
    // Ours (#289): the 3D replay's mouse is the viewer's (clicks pick mechs,
    // the seek bar), never the mission's, so it is left free as the editor's.
    // Ours (#529): a watched arena match's too, for its spectator camera.
    input.pointer_free = [replay = !a.watch.replay3d_path.empty() || watched_arena(a)] {
      return replay || mech3::editor_state().active != 0;
    };
    // FIX (A), playtest W4 (sdl_focus.h): a shown window's real focus; the mouse is held only when it is ours.
    // MW3_FOCUS_AT=N (checks, a hidden run): the window without the focus until the pump's Nth pass.
    if (const char* f = SDL_getenv("MW3_FOCUS_AT")) {
      focus_at = std::atoi(f);
      input.has_focus = [&focus_at, &focus_passes] { return focus_passes >= focus_at; };
      input.focus_report = [&focus_passes] { return "MW3_FOCUS_AT, pass " + std::to_string(focus_passes); };
    } else if (!a.hidden) {
      input.has_focus = sdlfe::FocusWatch{window.sdl()};
      input.nudge_focus = [w = window.sdl()] {
        if (sdlfe::window_unclip_behind(w)) std::printf("mw3: focus: another window is in front and the cursor was still held at a point: let go\n");
        return sdlfe::window_focus_nudge(w);
      };
      input.focus_report = [w = window.sdl()] { return sdlfe::window_focus_report(w); };
    }
    input.absolute_cursor = [](float x, float y) {
      zin::mouse_from_cursor(static_cast<int32_t>(std::lround(x)), static_cast<int32_t>(std::lround(y)));
    };

    std::unique_ptr<mech3::State> debug;
    std::unique_ptr<mech3::ActionGame> ia_game;  // --mission ia<N>: the launch's game
    std::unique_ptr<mech3::MultiplayerGame> multi_game;  // --mission <dir>mp<N>: the launch's
    std::vector<double> frame_ms;  // --frame-times: each frame's wall time
    const char* benchmark_timestamps = std::getenv("MW3_BENCHMARK_TIMESTAMPS");
    struct FrameTimestamp { int frame; uint64_t counter; };
    std::vector<FrameTimestamp> frame_timestamps;
    if (benchmark_timestamps) {
      if (a.frame_times <= 0) throw std::runtime_error("Benchmark timestamps require --frame-times");
      frame_timestamps.reserve(a.frames > 0 ? std::size_t(a.frames) : 4096);
      std::printf("mw3: benchmark main thread %llu, counter frequency %llu\n",
                  (unsigned long long)SDL_GetCurrentThreadID(),
                  (unsigned long long)SDL_GetPerformanceFrequency());
      std::fflush(stdout);
    }
    // #521: the minute health line and health events for playtest reports,
    // always on. Per frame it is one clock read and a ring write; a line is
    // printed once a minute of play, never per frame.
    // Test switch (spec section 4): one stall of this many ms, 30 s into the first mission.
    const int test_stall_ms = [] {
      const char* v = std::getenv("MW3_TEST_STALL_MS");
      return v ? std::max(0, std::atoi(v)) : 0;
    }();
    if (test_stall_ms) std::printf("mw3: test switch MW3_TEST_STALL_MS=%d\n", test_stall_ms);
    sdlfe::HealthHooks health_hooks;
    health_hooks.now = [] { return sdlfe::process_seconds(); };
    health_hooks.in_mission = [&input] { return input.in_mission && input.in_mission(); };
    health_hooks.window_ready = [&window, hidden = a.hidden] {
      return hidden || !(SDL_GetWindowFlags(window.sdl()) & SDL_WINDOW_HIDDEN);
    };
    health_hooks.print_display_header = [&window, hidden = a.hidden] { print_display_header(window, hidden); };
    health_hooks.renderer = [&window](sdlfe::HealthSnapshot& s) {
      return window.render() && window.render()->health(s);
    };
    health_hooks.ram_mib = [] { return uint64_t(sdlfe::resident_kb() / 1024); };
    health_hooks.stall = [](int ms) { SDL_Delay(Uint32(ms)); };
    health_hooks.print = [](const std::string& line) { std::printf("%s\n", line.c_str()); };
    health_hooks.flush = [] { std::fflush(stdout); };
    sdlfe::HealthReporter health(std::move(health_hooks), test_stall_ms);
    auto report_health = [&health](bool drew_scene) { health.frame(drew_scene); };
    uint64_t frame_last = 0;
    auto record_frame_time = [&](int frame) {
      if (a.frame_times <= 0 || frame < a.frame_times) return false;
      const uint64_t now = SDL_GetPerformanceCounter();
      if (benchmark_timestamps) frame_timestamps.push_back({frame,now});
      if (frame_last) frame_ms.push_back(static_cast<double>(now - frame_last) * 1000.0 / SDL_GetPerformanceFrequency());
      frame_last = now;
      if (auto* rec = cc_mw3_re::frame_trace::active_recorder())
        cc_mw3_re::frame_trace::record_clock_calibration(rec, now, SDL_GetPerformanceFrequency());
      return true;
    };
    sdlfe::LightSimulationTrace light_trace(
        a.frames, !a.mission.empty() && !a.fly && !a.shot_any);
    bool launch = false, launch_done = false;
    std::string valve_dir;  // --valve-map: the mission's world folder and number
    int valve_number = 0;
    if (!a.mission.empty() && !a.fly) {
      // Through the original's states: the Load state loads the mission
      // (mech3/mission), then the Core state runs it (docs/mission-load.md).
      std::string dir, variant;
      mech3::GameEngine::Launch l;
      // --mission ia<N>[w<W>] (ours, for measuring): Instant Action map N in
      // wave mode from wave W (1), four allies (Champions) with the player,
      // as the Action screen would set it (the AI survey's start).
      // <dir>ia<N>[w<W>] the same on another world (c3ia2: c3's readeria2).
      int ia_map = 0, ia_wave = 1;
      const size_t ia_at = a.mission.find("ia");
      if (ia_at != std::string::npos &&
          std::sscanf(a.mission.c_str() + ia_at, "ia%dw%d", &ia_map, &ia_wave) >= 1 && ia_map > 0) {
        ia_game = std::make_unique<mech3::ActionGame>(nullptr);
        ia_game->mode = 2, ia_game->x6c = ia_wave, ia_game->slot.mech = 9;
        for (int i = 0; i < 4; ++i) ia_game->add(5, 1, nullptr, 0);
        l.type = 2, l.number = ia_map, l.action = ia_game.get();
        dir = ia_at ? a.mission.substr(0, ia_at) : "c1";
      } else if (const size_t mp = a.mission.rfind("mp");
                 mp != std::string::npos && mp > 0 && mp + 2 < a.mission.size() &&
                 a.mission.find_first_not_of("0123456789", mp + 2) == std::string::npos) {
        // --mission <dir>mp<N> (ours, the soak test's): a network game on the
        // map (readermp<N>), its game a stand-in with no score limit to reach.
        if (!znet::active()) {
          std::fprintf(stderr, "mw3: --mission %s: a network game needs --host or --join\n", a.mission.c_str());
          return 2;
        }
        dir = a.mission.substr(0, mp), l.number = std::atoi(a.mission.c_str() + mp + 2);
        multi_game = std::make_unique<mech3::MultiplayerGame>(nullptr);
        multi_game->x70 = 1 << 30;  // the kills to win (+0x70)
        l.type = 3, l.multi = multi_game.get();
        sdlfe::watch_seat(a.watch, multi_game.get(), &l);  // --arena (ours, #287): the spectator's seat
        mech3::program_net_debug_lobby();
      } else {
        split_mission(a.mission, dir, variant, l.number);
        valve_dir = dir, valve_number = l.number;
      }
      l.index = -1;
      for (int32_t i = 0; i < 9; ++i)
        if (dir == mech3::mission_dir(i)) l.index = i;
      if (l.index < 0) {
        std::fprintf(stderr, "mw3: --mission %s: not a mission (c1 c2 c3 c4 c4b t1)\n", a.mission.c_str());
        return 2;
      }
      // The mission's reader archive (mission.cpp's reader_open): c1 and c2
      // have m1..m4, c3 m1..m6, c4 m1..m3, c4b m4..m6. Without it the world
      // loads with no player and no mech.
      const std::string reader = "zbd\\" + dir + (l.type == 3 ? "\\readermp" : "\\readerm") + std::to_string(l.number) + ".zbd";
      if (!ia_game && !zutl::exists(reader.c_str())) {
        std::fprintf(stderr, "mw3: --mission %s: no such mission (%s not found)\n", a.mission.c_str(), reader.c_str());
        return 2;
      }
      // The operation the objectives box names ("Operation %d, Mission %d",
      // playtest S2): a campaign start has it from the campaign; here by the
      // directory, as --briefing's (c4b is operation 4's second half).
      if (dir == "c2") l.op = 2;
      else if (dir == "c3") l.op = 3;
      else if (dir == "c4" || dir == "c4b") l.op = 4;
      l.have_pos = a.have_pos;
      for (int i = 0; i < 3; ++i) l.eye[i] = a.pos[i];
      l.yaw = a.look[0] * 0.0174533f, l.pitch = a.look[1] * 0.0174533f;
      engine.set_launch(l);
      launch = true;
      const bool l_type3 = l.type == 3;
      int shots = 0;
      // --fire N (ours, for checking the weapons' effects): from the N-th frame
      // shown, the fire command reads as held.
      static bool s_fire = false;
      if (a.fire > 0)
        mech3::controls_calls().command = [](int cmd) {
          return zin::command(cmd) | (s_fire && cmd == 0x3d ? 1u : 0u);
        };
      // --net-drive SEED (ours, the soak test's): the pilot's commands a pattern
      // from the first Core frame on (app_mech.h), timed by the mission's clock
      // (2026-11-29: by the wall's, a loaded machine fired fewer game seconds).
      static double s_drive_from = -1;
      static float s_drive_clock = 0;
      static uint32_t s_drive_seed = 0;
      if (a.net_drive >= 0) {
        s_drive_seed = static_cast<uint32_t>(a.net_drive);
        mech3::controls_calls().command = [](int cmd) {
          if (s_drive_from < 0) return zin::command(cmd);
          const float c = mech3::missions().clock;
          return zin::command(cmd) |
                 mech3::program_net_drive(cmd, mech3::missions().clock_down ? s_drive_clock - c : c - s_drive_clock, s_drive_seed);
        };
      }
      bool net_core = false, net_over = false;
      uint64_t net_line_at = 0;
      // These live here and the hook outlives this block: copies, not references.
      engine.on_present = [&, shots, l_type3, net_core, net_over, net_line_at](int) mutable {
        // The soak test's (ours): the clock and the drive from the first Core
        // frame, the lines each half second, the scores at the end, the quit
        // at the menu after it.
        if (l_type3 && app.current() == &mech3::states().core && !net_core) {
          net_core = true;
          s_drive_from = SDL_GetTicks() / 1000.0;
          sdlfe::start_watch_clock(a.watch, a.net_minutes);  // --net-minutes, or --arena's (ours, #287)
          s_drive_clock = mech3::missions().clock;
        }
        // --net-drive: a kill staged on the pilot every two minutes, from a
        // minute in, staggered by the seed (the scores' traffic, the respawn).
        static int s_kills = 0;
        if (a.net_drive >= 0 && a.net_staged && net_core && !net_over && app.current() == &mech3::states().core &&
            SDL_GetTicks() / 1000.0 - s_drive_from >= 60.0 + 29.0 * (a.net_drive % 4) + 120.0 * s_kills)
          if (mech3::program_net_staged_kill()) std::printf("mw3: soak staged kill %d\n", ++s_kills);
        if (a.net_ahead > 0 && net_core && !net_over && app.current() == &mech3::states().core)
          mech3::program_net_hold_near(a.net_ahead);
        if (a.net_soak && net_core && !net_over) {
          const uint64_t now = SDL_GetTicks();
          if (app.current() == &mech3::states().core && now >= net_line_at) {
            net_line_at = now + 500;
            const long long wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::system_clock::now().time_since_epoch()).count();
            zwep::PoolStats ps;
            zwep::pool_stats(&ps);
            std::printf("mw3: soak %lld rss %zu clock %.1f shots %d %s\n", wall, sdlfe::resident_kb(), mech3::missions().clock,
                        ps.flying, mech3::program_net_soak_line().c_str());
          }
          // The end: the fade, the Multi-Exit State and the main menu, which
          // goes on to the Multiplayer State (unported until piece 9) in the
          // same frame: any state but these two (or the pause) after Core.
          const zgame::State* st = app.current();
          if (st != &mech3::states().core && st != &mech3::states().fade && st != &mech3::states().pause) {
            net_over = launch_done = true;
            std::printf("mw3: soak game over, scores %s\n", mech3::program_net_scores().c_str());
          }
        }
        // --arena (ours, #287): the run ends once the match is decided and its
        // fade has left the mission, as the soak test's does.
        if (net_core && !net_over && sdlfe::watch_run_over(a.watch, app.current())) net_over = launch_done = true;
        // --valve-map DIR (ours, upgrades/valve_map): at the mission's first Core frame, its valve map
        // written as DIR/<mission>.md, then the run ends.
        if (!a.valve_map.empty() && !launch_done && app.current() == &mech3::states().core) {
          const mech3::ValveMap vm = mech3::valve_map_collect(a.mission, valve_dir, valve_number,
                                                              [&](uint32_t h) -> const void* { return engine.object_of(h); });
          const std::string out = a.valve_map + "/" + a.mission + ".md";
          std::error_code vec;
          std::filesystem::create_directories(a.valve_map, vec);
          std::ofstream f(out, std::ios::binary);
          f << mech3::valve_map_markdown(vm);
          std::printf("mw3: valve map: %s, %zu valves, %d vlist entries, %d valves.zrd records%s\n", out.c_str(), vm.valves.size(),
                      vm.vlist_entries, vm.valve_records, f ? "" : " (not written)");
          launch_done = true;
        }
        // --verbose (ours): each state the app moves to, by name, as the menus' driver prints them.
        static const zgame::State* launch_state = nullptr;
        if (app.current() != launch_state) {
          launch_state = app.current();
          if (auto* st = dynamic_cast<const mech3::State*>(launch_state)) {
            if (a.verbose) std::printf("mw3: state %s (frame %d)\n", st->name(), shots);
            // Startup timing (launcher -> game -> intro -> menu -> Core), on its own line so
            // tools that compare the state lines above are unaffected.
            std::printf("mw3: timing state %s at %lld ms since process start\n", st->name(),
                        platform::loading::since_process_start_ms());
          }
        }
        // Counted from the first frame with the scene: then every frame shown
        // (the pause and end screens draw none, and --frames must still end the run).
        report_health(engine.drew_scene());
        if (!a.shot_any && !engine.drew_scene() && shots == 0) {
          if (auto* rec = cc_mw3_re::frame_trace::active_recorder()) {
            rec->record_instant(cc_mw3_re::frame_trace::EventKind::Marker,
                                cc_mw3_re::frame_trace::EventStatus::Skipped,
                                cc_mw3_re::frame_trace::kPresentLaunchPath, 0u);
          }
          return;
        }
        ++shots;
        const bool sampled_frame_time = record_frame_time(shots);
        if (auto* rec = cc_mw3_re::frame_trace::active_recorder()) {
          const std::uint32_t kind_bits =
              cc_mw3_re::frame_trace::kPresentLaunchPath |
              (app.current() == &mech3::states().core ? cc_mw3_re::frame_trace::kPresentCoreBit : 0u) |
              (sampled_frame_time ? cc_mw3_re::frame_trace::kPresentFrameTimeBit : 0u);
          rec->record_instant(cc_mw3_re::frame_trace::EventKind::Marker,
                              cc_mw3_re::frame_trace::EventStatus::Ok, kind_bits,
                              static_cast<std::uint32_t>(shots));
        }
        if (a.step_state > 0 && !steps_call_hooks() && app.current() == &mech3::states().core)
          step_state_at(static_cast<uint64_t>(mech3::states().core.elapsed_ * 30.0f) + 1);  // --step-state's break
        if (g_fight_secs > 0 && !steps_call_hooks() && app.current() == &mech3::states().core) fight_at();
        if (g_step_done || g_fight_done) launch_done = true;
        // --vehicle-ahead (ours, for checking a vehicle up close: its shadow, its model, its weapons).
        static void* held = nullptr;
        static float held_at[3];
        mech3::VehicleSummary hs;
        if (held && a.vehicle_hold && mech3::is_program_vehicle(held) && mech3::describe_vehicle(held, &hs))
          if (void* m = mech3::mech_mission_player())  // the player kept where it was, facing it (yaw from -z)
            mech3::move_mech(m, held_at, std::atan2(held_at[0] - hs.pos[0], held_at[2] - hs.pos[2]));
        if (a.vehicle_ahead > 0 && shots == 1)
          if (void* m = mech3::mech_mission_player()) {
            float p[3] = {}, f[3] = {};
            mech3::mech_world_position(m, p);
            mech3::mech_forward(m, f);
            // An armed one first (its weapons, weapons.md), else the first.
            bool placed = false;
            for (int armed = 1; armed >= 0 && !placed; --armed)
              for (void* v : mech3::program_vehicles()) {
                mech3::VehicleSummary vs;
                if (!mech3::describe_vehicle(v, &vs) || !vs.in_world) continue;
                if (a.field_base_fixture && !vs.field_base)
                  continue;
                if (armed && mech3::wm_weapon_count(mech3::mech_weapon_manager(v)) == 0) continue;
                const float to[3] = {p[0] + f[0] * a.vehicle_ahead, p[1], p[2] + f[2] * a.vehicle_ahead};
                mech3::program_vehicle_place(v, to, 0.0f);
                held = v, held_at[0] = p[0], held_at[1] = p[1], held_at[2] = p[2];
                std::printf("mw3: %s placed %.0f m ahead (%d weapons)\n", vs.name, a.vehicle_ahead,
                            mech3::wm_weapon_count(mech3::mech_weapon_manager(v)));
                if (a.field_base_fixture)
                  std::printf(
                      "mw3: field-base fixture selected: %s registry=%d\n",
                      vs.name, vs.registry);
                placed = true;
                break;
              }
          }
        // --turret-ahead (ours, for checking the reticle over a turret, playtest
        // W6): the player taken M m from the nearest live turret on the first
        // frame, then turned to face it each frame.
        if (a.turret_ahead > 0)
          if (void* m = mech3::mech_mission_player()) {
            static mech3::tur::Turret* t = nullptr;
            if (shots == 1) {
              float p[3], best = 1e30f;
              mech3::mech_world_position(m, p);
              for (mech3::tur::Turret* x : mech3::tur::turret_list()) {
                const float d = std::hypot(x->pos[0] - p[0], x->pos[2] - p[2]);
                if (x->active && d < best) t = x, best = d;
              }
              if (t) mech3::chain_player_near(engine.object_of(t->node), a.turret_ahead);
              if (t) std::printf("mw3: the player %.0f m from the nearest turret (%.0f m away)\n", a.turret_ahead, best);
            }
            if (t) {
              float p[3];
              mech3::mech_world_position(m, p);
              mech3::move_mech(m, p, std::atan2(p[0] - t->pos[0], p[2] - t->pos[2]));  // facing it: forward is -z
            }
          }
        // --mech-ahead (ours, for checking a mech up close: its damage decals,
        // docs/damage-decals.md): the player kept M to 1.5 M m from the nearest
        // enemy mech in play, facing it.
        static void* ahead = nullptr;
        if (a.mech_ahead > 0)
          if (void* m = mech3::mech_mission_player()) {
            if (shots == 1) {  // the nearest enemy mech in play (one not yet in, hidden, stands anywhere)
              float pp[3], best = 1e30f;
              mech3::mech_world_position(m, pp);
              std::string name;
              for (const mech3::ChainTarget& t : mech3::chain_hostiles()) {
                void* o = engine.object_of(t.h);
                const uint8_t* in_play = std::strcmp(t.kind, "mech") == 0 ? mech3::entity_active_flag(o) : nullptr;
                float at[3];
                if (!in_play || !*in_play || !mech3::mech_world_position(o, at)) continue;
                const float d = std::hypot(at[0] - pp[0], at[2] - pp[2]);
                if (d < best) best = d, ahead = o, name = t.name;
              }
              if (ahead) std::printf("mw3: the player %.0f m from %s (it was %.0f m off)\n", a.mech_ahead, name.c_str(), best);
            }
            if (ahead && mech3::entity_is_mech(ahead)) {
              float at[3], p[3];
              mech3::mech_world_position(ahead, at);
              mech3::chain_player_near(mech3::mech_node(ahead), a.mech_ahead, true);  // moves only beyond 1.5 M; its floor, not a roof
              mech3::mech_world_position(m, p);
              mech3::move_mech(m, p, std::atan2(p[0] - at[0], p[2] - at[2]));  // facing it: forward is -z
            }
          }
        if (a.fire > 0 && shots == a.fire) {
          s_fire = true;
          void* m = engine.object_of(engine.field32(engine.pilot(), 0x14));
          const int32_t g = a.fire_group > 0 ? (mech3::mech_select_group(m, a.fire_group - 1), a.fire_group - 1)
                                              : mech3::mech_select_hot_group(m);
          std::printf("mw3: firing group %d: %s\n", g + 1, mech3::mech_group_names(m, g).c_str());
        }
        // --objectives N (ours, for checking): F12's box shown from the N-th frame.
        if (a.objectives > 0 && shots == a.objectives) mech3::program_hud_objectives_toggle();
        // --hurt F@N (ours, for checking): the torso's internal structure at F, as the static test does.
        if (a.hurt >= 0.0f && shots == a.hurt_at) mech3::program_set_torso_internal(mech3::mech_mission_player(), a.hurt);
        if (a.walk && (shots == 2 || shots == 4))  // THROTTLE0's key (100%) pressed and let go
          for (int sc = 0; sc < SDL_SCANCODE_COUNT; ++sc)
            if (sdlfe::dik_from_scancode(static_cast<SDL_Scancode>(sc)) == (zin::key1_of(0x24) & 0xff)) {
              SDL_Event ev{};
              ev.type = shots == 2 ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
              ev.key.scancode = static_cast<SDL_Scancode>(sc);
              ev.key.down = shots == 2;
              SDL_PushEvent(&ev);
              break;
            }
        // --tap DIK@N[:M] (ours, for checking): the key pressed after the N-th
        // frame, let go after the M-th (the next by default).
        for (const Args::Tap& t : a.taps)
          if (shots == t.down || shots == t.up)
            for (int sc = 0; sc < SDL_SCANCODE_COUNT; ++sc)
              if (sdlfe::dik_from_scancode(static_cast<SDL_Scancode>(sc)) == t.dik) {
                SDL_Event ev{};
                ev.type = shots == t.down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                ev.key.scancode = static_cast<SDL_Scancode>(sc);
                ev.key.down = shots == t.down;
                SDL_PushEvent(&ev);
                break;
              }
        // --click N[:M] (ours, for checking the fire): the left button pressed
        // as an SDL event after the N-th frame, let go after the M-th; each
        // frame from N logged (the current group's first weapon as a beam).
        if (a.click > 0 && a.fire_group > 0 && shots == a.click - 1) {
          void* m = engine.object_of(engine.field32(engine.pilot(), 0x14));
          mech3::mech_select_group(m, a.fire_group - 1);
          std::printf("mw3: group %d: %s\n", a.fire_group, mech3::mech_group_names(m, a.fire_group - 1).c_str());
        }
        if (a.click > 0 && (shots == a.click || shots == a.click_up)) {
          SDL_Event ev{};
          ev.type = shots == a.click ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
          ev.button.button = SDL_BUTTON_LEFT;
          ev.button.down = shots == a.click;
          SDL_PushEvent(&ev);
        }
        if (a.click > 0 && shots >= a.click && shots < a.click + 40) {
          void* m = engine.object_of(engine.field32(engine.pilot(), 0x14));
          mech3::BeamProbe b;
          if (mech3::mech_group_beam(m, mech3::mech_current_group(m), &b)) {
            const float off = std::sqrt((b.origin[0] - b.live[0]) * (b.origin[0] - b.live[0]) +
                                        (b.origin[1] - b.live[1]) * (b.origin[1] - b.live[1]) +
                                        (b.origin[2] - b.live[2]) * (b.origin[2] - b.live[2]));
            std::printf("mw3: frame %d dt %.1f ms: trigger %d/%d state %d, firing %d beam %d, ready %.2f, origin off %.2f m\n",
                        shots, engine.frame_dt() * 1000.0f, b.trigger_down, b.trigger_was, b.state, b.firing,
                        b.beam_active, b.ready, b.beam_active ? off : 0.0f);
          } else {
            const int32_t g = mech3::mech_current_group(m);
            std::printf("mw3: frame %d dt %.1f ms: group %d ammo %d ready %.2f\n", shots, engine.frame_dt() * 1000.0f,
                        g + 1, mech3::mech_group_ammo(m, g), mech3::mech_group_ready(m, g));
          }
        }
        // --shot-series K (ours, for checking flicker): the K frames up to the
        // shot's each into FILE_<frame>.bmp.
        static std::deque<std::string> series;
        if (!a.shot.empty() && a.shot_series > 1 && shots >= a.shot_frame - a.shot_series && shots < a.shot_frame - 1) {
          std::string base = a.shot;
          if (base.size() > 4 && base.compare(base.size() - 4, 4, ".bmp") == 0) base.resize(base.size() - 4);
          series.push_back(base + "_" + std::to_string(shots + 1) + ".bmp");
          capture_next_frame(series.back().c_str());
        }
        if (!a.shot.empty() && shots == a.shot_frame - 1) capture_next_frame(a.shot.c_str());
        if (!a.shot.empty() && shots == a.shot_frame) std::printf("mw3: wrote %s (frame %d)\n", a.shot.c_str(), shots);
        if (a.fire > 0 && shots >= a.fire && (shots - a.fire) % 5 == 0) {
          zwep::PoolStats ps;
          zwep::pool_stats(&ps);
          std::printf("mw3: frame %d, %d shots in flight\n", shots, ps.flying);
        }
        light_trace.sample(shots);
        if ((!a.shot.empty() && shots >= a.shot_frame) || (a.frames > 0 && shots >= a.frames)) launch_done = true;
      };
    } else if (!a.mission.empty()) {
      sdlfe::DebugMissionOptions o;
      o.variant = a.variant;
      split_mission(a.mission, o.mission, o.variant, o.number);
      if (a.have_pos) for (int i = 0; i < 3; ++i) o.eye[i] = a.pos[i];
      o.yaw = a.look[0] * 0.0174533f, o.pitch = a.look[1] * 0.0174533f;
      o.shot = a.shot, o.shot_frame = a.shot_frame, o.frames = a.frames;
      debug = std::make_unique<sdlfe::DebugMissionState>(&engine, &input, window.render(), o);
    } else if (!a.dialog_file.empty()) {
      debug = std::make_unique<sdlfe::DebugDialogState>(&engine, &input, window.render(), a.dialog_file,
                                                        a.dialog_name, a.shot, a.shot_frame);
    } else if (!a.movie.empty()) {
      debug = std::make_unique<sdlfe::DebugMovieState>(&engine, window.render(), a.movie, a.shot, a.shot_frame);
    }

    // The menus' driver (ours, for checking the front end): from the plain
    // start, each frame shown counted; --tap keys, --click-at left clicks at a
    // window pixel (the motion, then the press and the release a frame
    // apart), --shot / --shot-series as in a mission.
    int menu_frames = 0;
    std::vector<Args::ClickAt> auto_clicks;  // --briefing's own clicks
    std::deque<std::string> menu_series;
    std::unique_ptr<sdlfe::CampaignChain> chain;
    if (!a.chain.empty()) {
      sdlfe::ChainOptions co;
      co.resume = a.chain.rfind("resume", 0) == 0;
      co.retry = a.chain.rfind("retry", 0) == 0;
      co.kills = co.retry || a.chain.rfind("kills", 0) == 0;
      const size_t colon = a.chain.find(':');
      if (colon != std::string::npos) co.wins = std::atoi(a.chain.c_str() + colon + 1);
      co.dir = a.write_dir;
      chain = std::make_unique<sdlfe::CampaignChain>(engine, app, window.render(), co);
    }
    std::unique_ptr<sdlfe::ModesChain> modes;
    if (!a.modes.empty()) {
      modes = std::make_unique<sdlfe::ModesChain>(engine, app, a.modes);
      modes->key = [](int dik, bool down) {  // as --tap presses: the scan code of the DIK
        for (int sc = 0; sc < SDL_SCANCODE_COUNT; ++sc)
          if (sdlfe::dik_from_scancode(static_cast<SDL_Scancode>(sc)) == dik) {
            SDL_Event ev{};
            ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            ev.key.scancode = static_cast<SDL_Scancode>(sc);
            ev.key.down = down;
            SDL_PushEvent(&ev);
            return;
          }
      };
    }
    if (!debug && !launch)
      engine.on_present = [&](int) {
        ++menu_frames;
        report_health(engine.drew_scene());
        if (app.current() == &mech3::states().main) sdlfe::mark_menu_ready();
        const bool sampled_frame_time = record_frame_time(menu_frames);
        if (auto* rec = cc_mw3_re::frame_trace::active_recorder()) {
          const std::uint32_t kind_bits =
              cc_mw3_re::frame_trace::kPresentMenuPath |
              (app.current() == &mech3::states().core ? cc_mw3_re::frame_trace::kPresentCoreBit : 0u) |
              (sampled_frame_time ? cc_mw3_re::frame_trace::kPresentFrameTimeBit : 0u);
          rec->record_instant(cc_mw3_re::frame_trace::EventKind::Marker,
                              cc_mw3_re::frame_trace::EventStatus::Ok, kind_bits,
                              static_cast<std::uint32_t>(menu_frames));
        }
        if (a.step_state > 0 && !steps_call_hooks() && app.current() == &mech3::states().core)  // as the launch's
          step_state_at(static_cast<uint64_t>(mech3::states().core.elapsed_ * 30.0f) + 1);
        if (g_fight_secs > 0 && !steps_call_hooks() && app.current() == &mech3::states().core) fight_at();
        if (chain) chain->frame();
        if (modes) modes->frame();
        auto key = [&](int dik, bool down) {
          for (int sc = 0; sc < SDL_SCANCODE_COUNT; ++sc)
            if (sdlfe::dik_from_scancode(static_cast<SDL_Scancode>(sc)) == dik) {
              SDL_Event ev{};
              ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
              ev.key.scancode = static_cast<SDL_Scancode>(sc);
              ev.key.down = down;
              SDL_PushEvent(&ev);
              return;
            }
        };
        for (const Args::Tap& t : a.taps)
          if (!t.ingame && (menu_frames == t.down || menu_frames == t.up)) key(t.dik, menu_frames == t.down);
        std::vector<Args::ClickAt> clicks = a.clicks_at;
        clicks.insert(clicks.end(), auto_clicks.begin(), auto_clicks.end());
        // --net-soak (ours) in a network game the menus started: the soak's
        // line each half second in play (who each machine sees).
        static uint64_t s_menu_net_line_at = 0;
        // Each game's first Core frame: --net-seconds its clock; its end: any
        // state but Core, the fade or the pause after it.
        static bool s_menu_in_game = false, s_menu_killed = false;
        static int s_menu_game_from = 0;
        const bool menu_net = a.mission.empty() && engine.launch().type == 3;
        if (menu_net && !s_menu_in_game && app.current() == &mech3::states().core) {
          s_menu_in_game = true;
          s_menu_killed = false;
          s_menu_game_from = menu_frames;
          if (a.net_seconds > 0) mech3::missions().clock = static_cast<float>(a.net_seconds), mech3::missions().clock_down = 1;
          if (a.net_soak) std::printf("mw3: soak menus game in\n");
        } else if (s_menu_in_game && app.current() != &mech3::states().core && app.current() != &mech3::states().fade &&
                   app.current() != &mech3::states().pause) {
          s_menu_in_game = false;
          if (a.net_soak) std::printf("mw3: soak menus game over, rss %zu\n", sdlfe::resident_kb());  // its scores: the lobby's line
        }
        if (a.net_ahead > 0 && s_menu_in_game && app.current() == &mech3::states().core) mech3::program_net_hold_near(a.net_ahead);
        // --net-walk: THROTTLE_UP (0x18) held in its window; let go, the
        // throttle eases back to 0 (ThrottleConst off) and the mech stops.
        static bool s_walk = false;
        static bool s_walk_hooked = false;
        s_walk = a.net_walk[1] > a.net_walk[0] && s_menu_in_game && menu_frames >= s_menu_game_from + 30 * a.net_walk[0] &&
                 menu_frames < s_menu_game_from + 30 * a.net_walk[1];
        if (a.net_walk[1] > a.net_walk[0] && !s_walk_hooked) {
          s_walk_hooked = true;
          mech3::controls_calls().command = [](int cmd) { return zin::command(cmd) | (s_walk && cmd == 0x18 ? 1u : 0u); };
        }
        // --tap-ingame and --hold-ingame: keys and the left button by each game's frames.
        for (const Args::Tap& t : a.taps) {
          const int f = s_menu_in_game ? menu_frames - s_menu_game_from : -1;
          if (!t.ingame || (f != t.down && f != t.up)) continue;
          if (t.dik >= 0) {
            key(t.dik, f == t.down);
          } else {
            SDL_Event ev{};
            ev.type = f == t.down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.button = SDL_BUTTON_LEFT;
            ev.button.down = f == t.down;
            SDL_PushEvent(&ev);
          }
        }
        // --blur-ingame: the app deactivated as a lost focus does (without
        // --frames' stays_active), and an SDL timer's focus event back, which
        // must arrive whether frames run or not.
        if (a.blur[1] > 0 && s_menu_in_game && menu_frames - s_menu_game_from == a.blur[0]) {
          std::printf("mw3: blur at wall %lld\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                         std::chrono::system_clock::now().time_since_epoch()).count()));
          app.on_window_activate(0);
          SDL_AddTimer(static_cast<Uint32>(a.blur[1]), [](void*, SDL_TimerID, Uint32) -> Uint32 {
            SDL_Event ev{};
            ev.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
            SDL_PushEvent(&ev);
            return 0;
          }, nullptr);
        }
        // --net-soak: the objectives box's lines while shown (F12), once a second.
        if (a.net_soak && s_menu_in_game && app.current() == &mech3::states().core && (menu_frames - s_menu_game_from) % 30 == 0) {
          const std::string box = mech3::program_hud_objectives_text();
          if (!box.empty()) std::printf("mw3: soak menus box: %s\n", box.c_str());
        }
        if (a.fire_probe && s_menu_in_game && app.current() == &mech3::states().core) {
          int32_t trig = 0;
          float reload = 0;
          if (mech3::program_pilot_fire_probe(&trig, &reload))
            std::printf("mw3: fire probe frame %d ms %llu buttons %u trigger %d reload %.3f\n", menu_frames,
                        static_cast<unsigned long long>(SDL_GetTicks()), input.mouse_buttons, trig, reload);
        }
        if (a.net_kill_at > 0 && s_menu_in_game && !s_menu_killed && app.current() == &mech3::states().core &&
            menu_frames >= s_menu_game_from + 30 * a.net_kill_at) {
          s_menu_killed = true;
          if (mech3::program_net_staged_kill()) std::printf("mw3: soak menus staged kill\n");
        }
        if (a.net_soak && menu_net && app.current() == &mech3::states().core &&
            static_cast<uint64_t>(menu_frames) >= s_menu_net_line_at) {
          s_menu_net_line_at = static_cast<uint64_t>(menu_frames) + 15;  // half a second of game time
          const long long wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch()).count();
          std::printf("mw3: soak menus clock %.1f rss %zu wall %lld %s\n", mech3::missions().clock, sdlfe::resident_kb(), wall,
                      mech3::program_net_soak_line().c_str());
        }
        // --click-players: the first frame each player count was reached.
        static int s_players_at[9] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
        const size_t held = znet::session().open ? znet::lists().players.size() : 0;
        for (size_t n = 1; n <= held && n < 9; ++n)
          if (s_players_at[n] < 0) s_players_at[n] = menu_frames;
        for (Args::ClickAt& c : clicks)
          if (c.players > 0) c.frame = c.players < 9 && s_players_at[c.players] >= 0 ? s_players_at[c.players] + c.frame : -100;
        // --click-sessions: the first frame the connection screen listed each number of games (a LAN answer comes in
        // real time, which hidden runs outpace: a click at a fixed frame could come before it and never again).
        static int s_sessions_at[9] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
        const int32_t listed = mech3::connect_sessions_listed();
        for (int32_t n = 1; n <= listed && n < 9; ++n)
          if (s_sessions_at[n] < 0) s_sessions_at[n] = menu_frames;
        for (Args::ClickAt& c : clicks)
          if (c.sessions > 0) c.frame = c.sessions < 9 && s_sessions_at[c.sessions] >= 0 ? s_sessions_at[c.sessions] + c.frame : -100;
        // --click-return: from the frame the lobby was last entered after a game.
        static int s_entries = 0, s_back_at = -1;
        if (engine.lobby_entries() != s_entries) {
          s_entries = engine.lobby_entries();
          if (s_entries >= 2) s_back_at = menu_frames;
        }
        for (Args::ClickAt& c : clicks)
          if (c.back) c.frame = s_back_at >= 0 ? s_back_at + c.frame : -100;
        for (Args::ClickAt& c : clicks)
          if (c.ingame) c.frame = s_menu_in_game ? s_menu_game_from + c.frame : -100;
        for (const Args::ClickAt& c : clicks) {
          if (menu_frames != c.frame && menu_frames != c.frame + 1 && menu_frames != c.frame + 2) continue;
          // The cursor put on the point (zInput's 0x0051b440, the game's
          // 640 x 480 about its centre), then the press and the release.
          // A 640x480 frame pixel; over a mission on a canvas the dialogs' frame
          // is centred (resolution.md step 5); the menus' frame is at 0, and
          // with wide menus a right group's piece is the extra width further.
          const float dw = static_cast<float>(mech3::display().w > 0 ? mech3::display().w : 640);
          const float dh = static_cast<float>(mech3::display().h > 0 ? mech3::display().h : 480);
          const bool over_mission = app.current() == &mech3::states().core || app.current() == &mech3::states().pause;
          const int32_t extra = std::max(0, mech3::display().w - 640);
          const int32_t ox = over_mission ? ztwod::dialog_origin().x : c.group == 2 ? extra : c.group == 1 ? extra / 2 : 0;
          const int32_t oy = over_mission ? ztwod::dialog_origin().y : 0;
          const float px = static_cast<float>(c.x + ox), py = static_cast<float>(c.y + oy);
          int ww = 0, wh = 0;
          window.client_size(&ww, &wh);
          float wx = 0, wy = 0;
          sdlfe::frame_to_window(px, py, static_cast<float>(ww), static_cast<float>(wh),
                                input.effective_shape(), &wx, &wy);
          if (menu_frames == c.frame) {
            zin::mouse_set((px - dw / 2) / (dw / 2), (py - dh / 2) / (dh / 2));
            // Windowed menus follow SDL's absolute cursor. Keep the synthetic
            // motion and buttons in window coordinates, like physical input.
            SDL_Event ev{};
            ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.x = wx, ev.motion.y = wy;
            SDL_PushEvent(&ev);
          }
          if (!c.hover && (menu_frames == c.frame + 1 || menu_frames == c.frame + 2)) {
            SDL_Event ev{};
            ev.type = menu_frames == c.frame + 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.button = SDL_BUTTON_LEFT;
            ev.button.down = menu_frames == c.frame + 1;
            ev.button.x = wx, ev.button.y = wy;
            SDL_PushEvent(&ev);
          }
        }
        // --mouse-at: SDL's own events, so the capture, the cursor and the
        // editor's free pointer are the real ones (sdl_input.h).
        static float s_mouse_x = 0, s_mouse_y = 0;
        static int s_editor_row = -2;
        for (const Args::MouseAt& m : a.mouse_at) {
          const float x = static_cast<float>(m.x), y = static_cast<float>(m.y);
          if (menu_frames == m.frame) {
            SDL_Event ev{};
            ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.x = x, ev.motion.y = y, ev.motion.xrel = x - s_mouse_x, ev.motion.yrel = y - s_mouse_y;
            s_mouse_x = x, s_mouse_y = y;
            SDL_PushEvent(&ev);
          }
          if (m.click && (menu_frames == m.frame + 2 || menu_frames == m.frame + 3)) {
            SDL_Event ev{};
            ev.type = menu_frames == m.frame + 2 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.button = SDL_BUTTON_LEFT;
            ev.button.down = menu_frames == m.frame + 2;
            ev.button.x = x, ev.button.y = y;
            SDL_PushEvent(&ev);
          }
        }
        if (!a.mouse_at.empty()) {
          static size_t s_forms = 0;
          const int row = mech3::editor_state().active ? mech3::editor_panel().hovered : -2;
          const size_t forms = mech3::editor_forms().size();
          if (row != s_editor_row || forms != s_forms) {
            s_editor_row = row, s_forms = forms;
            const zin::MouseInfo* mi = zin::mouse_info();
            std::fprintf(stderr, "mw3: editor: frame %d: %s, row %d under the mouse (%d, %d), %zu dialogs, the mouse %s, the system's cursor %s\n",
                         menu_frames, row == -2 ? "down" : "up", row, mi->x, mi->y, forms, input.captured() ? "held" : "free",
                         SDL_CursorVisible() ? "shown" : "hidden");
          }
        }
        if (!a.shot.empty() && a.shot_series > 1 && menu_frames >= a.shot_frame - a.shot_series &&
            menu_frames < a.shot_frame - 1) {
          std::string base = a.shot;
          if (base.size() > 4 && base.compare(base.size() - 4, 4, ".bmp") == 0) base.resize(base.size() - 4);
          menu_series.push_back(base + "_" + std::to_string(menu_frames + 1) + ".bmp");
          capture_next_frame(menu_series.back().c_str());
        }
        if (!a.shot.empty() && menu_frames == a.shot_frame - 1) capture_next_frame(a.shot.c_str());
        if (!a.shot.empty() && menu_frames == a.shot_frame) std::printf("mw3: wrote %s (frame %d)\n", a.shot.c_str(), menu_frames);
        // --verbose (ours): each state the app moves to, by name.
        static const zgame::State* last_state = nullptr;
        if (app.current() != last_state) {
          last_state = app.current();
          if (auto* st = dynamic_cast<const mech3::State*>(last_state)) {
            if (a.verbose) std::printf("mw3: state %s (frame %d)\n", st->name(), menu_frames);
            std::printf("mw3: timing state %s at %lld ms since process start\n", st->name(),
                        platform::loading::since_process_start_ms());
          }
        }
        // --lab-mech N (ours, for checking the lab's 3D view): once the lab is
        // up its view is handed chassis N (0..18), as the slot switch hands it
        // the slot's (+0x38); the slot itself keeps its mech.
        static bool lab_mech_given = false;
        if (a.lab_mech >= 0 && !lab_mech_given && app.current() == &mech3::states().lab) {
          mech3::states().lab.mech_ = a.lab_mech;
          lab_mech_given = true;
        }
        // --win N (ours, for checking the save): N frames into a mission it
        // is won as a player wins it, by Exit Mission once the objectives are
        // met (campaign.md section 1): the end screen, its fade to the
        // debriefing's Win State, whose save writes the next mission's game.
        static int win_frames = 0;
        if (a.win > 0 && app.current() == &mech3::states().core && ++win_frames == a.win) {
          mech3::missions().ended = 1;
          mech3::missions().on_command(0x71);
        }
        // --lose N (ours, for checking the failed debriefing): N frames into
        // a mission it ends now, as a failure (0x0048fa80).
        static int lose_frames = 0;
        if (a.lose > 0 && app.current() == &mech3::states().core && ++lose_frames == a.lose) mech3::missions().abort_now();
        // --verbose (ours, for checking the save): the pilot's game as the
        // Win State saved it, and as a briefing finds it once its mission
        // has loaded (the saved game read back into it).
        static const void* said = nullptr;
        if (a.verbose && app.current() == &mech3::states().end_win && said != &mech3::states().end_win) {
          said = &mech3::states().end_win;
          std::printf("mw3: saved at the win: %s\n", campaign_summary().c_str());
        }
        if (a.verbose && app.current() == &mech3::states().load && said != &mech3::states().load) {
          auto* b = dynamic_cast<mech3::BriefingScreen*>(engine.screen_of(mech3::states().load.screen_));
          if (b && b->loaded) {
            said = &mech3::states().load;
            std::printf("mw3: at the briefing: %s; anim log %d\n", campaign_summary().c_str(),
                        zeff::anim_log().count);
          }
        }
        // --verbose (ours, for checking the lab's loadout reaching the
        // launch): the player's mech as built, 30 frames into a mission.
        static int core_frames = 0;
        mech3::LaunchedMech m;
        if (a.verbose && app.current() == &mech3::states().core && ++core_frames == 30 && mech3::launched_mech(&m)) {
          const auto* c = static_cast<const mech3::Config*>(m.config);
          std::printf("mw3: launched mech: %d weapons, %d sinks, engine %d, %.2f m/s, centre torso armour %d\n",
                      m.weapons, m.sinks, c ? c->engine : -1, m.max_speed, c ? c->armor[0] : -1);
        }
      };

    auto app_phase = std::make_unique<platform::loading::Phase>("app-init-instance");
    const bool initialized = app.init_instance();
    app_phase.reset();
    startup_loading.reset();
    if (initialized) {
      // The state after the intro (the app's +0x1dc): the debug start takes
      // the place the lobby launch gives the Load state.
      if (debug) app.post_intro_ = debug.get();
      if (!a.movie.empty()) app.lobby_flow_ = 1;  // the Intro state's own movies skipped
      if (launch) app.post_intro_ = &mech3::states().load;
      // Ours: MODS's ENTER (mods_menu.h): the game closed as QUIT closes it, then started again into the entry.
      mech3::mods_menu_play() = [&app](const std::string& entry, std::string*) {
        std::printf("mw3: MODS: starting again into entry %s\n", entry.c_str());
        sdlfe::RestartTo to;
        to.entry = entry, to.screen = sdlfe::RestartTo::kPlay;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      // Ours (#1017): campaign chooser's PLAY on a custom row: restart into the entry with --from-chooser.
      mech3::campaign_chooser_play() = [&app](const std::string& entry, std::string*) {
        std::printf("mw3: campaign chooser: starting again into entry %s\n", entry.c_str());
        sdlfe::RestartTo to;
        to.entry = entry;
        to.screen = sdlfe::RestartTo::kPlay;
        to.from_chooser = true;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      // Its PLAY on the original, in a run started inside an entry: start again plain, then open CAMPAIGN.
      mech3::campaign_chooser_play_original() = [&app, inside_entry = !a.entry.empty()] {
        if (!inside_entry) return false;
        std::printf("mw3: campaign chooser: starting again plain for the original campaign\n");
        sdlfe::RestartTo to;
        to.open_campaign = true;
        to.from_chooser = true;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      if (a.restarted) app.lobby_flow_ = 1;  // ours (sdl_restart.h): the program's own start again, no intro movies
      if (mech3::launcher_run().enabled) {
        mech3::launcher_run().select = [&app, wd = a.write_dir](mech3::LauncherRun::Mode mode, bool from_chooser) {
          const bool ia = mode == mech3::LauncherRun::kInstantAction;
          const bool mp = mode == mech3::LauncherRun::kMultiplayer;
          const std::string id = ia ? mech3::kIaEntry : mp ? mech3::kMpEntry : "";
          std::vector<std::string> wanted;
          if (!id.empty()) {
            std::string why;
            wanted = mech3::launcher_mode_mounts(wd, id, why);
            if (!why.empty())
              std::printf("mw3: launcher mode %s: %s; opening plain instead\n", id.c_str(), why.c_str());
          }
          if (!mech3::launcher_mode_restart(mech3::launcher_run().mounted, wanted)) {
            // Empty ticks use the main game's pilots, just as a plain start does.
            mech3::launcher_select_pilots(app.engine(), wanted.empty() ? "" : id);
            return false;
          }
          sdlfe::RestartTo to;
          to.launcher_stock = wanted.empty();
          if (wanted.empty()) {
            to.open_ia = ia;
            to.open_mp = mp;
          } else {
            to.entry = id;
            to.screen = ia ? sdlfe::RestartTo::kInstantAction : sdlfe::RestartTo::kMultiplayer;
          }
          to.open_campaign = mode == mech3::LauncherRun::kCampaign;
          to.from_chooser = from_chooser && to.open_campaign;
          to.open_training = mode == mech3::LauncherRun::kTraining;
          std::printf("mw3: launcher mode %s: changing to %zu mods\n",
                      id.empty() ? "stock" : id.c_str(), wanted.size());
          sdlfe::restart_ask(to);
          app.replace(app.state(4), 0);
          return true;
        };
      }
      if (a.open_training) app.set_reopen_training(1);
      mech3::launcher_run().open_campaign = a.open_campaign;
      mech3::chooser_run() = {};
      if (mech3::entry_run().screen == mech3::EntryRun::kNone) {
        if (a.open_campaign && a.from_chooser) {
          mech3::chooser_run().session = true;
          mech3::chooser_run().entry = mech3::official_entries().front().id;
        } else if (!a.open_campaign && a.open_chooser) {
          mech3::chooser_apply_open(a.write_dir, a.chooser_entry, a.chooser_failed);
          if (mech3::chooser_run().open)
            std::printf("mw3: the main menu opens on the campaign chooser (%s%s%s)\n",
                        mech3::chooser_run().entry.c_str(),
                        mech3::chooser_run().failed.empty() ? "" : ", failed=",
                        mech3::chooser_run().failed.c_str());
        }
      }
      // Ours (upgrades/mods/entry_run.h): the entry left: the game closed as QUIT closes it, then started again on MODS or the chooser.
      if (mech3::entry_run().screen != mech3::EntryRun::kNone)
        mech3::entry_run().leave = [&app, launcher_ticks = a.launcher_ticks] {
          const mech3::EntryRun& run = mech3::entry_run();
          sdlfe::RestartTo to;
          if (run.from_chooser) {
            to.open_chooser = true;
            to.chooser_entry = run.choose.empty() ? run.id : run.choose;
            to.chooser_failed = run.chooser_failed;
            to.launcher_stock = launcher_ticks;
          } else {
            to.open_mods = run.screen != mech3::EntryRun::kInstantAction &&
                           run.screen != mech3::EntryRun::kMultiplayer;  // those two came from the main menu: back to it
            if (to.open_mods) to.mods_entry = run.choose.empty() ? run.id : run.choose;  // MODS with that campaign (or the copy just made) chosen
          }
          std::printf("mw3: entry %s left: starting again on %s\n", run.id.c_str(),
                      to.open_chooser ? "the campaign chooser" : to.open_mods ? "MODS" : "the main menu");
          sdlfe::restart_ask(to);
          app.replace(app.state(4), 0);
        };
      // Ours: MODS's TEST on a plain run (mods_menu.h): into the entry and straight into the mission.
      mech3::mods_menu_test_restart() = [&app](const std::string& entry, const std::string& world, int32_t number, std::string*) {
        std::printf("mw3: MODS: starting again into entry %s to play %s mission %d\n", entry.c_str(), world.c_str(), number);
        sdlfe::RestartTo to;
        to.entry = entry, to.screen = sdlfe::RestartTo::kTest, to.test_world = world, to.test_number = number;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      // Ours: Instant Action's MODS (upgrades/mods/ia_mods_menu.h): into its entry with the ticks, or plain on Instant Action.
      mech3::ia_mods_restart() = [&app](bool into_entry, const std::string& pilot, std::string*) {
        std::printf("mw3: Instant Action's MODS: starting again %s%s%s\n", into_entry ? "into entry ia" : "plain, on Instant Action",
                    pilot.empty() ? "" : ", pilot ", pilot.c_str());
        sdlfe::RestartTo to;
        to.launcher_stock = mech3::launcher_run().enabled && !into_entry;
        to.pilot = pilot;
        if (into_entry) to.entry = mech3::kIaEntry, to.screen = sdlfe::RestartTo::kInstantAction;
        else to.open_ia = true;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      // Ours: multiplayer's MODS (upgrades/mods/ia_mods.h, kMpEntry): into its entry with the ticks, or plain on the multiplayer screen.
      mech3::mp_mods_restart() = [&app](bool into_entry, const std::string& pilot, std::string*) {
        std::printf("mw3: multiplayer's MODS: starting again %s%s%s\n", into_entry ? "into entry mp" : "plain, on multiplayer",
                    pilot.empty() ? "" : ", pilot ", pilot.c_str());
        sdlfe::RestartTo to;
        to.launcher_stock = mech3::launcher_run().enabled && !into_entry;
        to.pilot = pilot;
        if (into_entry) to.entry = mech3::kMpEntry, to.screen = sdlfe::RestartTo::kMultiplayer;
        else to.open_mp = true;
        sdlfe::restart_ask(to);
        app.replace(app.state(4), 0);
        return true;
      };
      if (a.open_mp && mech3::entry_run().screen == mech3::EntryRun::kNone) {
        mech3::mp_open_once() = true;
        std::printf("mw3: the main menu opens on multiplayer (--open-mp)\n");
      }
      // --entry-pilot NAME: that pilot of this run's folder picked, so Instant Action opens on its own screen
      // (the app's "back from a game" flag, 0x0048a750); none of that name: the pilot screen.
      const bool ia_run = mech3::entry_run().screen == mech3::EntryRun::kInstantAction;
      const bool mp_run = mech3::entry_run().screen == mech3::EntryRun::kMultiplayer;
      if (ia_run || a.open_ia || mp_run || a.open_mp) mech3::ia_start_pilot() = a.entry_pilot;  // the main menu's state picks it (ia_mods.h)
      if (a.open_ia && !ia_run) {  // the main menu presses it at once
        app.set_reopen_instant_action(1, 0);
        std::printf("mw3: the main menu opens on Instant Action (--open-ia)\n");
      }
      // --briefing c1m2 (ours, for checking the front end): a pilot "Briefing"
      // whose newest saved campaign stands at that mission (pilot.md: the
      // newest save is the pilot's game), then the clicks a player makes:
      // CAMPAIGN, the pilot (the list's first row), ACCEPT. The Campaign state
      // goes on to the Load state and the mission's own briefing (MECHLAB and
      // SALVAGE past Op 1 Mission 1), its store a new campaign's carried on.
      if (!a.briefing.empty() && !debug && !launch) {
        std::string dir, variant;
        int number = 1;
        split_mission(a.briefing, dir, variant, number);
        const int op = dir == "c1" ? 1 : dir == "c2" ? 2 : dir == "c3" ? 3 : dir == "c4" || dir == "c4b" ? 4 : 0;
        mech3::Pilot* p = op ? mech3::create_pilot("Briefing") : nullptr;
        if (!p) {
          std::fprintf(stderr, "mw3: --briefing %s: not a campaign mission (c1m1 .. c4bm7)\n", a.briefing.c_str());
          return 2;
        }
        // The pilot's new campaign (Op 1 Mission 1, the starting store) stepped
        // on as each won mission's end does (0x00434e00: the stores, the
        // slots, the field bases), each kept as 0x00478f10 keeps it.
        auto* c = p->campaigns.empty() ? nullptr : dynamic_cast<mech3::CampaignGame*>(p->campaigns.front());
        while (c && (c->operation() != op || c->mission_number() != number)) {
          mech3::CampaignGame* n = c->next_mission(true, false);
          if (!n) c = nullptr;
          else p->campaigns.push_back(n), c = n;
        }
        if (!c) {
          std::fprintf(stderr, "mw3: --briefing %s: no such campaign mission\n", a.briefing.c_str());
          return 2;
        }
        p->current = c;
        p->save();
        auto_clicks = {{40, 70, 60}, {80, 150, 135}, {100, 470, 320, 2}};  // CAMPAIGN, the pilot, ACCEPT
      }

      // Ours: the game editor's dialogs in Dear ImGui, over the game while the
      // editor is up only (docs/editor.md); the overlay is let go with it.
      std::unique_ptr<sdlfe::EditorUi> editor_ui;
      auto ensure_editor = [&]() -> sdlfe::EditorUi* {
        if (!mech3::editor_state().active) return nullptr;
        if (!editor_ui)
          editor_ui = std::make_unique<sdlfe::EditorUi>(window.sdl(), window.device(),
              [] { return mech3::editor_state().active != 0; }, sdlfe::editor_owned_paths(a.write_dir));
        return editor_ui.get();
      };
      struct LazyEditorSource final : sdlfe::EditorUiSource {
        std::function<sdlfe::EditorUi*()> acquire, peek;
        LazyEditorSource(std::function<sdlfe::EditorUi*()> a,
                         std::function<sdlfe::EditorUi*()> p)
            : acquire(std::move(a)), peek(std::move(p)) {}
        sdlfe::EditorUi* acquire_active() override { return acquire(); }
        sdlfe::EditorUi* existing_ui() const override { return peek(); }
      } editor_source{ensure_editor, [&] { return editor_ui.get(); }};
      // Source and CPU owner are declared before their guard, so even exception
      // unwinding retires a real Core GPU owner while its context is still alive.
      struct OverlayOff {
        sdlfe::FrameRenderer* r;
        ~OverlayOff() {
          if (!r) return;
          try {
            r->detach_editor();
          } catch (...) {
            sdlfe::log::line(sdlfe::log::Level::error,
                             "mw3: editor detach failed; terminating before CPU owner destruction\n");
            sdlfe::log::drain();  // into mw3.log before _Exit (log.h)
            std::_Exit(3);
          }
        }
      } overlay_off{a.watch.benchmark_run ? nullptr : window.render()};
      if (overlay_off.r) overlay_off.r->attach_editor(&editor_source);
      sdlfe::SdlPump pump(&input, &app);
      // FIX (A), BT-53: a lost graphics device closes the game as its close button does, with the reason.
      // Ours (#766): only the SDL GPU renderer has this hook; the Vulkan renderer reports its own device loss.
      if (auto* sdl_render = dynamic_cast<sdlfe::SdlRender3D*>(window.render()))
        sdl_render->on_gpu_lost = [&](const std::string& why) {
          sdlfe::fatal_box("MechWarrior 3 has to close: the graphics driver stopped responding (" + why +
                               "). Updating the graphics driver may help.",
                           a.hidden);
          pump.post_quit();
        };
      // Ours: the setup menu inside the game (rekit/sdl/game_menu.h; docs/in-game-menu.md), over every screen.
      // It sees each event first and hands the game's on (the editor's ImGui, then zInput).
      MenuPause menu_pause;
      rekit::sdl::GameMenu game_menu(menu_hooks(a, app, engine, window, input, sound.get(), pump, menu_pause),
                                     menu_theme());
      sdlfe::FrontendMenuInputLifetime menu_input_lifetime(input.menu_up);
      menu_pause.menu = &game_menu;
      // Core Critical: the menu draws only through the SDL GPU renderer's layer (SdlRender3D::set_layer and
      // before_present). Core Critical's Vulkan renderer has no such layer yet, so there the menu would pause the
      // game with nothing on screen. Until it can draw there, the menu stays off: its keys and the checks' MW3_MENU_*
      // switches reach the game as before. Issue #847 tracks drawing it on Vulkan.
      const bool menu_can_draw = dynamic_cast<sdlfe::SdlRender3D*>(window.render()) != nullptr;
      if (const char* at = menu_can_draw ? SDL_getenv("MW3_MENU_AT") : nullptr) {  // checks (MenuPause)
        menu_pause.open_at = std::atoi(at);
        menu_pause.at_notice = std::strncmp(at, "notice", 6) == 0;
        if (const char* c = std::strchr(at, ':')) menu_pause.keys = c + 1;
        const char* in = SDL_getenv("MW3_MENU_IN_MISSION");
        menu_pause.in_mission = in && std::strcmp(in, "1") == 0;
      }
      {
        const char* after = SDL_getenv("MW3_MENU_SHOT_AFTER");
        menu_pause.shots = timed_list(SDL_getenv("MW3_MENU_SHOT"), after ? std::max(1, std::atoi(after)) : 10);
        menu_pause.timed_keys = timed_list(SDL_getenv("MW3_MENU_KEYS"), 1);
        const char* close = SDL_getenv("MW3_MENU_CLOSE");
        menu_pause.close_after = close && std::strcmp(close, "1") == 0;
      }
      // The editor first (ours; not in a benchmark, which has none attached), then the menu.
      pump.overlay_event = [&](const SDL_Event& e) {
        if (!a.watch.benchmark_run)
          if (auto* editor = editor_source.acquire_if_active(); editor && editor->event(e)) return true;
        if (!menu_can_draw) return false;  // the pump hands the event to the game
        game_menu.event(e);
        return true;  // the menu delivered the game's (menu_hooks' deliver)
      };
      pump.hold_inactive = [&] { return menu_pause.held; };
      input.menu_up = [&] { return game_menu.is_open(); };
      if (auto* r = dynamic_cast<sdlfe::SdlRender3D*>(window.render()))
        r->before_present = [&, r] {
          r->clear_layer();
          menu_pause.last_present_ms = SDL_GetTicks();
          if (!menu_pause.held || engine.run_while_inactive()) {
            ++menu_pause.game_frames;
            if (menu_pause.say_next_dt && !game_menu.is_open()) {
              menu_pause.say_next_dt = false;
              std::printf("mw3: menu: the first frame after it: a step of %.3f s\n", ztimer::state().dt);
            }
            if (app.current() == &mech3::states().core) ++menu_pause.mission_frames;
          }
          game_menu.frame();  // the menu or its hint into the layer (hooks.draw)
        };
      if (clock.frame_ms || g_net_pass)
        pump.each_pass = [&] {
          if (clock.frame_ms) clock.frame();
          if (g_net_pass) g_net_pass();
        };
      // Ours: Alt+Enter, and the game's sounds silent while the window is away.
      if (!a.watch.benchmark_run) pump.toggle_fullscreen = [&] { window.switch_fullscreen(!window.fullscreen()); };
      if (auto* s = dynamic_cast<sdlfe::SdlSoundOutput*>(sound.get())) pump.focus_changed = [s](bool on) { s->set_focused(on); };
      if (!debug && !launch && (a.frames > 0 || !a.shot.empty()))  // the Remake's battles come from its hub: no launch
        pump.should_quit = [&] {
          return (a.frames > 0 && menu_frames >= a.frames) || (!a.shot.empty() && menu_frames > a.shot_frame) || g_step_done ||
                 g_fight_done;
        };
      if (launch) pump.should_quit = [&] { return launch_done; };
      if (chain) pump.should_quit = [&] { return chain->done(); };
      if (modes) pump.should_quit = [&] { return modes->done(); };
      {
        auto prev_quit = std::move(pump.should_quit);
        pump.should_quit = [&engine, prev_quit = std::move(prev_quit)] {
          return engine.mission_launch_refused_exit() || (prev_quit && prev_quit());
        };
      }
      pump.stays_active = a.watch.benchmark_run || a.frames > 0 || !a.shot.empty() || chain || modes;  // a check: no pause for focus
      // MW3_FOCUS_LOST_AT=N (checks): the window's focus lost at the pump's
      // Nth pass, as when another app is in front.
      if (focus_at > 0) {
        auto before = pump.each_pass;
        pump.each_pass = [&, before] {
          if (before) before();
          if (++focus_passes == focus_at) std::printf("mw3: focus given (MW3_FOCUS_AT)\n");
        };
      }
      int focus_lost_at = 0, passes = 0;
      if (const char* f = SDL_getenv("MW3_FOCUS_LOST_AT")) focus_lost_at = std::atoi(f);
      if (focus_lost_at > 0) {
        auto before = pump.each_pass;
        pump.each_pass = [&, before] {
          if (before) before();
          if (++passes != focus_lost_at) return;
          SDL_Event ev{};
          ev.type = SDL_EVENT_WINDOW_FOCUS_LOST;
          ev.window.windowID = SDL_GetWindowID(window.sdl());
          SDL_PushEvent(&ev);
          std::printf("mw3: focus lost (MW3_FOCUS_LOST_AT)\n");
        };
      }
      // MW3_EDITOR_AT=N (checks, with --debug-camera): the game editor brought up
      // at the pump's Nth pass in a mission, as Shift+F12 does.
      int editor_at = 0, editor_passes = 0;
      if (const char* f = SDL_getenv("MW3_EDITOR_AT")) editor_at = a.debug_camera ? std::atoi(f) : 0;
      if (editor_at > 0) {
        auto before = pump.each_pass;
        pump.each_pass = [&, before] {
          if (before) before();
          if (editor_passes < 0 || ++editor_passes < editor_at || !mech3::mission_player_mech()) return;
          editor_passes = -1;
          if (!mech3::editor_state().active) mech3::editor_enter();
          std::printf("mw3: editor up (MW3_EDITOR_AT)\n");
        };
      }
      // The setup menu over a paused game: the game draws nothing then, so the frame it last showed is shown again
      // with the menu over it, about 60 times a second (the app's idle wait shortened while it is up). In a network
      // game the game runs on (run_while_inactive) and draws its own frames.
      {
        auto before = pump.each_pass;
        pump.each_pass = [&, before] {
          if (before) before();
          menu_pass(menu_pause, game_menu, app, engine, dynamic_cast<sdlfe::SdlRender3D*>(window.render()));
        };
      }
      // A quit outside the Exit state returns through ExitInstance, as the exe's WM_QUIT does,
      // and leaves the world to the process's end: stop_game after zSound's shutdown freed
      // the sounds the world's nodes still held (the exit's SIGTRAP, docs/program.md).
      if (!sdlfe::watch_attach(a.watch, pump, window.render(), window.sdl(), a.hidden)) return 2;  // --replay3d's view (ours, #289), the arena's camera (#529)
      struct WatchDetach {
        sdlfe::SdlPump& pump;
        ~WatchDetach() { sdlfe::watch_detach(pump); }
      } watch_detach{pump};
      // Ours (#781): excluded launch modes retain their existing interceptors and clocks.
      std::unique_ptr<sdlfe::PhotoModeView> photo_view;
      if (sdlfe::photo_launch_allowed(a.watch, a.net_host, a.net_join)) {
        photo_view = std::make_unique<sdlfe::PhotoModeView>(engine, input, *window.render(), a.write_dir);
        pump.intercept = [&](const SDL_Event& event) { return photo_view->handle(event); };
        pump.photo_idle = [&] { photo_view->update(); };
        engine.photo_pre_present = [&] { photo_view->pre_present(); };
      }
      // The interceptor above refers to photo_view, which is destroyed right after this
      // guard; clear it here too so no late event can reach a destroyed controller.
      struct PhotoDetach {
        mech3::GameEngine& engine;
        sdlfe::SdlPump& pump;
        bool attached;
        ~PhotoDetach() {
          engine.photo_pre_present = {};
          pump.photo_idle = {};
          if (attached) pump.intercept = nullptr;
        }
      } photo_detach{engine, pump, photo_view != nullptr};
      auto* strict_run = a.watch.benchmark_run && a.watch.benchmark_run->strict()
          ? a.watch.benchmark_run.get() : nullptr;
      const auto wait_for_strict_shutdown = [&] {
        if (!strict_run) return;
        const auto frame = strict_run->next_frame(0);
        try {
          if (window.render()->wait_benchmark_idle()) return;
          strict_run->invalidate(frame, "timed out draining strict worker on exit");
        } catch (const std::exception& error) {
          strict_run->invalidate(frame, error.what());
        } catch (...) {
          strict_run->invalidate(frame, "strict worker threw a non-standard exception on exit");
        }
        try {
          strict_run->write_results();
        } catch (const std::exception& error) {
          std::fprintf(stderr, "mw3: benchmark output failed: %s\n", error.what());
        }
        // Cleanup could join a stuck worker or rethrow its stored failure.
        // Leave renderer resources to process teardown.
        std::fflush(stdout);
        std::fflush(stderr);
        sdlfe::log::drain();  // the last lines into mw3.log before _Exit (log.h)
        std::_Exit(1);
      };
      try {
        result = app.run(pump);
      } catch (...) {
        // Report before OverlayOff and the renderer owners unwind. Their
        // cleanup may encounter the same stored worker failure.
        log_loop_exception(std::current_exception());
        wait_for_strict_shutdown();
        throw;
      }
      *left_by_exit = app.current() == app.state(4);
      // An arena match that could not start exits 1 (arena.h, Result::failed).
      if (result == 0 && !a.watch.arena_path.empty() && mech3::arena::arena_result().failed) result = 1;
      // Noninteractive mission launch refused by renderer target admission exits 1 (#1077).
      if (result == 0 && engine.mission_launch_refused_exit()) result = 1;
      if (strict_run) wait_for_strict_shutdown();
      else window.render()->drain();
      if (a.watch.benchmark_run) window.render()->benchmark_finish();
      // The menu's hook goes before the menu it calls (upstream's reset after the run).
      // Upstream's BT-53 on_gpu_lost refers to this scope's pump; cleared with the others.
      if (auto* r = dynamic_cast<sdlfe::SdlRender3D*>(window.render()))
        r->before_present = nullptr, r->on_gpu_lost = nullptr, r->clear_layer();
      if (!frame_ms.empty()) {  // --frame-times: the frames' wall times
        std::vector<double> s = frame_ms;
        std::sort(s.begin(), s.end());
        double sum = 0;
        for (double v : s) sum += v;
        // The one percentile rule the arena benchmark and the health line use (#521).
        auto at = [&](std::size_t percent) { return sdlfe::nearest_rank(s, percent); };
        std::printf("mw3: frame times over %zu frames: mean %.4f ms, median %.4f, p95 %.4f, p99 %.4f, max %.4f\n",
                    s.size(), sum / s.size(), at(50), at(95), at(99), s.back());
      }
    }
    light_trace.finish();
    // Save the buffered clock samples after timing, never with per-frame I/O.
    if (benchmark_timestamps && !frame_timestamps.empty()) {
      auto* output = std::fopen(benchmark_timestamps,"w");
      if (!output) throw std::runtime_error("Cannot write benchmark timestamps");
      std::fprintf(output,"# counter_frequency %llu\nframe,counter\n",
                   (unsigned long long)SDL_GetPerformanceFrequency());
      for (const auto& sample : frame_timestamps)
        std::fprintf(output,"%d,%llu\n",sample.frame,(unsigned long long)sample.counter);
      const bool failed = std::ferror(output) != 0;
      const int closed = std::fclose(output);
      if (failed || closed) throw std::runtime_error("Incomplete benchmark timestamps");
    }
    app.destroy();  // the app's destructor: the settings saved
    if (a.verbose) engine.print_unported_summary();
    else {
      size_t gaps = 0;
      for (const auto& [k, n] : engine.unported_counts()) gaps += mech3::GameEngine::known_unported(k) ? 0 : 1;
      std::fprintf(stderr, "mw3: %zu original functions reached are not ported (--verbose lists them and %zu known)\n",
                   gaps, engine.unported_counts().size() - gaps);
    }
  }
  return result;
}

}  // namespace
