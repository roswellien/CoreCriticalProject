# Troubleshooting

Keep the builder/checker output and your isolated profile's `mw3.log` and
`mw3-problems.log`. Diagnose packaging first, gameplay second and drawing last.
The runtime inventory cannot prove a binary model or definition decodes.

## Build and installation errors

| Code or message | What to check |
| --- | --- |
| `manifest-invalid` | JSON syntax, duplicate keys, UTF-8 without BOM, schema 3, required fields and three-number version. |
| `manifest-unknown-field` | Remove schema 2 fields such as `native_payload`; do not mix pack formats. |
| `path-unsafe` | Use relative forward-slash paths; no `..`, absolute paths, reserved names, links or junctions. |
| `payload-executable` | Remove programs, scripts and libraries from the payload. Run build scripts outside the source folder. |
| `gameplay-root-invalid` | `gameplay.root` must contain `mod.txt`, and the built file table must list it. |
| `file-undeclared` / `file-missing` | A file was added or removed after packaging. Rebuild from source rather than patching the archive. |
| `file-hash-mismatch` | File size or hash changed. Rebuild or reinstall the intended archive. The content report checks payload sizes, not full payload hashes. |
| `output already exists` | Keep the previous build for rollback; bump the version or choose a fresh output folder. |
| Starter folder “is there already” | Reuse the existing generated definition or choose a new authoring profile. Generation refuses to overwrite it. |

The pack checker exits 0 for no errors (warnings are allowed), 1 for pack errors,
and 2 when the check could not run. “The runtime's report could not be read” is
a tool/runtime failure, not a clean pack. A missing Python module usually means
an incomplete source-tools bundle; preserve the directory layout from
[Requirements](index.md).

## Visual binding problems

| Code | Meaning and action |
| --- | --- |
| `visual-target-invalid` | The target grammar is wrong; mech visuals use `mech-model:` plus a valid model name. |
| `visual-kind-target-mismatch` | The kind is not valid for that target. Models and skins target mech models. |
| `visual-role-missing` / `visual-role-unknown` | Check the binding's file roles; a model requires `mesh` and `textures`. |
| `visual-file-undeclared` | A visual path is missing from the file table. Rebuild with that payload present. |
| `visual-field-missing` | A model lacks `lod`, or a skin lacks `name`. |
| `visual-duplicate-binding` | Repeated model target/LOD or overlapping skin target/name/LOD in one pack. |
| `visual-needs-gameplay` | `needs_gameplay` requires this pack's own gameplay payload, but it has none. |
| `pack-dependency-missing` | Install and enable the required pack/version. A matching filename is insufficient. |
| `visual-target-unknown` | The model/world being dressed is unavailable in the selected gameplay. Check model name and entry ticks. |
| `pack-id-clash` | A player mod folder has the same ID; it takes precedence and the pack is left out. Rename the conflicting content deliberately, considering saved IDs. |
| `visual-skin-lod-fallback` | Only one LOD of a named skin won. Supply compatible close and distant payloads, then rebuild. |
| `visual-skeleton-mismatch` | Draw-time warning: a required base part is absent or duplicated. The base draws instead. Inspect the actual base and prepared rig; the content report cannot find this. |

## The pack installs but the mech is absent

- Confirm **Gameplay entries... → Instant Action**, then start with launcher **PLAY**.
  A direct executable start needs the appropriate entry/mod flags or `--launcher-ticks`.
- Look for `mod community-thor-b ... mounted [pack]` and
  `mech community_thor_b added` in the example's startup log.
- Run `--check-mod` as on the build page. Missing `dfn_<name>.zrd`, a missing base
  model, an invalid row or a name collision causes the row to be left out.
- Check the mech name against the definition filename. Do not change `model=thor`
  to your new name unless you really supply that base model and its resources.
- In the Lab, check mode, stockpile restrictions and the loadout's validity. The
  pack does not create campaign inventory or salvage.

## The mech is listed but fails to play or looks wrong

“Failed to create player” means listing was not enough: inspect the definition,
loadouts and resource names. A new row does not inherit stock index-specific
quirks. In particular, copying a stock Mad Cat loadout to a new row can leave it
half a ton overweight because the original Mad Cat's special weight adjustment
belongs to its stock index.

An unchanged stock appearance is expected for Community Thor B. If a custom HD
model stays at the base, check the separate **Visuals** tick, visual target,
runtime compatibility and draw-time log. If textures scramble at distance, check
that LOD's batch table and skin fallback. A skin attached to a shared stock model
also appearing on that stock mech follows the model-name binding rule.

If the scratch run reports that an entry folder “holds files the game did not put
there”, start with a fresh test profile and let the initialization command create
the entry before writing ticks. Do not bypass ownership checks by fabricating a
marker. For missing authoring capabilities, see [Not supported yet](limits.md).

When a valid visual is unused without a format error, inspect visual order: an
earlier eligible binding can win the same target and LOD. Read the report's winner
information before changing geometry.
