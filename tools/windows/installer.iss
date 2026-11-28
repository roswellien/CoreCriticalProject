; The Windows installer for players (docs/windows.md, Packaging): Inno Setup
; (jrsoftware.org, free), built by tools\windows\package.cmd from the
; package folder it has just made:
;   iscc /DAppVersion=<git describe> /DDist=<the package folder> /O<out dir> tools\windows\installer.iss
; It installs to Program Files\MechWarrior 3 Rebuild (MechWarrior 3 alone: Program Files\MechWarrior 3) with a Start-menu
; shortcut (a desktop one ticked by default) and an uninstaller. The game
; writes nothing there: the player's settings, saves, imported movies, music
; and a disc install live in %APPDATA%\BattleTech\MechWarrior 3, which the
; uninstaller leaves alone. No file of the original game is in the installer.

#ifndef AppVersion
  #define AppVersion "dev"
#endif
#ifndef Dist
  #error Give /DDist=<the package folder> (package.cmd does).
#endif
#ifndef Stem
  ; MW3-Rebuild (the combined package, the name the launcher's updater takes) or Mech3 (MechWarrior 3 alone; its
  ; name before 1.8.3, MW3-alone, means the same)
  #define Stem "MW3-Rebuild"
#endif
#if Stem == "Mech3" || Stem == "MW3-alone"
  #define Alone
#endif

; The shortcut's name: BattleTech for the combined package, which holds more than MW3 (2026-11-20), its
; comment naming the games for the Start menu's search; MW3 alone keeps its own name.
#ifdef Alone
  #define Shortcut "MechWarrior 3"
  #define ShortcutComment "MechWarrior 3, rebuilt"
#else
  #define Shortcut "BattleTech"
  #define ShortcutComment "MechWarrior 3, Pirate's Moon and MechWarrior 1, rebuilt"
#endif

; The two AppIds (without braces): /DSharedAppId= and /DAloneAppId= replace them only for the Windows install checks,
; so a check never touches a player's own registration (docs/windows.md, Packaging).
#ifndef SharedAppId
  #define SharedAppId "920C98A6-550D-41A3-839E-540B93B8F40D"
#endif
#ifndef AloneAppId
  #define AloneAppId "8C7000EA-0732-4C93-ACD2-A39F84FC8CCD"
#endif
; Inno's AppId spells a leading { as {{; the old registration's key name ([Code]). Here, as an inline {#...} ends at
; its first }.
#define AloneAppIdSetting "{{" + AloneAppId + "}"
#define SharedAppIdSetting "{{" + SharedAppId + "}"
#define SharedKeyName "{" + SharedAppId + "}_is1"

