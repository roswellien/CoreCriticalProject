# The Setups' old-installs pass (installer.iss ClearOldInstall; re-setup-kit docs/plan-old-installs.md, section 7) run
# against the plan's table on a Windows machine, headless: MechWarrior 3 alone, Pirate's Moon, the MW1 Remake, the
# MW1 Rebuild (mech1-re, -Game mw1r), Inception (inception-re, chi) or Revenge (revenge-re, chr), each a
# Setup twin (a stand-in AppId) built here with /DOldInstallsRoot=<Work>\old, so every candidate folder is a fixture
# under Work and no real install, registration or Program Files folder is looked at. The real installs' registrations
# and folders, the shortcuts and the family folder's record are compared before and after (and the shortcuts and the
# record put back after each run).
# The twin's copy of the .iss moves every per-user place it writes (the family record, the shortcuts, the pins it
# reads) under <Work>\twin (twin_safe.ps1), and each run checks that no real place changed, during the install and
# after the uninstall, before anything is put back: any change fails the run.
#
#   old_install_cases.ps1 -Work <empty scratch folder> -Game mw3|pm|mw1|mw1r|chi|chr -Iss <installer.iss in a checkout>
#                         -AppId <stand-in> [-SharedAppId <stand-in, mw3>] [-Breaks]
# -Breaks also builds three broken Setups (the sums ignored, the Setup proof ignored, the install\ guard dropped) and
# expects each to fail the rows that catch it. Run it in an administrator shell; the unwritable row runs the Setup
# for the current user under a basic-user token (runas /trustlevel).
param(
  [Parameter(Mandatory = $true)][string]$Work,
  [Parameter(Mandatory = $true)][ValidateSet('mw3', 'pm', 'mw1', 'mw1r', 'chi', 'chr')][string]$Game,
  [Parameter(Mandatory = $true)][string]$Iss,
  [Parameter(Mandatory = $true)][string]$AppId,
  [string]$SharedAppId = '',
  [switch]$Breaks,
  [string]$Iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe"
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'twin_safe.ps1')
$Uninstall = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall'
$Real = @('8C7000EA-0732-4C93-ACD2-A39F84FC8CCD', '920C98A6-550D-41A3-839E-540B93B8F40D', '797310CA-3FB8-4FBB-8D21-47E588714765', 'C33F5AC5-1EFA-4952-81EA-A76A9A48AF28',
          '56BFB0C4-541E-42DD-909E-874C8EDA0D47', '11AFD380-EF35-4002-81BC-7312A6971E0F', '332207BE-F98B-4055-A1AF-5DCD78F47FEB')
