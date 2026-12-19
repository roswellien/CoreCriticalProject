# Schema 3 pack visuals

The native frontend accepts `--pack-library <folder>` and reads that library's
`visuals.txt` once at start. Each `pack=<pack-id>` line selects a pack, highest
priority first. `--pack-visuals` is no longer an argument. Without a pack library,
the file is not looked for. A missing or empty file enables no pack visuals.
Registration happens after session mods are mounted,
before native definitions and the renderer load. With the plain SDL backend,
pack visuals are skipped with one backend diagnostic. Explicit Core Critical
arguments still undergo the existing backend requirements.

The shared `read_pack_manifest` reader validates schema 3 metadata, declared
files, sizes and links. A rejected pack is logged and leaves later packs
available. Install-time SHA-256 verification remains the installer's job.
Decode failures retain the base model and log the fallback. A draw-time skeleton
mismatch disables only that pack model for the session and emits one
`visual-skeleton-mismatch: warning:` line; future draws use the base model.
The donor headlight path uses the same guard. Explicit model errors still throw.
A selected pack model without optional normal maps uses mesh vertex normals
when normal lighting is requested, with a diagnostic instead of a startup error.

The renderer receives the same prepared options as the explicit arguments:

| Binding role | Registered state |
| --- | --- |
| Model `mesh`, `textures` | `CoreCriticalAssets::models`, as with `--cc-model` |
| Model `normals` | `CoreCriticalAssets::normals`, as with `--cc-model-normals` |
| Model `materials` | `CoreCriticalAssets::materials`, as with `--cc-model-materials` |
| Skin `textures` | Model-keyed shared skin catalogue, as with `--cc-skin-catalog` |
| Skin `normals` | Optional per-LOD companion to skin textures, decoded by the existing normal reader |

Skin bindings create catalogue records in memory. They require neither a new
registry file nor a retail skin index. A binding without `lod` fills both catalogue
LODs; per-LOD winners keep their own textures and optional normals. A missing LOD
inherits both from the other winner.
A binding without normals retains the model normals. Skin normals must match their
albedo dimensions as well as the normal reader's format, material and budget checks.
The skin cache counts and owns albedo and normal pixels together, including GPU
slot retirement after eviction. The existing skin cache checks compatibility
with each mesh when selected and falls back to the primary model appearance on failure.
Mechs sharing a base model consume the same catalogue through the existing Lab
route; no chassis list or renderer binding route is added.

Explicit model arguments win over schema 3 models regardless of argument order.
Only accepted schema 3 bindings receive strict file admission. Each binding
owns its origin and file metadata; there is no module-static path-to-origin map.
The equivalence fixture asserts separate explicit and pack loader counts and
that the explicit side performs no strict payload reads. Explicit mesh,
texture, normal, material and skin arguments keep their original opens, hashes,
path normalization and errors, including support for junction-backed folders.
An explicit normal/material error still propagates when it overrides a schema 3
model's optional role. Lazy explicit skin errors keep the existing primary-texture
fallback and its original diagnostic.
Among schema 3 packs, the first model/LOD wins; a losing binding names its pack
and the winner once. Skin conflicts use model/name, with the existing explicit
catalogue first and then pack order. Explicit records keep their exact positions
and negative identities; new skins append in pack priority and manifest order. Explicit normal/material selections retain
precedence for their model/LOD. `--cc-model-skin` and `--cc-skin-bindings` keep
their retail indices, separate from negative catalogue identities.

A repeated pack id retains its first place. The file accepts UTF-8, one leading
byte order mark, LF or CRLF line endings, and a last line without an ending.
Empty lines, spaces-and-tabs-only lines, and lines starting with `#` are skipped.
Other lines must be exactly `pack=<pack-id>`; ids start with a lowercase letter
or digit and contain only lowercase letters, digits, `_` and `-`, up to 40
characters. Invalid lines, including invalid UTF-8, produce
`pack-visuals-line-invalid` warnings with their one-based line numbers and are
skipped. No whitespace is trimmed from a selection.

Reads are bounded to 1 MiB and 65,536 lines. A link, non-regular file, unreadable
file or exceeded bound produces one `pack-visuals-line-invalid` warning without
a line number and counts as an empty file. A missing file produces no problem.

At start only, at most 128 distinct listed ids are considered, including unknown
or unusable packs; remaining ids are skipped with a warning. The content report
has no 128-pack selection limit. A linked library root, including a path ending
in a separator or `/.`, is refused without reading `visuals.txt`. Start logs one
`mod-unreadable: Pack visuals: the pack library cannot be inspected; no pack visuals selected`.
The report uses the same `mod-unreadable` message with error severity and no file
or line; neither blames `visuals.txt`. A linked ancestor of the library remains
allowed. If the report's library walk is refused or exceeds 65,536 entries, it
discards the pack inventory, matching start's empty selection, and does not read
the selection, classify ids or resolve dependencies from a partial inventory.

