# Carved cliff walls (prototype, issues 1003 and 1011)

Operation 1's mesa cliffs are flat walls in the original terrain. This
prototype gives them real geometric depth, drawn only: the game keeps reading
the original terrain for ground height, shots, collision and craters
([terrain-ground-query-findings-2026-12-11.md](terrain-ground-query-findings-2026-12-11.md)).

## What it does

- `games/mw3/mod-tools/editor/core/terrain_detail.py` writes a sidecar of
  draw-only terrain models. Steep polygons (cliff walls) whose texture matches
  `txwall*` and has a height master are cut into triangles at most 1.75 m on a
  side and pushed horizontally by that height master, sampled through the
  polygon's own texture coordinates, so the carving lines up with the painted
  rock and its normal map. Other polygons are copied unchanged.
- Defaults chosen by the owner: at most 0.5 m out and 0.5 m in, ledges
  sharpened (`--ledge-sharpness 4`). 1 m out / 3 m in deformed smaller rocks
  that share the cliff texture.
- Carving fades to zero at edges shared with anything not carved (rims, valley
  floors, water, map borders), and shared corners and edge points are computed
  once, so carved walls meet their neighbours without cracks.
- The runtime option `--cc-terrain-detail FILE` loads the sidecar (format
  `CCTDTL03`, which flags carved polygons explicitly). For each matching
  terrain model, the model draw (`zmod::draw_model`, `gmod_detail.cpp`) hands
  the carved polygons' triangles to the GPU geometry path, even in legacy
  geometry mode, and draws every other polygon from the game's own model,
  skipping the carved ones. The CPU draw therefore keeps the original
  polygons, materials and baked light. Without the GPU path, or once a crater
  changes the model, the whole original model draws.
- The carved terrain also casts sun shadows (`--cc-sun-shadows 1`): the
  renderer cuts the sidecar meshes into 40 m tiles and draws only the tiles
  that can reach the shadow map. A tile casts only while its model matches
  the game's model in the current world, which is known once that model has
  been drawn. Before this, terrain only received sun shadows.

## Building and running

```
python games/mw3/mod-tools/editor/core/terrain_detail.py <c1 gamez extraction> c1-cliffs.bin \
    --height-dir <C1 height masters>
mw3 <install> --mission c1m2 --cc-terrain-detail c1-cliffs.bin ...
```

The extraction is the unzbd output (`nodes.json`, `models.json`,
`materials.json`, `textures.json`); the height masters are the
`<texture>-height-master.png` images matched to the HD Operation 1 textures.
Both, and the sidecar, are local files and stay out of Git.

## Measured (RX 9070, uncapped, fly view with carved cliffs on screen)

| | ms per frame |
| --- | --- |
| No carving, sun shadows on | 0.42–0.47 |
| Carved, sun shadows on | 0.73–0.82 |
| No carving, sun shadows off | 0.46–0.52 |
| Carved, sun shadows off | 0.58–0.65 |

The first draw of each cliff texture's normal map costs a one-time decode of
about 0.25 s. Missions c1m2 and c1m3 ran with the launcher's full pack set and
exited cleanly.

## Limits

- Draw-only: shots and mechs meet the original flat wall, up to 0.5 m from
  the drawn rock.
- Carved walls skip the parallax height effect (the triangles are the depth);
  they keep their normal maps. A polygon that is only partly steep is handed
  over whole, so its flat triangles lose parallax too. With a strict native
  material sidecar, carved walls draw without normal maps.
- The game culls a node by its original bounds, so a carved bulge (at most
  0.5 m) at the screen edge can be culled a moment early.
- A cliff casts no terrain shadow until its model has been drawn once in the
  mission.
- Loading a world's sidecar stalls the game thread at that world's first
  terrain draw (seconds on a slow drive, see above); it is not read in the
  background yet. The sidecars are large and uncompressed.
- A model a crater replaced keeps casting the carved shadow until the new
  model is drawn and looked up; around a world switch the render thread may
  draw one frame of shadows from the previous state.
- A sidecar rewritten after startup is caught by its size and write time, not
  a content hash.
- Heights for C2–C4 come from the HD normal maps (or, for five textures, the
  albedo), not reviewed height masters.
- Ground is not carved: 27 km² of C1 ground would need 60–250 million
  pre-built triangles for 0.1 m bumps. Ground depth is planned as GPU
  tessellation near the camera (renderer roadmap WP11).

## Every operation (issue 1011)

Issue 1011 carries the carving to C1's rock trims and to operations 2, 3 and
4. Operation 4 has two worlds, `c4` and `c4b` (missions 4 to 6), so there are
five sidecars.

### Which textures are carved

`terrain_detail.py --operation <world>` picks the world's carved textures from
`OPERATION_TEXTURES`; `--texture` still overrides it. The lists come from a
survey of steep terrain area by texture in each world, then a look at every
candidate's HD texture. Only natural rock is carved; built walls (bunkers,
dams, mine pits, concrete, metal panels) stay flat even where they are steep.

