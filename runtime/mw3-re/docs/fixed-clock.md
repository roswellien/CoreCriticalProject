# The fixed game clock (BT-47)

Mech3.exe moves the game once per drawn frame, by that frame's time. The per-second fixes (`zfix per_second`,
fixes.md, Frame rate) scale each per-frame step so play is close to 30 fps at any rate, but not the same: a
step scaled by dt is not the step the exe takes at 1/30 s, and anything not yet found still follows the frame
rate. The fixed clock runs a mission's game logic in steps of exactly 1/30 s, the exe's 30 fps frame, however
fast the game is drawn. At any frame rate the game then plays as the exe at 30 fps.

Ours, in `upgrades/clock/fixed_clock.*` and the Core state's frame (`mech3/app_states.cpp`, `frame_stepped`).
**On by default** since BT-50: `mw3.cfg` `fixedclock=0` turns it off, `--no-fixed-clock` / `--fixed-clock` for a
run (the command line, then mw3.cfg, then the default; the log's `mw3: game clock:` line says which and why).
`zfix::fixed_clock_on()` (it needs `fixed`, so the probes never see it). The library's own default stays off, and
the test binaries start every program with `MW3_CLOCK_DEFAULT=0` (`tests/main.cpp`), which makes the program's
default off: the tests written before keep the path they were written for, and a test that wants the clock names
it. `sdl_program_clock_default_and_what_names_it`.

## The clock

- ztimer keeps the time between passes as whole nanoseconds too (`raw_ns`, from `Clock::ticks_ns`, SDL's
  counter), beside its float seconds.
- What is owed is counted in nanoseconds x 30; each 10^9 is one step. No float drift: 30 steps a second, exactly.
- A pass's time is capped as ztimer caps a frame (`max_dt`, 0.125 s): a stall slows the game rather than piling
  up steps (at most 3 or 4 a pass).
- ztimer's totals (`total_scaled`, `total_raw`) are the step clock for the whole pass, the steps and the drawing:
  the sound's cue times and zWeapon's net clock read `total_raw`, and both are now the step's. The campaign
  chain's stall check reads the same.
- Entering a mission starts the clock from nothing owed and step 0; returning from the pause screen starts it
  from nothing owed.

## The Core frame split (0x00481e70)

Each step: ztimer's dt 1/30 s; the mech, weapon and hit copies of the frame time (`sync_frame_step`); the mission
clock; the input poll and the cursor; the network poll; the action lists (0x004f7d80: every mech, AI, weapon,
shot); sensors, missions, the pilot; the HUD's play part (below). Then once: ztimer's dt is the drawn frame's,
and the sound, the camera, the scene walk, the weather, the HUD, the message box and the flip run as before.

The exe's frame counter [0x0072f338] counts steps under the clock: the game reads it (a turret's turn by
`frame % n`, the static stamps, the net's collision window, zAInet, zWeapon). The drawing's once-a-frame guards
(the material cycle 0x005376c0, the UV scroll 0x00541ad0, the sound listener 0x004f4370) read a drawn-frame counter instead
(`zcls::draw_frame()`), so they run once a drawn frame as before.

## The HUD

The missile lock (0x00443d20 from Hud::update 0x0043c820), its timers (HudReticle::update 0x004441a0) and the
torso's aim at the reticle's point (0x0041bd80 from 0x0041cd40) are play, not drawing. Under the clock they run
once a step (`Hud::step`, `hud_step`); the drawn HUD shows the last step's lock. The reticle's pick already runs
in the mech's own update.

## Random numbers

The game and its drawing share one CRT generator. Under the clock the drawing (weather, sound groups, the 2D
primitives' tint, the HUD's static) draws from its own sequence (`crt::rand_draw_stream`), so the game's sequence
is the same at any frame rate.

## What the review asked to check

- **World matrices with several steps a frame.** A node's world matrix is cached and marked dirty when it moves
  (Object3d +0x60, node flag 0x80000, data flag 0x20); any read recomputes it. Nothing in the game reads a value
  only the scene walk refreshes: the walk's drawn flag 0x80000000 is read by the animation tick for anim def flag
  4 only, which no shipped anim.zbd sets, and the hit queries' detail test reads the model's own LOD data. So no
  transform walk between steps; the same-state test runs at 15 fps (two steps a frame) to show it.
- **Random numbers.** Above.
- **The mouse.** The poll runs once a step, so the counts are read and cut toward zero once a step (the fraction
  carried, fixes.md, Slow mouse motion). At 30 fps that is one read a drawn frame, as without the clock; above 30
  fps the counts of several frames are read together, and the total motion is the same.
- **Raw time readers.** Above: the sound's cue times, zWeapon's net clock and the campaign chain's stall check now
  see the step clock.

## The per-second fixes under the clock

At 1/30 s most per-second fixes give the exe's value to the bit (the throttle, the jets, the gait, falls, the
ground probes' pushes, the beam recharge, `exp_neg_dt`, the support rise). Five do not, and take the exe's own
form while the clock is on (`zfix::step_fixes()`): lava heat (0.05 a step), smoke wind (`random_accel` a step) and
drag (the e^-x table), the turrets' turn (`frame % n`, the step counter), and the ground probes' landing. The
fixes for what is drawn once a frame (rain and snow, the message panel, the HUD's static, the coolant gauge, the
pocket, and the menus outside a mission) keep `per_second`. With the clock off everything is as before.

## The test

`mw3 --step-state N` holds the player's controls by step number (throttle, turns, jets, fire, twist) and prints
the game's state after N steps: every mech's matrix, velocity, heat, fuel, coolant, throttle, torso angles, the
pointer's place, parts and reloads,
the mission clock and the game's random seed, as hex bits, with a hash. `sdl_program_fixed_clock_same_state_at_any_rate`
runs c1m1 for 600 steps at `--frame-ms` 67, 33, 17 and 7 and checks the four are the same to the bit; with the
switch off, 33 and 7 differ.

## The drawing between steps (BT-49)

Drawn as they are, the steps would show motion at 30 Hz on a faster screen. The drawing shows the world between the
last two steps instead, `alpha` of the way from the one before to the last (`fclock::alpha()`, how far the clock is
into the next step), so what is drawn is up to a step behind the game.

- After each step (`end_step`), `blend_snapshot` keeps every live node's own place: an object3d's local matrix
  (data +0x30), a camera's place and euler angles (+0x14, +0x20) or its matrix (+0x80 with +0x10 bit 1). A slot
  is live unless it is on the pool's free list (the live bit is set only for nodes read from the world file).
- Before the drawing, `blend_apply` writes prev + (cur - prev) x alpha into each node that moved (a camera's angles
  the short way round) and marks its subtree's world matrices stale (0x004fb600), so the walk, the shadows and the
  camera are made from the drawn places. A lerp of a 3x4 is close enough for a step's turn.
- Not blended, drawn where they are: a node more than 50 m from where it was a step before (placed, respawned), a
  slot made again since the step (`Node::serial`, new at each node_alloc), a node changed since the step.
- After the drawing, `blend_restore` puts each step's place back (unless the drawing itself moved the node, which
  then keeps the drawing's), marks the subtrees stale again, and the player's camera is made again from them
  (`view_settle`, 0x004b51f0): the HUD's camera place reads it. Every step checks no drawing is applied (an assert).
- Smoke, fire and sparks are not nodes: each particle keeps its position a step before (`Particle::last`, set when
  it is made and each tick) and is drawn between the two.
- `--no-blend` draws the steps as they are; `--blend-at X` draws every frame at X between them (the shots).

Checked: the same-state test's four rates still end in the same state to the bit with blending on; shots in a
turn at alpha 0, 0.5 and 1 (1 the same as `--no-blend` to the pixel, 0.5 between); a run on the real clock drew
about 190 frames a second while the mission clock ran 30 steps a second.
`fixed_clock_blend_draws_between_steps_and_puts_the_steps_back`.

## The aim between steps (BT-50)

With the world drawn up to a step behind, the mouse would move the aim 30 times a second and a frame or two late.
So the drawing shows what the mouse has done since the last step, as the next step will take it, without taking
it: the motion stays in the input for that step to read, so the step's result is the same with the preview on or
off.

- The platform's `mouse_pending` gives what the next `mouse_state` will give (the motion unrounded and in whole
  counts); with the Mac's raw source its counts come in at once and the read counts them as got.
  `zin::mouse_preview` runs `mouse_integrate`'s arithmetic on it: the place and the scaled motion the next read
  will leave, nothing changed.
