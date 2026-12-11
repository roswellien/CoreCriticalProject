# The player's real places, before and after a run that must write none of them (a portable copy's start, a twin):
# twin_safe.ps1's Watch-Lines (the Start menus, desktops, taskbar pins, %APPDATA%\BattleTech, %ProgramData%\BattleTech,
# every Uninstall key), plus %LOCALAPPDATA%'s BattleTech folders (the family folder under Programs, the older games\),
# Documents\My Games, the names one level down in %APPDATA%, %LOCALAPPDATA%, %ProgramData% and Documents (a new folder
# anywhere there), and the registry's software keys by name (HKCU, HKLM and its 32-bit view; a new vendor key), with
# every value under any BattleTech or MicroProse key. Files are read, never changed.
#
#   real_places.ps1 -Out before.txt [-Also <folder>...]     the lines, and their fingerprint (SHA-256 of the file)
#   real_places.ps1 -Before before.txt -After after.txt      what changed; exit 1 on any line
param([string]$Out, [string[]]$Also = @(), [string]$Before, [string]$After)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'twin_safe.ps1')

if ($Before -or $After) {
  $d = Watch-Diff @(Get-Content -LiteralPath $Before) @(Get-Content -LiteralPath $After)
  if ($d.Count) { $d | ForEach-Object { "  $_" }; "real places: $($d.Count) changed"; exit 1 }
  'real places: unchanged'
  exit 0
}
if (-not $Out) { throw 'real_places.ps1: -Out <file>, or -Before and -After' }

$docs = [Environment]::GetFolderPath('MyDocuments')
$lines = @(Watch-Lines -Also (@((Join-Path $env:LOCALAPPDATA 'BattleTech'), (Join-Path $env:LOCALAPPDATA 'Programs\BattleTech'),
                                 (Join-Path $docs 'My Games')) + $Also))
foreach ($d in $env:APPDATA, $env:LOCALAPPDATA, $env:ProgramData, $docs) {
  $lines += @(Get-ChildItem -LiteralPath $d -Force -Name -ErrorAction SilentlyContinue | ForEach-Object { "N $d\$_" })
}
foreach ($root in 'HKCU:\Software', 'HKLM:\SOFTWARE', 'HKLM:\SOFTWARE\WOW6432Node') {
  foreach ($k in Get-ChildItem $root -ErrorAction SilentlyContinue) {
    $lines += "K $root\$($k.PSChildName)"
    if ($k.PSChildName -notmatch '^(BattleTech|MicroProse)$') { continue }
    foreach ($s in @($k) + @(Get-ChildItem $k.PSPath -Recurse -ErrorAction SilentlyContinue)) {
      $p = Get-ItemProperty -LiteralPath $s.PSPath -ErrorAction SilentlyContinue
      foreach ($v in @($p.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' })) { $lines += "V $($s.Name) | $($v.Name) = $($v.Value)" }
    }
  }
}
$lines = @($lines | Sort-Object -Unique)
Set-Content -LiteralPath $Out -Value $lines -Encoding UTF8
$fp = (Get-FileHash -Algorithm SHA256 -LiteralPath $Out).Hash.Substring(0, 20).ToLowerInvariant()
"real places: $($lines.Count) lines, fingerprint $fp"
