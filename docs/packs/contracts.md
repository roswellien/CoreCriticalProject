# Content pack contracts

Five agreements that the runtime, the launcher, the mod tools and pack authors are all
built against. A part of the system may assume only what a contract says about another
part, never how that part happens to be written.

Background and the decisions these follow from: [README](README.md). How a contract
changes: [Changing a contract](workstreams.md#changing-a-contract).

| Contract | Version | Fixes | Relied on by |
| --- | --- | --- | --- |
| [1. Pack manifest](#1-pack-manifest) | 1.3 | The fields of `pack.json` | Everyone |
| [2. Installed layout](#2-installed-layout) | 1.1 | Where payloads sit on disk and how ticks are stored | Runtime, launcher |
| [3. Runtime content report](#3-runtime-content-report) | 1.8 | What the runtime says it found | Launcher, Mod Studio |
| [4. Visual binding rules](#4-visual-binding-rules) | 1.6 | How visuals find the thing they dress | Runtime, mod tools, pack authors |
| [5. Feed format](#5-feed-format) | 0 (draft) | The catalogue a launcher downloads | Launcher, pack publishers |

A version of 1.x means the contract is fixed enough to build against. It does not mean
everything is implemented. What is built today is the status in [README.md](README.md).

The Python pack check and the launcher's install check enforce typed HUD bindings,
registry checks, catalogue names, MW3H-v1 resources and byte limits. The runtime reads
`visuals.txt`, resolves selected named and legacy HUD records at startup, passes the
ordered `HudArtworkSelection` through `SdlScreen2D` to `GpuHud` in `core-critical` mode,
and emits the contextual `hud` section and UI binding fields in `--content-report`.
A native c1m1 run drew two packs' `compass/frame` and `heat/meter` this way (issue 899).
Piece layout is defined by contract 4 version 1.6 (registry version 2) and report 1.6,
but nothing reads, checks, reports or draws it yet. Data-only elements are not defined.
The example tests also validate the binding and registry schemas directly. The runtime's
content report emits version 1.4. Both report readers check only the first version number
and validate against the shared report schema. Built with this schema, they accept report
1.3 and 1.4 but ignore `hud`, `binding`, `ui_profile` and `ui_kind` in their displayed details.
An older shipped reader with the old schema rejects those unknown fields, but accepts
1.3 when it contains no unknown fields. Neither reader enforces the minor-version rule
in contract 3 yet. HUD plan task 7 must update the launcher reader; task 8's authoring
work must update the Mod Tools reader before either advertises report 1.3 support.
No live native behavior changes here.

**Shared material**

- Schema files: [schemas/](schemas/).
- Example packs, one valid of each shape and one broken per pack check rule:
  [tests/fixtures/packs/](../../tests/fixtures/packs/README.md).
- The check: `python tools/check.py --only pack-contracts`. To check one pack folder:
  `python tools/packs/check_pack.py <folder>`.

## Problem codes

Every rule below has a code. The pack checker, the runtime's content report and the
launcher use the same codes, so a pack author sees the same word everywhere.

| Code | Rule broken | Severity | Found by |
| --- | --- | --- | --- |
| `manifest-invalid` | `pack.json` is missing, unreadable, repeats a key, or a field has the wrong form | error | Pack check |
| `manifest-unknown-field` | `pack.json` has a field the schema does not name | error | Pack check |
| `file-undeclared` | A file in the pack is not in `files` | error | Pack check |
| `file-missing` | An entry in `files` is not in the pack | error | Pack check |
| `file-hash-mismatch` | A file's size or SHA-256 differs from its entry | error | Pack check |
| `path-unsafe` | A path could leave the pack folder or is not portable | error | Pack check |
| `payload-executable` | The pack holds a program, script or library | error | Pack check |
| `gameplay-root-invalid` | `gameplay.root` has no `mod.txt` listed in `files` | error | Pack check |
| `stock-share-invalid` | A mech stock registry or its native stock resolution is invalid or unverified | error | Pack check |
| `named-overlay-invalid` | A gameplay-root named registry or its declared media violates the additive overlay contract | error | Pack check |
| `visual-target-invalid` | A visual's `target` does not follow the target grammar | error | Pack check |
| `visual-file-undeclared` | A visual names a file that is not in `files` | error | Pack check |
| `visual-needs-gameplay` | A visual says it needs the pack's gameplay payload and there is none | error | Pack check |
| `visual-kind-target-mismatch` | A visual's `kind` is not allowed for its target's kind | error | Pack check |
| `visual-role-missing` | A role the kind requires is absent from the visual's `files` | error | Pack check |
| `visual-role-unknown` | A role the kind's row in contract 4 does not list | error | Pack check |
| `visual-field-missing` | A `model` without `lod`, or a `skin` without `name` | error | Pack check |
| `visual-duplicate-binding` | Two bindings in one pack share a target, kind and `lod` (models), a target, `name` and overlapping LODs (skins; no `lod` covers both), a target's cockpit, or the typed HUD profile | error | Pack check |
| `visual-field-forbidden` | A visual has a field its kind does not allow: `lod` or `name` on a `cockpit` | error | Pack check |
| `cockpit-marks-invalid` | A cockpit's `marks` file is bad JSON, fails its schema, repeats a screen slot or a damage material, or marks a damage material as glass or a screen too | error | Pack check |
| `cockpit-min-engine-missing` | A pack with a cockpit binding has no `min_engine_version` | error | Pack check |
| `min-engine-version-reserved` | `min_engine_version` is the reserved development value `0.0.0` in ordinary validation | error | Pack check |
| `visual-target-unknown` | Nothing enabled provides the visual's target | error | Runtime |
| `pack-id-clash` | A pack's `id` is also a folder in the player's `mods\` | error | Runtime |
| `pack-dependency-missing` | A pack this one depends on is absent, off or too old | error | Runtime |
| `pack-visuals-unknown` | `visuals.txt` lists a pack that is not installed | warning | Runtime |
| `pack-visuals-line-invalid` | A line of `visuals.txt` that is not blank or a comment is not `pack=<pack id>`, or the file cannot be read | warning | Runtime |
| `visual-skin-lod-fallback` | A selected named skin has only one winning LOD; its file serves the other LOD too | warning | Runtime |
| `visual-skin-name-replaced` | A skin's report name needs a safe replacement for display | warning | Runtime |
| `mod-mission-name-omitted` | The report cannot show a mission's name, so it does not list the mission; what the game loads does not change | warning | Runtime |
| `report-text-omitted` | The report leaves out text that a reader would refuse to show; what the game loads does not change | warning | Runtime |
| `visual-skeleton-mismatch` | An HD model refers to a part that is missing from the base model, or is there more than once | warning | Runtime |
| `cockpit-screen-slot-repeated` | A cockpit's `marks` file names one material for two screen slots; the first slot is kept and the cockpit loads | warning | Runtime |
| `cockpit-load-failed` | An HD cockpit's files fail to load, its marks are bad or name a material the mesh lacks, or its mesh version can't be a cockpit; the mech shows its native cockpit | warning | Runtime |
| `hud-binding-invalid` | A typed HUD binding fails its closed binding schema | error | Pack check |
| `hud-profile-unsupported` | Unsupported HUD profile | error | Pack check |
| `hud-registry-unsupported` | Unsupported registry version or profile | error | Pack check |
| `hud-registry-invalid` | Bad JSON, fields, types or record count | error | Pack check |
| `hud-name-unknown` | An artwork name is outside the catalogue | error | Pack check |
| `hud-artwork-duplicate` | A pack defines one artwork name more than once | error | Pack check |
| `hud-resource-invalid` | Bad image path, file entry, link, format or decode | error | Pack check |
| `hud-limit-exceeded` | Registry or decoded image bytes exceed a limit | error | Pack check |
| `hud-shadowed` | An earlier valid named record wins this name | warning | Resolver, later |
| `hud-redundant` | A named record wins a legacy match in the same pack | warning | Draw lookup, later |
| `hud-slot-unavailable` | Native image is absent; draw nothing | warning | Draw lookup, later |
| `hud-mode-original` | Selected HUD records are inactive in original mode | warning | Resolver, later |
| `hud-state-bands-indistinct` | Shared status light artwork obscures state bands | error | Author review |
| `hud-piece-unknown` | A piece name is outside the catalogue or reserved | error | Pack check |
| `hud-piece-duplicate` | A pack lays out one piece more than once | error | Pack check |
| `hud-piece-shadowed` | An earlier valid piece record wins this piece | warning | Resolver, later |
| `hud-piece-unsupported` | This release cannot transform the piece; it draws natively | warning | Resolver, later |
| `hud-state-colors-indistinct` | A piece tint makes two state colours look alike | error | Author review |

A new pack check rule gets a new code here, a broken example pack named for it, and a
line in the examples' `expected.json`. The HUD byte limits use temporary unit-test packs
instead of large fixtures, as the [fixture README](../../tests/fixtures/packs/README.md)
explains. A new runtime rule gets its code here only. "Pack check" codes are all errors.
The runtime adds its existing mod warnings under codes starting `mod-`.

The Python pack check and the launcher's install check enforce the typed HUD error
rules. The runtime reads `visuals.txt`, resolves selected named and legacy HUD records at
startup, supplies the ordered selection to `GpuHud` in `core-critical` mode, and reports
contextual pre-draw `hud` resolution in `--content-report`. The four resolver/draw codes are warnings and
leave the record available; they explain why it did not draw. The other HUD codes are
errors. Every install-time error rejects the pack. At runtime, a manifest error, including
an invalid or unsupported typed binding, excludes the whole pack, except that a cockpit
binding's own rule errors exclude only that binding (contract 4, Cockpits). Repeating
the typed HUD profile is `visual-duplicate-binding` and excludes the whole pack, not
just either binding. A bad registry or repeated artwork name excludes that registry's
binding. A bad image or unknown artwork name excludes its record. File table failures
use contract 1's existing codes and exclude the pack. Manual review finds
`hud-state-bands-indistinct`; a tool cannot judge whether state bands look distinct.
Check profile support before the rest of the binding schema, then registry version and
profile before registry shape and names. This gives unsupported versions their own code.
The shared fixtures and temporary limit tests are explained in the
[fixture README](../../tests/fixtures/packs/README.md).

## 1. Pack manifest

`pack.json` at the root of a `.mw3pack` archive. Schema versions 1 and 2 are in use
today (`tools/mw3-remaster-launcher/Core/PackManifest.cs`) and keep working unchanged.
This contract defines schema version 3:
[schemas/pack-manifest-v3.schema.json](schemas/pack-manifest-v3.schema.json).

### Fields

- **Identity:** `schema_version` (3), `game_id` (`mw3`), `id`, `name`, `version`.
  Optional: `author`, `homepage`, `description`, `category`.
  - `id` is lowercase letters, digits, `_` and `-`, at most 40 characters, starting with
    a letter or digit. It is narrower than schema 2's because it is also the mod's folder
    name once installed.
  - `version` is three numbers, `1.4.0`.
- **Compatibility:** `min_engine_version`, `dependencies` (each `id`, optional
  `min_version`, optional `optional`), `conflicts`. `min_engine_version` is a numeric
  triple; `0.0.0` is the reserved development value (see [Rules](#rules)).
- **`files`:** every file in the pack except `pack.json`, each with `sha256` (lowercase)
  and `bytes`, and an optional `format`.
- **`gameplay`:** `root`, the folder inside the pack that holds an ordinary mod: a
  `mod.txt` and files laid out like the game's install. Everything
  [modding.md](../../runtime/mw3-re/docs/modding.md) allows in a mod is allowed here and
  nothing else.
- **`visuals`:** a list of bindings. Each has a `target` and a `kind`
  ([contract 4](#4-visual-binding-rules)), `files` (role to pack-relative path), and
  optionally `lod`, `name`, `needs_gameplay` and `options`.
- **`provides`:** a summary for display (`mechs`, `weapons`, `skins`, `maps`,
  `missions`, `campaigns`), written by the pack tool. Nothing may decide behaviour from
  it. A `maps` entry is the name shown to the player, as the `ia_world=` row gives it,
  and a `missions` entry has the form `<world>/<n>`, matching the `mission:<world>/<n>`
  target; this is what `games/mw3/mod-tools/pack_builder.py` writes.

The gameplay root uses the mod engine's resource formats and lookup order. A loose
`zbd/dfn_<name>.zrd` is text; a typed binary reader document belongs in a reader
archive, or is supplied as the supported `zbd/reader/dfn_<name>.zrd.json` form.
A partial `zbd/motion.zbd` supplies its own motions and falls through, by motion
name, to later mounted copies for missing or broken entries. This fallback also
applies in confined gameplay; it does not permit absolute or escaping paths in
content. Neither resource lookup requires schema 2's chassis registry.

The generic builder and pack check do not validate a new mech's complete resource
closure. An accepted archive does not prove that its definition, both base LODs,
cockpit, motions, effects, rig, firepoints and UI/audio references resolve. Exact
stock sharing for synthesized per-model resources uses the separate
[mech stock sharing v1 registry](#explicit-mech-stock-sharing). Named overlays v1
remain closed and require local media. Complete added mechs use the separate
[complete-mech source v1 entry point](complete-mech-source.md), its build-only
`mech-source.json` and schema 3 `payload/`. It validates the native dependency
closure before invoking this generic builder. The recipe does not enter a pack
and introduces no manifest, mod-key or runtime alias format.

Schema 2's `native_payload` is not part of schema 3. Its registries become `visuals`
bindings.

### Typed HUD binding

The Python pack check and the launcher's install check enforce these typed-profile
rules and contract 4's HUD rules. The base schema still accepts these bindings as legacy;
the checks also apply the closed binding schema below. The runtime resolves selected HUD
packs from `visuals.txt` at startup, supplies the ordered selection to `GpuHud` in
`core-critical` mode, and emits the contextual pre-draw `hud` section in `--content-report`.

A named artwork binding has `kind: ui`, `target: game:mw3` and
`files: {"registry": "ui/hud.json"}`. The path is an example, relative to the pack root.
Its required `options` is exactly `{"hud_profile": "modular-hud-v1"}`. No other option
is allowed. `needs_gameplay` remains an optional boolean with its existing meaning.
`lod` and `name` are not allowed on this binding. No layout or element option exists.

Validate the base manifest, then each binding that has `options.hud_profile` against
`#/$defs/hud_visual` in the manifest schema. That definition closes the binding and its
options. The base `visual` definition stays open inside legacy options. A conforming
profile validator must reject an unsupported profile with `hud-profile-unsupported`,
never reinterpret it as legacy. A release must advertise profile support and
the pack must set `min_engine_version` to its first supporting release. That release
number is not assigned here. Runtime profile checks are required even with that field.

### Rules

- **Data only.** A file ending in `.bat`, `.cmd`, `.com`, `.dll`, `.dylib`, `.exe`,
  `.jar`, `.js`, `.lua`, `.msi`, `.ps1`, `.py`, `.scr`, `.sh`, `.so` or `.vbs` makes
  the pack invalid.
- **The file table is complete both ways.** Every file is in `files` and every entry in
  `files` is a file, with the stated size and hash.
- **Paths** are relative, use `/`, are at most 240 characters, and have no empty, `.` or
  `..` part, no `\`, no `<>:"|?*` or control character, no part ending in a dot or space,
  and no Windows device name (`CON`, `NUL`, `COM1` and the like). These are the rules
  `PackStorage.ValidatePath` applies today.
- **An unknown field is an error.** A pack author finds a typing mistake at build time,
  not in the game.
- **A repeated key is an error.**
- **`NaN`, `Infinity` and `-Infinity` are not JSON.** A `pack.json` holding one is
  `manifest-invalid`. Python's `json.load` accepts them unless told not to, so the
  checker passes `parse_constant` and refuses them.
- **Multiplayer.** A pack with a `gameplay` section counts toward the multiplayer match
  check. A pack with only `visuals` never does.
- **Reserved development engine version.** `min_engine_version` `0.0.0` is reserved for a
  local Mod Studio development pack: it is a valid numeric triple, but never a real first
  supporting release. The Python pack tools refuse it in ordinary validation everywhere —
  on a pack folder, on an unpacked archive and on a bare manifest alike — with
  `min-engine-version-reserved`. The launcher's C# check refuses it the same way:
  `PackCheck` reports `min-engine-version-reserved` on a pack folder, an unpacked
  archive and a bare manifest (`PackCheck.CheckManifest`), comparing version numbers, not
  text, so `00.0.0` is reserved too, while a malformed value stays `manifest-invalid`.
  Ordinary installs — `PackManager.InstallPack`/`InstallPackAsync` and every import,
  download and update — refuse `0.0.0` with a plain message telling the holder of the
  local test build to ask for a released pack or build and test it in their own Mod
  Studio. Only an explicit out-of-band local context accepts it: the
  `local_mod_studio=True` keyword in Python (`--local-mod-studio` on `tools/packs/check_pack.py`,
  `pack_builder.py`, `pack_checker.py`, `complete_mech_builder.py`, and the `build-pack`/`check-pack` bridge
  commands) or the `LocalModStudioDevelopment` context in the launcher C#. No field or file
  inside a pack, project or archive can grant that context, and it relaxes no other check:
  file tables, stock-share and cockpit admission and every other rule still apply.
  Shared, imported, release and published packs always refuse `0.0.0`. A local Studio
  install is bound to its evidence by a launcher-owned receipt at
  `<pack library>/.studio-development/<pack id>.json`, outside the pack tree (pack
  discovery skips dot-folders): a closed field set, a size cap, no duplicate keys, and a
  validated pack id before the id reaches a path. The receipt records the checked archive's
  digest, the installed manifest and file-inventory digests, the Studio preparation
  directory and the tested runtime's digest and version. The launcher couples the receipt
  to the existing pack transaction — install, replace, rollback, uninstall and a release
  replacing a local build. Before changing development payloads or receipts, a bounded
  launcher-owned journal records the owned staging name, both payload identities, receipt
  snapshots and the commit decision. Recovery runs before pending-file cleanup: an
  uncommitted replacement or rollback restores the working version and its receipt;
  a committed transaction finishes retaining its rollback pair. Fresh uncommitted installs
  may be discarded. Uninstall records its intent and revokes both receipts before removing
  payload bytes; recovery finishes removal and clears orphan receipts. Older interrupted
  pending receipts are recovered only when their manifest, inventory and checked payload
  match. Ordinary packs do not acquire payload hashing or a development journal. Discovery,
  re-enable and launch still refuse any development bytes without matching admission;
  launch additionally requires the runtime executable that tested the pack, so an older
  runtime refuses it. Copying or publishing the archive carries no receipt. The
  per-feature first supporting releases for the coming donor export are assigned by the
  release maintainer in
  [tools/release/donor-import-engine-gates.json](../../tools/release/donor-import-engine-gates.json)
  (schema [donor-import-engine-gates-v1.schema.json](schemas/donor-import-engine-gates-v1.schema.json));
  no current pack tool reads that file, and while a required gate is null the donor
  export's release mode is blocked and only the explicit local development path remains.

### Explicit mech stock sharing

Stock sharing v1 is `<gameplay.root>/zbd/mech-stock-shares.json`, declared in
`files`, with the closed [schema](schemas/mech-stock-shares-v1.schema.json).
The schema is normative format documentation; the native `--check-stock-shares`
check is authoritative for acceptance and resource resolution. The Python tools
invoke that check rather than validating this registry against the schema.
It adds no fields to `pack.json`, `mod.txt` or named overlays. Example:

```json
{"version":1,"shares":[
  {"mech":"hatamoto_chi","kind":"motion","slot":"fallf","stock":"orion_fallf"},
  {"mech":"hatamoto_chi","kind":"effect","slot":"landing_effects","stock":"orion_landing_effects"},
  {"mech":"hatamoto_chi","kind":"voice","slot":"model","stock":"mech_orion"},
  {"mech":"hatamoto_chi","kind":"icon","slot":"green","stock":"icon_orion_green"}
]}
```

The owning root must declare that added roster in `mod.txt`. A stock roster or
another root's mech cannot receive mappings. Roster and model remain separate:
`voice.model`, `cockpit.hud`, motion and effect slots expand the row's model;
icons expand its roster. Each `(mech, kind, slot)` occurs once. No paths, wildcards, chains, global
name replacements, automatic copies or intentional-missing declarations exist.

- Slots: seven `motion` suffixes `fallf`, `fallb`, `landf`, `landb`, `getupf`,
  `getupb`, `collapser`; `voice.model`; `cockpit.hud`, the native cockpit model
  `mech_<model>_hud` (for example `"stock":"mech_orion_hud"`); four `icon` colours
  `red`, `green`, `yellow`, `grey`. `effect` slots are the eight death suffixes, `landing_effects`,
  and `<part>_<use>` for `lthigh`, `rthigh`, `larm`, `rarm` and `destroy`,
  `detach`, `stub`, `mdestroy`, `mdetach`, `mstub`.
- Usable own resource wins, then the declared **stock-only** target, then the
  family's existing fallback when there is no declaration. Collapse-left still
  mirrors collapse-right. A missing undeclared collapse still tries `fallb`,
  including its own share. A failed declared target refuses the mech; it never
  falls through to an unrelated resource. Own plus shared is a deliberate
  precedence choice, not two aliases for a global name.
- Stock means the admitted read-only patch/install roots passed to the native
  mount, excluding profile writes, gameplay mounts and working-directory fallback.
  Sound definitions and WAVs, images and motions resolve from those roots even
  when another pack replaces the target name. Effect shares retain private stock
  `OnCall` definitions in the world's ordinary animation storage. Scene startup
  and damage triggers are refused because duplicating them would change stock
  behavior before the sharing mech called them. Ordinary stock lookups
  are unchanged. A replaced whole world has no proven stock node provenance and
  refuses effect shares. Reference-bearing stock effects also refuse a replaced
  named dependency bank. Node/root binding is checked again in the live world;
  name existence alone is not a successful live effect load.
- Maximum registry size 128 KiB, nesting depth 6, 1..1024 records; no links or
  reparse points at/below the gameplay root, duplicate JSON keys, unknown fields,
  kinds, slots or versions. Lowercase ASCII letters/digits/`_`/`-`: roster 1..40
  bytes, exact stock target 1..31. Expanded own motion/effect/icon/cockpit names must
  fit 31 bytes, voice 63. At mount, at most 64 declaring roots and 4096 total records. These limits are checked before native lookup, never truncated.
- Mount and `--check-mod` use the same native declaration validator. Bad registry
  data refuses all added rows in that declaring root with roster/slot/target where
  available. Other roots and stock rosters remain usable. Remount retires mappings;
  images and motions remain caller-owned, stock sound metadata/buffers retire with
  sound sets, private effects retire with the world. No pack owns stock buffers.
- Canonical sorted declarations count in both saved and mounted gameplay hashes,
  including icon shares; sample/pixel payload bytes remain cosmetic. Whitespace,
  JSON field order and record order do not change a valid registry's hash.
- Checker/builder resolution requires `--native-runtime <mw3 executable>` and
  `--stock-root <read-only install>`. They invoke `--check-stock-shares` without
  startup/profile writes and require its `stock-shares-v1: valid` result. An older
  runtime, missing input, malformed registry or unresolved target refuses packaging
  with `stock-share-invalid` and no archive. The native check reads actual motion,
  image and sound formats, confirms a cockpit target is an entry of the admitted stock
  `zbd/mechlib.zbd` (the game then loads that tree from the stock library only), and
  checks stock definitions in every admitted stock world;
  selected-world scene binding is still a live-load check. It does not establish
  rig compatibility, effect execution or complete-mech closure.

Compatibility: **mech stock sharing v1**, introduced by issue 814. Packs must set
`min_engine_version` to the first release containing this implementation before
shipping. That release version is not assigned by this development change; the
native v1 capability check is required for development packaging. An older runtime
must not be advertised as supporting these packs. Stock sharing alone does not
establish complete-mech acceptance; the [complete builder](complete-mech-source.md)
adds that separate admission and fixture boundary.

### Additive named sounds and images

A gameplay pack may declare `<gameplay.root>/zbd/named-overlays.json` and its
referenced files in the ordinary `files` table. The builder checks these files;
no new manifest field or schema version is needed. Visual-only packs do not mount
this registry. The closed [version 1 schema](schemas/named-overlays-v1.schema.json)
describes its fields. For example (paths are relative to `gameplay.root`):

```json
{
  "version": 1,
  "sounds": [
    {"name": "mech_example", "set": "mech", "file": "audio/example.wav", "voice": true}
  ],
  "images": [
    {"name": "icon_example_green", "file": "icons/green.zimg"}
  ]
}
```

Declare all four `icon_<roster>_{red,green,yellow,grey}` records for a new mech.
Its voice is `mech_<model>`; roster and model may differ. A file may serve several
records. These records add names without replacing `sounds.zrd` or `rimage.zbd`.
Existing whole-bank overrides still replace whole banks.

- Names use lowercase ASCII letters, digits, `_` or `-`, 1..63 characters. Set
  names also allow uppercase and must match the stock set's case (such as `MENU`).
  Resource paths use ASCII letters/digits, `_`, `-`, `.`, `/`, at most
  240 characters, and all contract 1 confinement rules. No links or reparse points
  at the gameplay root or in its relative path components. Trusted ancestors
  above that root may be links (for example redirected profiles or mount points).
  Resources come only from the declaring gameplay root;
  a missing file cannot borrow another pack's resource.
- Native sound lookups canonicalize ASCII case when matching named overlays,
  including synthesized soil suffixes such as `bastionDefault`. Stock sound sets
  and groups retain their exact native name comparison.
- First enabled gameplay root wins **per name**, then the existing stock bank.
  Duplicate names within either array or duplicate JSON keys refuse the registry.
  Image requests match names case-insensitively, as the stock image-bank lookup
  does; registry names and conflict-reporting keys are lowercase, so differently
  cased requests have the same winner. Sound names remain case-sensitive.
  Reordering and remounting use the existing restart boundary. No files are deleted.
  A malformed registry is refused as a unit with `named overlays refused` in the
  runtime log. The checker emits `named-overlay-invalid`. A media failure after
  registration leaves its winning name unavailable, with a diagnostic.
- A sound extends an existing named sound set (`mech` for mech voices). An unknown
  set refuses that sound with a diagnostic. Version 1 defines no new sets, subsets,
  groups, search paths, device settings or callbacks. Existing groups retain their
  ownership and resolve sound references through the ordinary name lookup. A sound
  winner shadows stock sounds and groups through that lookup even while unloaded.
  Optional `voice` and `looped` default false; `volume` defaults 1, finite in 0..1.
- WAVs end in `.wav`: canonical 44-byte PCM headers, mono/stereo, 8/16-bit,
  8000..48000 Hz, positive whole sample frames and exact RIFF/data/file sizes.
  Additional chunks, compressed audio and cue tables are outside this version.
  Set loading reads samples lazily, and existing set unload retires buffers/queues.
  Metadata lives until sound sets are freed.
- Images end in `.zimg`: one native texture record, with the 16-byte little-endian
  header `uint32 flags; int16 width,height; uint32 auxiliary; int16 palette_count,
  stretch`. Set RGB565 bit `0x01`; only native alpha bits `0x02`, `0x04`, `0x08`
  may accompany it. Dimensions are 1..1024, palette count 0..256, stretch 0..3.
  Follow with width*height RGB565 pixels (no palette), or width*height byte indices
  (inline palette); then width*height alpha bytes when bit `0x08` is set; then
  palette_count RGB565 colors. Exact size, valid indices, no global palette and no
  serialized ownership flags. Pixels load lazily through the native image lookup;
  each texture owns its buffers/palette and survives registry retirement until
  freed normally. Like stock bank lookups, each direct image lookup decodes a
  fresh caller-owned texture; there is no decoded library-lifetime cache. The
  existing texture layer (`cache_fetch`/`cache_release`) shares and reference-counts
  textures by the exact requested spelling for both stock and overlay images.
  Native RGB555 conversion still applies. World/mech texture-bank
  lookups do not use these records.
- Limits: 1 MiB per JSON registry, depth 8, 256 sounds and 256 images per root,
  8 MiB per WAV, 3,146,256 bytes per image. Across a snapshot: inspect at most 64
  mounted mod roots, read at most 4 MiB registry text plus one bounded overflow
  candidate, admit at most 4096 records and 64 MiB media/decoded buffer bytes.
  Charge each record, including shared references and losing candidates. Header
  admission precedes allocation, and lazy reads recheck paths, sizes and headers.
- Multiplayer hashes include canonical **sound definitions** from these gameplay
  registries. Image records, `.zimg` pixels and WAV samples remain cosmetic and
  excluded. Mech rows and gameplay definitions retain their existing hashes.
  Pure visual bindings remain outside gameplay matching.

### Settled questions

- `mod.txt` stays the authored file for gameplay. The runtime, its reference and its
  editor already read and write it, and a second form would have to be kept in step.
- A visual that dresses something its own pack adds sets `needs_gameplay: true`. The
  runtime then uses it only where the pack's gameplay payload is mounted, and only when
  the pack is listed in `visuals.txt` under [contract 2](#2-installed-layout).
- A `campaign=` row that names a file the pack does not hold stays a runtime `mod-`
  warning; the pack check does not read `mod.txt`.

## 2. Installed layout

### Where things are

| What | Where | Written by |
| --- | --- | --- |
| An installed pack | `<pack library>/<pack id>/`, with `pack.json` at its root | Launcher |
| A pack's mod | `<pack library>/<pack id>/<gameplay.root>/` | Launcher (as part of the pack) |
| A player's own mod | `<write dir>\mods\<name>\` | Player, runtime |
| An entry's ticks | `<write dir>\campaigns\<entry>\mods.txt` | Runtime, launcher |
| The packs whose visuals are on | `<pack library>/visuals.txt` | Launcher |

The pack library is the launcher's existing one (`PackManager.cs`). The entries are the
runtime's existing ones: `mw3` (the game's campaign), `ia` (Instant Action), `mp`
(multiplayer), `<mod>~<id>` for a mod's campaign, and the player's copies
(`runtime/mw3-re/src/upgrades/mods/campaign_entries.cpp`).

### Rules

- **The launcher never writes into `<write dir>\mods\`.** The runtime is told the pack
  library's location with `--pack-library <folder>` and treats each installed pack's
  gameplay root as one more mod, read only.
- **A pack's mod is named by the pack's `id`.** That is the name in a tick file.
- **Search order** for a file two sources both hold: the write directory, then the
  ticked mods in their tick-file order, whether a mod is the player's or a pack's. A
  pack has no special rank.
- **A name clash is refused, not resolved.** A pack whose `id` is also a folder in the
  player's `mods\` is left out with `pack-id-clash`. The player's mod is used.
- **Install** extracts to a staging folder, runs the contract 1 check, and only then
  moves the folder into place. A pack that fails is never present under its final name.
- **Ticks stay in the runtime's files.** The launcher turns a pack on or off for an entry
  by adding or removing its `mod=<pack id>` line in that entry's `mods.txt`, writing a
  new file beside it and renaming it over the old one, as the runtime does. The launcher
  keeps no second copy of that state.
- **The launcher edits tick files only while no game process is running**, and says so
  when one is.
- **Default ticks at install**, for a pack with a `gameplay` section: `ia`, `mp`, and
  each custom campaign entry present. Never `mw3`. A new line goes at the end of the
  file, so it never outranks what the player already ordered. A pack that is being
  updated keeps the ticks it had.
- **A visual-only pack has no ticks.** It is on or off as a whole, in the launcher.
- **The launcher writes `<pack library>/visuals.txt`.** It holds one line
  `pack=<pack id>` for each pack whose visuals are on, in the launcher's pack order,
  highest priority first. The launcher's pack order is the order of the launcher's
  pack list, which the player can arrange; the first pack in it is written first.
  - An id listed twice keeps its first place.
  - Listing an installed pack that has no `visuals` section does nothing.
  - Listing an installed pack that an error leaves out adds no further problem; the
    pack's own problem already says why.
  - An id that is not an installed pack is reported as `pack-visuals-unknown`: in the
    log at start, and in the content report's top-level `problems`, with `file` set to
    `visuals.txt` and `line` set to the id's first line. It is a warning, since it
    leaves no source out, and is reported once for each id however often it is listed.
    It never stops the game. A folder with no `pack.json`, or with a schema 1 or 2
    `pack.json`, is not an installed pack for this rule. A folder the runtime already
    reports as a broken schema 3 pack, such as one whose `pack.json` cannot be read or
    is invalid, comes under the rule above and is not also reported as
    `pack-visuals-unknown`.
- **The runtime reads the file once at start**, from the folder given by
  `--pack-library`. It uses the valid visuals of each usable pack listed, in that
  order. A pack that is not listed has its visuals off.
- **File form.** The file is UTF-8 text. The launcher writes it with no byte order
  mark and with `\n` line endings. The runtime accepts `\n` or `\r\n`, a last line
  with or without a line ending, and skips one byte order mark at the start of the
  file.
  - A line that is empty or holds only spaces and tabs is skipped. A line whose first
    character is `#` is skipped.
  - Every other line must be exactly `pack=<pack id>`, with nothing before `pack=`, no
    spaces around `=` and nothing after the id, where the id has contract 1's `id`
    form. Any other line, including one that is not valid UTF-8, is reported as
    `pack-visuals-line-invalid` and skipped: a warning, in the log at start and in the
    content report's top-level `problems`, with `file` set to `visuals.txt` and `line`
    set to the line's number counting from 1. So `pack=Bad Id` is an invalid line, not
    an unknown pack.
  - An id that has the right form is compared exactly, character for character, with
    the folder names in the pack library.
- **This is about a schema 3 pack's `visuals` only.** Gameplay stays in the tick files.
  The arguments the launcher passes today for schema 1 and 2 packs (`--cc-model` and the
  like) are not affected. A visual with `needs_gameplay: true` is used in a run only when
  its pack is listed in the file and its gameplay payload is mounted for that run.
- **No file means no pack visual.** A missing file is not a problem: a start with only
  `--pack-library` and no `visuals.txt` draws nothing from a pack's `visuals`, so a
  plain start is unchanged. An empty file also means none is on. A file that is there
  but cannot be read is reported as `pack-visuals-line-invalid`, a warning, in the log
  at start and in the content report's top-level `problems`, with `file` set to
  `visuals.txt` and no `line`. It then counts as an empty file, for a start and for
  the content report alike. Without `--pack-library` the file is not looked for.
- **The launcher writes the file the way it writes a tick file:** a new file beside it,
  renamed over the old one, and only while no game process is running, saying so when
  one is. It keeps no second copy of this state: the file is the record of which packs'
  visuals are on.
  - It lists only schema 3 packs that have a `visuals` section.
  - It writes the whole file again from its pack order each time something changes. It
    does not keep comments or lines it does not know.
  - When no pack's visuals are on it writes an empty file and does not delete the file,
    so the content report matches a start.
  - At install, a schema 3 pack with a `visuals` section gets a line at the end of the
    file, so its visuals are on without a further step and it does not outrank what
    the player already ordered. A pack that is being updated keeps its line and its
    place if it still has a `visuals` section and loses its line if it no longer has
    one. A pack that was not listed stays unlisted.
- **Visuals are decided at start.** The runtime does not write the file in this version
  and the in-game MODS screen changes tick files only, so a change to which packs'
  visuals are on shows from the next start, and a pack ticked on the MODS screen but
  not listed runs its gameplay without its visuals. A later contract change may let
  the MODS screen write this file; that is why it is a file and not an argument.
- **For `pack-dependency-missing`:** a usable visual-only pack counts as on only when it
  is listed. A usable pack with a `gameplay` section counts as on by its gameplay
  (mounted in a run; in the content report, ticked for at least one entry or owning a
  campaign entry), whether or not it is listed.
- **Uninstall** removes the pack's folder, its line from every `mods.txt` and its line
  from `visuals.txt`, when that file exists, leaving an empty file if no line remains.
  Saves are left alone; the runtime already names a missing mech or weapon.

### Archive containers

A `.mw3pack` archive is a zip with `pack.json` at its root, in one of two containers.
Both install the same folder tree; the container is only how the files travel.

- Zip container: every file in `pack.json` `files` is a zip member with the same path.
- Store container, which stores each texture once to make downloads smaller:
  - `pack.json` is byte-identical to the zip container's, so the installed manifest hash
    is the same. A store container needs manifest schema 2.
  - An index member `mw3pack-store.json`:
    `{"schema_version": 1, "files": {"<path>": [{"blob": "<64 lowercase hex>", "bytes": <n>}]}}`.
    Every path in `pack.json` `files` appears once; the installed file is its parts joined
    in order; an empty file has an empty list.
  - Blob members `blobs/<SHA-256 of the uncompressed part>.zst`: stored in the zip without
    zip compression. The builder writes one zstd frame that records its content size; the
    launcher accepts any zstd data that expands to exactly the part's declared bytes.
  - A texture bank (`ZBD-texture-v1`) is split into its header and table as one part and
    each entry as one part, so an entry used by several banks is stored once. Every other
    file is one part.
  - Nothing else may be in the archive.
- The launcher treats an archive as a store container exactly when a root member named
  `mw3pack-store.json` is present, so a schema 1 or 3 pack carrying that name is refused.
  Limits it enforces: at most 65,535 members (10,000 for the zip container), an index of
  at most 8 MiB, at most 262,144 parts, a zstd window of at most 128 MiB, and each part
  must be at least 1 byte and expand to exactly its declared bytes. The 8 MiB index limit
  is reached first, at about 97,000 parts. The blob sizes added up over every part that
  names them (a blob named by two parts counts twice) may be at most 16 GiB, the same
  ceiling as the installed size. Every installed file is then checked against the size
  and SHA-256 in `pack.json`, as for the zip container.
- A launcher that predates the store container refuses such an archive before installing
  anything.
- A store-container pack published in the signed asset pack catalog must list
  `"pack-store-container": 1` in `bundled_runtime_capabilities`. The launcher adds this
  capability itself when it plans offers for the bundled MW3-RE runtime (issue 990). An older
  launcher passes only the runtime's capabilities, so it is never offered the pack.
- That capability only gates installs that use the bundled runtime. For an install on the
  older separate ("legacy") runtime, the launcher compares only `minimum_runtime_version` with
  that runtime's version and cannot say what the launcher itself can install. So the entry's
  `minimum_runtime_version` must also be higher than every legacy runtime version ever
  published; store-container packs are then offered to bundled-runtime installs only.
- Today `tools/remaster-launcher/build_environment_packs.py --container store`,
  `tools/remaster-launcher/repackage_environment_lighting.py --container store` and
  `tools/remaster-launcher/pack_store.py convert` (which repacks an existing zip pack)
  write the store container. Both `--container` options still default to `zip`.

### Settled questions

- Multiplayer takes a new gameplay pack by default, as the owner decided. The launcher
  tells the player at install that others need the same pack to join, and the runtime's
  existing lobby check says what differs.
- A state file was chosen over command-line arguments by the owner on 2026-11-28, so
  that the list lives in one place beside the packs, reads the same however the game is
  started with that pack library, and can later be written from the in-game MODS screen.
- The owner decided on 2026-12-04 that environment packs store each unique texture once
  with zstd and rebuild the banks at install, gated by the minimum runtime version
  (issue 829), and on 2026-12-05 that a store pack picked by hand in an older launcher is
  refused with the existing error.

## 3. Runtime content report

One command prints one JSON document and exits:

```text
mw3 --content-report --install <game folder> --write-dir <folder> --pack-library <folder> \
    [--cc-hud original|core-critical] [--entry <id>] [--game-mode single|network] \
    [--cc-hud-artwork <folder>]...
```

Optional HUD context flags default to `--cc-hud original`, `--entry mw3`, `--game-mode single`,
and no standalone `--cc-hud-artwork` inputs. Repeated `--cc-hud-artwork` arguments preserve
order and duplicates up to 64 entries; more than 64 are rejected visibly with exit status 2.

It mounts nothing and starts no game. The document's form is
[schemas/content-report-v1.schema.json](schemas/content-report-v1.schema.json), and
[an example](../../tests/fixtures/packs/example-content-report.json) sits with the
example packs, with
[a version 1.3 example](../../tests/fixtures/packs/example-content-report-hud.json) that
carries the `hud` object, and
[a version 1.4 example](../../tests/fixtures/packs/example-content-report-skin-lod.json)
showing both a no-`lod` skin and a per-LOD pair.

Report 1.4 splits skin inventory items by authored LOD as described below.
Report 1.3 adds the optional `hud` object and binding details below. Report 1.0 remains
valid without them. The written contract's version 1.1 clarified campaign names and
version 1.2 added the `visuals.txt` rules. Neither changed the document's fields, so
there is no report 1.1 or 1.2 document form. Today's runtime emits report 1.4 with per-LOD skin inventory items, UI binding fields,
and the contextual pre-draw `hud` object. Reader behavior and the remaining reader
work are stated in the status above.

Report 1.6 adds the optional `hud.pieces` rows for piece layout. Nothing emits them
yet; report 1.0 to 1.4 documents remain valid without them.

Contract 3 version 1.5 clarifies the legacy asset boundary without changing the report document
version. The library may contain schema 1 and 2 asset packs beside schema 3 packs.
A well-formed JSON manifest that explicitly declares integer `schema_version: 1` or
`2` is outside this report: omit it from `sources` without applying schema 3 checks.
It is still not an installed schema 3 pack for `visuals.txt`, as contract 2 states.
Unreadable or malformed JSON, repeated keys, missing or unsupported schema versions,
and broken schema 3 manifests retain their diagnostics; never guess a legacy version.
The launcher shows recognized legacy packs using their own manifest's name, version and
description, and their launcher enable choice for the next launch. That choice does not
prove runtime acceptance or a draw. Their schema 1/2 launch-planner arguments are unchanged.
When an older runtime reports a schema 3 rejection for an installed legacy pack, the
launcher keeps this legacy presentation. Schema 3 packs and player mods still use the
report's acceptance and problems.

Contract 3 version 1.7 defines which missions a source lists, under
[Missions](#missions). It adds no field and changes neither the schema nor
`report_version`, so there is no report 1.7 document form. The runtime does not follow
this rule yet: it lists campaign missions only, and does not check their scripts or
mission files.

Contract 3 version 1.8 says what the report does with text that fails the display-safety
rules, under [Text that cannot be shown](#text-that-cannot-be-shown). It adds no field and
changes neither the schema nor `report_version`, so there is no report 1.8 document form.
The runtime follows this rule. Until it follows version 1.7, it also leaves out a mission
whose name fails under this rule, with this rule's warning.

### What it holds

- `report_version`, `game_id`, `runtime_version`.
- `sources`: every schema 3 pack in the library (including broken or unrecognized
  manifests as above) and every mod in the player's `mods\`. Each has:
  - `id`, `name`, `version`, `origin` (`pack` or `player-mod`), `location`;
  - `used`: false when an error leaves the whole source out;
  - `counts_for_multiplayer`;
  - `adds`: what it brings, by kind (`mechs`, `weapons`, `skins`, `maps`, `missions`,
    `campaigns`, `visuals`). Each item has a stable `name`, and where it applies a
    `title`, a `target`, a `kind`, and `used: false` when that one item is left out;
  - a campaign item's `name` is the runtime's campaign entry id, with its spelling
    kept, and is the folder name under `campaigns\`. A reader uses it as given and
    never builds an entry id itself:
    - for a source with `campaign=` rows, each entry is `<source id>~<campaign id>`,
      also when the source has `kind=campaign` or `base=`. The campaign id is the file
      name of the row's path with a final `.txt` removed, whatever its case;
    - for a source the runtime treats as a campaign with no `campaign=` rows, such as
      a player's copy, the entry id is `<source id>` alone;
    - `title` is the campaign's own name for a campaign file that loads. For a
      whole-mod entry, or a campaign file that fails to load, it is the source's
      shown name, or its id when it has none;
    - an entry found only as a saved folder under `campaigns\`, with no source
      behind it, is not listed here. This report does not list every saved entry;
  - `ticked_for`: the entries it is on for;
  - `problems`.
- `problems`: those that belong to no one source.

#### Missions

Each item in `adds.missions` is named `<world>/<n>`. A source's missions come from its
campaigns or, when those supply none, from its own worlds.

**Campaign missions.** Within a source, the first campaign file that loads with a given id,
compared without case, holds that id, even if one of its missions fails below. A later file
with the same id is left out. A campaign is complete when its file loads, it holds its id,
and every one of its missions has all three of these, as a start requires:

- its world: one of the game's own, or one with a valid `world=` row, and with its world file
  (`zbd/<world>/gamez.zbd`, or another form of it the runtime accepts). A `world=` row is
  valid when its name is allowed, is not one of the game's own and has its world file in the
  source that declares it. A world file alone, with no valid row, does not make a world;
- its world's build script: `<world>.gs` as a loose file, or a name in the first
  `interp.zbd` a start would use. The game's own worlds need no check;
- its mission file: `zbd/<world>/readerm<n>` as `.zbd`, `.zbd.entries` or `.zip`.

These rows and files may come from any enabled source, and the files also from the game. A
source that is not on is also checked against its own rows and files.

An incomplete campaign is left out whole, even when only one mission is missing something.
It is listed with `used: false`, supplies no missions, and gives the source a
`mod-campaign-invalid` error. For a missing world, script or mission file, its display-safe
message names the first such mission and what it lacks, for example
`Mission 2 of world my-map has no mission file.` If that mission's name cannot be reported
(see below), or its world name contains `:`, `/` or `\`, the message leaves the world out:
`Mission 2 of a campaign has no mission file.` The source's other complete campaigns stay in
use.

**Standalone missions.** Only when a source has no complete campaign, it also lists the
missions of each world with a valid `world=` row of its own. For this list:

- `<world>.gs` must be a loose regular file at the same gameplay root. A world scripted only
  in `interp.zbd` can still play, but its missions are not listed;
- each mission is a regular file `zbd/<world>/readerm<n>.zbd` in that source, matched whatever
  its case, where `<n>` is 1 to 99 in ASCII digits with no leading zero.

**One item per mission.** A source lists each `<world>/<n>` once, however many campaigns or
worlds name it. It has `used: true` when any complete campaign or the standalone list
supplies it, and `used: false` when only incomplete campaigns name it. For example, a
source's only campaign names `my-map/1` and `my-map/2`, and the second has no mission file.
The campaign is left out, but if `my-map` qualifies for the standalone list, `my-map/1` has
`used: true` and `my-map/2` has `used: false`. As for every item, `used` is false when the
whole source is left out.

**Names that cannot be reported.** Some mission names do not fit this report. The whole
`<world>/<n>` must be valid UTF-8, at most 80 characters, and pass the launcher's
display-safety rules. For example, `arena+/1` fails: after `+`, the launcher reads `/1` as an
absolute path. The runtime checks the full name before adding an item, for campaign and
standalone missions alike:

- it leaves the item out. It never shortens, replaces or escapes the name, because two
  missions could then share one;
- the source gets one `mod-mission-name-omitted` warning, without the optional `file` field. Its
  message gives only the number of different missions left out, never a name, for example
  `Missions not listed because their names cannot be shown, 2 in total.`;
- nothing else changes. The missions still count when judging a campaign and when deciding
  whether to use the standalone list, and `used` values, visual targets and what the game
  loads stay the same. Other items and other sources are reported as usual.

**Shared world names.** Two sources that declare the same new world both list it. The
standalone rule applies to each source on its own, so a source with a complete campaign lists
only its campaign missions, while the other may list the world's standalone ones. This report
does not choose between them; a start keeps the first one mounted. A reader that offers such
a mission must not assume whose copy will play.

#### Visual items

For report 1.3, every UI binding has a distinct item name `game:mw3/ui/<index>`.
`index` is its zero-based position in the manifest's `visuals` array, from 0 to 511.
The name is at most 15 characters. This also distinguishes repeated legacy bindings.
Report 1.0 keeps its old `game:mw3/ui` names. Do not truncate a registry path to make
a name.

For report 1.4, skin inventory items in `adds.skins` keep the skin's authored `name`,
as in reports 1.0 to 1.3, without a duplicate `title`. An integer `lod` (0 or 1)
identifies each authored LOD; `target` and `kind: skin` identify what it dresses.
A no-`lod` binding yields two items with the same `name`, one for each `lod`.
Names remain 1 to 64 characters. Each item's `used` means that LOD wins under
contract 4, independently of the other LOD.
A fallback does not invent another authored inventory item.
Reports 1.0 to 1.3 keep one item per skin binding, without `lod`.
Only skin items carry `lod`; the schema uses a separate `skin_items` definition
for `adds.skins` and refuses `lod` on other kinds. Other kinds keep their names.

In every report version, a skin name that fails the launcher's display-safety rules
(for example, `C:\Tiger` or `/Tiger`) must be written with a safe replacement name.
Within each source, walk its skin bindings in `visuals` order. Each distinct
(`target`, unsafe authored `name`) pair gets the next `Skin <n>` label for that
target, starting at 1. Skip any `n` for which `Skin <n>` is an authored skin name
on that same target anywhere in the source, including later bindings. Every binding
with that pair uses the same label, whether it has no `lod`, `lod: 0` or `lod: 1`.
For example, a source's bindings on `mech-model:thor`, in order, are `/Tiger` with
`lod: 0`, `/Tiger` with `lod: 1`, authored `Skin 1` with no `lod`, and `/Desert`
with no `lod`. Both `/Tiger` bindings get `Skin 2` (skip the reserved `Skin 1`);
both inventory items from `/Desert` get `Skin 3`. Authored `Skin 1` stays unchanged.
Another target or source starts its own numbering and authored-name reservations.

Emit one warning `visual-skin-name-replaced` on the source per target and unsafe
authored name, with `file` set to the pack-relative `textures` path of that pair's
first binding in `visuals` order. Its display-safe message must use the plain
model name (without `mech-model:`), pack id and replacement label, with fixed prose
and no `:`, `/`, `\` or unsafe authored text. For example:
`Model thor shows a skin from pack desert as Skin 1.`
Include the model name only when the target matches
`mech-model:[a-z0-9][a-z0-9_-]{0,31}`; otherwise use fixed wording such as
`A skin from pack desert is shown as Skin 1.`
Omit the pack attribution when its id fails `[a-z0-9][a-z0-9_-]{0,39}`.
If a rejected skin target itself fails display safety, omit the inventory item's
optional `target` field ([Text that cannot be shown](#text-that-cannot-be-shown)); keep label numbering and authored binding identity unchanged.
These display substitutions never change the authored name or target used for skin resolution.
Schema 3 install support shipped in
[launcher 1.0.62-preview](../mechlab/2026-11-28.md), so contract 1 keeps accepting
those names rather than rejecting packs already accepted by a release.
The runtime replacement and warning remain issue 743 work.

Every UI binding inventory item must include `ui_profile` and `ui_kind`. A typed binding
uses `ui_profile: modular-hud-v1`, `ui_kind: hud`, even if its registry is invalid or
has no valid records. Recognized legacy registries use `ui_profile: prepared-ui-v1`
and `ui_kind` from their registry (`hud` or `menu`). An unreadable registry or unsupported
legacy profile/version must use `unknown` for both fields. A recognized legacy profile
with an unknown kind keeps `prepared-ui-v1` and uses `ui_kind: unknown`. These fields
describe the binding, not a draw result; do not infer them from artwork items.

Each named record also has an `adds.visuals` item named `hud/artwork/<public name>`,
with `kind: ui`, `target: game:mw3` and `binding` naming its UI binding item. This name
is at most 76 characters, under the existing 80-character cap. `binding` is allowed
only on `adds.visuals` items and must use the same index form.

`used` on a UI binding item or a `hud/artwork/` item follows the `visuals.txt` and
`needs_gameplay` rules under [Rules](#rules-2) like any other visual: it is false when
the pack is not listed or its gameplay requirement is not met. Beyond that it means
available, not winning or drawn. A record that an earlier listed pack shadows, or that
original mode leaves inactive, keeps `used: true`; `hud.artwork` says which pack wins.

#### Text that cannot be shown

The launcher refuses the whole report, for every source, when any text outside `location`
and `file` could be an absolute path or holds a control character. Mod and pack authors write
much of that text, and an ordinary name can fail: in `Mechs /w extras` the launcher reads
`/w` as a path. The launcher's `ContentReport.CheckDisplaySafety` defines what fails, and its
answer must not depend on the player's language: letters there mean A to Z only. The runtime
checks each finished text that a mod or pack author, or a folder name, supplies. It leaves
out what fails, as listed here, and never shows a shortened or escaped form of it:

- A source's `name` or `version` becomes an empty string. A reader then shows the `id`.
- An item's optional `title`, `target` or `kind` is omitted, and the item stays. A reader
  shows a campaign without a title by its `name`.
- An item whose `name` fails is left out whole, and so is a `ticked_for` entry. Both are
  identities, and a changed one could stand for something else. A skin's name instead gets
  its label, and a mission's name follows [Missions](#missions); neither adds this warning.
- A source whose `id` fails is not listed.
- A problem's `message` that fails is replaced by fixed, safe wording. The problem stays.
- An `--entry` value that fails ends the command with an error, since the report repeats it.

A source with anything emptied, omitted or left out by this rule gets one
`report-text-omitted` warning, without the optional `file` field. Its message gives only
counts, never the text. Sources that are not listed are counted in one such warning in the
top-level `problems`. Replacing a message adds no warning.

Nothing else changes: `used`, ticks, visual resolution and what the game loads still follow
the authored text, and a broken pack is still listed with its problems.

### HUD selection and winners

`hud` has `resolution` and `artwork`. Optional `context` has `mode` (`original` or
`core-critical`), `pack_order` (at most 512 unique pack ids, first wins), `entry` and `game_mode`
(`single` or `network`). Context must match the launch selection. It does not mount
content, change ticks or run game updates. Without context, `resolution` is
`unavailable`. With original mode it is `original`. With pack mode it is `pending-draw`
in the command's report. Only live status can call it `resolved` after draw lookup.

The selected pack order is [contract 2](#2-installed-layout)'s `visuals.txt`.
`pack_order` holds the usable packs listed there, in file order. A pack that is not
listed is not selected. For HUD selection a pack is usable when its manifest is usable,
its gameplay `mod.txt` (if it has a gameplay root) loads, and it passes the player-mod
clash check and its required dependencies for the context's entry. Report and launch read
that `mod.txt` with the same reader, so a pack whose gameplay payload would not load is
left out of both and named: the report as a source problem, the launch as a log line.
The selection does not stop the game; the next listed pack can win. Other faults that make
a source's `used` false (an unreadable tick file, a content lookup, a campaign path) do
not change HUD selection on either path; the source row still names them. Model and skin
registration skips the same broken-`mod.txt` pack. A link or junction on any folder of the
gameplay root counts as a `mod.txt` that would not load. `mod-report-limit` is a
report-only bound: a source that exceeds the report's read budget is left out of the
report's HUD context, while a start, which has no such budget, can still select it. When the file is there, a start reads the same file, so report
and launch agree on the order. When it is absent there is no selected order: the
report is the plain inventory described under [Rules](#rules-2), it omits `context`,
and `resolution` is `unavailable`. Report and launch must also receive the same mode,
entry and effective legacy input list. Like every pack visual, HUD selection is separate from gameplay ticks and is
decided at start. A visual-only HUD pack requires the pack library too. How mode and
entry reach the report belongs to the later report/launch tasks.
Optional `context.legacy_inputs` lists the effective standalone legacy inputs in order,
each with `location`, at most 64. Omission means none. These are not pack-library
sources. `--content-report` rejects more than 64 `--cc-hud-artwork` inputs visibly with
exit status 2 rather than silently truncating them.

Inventory `artwork` lists the catalogue keys found in named records, sorted by key.
Live status also adds a row for any catalogue key dressed solely by a legacy match,
with `candidates: []` if no named records exist. It must report that legacy winner.
Do not invent keys for legacy draws outside this catalogue. Each row has:

- `key`: the public name; `name`: `hud/artwork/<key>`.
- `state`: `inventory`, `original`, `pending-draw`, `named`, `legacy`, `native` or
  `unavailable`. The first three describe inventory, bypass and pending draw lookup.
  The last four are live draw results. `unavailable` means the native image is absent.
- `candidates`: records with `pack_id`, `binding`, `valid`, `reason`, and optional
  `selected`. Reasons are `available`, `invalid`, `not-selected`, `shadowed` or
  `original`. With context, `selected` is true exactly when the pack is in `pack_order`
  and the binding's gameplay requirement is met. It does not depend on mode or validity.
  Selected candidates come first in pack order; others follow by pack id. Without
  context all follow pack id and omit `selected`. `valid` covers checks already made;
  before a draw it does not assert successful image decode.
- Optional `named_winner`: `pack_id` and `binding` of the first selected record that
  passes registry checks. It is provisional until image decode and native lookup.
- Optional `winner`: `pack_id`, `binding` and `match` (`named` or `legacy`) from an
  actual pack-library draw. For a standalone legacy input winner instead, set
  `legacy_input_winner` to its zero-based index in `context.legacy_inputs` and omit
  `winner`. The row's state is `legacy`. These two winner fields are mutually exclusive.
  Omit both for native fallback or native absence.

**Piece layout rows.** From version 1.6, `hud` may also have `pieces`: the catalogue
piece names found in named version 2 records, sorted by name, at most 8. A report
with no version 2 record omits `pieces`. Each row has:

- `key`: the piece name; `name`: `hud/piece/<key>`.
- `state`: `inventory`, `original`, `selected`, `unsupported` or `native`. `inventory` is a row
  without context. `original` is a row in original mode. `selected` means a winner is
  chosen and the release transforms the piece. `unsupported` means a winner is chosen
  but the release does not transform that piece (`hud-piece-unsupported`); the piece
  draws natively. `native` means no candidate can win, because none is both
  selected and valid; the piece draws natively.
- `candidates`: as for artwork rows, with the same fields, order and `reason`
  precedence. `shadowed` means an earlier valid selected record wins this piece.
- `winner`: `pack_id` and `binding` of the winning record, one of the row's candidates.
  A piece record has no images, so the winner is known before any draw. Rows in
  `selected` and `unsupported` state must have it; rows in `inventory`, `original` and
  `native` state must omit it.

The report producer must group candidates from all packs into one row per key and emit
rows in strictly increasing key order. The schema subset checks the row shape, that only
`selected` and `unsupported` rows carry a `winner`, and that a row with a `winner` has
at least one candidate. Typed report validators must also reject duplicate keys even
when candidates differ, out-of-order rows, any name other than `hud/piece/<key>` for
that row, a `selected` or `unsupported` row without a `winner`, and a `winner` that is
not one of the row's candidates. For example,
a row with key `heat` and name `hud/piece/compass` is invalid.

Emit `hud-piece-shadowed` for each shadowed record and `hud-piece-unsupported` for an
unsupported winner.

If `needs_gameplay: true` and this pack's gameplay payload would not be mounted for
`context.entry` (the pack is not ticked for that entry and does not own it as a
campaign entry), `selected` must be false. A valid candidate then has `reason: not-selected`, even if its
pack is in `pack_order`. It cannot win or charge image bytes. A shared image can still
be charged through a different eligible binding. `used` follows the `needs_gameplay`
rule under [Rules](#rules-2), which asks about any entry, not only `context.entry`.

Choose `reason` by this precedence: `invalid` for a failed known check; otherwise
`not-selected` when context makes `selected` false; otherwise `original` in original
mode; otherwise `shadowed` if an earlier valid selected named record wins; otherwise
`available`. Without context use only `invalid` or `available`. Thus original mode
never hides an error or turns an unselected or unticked candidate into a selected one.
It makes every included row's state `original`, independently of candidate reasons.

No-context and original rows omit all winner fields, including `named_winner`.
Pending rows omit `winner` and `legacy_input_winner`. Live status
updates the provisional choice after a bad image falls through. `candidates` is the
named fallback order, not a claim that hash matches are known. The inventory includes
legacy binding items; legacy identity matches stay pending until a draw can supply
pixels. A pack-library legacy winner's binding identifies that legacy item; a standalone
winner uses its input index instead. Never invent a name-to-hash table. Emit problems
for rejected, shadowed, redundant and absent records.
The example report illustrates a pending named choice, not a live rendering result.

A problem has a `code` from [Problem codes](#problem-codes), a `severity` (`error`: the
item or source is left out with nothing in its place; `warning`: nothing usable is left
out: the item or source is used, a base model or texture is used in its place, or a
state file or a line in it is skipped), a plain-sentence `message`, and where they
apply a `file` and a `line`. For named HUD artwork the item is the record: an error
leaves that record out, and its artwork name then falls through to a later pack or
the native image.

### Rules

- **The launcher and Mod Studio show this report.** Neither works out for itself what a
  pack contains or whether the game will accept it.
- **A broken pack never stops the game.** It is left out and named.
- **The report reads the same `visuals.txt` as a start does.** When the file is there
  (also when empty or unreadable), a pack that is not listed keeps its own `used` as it
  would be, each of its visuals is reported with `used: false`, and no problem is added
  for being unlisted. A visual that is off, here or under the `needs_gameplay` rule, is
  still checked: a problem with its target or dependency is reported as it would be
  were it on. A listed pack's visual is reported with `used: false` when it
  loses to an earlier listed pack's binding of the same thing that is itself used
  ([contract 4](#4-visual-binding-rules)). Problems found in the file are in the
  top-level `problems`.
- **`needs_gameplay` in the report.** A visual with `needs_gameplay: true` is used only
  when both hold, as well as every other rule (target, dependency, first wins): its
  pack counts as listed, and its pack is ticked for at least one entry or owns a
  campaign entry. When they do not hold it is reported with `used: false`, and that
  alone adds no problem. The second part is the report's form of contract 2's "its
  gameplay payload is mounted for that run", since the report mounts nothing.
- **When the file is not there, the report is a plain inventory.** Every usable pack
  counts as listed, and no visual loses to another pack, since there is no order. This
  is what the report did before the file existed, and it differs on purpose from a
  start, where no file means no pack visual. A launcher that wants the report to match
  a start with no visuals on writes an empty file.
- **Stable order.** `sources` are sorted by `origin`, then `id`; items by `name`. The
  same files give the same document.
- **Versioning.** A reader must reject an unknown first number. Within a known first
  number it must reject a second number higher than the highest report document version
  it implements, even when no new field is present. This limit must be explicit in the
  reader, independent of the shared schema file. It must accept older defined forms
  that pass validation. An unknown field remains an error in any accepted version.
  New fields require a rise in the second number and matching semantic reader support;
  merely updating the shared schema does not establish that support.
- **Display and path safety.** `location` is the only field that may contain an
  absolute path of the player's machine. Free-text fields, including `message`,
  keep their existing display-safety checks. A problem's optional `file` is a
  pack-relative path, checked with contract 1's portable path rules instead of the
  free-text absolute-path regex. Readers refuse rooted paths, drive or UNC prefixes,
  backslashes, and empty, `.` or `..` parts; the remaining contract 1 restrictions
  (length, trailing dots or spaces, control and reserved characters, and Windows
  device names) apply too. Valid paths such as `skins (v2)/stripe.bwtex`,
  `visuals/é/x.bwtex` and `a+b/c.bwtex` are kept as written. The runtime ships bundled
  with the launcher, so no released launcher reads a report from a newer runtime.

### Settled questions

- This command checks manifests, file tables, names and targets. For the file table it
  checks that each listed file is present with the stated size, and that no file is
  unlisted. It does not hash files or read them to verify the file table: hashes are
  verified at install ([contract 2](#2-installed-layout)), and hashing a pack of
  several gigabytes would make the report too slow to show each time the launcher
  asks. The file table check therefore does not find a change of content that keeps
  the file's size. The command does read `mod.txt` and campaign files, to list what a
  source adds, and may find problems in them, but does not verify their hashes. From version
  1.7 it may also read the list of names in `interp.zbd`, to find a campaign world's build
  script, but not the scripts themselves. It does not decode
  meshes or textures. A file that fails to decode is found when it is first needed, falls
  back to the base model or texture, and is named in the log with the same problem form.

The new profile adds bounded registry JSON reads to this command. It reads at most
1 MiB per HUD registry and checks names and declared resources. It does not hash or
decode images. An image that later fails to decode falls through to the next candidate
and is reported as `hud-resource-invalid`. An installed pack is not proof of a draw.

## 4. Visual binding rules

The evidence for how binding works today is in the README, under
[Can an HD model attach to a mech a mod added?][model-bindings].

[model-bindings]: README.md#can-an-hd-model-attach-to-a-mech-a-mod-added

### Targets

Every visual names what it dresses as `<target kind>:<name>`.

| Target | Names | Example |
| --- | --- | --- |
| `mech-model:<model>` | Base model from `mech= model=`, or stock model | `mech-model:thor` |
| `world:<folder>` | A world folder, the game's or a `world=` line's | `world:c1` |
| `mission:<world>/<n>` | Campaign `mission=` name | `mission:c1/2` |
| `game:mw3` | The game as a whole | `game:mw3` |

A name is lowercase letters, digits, `_` and `-`, at most 32 characters.

### Kinds and their files

| `kind` | Allowed targets | `files` roles |
| --- | --- | --- |
| `model` | `mech-model` | `mesh`, `textures`; optional `normals`, `materials`, `emission` |
| `skin` | `mech-model` | `textures`; optional `normals` |
| `cockpit` | `mech-model` | `mesh`, `textures`, `marks`; optional `normals`, `materials` |
| `environment` | `world`, `mission` | `registry` |
| `ui`, `music`, `cinematic` | `game` | `registry` |

- A `model` has a `lod`: 0 is the close version and 1 the distant one. A target may have
  one of each.
- Model `emission` files use BWMEM1. Each file binds to that LOD's mesh, UVs
  and full RGB565 albedo. It defines emissive UV regions and optional point
  lights on rigid batches. The lighting, effect-light and fixture-light
  switches control emission. Alternate prepared skin textures use their own
  texture binding and do not inherit the model's emission.
- A `skin` has a `name`, shown once per target and name in the Mech Lab when either
  LOD is bound. Its optional `lod` is 0 (close) or 1 (distant). Without `lod`, its
  `textures` and optional `normals` files serve both LODs, preserving existing packs.
  Each winning LOD keeps its own companion normals. A missing LOD inherits both
  files from the other LOD after selection; a winning binding without `normals`
  uses that LOD model's normals, never the other winning skin binding's normals.
  Skin normals use the model normal reader (BWNRM1/2/3), including its material,
  binding, hash and decoded-size checks. Each bound normal image must also match
  its skin albedo dimensions. A refused skin payload reports its decode error
  and uses the primary model appearance. Albedo and normal planes share the skin
  cache budget and stay alive together while a draw owns them.
  Before 1.4, `lod` on a skin had no defined meaning and no pack we know of set it;
  under 1.4 it selects that LOD.
- A `cockpit` is the HD cockpit drawn over a mech's native cockpit; see
  [Cockpits](#cockpits) below.
- `registry` is the existing registry file for that kind of payload. Those four kinds
  keep their present inner format unless a binding selects the typed HUD profile below.

The pack check enforces the target grammar and this whole table, so a pack author finds
a malformed binding at build time, not in the game: a kind used with a target kind the
table does not allow is `visual-kind-target-mismatch`; a required role absent from the
visual's `files` is `visual-role-missing`; a role the table does not list for that kind
is `visual-role-unknown`; a `model` without `lod` or a `skin` without `name` is
`visual-field-missing`; and two bindings in one pack for the same target, kind and `lod`
(models), or overlapping LODs for the same target and `name` (skins), are
`visual-duplicate-binding`. A no-`lod` skin overlaps both LODs.

One pack may hold several `ui` bindings, including a legacy menu registry and a named
HUD registry. It may hold at most one binding with `hud_profile: modular-hud-v1`.
Repeating that profile is `visual-duplicate-binding`, regardless of the registry paths.
Legacy untyped UI bindings retain their existing meaning and multiplicity. Their
registries need no migration. This new duplicate rule does not reject an old pack.

### Cockpits

A mech's cockpit has two layers. The native cockpit is the gameplay root's
`zbd/mechlib/mech_<model>_hud.flt.json` (or a borrowed stock cockpit, declared with the
`cockpit` slot of [stock sharing](#explicit-mech-stock-sharing)). It holds the node the
definition's `hud` `cage` names, and the definition sets its eye. An optional `cockpit` visual adds the HD
cockpit, drawn in its place. Contract 4 version 1.5 adds this kind.

- **Roles.** `mesh` and `textures` are a prepared model's files, as for a `model`;
  `normals` and `materials` are optional. `marks` is a `cockpit-marks-v1` JSON file,
  [schema](schemas/cockpit-marks-v1.schema.json): `version` 1, `glass`, the material
  names that form the glass surface (at least one), optional `screens`, each a
  `slot` from 0 to 15 and a `material` name, and optional `damage`, each a `material`
  name and the native damage `piece` it follows: `crack01` to `crack03`, `ding01` to
  `ding03` or `hcrack01` to `hcrack03`, at most 64 entries. A slot appears at most once.
  Several damage materials may follow one piece, but a damage material appears once and is never also
  glass or a screen. Marks without `damage` stay valid.
- **Space.** The HD mesh is authored in the torso node's space, the space the native
  cockpit already uses, so the runtime applies no placement transform.
- **One per target.** A pack holds at most one `cockpit` per target; a second is
  `visual-duplicate-binding`. A cockpit has no `lod` and no `name`; either is
  `visual-field-forbidden`.
- **Marks.** The pack checks validate the marks file's shape, its slots and its damage
  materials (`cockpit-marks-invalid`). They do not match the names against the mesh, because
  `mesh` and `materials` are binary prepared files. The runtime checks the names when
  it loads the HD cockpit, and the mech exporter writes them from the scene.
- **The runtime drops only the binding.** At runtime a cockpit binding with the wrong
  target kind, a missing or unknown role, a forbidden field or a duplicate key is
  dropped: the rest of the pack loads, the content report lists the binding as
  `<target>/cockpit` with `used: false` and the problem's code, the game's log names
  the code when the pack is selected, and the mech shows its native cockpit. An unsafe or undeclared path is still a pack problem, as for every
  kind. The pack checks refuse all of these, so an author finds them at build time.
- **`min_engine_version`.** A pack with a cockpit binding must set
  `min_engine_version` to the first release that supports this kind; a pack without
  it is `cockpit-min-engine-missing`. Older runtimes and launchers reject the unknown
  kind as `manifest-invalid`. The release number is assigned at release time, not here.
- **Replacement packs** may bind a cockpit to a stock model. The stock native cockpit
  and its eye do not change.

- **Drawing.** On the Core Critical (Vulkan) renderer with geometry `partial`, `gpu` or
  `cpu-reference`, the HD cockpit is drawn in first person in place of the whole native
  cockpit, at the native cockpit's pose, with the same eye and camera. The native cockpit
  stays loaded, so its HUD cage, damage animation and screen scripts keep running; it is
  drawn instead on the SDL renderer, with geometry `legacy`, and for a dropped binding.
  Detached photo and replay cameras and the HUD self-view hide the HD cockpit as they hide
  the native one. It is lit like an HD model, by the sun or moon and the dynamic lights,
  with its normal maps when present.
- **Mesh.** Accepted mesh versions are BWMESH 1, 2, 3, 5 and 6. BWMESH 4 is skinned and
  BWMESH 7 needs the Orion guard batches, so neither can be a cockpit. Placement frames are
  ignored, and every batch is drawn every frame.
- **Materials.** A cockpit's `materials` file uses the asset id `<model>:cockpit`.
- **Glass.** Glass is drawn see-through with one fixed tint.
- **Damage.** A `damage` material is drawn exactly while the native piece it follows
  would show: `crack01` to `crack03` and `ding01` to `ding03` appear when the head is hit
  and clear on reset, and `hcrack01` to `hcrack03`, the pane pieces a crack replaces, show
  until their crack appears. Damage is drawn without scene lighting and without the glass
  tint, after the glass. When the texture libraries hold a picture with alpha named by the
  batch's texture, its name up to any `@` (`cpit_crack01@crack02` names `cpit_crack01`,
  from an installed HD texture pack, say), that picture is drawn with its own alpha, at
  full precision up to 1024 texels a side; the `@` lets several pieces, each its own
  material, draw one picture. The name is matched case-insensitively against every
  loaded texture library, world and image libraries included, as the game matches
  texture names, so a damage texture meant to draw its own art needs a name no library
  holds. Otherwise, or when the library picture has no alpha or can't be loaded, the
  batch's own HD texture is drawn, opaque, since BWTEX1 textures have no alpha.
- **Damage without `damage` marks.** A cockpit whose marks have no `damage` gets decals
  instead: when the native cockpit shows a crack or a ding, its picture is drawn on the glass
  with its own transparency and clears when the native mark does. The picture is read from
  the texture libraries at full precision (an installed HD texture pack's, with its full
  alpha); the uploaded stock picture is used only when no library has one. The stock crack
  picture is a quarter crack with the impact in a corner; the decal keeps it so, faded out
  with the distance from that corner. A ding is centred and fades toward its edges. Decals
  are drawn without scene lighting. Measured against the smaller extent of the glass in the
  plane facing the eye, a crack decal is 40% of it and a ding 25%, and each of the three
  crack and three ding slots has its own fixed place.
- **Screens.** Screen slots 0, 1 and 2 show the current frames of the stock animations
  `cpit_ania`, `cpit_anib` and `cpit_anic`. A slot whose animation is missing shows its own
  HD texture, and slots 3 to 15 always do. A material marked both as glass and as a screen is
  a screen. A material marked for two screen slots keeps the first, and the runtime logs
  `cockpit-screen-slot-repeated`; the cockpit still loads.
- **Load-time drops.** The runtime also drops a cockpit binding when it loads it, and the
  mech shows its native cockpit, if: the `marks` file is unreadable, over 64 KiB or fails
  `cockpit-marks-v1` (a byte order mark, a duplicate or unknown key, `version` not 1,
  `glass` not 1 to 64 unique names, screen slots not unique from 0 to 15, an unknown damage
  piece, or a damage material listed twice or also marked as glass or a screen); a marked
  material is not in the mesh; the mesh or textures can't be read; or the mesh version is
  not accepted. These drops are logged only, as `cockpit-load-failed` with the reason. They
  are not in `--content-report`, which never decodes meshes. The same code is also logged,
  worded "disabled for session after a draw fault", when drawing a loaded cockpit fails at
  runtime; the native cockpit is then drawn for the rest of the session.

### Rules

- **Skins and models are keyed by model name everywhere.** The Mech Lab's skin list and
  the renderer use the same key. Two mechs that share a base model share its HD model and
  its skins. The condition that a mech must have exactly eight original skins is removed.
- **A chosen pack skin is identified by its model and authored `name`.** Sharing a skin
  list does not share a choice: each mech slot holds its own, and a slot without a choice
  uses its model's default look: the look it has when no pack skin is chosen. Wherever a
  choice is kept or sent (the Mech Lab, saves, mission spawning and multiplayer), it is
  the pair of the model's plain name and the skin's authored `name`, never a row number,
  a catalogue position, a pack id or the report's `Skin <n>` label. The authored `name`
  is kept and compared exactly, byte for byte, with no case folding or replacement.
  Pack order and the pack that supplies each LOD may change without changing the choice.
  When no binding that is itself used resolves that pair, the slot draws its model's
  default look and keeps the choice, so the skin returns when its pack does. Each
  multiplayer peer resolves the pair against its own listed packs. Stock skins keep
  their original numbering, so saves that chose one read unchanged; a save made before
  this rule that holds a pack skin's row number reads as no choice.
- **A mech that wants its own look has its own base model.** A variant that only changes
  numbers borrows a stock model and is drawn as that stock mech.
- **The HD model follows the base model's skeleton.** Each part name the HD model refers
  to exists exactly once in the base model. The pack tool checks this at build time. The
  runtime checks again when the model is first needed and, on a mismatch, draws the base
  model and logs `visual-skeleton-mismatch` as a warning. The content report does not
  decode models, so it never reports this code.
- **No behaviour is keyed on a chassis name in code.** What one model needs is a named
  entry in its binding's `options`: `headlights` for the sockets the model's lights
  attach to, and `guard_fit` for the correction the Orion's model needs today.
  Workstream C defines each option's fields when it moves it out of code.
- **Weapon mounts are gameplay, not visuals.** Where a mech's weapons sit comes from its
  definition (`dfn_<mech>.zrd`) in the gameplay payload, as it does for stock mechs.
- **One pack may dress another pack's content.** It declares a dependency on that pack.
  Without it, or with that pack off (see [contract 2](#2-installed-layout) for what
  counts as on), the visual is left out with `pack-dependency-missing` or
  `visual-target-unknown`.
- **Two listed packs that bind the same thing:** a model's target and `lod`; a skin's
  target, `name` and LOD; for the other kinds except `ui` the same target and kind.
  A skin without `lod` binds both LODs. The order in `visuals.txt` decides each LOD
  independently: the first binding that is itself used wins, and the report names
  both. A later no-`lod` skin can therefore win only the LOD left unclaimed by an
  earlier per-LOD skin. Resolve both LODs before applying fallback.
  The two LODs of one named skin may come from different packs, each drawing its
  file from its own pack. This mix is not a fallback and emits no warning.
- **`ui` bindings combine per image, not per binding.** Two listed packs may both hold
  `ui` bindings and neither loses as a whole. Named HUD artwork is decided for each
  artwork name, in the same `visuals.txt` order, as
  [Combining named and legacy artwork](#combining-named-and-legacy-artwork) says. A
  legacy registry keeps matching each image by its identity.
- **Within one pack, models, skins and the typed HUD profile have duplicate limits.**
  A pack holds at most one model per target and `lod`. For each skin target and
  `name`, it holds either one binding without `lod`, or at most one `lod: 0` and one
  `lod: 1`. A no-`lod` binding mixed with any
  per-LOD binding, repeated no-`lod` bindings, and repeated explicit LODs are
  `visual-duplicate-binding`, regardless of their file paths or array order.
  It holds at most one binding with `hud_profile: modular-hud-v1`, as stated above.
- **A named skin with only one winning LOD stays listed.** After all eligible packs
  are resolved, the unbound LOD draws the bound LOD's textures and optional normals,
  as the existing one-file behavior does. Emit `visual-skin-lod-fallback` once per
  target and name in the start log and on the owning source in the selected content
  report. Its message names
  the model by its plain name (for example, `thor`, without the `mech-model:` prefix
  or any colon), the missing and source LOD numbers, and the source pack id. It must
  not quote the skin name. The problem's `file` is the pack-relative path of the
  winning LOD's `textures` file, identifying the binding while keeping arbitrary
  skin text out of the display-safe message.
  For example: `Model thor uses LOD 0 from pack desert for missing LOD 1.`
  This distinct warning makes fallback visible without mislabeling a valid skin
  as a target or skeleton error.
  A complete pair, including a legacy no-`lod` binding, emits no warning. Unselected or
  ineligible skins emit none. With no `visuals.txt`, the report remains an unordered
  inventory and emits no resolution fallback warning. The report does not decode
  textures or prove a draw; decode failures retain the existing runtime fallback.

### Named HUD registry

The registry follows [hud-artwork-v1.schema.json](schemas/hud-artwork-v1.schema.json).
It is UTF-8 JSON, at most 1,048,576 bytes. Its only fields are `schema_version: 1`,
`profile: modular-hud-v1` and `artwork`. `artwork` is an array of 1 to 98 records.
Each record has exactly `name` and `image`, both strings. `name` is from the catalogue
below. `image` is a pack-root path ending in lowercase `.rgba`, at most 240 characters.
There are only 98 distinct names in this version. A name must occur at most once per
pack, even if records point to different images. Array order does not set priority.

Reject repeated JSON keys and non-JSON numbers, as for the manifest. Unknown fields
are errors at every level. In version 1, `pieces` and `elements` are reserved and
rejected, even when empty. They are not usable features. Duplicate names, registry byte limits and
resource checks are required of the typed checker; JSON Schema does not check them all.
The image pattern rejects absolute paths, empty or dot path parts, trailing dots/spaces,
Windows device names, backslashes, forbidden punctuation, ASCII controls and DEL. The filename
must have a nonempty stem before `.rgba`. The typed checker must still enforce the full
contract 1 path policy, file declaration, regular-file and link checks, containment,
size/hash/format checks, duplicate names and image decoding. A pattern proves none of
those filesystem or cross-record facts.

Keep the profile name `modular-hud-v1` when the registry grows. A later contract for
layout or elements must raise the registry's `schema_version` and publish a new schema.
A version 1 reader rejects a newer version with `hud-registry-unsupported`. A supported
version with unknown fields is `hud-registry-invalid`. Later readers must retain the
version 1 path and its artwork-only meaning. They must not migrate or reinterpret old
registries. A profile/version mismatch is also `hud-registry-unsupported`.

The registry and all referenced images must be in the manifest file table. Contract 1's
path, link, data-only, size and SHA-256 rules apply at install. No registry creates a
new filesystem root. Each image's file table entry must declare `format: MW3H-v1`.
The named filename needs no original image identity and no hash in its name.

MW3H-v1 is the existing prepared HUD format. It has a 28-byte header: the four bytes
`MW3H`, then little-endian unsigned 32-bit width and height, then four little-endian
IEEE 754 binary32 values `u0`, `v0`, `u1`, `v1`. It has no numeric version word.
Exactly `width * height * 4` bytes of straight RGBA8 pixels follow in row order.
The loader premultiplies RGB by alpha once. Width and height are each 1 to 8192.
UVs must be finite, with `0 <= u0 < u1 <= 1` and `0 <= v0 < v1 <= 1`. No trailing
bytes are allowed. A file is at most 268,435,484 bytes, including the header.

Decoded HUD image bytes must total at most 536,870,912. Count standalone legacy HUD
inputs and eligible pack-library named and legacy HUD records together. Legacy `menu`
registries in the pack library and menu backgrounds are outside this HUD total. A
standalone legacy directory is a HUD input regardless of any registry's `kind`; that
flag loads sprite files, not registry semantics. In original mode do not decode or
charge any HUD image; the total is zero. Menu-only work is outside that rule.

Visit standalone legacy inputs first in their effective order, identities ascending
within each input. Then visit packs in `context.pack_order`. Finish each pack before
starting the next: visit its named records by public name, then its legacy `hud`
bindings by ascending manifest visual index, identities ascending within each binding.
This is pack-by-pack order, not all named records followed by all legacy records.
Skip an unselected or gameplay-ineligible binding before reading its images.

Charge each distinct source/path once, including losing candidates. A source is either
a standalone input index or a pack id. Do not charge an invalid record or a resource
already charged. If a record would exceed the total, exclude only that record with
`hud-limit-exceeded`, leave the running total unchanged and continue to later records.
A smaller later record may fit. In `core-critical` mode, keep each standalone legacy
directory's existing input validation. Original mode skips that loader entirely.
The combined ceiling is a new resolver rule, not today's loader behavior.

Keep native logical dimensions, positions and source crops. UVs and texture density
must not change gameplay or layout. Image validation must finish before a record can
win a draw.

### Combining named and legacy artwork

Resolve each artwork name separately. Selected pack order is the `visuals.txt` order of
[contract 2](#2-installed-layout). After the standalone input prefix below, the first
valid pack-library record in that order wins. Validate before claiming a name;
invalid records fall through to the next pack, then native artwork. Reuse the existing
legacy `prepared-ui-v1` registry meaning,
MW3H-v1 bytes and repeated `--cc-hud-artwork` inputs. Old hash packs remain valid.

For each native draw, first try standalone legacy inputs in effective order. Repeated
`--cc-hud-artwork` inputs keep command-line occurrence order and first identity wins.
When such arguments are present they replace saved `cc_hud_artwork` inputs; otherwise
saved inputs keep configuration-file order. These legacy matches outrank all
pack-library matches. Startup resolves selected packs from `visuals.txt` and supplies the
ordered named and legacy HUD candidates to `GpuHud` in `core-critical` mode. Do not
reorder or deduplicate the standalone input list.

After that prefix, walk selected eligible packs in order. Within each pack, try its
valid named record first, then matching legacy `hud` bindings by ascending manifest
visual index. Legacy `menu` bindings do not participate in mission HUD matching.
Stop at the first valid match.
A later named record never outranks an earlier legacy match. A named win over a
matching legacy record in the same pack emits `hud-redundant`. A legacy miss after
base pixels change remains a miss; it is not converted to a name. Report actual
legacy matches only after native lookup, not from inventory guesses.

Original HUD mode bypasses named and legacy replacement lookup, regardless of selected
packs. Report valid eligible selected records as inactive with `hud-mode-original`;
candidate reason precedence remains as defined in contract 3. Preserve native calls, pixels
and absence. A known name whose native lookup returns no image must stay absent, even
when a pack supplies it; report `hud-slot-unavailable`. Do not create a new indicator.

`status/light/*` is shared by radar, weapons and equipment. `damage/*`, including the
backgrounds, is shared by MFD and TARGET. A replacement dresses every native use of
that lookup name. This version has no per-consumer variant. Shared status light
replacements must keep green, yellow and red state bands distinguishable. A tool
cannot judge this visual rule; the author and reviewer must check it.

### Named artwork catalogue

Only these 98 public names are allowed. Names are case sensitive. There are no wildcards.
A name is at most 64 ASCII characters. The right column is the native lookup name.
Mission-map bitmaps are outside this catalogue because their data-selected images and
metres-per-pixel calibration must stay together, beyond this named HUD artwork contract.

| Public name | Native lookup name |
| --- | --- |
| `compass/tape` | `hud_compass` |
| `compass/frame` | `hud_compass_frame` |
| `speed/frame` | `hud_speed_frame` |
| `coolant/frame` | `hud_coolant_frame` |
| `jump-fuel/frame` | `hud_fuel_frame` |
| `heat/bar` | `hud_heat_bar` |
| `heat/meter` | `hud_heat_meter` |
| `heat/arrow` | `lab_toggler_green` |
| `reticle/on` | `ret_on` |
| `reticle/off` | `ret_off` |
| `reticle/over` | `ret_over` |
| `reticle/cant` | `ret_cant` |
| `zoom/off` | `hud_zoomoff` |
| `zoom/on` | `hud_zoomon` |
| `zoom/over` | `hud_zoomover` |
| `zoom/cant` | `hud_zoomcant` |
| `status/light/green` | `hud_light_green` |
| `status/light/yellow` | `hud_light_yellow` |
| `status/light/red` | `hud_light_red` |
| `weapons/select` | `hud_weapon_select` |
| `weapons/chain` | `hud_weapon_chain` |
| `damage/background/blue` | `dmg_bg_blue` |
| `damage/background/red` | `dmg_bg_red` |
| `damage/background/green` | `dmg_bg_grn` |
| `damage/head/blue` | `dmg_head_blue` |
| `damage/head/green` | `dmg_head_grn` |
| `damage/head/yellow` | `dmg_head_yel` |
| `damage/head/red` | `dmg_head_red` |
| `damage/head/black` | `dmg_head_blk` |
| `damage/ltorso/blue` | `dmg_ltorso_blue` |
| `damage/ltorso/green` | `dmg_ltorso_grn` |
| `damage/ltorso/yellow` | `dmg_ltorso_yel` |
| `damage/ltorso/red` | `dmg_ltorso_red` |
| `damage/ltorso/black` | `dmg_ltorso_blk` |
| `damage/rtorso/blue` | `dmg_rtorso_blue` |
| `damage/rtorso/green` | `dmg_rtorso_grn` |
| `damage/rtorso/yellow` | `dmg_rtorso_yel` |
| `damage/rtorso/red` | `dmg_rtorso_red` |
| `damage/rtorso/black` | `dmg_rtorso_blk` |
| `damage/ctorso/blue` | `dmg_ctorso_blue` |
| `damage/ctorso/green` | `dmg_ctorso_grn` |
| `damage/ctorso/yellow` | `dmg_ctorso_yel` |
| `damage/ctorso/red` | `dmg_ctorso_red` |
| `damage/ctorso/black` | `dmg_ctorso_blk` |
| `damage/larm/blue` | `dmg_larm_blue` |
| `damage/larm/green` | `dmg_larm_grn` |
| `damage/larm/yellow` | `dmg_larm_yel` |
| `damage/larm/red` | `dmg_larm_red` |
| `damage/larm/black` | `dmg_larm_blk` |
| `damage/rarm/blue` | `dmg_rarm_blue` |
| `damage/rarm/green` | `dmg_rarm_grn` |
| `damage/rarm/yellow` | `dmg_rarm_yel` |
| `damage/rarm/red` | `dmg_rarm_red` |
| `damage/rarm/black` | `dmg_rarm_blk` |
| `damage/lleg/blue` | `dmg_lleg_blue` |
| `damage/lleg/green` | `dmg_lleg_grn` |
| `damage/lleg/yellow` | `dmg_lleg_yel` |
| `damage/lleg/red` | `dmg_lleg_red` |
| `damage/lleg/black` | `dmg_lleg_blk` |
| `damage/rleg/blue` | `dmg_rleg_blue` |
| `damage/rleg/green` | `dmg_rleg_grn` |
| `damage/rleg/yellow` | `dmg_rleg_yel` |
| `damage/rleg/red` | `dmg_rleg_red` |
| `damage/rleg/black` | `dmg_rleg_blk` |
| `target/arrow/ally/left` | `hud_allyarrow_left` |
| `target/arrow/ally/right` | `hud_allyarrow_right` |
| `target/arrow/ally/up` | `hud_allyarrow_up` |
| `target/arrow/ally/down` | `hud_allyarrow_down` |
| `target/arrow/enemy/left` | `hud_enarrow_left` |
| `target/arrow/enemy/right` | `hud_enarrow_right` |
| `target/arrow/enemy/up` | `hud_enarrow_up` |
| `target/arrow/enemy/down` | `hud_enarrow_down` |
| `target/arrow/other/left` | `hud_othererrow_left` |
| `target/arrow/other/right` | `hud_othererrow_right` |
| `target/arrow/other/up` | `hud_othererrow_up` |
| `target/arrow/other/down` | `hud_othererrow_down` |
| `radar/blip/mech/ally` | `hud_mech_ally_sm` |
| `radar/blip/mech/enemy` | `hud_mech_enemy_sm` |
| `radar/blip/mech/other` | `hud_mech_other_sm` |
| `radar/blip/vehicle/ally` | `hud_veh_ally_sm` |
| `radar/blip/vehicle/enemy` | `hud_veh_enemy_sm` |
| `radar/blip/vehicle/other` | `hud_veh_other_sm` |
| `radar/blip/turret/ally` | `hud_turret_ally_sm` |
| `radar/blip/turret/enemy` | `hud_turret_enemy_sm` |
| `radar/blip/turret/other` | `hud_turret_other_sm` |
| `radar/blip/target/ally` | `hud_target_ally_sm` |
| `radar/blip/target/enemy` | `hud_target_enemy_sm` |
| `radar/blip/target/other` | `hud_target_other_sm` |
| `waypoint/icon` | `hud_waypoint_icon` |
| `waypoint/dock-icon` | `hud_mfbwaypoint_icon` |
| `waypoint/arrow/left` | `hud_navarrow_left` |
| `waypoint/arrow/right` | `hud_navarrow_right` |
| `waypoint/arrow/up` | `hud_navarrow_up` |
| `waypoint/arrow/down` | `hud_navarrow_down` |
| `waypoint/dock-arrow/left` | `hud_mfbarrow_left` |
| `waypoint/dock-arrow/right` | `hud_mfbarrow_right` |
| `waypoint/dock-arrow/up` | `hud_mfbarrow_up` |
| `waypoint/dock-arrow/down` | `hud_mfbarrow_down` |

### Named HUD layout (registry version 2)

Registry version 2 adds piece layout to named artwork. It follows
[hud-registry-v2.schema.json](schemas/hud-registry-v2.schema.json). The binding,
profile name, byte limit, JSON rules and file-table rules of the
[Named HUD registry](#named-hud-registry) are unchanged. Only these differ:

- `schema_version` is `2`. `profile` stays `modular-hud-v1`.
- `artwork` is optional. When present it has 1 to 98 records with exactly the
  version 1 meaning and checks.
- `pieces` is optional. When present it has 1 to 8 records, one per piece from the
  [piece catalogue](#hud-piece-catalogue).
- At least one of `artwork` and `pieces` is present.
- `elements` stays reserved and rejected, even when empty.

A version 2 reader keeps reading version 1 registries with their artwork-only
meaning. A version 1 reader rejects a version 2 registry with
`hud-registry-unsupported`, so the whole registry, artwork included, is left out on an
older release. A pack that uses `pieces` must therefore set `min_engine_version` to the
first release that reads version 2. That release number is not assigned here.

Each piece record has `name` and at least one of the layout fields below. Unknown
fields are `hud-registry-invalid`. So are a record with only `name`, a record with
`hide` and another layout field, a `scale` that is not a whole number of sixteenths,
and a registry with neither `artwork` nor `pieces`. JSON Schema cannot express these
four rules in the subset the pack check reads, so the typed checker must enforce them,
with the duplicate-name rules.

| Field | Value | Meaning |
| --- | --- | --- |
| `name` | A catalogue piece name | The piece the record lays out. |
| `hide` | `true` | Draw nothing for the piece. A record with `hide` has no other layout field. |
| `offset` | `[x, y]`, integers from -640 to 640 | Move the piece by this many native HUD pixels. |
| `anchor_x` | `left`, `center` or `right` | The screen edge the piece keeps its distance from on a wider screen. |
| `anchor_y` | `top` or `bottom` | The same, vertically. |
| `scale` | A number from 0.5 to 2, a whole number of sixteenths | Uniform size about the piece's pivot. |
| `tint` | `#rrggbb`, lowercase hex | Multiply the colour of everything the piece draws. `#ffffff` changes nothing. |

**Units and order.** Native HUD pixels are the units of `hud.zrd`. On a screen wider
or taller than 640x480 the native any-resolution layout shifts each position by its
anchor: by the extra width for `right`, half of it for `center`, by the extra height
for `bottom`, and not at all for `left` and `top` (`hud_anchor`). Every key a catalogue
piece reads has one native anchor, listed in the catalogue.

The runtime starts from the piece's effective native layout, including an enabled
mod's `hud.zrd`, as the 640x480 reference positions before any anchor shift. It then
applies, in this order: the scale about the pivot, the offset, and the anchor shift of
`anchor_x` and `anchor_y`. Omitted fields keep the native value: scale 1, no offset,
and the piece's native anchor. At exactly 640x480 every anchor gives the same place.

**What a transform covers.** Everything the piece draws moves, scales, tints and hides
together: its artwork, text, bars, boxes, lines and clips. Labels and bars that the
native code places relative to a frame stay where the native code puts them relative
to that frame. Text is drawn at the output density after scaling, not stretched.

**What a transform never changes.** Layout is presentation only. It is applied to the
piece's drawing after the native HUD has updated, and is never fed back into native
positions, layout relationships, hit tests, timers or any game state. A hidden piece
keeps updating: its timers run, its sounds play and its state changes exactly as when
it is drawn. Native draw order between pieces is unchanged. A pack cannot change
which data a piece shows, its colour states or when it appears; for example
`jump-fuel` still draws only for a mech with jump jets. Drawing that falls outside the
screen after a transform is clipped. The runtime does not reject an offset because it
moves a piece off screen; keeping the piece visible is the author's check.

**Tint and state colours.** Several pieces show state by colour, for example weapon
rows. A tint multiplies those colours too, so a strong tint can make two states look
alike. Keeping every state distinguishable is an author and reviewer check,
`hud-state-colors-indistinct`, like the status light rule. A tool cannot judge it.
Per-role colours are not part of this version.

**Combining packs.** Resolve each piece name separately, in the selected pack order
of [Combining named and legacy artwork](#combining-named-and-legacy-artwork). The first
selected, eligible, valid record for a piece wins the whole record; a later pack's
record for the same piece is `hud-piece-shadowed` and is not merged field by field. A
pack defines a piece at most once (`hud-piece-duplicate`). Standalone legacy inputs
have no pieces. Layout and artwork resolve independently: one pack's layout for
`heat` can apply to another pack's `heat/meter` artwork.

**Original mode** applies no layout. Selected valid records are inactive with
`hud-mode-original`, as for artwork.

**Release support.** A release transforms a piece only when every path that draws
the piece can be transformed, including damage static, power down and death. A
release that reads version 2 but cannot yet transform a catalogue piece ignores that
piece's winning record with `hud-piece-unsupported` and draws the piece natively. It
still uses the rest of the registry. The release's runtime descriptor names the
pieces it transforms; that descriptor field is defined by the task that first
implements layout.

### HUD piece catalogue

Only these piece names are usable in version 2. Names are case sensitive. The pivot is
the top-left corner of the named native layout position, which the native code reads
from the named `hud.zrd` block and key.

| Piece | Draws | Pivot (`hud.zrd` block and key) | Native anchor |
| --- | --- | --- | --- |
| `compass` | Heading tape and frame | `COMPASS`, `frame` | center, top |
| `speed` | Speed frame, throttle bar and speed text | `GAUGES`, `speed_frame` | right, top |
| `heat` | Heat bar, meter, forecast arrow and label | `GAUGES`, `heat_bar` | left, top |
| `coolant` | Coolant frame, bar and label | `GAUGES`, `coolant_frame` | left, top |
| `jump-fuel` | Jump fuel frame and bar | `GAUGES`, `fuel_frame` | right, top |
| `timer` | Mission time text | `TIMER`, `position` | right, top |
| `weapons` | Weapon rows, recycle, ammo, lights and group bracket | `WEAPONS`, `position` | right, top |
| `equipment` | Equipment names, lights and AMS ammo | `EQUIPMENT`, `position` | right, top |

These names are reserved for later versions and rejected now with `hud-piece-unknown`:
`radar`, `reticle`, `zoom`, `mfd`, `target`, `target-markers`, `objectives`,
`messages`, `waypoint-markers`, `command-panel` and `chat`. When a later version admits
them, it follows the owner's 2026-12-13 decisions in [hud-design.md](hud-design.md): the
reticle, zoom window and markers keep their native point and may only be sized, tinted
and hidden, and the radar transforms only as its complete drawing.

## 5. Feed format

Version 0, a draft. It is not needed for the first milestone, which installs from a
file.

### Today

A signed catalogue document: `schema_version`, `type`, `channel`, `sequence`, issue and
expiry times, and a list of packs. Each pack has `id`, `game_id`, `version`, a minimum
runtime version, the archive with its hash, and the manifest hashes of installed copies
it may replace (`tools/mw3-remaster-launcher/Core/AssetPackUpdateCatalog.cs`). There is
one feed, ours.

### Proposed

- **The same document for every feed.** A third party publishes a catalogue in this
  format at an address of their own, and a player adds that address in the launcher.
- **Each feed has its own signing key**, shown to the player as a short fingerprint when
  the feed is added and pinned from then on. A catalogue signed by a different key is
  refused, not offered as an update.
- **A feed can only update packs it first installed.** A third-party feed can never
  replace a pack from our feed or from another feed, whatever `id` it claims.
- **Third-party packs are labelled** with their feed's name wherever they are listed.
- **The safety of a pack never depends on its feed.** Every pack from every feed passes
  the same contract 1 check at install.

### Settled

- A `.mw3pack` file can be installed by hand with no feed behind it. It passes the same
  check, is labelled "no update source", and never auto-updates (owner, 2026-11-27).

### Open questions

- Whether we keep a list of known third-party feeds on the website.
- How a feed's key is replaced when its owner loses it.
