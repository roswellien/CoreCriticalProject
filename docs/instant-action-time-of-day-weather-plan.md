# Instant Action time of day and weather plan

## Status

This is a planning document only. Nothing here is implemented or approved for
implementation yet. Issue: #794. It extends the
[weather effects plan](weather-effects-plan-2026-11-17.md) and the
[campaign lighting plan](campaign-lighting-progression-plan.md).

## Owner direction

Recorded on 2026-12-03:

- Instant Action gets menu options to choose a map's **time of day** and
  **weather conditions**.
- Time of day changes the lighting: sun direction, sun colour and strength, and
  the sky and ground fill.
- Lighting moves towards physical realism. The sun or moon is the main light;
  the sky and ground fill are atmospheric and balance it.
- The sun and fill test controls (`--cc-sun-test`) must work on every map, so
  each map's values can be tuned the same way. Extending this to Instant
  Action requires the map profiles proposed below.

Earlier decisions in the weather plan still apply. Weather is visual only by
default, so original MW3 gameplay is preserved. A separate user toggle may later
let weather affect gameplay, but only where the original code exposes the values.

## What exists today

- **Arena time of day (#507).** An AI arena match can choose `dawn`, `day`,
  `dusk` or `night` (`kTimesOfDay` in `runtime/mw3-re/src/mech3/arena_setup.h`).
  Each choice borrows a campaign mission's lighting profile: dawn uses `t1m1`,
  day `c3m1`, dusk `t1m4`, night `c1m3`. It is visual only and the simulation
  never reads it. Only the arena setup file and benchmark scenes can set it;
  there is no menu.
- **Benchmark weather.** `platform::arena_weather()` can add rain to a watched
  arena map for benchmark scenes. Players cannot choose it.
- **Player Instant Action has no lighting profile.**
  `make_mission_identity()` (`runtime/mw3-re/src/platform/producer_view.h`)
  returns no identity for Instant Action and multiplayer loads, because their
  numbers name `iaN`/`mpN` blocks rather than campaign missions. So a player's
  Instant Action map uses stock lighting: no mission profile, no hemisphere fill,
  and the sun test cannot reach it.
- **Instant Action MODS screen.** Instant Action already has a screen of our own
  over its original dialog (`upgrades/mods/ia_mods_menu.h`), opened by a MODS
  tab. It uses an ACTIONDIALOG record and the MODS handler in
  `runtime/mw3-re/src/mech3/action_menu.cpp`.
- **Outdoor lighting (#782).** The [approved outdoor defaults](campaign-lighting-progression-plan.md)
  cover 21 campaign and Training profiles. Sealed missions and interior skies
  stay excluded. Instant Action maps still need their own profiles.

## Proposed design

### 1. One environment state

Time of day and weather share one environment state, as the weather plan
proposes. A match's state is chosen before the mission loads and stays fixed for
the match. A full day/night cycle during a match is out of scope.

### 2. Give Instant Action maps their own lighting

- Bind each Instant Action map's lighting to the native load path (game type,
  world and map block), never to file names or wall-clock time.
- Each map gets a **map default** lighting profile, authored like a campaign
  mission's (sun direction, colour, strength, fill, sky and haze). It matches
  the map's original look, then moves towards the realistic ratios.
- Until a map has its own profile, keep today's stock lighting for it. Do not
  silently borrow another map's profile.

### 3. Time-of-day presets

Use the approved outdoor profiles as visual references. The ratios below
are starting points for Instant Action testing. Tune each preset on its map
before adopting it.

| Preset | Sun or moon | Sky fill (share of the direct light) |
| --- | --- | --- |
| Map default | the map's own profile | the map's own profile |
| Dawn | low sun, warm, in the east | about 10–15% |
| Day | high sun, neutral | about 15–20% |
| Dusk | low sun, warm, in the west | about 10–15% |
| Night | moon, cool, faint starlight | about 10–15% of the moon |

- Presets should be lighting definitions of their own, not borrowed campaign
  mission ids. Then re-tuning a campaign mission does not change Instant Action,
  and the reverse. The arena's `kTimesOfDay` would move to the same preset table.
- The preset sets elevation, colour, strength and fill. Azimuth comes from the
  map, after checking its terrain and skyline, so low suns are not hidden
  behind hills.
- Night follows the owner's direction: faint moonlight and starlight, never
  pitch black.
- A continuous time slider is a possible later step, after the presets look
  right.

### 4. Weather choices

- Start with **Clear** and **Rain**, reusing the existing rain path. Add
  **Fog**, then **Sandstorm**, as the weather plan's effects land.
- Weather fog pulls the fog start inwards from the clear-weather view-distance
  table. Clear weather always returns to the table.
- Weather also scales the lighting: an overcast or rainy sky weakens the direct
  sun and makes the sky fill the larger share.
- Visual only by default. A gameplay-affecting mode needs its own evidence
  first, as the weather plan says.

### 5. Menu, saving and multiplayer

- Add an **Environment** screen of our own to Instant Action, built like the
  MODS screen: Time of day (Map default, Dawn, Day, Dusk, Night) and Weather
  (Clear, Rain, later Fog and Sandstorm), plus Accept and Back.
- If the HD menu port has landed by then, build the screen there instead.
- Accept saves the preferences with the player's Instant Action settings.
  Back discards unsaved edits. On each load, resolve the saved preferences
  against the selected map. Clear the active match state on exit or load
  failure without changing saved preferences.
- Multiplayer is a later step. The host would choose, and every client would
  get the same state, because shadows and visibility should match for all
  players even when the setting is visual only.

## Order of work

1. Compare the outdoor defaults from #782 with the original look of each
   Instant Action map. Record reference views for tuning.
2. Give Instant Action maps a lighting identity through the native load path,
   with stock lighting as their default. Check that each map still looks as
   before.
3. Author each Instant Action map's default profile, then tune it with
   `--cc-sun-test` and compare the reference views.
4. Add the time-of-day preset table, move the arena presets onto it, and tune
   each preset on two or three representative maps.
5. Add the Environment screen with time of day only.
6. Add weather choices as the weather plan's effects land.
7. Multiplayer: host choice shared with every client.

## Checks

- Capture matching viewpoints for each preset and weather, in SDR and HDR.
- Prove that a match's simulation and match log are identical at every time of
  day and weather while the setting is visual only.
- Measure frame time for each weather on the Vulkan renderer before fixing its
  design.
- Check Accept, Back, restart, exit, a failed load and a change of map.
  Accepted preferences must survive. Each load must use the current map's
  own profile or stock fallback, with no state left from the previous map.

## Open questions

- Should Instant Action presets also apply to Training missions?
- Do any Instant Action maps need a per-map limit, for example no night on a
  map whose original art cannot read at night?
- Should the presets be data in the environment packs, so pack authors can add
  more?
- Where does the weather-affects-gameplay toggle live: the Environment screen or
  the game settings?
