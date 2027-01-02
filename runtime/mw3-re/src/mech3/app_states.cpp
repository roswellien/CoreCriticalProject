#include "mech3/mainmenu.h"
#include "mech3/mod_campaign.h"
#include "mech3/mods_menu.h"
#include "upgrades/editor/mods_edit.h"
#include "upgrades/game_boxes.h"
#include "upgrades/mods/entry_pilots.h"
#include "upgrades/mods/entry_run.h"
#include "upgrades/mods/ia_mods_menu.h"
#include "mech3/options_menu.h"
#include "mech3/app_states.h"
#include "gamez/zutil/zfix.h"
#include "mech3/app_shadows.h"
#include "upgrades/clock/blend.h"
#include "upgrades/clock/fixed_clock.h"

#include <cstdio>

#include "crt/msvc_math.h"
#include "gamez/zclass/camera.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_format.h"
#include "mech3/app.h"
#include "mech3/dedicated_drive.h"
#include "mech3/dedicated_round.h"
#include "mech3/message_panel.h"
#include "mech3/mp_lobby.h"
#include "mech3/pilot.h"
#include "mech3/spectator_seat.h"
#include "mech3/step_log.h"
#include <optional>
#include "crt/msvc_rand.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app_mech.h"
#include "mech3/arena.h"
#include "mech3/fixed_step.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zinput/zinput.h"
#include "gamez/ztwod/twod_weather.h"
#include "platform/frame_trace.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app_view.h"

