# Draft: add a mech using the Hatamoto-Chi process

This chapter is a worked authoring process for issue #796, developed for #806
against `9da8e82b` plus the accompanying tool changes. Use your own model and a
legally obtained MW3 installation. The metadata-only
[HTM-26T template](../../games/mw3/mod-tools/templates/hatamoto-26t/README.md)
contains no donor model, decoded stock resources, textures or ready-made rig fit.
It is not a complete source until you supply those inputs. Live qualification
remains separate from export, native admission and launcher installation.

The target here is an 80-ton HTM-26T with standard structure, a standard 320
engine, 15.5 tons of standard armour, 16 single heat sinks, two plain PPCs,
two SRM-6s and one ton of SRM ammunition (90 rounds in MW3). Nominal speed
is 64.8 km/h. Confirm the actual Mech Lab mass: 100 rounds displays as 1.1 tons
and raises this configuration to 80.1 tons despite the admission tolerance.
Orion is the motion donor; the model target is 1.04 times Orion's standing
height (12.956793 versus 12.458455 native units). These measurements describe
this fit, not universal dimensions for someone else's controller.

Prepare Python 3.11+, Pillow and NumPy using the pinned requirements in
`tools/release/mod-tools-requirements.txt` and the Muzzle Marker Studio's
`tests/requirements.txt`. Blender 4.2–5.x is required for `.blend` inputs.
The converter also accepts rigid GLB and its documented normalized JSON.
Read the [converter contract](mech-model-converter.md),
[complete-source contract](complete-mech-source.md) and
[distribution policy](../legal.md) before starting.

Run commands from the repository root. Example paths below are your writable
authoring folder, read-only stock installation and chosen native build:

```powershell
$project = 'local/hatamoto/project.json'
$source = 'local/hatamoto/source'
$export = 'local/hatamoto/export'
$stock = 'F:/ReadOnlyMW3'
$runtime = 'local/native-build/mw3.exe'
$blender = 'C:/Tools/Blender/blender.exe'
Copy-Item games/mw3/mod-tools/templates/hatamoto-26t local/hatamoto-template -Recurse
```

Substitute existing paths; do not create an output directory before a converter
run or reuse an existing archive name. These placeholders represent the same
command interfaces exercised for the local Hatamoto candidate. They are not
downloadable media. Keep the original installation read-only, and put builds,
profiles, decoded inputs and packs under `local/` or another owned scratch root.

Prepare the model and controller together. Assemble the body, exterior cockpit
and all four weapon meshes in rest pose. Model the interior cockpit, the one seen in
first person, as its own collection or file in the same world rest pose, aligned with
the exterior, and add an empty named `cockpit_eye` where the pilot's eye should be;
the cockpit step below converts both. Bake procedural colour and wear into
opaque images; keep normal maps as linear OpenGL tangent data. Prepare a separate
distance collection. Apply geometry modifiers before export and give each
corner one rigid influence. Do not let a simplifier blend joints. Hatamoto's
tested export has 35,198 close triangles and 19,937 distance triangles.

Use a current converter when rebuilding HD LODs. It writes single-bone triangles
as rigid BWMESH4 batches using the per-batch GPU geometry path. Marking every batch
as mixed forces CPU deformation, clipping and vertex assembly each frame even for
rigid art. This fixes the Hatamoto HD cost without decimating either LOD or reducing
the worn colour/normal maps. Genuine cross-bone seam triangles retain the CPU
path; keep their count small and measure a live run. Whole-model early GPU admission
still declines while any mixed seam batch remains. Regenerate BWTEX1 and BWNRM2
with the mesh, since their binding tables must match the new batch order/count.

The conversion project records the part-to-bone mappings, visibility nodes,
normalization and fitted absolute rest/reference matrices. Native coordinates
are +Y up and -Z forward; prepared donor coordinates are +Z up and +X forward.
The conversion from native to donor is `(-z,-x,y)`. Matrices are row-major,
acting on column vectors, with translations at indices 3, 7 and 11.
Do not confuse these with glTF's serialized column-major matrices.

Both native base LODs need the real controller hierarchy. Thighs belong to hip,
calves to their corresponding thighs, and **feet directly to hip**, not calves.
The native leg solver reads and writes foot targets in hip space. Keep required
toe channels if the selected motions name them; identity controls are not a
replacement for an incorrectly fitted rest pose. Every HD reference must agree
with its native control. Keep controls unique and inside the actual constructor
subtrees, rather than beside the model's cloned root.

Convert the two HD LODs:

```powershell
python games/mw3/mod-tools/convert_mech_model.py $project $export --blender $blender
```