if ($Game -eq 'mw3' -and -not $SharedAppId) { throw 'mw3 takes -SharedAppId (a stand-in), else the Setup reads the real shared key' }
if ($Real -contains $AppId -or $Real -contains $SharedAppId) { throw 'a real AppId: these cases take stand-ins only' }
if (-not $Work.StartsWith('E:\claude-files\scratch\', 'OrdinalIgnoreCase')) { throw 'Work goes under E:\claude-files\scratch' }
if (Test-Path $Work) { if (@(Get-ChildItem -Force $Work).Count) { throw "$Work is not empty" } }
New-Item -ItemType Directory -Force $Work | Out-Null

switch ($Game) {
  'mw3' { $OldName = 'MechWarrior 3 Rebuild'; $Family = 'BattleTech\MechWarrior 3'; $Program = 'mw3.exe'; $Key = 'mw3'; $Players = 'install' }
  'pm'  { $OldName = "Pirate's Moon Rebuild"; $Family = "BattleTech\Pirate's Moon"; $Program = 'mw3pm.exe'; $Key = 'pm'; $Players = 'install' }
  'mw1' { $OldName = 'MechWarrior 1 Remake'; $Family = ''; $Program = 'mw1.exe'; $Key = 'mw1'; $Players = 'install' }
  'mw1r' { $OldName = 'MechWarrior 1 Rebuild'; $Family = 'BattleTech\MechWarrior 1 Rebuild'; $Program = 'mw1r.exe'; $Key = 'mw1r'; $Players = 'install' }
  'chi' { $OldName = 'Inception Rebuild'; $Family = 'BattleTech\Inception Rebuild'; $Program = 'chi.exe'; $Key = 'chi'; $Players = 'install' }
  'chr' { $OldName = 'Revenge Rebuild'; $Family = 'BattleTech\Revenge Rebuild'; $Program = 'chr.exe'; $Key = 'chr'; $Players = 'install' }
}
# Revenge has no known-files table (every Setup wrote a record): a folder without one stays.
$NoTable = $Game -eq 'chr'
foreach ($g in @($AppId, $SharedAppId) | Where-Object { $_ }) {
  foreach ($k in "HKLM:\$Uninstall\{$g}_is1", "HKCU:\$Uninstall\{$g}_is1") { if (Test-Path $k) { throw "a stand-in registration is left from an earlier run: $k" } }
}
$Old = Join-Path $Work 'old'
$Logs = Join-Path $Work 'logs'
New-Item -ItemType Directory -Force $Logs | Out-Null
& icacls $Logs /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null   # the basic-user run writes its log here
function Say([string]$s) { Write-Host $s; Add-Content -LiteralPath (Join-Path $Work 'cases.log') -Value $s }
function Sha([string]$path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }
function Put([string]$path, [string]$text) {
  New-Item -ItemType Directory -Force (Split-Path -Parent $path) | Out-Null
  [IO.File]::WriteAllText($path, $text)
}

# --- The real state, compared at the end ---------------------------------------------------------------------
function Real-State() {
  $lines = @()
  foreach ($g in $Real) {
    foreach ($k in "HKLM:\$Uninstall\{$g}_is1", "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\{$g}_is1", "HKCU:\$Uninstall\{$g}_is1") {
      if (Test-Path $k) { $p = Get-ItemProperty $k; $lines += "$k = $($p.'Inno Setup: App Path') $($p.InstallLocation) $($p.DisplayVersion)" }
    }
  }
  foreach ($base in $env:ProgramFiles, ${env:ProgramFiles(x86)}, (Join-Path $env:LOCALAPPDATA 'Programs')) {
    foreach ($n in 'MechWarrior 3 Rebuild', "Pirate's Moon Rebuild", 'MechWarrior 1 Remake', 'MechWarrior 1 Rebuild', 'Inception Rebuild', 'Revenge Rebuild', 'BattleTech') {
      $d = Join-Path $base $n
      if (Test-Path -LiteralPath $d) { $lines += Get-ChildItem -LiteralPath $d -Recurse -Force -File -ErrorAction SilentlyContinue | ForEach-Object { "$($_.FullName) $($_.Length) $($_.LastWriteTimeUtc.Ticks)" } }
    }
  }
  return $lines
}
$RealBefore = Real-State

# --- Shortcuts and the family folder's record: saved, put back after each run -------------------------------
$Kept = Join-Path $Work 'kept'
$Places = @{
  'Programs' = [Environment]::GetFolderPath('Programs'); 'CommonPrograms' = [Environment]::GetFolderPath('CommonPrograms')
  'Desktop' = [Environment]::GetFolderPath('DesktopDirectory'); 'CommonDesktop' = [Environment]::GetFolderPath('CommonDesktopDirectory')
  'Pins' = (Join-Path $env:APPDATA 'Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar')
  'Root' = (Join-Path $env:APPDATA 'BattleTech')
}
$Saved = @{}
foreach ($n in $Places.Keys) {
  $d = $Places[$n]
  $Saved[$n] = @{}
  if (-not (Test-Path -LiteralPath $d)) { continue }
  New-Item -ItemType Directory -Force (Join-Path $Kept $n) | Out-Null
  foreach ($f in Get-ChildItem -LiteralPath $d -Force -File) {
    Copy-Item -LiteralPath $f.FullName (Join-Path (Join-Path $Kept $n) $f.Name)
    $Saved[$n][$f.Name] = Sha $f.FullName
  }
}
function Put-Back() {
  foreach ($n in $Places.Keys) {
    $d = $Places[$n]
    if (-not (Test-Path -LiteralPath $d)) { continue }
    foreach ($f in Get-ChildItem -LiteralPath $d -Force -File) {
      if (-not $Saved[$n].ContainsKey($f.Name)) { Remove-Item -LiteralPath $f.FullName -Force; Say "  put back: removed $($f.FullName)" }
    }
    foreach ($name in $Saved[$n].Keys) {
      $p = Join-Path $d $name
      if (-not (Test-Path -LiteralPath $p) -or (Sha $p) -ne $Saved[$n][$name]) {
        Copy-Item -LiteralPath (Join-Path (Join-Path $Kept $n) $name) $p -Force; Say "  put back: restored $p"
      }
    }
  }
}

# --- The Setups ------------------------------------------------------------------------------------------
# The table fixtures' files, by name and sum, added to the clone's known-files table before it is compiled.
$TableFiles = @{ 't1.txt' = 'table one'; 'sub/t2.txt' = 'table two' }
$TableLines = @()
foreach ($n in $TableFiles.Keys) {
  $tmp = Join-Path $Work 'tmp-sum.txt'; [IO.File]::WriteAllText($tmp, $TableFiles[$n]); $TableLines += "$(Sha $tmp)  $n"; Remove-Item $tmp
}
$Dir = Split-Path -Parent (Resolve-Path $Iss)
$Table = if ($Game -in 'mw1', 'mw1r', 'chi') { Join-Path $Dir 'known-files.txt' } else { Join-Path $Dir '..\package\known-files.txt' }
if (-not $NoTable) { Add-Content -LiteralPath $Table -Value $TableLines }
$Stub = Join-Path $Work 'stub'
Put (Join-Path $Stub $Program) 'stub'
$Defines = @("/DDist=$Stub", "/DOldInstallsRoot=$Old", '/DAppVersion=v0.0.0-cases', '/DFileVersion=0.0.0')
switch ($Game) {
  'mw3' { $Defines += '/DStem=Mech3', "/DAloneAppId=$AppId", "/DSharedAppId=$SharedAppId" }
  'pm'  { $Defines += "/DPmAppId=$AppId" }
  'mw1' { $Defines += "/DMw1AppId=$AppId" }
  # mech1-re's Setup takes its stand-in names with the AppId (build_package.py setup_stand_ins), all three or none.
  'mw1r' { $s8 = $AppId.Substring(0, 8); $Defines += "/DAppGuid=$AppId", "/DAppTitle=MechWarrior 1 Rebuild stand-in $s8", "/DRootRecordName=battletech-root-stand-in-$s8.txt" }
  'chi' { $Defines += "/DAppGuid=$AppId" }
  'chr' { $Defines += "/DAppGuid=$AppId" }
}
$Text = Twin-Iss ([IO.File]::ReadAllText((Resolve-Path $Iss))) (Join-Path $Work 'twin')
# The stub package also holds the licence the .iss names (LICENSE.txt or LICENSE), so the licence page's line is compiled
# too (each .iss takes it only #if the file is there: a stub without it compiles as well).
foreach ($m in [regex]::Matches($Text, '(?m)^LicenseFile=\{#Dist\}\\(\S+)\s*$')) { Put (Join-Path $Stub $m.Groups[1].Value) 'stub licence' }
$BreakEdits = [ordered]@{
  'sums ignored' = @('  if SumOf(Path) <> Lowercase(Sum) then exit;', '')
  'proof ignored' = @('regex', "\((Proven or )?FileExists\(AddBackslash\(Dir\) \+ 'unins000\.dat'\) or FileExists\(AddBackslash\(Dir\) \+ 'unins000\.exe'\)\)", 'True')
  'install guard dropped' = @("  Result := (CompareText(First, 'install') = 0)", "  Result := False and (CompareText(First, 'install') = 0)")
}
function Build([string]$name, [string]$text) {
  $iss = Join-Path $Dir "cases-$name.iss"
  [IO.File]::WriteAllText($iss, $text)
  $out = Join-Path $Work "setup-$name"
  & $Iscc /Qp @Defines "/O$out" "/Fsetup" $iss > (Join-Path $Logs "iscc-$name.log") 2>&1
  $code = $LASTEXITCODE
  Remove-Item -LiteralPath $iss
  if ($code -ne 0) { throw "ISCC $name exit $code (logs\iscc-$name.log)" }
  return (Join-Path $out 'setup.exe')
}
$Setups = [ordered]@{ 'real' = (Build 'real' $Text) }
if ($Breaks) {
  foreach ($b in $BreakEdits.Keys) {
    $e = $BreakEdits[$b]
    if ($e[0] -eq 'regex') {
      $n = ([regex]::Matches($Text, $e[1])).Count
      if ($n -ne 1) { throw "break '$b': $n matches" }
      $t = [regex]::Replace($Text, $e[1], $e[2])
    } else {
      $n = ($Text.Split([string[]]@($e[0]), [StringSplitOptions]::None)).Count - 1
      if ($n -ne 1) { throw "break '$b': $n matches" }
      $t = $Text.Replace($e[0], $e[1])
    }
    $Setups[$b] = Build ($b -replace ' ', '-') $t
  }
}

# --- Fixtures ----------------------------------------------------------------------------------------------
# A folder of ours: Files (name -> text), its record of them (Record: 'record', or 'none'), unins000.dat/.exe (Unins),
# our mark. Extra: files written after the record (a player's, or a changed one), ExtraRecord: record lines added.
function Fixture([string]$path, [hashtable]$files, [string]$record = 'record', [bool]$unins = $true, [bool]$mark = $true,
                 [hashtable]$extra = @{}, [string[]]$extraRecord = @()) {
  New-Item -ItemType Directory -Force $path | Out-Null
  $lines = @()
  foreach ($n in $files.Keys) { $p = Join-Path $path $n; Put $p $files[$n]; $lines += "$(Sha $p)  $n" }
  if ($record -eq 'record') { [IO.File]::WriteAllText((Join-Path $path 'rebuild-files.sha256'), (($lines + $extraRecord) -join "`n") + "`n") }
  if ($unins) { Put (Join-Path $path 'unins000.dat') 'dat'; Put (Join-Path $path 'unins000.exe') 'exe' }
  if ($mark) { [IO.File]::WriteAllText((Join-Path $path 'rebuild-game-folder.txt'), "# mark`ngame=$Key`n") }
  foreach ($n in $extra.Keys) { Put (Join-Path $path $n) $extra[$n] }
}
function Place([string]$kind, [string]$name) { return (Join-Path (Join-Path $Old $kind) $name) }

# Each run: its fixtures made, the Setup run, then each check (name, test) as "row: ok" or "row: FAILED".
$Results = @()
function Check([string]$setup, [string]$row, [bool]$ok) {
  $script:Results += [pscustomobject]@{ Setup = $setup; Row = $row; Ok = $ok }
  Say ("  {0}: {1}" -f $row, $(if ($ok) { 'ok' } else { 'FAILED' }))
}
function Has([string]$p) { return (Test-Path -LiteralPath $p) }
function Run-Setup([string]$exe, [string]$app, [string]$log, [bool]$basic) {
  $args_ = "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR=`"$app`" /LOG=`"$log`""
  if ($basic) {
    $cmd = Join-Path $Logs 'basic-user.cmd'
    [IO.File]::WriteAllText($cmd, "@`"$exe`" /CURRENTUSER $args_`r`n")
    & runas /trustlevel:0x20000 "cmd /c $cmd" | Out-Null
    for ($i = 0; $i -lt 600; $i++) {
      Start-Sleep -Milliseconds 500
      if ((Test-Path -LiteralPath $log) -and ((Get-Content -LiteralPath $log -Tail 3) -match 'Log closed')) { break }
    }
  } else {
    $p = Start-Process -FilePath $exe -ArgumentList "/ALLUSERS $args_" -PassThru -Wait
  }
  Start-Sleep -Seconds 1
}
# The twin's own uninstaller, by its registration (a fixture's unins000.exe is a stand-in file, not a program).
function Uninstall-Twin([string]$app) {
  foreach ($k in "HKLM:\$Uninstall\{$AppId}_is1", "HKCU:\$Uninstall\{$AppId}_is1") {
    if (-not (Test-Path $k)) { continue }
    $un = (Get-ItemProperty $k).UninstallString
    if (-not $un) { continue }
    $exe = $un.Trim('"')
    if (Test-Path -LiteralPath $exe) {
      try {
        Start-Process -FilePath $exe -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -Wait
        for ($i = 0; $i -lt 120 -and (Test-Path $k); $i++) { Start-Sleep -Milliseconds 500 }
      } catch { Say "  the twin's uninstaller failed: $_" }
    }
  }
  foreach ($g in @($AppId, $SharedAppId) | Where-Object { $_ }) {
    foreach ($k in "HKLM:\$Uninstall\{$g}_is1", "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\{$g}_is1", "HKCU:\$Uninstall\{$g}_is1") {
      if (Test-Path $k) { Remove-Item $k -Recurse -Force }
    }
  }
}
# No real place changed (twin_safe.ps1), checked as a row; the twin's own stand-in keys aside.
$StandIns = @(@($AppId, $SharedAppId) | Where-Object { $_ })
function Watch-Check([string]$setupName, [string]$when, [string[]]$before) {
  $d = @(Watch-Diff $before (Watch-Lines $StandIns))
  Check $setupName "no real place changed ($when)" ($d.Count -eq 0)
  foreach ($l in ($d | Select-Object -First 20)) { Say "    $l" }
}
function End-Run([string]$setupName, [string]$app, [string[]]$before) {
  Uninstall-Twin $app
  Watch-Check $setupName 'after the uninstall, before any put-back' $before
  Put-Back
}
function Clear-Fixtures() {
  if (Test-Path -LiteralPath $Old) {
    & icacls $Old /grant '*S-1-5-32-544:(OI)(CI)F' /T /C /Q | Out-Null
    Get-ChildItem -LiteralPath $Old -Recurse -Force -Attributes ReparsePoint | ForEach-Object { cmd /c rmdir "$($_.FullName)" }
    Remove-Item -LiteralPath $Old -Recurse -Force
  }
  foreach ($d in 'outside', 'linktarget', 'jtarget') { $p = Join-Path $Work $d; if (Test-Path $p) { Remove-Item -LiteralPath $p -Recurse -Force } }
}

# install\ named in a record (never removed), and a folder with a record and mark but no unins000.* (the launcher's,
# or a zip copy that has run: untouched).
function Guard-Fixtures([string]$inst, [string]$launcher) {
  Put (Join-Path $inst 'install\x.zbd') 'game file'
  $sum = Sha (Join-Path $inst 'install\x.zbd')
  Fixture $inst @{ 'a.txt' = 'alpha' } -extraRecord @("$sum  install/x.zbd")
  Fixture $launcher @{ 'a.txt' = 'alpha' } -unins $false
}
function Guard-Checks([string]$setupName, [string]$inst, [string]$launcher, [string]$L) {
  Check $setupName 'install\ in the record: never removed, said' ((Has "$inst\install\x.zbd") -and -not (Has "$inst\a.txt") -and ($L -match "in the player's folders"))
  Check $setupName "the launcher's folder (no unins000.*): untouched" ((Has "$launcher\a.txt") -and (Has "$launcher\rebuild-files.sha256"))
}

function Run-Table([string]$setupName, [string]$exe) {
  Say "== $Game, $setupName"
  # Run A: the clean folder, the mixed one, the record-less one, install\, the launcher's folder.
  Clear-Fixtures
  $clean = Place 'pf64' $OldName; Fixture $clean @{ 'a.txt' = 'alpha'; 'sub/b.dll' = 'beta' }
  $mixed = Place 'pf32' $OldName
  Put (Join-Path $Work 'outside\o.txt') 'outside'
  Put (Join-Path $Work 'linktarget\c.txt') 'linked'
  $outSum = Sha (Join-Path $Work 'outside\o.txt'); $linkSum = Sha (Join-Path $Work 'linktarget\c.txt')
  Fixture $mixed @{ 'a.txt' = 'alpha'; 'sub/b.dll' = 'beta' } -extraRecord @("$outSum  ../outside/o.txt", "$outSum  Z:/o.txt", "$linkSum  lnk/c.txt")
  Put (Join-Path $mixed 'sub\b.dll') 'beta, changed by the player'
  Put (Join-Path $mixed 'save.sav') 'save'; Put (Join-Path $mixed "$Key.cfg") 'cfg'; Put (Join-Path $mixed 'mods\m.zip') 'mod'
  cmd /c mklink /J (Join-Path $mixed 'lnk') (Join-Path $Work 'linktarget') | Out-Null
  $table = Place 'userpf' $OldName
  Fixture $table @{} -record 'none' -mark $false
  Put (Join-Path $table 't1.txt') $TableFiles['t1.txt']; Put (Join-Path $table 'sub\t2.txt') 'table two, changed'
  Remove-Item -LiteralPath (Join-Path $table 'unins000.dat')
  if ($Family) { $inst = Place 'pf64' $Family; $launcher = Place 'userpf' $Family; Guard-Fixtures $inst $launcher }
  $app = Join-Path $Work "app-$($setupName -replace ' ', '-')-a"; $log = Join-Path $Logs "$($setupName -replace ' ', '-')-a.log"
  $w = Watch-Lines $StandIns
  Run-Setup $exe $app $log $false
  Watch-Check $setupName 'the install' $w
  $L = Get-Content -LiteralPath $log -Raw
  Check $setupName 'every sum matches: the folder gone' (-not (Has $clean))
  Check $setupName 'a file changed: it stays, the rest gone, said' ((Has "$mixed\sub\b.dll") -and -not (Has "$mixed\a.txt") -and ($L -match 'changed since and stayed'))
  Check $setupName "the player's save, cfg and mods stay" ((Has "$mixed\save.sav") -and (Has "$mixed\$Key.cfg") -and (Has "$mixed\mods\m.zip"))
  Check $setupName 'a line leaving the folder: skipped, said' ((Has "$Work\outside\o.txt") -and ($L -match 'leaves its folder'))
  Check $setupName 'a link inside: not followed' ((Has "$Work\linktarget\c.txt") -and ($L -match 'reached through a link'))
  Check $setupName 'the record and unins000.* gone with the rest' (-not (Has "$mixed\rebuild-files.sha256") -and -not (Has "$mixed\unins000.exe"))
  if ($NoTable) {
    Check $setupName 'no record and no table: the folder stays, logged' ((Has "$table\t1.txt") -and (Has "$table\unins000.exe") -and ($L -match 'no record \(every Setup of this game wrote one\)'))
  } else {
    Check $setupName 'no record: the table''s sums (a match gone, a changed one stays), said' (-not (Has "$table\t1.txt") -and (Has "$table\sub\t2.txt") -and ($L -match 'by name and sum, no record'))
  }
  if ($Family) { Guard-Checks $setupName $inst $launcher $L }
  End-Run $setupName $app $w
  if (-not $Family) {
    # Run D (no family folders): the same two rows in the earlier default's places.
    Clear-Fixtures
    $inst = Place 'pf64' $OldName; $launcher = Place 'pf32' $OldName; Guard-Fixtures $inst $launcher
    $app = Join-Path $Work "app-$($setupName -replace ' ', '-')-d"; $log = Join-Path $Logs "$($setupName -replace ' ', '-')-d.log"
    $w = Watch-Lines $StandIns
    Run-Setup $exe $app $log $false
    Watch-Check $setupName 'the install' $w
    Guard-Checks $setupName $inst $launcher (Get-Content -LiteralPath $log -Raw)
    End-Run $setupName $app $w
  }
  # Run B: a registered InstallLocation, the folder a junction, the previous registration's folder, this install's own.
  Clear-Fixtures
  $reg = Place 'pf64' $OldName; Fixture $reg @{ 'a.txt' = 'alpha' }
  $regKey = if ($Game -eq 'mw3') { "HKLM:\$Uninstall\{$SharedAppId}_is1" } else { "HKCU:\$Uninstall\{$AppId}_is1" }
  New-Item -Force $regKey | Out-Null; New-ItemProperty -Path $regKey -Name InstallLocation -Value "$reg\" -Force | Out-Null
  $jt = Join-Path $Work 'jtarget'; Fixture $jt @{ 'a.txt' = 'alpha' }
  New-Item -ItemType Directory -Force (Join-Path $Old 'pf32') | Out-Null
  $junction = Place 'pf32' $OldName
  cmd /c mklink /J $junction $jt | Out-Null
  $prev = Place 'userpf' $OldName
  if ($Game -ne 'mw1') {
    Fixture $prev @{ 'a.txt' = 'alpha' } -unins $false
    $prevKey = "HKLM:\$Uninstall\{$AppId}_is1"
    New-Item -Force $prevKey | Out-Null
    New-ItemProperty -Path $prevKey -Name 'Inno Setup: App Path' -Value $prev -Force | Out-Null
    New-ItemProperty -Path $prevKey -Name InstallLocation -Value "$prev\" -Force | Out-Null
    $own = Place 'pf64' $Family
  } else {
    $own = $prev
  }
  Fixture $own @{ 'a.txt' = 'alpha' } -extra @{ 'p.txt' = 'player' }
  $log = Join-Path $Logs "$($setupName -replace ' ', '-')-b.log"
  $w = Watch-Lines $StandIns
  Run-Setup $exe $own $log $false
  Watch-Check $setupName 'the install' $w
  Remove-Item $regKey -Recurse -Force -ErrorAction SilentlyContinue
  Check $setupName 'a registered InstallLocation: untouched' ((Has "$reg\a.txt") -and (Has "$reg\unins000.exe"))
  Check $setupName 'the folder a junction: not followed' ((Has "$jt\a.txt") -and (Has "$jt\rebuild-files.sha256"))
  if ($Game -ne 'mw1') { Check $setupName "the previous registration's folder, no unins000.*: cleared" (-not (Has $prev)) }
  Check $setupName "this install's own folder: untouched" ((Has "$own\a.txt") -and (Has "$own\p.txt"))
  End-Run $setupName $own $w
  # Run C: an all-users folder a standard user can't write (the Setup for the current user, basic-user token).
  Clear-Fixtures
  $ro = Place 'pf64' $OldName; Fixture $ro @{ 'a.txt' = 'alpha' }
  # The folder only: its files inherit, so Users read them and can't delete them (as in Program Files).
  & icacls $ro /inheritance:r /grant:r '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' /Q | Out-Null
  $app = Join-Path $Work "app-$($setupName -replace ' ', '-')-c"; New-Item -ItemType Directory -Force $app | Out-Null
  & icacls $app /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
  $log = Join-Path $Logs "$($setupName -replace ' ', '-')-c.log"
  $w = Watch-Lines $StandIns
  Run-Setup $exe $app $log $true
  Watch-Check $setupName 'the install' $w
  $L = if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Raw } else { '' }
  Check $setupName 'the basic-user run finished' ($L -match 'Log closed')
  Check $setupName "unwritable: all stays, said for the game's retry" ((Has "$ro\a.txt") -and (Has "$ro\rebuild-files.sha256") -and (Has "$ro\unins000.exe") -and ($L -match "can't be cleared without an administrator") -and ($L -notmatch 'no record'))
  End-Run $setupName $app $w
  Clear-Fixtures
}

$WatchAll = Watch-Lines $StandIns
try {
  foreach ($s in $Setups.Keys) { Run-Table $s $Setups[$s] }
} finally {
  Clear-Fixtures
  Put-Back
  $RealAfter = Real-State
  $diff = Compare-Object @($RealBefore) @($RealAfter)
  $wd = @(Watch-Diff $WatchAll (Watch-Lines $StandIns))
  if ($wd.Count) { Say 'REAL PLACES CHANGED over the whole run:'; $wd | ForEach-Object { Say "  $_" } } else { Say 'the real places (Start menus, desktops, pins, BattleTech folders, Uninstall keys): unchanged over the whole run' }
  if ($diff) { Say 'REAL STATE CHANGED:'; $diff | ForEach-Object { Say "  $($_.SideIndicator) $($_.InputObject)" } } else { Say 'the real installs, registrations and folders: unchanged' }
}
$real = $Results | Where-Object { $_.Setup -eq 'real' }
Say ("real Setup: {0} rows, {1} failed" -f $real.Count, @($real | Where-Object { -not $_.Ok }).Count)
foreach ($b in $BreakEdits.Keys) {
  if (-not $Setups.Contains($b)) { continue }
  $f = @($Results | Where-Object { $_.Setup -eq $b -and -not $_.Ok })
  Say ("break '{0}': {1} rows failed{2}" -f $b, $f.Count, $(if ($f.Count) { ': ' + (($f | ForEach-Object { $_.Row }) -join '; ') } else { ' (NOT CAUGHT)' }))
}
