# Checks a package folder (tools\windows\package.cmd): every DLL that its
# programs and DLLs import is in the folder or part of Windows (System32, or
# an api-ms-win-* set), the Visual C++ runtime counting as missing unless it
# is in the folder (a player may not have it); and no game file is in it.
# Needs dumpbin (vcvars64). Usage: check_dist.ps1 <folder>
# -Pm: the combined package, mw3pm.exe required too (its DLLs checked as every program's).
# -Mw1: MechWarrior 1 Remake in it too, mw1.exe required; its own mw1data\ (MW1's .zrd screens and the
# image archive packed from its repo's art) is ours, not a game file.
# -LauncherOnly: the combined package since the launcher downloads each game (launcher.md, Games on demand):
# mw3launcher.exe and no game program.
# -Alone: MechWarrior 3 alone (Mech3; MW3-alone before 1.8.3): mw3.exe is the program and no launcher is in it (2026-11-28).
param([Parameter(Mandatory = $true)][string]$Dist, [switch]$Pm, [switch]$Mw1, [switch]$LauncherOnly, [switch]$Alone)
$ErrorActionPreference = 'Stop'
$sys = Join-Path $env:SystemRoot 'System32'
$runtime = '^(vcruntime|msvcp|concrt|vccorlib)\d'
$missing = @()
$folders = @($Dist)
foreach ($folder in $folders) {
  if (-not (Test-Path -LiteralPath $folder)) { continue }
  $here = Get-ChildItem -LiteralPath $folder -File | ForEach-Object { $_.Name.ToLowerInvariant() }
  foreach ($bin in Get-ChildItem -LiteralPath $folder -File | Where-Object { $_.Extension -in '.exe', '.dll' }) {
    $deps = & dumpbin /nologo /dependents $bin.FullName | Where-Object { $_ -match '^\s+(\S+\.dll)\s*$' } |
      ForEach-Object { $Matches[1].ToLowerInvariant() }
    foreach ($d in $deps) {
      if ($here -contains $d) { continue }
      if ($d -match '^(api|ext)-ms-win-') { continue }
      if ($d -notmatch $runtime -and (Test-Path -LiteralPath (Join-Path $sys $d))) { continue }
      $missing += "$($bin.Name) needs $d"
    }
  }
}
# Our free fonts are the only .ttf a package may hold (assets\launcher, assets\fonts); the game's are not.
$ours = 'font.ttf', 'font_body.ttf', 'LiberationSans-Regular.ttf', 'LiberationMono-Regular.ttf', 'Anton-Regular.ttf'
# The launcher's own menu sounds (generated: assets\launcher\README.md), the only .wav a package may hold.
$ourWavs = (Join-Path (Resolve-Path -LiteralPath $Dist).Path 'assets\launcher\click.wav'), (Join-Path (Resolve-Path -LiteralPath $Dist).Path 'assets\launcher\hover.wav')
# By the full path: package.cmd passes the folder relative, the files come back absolute.
$mw1data = (Join-Path (Resolve-Path -LiteralPath $Dist).Path 'mw1data') + [IO.Path]::DirectorySeparatorChar
$game = Get-ChildItem -LiteralPath $Dist -Recurse -File |
  Where-Object { -not ($Mw1 -and $_.FullName.StartsWith($mw1data, [StringComparison]::OrdinalIgnoreCase)) } |
  Where-Object { $_.FullName -notin $ourWavs } |
  Where-Object { $_.Extension -in '.zbd', '.avi', '.fmv', '.m1v', '.zrd', '.wav', '.ogg', '.flac' -or $_.Name -ieq 'mech3.exe' -or
                 ($_.Extension -ieq '.ttf' -and $_.Name -cnotin $ours) }
