# Content pack contracts

Five agreements that the runtime, the launcher, the mod tools and pack authors are all
built against. A part of the system may assume only what a contract says about another
part, never how that part happens to be written.

Background and the decisions these follow from: [README](README.md). How a contract
changes: [Changing a contract](workstreams.md#changing-a-contract).

| Contract | Version | Fixes | Relied on by |
| --- | --- | --- | --- |
| [1. Pack manifest](#1-pack-manifest) | 1.2 | The fields of `pack.json` | Everyone |
| [2. Installed layout](#2-installed-layout) | 1.0 | Paths and ticks | Runtime, launcher |
| [3. Runtime content report](#3-runtime-content-report) | 1.2 | Inventory | Launcher, Mod Studio |
| [4. Visual binding rules](#4-visual-binding-rules) | 1.2 | Visual keys | Runtime, tools, authors |
| [5. Feed format](#5-feed-format) | 0 (draft) | Feed catalogue | Launcher, publishers |

A version of 1.x means the contract is fixed enough to build against. It does not mean
everything is implemented. On 2026-11-28 the pack check covers the base manifest and
contract 4's kind table. The launcher installs and uninstalls schema 3 packs from a file.
The runtime reads gameplay payloads and visual declarations from the pack library. Its
content report emits version 1.0 and checks visual target availability.

Named HUD artwork is a contract only. The runtime, launcher and pack checker do not
implement its profile dispatch, registry checks, resolution or report fields. The example
tests validate the new binding subschema and registry schema directly. They do not make
the checker inspect registries or load images. Both report readers check only the first
version number and validate against the shared report schema. Built with this branch's
schema, they accept report 1.2 but ignore `hud`, `binding`, `ui_profile` and `ui_kind` in
their displayed details.
An older shipped reader with the old schema rejects those unknown fields, but accepts
1.2 when it contains no unknown fields. Neither reader enforces the minor-version rule
in contract 3 yet. HUD plan task 7 must update the launcher reader; task 8's authoring
work must update the Mod Tools reader before either advertises report 1.2 support.
No live native behavior changes here.

**Shared material**

- Schema files: [schemas/](schemas/).
- Example packs, one valid of each shape and one broken per rule:
  [tests/fixtures/packs/](../../tests/fixtures/packs/README.md).
- The check: `python tools/check.py --only pack-contracts`. To check one pack folder:
  `python tools/packs/check_pack.py <folder>`.

## Problem codes

Every rule below has a code. The pack checker, the runtime's content report and the
launcher use the same codes, so a pack author sees the same word everywhere.

| Code | Rule broken | Found by |
| --- | --- | --- |
| `manifest-invalid` | Missing, unreadable, repeated keys or malformed fields | Pack check |
| `manifest-unknown-field` | `pack.json` has a field the schema does not name | Pack check |
| `file-undeclared` | A file in the pack is not in `files` | Pack check |
| `file-missing` | An entry in `files` is not in the pack | Pack check |
| `file-hash-mismatch` | A file's size or SHA-256 differs from its entry | Pack check |
| `path-unsafe` | A path could leave the pack folder or is not portable | Pack check |
| `payload-executable` | The pack holds a program, script or library | Pack check |
| `gameplay-root-invalid` | `gameplay.root` has no `mod.txt` listed in `files` | Pack check |
| `visual-target-invalid` | A visual's `target` does not follow the target grammar | Pack check |
| `visual-file-undeclared` | A visual names a file that is not in `files` | Pack check |
| `visual-needs-gameplay` | Required gameplay payload is absent | Pack check |
| `visual-kind-target-mismatch` | Kind is not allowed for this target | Pack check |
| `visual-role-missing` | A required file role is absent | Pack check |
| `visual-role-unknown` | A role the kind's row in contract 4 does not list | Pack check |
| `visual-field-missing` | A `model` without `lod`, or a `skin` without `name` | Pack check |
| `visual-duplicate-binding` | A binding key repeats; see contract 4 | Pack check; HUD later |
| `visual-target-unknown` | Nothing enabled provides the visual's target | Runtime |
| `pack-id-clash` | A pack's `id` is also a folder in the player's `mods\` | Runtime |
| `pack-dependency-missing` | A pack this one depends on is absent, off or too old | Runtime |
| `hud-binding-invalid` | A typed HUD binding fails its closed binding schema | Typed check, later |
| `hud-profile-unsupported` | Unsupported HUD profile | Typed check, later |
| `hud-registry-unsupported` | Unsupported registry version or profile | Typed check, later |
| `hud-registry-invalid` | Bad JSON, fields, types or record count | Typed check, later |
| `hud-name-unknown` | An artwork name is outside the catalogue | Typed check, later |
| `hud-artwork-duplicate` | A pack defines one artwork name more than once | Typed check, later |
| `hud-resource-invalid` | Bad image path, file entry, link, format or decode | Typed check, later |
| `hud-limit-exceeded` | Registry or decoded image bytes exceed a limit | Typed check, later |
| `hud-shadowed` | An earlier valid named record wins this name | Resolver, later |
| `hud-redundant` | A named record wins a legacy match in the same pack | Draw lookup, later |
| `hud-slot-unavailable` | Native image is absent; draw nothing | Draw lookup, later |
| `hud-mode-original` | Selected HUD records are inactive in original mode | Resolver, later |
| `hud-state-bands-indistinct` | Shared status light artwork obscures state bands | Author review |

A new rule gets a new code here, a broken example pack named for it, and a line in the
examples' `expected.json`, except for the typed HUD codes and typed duplicate-binding
case deferred at the shared C# test boundary in the
[fixture README](../../tests/fixtures/packs/README.md). "Pack check" codes are all errors.
The runtime adds its existing mod warnings under codes starting `mod-`.

"Typed check, later" means task 3's checker and the later runtime loader, not today's
pack check. The four resolver/draw codes are warnings and leave the record available;
they explain why it did not draw. The other HUD codes are errors. Every install-time
error rejects the pack. At runtime, a manifest error,
including an invalid or unsupported typed binding, excludes the whole pack. Repeating
the typed HUD profile is `visual-duplicate-binding` and excludes the whole pack, not
just either binding. A bad registry or repeated artwork name excludes that registry's
binding. A bad image or unknown artwork name excludes its record. File table failures
use contract 1's existing codes and exclude the pack. Manual review finds
`hud-state-bands-indistinct`; a tool cannot judge whether state bands look distinct.
Check profile support before the rest of the binding schema, then registry version and
profile before registry shape and names. This gives unsupported versions their own code.
The shared fixture limit and missing broken HUD cases are explained in the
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
  `min_version`, optional `optional`), `conflicts`.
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

Schema 2's `native_payload` is not part of schema 3. Its registries become `visuals`
bindings.

### Typed HUD binding

No production validator enforces these typed-profile rules yet; the base schema still
accepts these bindings as legacy. The following are contract requirements, including
contract 4's HUD rules. The example tests check schema fragments, not profile dispatch.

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

### Settled questions

- `mod.txt` stays the authored file for gameplay. The runtime, its reference and its
  editor already read and write it, and a second form would have to be kept in step.
- A visual that dresses something its own pack adds sets `needs_gameplay: true`. The
  runtime then uses it only where the pack's gameplay payload is ticked.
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
- **Uninstall** removes the pack's folder and its line from every `mods.txt`. Saves are
  left alone; the runtime already names a missing mech or weapon.

### Settled questions

- Multiplayer takes a new gameplay pack by default, as the owner decided. The launcher
  tells the player at install that others need the same pack to join, and the runtime's
  existing lobby check says what differs.

## 3. Runtime content report

One command prints one JSON document and exits:

```text
mw3 --content-report --install <game folder> --write-dir <folder> --pack-library <folder>
```

It mounts nothing and starts no game. The document's form is
[schemas/content-report-v1.schema.json](schemas/content-report-v1.schema.json), and
[an example](../../tests/fixtures/packs/example-content-report.json) sits with the
example packs, with
[a version 1.2 example](../../tests/fixtures/packs/example-content-report-hud.json) that
carries the `hud` object.

Report 1.2 adds the optional `hud` object and binding details below. Report 1.0 remains
valid without them. The written contract's earlier version 1.1 clarified campaign names;
it did not define a report 1.1 document form. Today's runtime emits report 1.0, not these
HUD fields. Reader behavior and the remaining reader work are stated in the status above.

### What it holds

- `report_version`, `game_id`, `runtime_version`.
- `sources`: every pack in the library and every mod in the player's `mods\`. Each has:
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

For report 1.2, every UI binding has a distinct item name `game:mw3/ui/<index>`.
`index` is its zero-based position in the manifest's `visuals` array, from 0 to 511.
The name is at most 15 characters. This also distinguishes repeated legacy bindings.
Report 1.0 keeps its old `game:mw3/ui` names. Do not truncate a registry path to make
a name. Other kinds keep their existing names.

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
only on `adds.visuals` items and must use the same index form. `used` still means
available, not selected or drawn. A shadowed or inactive record can be available.

### HUD selection and winners

`hud` has `resolution` and `artwork`. Optional `context` has `mode` (`original` or
`core-critical`), `pack_order` (at most 512 unique pack ids, first wins), `entry` and `game_mode`
(`single` or `network`). Context must match the launch selection. It does not mount
content, change ticks or run game updates. Without context, `resolution` is
`unavailable`. With original mode it is `original`. With pack mode it is `pending-draw`
in the command's report. Only live status can call it `resolved` after draw lookup.

Report and launch must receive the same context and effective legacy input list.
HUD selection is separate from gameplay ticks and changes at the next mission start.
A visual-only HUD pack requires the pack library too. Argument and settings plumbing
belongs to the later report/launch tasks, not to the installed layout contract.
Optional `context.legacy_inputs` lists the effective standalone legacy inputs in order,
each with `location`, at most 64. Omission means none. These are not pack-library
sources. The runtime has no such cap on its inputs today; the report task must say what
is reported when there are more.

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

If `needs_gameplay: true` and this pack's gameplay is not ticked for `context.entry`,
`selected` must be false. A valid candidate then has `reason: not-selected`, even if its
pack is in `pack_order`. It cannot win or charge image bytes. A shared image can still
be charged through a different eligible binding. `used` retains availability meaning.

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
item or source is left out; `warning`: it is used), a plain-sentence `message`, and where
they apply a `file` and a `line`.

### Rules

- **The launcher and Mod Studio show this report.** Neither works out for itself what a
  pack contains or whether the game will accept it.
- **A broken pack never stops the game.** It is left out and named.
- **Stable order.** `sources` are sorted by `origin`, then `id`; items by `name`. The
  same files give the same document.
- **Versioning.** A reader must reject an unknown first number. Within a known first
  number it must reject a second number higher than the highest report document version
  it implements, even when no new field is present. This limit must be explicit in the
  reader, independent of the shared schema file. It must accept older defined forms
  that pass validation. An unknown field remains an error in any accepted version.
  New fields require a rise in the second number and matching semantic reader support;
  merely updating the shared schema does not establish that support.
- **No absolute paths of the player's machine** in `message`. `location` is the one
  place a path appears.

### Settled questions

- This command checks manifests, file tables, names and targets. For the file table it
  checks that each listed file is present with the stated size, and that no file is
  unlisted. It does not hash files or read them to verify the file table: hashes are
  verified at install ([contract 2](#2-installed-layout)), and hashing a pack of
  several gigabytes would make the report too slow to show each time the launcher
  asks. The file table check therefore does not find a change of content that keeps
  the file's size. The command does read `mod.txt` and campaign files, to list what a
  source adds, and may find problems in them, but does not verify their hashes. It does not decode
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
| `model` | `mech-model` | `mesh`, `textures`; optional `normals`, `materials` |
| `skin` | `mech-model` | `textures`; optional `normals` |
| `environment` | `world`, `mission` | `registry` |
| `ui`, `music`, `cinematic` | `game` | `registry` |

- A `model` has a `lod`: 0 is the close version and 1 the distant one. A target may have
  one of each.
- A `skin` has a `name`, shown in the Mech Lab.
- `registry` is the existing registry file for that kind of payload. Those four kinds
  keep their present inner format unless a binding selects the typed HUD profile below.

The pack check enforces the target grammar and this whole table, so a pack author finds
a malformed binding at build time, not in the game: a kind used with a target kind the
table does not allow is `visual-kind-target-mismatch`; a required role absent from the
visual's `files` is `visual-role-missing`; a role the table does not list for that kind
is `visual-role-unknown`; a `model` without `lod` or a `skin` without `name` is
`visual-field-missing`; and two bindings in one pack for the same target, kind and `lod`
(models) or the same target and `name` (skins) are `visual-duplicate-binding`.

One pack may hold several `ui` bindings, including a legacy menu registry and a named
HUD registry. It may hold at most one binding with `hud_profile: modular-hud-v1`.
Repeating that profile is `visual-duplicate-binding`, regardless of the registry paths.
Legacy untyped UI bindings retain their existing meaning and multiplicity. Their
registries need no migration. This new duplicate rule does not reject an old pack.

### Rules

- **Skins and models are keyed by model name everywhere.** The Mech Lab's skin list and
  the renderer use the same key. Two mechs that share a base model share its HD model and
  its skins. The condition that a mech must have exactly eight original skins is removed.
- **A mech that wants its own look has its own base model.** A variant that only changes
  numbers borrows a stock model and is drawn as that stock mech.
- **The HD model follows the base model's skeleton.** Each part name the HD model refers
  to exists exactly once in the base model. The pack tool checks this at build time. The
  runtime checks again and, on a mismatch, draws the base model and reports a warning.
- **No behaviour is keyed on a chassis name in code.** What one model needs is a named
  entry in its binding's `options`: `headlights` for the sockets the model's lights
  attach to, and `guard_fit` for the correction the Orion's model needs today.
  Workstream C defines each option's fields when it moves it out of code.
- **Weapon mounts are gameplay, not visuals.** Where a mech's weapons sit comes from its
  definition (`dfn_<mech>.zrd`) in the gameplay payload, as it does for stock mechs.
- **One pack may dress another pack's content.** It declares a dependency on that pack.
  Without it, or with that pack off, the visual is left out with
  `pack-dependency-missing` or `visual-target-unknown`.
- **Two packs that give the same model and `lod`:** the launcher's pack order decides,
  first wins, and the report names both.
- **Within one pack, one binding per key.** A pack holds at most one model per target
  and `lod`, and at most one skin per target and `name`; the pack check reports a repeat
  as `visual-duplicate-binding`.

### Named HUD registry

The registry follows [hud-artwork-v1.schema.json](schemas/hud-artwork-v1.schema.json).
It is UTF-8 JSON, at most 1,048,576 bytes. Its only fields are `schema_version: 1`,
`profile: modular-hud-v1` and `artwork`. `artwork` is an array of 1 to 98 records.
Each record has exactly `name` and `image`, both strings. `name` is from the catalogue
below. `image` is a pack-root path ending in lowercase `.rgba`, at most 240 characters.
There are only 98 distinct names in this version. A name must occur at most once per
pack, even if records point to different images. Array order does not set priority.

Reject repeated JSON keys and non-JSON numbers, as for the manifest. Unknown fields
are errors at every level. `pieces` and `elements` are reserved and rejected, even
when empty. They are not usable features. Duplicate names, registry byte limits and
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

Resolve each artwork name separately. After the standalone input prefix below, the first
valid pack-library record in selected pack order wins. Validate before claiming a name;
invalid records fall through to the next pack, then native artwork. Reuse the existing
legacy `prepared-ui-v1` registry meaning,
MW3H-v1 bytes and repeated `--cc-hud-artwork` inputs. Old hash packs remain valid.

For each native draw, first try standalone legacy inputs in effective order. Repeated
`--cc-hud-artwork` inputs keep command-line occurrence order and first identity wins.
When such arguments are present they replace saved `cc_hud_artwork` inputs; otherwise
saved inputs keep configuration-file order. These legacy matches outrank all
pack-library matches. Today only that standalone legacy path exists; pack-library HUD
resolution is later work. Do not reorder or deduplicate the standalone input list.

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
