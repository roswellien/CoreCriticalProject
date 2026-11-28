# Schema 3 pack visuals

The native frontend accepts `--pack-library <folder>` and repeated
`--pack-visuals <pack-id>` selections, highest priority first. A library alone
does not enable visuals. Registration happens after session mods are mounted,
before native definitions and the renderer load.

The shared `read_pack_manifest` reader validates schema 3 metadata, declared
files, sizes and links. A rejected pack is logged and leaves later packs
available. Install-time SHA-256 verification remains the installer's job.
Decode and skeleton failures retain the original model and log the fallback.
A selected pack model without optional normal maps uses mesh vertex normals
when normal lighting is requested, with a diagnostic instead of a startup error.

The renderer receives the same prepared options as the explicit arguments:

| Binding role | Registered state |
| --- | --- |
| Model `mesh`, `textures` | `CoreCriticalAssets::models`, as with `--cc-model` |
| Model `normals` | `CoreCriticalAssets::normals`, as with `--cc-model-normals` |
| Model `materials` | `CoreCriticalAssets::materials`, as with `--cc-model-materials` |
| Skin `textures` | Model-keyed shared skin catalogue, as with `--cc-skin-catalog` |
| Skin `normals` | Logged and ignored: the existing catalogue has no per-skin normal slot |

Skin bindings create catalogue records in memory. They require neither a new
registry file nor a retail skin index. Contract 4 has one texture role, so its
path fills both catalogue LOD paths. The existing skin cache checks compatibility
with each mesh when selected and falls back to the primary texture on failure.
Mechs sharing a base model consume the same catalogue through the existing Lab
route; no chassis list or renderer binding route is added.

Explicit model arguments win over schema 3 models regardless of argument order.
Only accepted schema 3 bindings receive strict file admission. Explicit mesh,
texture, normal, material and skin arguments keep their original opens, hashes,
path normalization and errors, including support for junction-backed folders.
An explicit normal/material error still propagates when it overrides a schema 3
model's optional role. Lazy explicit skin errors keep the existing primary-texture
fallback and its original diagnostic.
Among schema 3 packs, the first model/LOD wins; a losing binding names its pack
and the winner once. Skin conflicts use model/name, with the existing explicit
catalogue first and then pack order. Explicit normal/material selections retain
precedence for their model/LOD. `--cc-model-skin` and `--cc-skin-bindings` keep
their retail indices, separate from negative catalogue identities.

A repeated pack id retains its first place. An installed pack without a visuals
section does nothing. Named visual selection logs an unusable pack's own manifest problem once, with
the problem code first. A name that is not an installed pack logs
`pack-visuals-unknown`. Known file/path failures also start with their contract
codes; this loader does not infer `visual-target-unknown` from mounting decisions.

`needs_gameplay` compares the pack's gameplay root with actual mounted mod roots,
not requested tick names. A missing mount is logged and the binding is skipped.
Model `options` are read and logged as ignored. Environment, UI, music and
cinematic bindings are recognised but skipped with one diagnostic per kind and
pack. Content reporting is unchanged.

Schema 3 paths come only from validated visual references into the manifest's
file table. Payload reads walk ancestors without following links and require a
regular file with the admitted size. Windows holds read-shared ancestor and
file handles while reading; POSIX uses `openat` with `O_NOFOLLOW`. Pack payloads
are bounded to 512 MiB per file, 64 GiB of distinct admitted role files per session, 512
selected bindings and 128 distinct requested packs. The manifest reader also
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
