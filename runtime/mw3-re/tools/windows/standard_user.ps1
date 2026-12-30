# A game's all-users Setup, then its first setup run as a standard user (2026-11-29: the all-users setup bug, where
# staging and swaps in {app} need an administrator). No account: the game runs under restricted.ps1's token
# (Administrators deny-only, Medium integrity). Nothing real is touched: the Setup is built from the release's .iss and
# package with stand-in AppIds and "<game> standard-user" for every "<game>" in its text; the family record is saved
# and put back; the real user folder is only listed. 2026-11-30: the twin's .iss copy also moves the family record,
# the shortcuts and the pins it reads under <Work>\twin (twin_safe.ps1), and the run fails if any real place changed,
# during the install or after the uninstall, before anything is put back.
#   standard_user.ps1 -Work <empty folder> -Iss <the release's installer.iss> -Dist <its package folder> -Real <name>
#                     -RealIds <AppId,...> -Exe mw3.exe [-Defines /DStem=Mech3,...] [-GameCopy <a game folder>]
#                     [-Ask --setup,--install,{copy},--write-dir,{wd}] [-StatusArgs --status,--write-dir,{wd}] [-Iscc ...]
#                     [-StandIds <AppId,...>] [-SetEnv NAME=value,...] [-Writable install,video,music]
# {copy} is a copy of -GameCopy made in -Work, {wd} a scratch write dir there (both also in -SetEnv's values). -StandIds:
# the stand-ins a twin program has compiled in (one finding its Setup by AppId), in place of the derived ones. The checks: the token is a standard
# user's; it cannot write {app} or a sibling {app}\install.new (the breaks: the old code's staging fails there) but can
# write {app}\install; the first setup exits ready; nothing in {app} outside install\, video\ and music\ changed;
# {app}\install and its files keep BUILTIN\Users (M); the status says ready. Run from an administrator shell.
param(
  [Parameter(Mandatory = $true)][string]$Work,
  [Parameter(Mandatory = $true)][string]$Iss,
  [Parameter(Mandatory = $true)][string]$Dist,
  [Parameter(Mandatory = $true)][string]$Real,
  [Parameter(Mandatory = $true)][string[]]$RealIds,
  [Parameter(Mandatory = $true)][string]$Exe,
  [string[]]$Defines = @(),
  [string]$GameCopy = '',
  [string[]]$Ask = @('--setup', '--install', '{copy}', '--write-dir', '{wd}'),
  [string[]]$StatusArgs = @('--status', '--write-dir', '{wd}'),
  [string[]]$Writable = @('install', 'video', 'music'),   # the {app} folders the setup may write (the Setup's users-modify)
  [string[]]$StandIds = @(),
  [string[]]$SetEnv = @(),
  [switch]$UserFolder,         # the default since 2026-11-30 (kept for older wrappers): a standard user's copy goes in the user folder, install\ stays empty
  [switch]$InstallFolder,      # the old expectation, for a setup that can write {app}: {app}\install holds the copy
  [switch]$EitherFolder,       # install\ may be empty (that fallback) or hold the copy with its rights kept: either passes
  [string]$Iscc = 'iscc'
)
$ErrorActionPreference = 'Stop'
$Stand = "$Real standard-user"
$Uninstall = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall'
$Utf8 = New-Object Text.UTF8Encoding $false
if (Test-Path $Work) { if (@(Get-ChildItem -Force $Work).Count) { throw "$Work is not empty" } }
New-Item -ItemType Directory -Force $Work | Out-Null
$Work = (Resolve-Path $Work).Path
function Log([string]$s) { Write-Host $s; Add-Content -LiteralPath (Join-Path $Work 'standard-user.log') -Value $s -Encoding UTF8 }
. (Join-Path $PSScriptRoot 'restricted.ps1')
. (Join-Path $PSScriptRoot 'twin_safe.ps1')
$UserSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
& icacls $Work /grant "*${UserSid}:(OI)(CI)M" | Out-Null   # the scratch folder the standard user writes (made elevated)

