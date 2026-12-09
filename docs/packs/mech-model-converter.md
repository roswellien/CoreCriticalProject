# Mech model converter v1

`games/mw3/mod-tools/convert_mech_model.py` converts rigid rest geometry to
`<model>-lod0.bwmesh`, `<model>-lod0.bwtex` and the corresponding LOD 1 pair.
`report.json` records triangle counts, bounds, owner/visibility/material bindings,
warnings and SHA-256 identities. Output is deterministic, without timestamps or
absolute source paths. A failed conversion leaves no partial output directory.

```powershell
python games/mw3/mod-tools/convert_mech_model.py project.json local/export --blender C:/Tools/Blender/blender.exe
```

Requires Python 3.11+ and the already hash-pinned Pillow in
`tools/release/mod-tools-requirements.txt`. Blender is user supplied, never
downloaded. Supported versions are 4.2–5.x, checked before scene loading. It runs
in background mode with scene auto-execution disabled and `--offline-mode`
before the scene argument, and does not save the input. Give every rebuild a
fresh output directory. Inputs are read-only; place derived projects, images
and exports outside an original
installation. No profile or game directory is inferred.

## Project reference

The closed [project schema](schemas/mech-model-project-v1.schema.json) describes
version `1`. Paths resolve relative to the project; absolute input paths are
also allowed. The project is build-only and must not enter a pack payload.

| Field | Meaning |
| --- | --- |
| `model` | Target model identity, lowercase ASCII, at most 15 bytes. |
| `motion_donor` | Controller identity for the report, such as `orion` or `owens`; does not copy resources or change gameplay. |
| `target_height`, `donor_height` | Standing heights in native model units. Actual normalized geometry must match target within 2%; each LOD can explicitly set `height_tolerance` up to 0.1 for reduced extremities. Target must be 0.5–2 times donor height. No automatic rescale hides mistakes. |
| `normalization` | `axes`: three signed input axes giving output X/Y/Z; `units`: uniform multiplier; `offset`: output-space translation. Donor space is +X forward, +Z up. For native `(x,y,z)` use `[-Z,-X,+Y]`. |
| `rig.bones` | Ordered `{name, control, parent, rest}` records. Parent index precedes child, `-1` denotes root. Rest matrices are absolute donor-space, row-major, column-vector affine matrices; translation indices 3/7/11. Empty control inherits its ancestor's owner. |
| `rig.references` | Ordered `{name, rest}` source controller reference poses in donor space. Use the fitted standing reference, not unrelated DCC local matrices. |
| `rig.hip_drop`, `walk_x`, `walk_z`, `ground_reference` | Existing BWMESH4 solver parameters; walk arrays are left/right foot references. Toe behavior follows explicit bone/control/parent assignments. The runtime solver is unchanged. |
| `lods` | Exactly two entries, index 0 close, index 1 distance. Each has `source`, `parts`, `controls` and `emitters`. Source is `.blend`, `.glb` or normalized `.json`. |
| `lods[].objects`, `collection` | Optional exact object selection, and Blender collection selection. Otherwise all scene meshes participate, including hidden ones. No automatic LOD creation. |
| `lods[].armature`, `armature_world` | Optional Blender root rest placement, recorded as a 16-number row-major matrix. Scene armatures export in rest pose. |
| `lods[].controls`, `emitters` | Unique native node names and drawable node names for that LOD. These are declarations; native complete-source admission verifies them against actual resources. |
| `lods[].parts` | Exact object-name map. Each part specifies either `bone` for a rigid object or `groups` mapping source vertex groups/skin joint names to canonical bones, plus `visibility` mapping owning control to drawable node. |
| `materials` | Exact source material names, each with one of `image`, `color` (sRGB RGB 0–1) or `source_base_color: true` (GLB only). Optional `output_name` supplies a safe 1–31-byte BWTEX name for long DCC names. Explicit image/color replaces the scene shader. |
| `triangle_owner` | Default `strict` refuses triangles crossing control owners. Explicit `majority` permits 2:1 seam triangles and reports their count; ties always refuse. Every corner remains singly bound. |

Required canonical bones: `Pelvis`, `Torso_Twist`, `Upperarm_Left/Right`,
`Forearm_Left/Right`, `Thigh_Left/Right`, `Calf_Left/Right`, `Foot0_Left/Right`.
Required source references: `hip`, `torso`, `larm/rarm`, `lthigh/rthigh`,
`lcalf/rcalf`, `lfoot/rfoot`. Additional bones/references are explicit project
data. Leg rest pivots must descend in +Z-up space and have nonzero lengths.

## Supported inputs and errors