Inspect `report.json`: height, both triangle counts, bindings, warnings and file
hashes. Repeat into a second fresh directory and compare hashes. The converter
does not export animations, native base geometry, normal maps or the cockpit; the
cockpit has its own command, in the cockpit step below. A renamed PNG
or GLB is not BWTEX1 or BWMESH4.

For the original-format base, supply a native controller JSON for each LOD,
including cockpit, controls and marker nodes. Read/decode the controller only
from your own installation using the existing Mech3AX `unzbd` tool. Do not
rename a stock mech and call its geometry a Hatamoto. The base exporter replaces
the placeholder geometry with the corresponding prepared LOD in each native
drawable's own frame:

```powershell
python games/mw3/mod-tools/build_mech_base.py --controller local/hatamoto/controller-close.flt.json --mesh local/hatamoto/export/hatamoto-lod0.bwmesh --textures local/hatamoto/export/hatamoto-lod0.bwtex --lod 0 --target-triangles 600 --output local/hatamoto/base-close.flt.json --materials-output local/hatamoto/base-close-materials.json
python games/mw3/mod-tools/build_mech_base.py --controller local/hatamoto/controller-distance.flt.json --mesh local/hatamoto/export/hatamoto-lod1.bwmesh --textures local/hatamoto/export/hatamoto-lod1.bwtex --lod 1 --target-triangles 300 --materials-input local/hatamoto/base-close-materials.json --output local/hatamoto/base-distance.flt.json --materials-output local/hatamoto/materials.json
```

Recommended total base budgets are **600 close / 300 distance triangles**;
`--lod 0/1` selects these defaults. The read-only MW3 1.2 survey found Orion
569/267 triangles (17/13 models), Thor 482/285 (13/13), Mad Cat 498/312
(19/13), and Annihilator 580/304 (19/13). Models include all native drawables.
`--target-triangles` overrides the selected LOD's total. Surface area distributes
the budget across rigid owner/visibility/material parts, reserving
`--min-part-triangles 8` (or the original count if smaller). A budget below the
sum of those minima is refused. Deterministic quadric edge collapse operates
within each part, baking source-bone rest positions without crossing native
control boundaries. It rejects inverted/degenerate replacement faces; if it
cannot reach the budget it fails and asks for an authored mesh. It retains
controls, markers and animation, deduplicates positions at micrometre precision
and rebuilds nested bounds. Native projected shadows still use this base with
HD on, so full HD geometry slows **both** modes. The initial 35,198/19,937
triangle base took about 60 seconds for 720 HD-off frames versus about 4 seconds
for stock Orion. Triangle chunking alone does not reduce that CPU cost.

For better quality, author a separate low-poly close/distance pair in Blender or
GLB using the same rig, scale and rigid ownership. Apply modifiers, preserve joint
boundaries and export it with a separate converter project. Pass that pair's
BWMESH4/BWTEX1 files to the same commands with **`--authored-base`** on each:
this skips decimation and refuses geometry above the selected budget. Keep the
HD pair in the visual bindings. Check the HD-off silhouette, feet and muzzles in
game; automatic collapse cannot replace artistic LOD decisions.

Stock bases predominantly use textured materials, with a few coloured faces.
This exporter emits full 8-bit RGB **face materials**: a 15-point barycentric
texture sample replaces corner-only sampling and 51-step quantization;
area-weighted colour travels through collapses. Native flat-colour drawing
ignores per-corner albedo. The result preserves broad paint, with no texture
detail inside a face or tangent normals. Those remain HD features in this tool;
the native format itself does support textures. Use the final distance table as
native `materials.json` for **both** LODs: `--materials-input` retains the close
indices and appends distance colours. The cockpit command then appends its own
materials after that distance table, so run it after both bases and use the
`materials.json` it writes as the final table for all three models.

Remaining geometry is split into identity children of at most 1,023 triangle
corners for the native 1,024-vertex draw/shadow workspace. Raising the budget can
increase model/draw-call counts through chunking, even if the silhouette looks
the same. Chunking makes a model safe; it does not make it fast.
The native loose JSON reader has a 16 MiB limit. Do not raise it to hide an
inefficient export. The initial export exposed a missing admission check for
the shadow workspace. Complete-source admission now refuses models over 1,024
vertices or normals and morph counts above the vertex count, including authored
effect trees; bounded models and live checks are both required.

Write the base pair to `payload/mod/zbd/mechlib/mech_hatamoto.flt.json` and
`mech_hatamoto_1.flt.json`, with the required `mech_hatamoto_hud.flt.json` and
`materials.json` beside them. The HUD model is a separate input; it is not the
distance model. Native admission checks all three through the real readers.

### Cockpit

