# Textures and skins

Community Thor B uses the stock Thor's materials and eight original paints from
the local installation. The verified archive contains no image or texture payload.
This page explains the supported binding rules so you can assess an existing
prepared asset set; it is not a verified image-to-skin tutorial.

## Prepared colour and material data

An HD model's `textures` role takes prepared `BWTEX1` data, not loose PNG, DDS,
Blender materials or a texture directory. The payload contains a material-image
table and one image index for each geometry draw batch. The order must match the
exact mesh and LOD. Matching filenames do not prove matching batch assignments.

The existing source-image preparation helper converts colour images to RGB565,
limits them to 2048 pixels on each axis and flips them vertically for its native
UV convention. Those are that helper's rules, not a promise that arbitrary
images will be converted when a pack is built or installed. Preserve source UVs
and material names in the authoring project. Check seams, underside faces,
cockpit materials and distance transitions in game.

## Normal and other maps

Prepared normal-map helpers use linear OpenGL tangent-space normals. They do not
apply colour conversion, invert the green channel or bake normal strength. A
DirectX normal source needs the appropriate conversion before preparation; simply
tagging it as a normal map does not change its convention. Normal helpers accept
images up to 4096 pixels per axis, but a valid sidecar also needs its exact
batch/surface identities and format-specific byte limits.

Existing normal formats include `BWNRM2` batch bindings and `BWSNR2` source-surface
bindings. They are different contracts; do not exchange them by renaming files.
The runtime also has material and emission paths, but there is no verified general
Blender material exporter for this mech-pack route. There are no universal
`roughness.png`, `metallic.png`, ambient-occlusion or emission filename conventions
that the pack builder discovers automatically. Keep those source maps, but do not
promise that they affect the game until a compatible prepared payload is exported
and its draw is tested.

## Original paints and added HD skins

The example's generated definition retains the Thor's `skins` block. The first
original paint lists texture names; alternative paints use suffixes such as `_b`,
and damage has its own bindings. These are original game resources, independent
of named prepared HD skins. Do not replace the block with a list of PNG paths.

An added HD skin is a schema 3 `skin` visual with a target such as
`mech-model:thor`, a display `name` and a prepared `textures` payload. It may also
name prepared `normals`. Its target is the **model name**, not the mech row or pack
ID. Community Thor B and the stock Thor consequently share that HD skin list.

## Per-LOD skin selection

- `lod: 0` binds the close skin; `lod: 1` binds the distant skin.
- Omitting `lod` makes one prepared texture payload serve both LODs. This is only
  appropriate when that payload fits both material-batch layouts.
- A close/distant pair with the same target and name appears once in the Mech Lab.
- Within one pack, do not mix a no-LOD binding with an explicit LOD for the same
  target and name. It is `visual-duplicate-binding`.
- Across enabled packs, the first eligible binding in visual order wins for each
  LOD independently. Two packs may supply the two halves of the same named skin.
- If only one LOD wins, the runtime uses it for the missing LOD and warns with
  `visual-skin-lod-fallback`. Listing the skin does not prove the fallback looks right.

The selected identity is the plain model name and the exact authored skin name.
Keep both stable, including case, across updates. A missing skin falls back to
the model's default appearance while retaining the choice for when it returns.
Selections belong to individual mech slots; sharing a skin list does not force
all variants to choose the same paint.

A skin-only pack dressing a model another pack adds should declare that pack as
a dependency. Without an available target or required pack, it is left out. The
example does not exercise these rules visually; include close/distant drawing,
save/reload and removal tests in your own [test record](testing.md).
