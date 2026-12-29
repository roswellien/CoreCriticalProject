# Fixed simulation step (#485)

MechWarrior 3's simulation was tuned for about 30 frames a second: damping
tables, suspension, collision responses, gait blends and timers all assume a
frame of about 1/30 s. Run with shorter frames, many of them drift (#520: the
Harassers in Operation 2 Mission 1 ride nose-down and stall at 144 fps). So the
mission frame runs its simulation in fixed steps of exactly 1/30 s and draws
once per real frame, blending what it draws between the last two steps.

## What runs where

Each drawn mission frame (`CoreState::frame`, Mech3.exe 1.2 @ 0x00481e70) runs
zero or more steps, then draws once.

**Per step** (the frame time reads 1/30 s): the input poll and the command
callbacks it fires; the action lists (`lists_update`: the player, mechs,
vehicles, turrets, sequences, effect animations, mission objects);
`world_tick` (sensors, missions, the pilot, the camera, an arena spectator's
camera); the cameras' part of the draw (below); the viewed mech's missile
lock and its arms aimed at the reticle's point (`hud_step`); the clock copies
`sync_frame_step` makes for the mech, weapon and hit modules; and the step log.

The HUD's frame (`hud_update`, 0x0040fac0) holds two pieces of simulation.
It runs the missile lock (`HudReticle::aim_state` and its 0.6 s wait), which
decides whether the weapons fire locked, and it ends by pointing the player's
arms at the reticle's aim point (`hud_handoff`, 0x0041cd40), which the mech
update picks each step (`player_frame`). The original ran it in each frame's
draw, so once a step at its 30 fps. Left in the drawn frame, the aim matched at
30 fps and up (a draw always falls between two steps) but not below: a frame
of two steps ran the second with the arms still on the point before, and in
c2m1 a shot hit 0.1 mm apart at step 1316 at 50 and 100 ms frames. The lock's
wait counted drawn frames' time, so a lock could come a step apart between
frame rates. So with the fixed step both run once a step, after
`prepare_cameras`, in the original's order (`hud_step`: `Hud::lock_step`, then
the aim), and the drawn frame's HUD update leaves them out (`hud_in_steps`).
The zoom window's light, which read the reticle's state right after the lock's
aim state set it, reads it as the last step's aim state left it
(`state_seen`). The zoom window's scale (it grows at 4.8 a second opening and
shrinks at 7 closing, `HudZoomWindow::grow`), which the reticle sizes the
window from in each step (`follow`) and TARGET projects through, also moves
once a step there, between the aim state and the lock timer as in the exe's
reticle update. The window is drawn between steps at the blend of its last two
step sizes (below), so it opens and closes smoothly at any frame rate. The rest of the
HUD's frame stays in the drawn frame: its 2D parts draw themselves as they
update (the radar's blips are blitted in `HudRadar::update`). Whether the
reticle is over the target reads TARGET's bracket and lead circle, which
`HudTarget::track` places: in the HUD's data update, which the camera update in
`world_tick` runs (`GameEngine::camera_update`), so once a step, from the exact
view, on the step's time and the simulation's random numbers, just before the
step's aim state, as in the exe's frame. With the zoom window open it projects
through the zoom window's camera as the previous step's `prepare_cameras`
placed it (below): the same player camera pose the exe's zoom pass used, but a
reticle point one step older, since the exe's software and hardware paths ran
the zoom pass after the frame's lists and before `world_tick`. So through the
zoom window, at the window's very edge, the lock can differ from the exe's by
one step of reticle motion (alike at every frame rate). Those places are the
lock's; a frame drawn between steps draws the bracket, the lead circle and the
edge arrow at its own (below, #1156).

The pocket commander's pick request (`PocketControls` +0x184) is set by the
panel's buttons and read by `pocket_frame` in the step; the original cleared it
in the drawn frame after its one pass (`pocket_draw`). With the fixed step each
pass clears it itself, so a frame of two steps doesn't skip the second's
picking. The mission's first frame (`start_mission`'s dummy frame) runs on one
step's time and moves the clock's totals on by that step, not by its measured
30 ms sleep, so the steps' clock starts a whole step after the one before it.

A 3D replay (`--replay3d`) runs as before #485, one pass of the lists a drawn
frame with the replay's hooks around it: it simulates nothing (every mech is
posed from the log's time), and its clock, its stop and its benchmark go by
the drawn frame (`replay_hooks.h`).

**Per drawn frame** (the frame time reads the real frame): shadows, the scene
draw, weather, sound, the HUD and the message box, model effects drawn with the
scene (smoke puffs), and the frame's timing in `mw3_main.cpp`.

The animations' screen tint (event 36, anim-run.md: the white flash of a
missile rack firing near the player, a missile or PPC hit) crosses the two.
The animation sets it in a step, and the original shows it for one update of
the weather layer, which runs in the drawn frame. At 144 fps only the first of
the five frames drawn per step had it, so the screen strobed at 30 Hz for the
flash's length (#950). With the fixed step the tint is held
(`ztwod::weather_hold_tint_until_step`): each frame drawn shows the last step's
tint, and each step's start hides it (`weather_tint_step_begin`) before the
animations run, so a flash lasts as many steps as at the original's 30 fps.
The tint's alpha moves once a step, as it did at 30 fps; it is not blended.
Every full-screen flash in a mission goes through this one tint: the missile
racks' and missile hits', the PPC hit's white to blue and NARC's orange pulses.
Event 37, the screen wave, is the 2D layer's too but is not ported yet; when it
is, it needs the same hold. Beams, muzzle and impact flashes are nodes switched
on in a step and drawn until a step switches them off, and HUD static and
blinking HUD parts are timed by each frame's dt, so none of them depend on how
many frames fall between two steps.

