# Example content packs

Shared examples for the content pack contracts in
[docs/packs/contracts.md](../../../docs/packs/contracts.md). Every workstream tests against
these instead of against another workstream's unfinished code.

No file here comes from the game. Each pack is an unpacked folder: what a `.mw3pack`
archive holds once extracted.

- `valid/`: one pack of each shape. `gameplay-only`, `visuals-only`,
  `gameplay-and-visuals`, `hud-legacy`, `hud-named-artwork` and `cockpit-binding`.
- `broken/`: one pack per rule. Each folder is named for the problem code it must
  produce — with a suffix when one code has more than one example, as
  `manifest-invalid-nan` — and breaks that rule only.
- `pending/`: examples for a contract that no checker reads yet. `hud-named-layout` is a
  registry version 2 pack: it moves, scales and re-anchors `heat`, tints `compass`,
  and hides `timer`. The tests also combine these pieces with `heat/meter` from the
  valid `hud-named-artwork` example. The pack check reads registry version 1 only,
  so it would reject this pack with `hud-registry-unsupported`. The Python example tests
  check it against the manifest, binding and registry version 2 schemas and its file
  table instead. HUD plan task 3 moves it into `valid/` and adds a broken pack for each
  version 2 rule. Neither `expected.json` nor the launcher's checks list `pending/`.
- `expected.json`: which packs are valid, and for each broken pack its code and who finds
  it. `pack-check` means both `tools/packs/check_pack.py` and the launcher's install
  check find it from the pack alone. `runtime` means only the runtime can find it,
  so the pack checker must call that pack valid.
- `example-content-report.json`: a contract 3 report at version 1.0, valid against
  `docs/packs/schemas/content-report-v1.schema.json`.
- `example-content-report-hud.json`: the same report at version 1.3, with the two HUD
  example packs and the `hud` object. It is a separate file because the launcher's tests
  read the version 1.0 example and count its sources.
- `example-content-report-skin-lod.json`: a version 1.4 skin inventory, with two items
  for a no-`lod` binding and two for a pair of explicit LOD bindings.
- `example-content-report-capabilities.json`: a version 1.10 report carrying the
  `capabilities` object, with `campaign-card-keys` and `campaign-branches`
  version 1 each.

`hud-legacy` carries the old `prepared-ui-v1` registry meaning on an untyped schema 3
UI binding. `hud-named-artwork` has an untyped legacy menu binding and a typed HUD
binding together. Its registry replaces `compass/frame` and `heat/meter` by name.
Keep these fixture folder names as source-case labels, like `visuals-only`; they are
not installed pack-library entries. Installation copies each source under its pack id.
The HUD report example uses those installed id folders and the exact manifest names.
The Python pack check and the launcher's install check dispatch the typed HUD profile
and validate its bindings, registries, catalogue names, MW3H-v1 headers, file sizes and
byte limits. The Python example tests also validate the binding and registry schemas
directly. The runtime can read and resolve named HUD records. Nothing loads them at start,
reports them or draws them yet.
These unpublished fixtures omit `min_engine_version`. This contract assigns no supporting
release number. Published named HUD packs must set it once that release is assigned.
The cockpit examples are the exception: a pack with a cockpit binding must set
`min_engine_version` (contract 4, Cockpits), so they carry a placeholder version, and
`broken/cockpit-min-engine-missing` omits it on purpose.

The new images are real MW3H-v1 files, each 2 by 2 pixels and 44 bytes. They are
authored color tiles: magenta, black, cyan and white, or green, yellow, red and black.
The legacy identity is computed from the first tile's authored RGB565 pixels and
dimensions. No original image is needed. Like `visuals-only`, every payload is listed
with its real byte size and SHA-256. The new files declare `format: MW3H-v1`.

`expected.json` is also read by the launcher's C# contract tests. Both checks require
exactly the expected code for every broken pack check example, including typed HUD
examples. Existing broken examples keep their original expectations.

## Limits of these examples

- `hud-limit-exceeded` has no broken fixture: a registry over the real limit would
  require more than 1 MiB. `tools/packs/test_hud_artwork.py` and the launcher's
  `HudArtworkChecks.cs` build temporary packs and lower the registry and decoded-image
  limits. They check both limits, inclusive boundaries, one charge per image path,
  name order and later smaller records fitting.
- The visual files (`.bwmesh`, `.bwtex`) are short text placeholders, not real prepared
  files. They give the manifest something to list and hash. A test that needs the
  renderer to load a model must supply a real one.
- The gameplay examples add the mech `example_thor_b`. The runtime mounts a mech row only
  when its definition, `zbd/dfn_example_thor_b.zrd`, is present, and that file is made
  from the player's own copy of the game (as `mw3 --make-starter mech` does). So these
  packs are valid as packs but are not playable as they stand.

## Changing an example

Git stores these files byte for byte (`.gitattributes`), because each `pack.json` records
the size and SHA-256 of every other file in its pack.

After changing a file in a valid pack, rebuild its table:

```text
python tools/packs/fill_file_table.py tests/fixtures/packs/valid/<name>
```

Do not run that on `broken/file-undeclared`, `broken/file-missing`,
`broken/file-hash-mismatch` or `broken/path-unsafe`: a wrong table is their point.

Then run the check:

```text
python tools/check.py --only pack-contracts
```

A new pack check rule in a contract gets a new folder under `broken/` and a line in
`expected.json`. The HUD byte-limit cases use the temporary unit-test packs described
above.
