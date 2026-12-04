# Build the working example

This builds Community Thor B using the original Thor model. It is a real gameplay
pack, with its definition generated locally from your own installation. No donor
file is provided for download. Read the [requirements](index.md) first.

## 1. Choose isolated folders

Open PowerShell at the root of the matching source tools. Change the first two
paths to your runtime executable and your own MW3 installation. Use absolute
paths: the runtime may change its working directory during startup.

```powershell
$runtime = "C:\CoreCritical\NativePreview\bin\mw3.exe"
$game = "C:\Games\MechWarrior 3"
$work = Join-Path (Get-Location) "local/mech-guide"
$authorProfile = Join-Path $work "author-profile"
$source = Join-Path $work "source"
$output = Join-Path $work "output"
$utf8 = New-Object System.Text.UTF8Encoding($false)
New-Item -ItemType Directory -Path $work -ErrorAction Stop | Out-Null
& $runtime --version | Out-Host
```

Use a new work folder. These steps deliberately fail if it already exists so that
an earlier experiment cannot silently become part of this build. The authoring
profile is separate from your normal launcher settings. Nothing goes into the
game installation or the launcher's normal player profile.

## 2. Generate a starter definition

```powershell
& $runtime --hidden --no-import --no-launcher --nosound `
  --make-starter mech --install $game --write-dir $authorProfile | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Starter generation failed; read the author-profile log." }
New-Item -ItemType Directory -Path "$source/mod/zbd" -ErrorAction Stop | Out-Null
Copy-Item "$authorProfile/mods/starter_mech/zbd/dfn_thor_b.zrd" `
  "$source/mod/zbd/dfn_community_thor_b.zrd"
```

The runtime reads your Thor definition and writes a text starter with turn rate
multiplied by 1.25 and acceleration by 1.5. Its weapons, armour, skins and model
references remain the Thor's. It refuses to overwrite an existing `starter_mech`.
The original game files are only read.

Keep `| Out-Host` on native runtime commands: it makes Windows PowerShell wait
for this GUI executable and collect its exit code before the next step.

## 3. Write the mech row

```powershell
$modText = @'
name=Community Thor B
version=1.0
author=Core Critical modder guide
for=mw3 1.2
description=A stock-model mech built from your own installation.
mech=community_thor_b tech=clan mass=70 class=heavy model=thor title=Community Thor B
'@
[System.IO.File]::WriteAllText("$source/mod/mod.txt", $modText + "`n", $utf8)
```

`community_thor_b` must match the name in `dfn_community_thor_b.zrd`.
`model=thor` borrows the existing Thor; it does not copy its geometry into the
archive. See [Define gameplay](gameplay.md) before changing stats or weapons.

## 4. Write the manifest

```powershell
$manifest = @'
{
  "schema_version": 3,
  "game_id": "mw3",
  "id": "community-thor-b",
  "name": "Community Thor B",
  "version": "1.0.0",
  "author": "Core Critical modder guide",
  "description": "A stock-model mech built from your own installation.",
  "gameplay": { "root": "mod" }
}
'@
[System.IO.File]::WriteAllText("$source/pack.json", $manifest + "`n", $utf8)
```

Write UTF-8 without a byte order mark. Windows PowerShell's default text output
encoding is unsuitable for `pack.json`; the explicit writer above avoids that.
The source now contains exactly:

```text
source/
  pack.json
  mod/
    mod.txt
    zbd/
      dfn_community_thor_b.zrd
```

Leave `files` and `provides` out of the source manifest. The builder generates
the file hashes, sizes and display summary. Do not copy the generated starter's
whole profile into the source folder.

## 5. Build and check

```powershell
python games/mw3/mod-tools/pack_builder.py $source $output
if ($LASTEXITCODE -ne 0) { throw "Pack build failed." }
$pack = Join-Path $output "community-thor-b-1.0.0.mw3pack"
python games/mw3/mod-tools/pack_checker.py $pack --runtime $runtime --install $game
if ($LASTEXITCODE -ne 0) { throw "Pack check failed." }
& $runtime --hidden --no-import --no-launcher --nosound `
  --check-mod "$source/mod" --install $game --write-dir "$work/check-profile" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Gameplay check failed; read check-profile/mw3.log." }
```

The builder prints `wrote`, the archive path and its SHA-256. The verified
archive's hash was `13a6fb320d22a24f9a365c0487ea70034e1dbfbb5cb039c47d381a24b505e377`.
Use the hash your build prints; differences in input game data or line endings
can change it. The checker printed:

```text
the pack passes the contract 1 check
pack community-thor-b (Community Thor B), version 1.0.0
  the game uses this pack, ticked for no entry
  adds mechs:
    community_thor_b (Community Thor B)
0 errors, 0 warnings
```

The checker uses a temporary library and profile. “Ticked for no entry” describes
that temporary inventory; it does not enable the pack in your launcher. The mod
check's log included:

```text
mech community_thor_b: ok, 70 t, the models of thor, its zbd/dfn_community_thor_b.zrd
2 files, 0 archives, 0 reader entries checked; 0 errors, 0 warnings
```

Without `--runtime`, the checker only checks packaging. Even with it, the content
report does not decode the definition or models. Keep the separate `--check-mod`
and in-game tests. A clean archive is not proof that a mission plays correctly.

The builder refuses an existing output archive. For an update, keep the pack and
mech IDs, bump the manifest version, and build again. Keep output outside the
source folder. Continue with [Install and test](testing.md).
