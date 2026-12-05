# Legal and distribution policy

MW34 RECOMP contains project-authored interoperability and research tooling.
Players supply their own game installation; the launcher and runtime verify the
player's original game files before play. Content packs add to that installation;
they do not replace it.

## Owner decision on distributing game content (December 4, 2026)

The owner decided that content packs may include the original game's assets
and replacement or derived assets made from them, and may be shared publicly.
For example, a gameplay pack built by the Muzzle Marker Studio carries the
mech's decoded original model files, and that is allowed. Packs are delivered
outside the repository, for example through the website, the launcher's pack
feeds or the update endpoint.

This replaces the owner's November 21, 2026 decision, which limited such
distribution to approved playtesters and development use.

The owner regards the original game as abandonware and states that no
copyright holder for the original artwork exists today. This records the
owner's position and decision; it is not a legal determination.

## Launcher, runtime and updates

The installer and `.mw3update` packs may include the precompiled native host,
the translated native module and the runtime components, so players never
regenerate game code (owner decisions of October 22, 2026). In-launcher updates
are public update-only downloads (October 25, 2026). The installer may include
the two verified original CD soundtrack tracks for ISO-based installs
(October 24, 2026).

## What stays out of Git

The repository holds project-authored code, documentation and small authored
fixtures. Do not commit original or derived game assets, executables, DLLs,
music, video, disc images, memory dumps or generated translated game code to
Git or upload them to CI. Builds and tests must not download game content and
must work without a game installation. Content for packs is built locally and
delivered as packs, not through the repository.

For issue #25 on October 27, 2026, the owner authorized committing reviewed
host lookup metadata with provenance: native address/symbol dispatch tables,
mesh-name/count/attachment rosters, material hashes and reviewed UV-region
tables, and admission range/hash metadata. This covers interoperability
metadata only; it does not cover translated instruction bodies, original
binaries, meshes, textures, media or generated game objects. See
`tools/m4-crt-heap-carry/HOST_BUILD.md` for the per-file record.

Acceptable repository material also includes cryptographic hashes, format
metadata, evidence-backed addresses, symbolic annotations and narrowly scoped
authored patch descriptions. Generated translations and large
disassembly/string dumps stay local and ignored.

Local analysis reads user-provided inputs without executing them. Decoded
research previews and enhancement experiments may be saved under ignored
`local/` (including `local/work-ahead/`) with source identities and processing
metadata.

## Licences and affiliation

The MIT license applies to the project's own contributions, not original game
content or third-party tools. Third-party dependencies retain their own licenses.
No affiliation or endorsement by the MechWarrior rights holders is implied.

## Where inputs and reports live

Inputs should live outside Git or in `local/`. Reports belong in `reports/`;
review and redact evidence before copying selected metadata into documentation.
`.gitignore` blocks common proprietary formats, but contributors must still
inspect staged files. Disc images and game installations are never uploaded to
CI or release storage.