- Mouse mode 2 (the default: the pointer, `PlayerControls::view` 2): the reticle is drawn where the next step
  places it (`preview_pointer`, the axes' value as `read_axes` takes it), only the sprite and its zoom window,
  nothing aimed (`HudReticle::preview_at`); after the drawing it goes back (`preview_end`). The aim and the lock
  stay the step's.
- Modes 0 and 3 (the mouse's rates turn the torso) with PRECISE MOUSE: the torso's yaw and pitch the next step
  reaches (`preview_turn`, `Torso::preview_angles`: the mouse's motion x `kMouseYaw` / `kMousePitch`, the slow
  factor, the def's limits at +0x174..+0x17c; the torso's `max_yaw` ends each update as the free look's limit).
  The torso is drawn at the last step's angles plus that, not between the last two steps: its node (rot x the turn
  x the rest, 0x004659c0) and the cockpit camera (the mech's orientation x the turn, its place swung round the
  torso's with it, 0x00421e40) are turned from the blended angles to the previewed ones (`program_aim_preview`;
  `program_aim_step` keeps the torso's angles after each step), held by the blend (`blend_hold`, `blend_held`)
  and put back with it. Drawing at the step's angles plus the motion keeps it continuous across a step: the step
  lands where the last drawing showed it. With the eased mouse, a stick or a held twist key the torso eases, and
  the blend draws that smooth; the free look (mode 1) is not previewed.
- The mech's own state can keep the next step from taking the motion; previewed then, the view would turn between
  steps and snap back at each one (#1265). So neither the pointer nor the torso is previewed while the mech is shut
  down, shutting down or dead (`Mech::reads_aim_input`), nor the torso while the mech falls, lies down or gets up
  (`Mech::takes_torso_input`).
- `--no-aim-preview` draws without it.

Checked: `sdl_program_aim_preview_never_changes_the_step` (`--step-state`'s mouse moves the pointer, then the torso
in mode 0, 1,242 drawings previewed: the same state after 600 steps on and off, at 7 and 17 ms frames). Shots at
`--blend-at 1`: the torso's previewed yaw equals the next step's to 5 digits; a previewed frame is within 2 px of
the next step's (17 px a step), the cockpit with it; the reticle in mode 2 is drawn at the next step's place. The
same-state digest now has the torso's yaw and pitch and the pointer's place.

## The AI (BT-51)

Every AI runs in the steps: the brains from the vehicles' controls (0x004e96f0) in the entities' updates of the
action lists, the valves' timers from the missions' update (0x0048f470), the turrets in their own entity updates.
What they read:

- The frame's time: the dt their update is given, the step's (1/30 s) under the clock.
- The game time ([0x0060991c], the brains' `now`): the missions' update adds the step's dt to it.
- The game clock ([0x0072c530], ztimer's total: the turrets' fire times and the AMS's): the step clock under the
  clock, set at each step (`sync_frame_step`).
- The frame counter, a step each under the clock as the exe's at 30 fps: a turret's turn to pick a target (the frame
  number over the turrets made, 0x004a7b40; the per-second fix's game-time turn is the old path's), and zAInet's
  stamp (0x004d1360).
- Counts of updates: the avoid's swerve (8 updates when another mech closes in) lasts 0.27 s, the exe's at 30 fps,
  and is left so; on the old path at 144 Hz it lasted 55 ms. The lance's commands read none of these but the
  brains'.
- The improved AI's grid (`zai_nav`, BT-10): its work once a new game time, so once a step: 768 places, on c3m1
  about 2.0 ms on average and 4.9 ms at worst (a tile in about 11 steps). Without the clock it runs once a frame, as
  before, so at 144 Hz the grid was built about 4.8 times as fast in game time; under the clock it is built at the
  pace it had at 30 fps. On c3m1, Op 3's world and the largest (4.6 x 10.5 km), the queue held at most 9 tiles and a
  batch took about 3.1 s of game time to finish; in 300 s of c1m4 nothing was queued. The budget stays at 768: an
  unbuilt tile has the lancemate walk the exe's way meanwhile, a larger budget would hitch at high refresh rates
  (3840 took 20 ms a step) and costs most in the web page, and the grid stays built by work, not time.

No AI code reads ztimer's frame time directly, the drawn frame's time or a wall clock.

## What a mission starts from (BT-51)

A mission starts from what the menus and the load left, as in the exe: the frame counter (a turret's turn to pick
falls where the frame number over the turrets made is its id) and the game clock's total, which the step clock
starts from. A turret's next shot is that clock plus its rate; a rate of whole steps (0.2 s) lands on the edge of a
step, where the float sum from a different start rounds to the step before or after it. So the same mission played
at two frame rates, which ran the menus a different number of frames, parts once a turret picks or fires. Starting
both alike at every rate would change what the exe does, so it is only a candidate (`docs/fixes.md`).

The comparisons pin both at the mission's start (`--pin-start`: the counter 1000000, the totals 1000 s, through
`fclock::start_hook`), so their runs compare frame rate against frame rate. With them pinned, Pirate's Moon's c1m1
fight ran 300 s the same to the shot and the metre at 33 and 7 ms (BT-48).

## The tests under the clock (BT-51)

The tests written before BT-50 keep the path they were written for (`MW3_CLOCK_DEFAULT=0` in `tests/main.cpp`).
The ones that best cover play have a twin with the clock on: the campaign, action and training chains
(`..._fixed_clock`, `--fixed-clock` at their 33 ms frame, about a step a frame, so their waits counted in frames
shown hold), and c1m1's LRM lock and the laser's aim, still and turning (`..._fixed_clock_headless`, the switch
on in the process for the run). The reticle's colour test has none: it asks the HUD's aim itself, off the frame. The same-state tests cover the frame rate; these, the path. The in-process
fake clock draws a frame each 16 ms, two frames a step, so the lock's and the laser's scripts run once a step under
the clock (what they count is updates: the sensors' sweeps before a target can be picked), and the turn after the
lock is held for the same 0.4 s, 12 steps for 25 frames.

The same-state and preview tests compare the state's lines, up to its hash. The log goes on after them with lines
that are not the game's: the mouse's report (`SdlInput::note_mouse_state`) prints whenever the window's focus or
capture changes, which another window on the desktop can do at any moment, and once failed Pirate's Moon's run.

## Not yet

The free look's preview. The tests written before BT-50 run with the clock off (`MW3_CLOCK_DEFAULT=0`) but for
the twins above.
