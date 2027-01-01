# World rain (#997)

The original screen-space rain remains the default. With world rain enabled,
the Vulkan renderer draws drops at positions in the scene, so buildings and
mechs can hide them. Splashes appear on the ground, surfaces darken and
puddles fill as the rain continues. Lightning lights the sky and the scene.

Code: `src/mech3/world_rain.{h,cpp}` (the game side), the renderer's
`renderer/world_rain.hpp` and `frame_renderer.cpp` (light and draw state), and
`shaders/d3d_scene.frag` (the shapes).

## Where it rains

- The stock missions whose world parameters have a `RAIN` block: c4 m2, m3,
  ia and mp, t1 m1 to m4 and c3 mp2. The strength comes from the block's
  particle count: 0.85 x particles / 100 (c4's 100 give 0.85, training's 60
  give 0.51); the block's wind and colour are used as well.
- The campaign table's rainy outdoor missions (`campaign_lighting.hpp`,
  `rain_intensity`): c1m2 0.35, c1m3 0.95, t1m3 0.7, c4m2 0.55,
  c3m6 0.55. Where both sources specify a strength, the campaign
  value takes precedence. The table's rain needs the
  mission's campaign lighting profile (any lighting but `--cc-lighting off`).
- Benchmark arenas with `weather: rain`, as before.
- Not while the player view hides the mission's weather under cover (the
  original's own rule, player_view.cpp 0x0040b9a0).

## Game state

The rain reads the mission's rain, the camera and the time, and writes
nothing the game keeps:

- Every drop, splash and patch is worked out from the time and its index with
  an integer hash; nothing is stored between frames and the game's random
  numbers are not used. A photo-mode pause stops the time, and so the rain.
- The original `Rain` object is still made and still updates each frame, so
  its CRT `rand` calls happen as before; only its draw (`Rain::draw_in_rect`)
  is skipped while the world rain stands in (`WeatherHooks::rain_replaced`).
  `mission_c4m2_world_rain_replaces_streaks_headless` checks that its
  particles are where they are without the world rain.
