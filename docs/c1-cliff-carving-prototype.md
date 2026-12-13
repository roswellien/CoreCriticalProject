# Carved C1 cliff walls (prototype, issue 1003)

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
- C1 only; other operations need their own extraction and height masters.
- Carved walls skip the parallax height effect (the triangles are the depth);
  they keep their normal maps. A polygon that is only partly steep is handed
  over whole, so its flat triangles lose parallax too. With a strict native
  material sidecar, carved walls draw without normal maps.
- The game culls a node by its original bounds, so a carved bulge (at most
  0.5 m) at the screen edge can be culled a moment early.
- A cliff casts no terrain shadow until its model has been drawn once in the
  mission.
- Ground is not carved: 27 km² of C1 ground would need 60–250 million
  pre-built triangles for 0.1 m bumps. Ground depth is GPU tessellation near
  the camera instead (renderer roadmap WP11, issue 1006):
  [c1-ground-tessellation-prototype.md](c1-ground-tessellation-prototype.md).