The cockpit is converted after the two native bases. Describe it in the project's
`cockpit` section ([converter reference](mech-model-converter.md#cockpit)): its source
(`collection` in the same `.blend`, or a separate file), a material map whose output
names start with `hatamoto_`, the glass materials, the screen slots and the base mode.
Leave `damage` out unless you modelled crack and pane pieces; without it the game draws
its crack and ding decals on your glass. Then run:

```powershell
python games/mw3/mod-tools/convert_mech_cockpit.py $project local/hatamoto/cockpit --blender $blender --materials-input local/hatamoto/materials.json --overlays-input local/hatamoto/named-overlays.json
```

`--overlays-input` is the source's existing `named-overlays.json`, if it has one. The
command converts the cockpit from the mech's world rest pose into the torso node's space
and writes, into the fresh output folder:

- `hatamoto-cockpit.bwmesh`, `hatamoto-cockpit.bwtex` and `hatamoto-cockpit-marks.json`,
  the HD cockpit: copy them to `payload/visuals/`;
- `mech_hatamoto_hud.flt.json`, the generated native cockpit (cage, `grill`, glass, the
  nine crack/ding/pane nodes and one node per marked screen slot 0-2), the final
  `materials.json` and `named-overlays.json`: copy them to `payload/mod/zbd/mechlib/` and
  `payload/mod/zbd/`, and the `images/` folder to `payload/mod/images/`;
- `cockpit-visual.json`: add it to the `visuals` list in `pack.json`, and set
  `min_engine_version` to the first release that supports cockpit visuals;
- `cockpit-report.json`: the eye, the exact definition line, the cage line and the
  eye-in-box pre-check.

Paste the report's `"camera" ("attach" ("desired_pos" (x y z)))` line and its
`"hud" ("cage" ("hatamoto_cage"))` line into the definition. The command refuses an eye
outside the generated cockpit's box grown by 0.25 or at the game default, as admission
would. It verifies its own files before writing them, including that every damage piece
you mark has its native node. For cockpit normal maps, run `prepare_mech_normals.py` on
`hatamoto-cockpit.bwtex` with a recipe keyed by the cockpit output names and add the
result as the visual's `normals` role. `base` mode `authored` takes your own low-poly
cockpit instead of decimating the HD one. Alternatively borrow a stock cockpit through a
`cockpit` share with slot `hud` and the stock cage name, and convert the HD cockpit in
`stock` mode, fitted to that stock mech's eye; no native cockpit is written then.

Prepare normals with an explicit map recipe. Its keys must be the BWTEX output
names (`Body`, `Variant`, `Weapons`, `Window` here), which can differ from long
Blender material names. The template supplies an example. `null` means an
explicit unperturbed material; it does not invent a flat image. For this model
Body/Variant/Weapons use a 10.20 tangent-slope bake, the project's 12x-equivalent
target. Window is unperturbed. This does not set a global player's option:

```powershell
python games/mw3/mod-tools/prepare_mech_normals.py --textures local/hatamoto/export/hatamoto-lod0.bwtex --maps local/hatamoto/normal-maps.json --output local/hatamoto/lod0.bwnrm
python games/mw3/mod-tools/prepare_mech_normals.py --textures local/hatamoto/export/hatamoto-lod1.bwtex --maps local/hatamoto/normal-maps.json --output local/hatamoto/lod1.bwnrm
```

The native `ultra` mech-normal setting uses the complete bake; lower tiers scale
it down. Do not enter `12x` as a tier name. Inspect relief under moving light;
the numeric bake alone is not a calibrated image comparison. Copy each mesh,
texture and normal sidecar into the payload and reference them in its matching
LOD's model binding. Keep `needs_gameplay: true` and `mech-model:hatamoto`.

Use the template's authored definition and row, or write equivalent metadata for
your own mech. Its eye and cage lines come from the cockpit report. The six explicit `sink` items are in addition to ten engine sinks;
six items do not mean six total sinks. Omitted `internal` means standard structure.
The template's armour allocation sums to 248 points. A plain `PPC` is distinct
from `ERPPC`. Plain PPC support requires SMALL FIXES, on by default; turning on
original gameplay compatibility disables that weapon. Do not change the loadout
to make an unsupported runtime appear qualified.

The six gaits are owned motion files. Original decoded motion JSON can retain
its existing serialization; do not round-trip its fields through a conventional
quaternion object. Historical Mech3AX rotation fields **x,y,z,w are file order**,
read as native **w,x,y,z**. When converting native WXYZ samples, assign those
four values to named XYZW fields in that order. Identity is
`{"x":1,"y":0,"z":0,"w":0}`. The conventional-looking opposite field mapping
turns the hip upside down. Verify every key, loop endpoint and root stride.
Do not repair that mistake with a solver or animation workaround.

The template explicitly shares seven Orion actions, 33 effects, voice and four
stock UI icons through `mech-stock-shares.json`. A shared icon is an Orion icon,
not newly authored Hatamoto artwork. Shared actions still require a compatible
rig at both LODs. Own footprint/eject/NARC effects and any own audio/images need
their actual payload files, declarations and consumers. The example recipe is
not permission to leave missing files or declare every missing sound optional.

Place firing points near the end of authoring, after fitting and scaling. Open
the exact close BWMESH4 in [Muzzle Marker Studio](../../games/mw3/mod-tools/muzzle-marker-studio/README.md).
Place one marker per weapon: left/right PPC on firepoint01/02, torso SRM-6 on
03/04. Inspect front and both side views. Save editable markers and export MW3
bindings. Package the close/distance native JSON files at the root of a decoded
gameplay ZIP; then run the Studio writer:

```powershell
python games/mw3/mod-tools/muzzle-marker-studio/build_firepoint_pack.py --bindings local/hatamoto/final.mw3-firepoints.json --mesh local/hatamoto/export/hatamoto-lod0.bwmesh --gameplay local/hatamoto/base-pair.zip --model hatamoto --id hatamoto-muzzle-review --name "Hatamoto muzzle review" --version 0.1.0 --output local/hatamoto/muzzle-review
```

Integrate the writer's two `mod/zbd/mechlib/*.flt.json` outputs into the complete
source, then rebuild that one complete pack. Do not ship a separate marker pack
as a required installation step. Keep the mesh digest unchanged between picking
and export. The writer uses native preserved `original` matrices when present
and updates their translations as well as the decomposed fields. Editing only
`translate` while leaving `original` intact has no native effect.

Build and check using a runtime implementing complete-source and stock sharing:

```powershell
& $runtime --check-mech-source $source --install $stock
python games/mw3/mod-tools/complete_mech_builder.py $source local/hatamoto/packs --native-runtime $runtime --stock-root $stock
python games/mw3/mod-tools/pack_checker.py local/hatamoto/packs/corecritical-hatamoto-chi-0.1.4.mw3pack --runtime $runtime --install $stock
```

The pack checker passes the explicit runtime/install through stock-share
validation. Admission checks the cockpit's cage node and eye; the pack check checks
the cockpit marks; the cockpit command's self-check covers its HD files and damage
nodes. Nothing else decodes the HD cockpit before the game loads it. The checker
enables the candidate for IA only inside its temporary profile,
matching a fresh launcher install; otherwise a new mech's own visual target
would appear unavailable. It never changes the player's profile. Errors such as
`stock-share-invalid`, `visual-skeleton-mismatch`, material-name mismatch or an
unresolved common service need correction, not ignored warnings or forged
capability/version fields. Before shipping, assign the first supporting released
engine version; the development template does not invent that version.

Install the resulting archive through Mods & Packs in an isolated test launcher
data/library and write directory. PackManager must verify and install the archive,
with IA/MP ticks and visuals on, leaving the stock campaign unticked. In the local
development check the same launcher API is called by a small scratch C# harness
with explicit data and profile roots. No normal user data root is used. Compare
every installed file with the final archive and preserve its SHA-256.

Live acceptance must use that exact installed archive. Select the added roster
entry in IA and the Mech Lab, run at least 600 frames, and compare stock Orion
under the same mission/seed/input sequence. Observe upright pose, both feet
planting, position advancement and projectiles spawning from each PPC marker.
Check close and distant draw emission. Repeat with the library's visuals off,
keeping gameplay and SMALL FIXES on; `--original` is not an HD-only switch.
Check the cockpit in first person. With HD on: the HD cockpit draws, the glass is
tinted and see-through, screen slots 0-2 animate the right way up, the view sits at
the intended eye and nothing clips while the torso turns and pitches. With visuals
off: the native cockpit draws from the same eye and its glass stays see-through. A
head hit shows a crack or ding in both modes and the reset clears it. A detached
photo camera hides the cockpit.
Inspect screenshots as well as pose/projectile logs. Record failures and frame
counts explicitly. Admission, replay, loaded-file messages and a preview image
cannot substitute for live play.

This draft does not qualify fall/get-up fitting, limb damage, saved-pilot removal
recovery, two-machine multiplayer or release packaging. Those need their own
observations; multiplayer peers must agree on gameplay bytes and stock sharing.
Normal/colour sidecars are cosmetic, while base geometry, definitions, motions
and marker edits affect gameplay identity. Keep donor and derived media, compiled
runtime code, archives and private captures out of Git. The local issue-806
report records the exact checks, observations and any blocking failure for this
candidate; this chapter does not promote it to a released pack.