- The ground height under the camera is the one the player view's own ground
  query finds each update (`app_view.cpp`, `water_query`); the rain makes no
  ground query of its own (zClass's point query writes node flags).
- Its floating-point work runs under the exhaust's flag guard
  (`PreserveFloat`).

## What is drawn

All of it goes into zVideo's transparent queue as untextured polygons
labelled `EffectSpriteKind::Rain`, leaving at least 2000 of the queue's 6000
polygons to the game's own smoke and fire. At full strength: 2900 falling
quads, 450 splashes and 350 ground patches; in the cockpit, one more polygon
for the glass.

- **Streaks.** Drops fall at 8.5 to 10.5 m/s with the mission wind (the stock
  wind times 15 m/s per unit), each fixed in the world: boxes around the
  camera wrap a drop back to the top when it falls through the floor, so
  walking does not drag the rain along. A streak is how far its drop falls in
  0.045 s. Three boxes: single streaks from 2 m (outside the canopy) to 7 m,
  then clusters to 18 m and to 45 m. A cluster is a wider quad the shader
  fills with five thin streaks, so the distance is dense without a quad per
  drop. A drop narrower than 0.75 pixels is drawn fainter instead.
- **Splashes.** A soft spray of droplets and a faint ring, facing the camera and
  standing on its impact point, each lasting 0.32 s at a spot fixed in the
  world for that life. They land within 20 m and 55 m squares of the camera
  at heights spread around the ground under it; the shader reads the scene
  depth at the impact point and draws only the ones that land on a surface,
  so they also fall on slopes, roofs and mechs.
- **Patches.** Flat squares of ground 2.5 m and more across, within 60 m,
  which the shader fills with ten drop impacts each: a brief flick of spray
  and a small dark wet spot that fades over a splash's life. Each impact lands
  at a new spot every life (the patch's v carries the lives passed), so none
  repeats in place. Rain on soil makes no ripple rings; those wait for the
  puddles. A pixel of a patch is drawn only where the surface seen there is
  the flat ground it stands for, within a depth allowance that widens as the
  eye looks along the ground, and patches fade out where the view runs so
  flat along the ground that their pixels stretch into lines.

The renderer gives a drop the stock rain colour's hue at the brightness of
the scene's light (sky fill and a third of the sun, raised 2.4 times, with a
floor so rain stays faintly visible on night maps). Rain is blended over the
scene without writing depth; streaks fade into a surface close behind them
(the soft-edge depth copy of #892), and splashes and patches use the same
copy for their landing test.

## Switches

Use `--cc-world-rain 1` with the Core Critical Vulkan renderer. Add
`--cc-canopy-drops 1` to show droplets on the cockpit glass. The glass
setting only takes effect with world rain enabled. Neither option requires
a new texture pack. Omit both options to keep the original weather.

## Tests

- `world_rain_canopy_field`: the glass builds up, merges, runs, is moved
  only gently by the mech's motion, and dries; one large drop runs straight
  down, leaves a trail of beads and leaves at the bottom or rests as a bead.
- `world_rain_*` in `tests/test_program.cpp`: the generators are stateless,
  fixed in the world while the camera moves, never inside the canopy, fall at
  the right speed and scale with strength; the screen polygons carry their
  shapes, phases and seeds.
- `mission_c4m2_world_rain_replaces_streaks_headless`: rain polygons queued,
  original streaks not drawn, original particles unchanged; nothing changes
  without a renderer that wants it.
- `check_world_rain*` in `mw3ccvulkan_checks`: only the sprite shader reads the rain tag, the
  switch is off by default, the wetness's soak and dry times, porosity, the
  wet field's layout, and the drops' colour by day and night.

## Wetness and the wet sheen

One wetness value (0 dry .. 1 soaked) for the scene, kept by the renderer
(`renderer/world_rain.hpp`, `next_wetness`) from the rain strength the game
side reports each world render (`Render3D::world_rain_frame`) on the game's
scaled clock: heavy rain soaks the world in about a minute, light rain in about
two and less deeply (0.55 + 0.45 x strength), and it dries over about three
minutes once the rain stops. A paused or photo-frozen clock holds it; every
mission starts dry. It is visual only.

Each lit draw gets it with a porosity in an appended std140 vec4 of the sun
uniform (`Uniform::wet`, offset 1088; the vertex stages declare a shorter
block and are unchanged): mechs 0.15, ground and buildings 0.65, or from a
pack material's roughness and metalness. `sun_scene.frag` then darkens the
surface by porosity (to 0.45 for porous ground, 0.8 for sealed metal) and adds
a water film, thicker on up-facing surfaces, smoother than the relief under
it, with a capped sky reflection at a slant and a sharp sun glint. With the
world rain off the field is zero and the shader skips the layer. The older
`weather.x` wetness path (never fed in this runtime) is left as it was.

## Puddles and reflections

Puddles fill for about six minutes, less deeply in light rain, then stop. Full
puddles cover about 12% of flat ground and 24% of low ground, so they stay
separate pools. A quarter to a half of a puddle's colour is reflection, the
most at low angles; the darkened ground shows through the rest. A screen pass
uses the scene colour and depth to reflect the sky and visible scenery. A
second copy after the effects have drawn adds reflections of flashes and
blasts. Without a usable depth copy, the renderer skips the reflection pass.
Pausing freezes the wetness clock. Loading a mission resets the wetness.

Two things are worked out once per frame instead of for each pixel (#1338,
`renderer/wet_ground_stage.inc`). A small compute step averages the sky's
colour, for reflected rays that leave the screen. The CPU marks which 64-pixel
tiles of the screen the effects' light sprites touch (`wet_light_tiles.hpp`).
The second pass skips every pixel whose reflected ray passes no marked tile,
since it could not find any light. This does not change the picture.

Sharing the puddles' shapes between the two passes was tried and left out: it
saved about 0.01 ms and needed another image at render size.

## Drops on the cockpit glass

Water on the glass is simulated, not drawn as sprites: `CanopyField`
(mech3/world_rain) keeps it in screen space, 768 texels across, from frame to
frame. It is visual state only, with its own random numbers, never the
game's. A fine mist of beads settles and evaporates; small drops land, grow and
merge where they touch. Small drops cling; a drop grown heavy enough (more
readily on the steep lower glass than on the nearly flat upper glass) breaks
away and runs straight down the slope, at a speed set by the water it carries,
with only a small kink where it reaches dry glass. It loses water with every
pixel it runs, leaving a thin wet line that breaks into tiny beads, so it
slows; it ends by leaving at the bottom edge, by stopping as a bead that
stays, or by running into another drop and carrying on bigger and faster. It
never fades away in place; beads and trails dry slowly on their own.
The mech's motion moves the water gently: below 6 m/s nothing, above that the
larger drops creep up and out with the airflow; turning drifts the drops
that are already running sideways, steadily, because the glass turns with
the camera. With no
rain, or under cover, the glass dries. The field is stepped, drawn and
uploaded at most 30 times a second. In the RGBA8 canopy texture, R and G
locate the texel within the bead, B stores film and trails, and A encodes radius.

The glass is one polygon over the screen, only for the player's own camera
in the cockpit view (camera mode 1, and only while that camera's world render
runs: `zcls::puffer_step_camera` keeps it out of the zoom window). Just
before it, the renderer copies the scene's colour (`vk_scene.hpp`,
`copy_scene_color`, an RGBA8 image at render size beside the soft-edge depth
copy: 19.8 MB at 3440x1440). The shader uses bead coordinates and radius
to refract the copied scene, so each bead is a small
lens showing the world bent and flipped through it; the mist and trails only
soften what is behind them. Nothing is painted on: no rim, no drawn picture,
only a faint sky sheen where the water is steep. It is hidden wherever the
cockpit's own frame or panels are nearer than 2.5 m, so it only covers the
view out. Cost measured on the RX 9070 at 2560x1080: about 0.3 to 0.5 ms a
frame for the glass (CPU step and render about 0.8 ms each time it updates,
at most 30 times a second, plus the copy).

## Open

- Rain under roofs that the player view's cover rule does not see (only the
  camera's own cover hides the rain).
- The rain is not lit by headlights or weapon light.
- Textures for the combined effects pack: the shapes are drawn by the shader
  today, so the stage needs no asset files.
