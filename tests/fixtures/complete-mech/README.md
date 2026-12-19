# Bastion complete-mech fixture

Bastion is a project-authored 50-ton box rig, licensed under MIT. The source
generator is `tools/packs/make_bastion_fixture.py`; it reads no donor or game
files. The payload contains its own definition, configuration, both native
rigs, cockpit (an HD cockpit visual and its native base, both written by the
mech cockpit converter from a formula scene), six gaits, eleven footprint effects and their plate node, eject
and NARC effects, voice tone, default-soil step tone, four silhouette icons and both prepared
mesh/texture bindings.

Seven one-shot actions and 33 death/limb/landing effects explicitly share Thor
through stock sharing v1. This tests resource closure and rig compatibility;
it does not claim original Thor geometry or gait fidelity. Common engine,
warning and world services remain installation dependencies. The recipe lists
exact soil fallback outcomes and optional missing stock sounds. It contains
no installation paths. The native checker verifies those outcomes against the
separately admitted stock root.

Build from the repository root, with a runtime containing the complete checker:

```powershell
python games/mw3/mod-tools/complete_mech_builder.py tests/fixtures/complete-mech local/bastion-packs --native-runtime local/native-build/mw3.exe --stock-root <read-only-stock>
```

The resulting archive contains only `payload/` contents. The recipe and this
README stay outside it. A complete-check pass is format/dependency admission;
live draw, movement, firepoint, menu and multiplayer evidence are separate.
