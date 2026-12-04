# Install and test

Use the archive from [Build the working example](build.md). Keep a backup of
pilots and saved configurations before testing updates or removal. A successful
pack check is only the beginning of testing.

## Install through the launcher

- Select MW3 and open **Mods & Packs**.
- Choose **+ Install New Pack...** and select `community-thor-b-1.0.0.mw3pack`.
- Expand the pack's details and choose **Gameplay entries...**. Check
  **Instant Action** and, if wanted, **Multiplayer**. Their selections are separate.
- A new gameplay pack is normally ticked for those modes and custom campaigns;
  confirm the actual entry ticks before testing. The stock campaign stays stock.
- For a pack with visuals, also check **Visuals** in its details. This controls
  visual bindings separately from gameplay entry ticks. This example has none.
- Press **PLAY**. Open Instant Action, create or select a pilot if asked, and cycle
  the commander list to **Community Thor B**. The normal menu appears first; there
  is no extra in-game ACCEPT step to activate the launcher's ticks.

Entering a mode with a different tick list can restart the game quietly. Starting
the stock campaign or Training uses a plain process when needed. The in-game MODS
screen can change gameplay ticks, but does not change the launcher's separate
visual order. A direct runtime start without `--launcher-ticks` has different
opt-in behavior; use the flag when reproducing launcher startup.

The labels above were checked against launcher source, not exercised in the
guide's scratch run. File installation verifies hashes and paths. Do not install
by overwriting the original game's archives. A manually installed pack without a
feed has no update source and does not auto-update.

## Reproduce the hidden scratch test

This optional test uses the PowerShell variables from the build page. It copies
the installation, creates a private library/profile and runs a bounded hidden
process. It does not use the launcher's normal library or player settings.
Keep all resulting original-data copies, screenshots and logs local.

```powershell
$testGame = Join-Path $work "test-install"
$testProfile = Join-Path $work "test-profile"
$library = Join-Path $work "test-library"
if (Test-Path $testGame) { throw "Use a fresh test-install folder." }
if (Test-Path $testProfile) { throw "Use a fresh test-profile folder." }
if (Test-Path $library) { throw "Use a fresh test-library folder." }
Copy-Item -LiteralPath $game -Destination $testGame -Recurse
python -m zipfile -e $pack "$library/community-thor-b"
if ($LASTEXITCODE -ne 0) { throw "Could not extract the checked local pack." }
$testArgs = @(
  "--hidden", "--no-import", "--no-launcher", "--nosound", "--windowed",
  "--frame-ms", "33", "--seed", "1", "-nofmv",
  "--install", $testGame, "--write-dir", $testProfile, "--pack-library", $library
)
& $runtime @testArgs --entry ia --entry-ia --frames 1 | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Scratch profile initialization failed." }
[System.IO.File]::WriteAllText("$testProfile/campaigns/ia/mods.txt", "mod=community-thor-b`n", $utf8)
& $runtime @testArgs --launcher-ticks --frames 300 `
  --tap "0x17@120" --tap "30@160" --click-at "420,320@200" `
  --click-at "65,76@240" --shot "$work/ia-listed.bmp" --shot-any --shot-frame 280 | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Scratch run failed; read test-profile/mw3.log." }
Select-String -Path "$testProfile/mw3.log" `
  -Pattern "community_thor_b", "mounted", "Instant Action open", "closed, result"
```

Only extract the archive you just built and checked with this command. Normal
players use the launcher's installer for downloaded packs.

The first runtime invocation creates its own campaign-entry storage. Do not
invent its ownership marker or copy another player's pilot to make the test pass.
The second opens Instant Action with scripted input and cycles the first
commander choice backwards to the added final entry. Coordinates and frame
timings are specific to the verified runtime and its default menu layout; the
script is a reproducibility aid, not a general UI automation contract.

The verified run exited with code 0. Ignoring timestamp prefixes, its log included:

```text
mw3: entry ia (Instant Action): 1 mods
mw3: mod community-thor-b (Community Thor B 1.0) mounted [pack]
mw3:   mech community_thor_b added (mech 20, 70 t, the models of thor)
mw3: Instant Action open, MODS: 1 on, 4 maps
mw3: closed, result 0
```

The local `ia-listed.bmp` showed **Commander: Community Thor B**. This proves the
added entry can be selected, not that a mission, HD model or skin was tested.

## Before distributing a playable pack

Keep a record with the pack version and SHA-256, runtime/launcher build, settings,
result and evidence for each check. Mark untested items explicitly.

| Check | What to observe |
| --- | --- |
| Install and enable | Clean launcher installation; correct entry ticks; stock campaign unchanged. |
| Instant Action and Mech Lab | New row, correct tonnage/tech, unrestricted stockpile, loadout selection, preview and normal Done/Save operation. |
| Mission | Pick the added mech through the normal UI, enter a mission, walk, run, turn, aim and quit normally. |
| Base and HD | Original-compatible appearance still works; HD draws at close and distant LODs without losing parts or materials. |
| Combat | Every weapon fires from the intended point; ammunition, heat, recoil, collision and damage behave correctly. |
| Skins and damage | Each paint on both LODs, cockpit view, damaged surfaces, arm loss and death. |
| Other actors | AI-controlled copy and another independent mech pack together. |
| Persistence | Save/reload; reordered packs; removal and re-enabling; useful missing-content messages. |
| Multiplayer | Matching gameplay on two peers; intentional mismatch rejected; differing visual settings remain usable. |

For the example in this guide, only build/check, runtime mount and Instant Action
commander selection were exercised. The other rows are your release checklist,
not claimed results. See [Troubleshooting](troubleshooting.md) when a step fails.