An installed pack without a visuals
section does nothing. Named visual selection logs an unusable pack's own manifest problem once, with
the problem code first. A name that is not an installed pack logs
`pack-visuals-unknown` once per id. A folder without `pack.json`, or with a schema
1 or 2 manifest, is unknown for this selection; a broken schema 3 pack keeps its
own problem without an additional unknown warning. Known file/path failures also start with their contract
codes; this loader does not infer `visual-target-unknown` from mounting decisions.

Diagnostics use the runtime's leveled logging (`frontend/sdl/log.h`). Refused or
skipped bindings are warnings, including skeleton mismatch fallback. Distinct
one-off pack diagnostics use `log::line` so the shared call-site repeat counter
cannot hide a different binding's problem. The no-normal-map vertex-normal
notice is informational. The console text starts with the problem code; log files
prepend `[<seconds since launch>] W ` before that text. Explicit selections keep
develop's `MW3_LOG` messages, levels, output streams and repeat counting.

`needs_gameplay` compares the pack's gameplay root with actual mounted mod roots,
not requested tick names. A missing mount is logged and the binding is skipped.
Model `options` are read and logged as ignored. Environment, UI, music and
cinematic bindings are recognised but skipped with one diagnostic per kind and
pack.

The content report uses the same reader. When the file is present, unlisted
packs retain their source validity but their visuals are reported unused. Listed
visuals follow the same gameplay requirement and first-wins keys: model target
and LOD, skin target and name, and target and kind for environment, music and
cinematic bindings. Only a binding that is itself used can shadow a later one.
UI bindings combine per image, so they do not lose as whole bindings. Independent
target and dependency problems remain reportable when visuals are off. File
problems appear at the report's top level with `file: visuals.txt` and a line
where applicable.

A missing file deliberately leaves the report as a plain inventory, with no
cross-pack priority. An empty or unreadable file reports all pack visuals off,
matching a start. Gameplay ticks remain separate: visual-only dependencies count
as on when listed; gameplay packs count as on when ticked for an entry or owning
a campaign entry, whether listed or not. The report remains version 1.0; no HUD
report 1.3 implementation is added here.

Schema 3 paths come only from validated visual references into the manifest's
file table. Payload reads walk ancestors without following links and require a
regular file with the admitted size. Declared sizes are retained by the shared
manifest reader, so selection does not query payload sizes again. Model loading
uses one strict byte snapshot per distinct pack file, supplying its size, hash
and decoder input without re-reading it. Snapshots live during model construction;
explicit files keep their original I/O and repeated provenance checks.

Windows ancestor/file handles share read, write and delete. Each component is
opened relative to the previous handle without processing reparse points, and
file identities are rechecked to detect observed namespace changes. This pins
objects rather than locking names or blocking other writers. It is not an
exclusive lock against in-place writes. POSIX's metadata guard holds only
point-in-time identities, no descriptors or locks, around path-based manifest
work. Actual POSIX payload reads use an independent `openat`/`O_NOFOLLOW`
descriptor walk; the metadata guard does not make the manifest walk atomic.

Priority, explicit overrides and duplicate skin names are resolved before
charging the budgets. Only selected bindings and used role files count. Pack
payloads are bounded to 512 MiB per file, 64 GiB of distinct selected role files
per session, 512 selected bindings and 128 distinct requested packs. The manifest reader also
bounds manifest size, nesting, visual count and directory traversal. Counts and
byte limits fail visibly, without claiming a successful binding.
The previous 2 GiB session ceiling was too small for multi-gigabyte HD packs.
The 512 MiB file ceiling matches the existing prepared codec rather than imposing
a lower limit. No discovery ceiling applies to the explicit legacy route.

Asset-free coverage is in `pack_visual_checks.inc`, beside the prepared staging
checks. Run the named subset with `MW3_TEST=pack_visuals` and the
`mw3prepared_staging_checks` executable. Full prepared staging checks include it
as well. These checks establish registration and CPU prepared draw behavior;
they do not establish live Mech Lab, GPU presentation or gameplay fidelity with
real HD assets.
Named rework subsets are `pack_visuals_explicit`, `pack_visuals_contract`,
`pack_visuals_logs` and `pack_visuals_limits`. The size fixture admits nine sparse
300 MiB texture files (2,700 MiB total); it tests discovery, not texture decoding.

The review regressions are named `pack_visuals_review1` through
`pack_visuals_review9`. They cover draw/headlight mismatch fallback, independent
origins, explicit errors, single-read snapshots, backend gating, shared ancestors
and swaps, catalogue order, priority budgets, and limit/link/override cases.
Windows uses an unprivileged regular-file GUID reparse fixture when a privileged
symbolic link cannot be created, rather than accepting a missing-file test.