Not in the mission frame and unchanged: menus, briefing, mech lab, editors,
debug views and the stand-alone replay viewer.

## Drawing between steps

At 144 fps about five frames are drawn per step. Without blending, everything
would move in 30 Hz jumps. `gamez/zclass/interp` keeps each object3d's local
transform (data +0x30) and, while valid, its cached world transform (+0x60)
after every step. Before a frame is drawn it writes each moved node's blend at
`alpha`, how far the frame is towards the next step: position and per-row scale
in a straight line, rotation by quaternion slerp. A node that moved more than
50 m in one step (spawned, placed, a camera cut) is drawn where it is. So is
a node shown again since the last step, with every node under it (#954): a
hidden node keeps the transform it was hidden with, and a weapon's beam keeps
its segment nodes between shots and only hides them, so each new shot was
drawn sweeping in from where that weapon's last shot ended, plainest in an
outside view. The nodes under it count too: the beam's FLYOUT model, what is
actually drawn, is a child of the segment node and is drawn from its own
cached world matrix.

Cameras are no object3d: the player's view places its camera in the world
each step (`PlayerView::place`, a position and three angles), so `interp`
records and blends cameras too, through their own setters, angles the short
way round; a turn past 90 degrees in a step is a cut, drawn where it is. Without
this the outside world moved in 30 Hz jumps at any frame rate while the
cockpit model in front of it was blended (#485's shot check: at 7 ms frames
the world changed only on every fifth frame). A camera given a whole matrix is
drawn as it is.

The draw also works out from each camera's place what the simulation reads
afterward: the camera's matrices and world position, the horizon moved to it,
and the zone list the weapons' casts and the turrets start from. From a blended
camera those would differ with the frame rate, so each draw puts every camera's
whole data, the horizon and the zone list back as it found them, and after
each step `prepare_cameras` runs that part of the draw's set-up
(`zcls::camera_prepare`, taken out of `render_world`) for the cameras the last
draw drew, from their exact places, as the original's draw after each of its
frames did. Below 30 fps, when a frame runs two steps, the step between them
gets it too. A return from the pause menu keeps the cameras the last mission
frame drew (`interp::clear(true)`); before the mission's first draw, when no
draw has named its cameras yet, it prepares the cameras on the engine's camera
list (list 8) that have a world and a window with area, which stands in for the
set a draw would draw.

The reticle's zoom window places its camera itself, during the draw (0x004436c0:
at the player camera, turned to the reticle point, in its zone), so it would
follow the drawn (blended) view, and the last camera prepared leaves its zone
list for the weapons' casts. So the steps place it: `interp::set_step_camera`
names that camera and its placer (`HudZoomWindow::place_camera_pose`), and
`prepare_cameras` places and prepares it in every step a draw would show the
window, whether or not the last draw drew it, just after the player view's
camera, where the draw's zoom pass draws it. The step that opens the window and
the steps after it then see the same camera at every frame rate (a draw between
two steps, or none). `interp` blends the zoom camera between its last two step
poses like any camera. While a frame is drawn between steps the window places it once
more, at the player camera as drawn and through the reticle as drawn
(`HudZoomWindow::place_drawn_camera`, #1156), so the picture follows the mouse
as the window's frame does; the exact pose is put back after the draw. While the
window is shut its camera keeps an old pose, so the first step that places it
again takes that pose for both ends of its record (a cut), and the first draw
after the window opens doesn't swing from the old one. A step that places a
different camera than the last step did (the view moved to another mech) is a
cut too. On the step that opens it, TARGET projects
through the camera as the window last left it, as the exe's first frame did
before its first zoom pass. The window's size is blended the same way
(`Hud::draw_begin` and `draw_end`, around the draw in `CoreState::frame`): its
rectangle is drawn at the blend of the sizes its last two steps set, which also
sizes its light, text and frame and the cut of TARGET's triangle at its edge,
then the step's own size is set again. Its place and the reticle's are blended
too (#860): the mouse moves the reticle once a step (`HudReticle::place`), so
drawn at the step's place the reticle and the window hopped at 30 Hz across a
world drawn at the frame rate. Both are drawn at the blend of their last two
step places and put back after the draw; a window reopened after a shut step
starts at its new place. The lock stays once a step. Other cameras a draw moves (the
debug and arena cameras, the HUD's MFD views, which draw one model, not the
world) keep their new place, as before; none of them is prepared for the steps.

What the HUD marks in the world is drawn at the frame rate too (#1156). Each
step, `HudTarget::track` places the bracket, the lead circle and the edge arrow
for the lock, and keeps the world points it used (`HudTarget::MarkerStep`). A
frame drawn between steps blends the last two steps' points, projects them
through its own cameras (`place_drawn_markers`), draws the markers there and
puts the step's own back. A new target, or one that moved over 50 m in a step,
is drawn at its new place at once. The compass and the radar turn at the blend
of their last two steps' directions (`Hud::draw_begin`), the radar's blips with
them; how far off a blip lies stays the step's.

The canvas is 480 lines high at every resolution, so one of its pixels is 3 of
a 1440-line screen's. The mouse's place keeps the fraction of a pixel its reads
carry (`place_from_fractions`), the shot is aimed through the unrounded place
(`HudReticle::exact_middle`), and the GPU HUD draws the reticle, the zoom window
and the markers at theirs (`zrndr::ScopedDrawOffset`). This does not change the
mouse's speed. With the fixes off the original's whole pixels are kept.

The camera's move in a draw (`horizon_follow`) also runs the class lists'
frame update (`frame_update`, 0x004f7f70): the sequences and animates by the
timer's dt, then the changed nodes brought current. Between steps that dt is
the drawn frame's, and the sequences and animates are simulation, so a frame
drawn between steps (`set_drawing_between_steps`) runs only the changed nodes;
the steps advance them once each, in `prepare_cameras`. And the changed nodes
are brought current at the end of each step (`settle_world_caches` starts with
`update_changed`), so no draw takes a simulation change off that list and
builds it from blended parents.

Before
the draw every node's local transform, world cache and its data flags word
(the stale flag, and the "local from the angles" flag a node update clears)
are kept, and right after it each node gets them back exactly; a node the draw
moved itself (a camera) keeps its new transform with its cache stale. So the
draws never reach the simulation. The game reads a cached world matrix
whether or not it is marked stale (a vehicle's turret turn reads its turret's),
and the original's draw rebuilt the stale ones after each frame; so at the end
of each step `settle_world_caches` rebuilds them from the exact transforms,
once a step however many frames are drawn. Before this, c2m3 ran differently
at 7 and 33 ms frames: a Harasser's turret turned against a matrix the last
draw had rebuilt from its blended hull. The picture is
up to one step (33 ms) behind the newest simulation state, the usual cost of
this method: at exactly 30 fps each frame shows the step before the newest
(`alpha` 0), where the original drew the newest.

A move marks a node and its subtree changed (node flag 0x2000000, 0x004fb600),
skipping a child that already has the mark, and the renderers clear it on the
nodes they walk. The original cleared it once a frame, after the frame's moves.
Here the draws' clearing is given back (`restore`), and each step's
`settle_world_caches` clears it on every active node in the world tree, so a
frame of two steps and no draw between them (below 30 fps) still marks the
children at the second step's moves. The renderers also refresh each node's
bounding sphere (+0x64..+0x70) when its "sphere stale" bit (+0x2c bit 0) is
set, and clear the bit. Only the renderers read them (the line and sphere
queries work from the node's box and the matrix stack), so the steps never see
a blended sphere; but a later draw between the same two steps would cull a
moving node with the first draw's sphere, so `apply` and `restore` set the bit
on each node drawn blended, and each draw works out its own.

### The player's torso and cockpit view (#751)

The blend shows everything up to a step late, and the player feels that most in
their own torso and view. So those two are drawn ahead of the blend
(`mech3/live_view.h`): from the newest step toward the next one, with the mouse
as read so far. The next step's easing and limits are worked out with the
step's own functions, so the mech keeps the original's weight; the same motion
is only shown sooner. `interp::hold` and `restore` undo it after the draw, and
no step sees it.

The cockpit camera eases after the torso, the mech's turning, recoil and shake
all at once. Only the part that comes from the player's aiming is drawn ahead:
each step keeps that part on its own (`ease_aimed_look`, the camera's easing as
if the mech stood still), and a frame turns the blended camera by how far it
has moved on. With no aiming the camera is the blend's exactly.

The rest of the picture keeps the blend: the mech's legs and body, its recoil
and shake, the outside cameras (which trail the mech by design), everything else
in the world, and the shots. The frame is also the blend's while the mech is
down, powered down, acting or centring its legs, in photo mode, while GYRO AIM turns the torso
(its motion can't be read ahead), and while a dedicated server isn't heard from.

## Input

The poll runs once at the start of each step, as the original reads input at
30 fps, because it fires the game's command callbacks (fire, target and so on),
which are simulation work. Nothing is lost between steps: the SDL host sums the
mouse's motion between reads and latches buttons pressed in between
(`frontend/sdl/sdl_input.cpp`).

A drawn frame follows none, one or several polls, so drawn-frame code that
checks a key for a fresh press uses `key_pressed_this_frame`, which keeps every
plain key pressed at any poll since the mission frame began (`frame_keys_begin`;
state 1, or 5 for a tap pressed and let go within one poll): the multiplayer
quit box's Escape, Y and N (`quit_box.cpp`), and Escape's stop in the three
drawing paths. Read as the raw state, a press counted on every frame between
two steps at 60 fps and up (the box toggled open and shut) and could be missed
below 30.

The rest of the drawn frame's input, the windows' clicks (`Window::update`), a
command's state (the editor's 0x9b) and every key, reads through
`zin::DrawnFrameInput`, alive for the mission frame's drawing: the keys', the
mouse buttons' and the joystick buttons' states as one poll for the whole frame
would leave them. Each poll keeps its presses and releases (`zin::poll`), and
the view is the last poll's state with every one of the frame's edges added, or
with no poll in the frame the last poll's aged as the next poll would (a press
held, a release up). At one poll a frame it is the polled state itself. After
the frame the polled states come back, except where the drawing changed them.
Not in the view: the SDL host's own command states (`command_state`, the
controller's and the extended bindings'), which the host sets at each poll and
a drawn frame between two steps reads as the last poll left them; of the
drawn frame's readers only the editor's 0x9b goes through them. The menus poll
once a drawn frame and are unchanged.

## Random numbers

The game draws every random number from one MSVCRT-compatible generator
(`crt/msvc_rand`). Drawn-frame code would use more of them at higher frame
rates and so change the simulation's rolls, and runs at different rates could
never match. In fixed mode the drawn-frame part of `CoreState::frame` runs
inside `crt::DrawnFrameRandom`, which switches `msvc_rand()` to a second state
seeded alongside the first. What decides the generator is where the call runs,
not which file it is in. Callers as of #485:

| Caller | Runs |
|---|---|
| `zeffect/zeff_anim_init.cpp` `anim_init` | step |
| `zmodel/gmod_puff.cpp` puff spread | drawn frame |
| `zrender/zrndr_prim2d.cpp` `jitter` | drawn frame |
| `zrender/zrndr_tint.cpp` `finish_init` | load time |
| `zsound/zsnd_cd.cpp` `cue_track` | step (mission scripts) or drawn frame |
| `zsound/zsnd_grp.cpp` `pick` | step or drawn frame (only picks a sound) |
| `ztwod/twod_weather.cpp` | drawn frame |
| `zweapon/zweapon.cpp`, `zwep_beam.cpp`, `zwep_shot.cpp` | step |
| `mech3/app_hooks.cpp` `cursor_pos` | step (input poll) |
| `mech3/app_mech.cpp` salvage, `mech3/app_mission.cpp` `action_field` | step |
| `mech3/hud.cpp` `Hud::add_static` | drawn frame |
| `mech3/mech.cpp`, `mech_parts.cpp`, `mech_move.cpp`, `mech_skin.cpp`, `mech_skis.cpp`, `mech_fieldbase_cut.cpp`, `weapon.cpp`, `zai_brain.cpp` | step |

A sound or HUD pick that runs in the drawn frame only changes what is heard or
shown, never the simulation.

## Frame counters

The engine's frame number (`zcls::frames().frame`, exe 0x0072f338) still goes
up once per drawn world frame, as the original's camera draw counts it; the
materials' texture cycles, the camera's sound listener and the debug views use
it. A second counter, `zcls::frames().step`, goes up at the start of each step
(`poll_and_run_lists`). Simulation work the original timed "once a frame"
counts steps: the vehicles' and turrets' frame numbers, the mech's sunlight
shade turns, the network collision check and the texture scroll
(`model_scroll_tick`). On the drawn-frame counter these ran once per drawn
frame, so at 15 fps (two steps a frame) the horizon scrolled at half speed.
The nodes' changed stamps (node +0xc4: changed until then, `frames().expiry`)
count steps too: the shots' static hits (`zwep_shot.cpp`, the static-only
queries in `cls_di.cpp`) read them, so a node is static once unchanged for 160
steps (5.3 s, as at the exe's 30 fps) at any frame rate; the static lighting
bake (`gmod_draw.cpp`) reads the same stamps. On drawn frames a shot fired at
20 fps found other static hits than at 30 (#485's c2m1 runs).

## Tests

The whole-mission tests drive the game through `GameEngine::on_present` and
count its calls as the game's ticks. Their clock (`FakeClock`) moves on each
time the game reads it, so a drawn frame runs one step or several depending on
how busy the scene is. A test that counts ticks makes a `PresentOnSteps`
(tests/program_harness.h): the engine made in it then calls `on_present` after
each mission step (`after_each_step` in `fixed_step.h`) instead of after each
frame drawn in a mission, so each call is exactly 1/30 s. Outside a mission
(menus, loading, the fade in) it still runs after each frame drawn. Such tests
stop on their step count (`pump.stop`), the pump's pass limit only a ceiling.
`MW3_VARIABLE_STEP=1` runs the whole test program with one step per drawn frame,
as `--variable-step` does.

## Taken from upstream's fixed clock (#766)

The upstream rebuild (mech3-re) added its own fixed clock (`src/upgrades/clock`,
its docs/fixed-clock.md). This step stays the one clock; upstream's runtime path
is compiled but forced off while it runs (`zfix::core_critical_fixed_step()`,
cleared only by `--variable-step`), so later pulls still merge. What was better
in his was moved into this one:

- **Step hooks and `--pin-start`.** Each step calls fclock's `step_hook` and
  `step_end_hook` and counts `fclock::state().steps`, so `--step-state N` (a
  state dump with a hash after N steps) and `--fight-report` run on this step.
  `--pin-start` also sets `frames().step` and restarts our step totals.
- **Aim preview (BT-50).** In a blended draw, what the mouse has moved since
  the last step is drawn as the next step will take it: the reticle in mouse
  mode 2, and the torso and cockpit camera in modes 0 and 3 with PRECISE
  MOUSE. The torso node and camera are changed through `interp::hold` and
  `interp::held`, so `restore` puts the step's own transforms back after the
  draw; the motion stays in the input for the next step, so no step's result
  changes. Off with `--no-aim-preview`. With the live view on (above), the torso
  and the camera are its part, and the preview only moves the reticle.
- **Per-second fixes.** `zfix::step_fixes()` holds under this step, so the
  FIX (B) forms (lava heat, puff drag, turret turns by clock) apply; skis use
  FIX (B) on the exact step and the capped catch-up under `--variable-step`.

Kept from ours over his: the time a step is owed from. It is the timer's `dt`
(whole milliseconds, as the original reads its clock) added up as a double, with
a 1 ns allowance. The #766 pull had replaced it with whole nanoseconds, which is
closer to real time but ran some steps a drawn frame early, so a step could
sample different input (#1164: at 16.75 ms a frame the first step came on frame
2, not 3). ztimer still keeps `raw_ns` for upstream's clock. Also kept: the
quaternion slerp and camera blend in `interp`, the cameras' prepare per step,
`settle_world_caches`, the tint hold,
`DrawnFrameInput`, the reshown-nodes fix (#954) and the zoom window's blend.
His tests `sdl_program_fixed_clock_same_state_at_any_rate` (c1m1, 600 steps at
`--frame-ms` 67/33/17/7, same hash; `--variable-step` as the control) and
`sdl_program_aim_preview_never_changes_the_step` run on this step.

## Switches

- `--no-live-view` (mw3.cfg `liveview=0`): the player's torso and cockpit view
  drawn at the blend too. The live view is on by default.
- `--variable-step`: one simulation step per drawn frame with the frame's own
  time, as before #485, for side-by-side comparison.
- `--frame-ms N`: each drawn frame is N ms of game clock; the 1/30 s steps run
  underneath, so `--frame-ms 7` simulates exactly like a 144 fps player and
  repeats (scripted inputs such as `--tap DIK@N` still count drawn frames). The step is exactly 1/30 s, so a `--frame-ms 33` run (0.033 s
  frames) runs no step on about one frame in a hundred.
- `--step-log FILE`: one record per step (a hash of every object's local
  transform, a mech's limbs under their live nodes included, then each
  vehicle's position, forward row and supports in the air). Runs that simulate
  alike write the same file at any frame rate.
