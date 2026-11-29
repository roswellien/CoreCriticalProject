# Example content packs

Shared examples for the content pack contracts in
[docs/packs/contracts.md](../../../docs/packs/contracts.md). Every workstream tests against
these instead of against another workstream's unfinished code.

No file here comes from the game. Each pack is an unpacked folder: what a `.mw3pack`
archive holds once extracted.

- `valid/`: one pack of each shape. `gameplay-only`, `visuals-only`,
  `gameplay-and-visuals`, `hud-legacy` and `hud-named-artwork`.
- `broken/`: one pack per rule. Each folder is named for the problem code it must
  produce — with a suffix when one code has more than one example, as
  `manifest-invalid-nan` — and breaks that rule only.
- `expected.json`: which packs are valid, and for each broken pack its code and who finds
  it. `pack-check` means `tools/packs/check_pack.py` finds it from the pack alone.
  `runtime` means only the runtime can find it, so the pack checker must call that pack
  valid.
- `example-content-report.json`: a contract 3 report at version 1.0, valid against
  `docs/packs/schemas/content-report-v1.schema.json`.
- `example-content-report-hud.json`: the same report at version 1.3, with the two HUD
  example packs and the `hud` object. It is a separate file because the launcher's tests
  read the version 1.0 example and count its sources.

`hud-legacy` carries the old `prepared-ui-v1` registry meaning on an untyped schema 3
UI binding. `hud-named-artwork` has an untyped legacy menu binding and a typed HUD
binding together. Its registry replaces `compass/frame` and `heat/meter` by name.
Keep these fixture folder names as source-case labels, like `visuals-only`; they are
not installed pack-library entries. Installation copies each source under its pack id.
The HUD report example uses those installed id folders and the exact manifest names.
These are contract examples. The runtime, launcher and pack checker do not yet load
the typed HUD profile. The Python example tests validate its binding and registry
schemas directly. This does not test image loading or profile dispatch.
These unpublished fixtures omit `min_engine_version`. This contract assigns no supporting
release number. Published named HUD packs must set it once that release is assigned.

The new images are real MW3H-v1 files, each 2 by 2 pixels and 44 bytes. They are
authored color tiles: magenta, black, cyan and white, or green, yellow, red and black.
The legacy identity is computed from the first tile's authored RGB565 pixels and
dimensions. No original image is needed. Like `visuals-only`, every payload is listed
with its real byte size and SHA-256. The new files declare `format: MW3H-v1`.

`expected.json` is also read by the launcher's C# contract tests. Those tests allow
only `pack-check` and `runtime` for `found_by` and require every valid/broken folder
to be listed. There is no schema-only exclusion mechanism. Do not mark a schema-only
failure as a current checker failure or mislabel it as runtime-only. Issue 704 leaves
new broken HUD packs out until the shared tests can represent them without C# edits.
Existing broken examples remain unchanged. Later typed checker work must add the
missing one-rule cases when that shared test boundary is extended.

## Limits of these examples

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
`expected.json`, except the typed HUD cases deferred at the shared C# test boundary
described above.
