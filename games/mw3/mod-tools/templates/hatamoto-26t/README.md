# Hatamoto-Chi HTM-26T authoring template

Build-only metadata for issue 806. No art, stock controller, motion clips,
decoded game data or prepared payloads are included. Do not put this folder
inside an installed pack. See [the draft chapter](../../../../../docs/packs/guide-new-mech-hatamoto.md).

Copy this folder under your own ignored `local/` directory. Supply your own
model and textures, both native controller LODs, cockpit and compatible motions.
The converter project must describe your own fitted rest frames; never fill
those fields with guessed identity matrices. The example project intentionally
has empty rig tables and part mappings and cannot export until they are authored.

`source/mech-source.json` declares the exact native services checked against the
local MW3 1.2 installation. It packages no stock bytes. Optional unavailable
sounds are explicit; another installation can refuse those outcomes. The
`mech-stock-shares.json` registry uses Orion for seven actions, 33 effects,
voice and four UI icons. These are explicit shared resources, not Hatamoto icon art.

The authored definition has a standard 320 engine, standard structure, 15.5 tons
of standard armour (248 points), six external single sinks plus ten engine
sinks, two plain PPCs, two SRM-6s and 90 SRM rounds (one ton in MW3). Its mass
budget is 80 tons; nominal run speed is 64.8 km/h. Plain PPCs require the runtime's
SMALL FIXES option, which defaults on. Do not substitute ER PPCs.

Firepoint01 is the left PPC, 02 the right PPC, 03/04 the torso missile launchers.
Fit the art, then place these four markers with Muzzle Marker Studio. The
template deliberately contains no donor muzzle coordinates. Feet must remain
direct children of hip; calves remain children of their same-side thighs.

An own cockpit also needs an explicit eye: add `"camera" ("attach" ("desired_pos"
(x y z)))` to the definition, inside your cockpit model and not the game default
(0, 2, 0); the complete checker refuses the build otherwise
([cockpit and eye](../../../../../docs/packs/complete-mech-source.md#cockpit-and-eye)).
The template deliberately contains no eye value; it is chosen with the cockpit art.
Convert the cockpit with `convert_mech_cockpit.py` after both native bases: add a
`cockpit` section to your copy of `project.example.json`
([converter reference](../../../../../docs/packs/mech-model-converter.md#cockpit)) and
paste the report's eye and cage lines into the definition. The command needs a source
checkout with NumPy, like `build_mech_base.py`; it is not in the mod-tools release zip yet.

`source/payload/pack.json` is builder input: it omits generated file/provides
tables. Add an accurate LICENSE.txt describing the supplied art before building.
Version 0.1.4 denotes a development candidate, not a released engine capability.
Assign min_engine_version to the first supporting release before distribution.