| World | Carved | Steep area carved | Left flat (steep) |
| --- | --- | --- | --- |
| c1 | `txwall*`, `txtrim01`, `txtrim02` | 729,000 of 737,000 m² | `com*`, `bwall05`, `c1conc*`, `m4*` (built) |
| c2 | `cave01`–`cave03`, `gwall01`, `gwall02`, `gmoss01`, `rocktop03` | 1,390,000 of 1,626,000 m² | `cave04`, `refwall01`, `canlwal02`, `minepit*`, dams (built); untextured polygons; grass ground |
| c3 | `wallface01`, `wallface03` | 2,238,000 of 2,328,000 m² | `m5clstwall`, dome, column and concrete walls (built) |
| c4 | `rockcliff01`, `clifwall01`, `clifwall02`, `rocktop03` | 101,000 of 132,000 m² | station walls (built); `mount01` (ground texture on a few steep triangles) |
| c4b | `volcano02b`, `volcano03`, `volcano04`, `c4_underground14`, `wallice01` | 305,000 of 376,000 m² | lava (`lava01d`, `lava02d`, `c4_underground15`), ice edges (`edge01`, `edge02`), panelled rock (`c4_underground18`) |

### Height maps

C1 keeps its reviewed height masters. C2–C4 have none, so heights were made
from the installed HD packs: each texture's HD bank entry gives its colour key,
the key finds the pack's normal map, and the normal map is integrated into a
height map (`frankot_chellappa_height` from
`tools/remaster-launcher/generate_surface_heights.py`). Carving shrinks every
height map to 24 pixels, so this loses nothing that matters. Five rock textures
have no HD normal map (`cave03`, `rocktop03` in c2 and c4, `c4_underground14`,
`volcano04`); their heights come from the albedo's brightness, which is rougher
and should be replaced by reviewed masters. All of these images are local.

### Loading one operation at a time

Node names such as `g0012` repeat in every world, so a single sidecar can only
cover one. `--cc-terrain-detail FILE` may now be repeated, once per world. At
startup every file's layout is checked and only each model's name and original
positions are kept; the meshes stay on disk. The first time the game draws a
terrain model whose original positions match a file, that file's meshes load
and every other file's are released. The original positions, not the name or
a mission number, decide which world's mesh draws, so the runtime needs no
operation table and a crater-cut or unknown model still draws as authored.
Terrain shadow tiles are cut on the render thread only for meshes matched in
the current world and freed when they stop matching.

A file that is missing or malformed at startup stops the game, as before. One
that changes or breaks after startup is reported as an error and that world's
terrain draws as authored.

### Shipping in the environment packs (not done here)

Each operation's environment pack (`com.mw3remaster.textures.operationN`)
could carry its sidecar, for example `environment/terrain-detail/<world>.bin`
(two files for operation 4), listed in the pack manifest with its hash. The
launcher's planner would add one `--cc-terrain-detail` per active pack's file,
behind a graphics setting, the same way it adds `--cc-environment-pack`. The
sidecars are 21–460 MB uncompressed (see below), so they would want
compression in the pack. Packs are not built or published by this change.

### Sizes, frame time and memory

All measured on the RX 9070 with the installed HD packs, `--cc-lighting
normal`, parallax high, sun shadows on, uncapped (`--cc-vsync 0`), free camera
at a carved cliff under a low sun, mean over frames 300–1500.

| World | Sidecar | Carved triangles | Original ms | Carved ms |
| --- | --- | --- | --- | --- |
| c1 (cliff view) | 155 MB | 1,604,000 | 0.68 | 0.56 |
| c1 (trim view) | | | 0.68 | 1.04 |
| c2 | 281 MB | 2,910,000 | 0.40 | 0.65 |
| c3 | 457 MB | 4,739,000 | 0.99 | 1.42–1.44 |
| c4 | 21 MB | 219,000 | 0.96 | 1.00 |
| c4b | 60 MB | 616,000 | 0.45 | 0.58 |

Single runs vary: the c1 cliff view came out faster carved, and one early c3
pair swung by 1.3 ms in each direction, so c3 was repeated twice (the range
shown). Carving costs up to about 0.45 ms where a lot of carved wall is in
view.

Playing c3 (the largest sidecar) peaked at 9.9 GB of working set against
9.3 GB without carving: about 0.6 GB for the meshes, their GPU draw copies and
the shadow tiles.

The first terrain draw of a world waits while that world's sidecar loads:
8.4 s for c2 and 14.7 s for c3 on the drive used here, which reads these
files at about 40 MB/s when they are not cached. Reading is the whole cost;
parsing is a block copy and a check per corner.

Missions c1m2, c2m1, c3m1, c4m1 and c4bm4 ran with the launcher's full pack
set and every sidecar given, each loading only its own world's file, with no
errors and a clean exit. With no sidecar given, a c2 frame is pixel-identical
to the same frame from the #1005 build.