function Stand-Id([string]$real) {
  $h = [Security.Cryptography.MD5]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes("standard-user:$real".ToUpperInvariant()))
  $x = -join ($h | ForEach-Object { $_.ToString('X2') })
  return '{0}-{1}-{2}-{3}-{4}' -f $x.Substring(0, 8), $x.Substring(8, 4), $x.Substring(12, 4), $x.Substring(16, 4), $x.Substring(20, 12)
}
# @( ) around the whole if: an if's one-element array unrolls to a string, and $Ids[0] is then its first letter.
$Ids = @(if ($StandIds.Count) { $StandIds } else { $RealIds | ForEach-Object { Stand-Id $_ } })
foreach ($id in $Ids) { if ($id -notmatch '^[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}$') { throw "a stand-in AppId is not a GUID: $id" } }
if ($Ids.Count -ne $RealIds.Count) { throw "-StandIds names $($Ids.Count) AppIds for $($RealIds.Count) real ones" }
foreach ($id in $Ids) { if (@($RealIds | Where-Object { $_ -ieq $id }).Count) { throw "a stand-in is a real AppId: $id" } }
function Keys([string]$id) { return @("HKLM:\$Uninstall\{$id}_is1", "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\{$id}_is1", "HKCU:\$Uninstall\{$id}_is1") }
foreach ($id in $Ids) { foreach ($k in Keys $id) { if (Test-Path $k) { throw "a stand-in key is left from an earlier run: $k" } } }
$RealKeysBefore = @(foreach ($id in $RealIds) { foreach ($k in Keys $id) { if (Test-Path $k) { $k } } })

# --- The stand-in Setup --------------------------------------------------------------------------------------
$S = Join-Path $Work 'setup'
New-Item -ItemType Directory -Force "$S\iss" | Out-Null
$t = [IO.File]::ReadAllText($Iss)
if (-not $t.Contains($Real)) { throw "$Iss does not name $Real" }
for ($i = 0; $i -lt $RealIds.Count; $i++) { $t = $t.Replace($RealIds[$i], $Ids[$i]).Replace($RealIds[$i].ToLowerInvariant(), $Ids[$i]) }
$t = $t.Replace($Real, $Stand)
if ($Real.Contains("'")) { $t = $t.Replace($Real.Replace("'", "''"), $Stand.Replace("'", "''")) }  # [Code] strings double the apostrophe
foreach ($id in $RealIds) {
  if ($t.ToUpperInvariant().Contains($id.ToUpperInvariant())) { throw "a real AppId is left in the stand-in text: $id" }
  foreach ($d in $Defines) { if ($d.ToUpperInvariant().Contains($id.ToUpperInvariant())) { throw "a define names a real AppId: $d" } }
}
$t = Twin-Iss $t (Join-Path $Work 'twin')
[IO.File]::WriteAllText("$S\iss\installer.iss", $t, $Utf8)
Get-ChildItem -LiteralPath (Split-Path -Parent $Iss) -File | Where-Object { $_.Extension -ne '.iss' } | ForEach-Object { Copy-Item -LiteralPath $_.FullName "$S\iss\$($_.Name)" }
# MW3's and PM's .iss read their known-files table from ..\package (2026-11-29): it comes along.
$pk = Join-Path (Split-Path -Parent (Split-Path -Parent $Iss)) 'package\known-files.txt'
if (Test-Path -LiteralPath $pk) { New-Item -ItemType Directory -Force "$S\package" | Out-Null; Copy-Item -LiteralPath $pk "$S\package\known-files.txt" }
$ErrorActionPreference = 'Continue'
$said = & $Iscc @(@('/Qp', "/O$S\out", "/DDist=$Dist") + $Defines + @("$S\iss\installer.iss")) 2>&1
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE) { $said | ForEach-Object { Log "  iscc: $_" }; throw "iscc failed ($LASTEXITCODE)" }
$Setup = (Get-ChildItem -LiteralPath "$S\out" -Filter *.exe | Select-Object -First 1).FullName
Log "standard user: '$Stand', AppIds $($Ids -join ', '); built $Setup"

