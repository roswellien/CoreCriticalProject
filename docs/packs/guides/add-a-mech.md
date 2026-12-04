# Make a pack that adds a mech

For the public-facing walkthrough, verified local build, model/skin requirements
and current authoring-tool limits, start with the
[modder guide](../../modding/index.md). This page retains the small contract
fixture example; its `gameplay-only` fixture does not include a playable definition.

This guide walks through making a content pack that adds a mech variant to MechWarrior 3,
from an empty folder to a `.mw3pack` file you can check and install in the launcher.

Every file in this guide matches the shared example pack in
[`tests/fixtures/packs/valid/gameplay-only`](../../../tests/fixtures/packs/valid/gameplay-only).
You can create the folder step by step below, or run the build and check commands directly
on `tests/fixtures/packs/valid/gameplay-only`.

## 1. Set up the folder

Create a folder for your pack and a `mod` subfolder inside it:

```text
gameplay-only/
  pack.json
  mod/
    about_this_mod.txt
    mod.txt
```

- `pack.json` sits at the root of the pack and tells the launcher and the game what the
  pack is.
- `mod/` is the gameplay folder (`gameplay.root` in `pack.json`). It holds an ordinary
  MW3-RE mod with a `mod.txt` file and any game data files the mod adds.

## 2. Write `mod/mod.txt`

Create `mod/mod.txt` with these lines:

```text
name=Example Thor B
version=1.0
author=Core Critical examples
for=mw3 1.2
description=An example mech row that borrows the Thor's models.
mech=example_thor_b tech=clan mass=70 class=heavy model=thor title=Example Thor B
```

What each line does (full reference in
[`runtime/mw3-re/docs/modding.md`](../../../runtime/mw3-re/docs/modding.md)):

- `name=` is required and gives the mod its display name.
- `version=`, `author=` and `description=` describe the mod.
- `for=mw3 1.2` marks the mod for MechWarrior 3 (`mw3` must be the first word when `for=`
  is given).
- `mech=` adds one new mech row after the game's 19 stock mechs:
  - `example_thor_b` is the mech's internal name (letters, digits, `_` and `-`, up to 40
    characters). It must not match an existing stock mech or an earlier mod's mech.
  - `tech=clan` sets the technology base (`clan`, `sphere` or `any`).
  - `mass=70` sets the maximum tonnage, from `10` to `100` in steps of `5`.
  - `class=heavy` sets the roster weight class (`light`, `medium`, `heavy` or `assault`).
  - `model=thor` borrows the stock Thor's 3D models (`mech_thor.flt`), walking motions,
    step sounds and voice. When HD visuals are on, the game draws this mech with the
    Thor's HD model automatically.
  - `title=Example Thor B` is the name shown to the player (everything after `title=` to
    the end of the line).

Next, create `mod/about_this_mod.txt` so your folder matches the example pack file for
file:

```text
This example is valid as a pack. To play it, the mech's definition
(zbd/dfn_example_thor_b.zrd) must be made from your own copy of the game,
as `mw3 --make-starter mech` does. No game file is included here.
```

### Adding the mech definition file for in-game play

The pack above is a complete, valid pack that passes the pack checker. To drive the mech in
a mission, the runtime also needs the mech's definition file at
`mod/zbd/dfn_example_thor_b.zrd` (armour, internal structure, weapon mounts and loadouts).
No game file is included in this repository; generate a starter definition from your own
MechWarrior 3 installation with `mw3 --make-starter mech` (see
[`starter-mods/mech.md`](../../../runtime/mw3-re/docs/starter-mods/mech.md)), copy the
generated `zbd/dfn_thor_b.zrd` to `mod/zbd/dfn_example_thor_b.zrd`, and edit its values in
any text editor.

- `mw3` here is the MW3-RE program the launcher installs. Give it your own game folder
  and a settings folder, replacing the example paths:

  ```powershell
  & "C:\path\to\mw3.exe" --make-starter mech `
    --install "C:\path\to\MechWarrior 3" `
    --write-dir "C:\path\to\settings"
  ```

  It writes the starter to `settings\mods\starter_mech\zbd\dfn_thor_b.zrd`. If a
  `starter_mech` folder is already there it refuses to overwrite it: use the definition
  already in it, or rename the folder and run the command again.
- Add the file before you build the pack. If you add it later, build the pack again and
  install the new archive in the launcher: the pack's file table must list every file,
  so an archive built before the file was added does not hold it.

## 3. Write `pack.json`

Create `pack.json` at the top of your folder:

```json
{
  "schema_version": 3,
  "game_id": "mw3",
  "id": "example-gameplay",
  "name": "Example: gameplay only",
  "version": "1.0.0",
  "author": "Core Critical examples",
  "description": "A mech row and nothing visual.",
  "gameplay": {
    "root": "mod"
  }
}
```

What each field means (checked against
[`docs/packs/schemas/pack-manifest-v3.schema.json`](../schemas/pack-manifest-v3.schema.json)):