GLB 2 supports scene/node matrices or TRS, triangle primitives, position,
normal, UV0 and rigid JOINTS_0/WEIGHTS_0. Column-major matrices and top-origin
UVs are converted once. Skinned meshes ignore their mesh-node transform. Each
joint world matrix multiplied by its inverse bind must be identity (within
0.001 per element); omitted inverse binds default to identity. Posed or
inconsistent skins refuse conversion. All joint indices and supplied inverse
bind matrices are validated, including unused entries. POSITION, NORMAL and
inverse binds require floats; weights require floats or normalized unsigned
bytes/shorts, and joint indices require unsigned bytes/shorts. Sparse accessors,
extra influence sets, morphs, compression and required extensions refuse
conversion. Source base color supports constants
or embedded PNG/JPEG with repeating UV0; alpha, texture transforms and other
material inputs refuse. Explicit baked image/color assignments bypass source
shader interpretation and are reported as such.
GLB base-color factors multiply in linear space before sRGB/RGB565 encoding,
following the [glTF material contract](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#metallic-roughness-material).

Blender extracts unmodified rest corners, loop normals, active UVs, material
names and original influences. Apply geometry modifiers and bake shape keys
before export. Source shader evaluation, imported animation and procedural
baking are outside the core. The normalized intermediate is JSON version 1:
`objects` contains `{name, material, vertices}` records; each triangle corner
is `{position:[x,y,z], normal:[x,y,z], uv:[u,v], weights:[[group,weight],...]}`
in source world space. Rigid object assignments may have empty weights.

Every nonzero skin influence participates in validation. Multiple influences,
missing bindings and non-unit weights refuse; the tool never picks the largest
weight. Other errors name the LOD and object/material or project field: unknown
mapping/visibility, absent LOD, duplicate names/JSON keys, unsafe native names,
nonfinite/singular transforms, degenerate normals and wrong height/axes.

Limits match the readers: 256 bones, 128 references, 256 batches/images,
4096-square opaque textures and 512 MiB per prepared payload. Triangles sharing
owner, visibility and material are further grouped by their exact donor bone.
Uniform triangles use BWMESH4's single-bone batch field, enabling the existing
per-batch GPU geometry path without changing their bone-local vertices. Only triangles
whose corners span bones retain per-corner indices and CPU deformation. Bones
with the same native owner remain distinct; merging them would lose child motion.
Whole-model early GPU admission still declines while any mixed seam batch remains.
Large groups split at 60,000 corners (triangle aligned, below 65,535). Excess
batches refuse; splitting does not duplicate textures or normal images.
Per LOD, work is also capped at 1,000,000 corners in each source/prepared
representation, a conservative 512 MiB cumulative expansion/allocation allowance
and 128 MiB decoded RGBA image
data. Reservations precede expansion and decoding; shared accessors and repeated
instances consume the same cumulative allowance. GLB traversal admits at most
4,096 nodes, 128 levels and 4,096 primitive instances. These work budgets may
refuse inputs below the binary format limits. Every bone/reference matrix must
have a finite 3×3 determinant with magnitude at least `1e-12`, matching the native
reader. Unnamed GLB materials resolve to `material_<index>`; duplicate resolved
names refuse even with explicit project colors.
Images become vertically flipped RGB565 with the existing SHA-256-derived
64-bit pixel identity. No normal, alpha, emission or PBR sidecar is generated.

## Prepared measured rigs

The native BWMESH4 reader accepts 8 (measured hinges) and 24 (measured hinges
with torso-relative shoulder limits). Add 1 to enable the ground reference.
The flags select the visual solver. The controller still owns physics, damage
and firing. The existing converter project continues to emit its legacy modes.

A measured rig requires axis markers for both calves, forearms and feet,
and at least three sole points per side under its foot or toe bones. The
shoulder mode also requires torso-parented axis, minimum and maximum markers
at each shoulder socket. Legacy Axman exports with flags 6/7 require a fresh
export using the modular flags. UV identity does not depend on these flags.
Check or rebuild sidecars that bind the full mesh identity.

## Native admission and evidence

Place the pair in the complete source's `payload/` and reference it with two
schema 3 model bindings (`lod: 0/1`, `mesh`/`textures` roles). Rebuild the manifest
file hashes, then use `mw3.exe --check-mech-source SOURCE --install STOCK` and
`complete_mech_builder.py`. The converter does not claim native resource closure
from its declared donor roster. It neither reads nor packages donor media.

The synthetic converter suite runs in the root CTest/`tools/check.py` checks.
Install its existing dependency first with
`python -m pip install --require-hashes --only-binary=:all: -r tools/release/mod-tools-requirements.txt`
(Windows CPython 3.11–3.14 or CI's Linux x64 CPython 3.11). CI runs this install
before CTest. Native-reader and Blender integration tests additionally require
`MW3_CONVERTER_READER` and `MW3_CONVERTER_BLENDER`; otherwise those two tests skip.
Synthetic tests exercise conversion and native prepared readers without game
data. Private Raven/Hatamoto conversion, structural comparison and hidden native
run results belong in the task's local acceptance report. Offline conversion or
reader acceptance alone does not demonstrate walking, firing or live LOD draws.

The phase-1 local qualification used the same converter with two projects:

| Input | Close / distance triangles | Demonstrated boundary |
| --- | --- | --- |
| Accepted Raven scene, Owens fit | 16,586 / 7,128 | Both native LOD draws, live gait and laser firing. Bone/rest/reference/fit data match the accepted export exactly; close corners differ only by float rounding and ordering. |
| HTM-26T Hatamoto-Chi scene, Orion fit, 1.04 times Orion height | 35,198 / 19,937 | Visuals admitted and packaged in a scratch complete source. Live draw/walk qualification uses the unmodified Orion controller separately, rather than qualifying that placeholder controller. |

Both project rebuilds were byte-identical. Raven's distance source protects rigid
joint boundaries before simplification, because the historical decimator created
blended weights. Its small seam geometry/UV/binding differences are recorded in
the private comparison; this is not a byte match to that historical distance
mesh. The matched color-only native runs have identical sampled gait, donor-pose
and firing observations. The converter does not regenerate Raven's optional
normal sidecars. Hatamoto's collapse foot corrections and clip-join jumps remain
open; these checks do not qualify all actions, damage, terrain contact, final
gameplay stats or a distributable phase-2 pack.

The scratch source also exposed an existing admission/runtime mismatch: complete
source admission requires feet beneath calves, while stock Orion has feet beneath
the hip. Its admitted placeholder controller does not establish valid Orion
locomotion. The phase-1 Orion visual override and complete-source packaging are
separate checks; end-to-end Hatamoto pack/controller qualification remains open.
