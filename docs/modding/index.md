# Add a mech to Core Critical: MW3

Build a data-only asset pack that adds a selectable mech to MechWarrior 3.
This guide is for modders who know modelling tools but are new to Core Critical.
Start with the working stock-model example, then read the model requirements before
planning your own artwork.

## What you can build

The verified example adds **Community Thor B**, a separate 70-ton Clan heavy mech.
It borrows the Thor's original model, motions, sounds and paints. Its definition is
generated from your own game installation. It does not replace the stock Thor.

Every new mech needs an original-format base model. You may borrow a stock model
or supply a compatible one in the gameplay payload. An HD model is an optional
layer on that base, never a substitute for it. This keeps the mech visible when
HD visuals are off and gives players the same gameplay model in multiplayer.

**Bringing your own Blender model is not an end-to-end supported workflow yet.**
The runtime accepts prepared HD models, but the tools used here do not include a
general Blender, GLB or FBX exporter for those payloads. The pack builder packages
existing files; it does not convert geometry or rig a mech. Read
[Not supported yet](limits.md) before investing in a custom model.

## Requirements and access

- A legally obtained MW3 installation and a compatible Core Critical native runtime.
- Windows PowerShell and Python 3.11 or newer for the walkthrough.
- A writable tools folder outside the original game installation.
- Matching source tools containing `games/mw3/mod-tools/pack_builder.py`,
  `games/mw3/mod-tools/pack_checker.py`, `tools/packs/` and `docs/packs/schemas/`.
  Run the commands from that folder's root, preserving its directory layout.

The launcher does not include a model exporter. The Mod Tools source-preview
package list in this version also omits the pack builder, checker and their shared
modules. Access to the matching sources is currently a prerequisite for the build
steps below; a standalone public mech-authoring bundle is still needed. If you only
have the launcher or that preview package, you cannot complete those steps yet.
Blender and Mech3AX are not needed for the stock-model example.

## Verified versions and scope

The example was built with schema 3 source tools from `98e7dc5a` and checked with
native runtime `v1.0.63-preview-43-g2bcfe8a6`. The launcher controls described here
are from `1.0.64-preview` source. The scratch run verified pack mounting and
selection of Community Thor B on the Instant Action commander list. The runtime's
content report and mod check both found zero errors and warnings.

That run did not verify launcher installation, Mech Lab interaction, a live mission,
HD drawing, skins, multiplayer or save/reload. The testing page separates these
checks so you can record them for your own pack. A version number alone does not
prove a downloaded build includes the required pack support.

## Read in order

- [Build the working example](build.md): generate a definition, package it and check it.
- [Prepare the models](models.md): original model, hierarchy, animation, LOD and damage rules.
- [Textures and skins](textures.md): prepared formats, material bindings and skin selection.
- [Define gameplay](gameplay.md): mech rows, definitions, loadouts and multiplayer matching.
- [Install and test](testing.md): launcher controls, scratch runs and release checks.
- [Troubleshooting](troubleshooting.md): actual problem codes and missing-mech symptoms.
- [Pack reference and asset rules](reference.md): identities, fields, files and licensing.
- [Not supported yet](limits.md): the steps the current toolchain cannot supply.