$Record = Join-Path $env:APPDATA 'BattleTech\battletech-root.txt'
$RecordHad = Test-Path -LiteralPath $Record
if ($RecordHad) { Copy-Item -LiteralPath $Record (Join-Path $Work 'saved-root.txt') }
$UserDir = Join-Path $env:APPDATA "BattleTech\$Real"
function User-Listing() {
  if (-not (Test-Path -LiteralPath $UserDir)) { return "$UserDir absent" }
  return ((@(Get-ChildItem -LiteralPath $UserDir -Recurse -Force -ErrorAction SilentlyContinue | ForEach-Object { '{0} {1} {2}' -f $_.FullName, $(if ($_.PSIsContainer) { 'dir' } else { $_.Length }), $_.LastWriteTimeUtc.Ticks })) -join "`n")
}
$UserBefore = User-Listing
$RootAll = Join-Path $env:ProgramFiles 'BattleTech'
$RootHad = Test-Path -LiteralPath $RootAll

$fails = 0
function Check([string]$name, [bool]$ok) { if ($ok) { Log "    ok    $name" } else { $script:fails++; Log "    FAIL  $name" } }
function Users-Modify([string]$p) { return ((& icacls $p) -join "`n") -match 'BUILTIN\\Users:(\([A-Z]+\))*\(M\)' }
function Outside([string]$app) {  # {app} outside install\, video\ and music\: path, size, time
  $skip = $Writable | ForEach-Object { (Join-Path $app $_).ToLowerInvariant() }
  return ((@(Get-ChildItem -LiteralPath $app -Recurse -Force -ErrorAction SilentlyContinue | Where-Object {
    $f = $_.FullName.ToLowerInvariant(); -not ($skip | Where-Object { $f -eq $_ -or $f.StartsWith("$_\") })
  } | ForEach-Object {  # a folder by name only: NTFS updates folder times lazily after the Setup (seen 11-29)
    if ($_.PSIsContainer) { '{0} dir' -f $_.FullName.Substring($app.Length) } else { '{0} {1} {2}' -f $_.FullName.Substring($app.Length), $_.Length, $_.LastWriteTimeUtc.Ticks }
  }) | Sort-Object) -join "`n")
}
function Sub([string[]]$a) { return @($a | ForEach-Object { $_.Replace('{copy}', $script:Copy).Replace('{wd}', $script:Wd) }) }

function Watch-Row([string]$when) {
  $d = @(Watch-Diff $script:WatchBefore (Watch-Lines $Ids))
  Check "no real place changed ($when)" ($d.Count -eq 0)
  foreach ($l in ($d | Select-Object -First 20)) { Log "      $l" }
}
$script:WatchBefore = Watch-Lines $Ids
$App = $null
try {
  # --- The all-users install (elevated, as a player's Setup run) ----------------------------------------------
  $log = Join-Path $Work 'setup.log'
  $p = Start-Process -FilePath $Setup -ArgumentList "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /ALLUSERS /LOG=`"$log`"" -PassThru
  if (-not $p.WaitForExit(600000)) { Stop-Process -Id $p.Id -Force; throw 'the Setup ran past 600 s' }
  Start-Sleep -Seconds 2
  $key = @(foreach ($id in $Ids) { $k = "HKLM:\$Uninstall\{$id}_is1"; $w = "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\{$id}_is1"; foreach ($x in $k, $w) { if (Test-Path $x) { $x } } }) | Select-Object -First 1
  if (-not $key) { throw "the Setup (exit $($p.ExitCode)) registered no stand-in AppId for all users" }
  $App = (Get-ItemProperty $key).'Inno Setup: App Path'.TrimEnd('\')
  Log "  installed for all users (exit $($p.ExitCode)): $App"
  Watch-Row 'the install'
  if (-not $App.Contains($Stand) -or -not $App.StartsWith($env:ProgramFiles)) { throw "{app} is not the stand-in's, under Program Files: $App" }
  $script:Wd = Join-Path $Work 'wd'
  New-Item -ItemType Directory -Force $script:Wd | Out-Null
  $script:Copy = ''
  if ($GameCopy) { $script:Copy = Join-Path $Work 'copy'; Copy-Item -Recurse -LiteralPath $GameCopy $script:Copy }
  $copyCount = if ($script:Copy) { @(Get-ChildItem -LiteralPath $script:Copy -Recurse -File).Count } else { 0 }

  # --- The token, and what it can write -----------------------------------------------------------------------
  Log '  the token'
  $null = Start-Restricted "$env:windir\System32\whoami.exe" @('/groups', '/fo', 'csv') $Work 'whoami' 60
  $adm = @($RestrictedOut -split "`r?`n" | Where-Object { $_.Contains('S-1-5-32-544') })
  Check 'Administrators is deny-only' ($adm.Count -eq 1 -and $adm[0] -match 'deny only')
  Check 'Medium integrity' ($RestrictedOut.Contains('S-1-16-8192') -and -not $RestrictedOut.Contains('S-1-16-12288'))
  $probe = Join-Path $App 'standard-user-probe.txt'
  $null = Start-Restricted "$env:windir\System32\cmd.exe" @() $Work 'probe-app' 60 ('/c ' + "echo x> `"$probe`"")
  Check 'break: it cannot write a file in {app}' (-not (Test-Path -LiteralPath $probe))
  $sib = Join-Path $App 'install.new'
  $null = Start-Restricted "$env:windir\System32\cmd.exe" @() $Work 'probe-new' 60 ('/c ' + "mkdir `"$sib`"")
  Check 'break: it cannot make {app}\install.new (the old staging)' (-not (Test-Path -LiteralPath $sib))
  $inside = Join-Path $App 'install\standard-user-probe.txt'
  $null = Start-Restricted "$env:windir\System32\cmd.exe" @() $Work 'probe-install' 60 ('/c ' + "echo x> `"$inside`"")
  Check 'it can write in {app}\install (the Setup''s users-modify)' (Test-Path -LiteralPath $inside)
  if (Test-Path -LiteralPath $inside) { Remove-Item -LiteralPath $inside -Force }
  foreach ($x in $probe, $sib) { if (Test-Path -LiteralPath $x) { Remove-Item -LiteralPath $x -Recurse -Force } }

  # --- The first setup, as the standard user ------------------------------------------------------------------
  $before = Outside $App
  $env:SDL_VIDEODRIVER = 'dummy'; $env:SDL_AUDIODRIVER = 'dummy'
  $setNames = @()
  foreach ($kv in $SetEnv) {
    $at = $kv.IndexOf('='); $name = $kv.Substring(0, $at); $value = @(Sub @($kv.Substring($at + 1)))[0]  # @( ): one string back would index its first letter
    [Environment]::SetEnvironmentVariable($name, $value, 'Process'); $setNames += $name
    Log "  env $name=$value"
  }
  $argv = Sub $Ask
  Log "  first setup: $Exe $($argv -join ' ')"
  $code = Start-Restricted (Join-Path $App $Exe) $argv $App 'first-setup' 1800
  Log "    exit $code; said: $((($RestrictedOut -replace '\s+', ' ').Trim()) | ForEach-Object { $_.Substring(0, [Math]::Min(400, $_.Length)) })"
  Check 'the first setup exits ready (0)' ($code -eq 0)
  $after = Outside $App
  Check "nothing in {app} outside $($Writable -join ', ') changed" ($after -eq $before)
  if ($after -ne $before) { Log "    before:`n$before`n    after:`n$after" }
  $inst = Join-Path $App 'install'
  $one = @(Get-ChildItem -LiteralPath $inst -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.DirectoryName -ne $inst } | Select-Object -First 1)
  if (-not $one.Count) { $one = @(Get-ChildItem -LiteralPath $inst -File -ErrorAction SilentlyContinue | Select-Object -First 1) }
  Log "    icacls {app}\install: $(((& icacls $inst) | Where-Object { $_ -match '\S' } | ForEach-Object { $_.Trim() }) -join ' ; ')"
  Check '{app}\install keeps BUILTIN\Users (M)' (Users-Modify $inst)
  # Settled 2026-11-29: in an all-users install a standard user takes the user folder for their copy (every game since 1.8.5).
  if ($UserFolder -or -not ($InstallFolder -or $EitherFolder)) {
    Check '{app}\install left empty (the user folder used)' (-not @(Get-ChildItem -LiteralPath $inst -Force -ErrorAction SilentlyContinue).Count)
  } elseif ($EitherFolder -and -not @(Get-ChildItem -LiteralPath $inst -Force -ErrorAction SilentlyContinue).Count) {
    Log '    ok    {app}\install left empty (the user-folder fallback; passes under -EitherFolder)'
  } else {
  Check "a file in it keeps BUILTIN\Users (M)$(if ($one.Count) { ": $($one[0].FullName.Substring($inst.Length))" })" ($one.Count -and (Users-Modify $one[0].FullName))
  if ($copyCount) { Check "{app}\install holds the copy's $copyCount files" (@(Get-ChildItem -LiteralPath $inst -Recurse -File).Count -ge $copyCount) }
  }
  if ($StatusArgs.Count) {
    $null = Start-Restricted (Join-Path $App $Exe) (Sub $StatusArgs) $App 'status' 300
    Check 'the status (as the standard user) says ready' ($RestrictedOut -match '"state":\s*"ready"')
  }
  Remove-Item Env:\SDL_VIDEODRIVER, Env:\SDL_AUDIODRIVER -ErrorAction SilentlyContinue
  foreach ($name in $setNames) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }
} catch {
  $fails++; Log "    FAIL  $($_.Exception.Message)"
} finally {
  # --- Clean: the stand-in uninstalled, its folder and keys gone, the record put back -------------------------
  foreach ($id in $Ids) {
    foreach ($k in Keys $id) {
      if (-not (Test-Path $k)) { continue }
      $u = ((Get-ItemProperty $k).UninstallString).Trim('"')
      if (Test-Path -LiteralPath $u) { Start-Process -FilePath $u -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -Wait | Out-Null }
      for ($i = 0; $i -lt 60 -and (Test-Path $k); $i++) { Start-Sleep -Milliseconds 500 }
      if (Test-Path $k) { Remove-Item $k -Recurse -Force }
    }
  }
  Watch-Row 'after the uninstall, before any put-back'
  if ($App -and $App.Contains($Stand) -and (Test-Path -LiteralPath $App)) { Remove-Item -LiteralPath $App -Recurse -Force }
  if (-not $RootHad -and (Test-Path -LiteralPath $RootAll) -and -not @(Get-ChildItem -Force -LiteralPath $RootAll).Count) { Remove-Item -LiteralPath $RootAll }
  foreach ($d in [Environment]::GetFolderPath('CommonPrograms'), [Environment]::GetFolderPath('CommonDesktopDirectory'), [Environment]::GetFolderPath('Programs'), [Environment]::GetFolderPath('DesktopDirectory')) {
    Get-ChildItem -LiteralPath $d -Recurse -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name.Contains($Stand) } |
      Sort-Object { $_.FullName.Length } -Descending | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
  }
  if ($RecordHad) { Copy-Item -LiteralPath (Join-Path $Work 'saved-root.txt') $Record -Force } elseif (Test-Path -LiteralPath $Record) { Remove-Item -LiteralPath $Record -Force }
}
Check 'the real user folder unchanged' ((User-Listing) -eq $UserBefore)
$RealKeysAfter = @(foreach ($id in $RealIds) { foreach ($k in Keys $id) { if (Test-Path $k) { $k } } })
Check 'no real AppId key added or removed' (($RealKeysAfter -join ',') -eq ($RealKeysBefore -join ','))
Log ("standard user {0}: {1}" -f $Real, $(if ($fails) { "FAIL ($fails)" } else { 'PASS' }))
exit $(if ($fails) { 1 } else { 0 })