- `schema_version`: always `3`.
- `game_id`: always `"mw3"`.
- `id`: the pack's unique ID (`"example-gameplay"`). Use only lowercase letters, digits,
  `_` and `-`, at most 40 characters, starting with a letter or digit. Once installed, this
  is also the pack's folder name and its name in tick files (`mod=example-gameplay`).
- `name`: the title shown in the launcher (`1` to `80` characters).
- `version`: three groups of one to five digits separated by dots, such as `"1.0.0"`.
- `author`, `description` and `category`: optional text shown in the launcher. `homepage`,
  which must start with `https://`, is also optional. They may be at most 80, 2,000, 40
  and 240 characters long.
- `gameplay.root`: the relative path inside the pack to the folder that holds `mod.txt`
  (`"mod"`). Use forward slashes (`/`), never backslashes (`\`).

You do not need to write `provides` or `files` by hand before running `pack_builder.py`.
The builder reads `mod/mod.txt`, hashes every file in the pack, and writes both sections
into the archive's `pack.json`. For this example it writes:

```json
{
  "schema_version": 3,
  "game_id": "mw3",
  "id": "example-gameplay",
  "name": "Example: gameplay only",
  "version": "1.0.0",
  "author": "Core Critical examples",
  "description": "A mech row and nothing visual.",
  "gameplay": {
    "root": "mod"
  },
  "provides": {
    "mechs": [
      "example_thor_b"
    ]
  },
  "files": {
    "mod/about_this_mod.txt": {
      "sha256": "72bb421d67dae8d2fccb72fcea0dac53119fdd588f22862a32f893b889c020cf",
      "bytes": 207
    },
    "mod/mod.txt": {
      "sha256": "2a4480d7350fc46d7e9297615824c38d00ffbb6d95533ffe7731a75831c80501",
      "bytes": 220
    }
  }
}
```

The example pack in the repository holds the same fields. A pack folder that already has
`files` and `provides`, like that one, builds the same way.

## 4. Build the `.mw3pack` file

From the repository root, run `pack_builder.py` with your source folder (and an optional
output folder; omit it to write into the current folder):

```powershell
python games/mw3/mod-tools/pack_builder.py tests/fixtures/packs/valid/gameplay-only
```

The builder leaves your source folder untouched, assembles the pack in a temporary folder,
fills in `provides` and `files`, runs the contract 1 check, and writes
`<id>-<version>.mw3pack` into the output folder. You should see:

```text
wrote example-gameplay-1.0.0.mw3pack (sha256 <64 characters>)
```

When you pass an output folder, the line shows the file's path in that folder.

Notes on building:

- You can pass an output folder as a second argument, such as `local`:
  `python games/mw3/mod-tools/pack_builder.py <source folder> [output folder]`.
- The output folder must not be the source folder or inside it.
- The builder never overwrites an existing `.mw3pack` file. If the file is already there,
  it prints `output already exists: <path>` and exits with code `1`; delete or move the old
  archive before rebuilding.
- If the pack breaks a contract 1 rule, the builder prints each problem with its code, ends
  with `no archive written`, and writes no file.

## 5. Check the pack

Use `pack_checker.py` to check either your built `.mw3pack` file or an unpacked pack folder
whose `pack.json` already has its `files` table.

### Without `--runtime`

Run the contract 1 and contract 4 check on the pack alone:

```powershell
python games/mw3/mod-tools/pack_checker.py example-gameplay-1.0.0.mw3pack
```

You should see:

```text
the pack passes the contract 1 check
no --runtime was given: the game was not asked about this pack
```

### With `--runtime`

To ask the `mw3` executable what the game itself finds in the pack, pass `--runtime` and
`--install` together:

```powershell
python games/mw3/mod-tools/pack_checker.py example-gameplay-1.0.0.mw3pack `
  --runtime <mw3 executable> --install <game folder>
```

You should see:

```text
the pack passes the contract 1 check
pack example-gameplay (Example: gameplay only), version 1.0.0
  the game uses this pack, ticked for no entry
  adds mechs:
    example_thor_b (Example Thor B)
0 errors, 0 warnings
```

- `the game uses this pack, ticked for no entry` means the game accepted what the pack
  declares. It does not prove the mech's definition or models will load, or that the
  mech can be played: the report does not open those files. It shows `no entry` here
  because `pack_checker.py` uses a fresh temporary settings folder where nothing has been
  ticked yet.
- `adds mechs:` lists `example_thor_b (Example Thor B)`, read from `mod/mod.txt` by the
  runtime.
- `0 errors, 0 warnings` means the check succeeded with exit code `0`.

## 6. Install the `.mw3pack` in the launcher

1. Close the game if it is running.
2. In the Core Critical launcher, open the **MODS & PACKS** tab and make sure
   **MechWarrior 3** is selected under **Game library**.
3. Click **+ Install New Pack...** and choose `example-gameplay-1.0.0.mw3pack` (or drag the
   `.mw3pack` file onto the launcher window).
4. Because the pack has a `gameplay` section, the launcher shows an information box titled
   **Gameplay pack installed**:
   `Other players need the same gameplay pack to join a multiplayer game.`
5. Click **OK**. The launcher then shows **Assets installed**:
   `Installed 1 of 1 asset pack(s).`
6. The pack is installed into `<pack library>/example-gameplay/` and appears in the
   **MODS & PACKS** list as **Example: gameplay only** (`v1.0.0`), labelled
   `no update source`.

## 7. Where the mech is ticked and where it appears

### Where it is ticked by default

When you install a new pack with a `gameplay` section, the launcher adds
`mod=example-gameplay` at the end of `<write dir>\campaigns\<entry>\mods.txt` for:

- **Instant Action** (`ia`)
- **Multiplayer** (`mp`)
- Every custom campaign entry present

It is **never** ticked by default for the game's own campaign (**MechWarrior 3**, `mw3`).
Starting the original campaign or Training from the main menu plays without gameplay
mods. To use ticks for **MechWarrior 3**, enter that campaign through **MODS**.

You can change where the pack is ticked from either side; both edit the same `mods.txt`
files:

- **In the launcher:** on the pack's row in **MODS & PACKS**, click
  **Gameplay entries...** while the game is closed, and tick or untick **MechWarrior 3**,
  **Instant Action**, **Multiplayer** or any custom campaign.
- **In the game:** open **MODS** on the main menu (for campaigns), or click the **MODS**
  button on the **Instant Action** or **Multiplayer** screen. Installed packs are marked
  `[pack]`.

### Where the mech appears in game

Once the pack includes its mech definition file (`mod/zbd/dfn_example_thor_b.zrd`) and is
mounted for the mode you are playing:

- **Instant Action:** tick the pack in the launcher, press **PLAY**, then open
  **Instant Action** from the main menu. No in-game acceptance step is needed.
  **Example Thor B** appears in the Instant Action mech lists (for your commander mech,
  lancemates and enemies) and in the **Mech Lab** stock list and 3D view.
- **Multiplayer:** tick the pack for multiplayer in the launcher, press **PLAY**,
  then open **Multiplayer**. Its saved ticks load automatically.
  Equal IA and MP lists need no restart. Different lists switch with a quiet restart.
  **Example Thor B** is available in the multiplayer selection lists when the host and all
  joining players have the same gameplay mods enabled.
- **Campaigns:** the stock campaign stays stock when opened from the main menu.
  To play a modded campaign, open **MODS** on the main menu, choose a custom campaign (or
  **MechWarrior 3** after ticking the pack for it), and click **PLAY**. **Example Thor B**
  appears in that campaign's **Mech Lab** stock list under its `tech=`, `mass=` and
  `class=`.

The launcher passes `--launcher-ticks` to enable this behavior. PLAY mounts IA's
ticks first, or MP's when IA is empty, and opens the normal main menu. With no ticks
it starts plain. Campaign and Training restart into a plain process when needed;
leaving them returns to a plain main menu. IA and MP still load their ticks when
selected there. Direct command-line starts without the flag keep the old opt-in behavior.

## When it goes wrong

If `pack_builder.py`, `pack_checker.py` or the launcher refuses your pack, it prints a
problem code. The full list is in [`docs/packs/contracts.md`](../contracts.md#problem-codes).
These are the ones a first pack most often meets:

- `manifest-invalid`: `pack.json` is missing, unreadable, repeats a key, or a field has the
  wrong form.
- `manifest-unknown-field`: `pack.json` has a field the schema does not name.
- `file-undeclared`: A file in the pack is not in `files`.
- `gameplay-root-invalid`: `gameplay.root` has no `mod.txt` listed in `files`.
- `payload-executable`: The pack holds a program, script or library.
- `file-missing`, `file-hash-mismatch`: A file listed in `files` is not in the pack, or its
  size or SHA-256 differs. This happens when you check a pack folder after changing a
  file by hand. Build it again and the builder rewrites `files`.
- `path-unsafe`: A path could leave the pack folder or is not portable.

Two more things to watch for once the pack is built:

- `pack-id-clash`: Your pack's `id` is also a folder name in `<write dir>\mods\`; the
  runtime uses your `mods\` folder and leaves the pack out.
- **The pack checks clean, but the mech is not listed in the Mech Lab:** The pack does not
  have `zbd/dfn_<name>.zrd` inside its `gameplay.root` folder (`mod/zbd/dfn_<name>.zrd`),
  so the runtime leaves the `mech=` row out when mounting mods at startup.

## What does not work yet

- **Exporting an HD model of your own:** The runtime binds schema 3 model/skin
  visuals from `visuals.txt`, but the pack builder does not convert Blender/GLB/FBX
  artwork to prepared payloads or check its skeleton. See the current
  [model requirements](../../modding/models.md) and
  [unsupported authoring steps](../../modding/limits.md). A variant using
  `model=thor` shares the Thor's HD model and skins.
- **Third-party feeds:** The launcher does not yet support adding third-party feed
  addresses (contract 5 is still a draft). Distribute your `.mw3pack` file directly;
  players install it from the file by hand, and the launcher labels it `no update source`
  and does not auto-update it.
