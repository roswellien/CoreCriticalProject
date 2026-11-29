# Content pack contracts

Five agreements that the runtime, the launcher, the mod tools and pack authors are all
built against. A part of the system may assume only what a contract says about another
part, never how that part happens to be written.

Background and the decisions these follow from: [README](README.md). How a contract
changes: [Changing a contract](workstreams.md#changing-a-contract).

| Contract | Version | Fixes | Relied on by |
| --- | --- | --- | --- |
| [1. Pack manifest](#1-pack-manifest) | 1.2 | The fields of `pack.json` | Everyone |
| [2. Installed layout](#2-installed-layout) | 1.1 | Where payloads sit on disk and how ticks are stored | Runtime, launcher |
| [3. Runtime content report](#3-runtime-content-report) | 1.2 | What the runtime says it found | Launcher, Mod Studio |
| [4. Visual binding rules](#4-visual-binding-rules) | 1.2 | How visuals find the thing they dress | Runtime, mod tools, pack authors |
| [5. Feed format](#5-feed-format) | 0 (draft) | The catalogue a launcher downloads | Launcher, pack publishers |

A version of 1.x means the contract is fixed enough to build against. It does not mean
everything is implemented. What is built today is the status in [README.md](README.md).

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
| `visual-target-invalid` | A visual's `target` does not follow the target grammar | error | Pack check |
| `visual-file-undeclared` | A visual names a file that is not in `files` | error | Pack check |
| `visual-needs-gameplay` | A visual says it needs the pack's gameplay payload and there is none | error | Pack check |
| `visual-kind-target-mismatch` | A visual's `kind` is not allowed for its target's kind | error | Pack check |
| `visual-role-missing` | A role the kind requires is absent from the visual's `files` | error | Pack check |
| `visual-role-unknown` | A role the kind's row in contract 4 does not list | error | Pack check |
| `visual-field-missing` | A `model` without `lod`, or a `skin` without `name` | error | Pack check |
| `visual-duplicate-binding` | Two bindings in one pack share a target, kind and `lod` (models), or a target and `name` (skins) | error | Pack check |
| `visual-target-unknown` | Nothing enabled provides the visual's target | error | Runtime |
| `pack-id-clash` | A pack's `id` is also a folder in the player's `mods\` | error | Runtime |
| `pack-dependency-missing` | A pack this one depends on is absent, off or too old | error | Runtime |
| `pack-visuals-unknown` | `visuals.txt` lists a pack that is not installed | warning | Runtime |
| `pack-visuals-line-invalid` | A line of `visuals.txt` that is not blank or a comment is not `pack=<pack id>`, or the file cannot be read | warning | Runtime |
| `visual-skeleton-mismatch` | An HD model refers to a part that is missing from the base model, or is there more than once | warning | Runtime |

A new pack check rule gets a new code here, a broken example pack named for it, and a
line in the examples' `expected.json`. A new runtime rule gets its code here only.
"Pack check" codes are all errors. The runtime adds its existing mod warnings under codes
starting `mod-`.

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

### Settled questions

- Multiplayer takes a new gameplay pack by default, as the owner decided. The launcher
  tells the player at install that others need the same pack to join, and the runtime's
  existing lobby check says what differs.
- A state file was chosen over command-line arguments by the owner on 2026-11-28, so
  that the list lives in one place beside the packs, reads the same however the game is
  started with that pack library, and can later be written from the in-game MODS screen.

## 3. Runtime content report

One command prints one JSON document and exits:

```text
mw3 --content-report --install <game folder> --write-dir <folder> --pack-library <folder>
```

It mounts nothing and starts no game. The document's form is
[schemas/content-report-v1.schema.json](schemas/content-report-v1.schema.json), and
[an example](../../tests/fixtures/packs/example-content-report.json) sits with the
example packs.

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

A problem has a `code` from [Problem codes](#problem-codes), a `severity` (`error`: the
item or source is left out with nothing in its place; `warning`: nothing usable is left
out: the item or source is used, a base model or texture is used in its place, or a
state file or a line in it is skipped), a plain-sentence `message`, and where they
apply a `file` and a `line`.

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
- **Versioning.** A reader refuses a `report_version` whose first number it does not
  know. Within a known first number an unknown field is an error, so a field is added
  only together with a rise in the second number.
- **No absolute paths of the player's machine** in `message` or `file`. `location` is
  the one place a path appears.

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

## 4. Visual binding rules

The evidence for how binding works today is in the README, under
[Can an HD model attach to a mech a mod added?](README.md#can-an-hd-model-attach-to-a-mech-a-mod-added)

### Targets

Every visual names what it dresses as `<target kind>:<name>`.

| Target | Names | Example |
| --- | --- | --- |
| `mech-model:<model>` | A mech's base model: what a `mech=` line gives as `model=`, or a stock mech's name | `mech-model:thor` |
| `world:<folder>` | A world folder, the game's or a `world=` line's | `world:c1` |
| `mission:<world>/<n>` | One mission of a world, as a campaign's `mission=` line names it | `mission:c1/2` |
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
  keep their present inner format; giving each typed fields is later work in workstream C.

The pack check enforces the target grammar and this whole table, so a pack author finds
a malformed binding at build time, not in the game: a kind used with a target kind the
table does not allow is `visual-kind-target-mismatch`; a required role absent from the
visual's `files` is `visual-role-missing`; a role the table does not list for that kind
is `visual-role-unknown`; a `model` without `lod` or a `skin` without `name` is
`visual-field-missing`; and two bindings in one pack for the same target, kind and `lod`
(models) or the same target and `name` (skins) are `visual-duplicate-binding`.

### Rules

- **Skins and models are keyed by model name everywhere.** The Mech Lab's skin list and
  the renderer use the same key. Two mechs that share a base model share its HD model and
  its skins. The condition that a mech must have exactly eight original skins is removed.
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
  target and `name`; for the other kinds the same target and kind. The order in
  `visuals.txt` decides, the first binding that is itself used wins, and the report
  names both.
- **Within one pack, one binding per key.** A pack holds at most one model per target
  and `lod`, and at most one skin per target and `name`; the pack check reports a repeat
  as `visual-duplicate-binding`.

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
