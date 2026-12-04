# Not supported yet

You can build and check the [stock-model example](build.md) with the matching
source tools and native runtime. You cannot currently follow a complete public
Blender-to-playable-custom-mech workflow using only the launcher and packaged
Mod Tools preview. Plan around these gaps before commissioning or exporting art.

## A complete public authoring bundle

The current source-preview package list lacks the schema 3 builder, checker,
shared pack modules and schemas. The tutorial requires access to the matching
sources. The launcher can install packs, but cannot build them. A source file
existing in development does not make it a shipped tool for outside modders.

## A supported model exporter

No general shipped exporter takes a Blender/GLB/FBX model to the prepared
`BWMESH4` geometry and matching `BWTEX1` materials used by HD mech packs.
Existing converters/helpers consume particular prepared projects and metadata.
They do not supply a reusable external-modder workflow for skeleton fitting,
batch bindings, transforms, UVs, both LODs and damage.

The runtime can load supported original-format model data and Mech3AX JSON.
That does not supply a complete custom-base exporter, compatible motion set,
cockpit or weapon attachments. There is no verified custom original-format base
example in this guide. Borrowing stock art solves the base requirement only when
that stock appearance and gameplay structure are intended.

## Build-time skeleton validation

The manifest contract calls for the pack tool to check the HD model against its
base skeleton, but the current builder/checker validates declarations and file
integrity without decoding that rig. The runtime checks bindings when drawing
and can fall back with `visual-skeleton-mismatch`. A passing pack check therefore
does not certify your custom geometry.

## Schema 3 presentation authoring

Do not assume older additional-chassis options for silhouette icons, base-skin
labels, HD-bone weapon sockets or legacy appearance upgrades can be copied into
a schema 3 manifest. Those older projects use a different registry/coordinator
and capability contract. The current tutorial has no verified general recipe
for these features on a newly supplied schema 3 model.

Prepared named skins and per-LOD bindings exist in the current runtime, but this
guide has no independently exported custom skin to demonstrate their drawing.
It documents their selection rules and required payloads without pretending that
a PNG plus a manifest is a working skin pack.

## The older additional-chassis route

`build_chassis_pack.py` produces schema 2 `additional-chassis-v1` packs. Its
prepared-controller route needs already prepared meshes and textures; its legacy
route needs a resource descriptor, compatible native resources and explicit
runtime capabilities. `prepare_legacy_chassis.py` uses separately installed
Mech3AX tools to convert supported local MW3/PM donor data. `MW3ICON1` is a
prepared silhouette mask, not a geometry exporter.

These tools package or convert specific inputs; they are not an alternate public
Blender import path. The older route is not extended for the current mod-engine
workflow. Do not lower required capabilities or edit runtime profiles to make a
prototype appear compatible. Native payloads and a schema 3 `gameplay.root` are
different routes, not interchangeable manifest spellings.

## What still needs playtesting

Third-party feed addresses are not yet a supported launcher authoring route.
For eligible distributable content, players can install a `.mw3pack` file by hand
through the launcher, with no update source. Do not promise automatic updates
from your own feed.

The example proves building, checks, runtime mounting and selection on the
Instant Action commander list. It does not prove launcher import, Mech Lab
interaction, mission driving, HD rendering, damage, additional skins, multiplayer
or saved-content compatibility. Test those boundaries using
[Install and test](testing.md) before describing your own pack as playable.