namespace mech3 {

namespace {
States* g_states = nullptr;
}  // namespace

States& states() {
  if (!g_states) g_states = new States;
  return *g_states;
}
void reset_states() {
  delete g_states;
  g_states = new States;
  set_launch_spectator(false);  // ours (#287): a spectator launch ends with its run
}

Engine& State::e() { return app().engine(); }
Mech3App& State::a() { return app(); }

namespace {
// The render-target setup that opens several states: the back buffer, a depth or
// buffer word, a rectangle and the target (0x00557f90's four arguments).
void target_menu(Engine& e) {  // the 0x00576c70 / 0x00579880 form
  const Handle a = e.video_back_buffer();
  const Handle b = e.video_front_buffer();
  const Handle r = e.video_screen_rect();
  e.render_set_target(e.video_target(), r, b, a);
}
void target_second(Engine& e) {  // 0x00558290 with 0x00576da0 / 0x00576d90
  const Handle a = e.video_back_buffer();
  const Handle b = e.video_buffer_da0();
  const Handle r = e.video_buffer_d90();
  e.render_set_target2(e.video_target(), r, b, a);
}
// new(0x20) + 0x00598cc0(0, 0, 0), told the main window, then the named fmv.zrd
// script started when it loads.
Handle start_movie(Engine& e, const char* name) {
  const Handle m = e.movie_new();
  const Handle frame = app().frame_;
  const Handle hwnd = frame ? app().engine().frame_hwnd(frame) : 0;
  if (hwnd) e.movie_set_window(m, hwnd);
  if (e.movie_load(m, "fmv.zrd", name) != -1) e.movie_play(m);
  return m;
}
void end_movie(Engine& e, Handle m) {
  e.movie_stop(m, 0);
  if (m) e.movie_delete(m);
}
}  // namespace

// ---------------------------------------------------------------------------
// Attract

// Mech3.exe 1.2 @ 0x00482330: the CD music pauses for the movie.
bool AttractState::enter() {
  Engine& en = e();
  target_menu(en);
  en.render_set_pitch(en.video_pitch());
  target_second(en);
  if (a().fmv()) {
    en.cd_pause();
    movie_ = start_movie(en, "ATTRACT");
  }
  return true;
}

// Mech3.exe 1.2 @ 0x00482430
bool AttractState::update() {
  Engine& en = e();
  en.input_poll(0);
  if (movie_ == 0 || !en.movie_playing(movie_)) {
    a().pop(1);
    en.cd_resume(6);
  }
  return false;
}

// Mech3.exe 1.2 @ 0x00482470; the movie pointer is left as it was.
void AttractState::leave() {
  if (movie_) end_movie(e(), movie_);
}

// ---------------------------------------------------------------------------
// Win Movie

// Mech3.exe 1.2 @ 0x0047a9b0: the movie whatever the -nofmv setting.
bool WinMovieState::enter() {
  const char* end = e().campaign_end_movie();  // ours: "c4win", or a mod campaign's
  movie_ = end ? start_movie(e(), end) : 0;
  return true;
}

// Mech3.exe 1.2 @ 0x0047aa50: once the movie is over (or there is none), the
// main menu's credits flag [0x00608e4e] set and Main in this state's place.
bool WinMovieState::update() {
  Engine& en = e();
  bool done = movie_ == 0;
  if (movie_) {
    done = !en.movie_playing(movie_);
    if (done) {
      end_movie(en, movie_);
      movie_ = 0;
    }
  }
  if (done) {
    a().reopen_credits() = 1;
    a().replace(a().state(2), 0);
  }
  return false;
}

// Mech3.exe 1.2 @ 0x0047aac0
void WinMovieState::leave() {
  if (movie_) end_movie(e(), movie_);
  movie_ = 0;
}

// ---------------------------------------------------------------------------
// IA Dummy

// Mech3.exe 1.2 @ 0x0047ce80. A mission won or lost ([0x00609925]) counts in
// Attack and Defend only; left before its end (the pause screen's QUIT) it
// counts nothing but the kills.
bool IaDummyState::enter() {
  Engine& en = e();
  en.action_tally();
  Pilot* p = current_pilot();
  ActionGame* g = p ? p->action() : nullptr;
  if (g && en.mission_ended()) {
    const bool lost = en.mission_failed();  // [0x00609926]
    if (g->mode == 3) ++(lost ? g->attack_losses : g->attack_wins);
    else if (g->mode == 4) ++(lost ? g->defend_losses : g->defend_wins);
  }
  if (p) p->save();  // (the exe saves the pilot unchecked)
  en.mission_cleanup(1);
  a().set_reopen_instant_action(1, 1);
  en.replace_state(2);  // 0x00590250 with 0x00482970(2)
  return true;
}

// ---------------------------------------------------------------------------
// TR Dummy

// Mech3.exe 1.2 @ 0x00491ab0: won ([0x00609925] and not [0x00609926]), the
// training mission chosen (+0x40) passed (+0x3b + it) and the pilot saved.
bool TrDummyState::enter() {
  Engine& en = e();
  if (en.mission_ended() && !en.mission_failed()) {
    Pilot* p = current_pilot();
    if (TrainingGame* t = p ? p->training_game() : nullptr) {
      if (t->mission >= 1 && t->mission <= 4) t->passed[t->mission - 1] = 1;  // (the exe writes +0x3b + any value)
      p->save();
    }
  }
  en.mission_cleanup(1);
  a().set_reopen_training(1);  // 0x0047fe00(1)
  en.replace_state(2);
  return true;
}

// ---------------------------------------------------------------------------
// Multi-Exit

// Mech3.exe 1.2 @ 0x00470710
bool MultiExitState::enter() {
  Engine& en = e();
  en.mission_cleanup(1);  // 0x00491780
  restore_rules_after_dedicated_round();  // ours (#1151): does nothing after another game
  en.replace_state(2);    // 0x00590250 with 0x00482970(2): the main menu
  return true;
}

// ---------------------------------------------------------------------------
// Intro

// Mech3.exe 1.2 @ 0x00482070. -nofmv skips INTRO only: the SPLASH logos in
// update() check skip_intro alone.
bool IntroState::enter() {
  Engine& en = e();
  const Handle back = en.video_back_buffer();
  const Handle depth = en.display_depth();
  const Handle rect = en.display_rect();
  en.render_set_target(en.video_target(), rect, depth, back);
  en.render_set_pitch(en.vstride());
  target_second(en);
  if (!a().lobby_flow_ && a().fmv()) intro_ = start_movie(en, "INTRO");
  return true;
}

// Mech3.exe 1.2 @ 0x00482170
bool IntroState::update() {
  Engine& en = e();
  en.input_poll(0);
  if (intro_) {
    if (en.movie_playing(intro_)) return false;
    end_movie(en, intro_);
    intro_ = 0;
    return false;
  }
  if (splash_ == 0 && !a().lobby_flow_) splash_ = start_movie(en, "SPLASH");
  if (splash_ && !en.movie_playing(splash_)) {
    end_movie(en, splash_);
    splash_ = 0;
  }
  if (splash_ == 0) a().replace(a().state(12), 0);
  return false;
}

// Mech3.exe 1.2 @ 0x004822d0: forgets the movies without stopping them.
void IntroState::leave() {
  splash_ = 0;
  intro_ = 0;
}

// ---------------------------------------------------------------------------
// Exit

// Mech3.exe 1.2 @ 0x00482060
bool ExitState::enter() {
  a().stop_game();
  return true;
}

// ---------------------------------------------------------------------------
// Pre Lab

// Mech3.exe 1.2 @ 0x00480b30: "Default Player" in the lab game (type 0), world 6.
bool PreLabState::enter() {
  Engine& en = e();
  const Handle pilot = en.pilot_get("Default Player");
  en.set_pilot(pilot);
  en.pilot_select_game(pilot, 0);
  en.vcall(en.field32(en.pilot(), 0x6c), 0x50, {6});
  return true;
}

// Mech3.exe 1.2 @ 0x00480b60
bool PreLabState::update() {
  Engine& en = e();
  a().replace(a().state(6), 0);
  const Handle r = en.vcall(en.field32(en.pilot(), 0x6c), 0x34, {0});
  en.lab_start(r, 3);
  return false;
}

// ---------------------------------------------------------------------------
// Core

// Mech3.exe 1.2 @ 0x00481280
void CoreState::on_activate(uint32_t) { e().video_restore(); }

namespace {
// Ours (#1151): without its gameplay views a dedicated round's client goes back
// to the lobby. The player's own matches offer another try instead, which a
// round on a server cannot wait for. False when there is no such round.
bool leave_dedicated_round_without_views(Mech3App& game) {
  if (!dedicated_round_is_held()) return false;
  dedicated_round_give_up("This game ran out of video memory.");
  dedicated_round_take_return();
  game.replace(&states().multi_exit, 0);
  return true;
}
}  // namespace

// Mech3.exe 1.2 @ 0x00480c70. FIX (A): SystemParametersInfo(SPI_SETSCREENSAVERRUNNING)
// (Windows 9x: no Alt-Tab or Ctrl-Alt-Del) goes through the platform hook.
bool CoreState::enter() {
  Engine& en = e();
  if (a().multiplayer()) a().lock_system_keys() = 1;
  if (a().lock_system_keys()) en.lock_system_keys(1);
  en.options_apply_all();
  const Handle pilot = en.pilot();
  // Ours (#287): a spectator's launch has no vehicle by design (the arena's
  // seat), so only the pilot's absence sends it back to the menu.
  const bool no_vehicle = pilot != 0 && en.field32(pilot, 0x14) == 0;
  if (en.mission_targets_unusable() || en.mission_renderer_refused()) {
    photo_mode.teardown();
    if (leave_dedicated_round_without_views(a())) return true;
    const bool exit_noninteractive = en.recover_failed_gameplay_mode_entry();
    a().replace(a().state(exit_noninteractive ? 2 : 6), 0);
    return true;
  }
  if (pilot == 0 || (no_vehicle && !launch_spectator())) {
    a().replace(a().state(2), 0);
  }
  paused_ = 0;
  en.clear_gameplay_mode_oom();
  if (!en.set_gameplay_screen_mode(en.in_game_vmode(), /*mandatory_entry=*/true)) {
    photo_mode.teardown();
    if (leave_dedicated_round_without_views(a())) return true;
    if (en.mission_targets_unusable() || en.last_gameplay_mode_oom()) {
      const bool exit_noninteractive = en.recover_failed_gameplay_mode_entry();
      a().replace(a().state(exit_noninteractive ? 2 : 6), 0);
      return true;
    }
    en.mission_cleanup(1);
    en.set_screen_mode(en.menu_vmode());
    a().replace(a().state(2), 0);
    return true;
  }
  pick_renderer();
  message_box_ = en.message_box_new("dlgMessage.zrd", "MESSAGEBOX");
  en.vcall(message_box_, 0x04, {0});
  start_mission();
  restart_fixed_step();  // ours (#485)
  if (Handle ff = en.force_feedback()) en.force_feedback_spring(ff, 1);
  if (en.pixel_double() == 0) {
    en.fade(7, -1, 0, zgame::bits(kFadeSeconds), 0, 0, 0);
  } else {
    resume(7);
  }
  if (en.field8(en.pilot(), 0x59) == 0) {
    if (Handle s = en.sound_find("mech_powerup")) en.sound_play(s, 1.0f);
  }
  en.mouse_set_accel(en.mouse_accel_x(), en.mouse_accel_y());
  active_ = 1;
  fclock::start(true);  // ours (BT-47): the step count from 0, and --pin-start's hook
  // Ours (#766): --pin-start (fclock's start hook) may have just set ztimer's
  // totals; our fixed step's clock starts from them too.
  step_total_scaled_ = ztimer::state().total_scaled;
  step_total_raw_ = ztimer::state().total_raw;
  return true;
}

// Mech3.exe 1.2 @ 0x00480bf0
void CoreState::pick_renderer() {
  renderer_ = kNone;
  if (e().video_mode() != 0) renderer_ = kHardware;
  else renderer_ = e().pixel_double() ? kDoubled : kSoftware;
}

// Mech3.exe 1.2 @ 0x00480df0: the frame clock is ticked twice around a 30 ms
// sleep, the view and its window set up, then the mission's CD track: -cdN
// if valid, else on a disc of 2..5 tracks one picked by mission number, on a
// larger one a random track from 1 up, which can be the data track (track 1,
// silent; docs/discoveries.md).
void CoreState::start_mission() {
  Engine& en = e();
  const bool strict = en.replay_strict();
  en.timer_update();
  const ztimer::State before_sleep = ztimer::state();
  if (!strict) en.sleep(30);
  en.timer_update();
  // Ours (#485): this frame's action lists are a simulation step too, so with
  // the fixed step they run on 1/30 s, not on the time the sleep measured, and
  // the clock's totals move on by that step too: the steps' clock starts from
  // them (restart_fixed_step), so none of the sleep's measured time stays in it.
  // Not in a 3D replay, which keeps the drawn frame's clock (CoreState::frame),
  // its strict ticks their own frozen one (below).
  if (fixed_step_enabled() && !en.replay_on() && !strict) {
    ztimer::State& timer = ztimer::state();
    const float step = static_cast<float>(FixedStep::kStepSeconds);
    timer.dt = timer.raw_dt = step;
    timer.total_scaled = before_sleep.total_scaled + step;
    timer.total_raw = before_sleep.total_raw + step;
    sync_frame_step(timer.dt, timer.total_scaled);
  }
  en.debug_mark("Dummy Frame");
  en.video_show_cursor(1);
  en.video_set_clear(0);
  en.input_poll(0);
  en.input_reset();
  en.input_center_mouse();
  mods_edit_mission_started();  // ours: the first seconds' line where the editor can be reached (mods_edit.h)
  if (en.hw_card_flag() != 0) {
    en.camera_set_5ea53c(0);
    en.camera_set_hse_test(0);  // the objects' hidden-surface test off with a card
  }
  // The dummy view supplies the fade's still. Strict effects and action lists
  // start at tick zero, and the fade must not tune LOD using wall-clock time.
  const float dt = strict ? 0.0f : en.frame_dt();
  if (strict) zcls::scene_walk().lod_dynamic = 0;
  else en.lists_update();
  render_rect_ = en.render_rect();
  display_rect_ = en.display_rect();
  window_rect_ = en.window_rect();
  Handle back, depth, target;
  if (en.hw_card_flag() != 0) {
    en.video_clear_a(0);
    en.video_clear_b(0);
    back = en.video_back_buffer();
    depth = en.display_depth();
    target = en.video_target();
  } else {
    back = en.video_buffer_cd0();
    depth = en.display_depth();
    target = en.video_buffer_ca0();
  }
  en.render_set_target(target, render_rect_, depth, back);
  const Handle veh = en.vcall(en.field32(en.player_view(), 0x64), 0x50, {});
  bool cockpit = false;
  if (veh) {
    const Handle cam = en.field32(en.player_view(), 0x58);
    cockpit = cam && en.field32(cam, 0x4) == 1;
  }
  if (cockpit) en.node_set_active(en.vehicle_node(veh), 0);
  en.view_reset(en.player_view());
  // Model draws read the global scaled step for texture cycles and lights.
  // Freeze it for the still so those phases do not advance before tick zero.
  float& frame_step = ztimer::state().dt;
  const float saved_frame_step = frame_step;
  if (strict) frame_step = 0.0f;
  en.vcall(en.player_view(), 0x08, {zgame::bits(dt)});
  en.vcall(en.player_view(), 0x04, {});
  if (cockpit) {
    en.node_set_active(en.vehicle_node(veh), 1);
    const Handle v = en.player_view();
    const Handle part = en.cockpit_node(veh);
    en.view_draw_node(en.field32(v, 0x4), part, en.field32(v, 0x14));
  }
  if (strict) frame_step = saved_frame_step;
  en.ai_reset(0x604038);
  if (en.video_mode() != 0) {
    en.video_begin_3d();
    en.video_end_3d();
  } else {
    en.video_lock();
    en.video_unlock();
  }
  if (en.pixel_double() != 0) en.video_double(0, 0);
  en.nav_prebuild();  // ours (W58)
  // Ours (#287): after the grid, so a bot's first step finds it; a 3D replay
  // (#289) makes its puppets instead.
  if (en.replay_on()) en.replay_start();
  else en.arena_start();
  en.input_reset();
  elapsed_ = 0;
  en.debug_mark(" L e t s  P l a y ! ");
  a().mission_started_ = 1;
  for (uint32_t i = 0; i < 0x19; ++i) {  // the 25 HUD text lines at 0x005fc848
    en.hud_text_clear(0x5fc848 + i * 0x4b0);
  }
  const int32_t tracks = en.cd_track_count();
  const int32_t forced = a().cd_track();
  int32_t track;
  if (forced > 0 && forced < tracks) {
    track = forced;
  } else if (tracks <= 1) {
    track = 0;
  } else if (tracks <= 5) {
    const int32_t mission = static_cast<int32_t>(en.vcall(en.field32(en.pilot(), 0x6c), 0x4c, {}));
    track = mission % (tracks - 1) + 2;
  } else {
    track = static_cast<int32_t>(en.rand()) % tracks + 1;
  }
  if (track > 0) en.music_play(track, 6);
  if (en.video_mode() != 0) {  // the Direct3D fog colour
    en.poke32(0x72f3f4, zgame::bits(25.5f));
    en.poke32(0x72f3f8, zgame::bits(51.0f));
    en.poke32(0x72f3fc, zgame::bits(76.5f));
    if (zgame::from_bits(en.peek32(0x72f400)) != 25.5f || zgame::from_bits(en.peek32(0x72f404)) != 51.0f ||
        zgame::from_bits(en.peek32(0x72f408)) != 76.5f) {
      en.poke32(0x72f400, zgame::bits(25.5f));
      en.poke32(0x72f404, zgame::bits(51.0f));
      en.poke32(0x72f408, zgame::bits(76.5f));
      en.video_apply_fog();
    }
  }
}

namespace {
void world_tick(Engine& en, bool in_draw = false);  // below, with the drawing paths that call it

std::atomic<std::uint64_t> g_next_producer_frame_token{1u};
constexpr std::uint32_t kTraceFrameCore = 1u;
constexpr std::uint32_t kTraceFramePhotoBypass = 2u;
constexpr std::uint32_t kTraceFrameReplay = 3u;
constexpr std::uint32_t kTraceFrameTransition = 4u;
constexpr std::uint32_t kTraceSimFixedSteps = 1u;
constexpr std::uint32_t kTraceSimPollLists = 2u;
constexpr std::uint32_t kTraceSimWorldTick = 3u;
constexpr std::uint32_t kTraceDrawPrepWorld = 10u;
constexpr std::uint32_t kTraceDrawPrepHud = 11u;
}  // namespace

// Mech3.exe 1.2 @ 0x00481e70, one mission frame. True when command 1 (Escape)
// asks for the pause menu; in multiplayer the message box asks instead.
// The input poll and the action lists, the frame's first half in the exe.
// False when a 3D replay has stopped and no world frame should follow.
// (Upstream's fixed clock entered frame_stepped() from here; that clock is
// forced off while Core Critical's fixed step runs, #766.)
bool CoreState::poll_and_run_lists(bool replay) {
  cc_mw3_re::frame_trace::ScopedEvent poll_ev(
      cc_mw3_re::frame_trace::EventKind::Simulation, false,
      cc_mw3_re::frame_trace::active_recorder(), kTraceSimPollLists, replay ? 1u : 0u);
  Engine& en = e();
  ++zcls::frames().step;  // ours (#485): a step begins
  if (!paused_) {
    en.input_poll(replay ? 0 : 1);
    if (!a().fullscreen() && (a().input_mode_ & 0xc) == 8) {
      int32_t x = 0, y = 0;
      en.cursor_pos(&x, &y);
      en.mouse_set_pos(x, y);
    }
  }
  if (replay && !en.replay_before_lists()) {
    poll_ev.set_aux(kTraceSimPollLists, 3u);
    poll_ev.set_status(cc_mw3_re::frame_trace::EventStatus::Skipped);
    return false;
  }
  if (!replay || en.replay_advance_lists()) {
    en.lists_update();
    if (replay) en.replay_after_lists();  // update the replay time and puppets
  }
  return true;
}

// Ours (#485, docs/fixed-step.md): the frame's real time goes into the fixed
// step, and each whole 1/30 s runs one step: the clock set to the step (the
// timer and the modules' copies), the input and action lists, then world_tick.
// The frame's own clock is put back for the drawing that follows.
void CoreState::run_fixed_steps() {
  Engine& en = e();
  ztimer::State& timer = ztimer::state();
  const ztimer::State frame_clock = timer;
  // #1164: the timer's own dt (from whole milliseconds), never raw_ns, which
  // would run some steps on an earlier drawn frame and sample input early.
  const int steps = mission_fixed_step().feed(frame_clock.dt);
  cc_mw3_re::frame_trace::ScopedEvent steps_ev(
      cc_mw3_re::frame_trace::EventKind::Simulation, false,
      cc_mw3_re::frame_trace::active_recorder(), kTraceSimFixedSteps,
      static_cast<std::uint32_t>(steps > 0 ? steps : 0));
  if (steps == 0) steps_ev.set_status(cc_mw3_re::frame_trace::EventStatus::Skipped);
  const float step_seconds = static_cast<float>(FixedStep::kStepSeconds);
  fclock::State& counted = fclock::state();  // the mission's step count (--step-state, the digest)
  for (int i = 0; i < steps; ++i) {
    // Ours (#766, BT-47's test): --step-state's held controls by step number.
    if (fclock::step_hook()) fclock::step_hook()(counted.steps + 1);
    step_total_scaled_ += step_seconds;
    step_total_raw_ += step_seconds;
    timer.dt = timer.raw_dt = step_seconds;
    timer.total_scaled = step_total_scaled_;
    timer.total_raw = step_total_raw_;
    sync_frame_step(timer.dt, timer.total_scaled);
    // Ours (#950): the last step's screen tint off before this step's
    // animations, which show it again while their flash lasts.
    ztwod::weather_tint_step_begin();
    poll_and_run_lists(false);
    world_tick(en);
    en.arena_tick();                      // an arena match's log and end, on the step's time (#287)
    zcls::interp::prepare_cameras();      // the cameras' part of the draw the simulation reads
    // The viewed mech's missile lock and its arms aimed at the step's
    // reticle point, which the original's HUD frame did in each frame's draw
    // after its cameras (0x0041cd40): once a step, on the step's time. The
    // rest of the HUD's frame draws as it updates, so stays in the draw.
    en.hud_step();
    zcls::interp::settle_world_caches();  // the caches the original's draw rebuilt each frame
    // The step's transforms, for drawing between steps (none drawn in a hidden arena run).
    if (!arena::arena_headless()) zcls::interp::record();
    if (after_each_step()) after_each_step()();  // the tests' look at each step
    ++counted.steps;
    if (fclock::step_end_hook()) fclock::step_end_hook()(counted.steps);
  }
  timer.dt = frame_clock.dt, timer.raw_dt = frame_clock.raw_dt;
  timer.total_scaled = frame_clock.total_scaled, timer.total_raw = frame_clock.total_raw;
  sync_frame_step(timer.dt, timer.total_scaled);
}

// Ours (#485): no time built up carries over a mission start or a return
// from the pause menu; the steps' clock starts from the timer's.
void CoreState::restart_fixed_step(bool resuming) {
  if (auto* renderer = zvid::render3d()) renderer->reset_drawn_camera_history();
  mission_fixed_step().reset();
  zcls::interp::clear(resuming);
  ztwod::weather_tint_step_begin();  // ours (#950): no held tint carries over
  step_total_scaled_ = ztimer::state().total_scaled;
  step_total_raw_ = ztimer::state().total_raw;
}

bool CoreState::frame() {
  namespace ft = cc_mw3_re::frame_trace;
  auto* trace_rec = ft::active_recorder();
  const std::uint64_t frame_token =
      (trace_rec != nullptr && trace_rec->is_accepting())
          ? g_next_producer_frame_token.fetch_add(1u, std::memory_order_relaxed)
          : 0u;
  std::optional<ft::ScopedContext> frame_ctx;
  if (frame_token != 0u) {
    frame_ctx.emplace(frame_token, 0u, 0u, ft::ThreadRole::Main);
  }
  ft::ScopedEvent frame_ev(ft::EventKind::Frame, true, frame_token != 0u ? trace_rec : nullptr,
                           kTraceFrameCore, static_cast<std::uint32_t>(renderer_));
  if (e().mission_targets_unusable()) {
    frame_ev.set_status(ft::EventStatus::Skipped);
    return false;
  }
    // Ours (#781): frozen and resume-transition frames bypass all simulation,
    // input, action lists, sound updates and HUD/message-box updates.
    if (photo_mode.state() != PhotoMode::State::kInactive) {
        if (auto* renderer = zvid::render3d()) renderer->reset_drawn_camera_history();
        frame_ev.set_aux(kTraceFramePhotoBypass, static_cast<std::uint32_t>(photo_mode.state()));
        world_tick_in_draw_ = false;
        return draw_photo_frame();
    }
  Engine& en = e();
  en.frame_keys_begin();  // ours (#485): the presses polled in this frame's steps
  elapsed_ = en.frame_dt() + elapsed_;
  // Ours (#289): a 3D replay polls without the command callbacks, so no game
  // command fires (replay_hooks.h).
  const bool replay = en.replay_on();
  if (replay) frame_ev.set_aux(kTraceFrameReplay, static_cast<std::uint32_t>(renderer_));
  // Ours (#485): with the fixed step, world_tick runs in the steps, not in the
  // drawing paths, and the drawing's random numbers come from their own state.
  // A 3D replay simulates nothing (it poses every mech from the log's time) and
  // its clock and benchmark go by the drawn frame (replay_hooks.h), so it keeps
  // one pass of the lists a drawn frame, as before #485.
  const bool fixed = fixed_step_enabled() && !replay;
  std::optional<crt::DrawnFrameRandom> drawn_frame_random;
  // The input the drawing reads, as one poll for the frame (zinput.h).
  std::optional<zin::DrawnFrameInput> drawn_frame_input;
  world_tick_in_draw_ = !fixed;
  en.hud_in_steps(fixed);
  // Ours (#950): with the steps, the animations' screen tint stays on every
  // frame drawn until the next step, not only the first (twod_weather.h).
  ztwod::weather_hold_tint_until_step(fixed);
  if (fixed) {
    run_fixed_steps();
    drawn_frame_random.emplace();
    drawn_frame_input.emplace();
  } else if (!poll_and_run_lists(replay)) {
    frame_ev.set_status(ft::EventStatus::Skipped);
    return false;  // a replay that has stopped: no world frame
  }
  // The replay's end of the frame (its real clock back), however it returns.
  struct ReplayFrameScope {
    Engine* engine;
    ~ReplayFrameScope() {
      if (engine) engine->replay_after_frame();
    }
  } replay_frame{replay ? &en : nullptr};
  // The view's draw call emits the world synchronously. Strict ticks need
  // their camera after the puppets are posed and before any draw path runs.
  if (replay && en.replay_strict()) en.replay_camera();
  en.sound_update(0, 1);
  const Handle view = en.player_view();
  const Handle target = en.field32(view, 0x64);
  const Handle veh = target ? en.vcall(target, 0x50, {}) : 0;
  bool flag = false;
  if (veh) {
    const Handle cam = en.field32(en.player_view(), 0x58);
    flag = cam && en.field32(cam, 0x4) == 1;
  }
  bool stop = false;
  // Ours (#485): drawn between the last two steps, then the exact transforms
  // back. A hidden arena run draws no world (app_mission.cpp), so none of it.
  const bool blend = fixed && !arena::arena_headless();
  const float alpha = blend ? mission_fixed_step().alpha() : 0.0f;
  {
    // The exact state back however the draw ends, a throw included, so no
    // blended camera, transform or zoom window size outlives the draw.
    struct BlendedDrawScope {
      Engine* engine;
      bool previewed = false;
      ~BlendedDrawScope() {
        if (!engine) return;
        if (previewed) engine->aim_preview_end();  // the reticle back before the HUD's blend is undone
        engine->hud_draw_end();
        zcls::interp::restore();
      }
    };
    if (blend) zcls::interp::apply(alpha);
    BlendedDrawScope blended_draw{blend ? &en : nullptr};  // from here, even if hud_draw_begin throws
    // The history clock belongs to this drawn frame, not to native scenes.
    // Each world walk copies its effective camera into this scope's sidecar.
    struct CameraFrameScope {
      platform::Render3D* renderer;
      bool completed = false;
      ~CameraFrameScope() {
        if (renderer && !completed) {
          try { renderer->end_drawn_frame(false); } catch (...) {}
        }
      }
    } camera_frame{zvid::render3d()};
    if (camera_frame.renderer)
      camera_frame.renderer->begin_drawn_frame(
          reinterpret_cast<std::uintptr_t>(program_view_target()),
          (std::uint32_t(program_view_mode_id()) & 0xffffU) |
              (std::uint32_t(program_view_look_state()) << 16));
    if (blend) en.hud_draw_begin(alpha);  // ours (#715): the zoom window's size, as apply did the cameras
    // Ours (#766, upstream's BT-50 aim preview on our step): what the mouse has
    // moved since the last step, drawn as the next step will take it: the
    // reticle in mouse mode 2, put back after the draw.
    // The motion stays in the input for that step, so no step's result changes.
    // Off with --no-aim-preview (fclock's switch, shared by both clocks).
    if (blend && fclock::state().preview) {
      blended_draw.previewed = true;
      en.aim_preview();
    }
    {
      ft::ScopedEvent draw_ev(ft::EventKind::DrawPrep, false,
                              frame_token != 0u ? trace_rec : nullptr, kTraceDrawPrepWorld,
                              static_cast<std::uint32_t>(renderer_));
      switch (renderer_) {
        case kSoftware: stop = draw_software(veh, flag); break;
        case kDoubled: stop = draw_doubled(veh, flag); break;
        case kHardware: stop = draw_hardware(veh, flag); break;
        default: break;  // the original calls through a null object here
      }
    }
    if (camera_frame.renderer)
      camera_frame.renderer->end_drawn_frame(!stop && renderer_ == kHardware);
    camera_frame.completed = true;
  }
  if (stop) {
    if (en.vcall(en.field32(en.pilot(), 0x6c), 0x2c, {}) != 3) return true;
    en.message_box_quit_prompt(message_box_);
  }
  // The hardware path's, past its stop, is in its 2D with the HUD (W46).
  if (en.mission_targets_unusable()) {
    frame_ev.set_status(ft::EventStatus::Skipped);
    return false;
  }
  if (renderer_ != kHardware || stop) en.vcall(message_box_, 0x00, {zgame::bits(en.frame_dt())});
  en.video_flip(0, 0, 0, 0);
  return false;
}

// Ours (BT-47, docs/fixed-clock.md): 0x00481e70 under the fixed clock. Its logic (the mission clock, the input,
// the action lists, the sensors, missions and pilot, the HUD's lock and aim) runs once for each 1/30 s step owed;
// the rest (sound, the drawing, the HUD, the message box, the flip) once, with the frame's own time.
// Core Critical (#766): unused. Core Critical's fixed step (run_fixed_steps, docs/fixed-step.md) is the one
// clock; this stays compiled, and zfix::fixed_clock_on() stays false, so weekly upstream pulls still merge.
bool CoreState::frame_stepped() {
  Engine& en = e();
  const int steps = fclock::begin_frame();
  for (int i = 0; i < steps; ++i) {
    fclock::begin_step();
    en.step_sync();
    const float dt = en.frame_dt();
    elapsed_ = dt + elapsed_;
    if (!paused_) {
      en.input_poll(1);
      if (!a().fullscreen() && (a().input_mode_ & 0xc) == 8) {
        int32_t x = 0, y = 0;
        en.cursor_pos(&x, &y);
        en.mouse_set_pos(x, y);
      }
    }
    en.network_poll(-1, 0);
    en.lists_update();
    en.sensors_update();
    en.missions_update(0x6098d0, dt);
    en.pilot_update(en.pilot(), dt);
    en.hud_step(dt);
    fclock::end_step();
  }
  fclock::begin_draw();
  fclock::blend_apply(fclock::draw_alpha());  // ours (BT-49): the world between its last two steps
  if (fclock::state().preview) en.aim_preview();  // ours (BT-50): the mouse's motion since the step
  en.sound_update(0, 1);
  const Handle view = en.player_view();
  const Handle target = en.field32(view, 0x64);
  const Handle veh = target ? en.vcall(target, 0x50, {}) : 0;
  bool flag = false;
  if (veh) {
    const Handle cam = en.field32(en.player_view(), 0x58);
    flag = cam && en.field32(cam, 0x4) == 1;
  }
  bool stop = false;
  switch (renderer_) {
    case kSoftware: stop = draw_software(veh, flag); break;
    case kDoubled: stop = draw_doubled(veh, flag); break;
    case kHardware: stop = draw_hardware(veh, flag); break;
    default: break;
  }
  en.aim_preview_end();     // ours (BT-50): the reticle back
  fclock::blend_restore();  // the steps' matrices back, and the camera made from them (BT-49)
  en.view_settle();
  if (stop && en.vcall(en.field32(en.pilot(), 0x6c), 0x2c, {}) != 3) {
    fclock::end_frame();
    return true;
  }
  if (stop) en.message_box_quit_prompt(message_box_);
  if (renderer_ != kHardware || stop) en.vcall(message_box_, 0x00, {zgame::bits(en.frame_dt())});
  en.video_flip(0, 0, 0, 0);
  fclock::end_frame();
  return false;
}

namespace {
// Ours (#1151): the arena's part of a dedicated round, each drawn frame. False
// once the round is over here; the way back to the lobby has then begun.
bool update_dedicated_round(Mech3App& game, Engine& en) {
  if (!dedicated_round_is_held()) return true;
  if (en.mission_targets_unusable() && leave_dedicated_round_without_views(game)) return false;
  const bool was_lost = dedicated_round_is_reconnecting();
  if (dedicated_round_take_return()) {
    game.replace(&states().multi_exit, 0);
    return false;
  }
  dedicated_drive_receive();
  const bool is_lost = dedicated_round_is_reconnecting();
  constexpr float kUntilReplaced = 3600.0f;
  if (is_lost && !was_lost) {
    message_panel_clear();
    message_panel_add_for(kUntilReplaced, "%s", dedicated_round_waiting_text().c_str());
  } else if (was_lost && !is_lost) {
    message_panel_clear();
    message_panel_add_for(3.0f, "Connected again.");
  }
  return true;
}
}  // namespace

// Mech3.exe 1.2 @ 0x00481f70: Escape pushes the pause menu; a new screen mode
// picks the drawing path again.
bool CoreState::update() {
  Engine& en = e();
  if (!update_dedicated_round(a(), en)) return false;
  if (en.mission_targets_unusable()) {
    photo_mode.teardown();
    const bool exit_noninteractive = en.recover_failed_gameplay_mode_entry();
    a().replace(a().state(exit_noninteractive ? 2 : 6), 0);
    return false;
  }
  const bool pause_requested = frame();
  if (en.mission_targets_unusable()) {
    photo_mode.teardown();
    if (leave_dedicated_round_without_views(a())) return false;
    const bool exit_noninteractive = en.recover_failed_gameplay_mode_entry();
    a().replace(a().state(exit_noninteractive ? 2 : 6), 0);
    return false;
  }
  if (pause_requested) a().push(a().state(3), 0);
  // Ours (#287): an arena match's log and end, after the frame's play; with the
  // fixed step it runs in each step instead (#485: its log records every
  // simulation update, and the match ends on the steps' time).
  if (world_tick_in_draw_) en.arena_tick();
  if (en.vmode() != globals().last_vmode) {
    pick_renderer();
    globals().last_vmode = en.vmode();
  }
  return false;
}

namespace {
// The player's mech parts drawn into the cockpit view (0x004f73f0).
void draw_part(Engine& en, Handle part) {
  const Handle v = en.player_view();
  en.view_draw_node(en.field32(v, 0x4), part, en.field32(v, 0x14));
}
Handle mech_part(Engine& en, Handle veh, int off) { return en.arm_node(veh, off); }
Handle mech_torso(Engine& en, Handle veh) { return en.cockpit_node(veh); }
// The HUD update and the overlay (0x0040fac0, 0x0040e4b0, then the debug view or
// 0x0041ab90 on the pilot's mech).
void hud(Engine& en) {
  cc_mw3_re::frame_trace::ScopedEvent hud_ev(cc_mw3_re::frame_trace::EventKind::DrawPrep, false,
                                             cc_mw3_re::frame_trace::active_recorder(),
                                             kTraceDrawPrepHud, 0u);
  en.hud_update();
  en.hud_draw();
  if (Handle dv = globals().debug_view) en.vcall(dv, 0x04, {});
  else en.mech_draw_cockpit(en.field32(en.pilot(), 0x14));
}
// The static on the view target's HUD (0x0043cd20), its HUD asked twice.
void hud_static(Engine& en, Handle veh) {
  if (!veh) return;
  const Handle hud = veh == en.field32(en.player_view(), 0x64) ? en.pilot_hud(en.field32(veh, 0x684)) : 0;
  if (!hud) return;
  const Handle hud2 = veh == en.field32(en.player_view(), 0x64) ? en.pilot_hud(en.field32(veh, 0x684)) : 0;
  en.hud_static(hud2, en.frame_dt());
}
// The reticle's zoom window's 3D pass (+0x144c vt+0x28).
void zoom_pass(Engine& en, Handle veh) {
  if (!veh) return;
  en.hud_zoom_pass(en.pilot_hud(en.field32(veh, 0x684)), en.frame_dt());
}
void world_tick(Engine& en, bool in_draw) {
  cc_mw3_re::frame_trace::ScopedEvent tick_ev(
      cc_mw3_re::frame_trace::EventKind::Simulation, false,
      cc_mw3_re::frame_trace::active_recorder(), kTraceSimWorldTick,
      (en.replay_on() ? 1u : 0u) | (in_draw ? 2u : 0u));
  // Ours (#289): a 3D replay simulates nothing; only its camera runs.
  if (en.replay_on()) {
    en.camera_update();
    if (!en.replay_strict()) en.replay_camera();
    return;
  }
  en.sensors_update();
  en.missions_update(0x6098d0, en.frame_dt());
  en.pilot_update(en.pilot(), en.frame_dt());
  en.camera_update();
  en.spectator_camera();  // ours (#529): a watched arena match's camera, after the view's
  step_log_end_step();    // ours (#485): --step-log, the step's end
}
}  // namespace

// Mech3.exe 1.2 @ 0x00481290: the software path, one view.
bool CoreState::draw_software(Handle veh, bool flag) {
  Engine& en = e();
  const Handle render = en.render_rect();
  en.display_rect();
  const Handle window = en.window_rect();
  en.video_set_frame_mode(0);
  en.video_clear(window);
  const Handle a = en.video_back_buffer();
  const Handle b = en.display_depth();
  en.render_set_target(en.video_target(), render, b, a);
  if (flag) en.node_set_active(en.vehicle_node(veh), 0);
  const Handle scene = en.scene_begin();
  en.vcall(en.player_view(), 0x04, {});
  en.scene_draw(scene);
  if (veh) zoom_pass(en, veh);
  // Ours (#485): or pressed at a step's poll since the frame began, though
  // let go again by a later step of the same frame (three or more steps).
  if ((en.key_state(1) & 3) || en.key_pressed_this_frame(1)) {
    if (flag && veh) en.node_set_active(en.vehicle_node(veh), 1);
    return true;
  }
  if (world_tick_in_draw_) world_tick(en, true);
  en.weather_rect(0, render);
  en.video_lock();
  en.weather_tick(en.frame_dt());
  en.render_flush(window);
  en.render_finish();
  en.video_unlock();
  if (flag) {
    en.node_set_active(en.vehicle_node(veh), 1);
    draw_part(en, mech_part(en, veh, 0x394));
    draw_part(en, mech_part(en, veh, 0x398));
    draw_part(en, mech_torso(en, veh));
    en.scene_draw(scene);
  }
  en.view_camera_refresh(en.player_view());
  en.scene_end(scene);
  en.scene_set_scale(0, 1.0f);
  en.scene_present();
  en.scene_reset();
  en.vcall(en.field32(en.player_view(), 0x64), 0xe4, {zgame::bits(en.frame_dt())});
  en.video_lock();
  hud(en);
  hud_static(en, veh);
  en.video_unlock();
  return false;
}

// 0x004814e0's two sums (app_shadows.h).
float shadow_fade(float d2) {
  if (d2 >= 10000.0f) return 0.0f;  // x87 "below": NaN goes on
  if (!(d2 > 2500.0f)) return 1.0f;
  return (10000.0f - d2) * (1.0f / (10000.0f - 2500.0f));
}

uint8_t shadow_grey(float ambient, float diffuse, float dir_y, float fade) {
  float t;  // the ambient share
  if (!(ambient < 0.0f || ambient > 0.0f)) {
    t = 0.0f;
  } else {
    const float lit = ambient - dir_y * diffuse;  // direction y: below 0 from above
    t = !(lit < 0.0f || lit > 0.0f) ? ambient : ambient / lit;
  }
  int32_t grey = crt::msvc_ftol(255.5f - (1.0f - t) * fade * 255.0f);
  if (grey > 255) grey = 255;
  else if (grey < 0) grey = 0;
  return static_cast<uint8_t>(grey);
}

// Mech3.exe 1.2 @ 0x004814e0. For each object in the list at 0x0073655c: the
// player's mech, or one within 100 m of it, keeps a caster (mech +0xcc; 64x64
// for the player's, 32x32 others), redrawn every frame along the sun
// ([0x006098d4] +4, its light +0x84) onto the mech's ground. Its grey is the
// share of the light that is ambient where the clouds put it, faded to white
// from 50 to 100 m. Further away the caster is freed.
void update_shadows(Engine& en) {
  if (!en.model_global_light()) return;  // 0x00526a80, shadows on
  const Handle sun = en.peek32(0x6098d4);
  if (!sun || !en.field32(sun, 4)) return;
  const Handle light = en.field32(en.field32(sun, 4), 0x38);
  auto f = [&en](Handle a) { return zgame::from_bits(en.peek32(a)); };
  for (Handle it = en.peek32(0x73655c); it != en.peek32(0x736560); it += 4) {
    const Handle mech = en.vcall(en.peek32(it), 0x2c, {});
    const Handle pos = en.entity_position(mech);
    const Handle player = en.field32(en.pilot(), 0x14);
    float fade;
    if (player == en.vcall(mech, 0x50, {})) {
      fade = 1.0f;
    } else {
      // 0x0051dfa0: the squared distance, summed (x + y) + z.
      const Handle p = en.entity_position(en.field32(en.pilot(), 0x14));
      const float dx = f(p) - f(pos), dy = f(p + 4) - f(pos + 4), dz = f(p + 8) - f(pos + 8);
      const float xx = dx * dx, yy = dy * dy, zz = dz * dz;
      const float xy = xx + yy;
      fade = shadow_fade(xy + zz);
    }
    Handle caster = en.field32(mech, 0xcc);
    if (!(fade > 0.0f)) {
      if (caster) {
        en.shadow_release_texture(caster);
        en.shadow_delete(caster);
        en.set_field32(mech, 0xcc, 0);
      }
      continue;
    }
    if (!caster) {
      const Handle pl = en.field32(en.pilot(), 0x14);
      const int32_t size = en.vcall(mech, 0x50, {}) != pl ? 32 : 64;
      caster = en.shadow_new();
      en.set_field32(mech, 0xcc, caster);
      en.shadow_set_size(caster, size, size);
      en.shadow_set_node(caster, en.field32(mech, 4));
      en.shadow_enable(caster, 1);
    }
    const float clouds = en.clouds_at(f(pos), f(pos + 8));
    const uint8_t g = shadow_grey(f(light + 0xa0) * clouds, f(light + 0x9c) * clouds, f(light + 0x88), fade);
    en.shadow_set_color(caster, zvid::pack_bytes(g, g, g));
    // The ground: the mech's +0x50 object's +0x41c +0x13c, else its own height.
    const Handle owner = en.vcall(mech, 0x50, {});
    const float ground = owner ? f(en.field32(en.vcall(mech, 0x50, {}), 0x41c) + 0x13c) : f(pos + 4);
    en.shadow_set_position(caster, en.entity_position(mech));
    en.shadow_draw(caster, light + 0x84, ground);
    en.shadow_upload(caster);
  }
}

// Mech3.exe 1.2 @ 0x00481790: the Direct3D path.
bool CoreState::draw_hardware(Handle veh, bool flag) {
  Engine& en = e();
  const Handle render = en.render_rect();
  en.display_rect();
  const Handle window = en.window_rect();
  en.video_clear_b(window);
  en.update_shadows();
  const Handle a = en.video_back_buffer();
  const Handle b = en.display_depth();
  en.render_set_target(en.video_target(), render, b, a);
  en.scene_begin_3d();
  if (flag) en.node_set_active(en.vehicle_node(veh), 0);
  const Handle scene = en.scene_begin();
  en.vcall(en.player_view(), 0x04, {});
  if (veh) zoom_pass(en, veh);
  // Ours (#485): or pressed at a step's poll since the frame began, though
  // let go again by a later step of the same frame (three or more steps).
  if ((en.key_state(1) & 3) || en.key_pressed_this_frame(1)) {
    if (flag && veh) en.node_set_active(en.vehicle_node(veh), 1);
    en.end_gameplay_world();
    return true;
  }
  if (world_tick_in_draw_) world_tick(en, true);
  en.weather_rect(0, window);
  en.video_begin_3d();
  en.weather_tick(en.frame_dt());
  en.video_end_3d();
  en.video_begin_scene();
  en.video_draw_3d();
  en.video_end_scene();
  if (flag) {
    en.node_set_active(en.vehicle_node(veh), 1);
    const int32_t light = en.model_global_light();
    en.model_set_global_light(0);
    draw_part(en, mech_torso(en, veh));
    en.model_set_global_light(light);
    draw_part(en, mech_part(en, veh, 0x394));
    draw_part(en, mech_part(en, veh, 0x398));
  }
  en.view_camera_refresh(en.player_view());
  if (veh) {
    en.node_set_shadow(mech_torso(en, veh), 1);
    en.camera_draw_scene(en.field32(en.field32(en.player_view(), 0x4), 0x38), scene);
    en.node_set_shadow(mech_torso(en, veh), 0);
  }
  en.end_gameplay_world();
  en.vcall(en.field32(en.player_view(), 0x64), 0xe4, {zgame::bits(en.frame_dt())});
  en.video_begin_3d();
  hud(en);
  hud_static(en, veh);
  if (en.replay_on()) en.replay_draw();  // ours (#289): the replay's overlays and bar
  // FIX (A), playtest W44/W46: the quit box (the exe's update after the frame,
  // 0x00481e70) draws here, with the HUD's 2D, else nothing showed it.
  en.vcall(message_box_, 0x00, {zgame::bits(en.frame_dt())});
  en.video_end_3d();
  return false;
}

namespace {
// The view's window (zClass window data at [[view]+8]+8..+0x38) set to a
// rectangle, inlined twice in 0x00481a10: the size and origin go to the
// window node, the scale factors are kept when the rectangle changes.
void set_view_window(Engine& en, Handle rect) {
  const Handle data = en.field32(en.player_view(), 0x8);
  for (int i = 0; i < 4; ++i) {
    const uint32_t v = en.field32(rect, 4 * i);
    en.set_field32(data, 0x8 + 4 * i, v);
    en.set_field32(data, 0x18 + 4 * i, v);
  }
  const int32_t x0 = static_cast<int32_t>(en.field32(data, 0x8));
  const int32_t y0 = static_cast<int32_t>(en.field32(data, 0xc));
  const int32_t x1 = static_cast<int32_t>(en.field32(data, 0x10));
  const int32_t y1 = static_cast<int32_t>(en.field32(data, 0x14));
  const int32_t u0 = static_cast<int32_t>(en.field32(data, 0x18));
  const int32_t v0 = static_cast<int32_t>(en.field32(data, 0x1c));
  const int32_t u1 = static_cast<int32_t>(en.field32(data, 0x20));
  const int32_t v1 = static_cast<int32_t>(en.field32(data, 0x24));
  const bool changed = !(u1 == x1 && v1 == y1 && u0 == x0 && v0 == y0);
  en.set_field8(data, 0x28, changed ? 1 : 0);
  if (changed) {
    const float sx = static_cast<float>(x1 - x0) / static_cast<float>(u1 - u0);
    const float sy = static_cast<float>(y1 - y0) / static_cast<float>(v1 - v0);
    en.set_field32(data, 0x2c, zgame::bits(sx));
    en.set_field32(data, 0x30, zgame::bits(sy));
    en.set_field32(data, 0x34, zgame::bits(1.0f / sx));
    en.set_field32(data, 0x38, zgame::bits(1.0f / sy));
  }
  const Handle node = en.field32(data, 0x4);
  en.window_set_size(node, static_cast<int32_t>(en.field32(data, 0x10) - en.field32(data, 0x8)),
                     static_cast<int32_t>(en.field32(data, 0x14) - en.field32(data, 0xc)));
  en.window_set_origin(node, static_cast<int32_t>(en.field32(data, 0x8)),
                       static_cast<int32_t>(en.field32(data, 0xc)));
}
}  // namespace

// Mech3.exe 1.2 @ 0x00481a10: the doubled software path (VMode 3): the scene is
// drawn at the render size into the window, doubled, then the view's window is
// set back to the render size.
bool CoreState::draw_doubled(Handle veh, bool flag) {
  Engine& en = e();
  const Handle render = en.render_rect();
  const Handle display = en.display_rect();
  const Handle window = en.window_rect();
  en.video_set_frame_mode(0);
  en.video_clear(window);
  const Handle a = en.video_buffer_cd0();
  const Handle b = en.video_front_buffer();
  const Handle r = en.field32(en.player_view(), 0x8) + 0x8;
  en.render_set_target(en.video_buffer_ca0(), r, b, a);
  if (flag) en.node_set_active(en.vehicle_node(veh), 0);
  const Handle scene = en.scene_begin();
  en.vcall(en.player_view(), 0x04, {});
  en.scene_draw(scene);
  // Ours (#485): or pressed at a step's poll since the frame began, though
  // let go again by a later step of the same frame (three or more steps).
  if ((en.key_state(1) & 3) || en.key_pressed_this_frame(1)) {
    if (flag && veh) en.node_set_active(en.vehicle_node(veh), 1);
    return true;
  }
  if (flag) {
    en.node_set_active(en.vehicle_node(veh), 1);
    draw_part(en, mech_part(en, veh, 0x394));
    en.scene_draw(scene);
    draw_part(en, mech_part(en, veh, 0x398));
    en.scene_draw(scene);
    draw_part(en, mech_torso(en, veh));
    en.scene_draw(scene);
  }
  if (world_tick_in_draw_) world_tick(en, true);
  en.weather_rect(0, render);
  en.video_begin_3d();
  en.weather_tick(en.frame_dt());
  en.video_end_3d();
  en.video_double(render, display);
  en.video_lock();
  en.render_flush(window);
  en.view_camera_refresh(en.player_view());
  en.scene_set_scale_b(2.0f);
  en.scene_end(scene);
  set_view_window(en, window);
  en.window_apply(en.field32(en.field32(en.player_view(), 0x4), 0x38));
  en.scene_set_scale(0, 1.0f);
  en.scene_present();
  set_view_window(en, render);
  en.scene_reset();
  en.video_unlock();
  en.video_lock();
  if (veh) zoom_pass(en, veh);
  hud(en);
  en.video_unlock();
  en.vcall(en.field32(en.player_view(), 0x64), 0xe4, {zgame::bits(en.frame_dt())});
  return false;
}

// Mech3.exe 1.2 @ 0x00481fc0
void CoreState::leave() {
  if (auto* renderer = zvid::render3d()) renderer->reset_drawn_camera_history();
  photo_mode.teardown();  // Ours (#781): release borrowed sound before mission resources retire.
  Engine& en = e();
  en.clear_pending_in_game_vmode();
  en.mouse_set_accel(1.3f, 1.3f);
  en.set_screen_mode(en.menu_vmode());  // 5 (ours: the wide canvas with wide_menus)
  en.cd_stop();
  en.reader_close_archives(0);
  en.anim_stop(1);
  ztwod::weather_hold_tint_until_step(false);  // ours (#950): no held flash outlives the mission
  const Handle s = en.sound_listener();
  en.sound_stop_all(s);
  en.sound_release_all(s);
  en.sound_reset();
  renderer_ = kNone;
  if (message_box_) en.vcall(message_box_, 0x08, {1});
  message_box_ = 0;
  if (a().lock_system_keys()) {
    en.lock_system_keys(0);
    if (a().multiplayer()) a().lock_system_keys() = 0;
  }
  active_ = 0;
}

// Mech3.exe 1.2 @ 0x004810d0 (0x00480b20's, on the app; debug command 0xa3): the GameZ Interpreter console made
// on the script object, or the one up deleted; while up it is drawn instead of the cockpit (hud below).
void interp_console_toggle(Engine& en) {
  if (Handle dv = globals().debug_view) {
    en.vcall(dv, 0x00, {1});
    globals().debug_view = 0;
    return;
  }
  globals().debug_view = en.interp_console_new(globals().script);
}

// Mech3.exe 1.2 @ 0x00481250
void CoreState::suspend(uint32_t) {
  if (auto* renderer = zvid::render3d()) renderer->reset_drawn_camera_history();
  Engine& en = e();
  en.clear_pending_in_game_vmode();
  en.mouse_set_accel(1.3f, 1.3f);
  if (Handle dv = globals().debug_view) {
    en.vcall(dv, 0x00, {1});
    globals().debug_view = 0;
  }
}

// Mech3.exe 1.2 @ 0x00481170: 4 is back from the Mech Lab (the new loadout
// goes on the mech), 7 is the start of the mission.
void CoreState::resume(uint32_t arg) {
  Engine& en = e();
  restart_fixed_step(true);  // ours (#485): the pause's time is not caught up
  en.mouse_set_accel(en.mouse_accel_x(), en.mouse_accel_y());
  en.clear_gameplay_mode_oom();
  if (!en.set_gameplay_screen_mode(en.in_game_vmode(), /*mandatory_entry=*/true)) {
    photo_mode.teardown();
    if (en.mission_targets_unusable() || en.last_gameplay_mode_oom()) {
      const bool exit_noninteractive = en.recover_failed_gameplay_mode_entry();
      a().replace(a().state(exit_noninteractive ? 2 : 6), 0);
      return;
    }
    en.mission_cleanup(1);
    en.set_screen_mode(en.menu_vmode());
    a().replace(a().state(2), 0);
    return;
  }
  pick_renderer();
  if (arg == 4) {
    const Handle cfg = en.vcall(en.field32(en.pilot(), 0x6c), 0x34, {0});
    const uint32_t id = en.field32(cfg, 0x4);
    const Handle mech = en.field32(en.pilot(), 0x14);
    if (id != en.field32(en.field32(mech, 0x684), 0xc)) en.pilot_set_mech(en.pilot(), id);
    const Handle cfg2 = en.vcall(en.field32(en.pilot(), 0x6c), 0x34, {0});
    en.mech_apply_config(en.field32(en.pilot(), 0x14), en.field32(cfg2, 0x8));
  } else if (arg == 7) {
    en.input_reset();
    if (en.field8(en.pilot(), 0x59) == 0) {
      en.mech_set_mode_a(en.field32(en.pilot(), 0x14), 0);
      en.mech_set_mode_b(en.field32(en.pilot(), 0x14), 0);
    }
    if (en.peek8(0x60b56c) == 0) en.entities_sort();
    en.shadows_reset();
    en.ai_on();
  }
}

// ---------------------------------------------------------------------------
// Key list

// Mech3.exe 1.2 @ 0x00482570: builds once; the text layout is the 2D front end's.
bool KeyListState::enter() {
  if (list_ == 0) list_ = e().key_list_build();
  return true;
}

// Mech3.exe 1.2 @ 0x00482520
bool KeyListState::update() {
  Engine& en = e();
  en.input_poll(1);
  if (en.key_state(1) != 0) {
    en.input_clear();
    a().pop(0);
  }
  return false;
}

// Mech3.exe 1.2 @ 0x00482550
void KeyListState::leave() {
  if (list_) e().vcall(list_, 0x00, {3});
  list_ = 0;
}

// ---------------------------------------------------------------------------
// Shell (the menus' base)

// Mech3.exe 1.2 @ 0x0048ebf0
bool ShellState::enter() {
  Engine& en = e();
  cursor_ = en.video_show_cursor(0);
  en.twod_set_cursor(0);
  en.input_reset();
  refresh_target();
  en.input_capture();
  if (screen_) {
    en.vcall(screen_, 0x04, {1});
    en.screen_refresh(screen_);
  }
  return true;
}

// Mech3.exe 1.2 @ 0x0048ed30: Escape goes to the state's +0x28.
bool ShellState::update() {
  Engine& en = e();
  en.input_poll(0);
  if (!a().fullscreen() && (a().input_mode_ & 0xc) == 8) {
    int32_t x = 0, y = 0;
    en.cursor_pos(&x, &y);
    en.mouse_set_pos(x, y);
  }
  en.sound_update(0, 0);
  if (en.key_state(1) == 1) escape();
  en.video_lock();
  if (screen_) en.vcall(screen_, 0x00, {zgame::bits(en.frame_dt())});
  en.video_unlock();
  en.video_flip(0, 0, 1, 1);
  return false;
}

// Mech3.exe 1.2 @ 0x0048ec40
void ShellState::leave() {
  Engine& en = e();
  en.video_lock();
  if (screen_) {
    en.vcall(screen_, 0x04, {0});
    en.screen_hide(screen_);
  }
  en.video_unlock();
  en.video_show_cursor(cursor_);
  en.twod_set_cursor(cursor_);
  en.input_clear();
  en.input_release();
}

// Mech3.exe 1.2 @ 0x0048ec80
void ShellState::suspend(uint32_t arg) {
  Engine& en = e();
  if (screen_ == 0 || arg == 0) return;
  en.video_lock();
  en.vcall(screen_, 0x04, {0});
  en.screen_hide(screen_);
  en.video_unlock();
  en.video_flip(0, 0, 1, 1);
}

// Mech3.exe 1.2 @ 0x0048ecc0: redraws the screen once with its +0x18 flag set.
void ShellState::resume(uint32_t arg) {
  Engine& en = e();
  refresh_target();
  if (screen_ == 0 || arg != 1) return;
  const uint8_t old = static_cast<uint8_t>(en.vcall(screen_, 0x18, {1}));
  en.video_lock();
  en.vcall(screen_, 0x04, {1});
  en.screen_refresh(screen_);
  en.vcall(screen_, 0x00, {0});
  en.video_unlock();
  en.vcall(screen_, 0x18, {old});
  en.video_flip(0, 0, 1, 1);
}

// Mech3.exe 1.2 @ 0x0048ee00: the screen deleted (its +0x08(1)).
void ShellState::clear_screen() {
  if (screen_) e().vcall(screen_, 0x08, {1});
  screen_ = 0;
}

// Mech3.exe 1.2 @ 0x0048edc0
void ShellState::refresh_target() {
  Engine& en = e();
  en.video_show_cursor(0);
  en.twod_set_cursor(0);
  target_menu(en);
}

// ---------------------------------------------------------------------------
// Main menu

namespace {
// The main menu screen's buttons (fields of the 0x00486260 screen, each pressed
// through its vtable +0x30; mech3/mainmenu).
enum MainButton : uint32_t {
  kButtonInstantAction = 0x111ec, kButtonCampaign = 0x11494, kButtonMulti = 0x1173c, kButtonTraining = 0x119e4,
  kButtonOptions = 0x11c8c, kButtonCredits = 0x11f34, kButtonQuit = 0x121dc,
};
// The menu objects the main menu makes (0x00609858..0x00609878): their
// globals and constructors, in the order made (the Action, Campaign, Training,
// Multiplayer states among them, gametypes.md).
const struct {
  uint32_t global, ctor;
} kMenus[] = {{0x60985c, 0x48a6c0}, {0x609858, 0x488910}, {0x609864, 0x48aef0},
              {0x609874, 0x48b120}, {0x609868, 0x438be0}, {0x60986c, 0x43a640},
              {0x609870, 0x42d9d0}, {0x609860, 0x49c900}, {0x609878, 0x4295e0}};
void delete_object(Engine& en, uint32_t global) {
  if (Handle o = en.peek32(global)) en.vcall(o, 0x00, {1});
}
}  // namespace

// Mech3.exe 1.2 @ 0x00486990: the screen, the nine menu objects, then the launch
// flags press a button at once.
bool MainState::enter() {
  Engine& en = e();
  if (en.take_menu_reshape()) en.set_screen_mode(en.menu_vmode());  // ours: a mode picked in the menus (menu_mode_picked)
  ShellState::enter();
  screen_ = en.construct(0x486260, {addr()});  // new(0x12c1c)
  en.screen_refresh(screen_);
  for (const auto& m : kMenus) en.poke32(m.global, en.construct(m.ctor, {}));
  if (options_upgrades_page()) options_upgrades_state() = en.construct(kUpgradesStateCtor, {});  // ours
  if (mods_menu_page()) mods_menu_state() = en.construct(kModsStateCtor, {});  // ours
  en.twod_reset(en.peek32(0x609854));
  reset_idle();
  // Ours (upgrades/game_boxes.h, W16): the original's own message boxes in the game's box from here on (the
  // engine clears it at its end), and the first start's notes, once, in it.
  game_box() = [&en](const std::string& text, const std::string& caption, uint32_t style) {
    return static_cast<int32_t>(en.message_box_words(static_cast<int32_t>(style & 0xf), caption, text));
  };
  if (!first_start_notes().empty()) {
    const std::string notes = first_start_notes();
    first_start_notes().clear();
    en.message_box_words(0, "First start", notes);
  }
  Mech3App& ap = a();
  if (launcher_run().open_campaign) {
    launcher_run().open_campaign = false;
    // NEW CAMPAIGN opens this same pilot/campaign screen on a plain main menu.
    en.push_state(en.peek32(menu_global(MainMenuButton::kNewCampaign)), 0);
  }
  const bool back_to_multi = ap.multiplayer() || en.network_lobby_active();
  if (back_to_multi) en.vcall(screen_ + kButtonMulti, 0x30, {});
  entry_run().opened = back_to_multi && entry_run().screen == EntryRun::kMultiplayer;  // ours (upgrades/mods/entry_run.h)
  // Ours (upgrades/mods/ia_mods.h): the pilot a start into Instant Action or multiplayer was given, picked now
  // the pilots are loaded.
  if (!ia_start_pilot().empty()) {
    const bool mp = mp_open_once() || entry_run().screen == EntryRun::kMultiplayer;
    const char* whose = mp ? "multiplayer" : "Instant Action";
    Pilot* p = find_pilot(ia_start_pilot().c_str());
    std::string why;
    if (!p && entry_is_main_pilot(ia_start_pilot())) p = entry_bring_pilot(ia_start_pilot(), &why);  // the main menu's, brought across
    if (!why.empty()) std::printf("mw3: %s's pilot %s could not be brought: %s\n", whose, ia_start_pilot().c_str(), why.c_str());
    std::printf("mw3: %s's pilot %s: %s\n", whose, ia_start_pilot().c_str(), p ? "picked" : "not there, the pilot screen");
    ia_start_pilot().clear();
    if (p) current_pilot() = p;
    if (p && mp) mp_pilot_once() = true;
    else if (p) ap.set_reopen_instant_action(1, 1);
  }
  // Ours (upgrades/mods/ia_mods.h): a plain start on the multiplayer screen (ALL OFF inside its entry).
  if (mp_open_once() && !back_to_multi) en.vcall(screen_ + kButtonMulti, 0x30, {});
  mp_open_once() = false;
  if (ap.reopen_instant_action()) {
    entry_run().opened = entry_run().screen == EntryRun::kInstantAction;
    en.vcall(screen_ + kButtonInstantAction, 0x30, {});
    ap.set_reopen_instant_action(0, ap.instant_action_arg());
  } else if (ap.reopen_training()) {
    ap.set_reopen_training(0);
    en.vcall(screen_ + kButtonTraining, 0x30, {});
  } else if (ap.reopen_credits()) {
    ap.reopen_credits() = 0;
    en.vcall(screen_ + kButtonCredits, 0x30, {});
  }
  // Ours: a mission entered by MODS's EDIT is over however it ended; MODS
  // again when the editor's exit asked for it.
  mods_edit_end();
  if (mods_menu_reopen()) {
    mods_menu_reopen() = false;
    // Inside an entry opened for the editor (entry_run.h, kEdit) MODS is not shown: the update leaves the entry.
    if (const Handle m = entry_run().screen == EntryRun::kEdit ? 0 : mods_menu_state()) en.push_state(m, 0);
  }
  return true;
}

// Mech3.exe 1.2 @ 0x00486d40: 60 idle seconds push the attract movie; the
// hotkeys press the screen's buttons.
bool MainState::update() {
  Engine& en = e();
  // Ours (upgrades/mods/entry_run.h): inside a MODS entry the main menu only
  // opens the entry's screen, and that screen's BACK (the menu on top again)
  // leaves; the entry's pilots stay up, the main menu's are never loaded.
  if (EntryRun& run = entry_run(); run.screen == EntryRun::kTest || run.screen == EntryRun::kEdit) {
    // TEST through an entry: the mission at once; then (the main menu up again: mods_edit's reopen flag
    // has opened MODS in its test mode from enter) MODS's BACK leaves.
    const bool r = ShellState::update();
    if (run.left) return r;
    if (!run.started) {
      run.started = true;
      std::string why = "the mission cannot be started here";
      const ModsEditStart& start = run.screen == EntryRun::kEdit ? mods_menu_edit_start() : mods_menu_test_start();
      if (!start || !start(run.mod, run.world, run.number, &why)) {
        run.said = run.world + " mission " + std::to_string(run.number) + " cannot be played: " + why;
        std::printf("mw3: entry %s: %s\n", run.id.c_str(), run.said.c_str());
        if (const Handle m = run.screen == EntryRun::kTest ? mods_menu_state() : 0) en.push_state(m, 0);  // the test screen, saying so
        else run.left = true, run.leave ? run.leave() : void();
      }
    } else {
      run.left = true;
      if (run.leave) run.leave();
    }
    return r;
  }
  if (EntryRun& run = entry_run(); run.screen != EntryRun::kNone) {
    const bool r = ShellState::update();
    if (run.left) return r;
    std::string why;
    if (!run.opened && run.screen == EntryRun::kPlay && !run.campaign.empty()) {
      const ModCampaign* found = nullptr;
      for (const ModCampaign& c : mod_campaigns())
        if (c.mod == run.campaign_mod && c.id == run.campaign) found = &c;
      why = "its campaign is not among the mounted mods'";
      if (found && campaign_enter(*found, &why, run.id)) why.clear();
      if (!why.empty()) std::printf("mw3: entry %s cannot be played: %s\n", run.id.c_str(), why.c_str());
    }
    if (run.opened || !why.empty()) {
      run.left = true;
      if (run.leave) run.leave();
    } else {
      run.opened = true;
      if (run.screen == EntryRun::kInstantAction) en.vcall(screen_ + kButtonInstantAction, 0x30, {});
      else if (run.screen == EntryRun::kMultiplayer) en.vcall(screen_ + kButtonMulti, 0x30, {});
      else en.push_state(en.peek32(menu_global(MainMenuButton::kNewCampaign)), 0);
    }
    return r;
  }
  // Ours: the main menu up again lets a custom campaign's pilots go (MODS's
  // ENTER). Not on a resume: the Campaign State's pop on its way to the
  // mission and ENTER's pop of MODS resume it in the same batch as the next
  // command, so it never updates between.
  if (entered_campaign()) campaign_leave();
  const bool r = ShellState::update();
  idle_ = idle_ - en.frame_dt();
  const Handle s = screen_;
  if (!(idle_ > 0.0f)) {
    a().push(a().state(0), 0);
    reset_idle();
  }
  static const struct {
    int32_t key;
    uint32_t button;
  } kKeys[] = {{0x18, kButtonOptions}, {0x2e, kButtonCampaign}, {0x32, kButtonMulti}, {0x17, kButtonInstantAction},
               {0x14, kButtonTraining}, {0x10, kButtonQuit}, {0x13, kButtonCredits}};
  for (const auto& k : kKeys) {
    if (en.key_state(k.key) & 1) {
      en.vcall(s + k.button, 0x30, {});
      return r;
    }
  }
  return r;
}

// Mech3.exe 1.2 @ 0x00486c50
void MainState::leave() {
  Engine& en = e();
  ShellState::leave();
  en.shell_clear(addr());
  for (const auto& m : kMenus) {
    delete_object(en, m.global);
    en.poke32(m.global, 0);
  }
  if (const Handle u = options_upgrades_state()) en.vcall(u, 0x00, {1}), options_upgrades_state() = 0;  // ours
  if (const Handle m = mods_menu_state()) en.vcall(m, 0x00, {1}), mods_menu_state() = 0;  // ours
  if (const Handle m = ia_mods_state()) en.vcall(m, 0x00, {1}), ia_mods_state() = 0;  // ours
  if (const Handle m = mp_mods_state()) en.vcall(m, 0x00, {1}), mp_mods_state() = 0;  // ours
  if (save_pilots_) en.pilot_delete("mechlab");
}

// Mech3.exe 1.2 @ 0x0048e400
void MainState::suspend(uint32_t arg) {
  reset_idle();
  ShellState::suspend(arg);
}

// Mech3.exe 1.2 @ 0x00486e80: back from a game (4 or 5) the pilots are saved.
void MainState::resume(uint32_t arg) {
  Engine& en = e();
  if (arg >= 4 && arg <= 5) en.pilot_delete("mechlab");
  if (screen_) en.screen_refresh(screen_);
  reset_idle();
  ShellState::resume(arg);
}

// Mech3.exe 1.2 @ 0x00486ec0
void MainState::escape() { a().confirm_quit(); }

// ---------------------------------------------------------------------------
// Pause

// Mech3.exe 1.2 @ 0x00493040: a short busy wait (a stack object made by
// 0x00599f70(4, 1)) before the pause screen.
bool PauseState::enter() {
  Engine& en = e();
  ShellState::enter();
  cursor_ = en.video_show_cursor(0);
  en.twod_set_cursor(0);
  en.wait_new(4, 1);
  en.wait_start();
  while (en.wait_poll() & 0xff) {
  }
  en.wait_end();
  screen_ = en.construct(0x492750, {addr()});  // new(0x11b20)
  return true;
}

// Mech3.exe 1.2 @ 0x004931e0: also the three option menus the main menu made.
void PauseState::leave() {
  Engine& en = e();
  en.clear_pending_in_game_vmode();
  ShellState::leave();
  if (screen_) en.vcall(screen_, 0x08, {1});
  delete_object(en, 0x609868);
  delete_object(en, 0x60986c);
  delete_object(en, 0x609870);
  if (const Handle u = options_upgrades_state()) en.vcall(u, 0x00, {1}), options_upgrades_state() = 0;  // ours
  screen_ = 0;
  en.poke32(0x609868, 0);
  en.poke32(0x60986c, 0);
  en.poke32(0x609870, 0);
}

// Mech3.exe 1.2 @ 0x00493250: Escape returns to the mission (resume arg 6). FIX (bug): the exe leaves the
// sounds the pause stopped and zSound's groups it took held for good (only RESUME gives them back); here Escape
// gives them back as RESUME does (Pirate's Moon's Escape is its RESUME, 0x00496650). docs/fixes.md.
void PauseState::escape() {
  if (zfix::options().fixed) e().pause_restore_sounds(screen_);
  a().pop(6);
}

// FIX (B), playtest W36: back from the options (which switch to the menus'
// mode 5, 0x00438c90), the pause shows over the mission again in its mode,
// not the menus' 640x480 until the mission resumes (the exe's modes were all
// 4:3, the jump unseen).
void PauseState::resume(uint32_t arg) {
  if (zfix::options().any_resolution) e().resume_pause_screen_mode();
  ShellState::resume(arg);
}

// ---------------------------------------------------------------------------
// Load (the briefing)

// Mech3.exe 1.2 @ 0x004091e0: in a campaign, a briefing movie object when the
// mission has one (0x0040a820).
bool LoadState::enter() {
  Engine& en = e();
  en.load_state_enter();
  ShellState::enter();
  build_ = 1;
  const Handle game = en.pilot_game(en.pilot());
  if (en.vcall(game, 0x2c, {}) == 1) movie_ = en.briefing_has_movie() ? en.movie_new() : 0;
  return true;
}

// Mech3.exe 1.2 @ 0x00409440 (briefing.cpp, built without optimisation): the
// movie first (started on the first pass, polled after), then the briefing
// screen is built once, then the menu runs.
bool LoadState::update() {
  Engine& en = e();
  if (movie_) {
    if (build_) {
      en.briefing_play_movie(addr());
      build_ = 0;
    } else {
      en.input_poll(0);
      build_ = en.movie_playing(movie_) ? 0 : 1;
      if (build_) {
        en.movie_stop(movie_, 0);
        if (movie_) en.movie_delete(movie_);
        movie_ = 0;
      }
    }
    return false;
  }
  if (!build_) return ShellState::update();
  const Handle game = en.pilot_game(en.pilot());
  const int32_t type = static_cast<int32_t>(en.vcall(game, 0x2c, {}));
  const uint32_t campaign = en.pilot_campaign_number(en.pilot());
  const char* dir = en.mission_dir(campaign);
  const int32_t mission = static_cast<int32_t>(en.vcall(game, 0x4c, {}));
  en.sound_load(en.app_window(), "sounds.zrd", 0x4e6b00, 0);
  char path[256];
  en.format("zbd;zbd\\%s", {dir}, path, sizeof path);
  en.geometry_init(path);
  en.missions_reset(0x6098d0);
  char name[256];
  static const char* const kNames[] = {"brief_%s%d", "brief_ia%s%d", "brief_mp%s%d", "brief_%s%d"};
  if (const char* b = en.campaign_briefing()) std::snprintf(name, sizeof name, "%s", b);  // ours
  else if (type >= 1 && type <= 4) en.format(kNames[type - 1], {dir, mission}, name, sizeof name);
  else en.format("default", {}, name, sizeof name);
  en.sounds_nop(en.app_sounds(), 0);  // an empty function, called with a stray argument
  if (en.app_flag_1c3() == 0) en.voice_start(name);
  en.sounds_load(en.app_sounds(), "briefing sounds", 1);
  screen_ = en.construct(0x405230, {name});  // new(0x12e6c)
  en.poke32(0x5f4c80, screen_);
  en.sounds_load(en.app_sounds(), "briefing menu", 1);
  en.briefing_init(screen_);
  en.screen_refresh(screen_);
  en.briefing_script_start(screen_);
  en.missions_start(0x6098d0);
  en.briefing_start(screen_);
  build_ = 0;
  return false;
}

// Mech3.exe 1.2 @ 0x004093e0
void LoadState::leave() {
  Engine& en = e();
  ShellState::leave();
  if (Handle s = en.peek32(0x5f4c80)) en.vcall(s, 0x08, {1});
  en.poke32(0x5f4c80, 0);
  screen_ = 0;
}

// Mech3.exe 1.2 @ 0x004092c0 / 0x004092e0: back from the Mech Lab (4) the
// briefing's loadout is refreshed.
void LoadState::suspend(uint32_t arg) { ShellState::suspend(arg); }
void LoadState::resume(uint32_t arg) {
  Engine& en = e();
  if (arg == 4) {
    en.briefing_refresh(en.peek32(0x5f4c80));
    en.briefing_show(en.peek32(0x5f4c80), 1);
  }
  ShellState::resume(1);
}

// ---------------------------------------------------------------------------
// Win (the debriefing)

namespace {
// Ours (#1020): the outcome of the mission's secondary objectives, read the
// way the debriefing's results reads them (which 1, the shown ones only)
// while they are still loaded (the debriefing reads them on this same
// screen, after this enter): none shown, all shown done, or not all done.
SecondaryOutcome secondary_outcome(Engine& en) {
  int32_t shown = 0, done = 0;
  for (const Engine::Objective& o : en.debrief_objectives(1))
    if (o.shown && en.objective_text(o.obj)) {  // one without a text is not on the screen either
      ++shown;
      if (o.done) ++done;
    }
  if (!shown) return SecondaryOutcome::kNone;
  return done == shown ? SecondaryOutcome::kAllDone : SecondaryOutcome::kNotAllDone;
}
}  // namespace

// Mech3.exe 1.2 @ 0x0047ac20. A campaign mission counts only when nothing marked
// it failed ([0x00609926]) and no cheat was used (protection.md): then the
// results are kept and the pilot's campaign record is updated; operation 4
// mission 6 won ends the campaign. Otherwise 0x0047ae10(1, 1) drops them.
bool WinState::enter() {
  Engine& en = e();
  const int32_t campaign = static_cast<int32_t>(en.vcall(en.field32(en.pilot(), 0x6c), 0x48, {}));
  const int32_t mission = static_cast<int32_t>(en.vcall(en.field32(en.pilot(), 0x6c), 0x4c, {}));
  // [0x00609994] and [0x00609926] are the missions' +0xc4 (cheats) and +0x56
  // (aborting), read from the ported Missions (peek8 is not them).
  const bool clean = !en.mission_cheated();
  const bool lost = en.mission_failed();
  campaign_won_ = 0;
  cursor_ = en.video_show_cursor(0) != 0 ? 1 : 0;
  en.twod_set_cursor(0);
  const int32_t type = static_cast<int32_t>(en.vcall(en.field32(en.pilot(), 0x6c), 0x2c, {}));
  if (type == 1) {
    if (!lost && clean) {
      // Ours (#1020): the win's secondary-objective outcome, read once here
      // while the mission's objectives are still loaded (the debriefing's
      // results reads them on this same screen, after this) and handed to the
      // campaign before campaign_ends_at is asked, so last() and advance()
      // give the same answer for the one win.
      en.campaign_win_outcome(secondary_outcome(en));
      campaign_won_ = en.campaign_ends_at(campaign, mission) ? 1 : 0;  // Op 4 Mission 6 (ours: a hook)
    } else en.mission_results(1, 1);
  }
  screen_ = en.construct(0x47b430, {addr(), campaign, mission, addr() + 0x10});  // new(0x13bf4)
  if (!lost && clean && type == 1) {
    en.mission_results(0, (campaign == 4 && mission == 4) ? 0 : 1);
    const int32_t n = static_cast<int32_t>(en.vcall(en.field32(en.pilot(), 0x6c), 0x38, {}));
    en.pilot_record_mission(en.pilot(), 1);
    en.win_keep_scores(screen_, n);
    if (a().no_voices() == 0) {
      en.format("c%dm%dwin", {campaign, mission}, voice_, sizeof voice_);
      en.voice_start(voice_);
      en.debrief_voice_play(addr());
    }
  }
  ShellState::enter();
  return true;
}

// Mech3.exe 1.2 @ 0x0047aed0
bool WinState::update() {
  Engine& en = e();
  if (movie_ == 0) return ShellState::update();
  if (en.movie_playing(movie_)) return false;
  en.movie_stop(movie_, 0);
  if (movie_) en.movie_delete(movie_);
  movie_ = 0;
  return false;
}

// Mech3.exe 1.2 @ 0x0047af20
void WinState::leave() {
  Engine& en = e();
  en.video_show_cursor(cursor_);
  en.twod_set_cursor(cursor_);
  if (en.field32(addr(), 0x1c)) {
    en.voice_stop(en.field32(addr(), 0x1c));
    en.voice_release(voice_);
    en.set_field32(addr(), 0x1c, 0);
  }
  campaign_won_ = 0;
  en.shell_clear(addr());
  ShellState::leave();
}

// ---------------------------------------------------------------------------
// Salvage

// Mech3.exe 1.2 @ 0x0047d310
bool SalvageState::enter() {
  screen_ = e().construct(0x47d3b0, {addr()});  // new(0x166a8)
  return ShellState::enter();
}

// Mech3.exe 1.2 @ 0x0047d390
void SalvageState::leave() {
  ShellState::leave();
  if (screen_) e().vcall(screen_, 0x08, {1});
  screen_ = 0;
}

// ---------------------------------------------------------------------------
// The fade state (docs/game-loop.md, The fade state)

// Mech3.exe 1.2 @ 0x0048eea0
void fade_push(zgame::State* next, uint32_t arg, int32_t direction, int32_t buffer, float seconds,
               uint8_t r, uint8_t g, uint8_t b) {
  FadeState& f = states().fade;
  f.buffer_ = buffer;
  f.mode_ = FadeState::kPush;
  f.arg_ = arg;
  f.next_ = next;
  f.setup(direction, seconds, r, g, b);
  app().push(&f, 0);
}

// Mech3.exe 1.2 @ 0x0048ef00
void fade_replace(zgame::State* next, uint32_t arg, int32_t direction, int32_t buffer, float seconds,
                  uint8_t r, uint8_t g, uint8_t b) {
  FadeState& f = states().fade;
  f.buffer_ = buffer;
  f.mode_ = FadeState::kReplace;
  f.arg_ = arg;
  f.next_ = next;
  f.setup(direction, seconds, r, g, b);
  app().replace(&f, 0);
}

// Mech3.exe 1.2 @ 0x0048f060
void FadeState::setup(int32_t direction, float seconds, uint8_t r, uint8_t g, uint8_t b) {
  direction_ = direction;
  colour_ = zvid::pack_bytes(r, g, b);
  seconds_ = seconds;
  t_ = 0.0f;
  one_ = 1.0f;
  rate_ = 1.0f / seconds;
}

// Mech3.exe 1.2 @ 0x0048ef60: the still is taken as the fade is queued.
void FadeState::on_queued() { image_ = e().video_grab(buffer_); }

// Mech3.exe 1.2 @ 0x0048ef70
bool FadeState::enter() {
  Engine& en = e();
  cursor_ = en.video_show_cursor(0);
  en.twod_set_cursor(0);
  return true;
}

// Mech3.exe 1.2 @ 0x0048ef90
bool FadeState::update() {
  if (step(e().frame_dt())) return false;
  switch (mode_) {
    case kPush:
      a().pop(arg_);
      if (next_) a().push(next_, arg_);
      break;
    case kPopTwice:
      a().pop(0);
      a().pop(arg_);
      break;
    case kReplace:
      if (next_) a().replace(next_, 0);
      else a().pop(arg_);
      break;
    default: break;
  }
  return false;
}

// Mech3.exe 1.2 @ 0x0048f030: the cursor's old state goes to both calls.
void FadeState::leave() {
  Engine& en = e();
  en.video_show_cursor(cursor_);
  en.twod_set_cursor(cursor_);
  en.image_free(image_);
  image_ = 0;
}

// Mech3.exe 1.2 @ 0x0048f0b0: the still, then the colour over it at the
// fade's alpha. Time-based (the frame's dt), so no per-frame scaling. With no
// still it ends at once.
bool FadeState::step(float dt) {
  if (!image_) return false;
  cc_mw3_re::frame_trace::ScopedEvent fade_ev(cc_mw3_re::frame_trace::EventKind::Frame, false,
                                              cc_mw3_re::frame_trace::active_recorder(),
                                              kTraceFrameTransition, 0u);
  Engine& en = e();
  bool going = true;
  float alpha = t_ = rate_ * dt + t_;
  if (direction_ == -1) {
    alpha = 1.0f - alpha;
    if (!(alpha > 0.0f)) {  // x87 "not above": NaN ends it too
      alpha = 0.0f;
      going = false;
    }
  } else if (alpha > 1.0f) {
    alpha = 1.0f;
    going = false;
  }
  if (en.video_mode() != 0) en.video_begin_3d();
  else en.video_lock();
  en.image_draw(image_, 0, 0, 0, 0);
  if (en.video_mode() != 0) en.video_end_3d();
  en.screen_tint(colour_, 0, alpha);
  if (en.video_mode() != 0) {
    en.video_begin_scene();
    en.video_draw_3d();
    en.video_end_scene();
    en.video_flip(0, 0, 0, 0);
  } else {
    en.render_finish();
    en.video_unlock();
    en.video_flip(0, 0, 1, 1);
  }
  return going;
}

}  // namespace mech3
