# Prepare the models

Start by separating the model the game simulates from the optional HD model the
renderer draws. You need a working base before adding HD artwork. The
[working example](build.md) uses the stock Thor as that base and ships no geometry.

## Original-format base model

`model=thor` in the example's mech row selects the stock Thor's base model and
associated resources. A new mech name alone does not create a new model identity.
Every variant using `model=thor` shares the Thor's HD replacements and pack skin
list. A unique appearance needs its own base-model name.

For a supplied base, the runtime looks for `mech_<model>.flt` in the mounted
mech library. The normal exterior pair is the close model and
`mech_<model>_1.flt` at distance; cockpit/HUD resources must also agree with the
definition. The runtime can read original binary mech libraries and Mech3AX model
JSON in `zbd/mechlib/`, including a matching `materials.json` when needed.
Model entries are combined across mounted sources, with earlier entries winning;
a pack need not replace every stock model.

These are existing load formats, not Blender export instructions. Mech3AX can
convert supported original archives to editable JSON and back. The current pack
tools do not turn a new Blender scene into a complete original-format mech with
materials, motion and gameplay attachments. This guide therefore supplies no
custom-base recipe or example that pretends such conversion has been verified.

## Scale, orientation and transforms

Keep the base's working coordinate system, hierarchy, joint pivots and rest
transforms as your reference. Compare your artwork against that reference in
standing, moving and aimed poses. Camera and crouch distances in the gameplay
definition are in metres; animation and prepared-mesh transforms still have their
own coordinate contracts. A Blender unit setting alone does not establish a
correct export scale or facing direction.

There is no verified general exporter preset for Blender's axes, applied scale or
armature transforms in this workflow. Do not guess a global rotation or scale to
make a broken rig look right in one pose. An exporter must preserve the base
part frames and encode the prepared rig's transforms correctly. Record the
measured dimensions, ground contact, forward direction and exporter version when
that tooling becomes available.

## Parts, joints and motion

MW3 uses named model nodes and motion tracks. Familiar names such as `torso`,
`larm`, `rarm`, `lcalf` and `firepoint01` have roles in the game, but they are not a
complete universal skeleton. Inspect the actual chosen base and both LODs;
different bases can have different rosters and transform conventions.

The example definition names Thor motions for stand, step, walk, trot and run,
and keeps its canned effects and camera bindings. Keeping these names and using
`model=thor` reuses existing resources. A new base must supply or correctly reuse
the motions and resources its definition names, including falls and recovery
where required. An HD mesh does not introduce a new animation controller.

Prepared HD geometry refers back to base parts for ownership, visibility,
placement, joints and anchors. Each required part name must occur exactly once
in the base model. Names are functional bindings, not labels to invent after
export. Incompatible references cause `visual-skeleton-mismatch` when drawing;
the runtime keeps the base model. The current pack checker does not decode this
skeleton and cannot certify the rig just because the archive passes.

## HD geometry and LODs

The native renderer supports prepared `BWMESH` payloads, including the donor-rig
`BWMESH4` used by existing model projects, paired with `BWTEX1` texture payloads.
These are binary formats with batch and rig metadata. A `.glb` renamed to `.bin`
is not one of these payloads.

Schema 3 declares model bindings by base-model name and LOD: 0 for close, 1 for
distance. Each needs both a mesh and matching textures. Prepare and test both
LODs against their own source trees and material batches; the distant model may
omit nodes that exist close up. Copying the close binding to LOD 1 is not proof
that its rig or materials fit the distant tree. No general polygon budget or
automatic LOD generator is supplied by this workflow.

The pack format can describe these bindings today. A supported general model
exporter and build-time skeleton check are still missing; see
[Not supported yet](limits.md). There is no runnable HD-model example here.

## Damage and weapon points

The base and definition govern damage, part loss and gameplay attachment points.
Replacement geometry must follow the corresponding part's visibility when a limb
is destroyed. Keep damaged material/skin relationships intact and test arm loss,
death and both LODs; a standing preview cannot show these failures.

Weapon loadouts name `firepointNN` nodes from the gameplay model through the
definition's `firepoints` records. A painted barrel or an HD bone does not move a
gameplay muzzle. The schema 3 route does not provide the older additional-chassis
route's general socket adjustment recipe. If your artwork needs different weapon
origins, that is unresolved authoring work, not a visual-only manifest field.
See [Define gameplay](gameplay.md) for what the definition actually controls.