# The launcher (the main shortcut) and the game it starts.
if ($LauncherOnly) {
  foreach ($exe in 'mw3.exe', 'mw3pm.exe', 'mw1.exe', 'mw3import.exe', 'mw3indeo.exe') {
    if (Test-Path -LiteralPath (Join-Path $Dist $exe)) { $missing += "$exe should not be in the launcher-only package" }
  }
  # FFmpeg is mw3import's, which this package does not carry: the launcher loads none of it.
  Get-ChildItem -LiteralPath $Dist -File -Filter '*.dll' | Where-Object { $_.Name -like 'av*.dll' -or $_.Name -like 'sw*.dll' } |
    ForEach-Object { $missing += "$($_.Name) (FFmpeg's) should not be in the launcher-only package" }
}
if ($Alone) {
  foreach ($exe in 'mw3launcher.exe', 'mw3pm.exe', 'mw1.exe') {
    if (Test-Path -LiteralPath (Join-Path $Dist $exe)) { $missing += "$exe should not be in MechWarrior 3 alone" }
  }
}
$programs = $(if (-not $Alone) { @('mw3launcher.exe') } else { @() }) + $(if (-not $LauncherOnly) { @('mw3.exe') } else { @() }) + $(if ($Pm) { @('mw3pm.exe') } else { @() }) + $(if ($Mw1) { @('mw1.exe') } else { @() })
foreach ($exe in $programs) {
  if (-not (Test-Path -LiteralPath (Join-Path $Dist $exe))) { $missing += "$exe (the program itself)" }
}
# The setup kit's settings file beside mw3.exe (its program_dir; rekit/settings.h): a game's, not the launcher alone's.
if (-not $LauncherOnly -and -not (Test-Path -LiteralPath (Join-Path $Dist 'setup-kit-settings.json'))) { $missing += 'setup-kit-settings.json (the setup kit''s settings, beside mw3.exe)' }
# The game's badge for the in-game menu's header (menu_theme), beside mw3.exe too.
if (-not $LauncherOnly -and -not (Test-Path -LiteralPath (Join-Path $Dist 'badge_mw3.png'))) { $missing += 'badge_mw3.png (the in-game menu''s badge, beside mw3.exe)' }
# The libraries linked into mw3.exe carry no file of their own: their licences must be there (and FreeType, inside
# SDL3_ttf.dll, from build_deps_ttf.cmd).
foreach ($lib in 'libarchive-*', 'zlib-*', 'xz-*', 'imgui', 'rmlui', 'freetype-*', 'SDL3_ttf-*') {
  $dir = Get-ChildItem -LiteralPath (Join-Path $Dist 'licenses') -Directory -Filter $lib -ErrorAction SilentlyContinue
  if (-not $dir -or -not (Get-ChildItem -LiteralPath $dir[0].FullName -File)) { $missing += "licenses\$lib (its licence)" }
}
# No local path or user name in any file (release.md, Privacy; tools/deps/check_paths.py
# on the Mac and Linux): every byte, as ASCII and UTF-16. The public release addresses are allowed:
# github.com/<user>, the updater's api.github.com/repos/<user>, and the backup's (2026-11-22)
# git.owenmorgan.com/<user> and .../api/v1/repos/<user>, its host name included, and the games catalog's
# raw.githubusercontent.com/<user> (2026-11-26, docs/launcher-split.md, b7).
$words = @('/Volumes/', '/Users/', '/home/', 'C:\Users\', 'C:/Users/') +
  @($env:USERNAME, (Split-Path -Leaf $env:USERPROFILE)) | Where-Object { $_ -and $_.Length -ge 4 } | Select-Object -Unique
$rx = [regex](($words | ForEach-Object { [regex]::Escape($_) }) -join '|')
$latin = [Text.Encoding]::GetEncoding(28591)
$public = @('github.com/', 'github.com/repos/', 'raw.githubusercontent.com/', 'git.owenmorgan.com/',
  'git.owenmorgan.com/api/v1/repos/')
$host_ = 'git.owenmorgan.com'
function Test-Public($text, $m) {
  foreach ($p in $public) {
    if ($m.Index -ge $p.Length -and $text.Substring($m.Index - $p.Length, $p.Length) -ieq $p) { return $true }
  }
  # the name inside the backup's own host name
  $from = [Math]::Max(0, $m.Index - $host_.Length)
  $at = $text.IndexOf($host_, $from, [Math]::Min($text.Length - $from, 2 * $host_.Length), [StringComparison]::OrdinalIgnoreCase)
  return ($at -ge 0 -and $at -le $m.Index -and $m.Index + $m.Length -le $at + $host_.Length)
}
$leaks = @()
foreach ($f in Get-ChildItem -LiteralPath $Dist -Recurse -File) {
  $bytes = [IO.File]::ReadAllBytes($f.FullName)
  foreach ($text in $latin.GetString($bytes), [Text.Encoding]::Unicode.GetString($bytes)) {
    $hit = $rx.Matches($text) | Where-Object { -not (Test-Public $text $_) } | Select-Object -First 1
    if ($hit) { $leaks += "$($f.FullName.Substring($Dist.Length)): $($hit.Value)"; break }
  }
}
if ($leaks) { $leaks | ForEach-Object { Write-Host "local path or user name in the package: $_" } }
if ($missing.Count -gt 0) { $missing | ForEach-Object { Write-Host "missing: $_" } }
if ($game) { $game | ForEach-Object { Write-Host "game file in the package: $($_.FullName)" } }
if ($missing.Count -gt 0 -or $game -or $leaks) { exit 1 }
$n = (Get-ChildItem -LiteralPath $Dist -File).Count
Write-Host "check_dist: $n files; every DLL present or Windows'; the linked-in libraries' licences; no game files; no local path or user name"