[Setup]
; The same AppId every version: a new installer upgrades the old install in place. MechWarrior 3 alone has its own
; (2026-11-28), so it and the launcher's Setup no longer install over each other; mw3.exe is its program, and an
; earlier MechWarrior 3 alone (the shared AppId, before 1.8.3) is replaced in its own folder ([Code] below).
#ifdef Alone
AppId={#AloneAppIdSetting}
AppName=MechWarrior 3
AppVerName=MechWarrior 3 {#AppVersion}
DefaultDirName={code:AloneDir}
DefaultGroupName=MechWarrior 3
UninstallDisplayName=MechWarrior 3
  #define Program "mw3.exe"
#else
AppId={#SharedAppIdSetting}
AppName=MechWarrior 3 Rebuild
AppVerName=MechWarrior 3 Rebuild {#AppVersion}
DefaultDirName={autopf}\MechWarrior 3 Rebuild
DefaultGroupName=MechWarrior 3 Rebuild
UninstallDisplayName=MechWarrior 3 Rebuild
  #define Program "mw3launcher.exe"
#endif
AppVersion={#AppVersion}
AppPublisher=MechWarrior 3 Rebuild (a fan project)
AppComments=A rebuild of MechWarrior 3's program; it needs your own copy of the game.
; The folder page every time, an upgrade's too (the default hides it there),
; offering the folder already installed to.
DisableDirPage=no
DisableProgramGroupPage=yes
; Program Files needs administrator rights; a player without them can pick
; "only for me" (the user's own Programs folder) in the first dialog.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
SetupIconFile=mw3.ico
UninstallDisplayIcon={app}\{#Program}
OutputBaseFilename={#Stem}-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
#if FileExists(AddBackslash(Dist) + "LICENSE.txt")
LicenseFile={#Dist}\LICENSE.txt
#endif

[Tasks]
#ifdef Alone
; Replacing an earlier MechWarrior 3 alone ([Code]), its own choice: no desktop icon when it had none.
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Check: KeepDesktopIcon
#else
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
#endif

[Files]
Source: "{#Dist}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

#ifdef Alone
[InstallDelete]
; MechWarrior 3 alone over the combined package: Pirate's Moon's program goes, so the launcher does not offer
; an old one (its settings, %APPDATA%\BattleTech\Pirate's Moon, stay).
Type: files; Name: "{app}\mw3pm.exe"
; and MechWarrior 1 Remake's (its settings and saves, %APPDATA%\MicroProse\MechWarrior 1 Remake until its own move to BattleTech, stay).
Type: files; Name: "{app}\mw1.exe"
Type: filesandordirs; Name: "{app}\mw1data"
Type: files; Name: "{app}\README-MW1.txt"
Type: files; Name: "{app}\THIRD-PARTY-MW1.txt"
#endif

#ifndef Alone
[InstallDelete]
; An earlier version's shortcuts, named MechWarrior 3 before the combined package became BattleTech.
Type: files; Name: "{autoprograms}\MechWarrior 3.lnk"
Type: files; Name: "{autodesktop}\MechWarrior 3.lnk"
#endif

#ifdef LauncherOnly
[InstallDelete]
; The launcher alone over an earlier package that carried the games (1.2.4 and before, or MW3 alone): their
; programs go, so the launcher does not start an old copy beside it; it downloads each game into its own folder
; (docs/launcher.md, Games on demand). Settings, pilots, saves, mods and the copied game files are in %APPDATA% and
; stay.
Type: files; Name: "{app}\mw3.exe"
Type: files; Name: "{app}\mw3import.exe"
Type: files; Name: "{app}\mw3indeo.exe"
Type: files; Name: "{app}\mw3pm.exe"
Type: files; Name: "{app}\mw1.exe"
Type: filesandordirs; Name: "{app}\mw1data"
; Elthial's MechWarrior (1989) port, which earlier packages could carry (opt-in): no package carries it now
; (launcher split b5), so this folder and THIRD-PARTY-MW1989.txt below are removed only for older installs.
Type: filesandordirs; Name: "{app}\MechWarrior1989"
Type: files; Name: "{app}\README-MW1.txt"
Type: files; Name: "{app}\THIRD-PARTY-MW1.txt"
Type: files; Name: "{app}\THIRD-PARTY-MW1989.txt"
Type: files; Name: "{app}\av*.dll"
Type: files; Name: "{app}\sw*.dll"
#endif

[Icons]
; The launcher is the shortcut (mw3.exe beside it has none; 2026-11-02, launcher.md); MechWarrior 3 alone's is mw3.exe.
Name: "{autoprograms}\{#Shortcut}"; Filename: "{app}\{#Program}"; WorkingDir: "{app}"; Comment: "{#ShortcutComment}"
Name: "{autoprograms}\MechWarrior 3 Rebuild - Read me"; Filename: "{app}\README.txt"
Name: "{autodesktop}\{#Shortcut}"; Filename: "{app}\{#Program}"; WorkingDir: "{app}"; Comment: "{#ShortcutComment}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#Program}"; Description: "{cm:LaunchProgram,{#Shortcut}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Only what the installer put in {app}; %APPDATA%\BattleTech\MechWarrior 3 stays.
Type: dirifempty; Name: "{app}"

[Messages]
UninstalledAll=%1 was removed from your computer.%n%nYour settings, pilots and saved games, and any MechWarrior 3 installed from your disc, are kept in %APPDATA%\BattleTech\MechWarrior 3. Delete that folder to remove them too.

#ifdef Alone
[Code]
// An earlier MechWarrior 3 alone (1.8.2 and before) was registered under the launcher's AppId. Its folder holds mw3.exe
// and no mw3pm.exe (the launcher's own install has no mw3.exe; the old combined package had mw3pm.exe). This Setup
// installs into that folder and runs its uninstaller first, so one copy stays and the in-game update's restart of the
// old path starts the new mw3.exe (2026-11-28).
const
  OldKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#SharedKeyName}';
var
  OldDir, OldUninstaller, OldTasks: String;

function InitializeSetup(): Boolean;
var
  Loc, Un: String;
begin
  Result := True;
  if RegQueryStringValue(HKA, OldKey, 'InstallLocation', Loc) and RegQueryStringValue(HKA, OldKey, 'UninstallString', Un) then begin
    Loc := RemoveBackslashUnlessRoot(Loc);
    if FileExists(AddBackslash(Loc) + 'mw3.exe') and not FileExists(AddBackslash(Loc) + 'mw3pm.exe') then begin
      OldDir := Loc;
      OldUninstaller := RemoveQuotes(Un);
      if not RegQueryStringValue(HKA, OldKey, 'Inno Setup: Selected Tasks', OldTasks) then OldTasks := '';
      Log('An earlier MechWarrior 3 alone in ' + OldDir + ': replaced in place.');
    end else
      Log('The launcher''s earlier registration (' + Loc + ') is not MechWarrior 3 alone: left alone.');
  end;
end;

function KeepDesktopIcon(): Boolean;
begin
  Result := (OldDir = '') or (Pos('desktopicon', Lowercase(OldTasks)) > 0);
end;

function AloneDir(Param: String): String;
begin
  if OldDir <> '' then Result := OldDir else Result := ExpandConstant('{autopf}\MechWarrior 3');
end;

// Inno's uninstaller starts a copy of itself and returns at once, so the wait is for its registration and its
// unins*.exe to be gone.
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code, I: Integer;
begin
  Result := '';
  if (OldDir = '') or not FileExists(OldUninstaller) then exit;
  Exec(OldUninstaller, '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '', SW_HIDE, ewWaitUntilTerminated, Code);
  for I := 1 to 240 do begin
    if not RegKeyExists(HKA, OldKey) and not FileExists(OldUninstaller) then break;
    Sleep(250);
  end;
  if RegKeyExists(HKA, OldKey) then
    Result := 'The earlier MechWarrior 3 Rebuild could not be removed. Uninstall it in Settings, Apps, then run this Setup again.'
  else begin
    Sleep(1000);
    Log('The earlier MechWarrior 3 alone was removed.');
  end;
end;
#endif
