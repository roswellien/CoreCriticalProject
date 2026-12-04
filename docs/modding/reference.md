# Pack reference and asset rules

Use schema 3 for the current mod-engine route. Older schema 2 additional-chassis
projects are a separate developer path; their registry and ID rules do not apply
to the working example. Do not combine their manifest fields.

## Identities and versions

| Identity | Example | Keep stable because |
| --- | --- | --- |
| Pack ID | `community-thor-b` | Installation directory, dependencies and entry ticks use it. |
| Mech name | `community_thor_b` | Definition filename, roster and saved configurations use it. |
| Base-model name | `thor` | Model lookup, HD bindings and pack skin lists use it. |
| Named skin | None in this example | Model plus exact authored skin name identifies an added HD paint. |

Pack IDs are lowercase letters/digits, `_` or `-`, starting with a letter/digit,
at most 40 characters. Schema 3 does not allow dots in pack IDs. Mech names allow
letters/digits, `_` and `-`, up to 40 characters. For a model that will be a visual
target, use lowercase letters/digits, `_` and `-`, starting with a letter/digit,
at most 32 characters. Avoid stock and other authors' names.

Pack versions have three numeric groups of one to five digits, such as `1.0.0`.
Preview suffixes used by older pack examples are not valid schema 3 versions.
Update the version while retaining the IDs; renaming an ID creates different
content rather than upgrading the existing identity.

## Manifest fields relevant to mechs

| Field | Purpose |
| --- | --- |
| `schema_version`, `game_id` | `3` and `mw3`. |
| `id`, `name`, `version` | Stable pack ID, launcher display name and version; name is 1–80 characters. |
| `author`, `description`, `category`, `homepage` | Optional display text; limits 80, 2000, 40 and 240 characters. Homepage must start with `https://`. |
| `min_engine_version` | Optional three-number engine requirement; it does not add missing engine features. |
| `gameplay.root` | Relative mod folder containing `mod.txt`, `mod` in the example. |
| `provides` | Builder-generated display summary. It never activates a mech. |
| `files` | Builder-generated integrity table: every payload path, SHA-256 and byte count; optional `format`. Does not list `pack.json` itself. |
| `dependencies` | Required pack `id`, optional `min_version` and optional `optional` flag; up to 32 entries. |
| `conflicts` | Pack IDs that cannot be used together; up to 32. |
| `visuals` | Optional prepared visual bindings, up to 512. Omit when there are none. |

The working pack has just two entries in `files`: `mod/mod.txt` and
`mod/zbd/dfn_community_thor_b.zrd`. The builder writes `provides.mechs` with
`community_thor_b`. Never hand-copy an old file table after changing a payload.

## Visual fields and selection

This is a field reference, not an additional runnable model example. There is no
HD payload in the verified build.

| Field | Model binding | Skin binding |
| --- | --- | --- |
| `target` | `mech-model:<base-model>` | The same base-model key. |
| `kind` | `model` | `skin` |
| `lod` | Required: 0 or 1. | Optional: 0 or 1; absent serves both. |
| `name` | Not needed. | Required, 1–64 characters. Keep exact spelling stable. |
| `files` | Required roles `mesh`, `textures`; optional `normals`, `materials`. | Required `textures`; optional `normals`. |
| `needs_gameplay` | True when the target comes from this pack's own gameplay. | Same rule. |
| `options` | Format-specific options, not arbitrary engine behavior. | Do not assume model options apply to skins. |

Each role's value is a safe pack-relative path listed in the top-level file table.
Paths use `/`, not `\`, with no absolute paths, `..`, links or case collisions.
The pack is a ZIP with `pack.json` at its root and the extension `.mw3pack`.
It must contain data only: no executables, libraries or scripts.

Installed gameplay uses the profile's `campaigns/<entry>/mods.txt` ticks; visual
selection uses the library's `visuals.txt` order. The runtime's content report
explains available sources and bindings. With a visual order present it can
report winners, but it still does not decode or prove a model draw.

## Licensing, donors and distribution

Use artwork you made or have permission to redistribute. Record the author,
source, exact asset/version, licence, required notices and modifications for
each model, texture and tool. The project's MIT licence covers its own work,
not original game assets or third-party donor artwork. Owning a game or finding
a downloadable model does not grant redistribution rights.

This project's distribution rules keep original game files and derived assets
out of Git, CI and public packs. The private playtest's limited development
permission is not permission for public mod distribution. The example's
generated definition is derived from your game and remains local; the guide
publishes only instructions and authored text, not that file or a built archive.
The example is therefore a local build exercise, not a public download template
with donor data included.

Keep original installs read-only. Store extracted/converted assets, generated
definitions, built packs and evidence in a separate local workspace. Share only
material whose rights and project distribution rules allow it. For a public
workflow that needs stock data, derive it on the player's machine rather than
shipping copied archives. Public distribution of arbitrary patches or donor
assets needs its own rights review; successful conversion or a clean checksum
does not establish permission.
