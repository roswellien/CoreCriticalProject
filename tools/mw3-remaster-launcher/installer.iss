; Core Critical installer. Branding follows the launcher's charcoal/amber art.
; The full private playtest bundles the MW3-RE native runtime; the player
; supplies original game data through the first-run setup flow.
; See docs/public-release-readiness.md before assembling any release payload.

#define MyAppName "Core Critical Launcher"
#ifndef MyAppVersion
#define MyAppVersion "1.0.28-preview"
#endif
#ifndef PublishDirectory
#define PublishDirectory "bin\Release\net8.0-windows\win-x64\publish"
#endif
#ifndef InstallerAppId
#define InstallerAppId "{{6B5D7A9E-3D8B-4C2E-99F1-23F7E5A4B101}"
#endif
#define MyAppPublisher "Core Critical"
#define MyAppURL "https://github.com/roswellien/MW3Recomp"
#define MyAppExeName "Core Critical Launcher.exe"

[Setup]
AppId={#InstallerAppId}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={sd}\Games\Core Critical\Launcher
#ifdef NativePreviewUpgradeOnly
UsePreviousAppDir=no
DisableDirPage=yes
Uninstallable=no
CreateUninstallRegKey=no
#else
UsePreviousAppDir=yes
DisableDirPage=no
#endif
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=no
AllowNoIcons=yes
OutputBaseFilename=corecriticalinstaller-{#MyAppVersion}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern dark includetitlebar hidebevels
WizardBackColor=#141717
WizardImageBackColor=#0F1212
WizardSmallImageBackColor=#141717
WizardImageFile=Assets\Installer\wizard-welcome.png
WizardSmallImageFile=Assets\Installer\wizard-mark.png
WizardImageStretch=yes
WizardSizePercent=120,120
SetupIconFile=Assets\app-icon.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
DisableWelcomePage=no
ArchitecturesInstallIn64BitMode=x64compatible
ArchitecturesAllowed=x64compatible
PrivilegesRequired=lowest
#ifdef WindowsSigning
SignTool=artifact-signing
SignedUninstaller=yes
#endif
OutputDir=dist

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
WelcomeLabel1=Set up Core Critical
#ifdef NativePreviewIncluded
WelcomeLabel2=Install the Core Critical Launcher and MW3-RE runtime.%n%nAfter installation, select your original game files and choose your display and graphics settings.%n%nStart with stock game content, then enable optional packs whenever you want.
#else
WelcomeLabel2=Install or update the Core Critical Launcher.%n%nYour selected game runtime and saved preferences are preserved. Game updates and optional content packs are managed in the launcher.
#endif
FinishedHeadingLabel=Core Critical is ready
FinishedLabel=Open Core Critical to verify your original game files, choose graphics settings, and manage optional content packs.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "addtosteam"; Description: "Add Core Critical Launcher to my Steam library (with custom grid artwork)"; GroupDescription: "Integrations:"; Flags: unchecked

[Files]
#ifdef IncludeModStudio
#ifndef ModToolsWheelInclude
#error IncludeModStudio requires a verified ModToolsWheelInclude
#endif
#ifndef ModToolsMech3axInclude
#error IncludeModStudio requires a verified ModToolsMech3axInclude
#endif
#define ModStudioExcludes ",ModStudio\hostfxr.dll,ModStudio\Core Critical Mod Studio.exe,Tools\PlannerPython\python.exe,Tools\ModTools\games\mw3\mod-tools\studio_bridge.py,Tools\ModTools\tools-version.json,Tools\ModTools\site-packages\*,Tools\ModTools\third-party\mech3ax\*"
#else
#define ModStudioExcludes ",ModStudio\*,Tools\ModTools\*"
#endif
; Publish self-contained and run stage_media_tools.ps1 first (see setup handoff).
; The optional Preparation payload contains tools and metadata, not original
; game files or a precompiled translated game module. Clean Windows remains a gate.
Source: "{#PublishDirectory}\*"; Excludes: "Runtime\*,user\*,hostfxr.dll,Tools\Unshield\unshield.exe,Tools\Unshield\zlib1.dll,Tools\Unshield\LICENSE-unshield.txt,Tools\Unshield\LICENSE-zlib.txt,Tools\Unshield\provenance.json,Tools\Unshield\LOCAL-DEVELOPMENT.txt,NativePreview\*,Planner\*{#ModStudioExcludes}"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; Required explicit entries make missing runtime/extractor staging a compile error.
Source: "{#PublishDirectory}\hostfxr.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\Unshield\unshield.exe"; DestDir: "{app}\Tools\Unshield"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\Unshield\LICENSE-unshield.txt"; DestDir: "{app}\Tools\Unshield"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\Unshield\LICENSE-zlib.txt"; DestDir: "{app}\Tools\Unshield"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\Unshield\provenance.json"; DestDir: "{app}\Tools\Unshield"; Flags: ignoreversion
#ifdef IncludeModStudio
; The wildcard Excludes entry "hostfxr.dll" has no folder prefix, so Inno drops
; ModStudio\hostfxr.dll too. Listing it and the Mod Studio executable explicitly
; keeps them in the installer and turns a missing publish into a compile error.
Source: "{#PublishDirectory}\ModStudio\hostfxr.dll"; DestDir: "{app}\ModStudio"; Flags: ignoreversion
Source: "{#PublishDirectory}\ModStudio\Core Critical Mod Studio.exe"; DestDir: "{app}\ModStudio"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\PlannerPython\python.exe"; DestDir: "{app}\Tools\PlannerPython"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\ModTools\games\mw3\mod-tools\studio_bridge.py"; DestDir: "{app}\Tools\ModTools\games\mw3\mod-tools"; Flags: ignoreversion
Source: "{#PublishDirectory}\Tools\ModTools\tools-version.json"; DestDir: "{app}\Tools\ModTools"; Flags: ignoreversion
; Every verified wheel member is copied explicitly without changing upstream signatures.
#include ModToolsWheelInclude
; The pinned Mech3AX files (programs, LICENSE, README, source ZIP, notices, NOTICE.txt)
; are copied explicitly too, so a missing staged file is a compile error.
#include ModToolsMech3axInclude
#endif
#ifndef NativePreviewIncluded
; A launcher-only upgrade preserves the installed native-runtime delivery marker.
Source: "launcher-installation.json"; DestDir: "{app}"; Flags: onlyifdoesntexist
#endif
; Default asset and font directories
Source: "Assets\*"; Excludes: "Installer\*"; DestDir: "{app}\Assets"; Flags: ignoreversion recursesubdirs createallsubdirs

#ifdef NativePreviewUpgradeOnly
; Keep the existing delivery marker and write the descriptor after its pinned files.
Source: "{#PublishDirectory}\NativePreview\*"; Excludes: "runtime.json"; DestDir: "{app}\NativePreview"; Flags: ignoreversion recursesubdirs; Check: HasBundledMw3Re
Source: "{#PublishDirectory}\NativePreview\runtime.json"; DestDir: "{app}\NativePreview"; Flags: ignoreversion; Check: HasBundledMw3Re
#elif defined(NativePreviewIncluded)
; MW3-RE native runtime
Source: "{#PublishDirectory}\NativePreview\*"; DestDir: "{app}\NativePreview"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#PublishDirectory}\NativePreview\runtime.json"; DestDir: "{app}\NativePreview"; Flags: ignoreversion
Source: "launcher-mw3re-installation.json"; DestDir: "{app}"; DestName: "launcher-installation.json"; Flags: ignoreversion
#endif

; The launcher update also repairs the existing installation's planner.
Source: "{#PublishDirectory}\Planner\mw3_re_launch.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\build_stock_headlights.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\prepared_skin_packs.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\prepared_mech_packs.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\content_capabilities.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\native_assets.py"; DestDir: "{app}\Planner"; Flags: ignoreversion
Source: "{#PublishDirectory}\Planner\legacy_content_capabilities.json"; DestDir: "{app}\Planner"; Flags: ignoreversion

#ifndef NativePreviewUpgradeOnly
[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
#ifdef IncludeModStudio
Name: "{group}\Core Critical Mod Studio"; Filename: "{app}\ModStudio\Core Critical Mod Studio.exe"
#endif
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[InstallDelete]
#ifndef IncludeModStudio
Type: files; Name: "{group}\Core Critical Mod Studio.lnk"
#endif
; Retire only the old installer-owned application files and shortcuts. The
; AppId, installation directory and external user data store remain stable.
Type: files; Name: "{app}\MW3RemasterLauncher.exe"
Type: files; Name: "{app}\MW3RemasterLauncher.dll"
Type: files; Name: "{app}\MW3RemasterLauncher.deps.json"
Type: files; Name: "{app}\MW3RemasterLauncher.runtimeconfig.json"
Type: files; Name: "{autodesktop}\Core Critical.lnk"
Type: files; Name: "{autoprograms}\Core Critical\Core Critical.lnk"
#ifdef NativePreviewIncluded
; MW3-RE replaces the old precompiled Remaster runtime, which must not stay installed
; or launchable after an upgrade; the installer-owned Runtime folder is removed.
Type: filesandordirs; Name: "{app}\Runtime"
Type: filesandordirs; Name: "{app}\NativePreview"
Type: filesandordirs; Name: "{app}\Planner"
Type: files; Name: "{app}\Preparation\initial.mw3update"
Type: files; Name: "{app}\Preparation\initial.zip"
#endif

[Run]
Filename: "{app}\{#MyAppExeName}"; Parameters: "--setup-game"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

#endif

[Code]
#ifdef NativePreviewUpgradeOnly
function HasBundledMw3Re: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\NativePreview\runtime.json'));
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not WizardSilent or (ExpandConstant('{param:DIR|}') = '') or
     not FileExists(ExpandConstant('{app}\launcher-installation.json')) or
     not FileExists(ExpandConstant('{app}\{#MyAppExeName}')) then
    Result := 'Apply this upgrade from an existing Core Critical installation.';
end;
#else
const
  STUDIO_INVALID_FILE_ATTRIBUTES = -1;
  STUDIO_FILE_ATTRIBUTE_DIRECTORY = $10;
  STUDIO_FILE_ATTRIBUTE_REPARSE_POINT = $400;
  STUDIO_ERROR_FILE_NOT_FOUND = 2;
  STUDIO_ERROR_PATH_NOT_FOUND = 3;
  STUDIO_ERROR_ALREADY_EXISTS = 183;
  STUDIO_BACKUP_MAX_ATTEMPTS = 100;

function GetFileAttributesW(lpFileName: String): Integer;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function CreateDirectoryW(lpPathName: String; lpSecurityAttributes: Integer): Integer;
  external 'CreateDirectoryW@kernel32.dll stdcall';

function MoveFileExW(lpExistingFileName: String; lpNewFileName: String; dwFlags: Integer): Integer;
  external 'MoveFileExW@kernel32.dll stdcall';

function InspectStudioDirectoryPath(const Path, LabelName: String; var Exists: Boolean; var ErrorMsg: String): Boolean;
var
  Attrs: Integer;
  LastErr: Integer;
begin
  Result := False;
  Exists := False;
  ErrorMsg := '';

  Attrs := GetFileAttributesW(Path);
  if Attrs = STUDIO_INVALID_FILE_ATTRIBUTES then
  begin
    LastErr := DLLGetLastError;
    if (LastErr = STUDIO_ERROR_FILE_NOT_FOUND) or (LastErr = STUDIO_ERROR_PATH_NOT_FOUND) then
    begin
      Result := True;
      Exit;
    end;
    ErrorMsg :=
      'Unable to inspect ' + LabelName + ' at "' + Path +
      '" (Win32 error ' + IntToStr(LastErr) + '). Installation was aborted to protect existing files.';
    Exit;
  end;

  if (Attrs and STUDIO_FILE_ATTRIBUTE_REPARSE_POINT) <> 0 then
  begin
    ErrorMsg :=
      'Refusing to proceed because ' + LabelName + ' at "' + Path +
      '" is a symbolic link, junction, or other reparse point. Remove or replace the link and try again.';
    Exit;
  end;

  if (Attrs and STUDIO_FILE_ATTRIBUTE_DIRECTORY) = 0 then
  begin
    ErrorMsg :=
      'Refusing to proceed because ' + LabelName + ' at "' + Path +
      '" is an existing file instead of a directory. Move or rename the file and try again.';
    Exit;
  end;

  Exists := True;
  Result := True;
end;

function CreateExclusiveStudioBackupDir(const AppDir: String; var BackupDir: String; var ErrorMsg: String): Boolean;
var
  Timestamp: String;
  Suffix: Integer;
  CandidateDir: String;
  LastErr: Integer;
begin
  Result := False;
  BackupDir := '';
  ErrorMsg := '';

  Timestamp := GetDateTimeString('yyyymmdd-hhnnss', #0, #0);
  for Suffix := 1 to STUDIO_BACKUP_MAX_ATTEMPTS do
  begin
    CandidateDir := AddBackslash(AppDir) + 'Studio-backup-' + Timestamp + '-' + IntToStr(Suffix);
    if CreateDirectoryW(CandidateDir, 0) <> 0 then
    begin
      BackupDir := CandidateDir;
      Result := True;
      Exit;
    end;

    LastErr := DLLGetLastError;
    if LastErr <> STUDIO_ERROR_ALREADY_EXISTS then
    begin
      ErrorMsg :=
        'Unable to create Studio backup directory "' + CandidateDir +
        '" (Win32 error ' + IntToStr(LastErr) + '). Installation was aborted without modifying existing files.';
      Exit;
    end;
  end;

  ErrorMsg :=
    'Unable to create a unique Studio backup directory inside "' + AppDir +
    '" after ' + IntToStr(STUDIO_BACKUP_MAX_ATTEMPTS) +
    ' attempts (all Studio-backup-' + Timestamp + '-1..100 names already exist). Installation was aborted.';
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  AppDir: String;
  ModStudioDir: String;
  ToolsDir: String;
  ModToolsDir: String;
  BackupDir: String;
  BackupModStudioDir: String;
  BackupModToolsDir: String;
  ErrorMsg: String;
  AppExists: Boolean;
  HasModStudio: Boolean;
  ToolsExists: Boolean;
  HasModTools: Boolean;
  MovedModStudio: Boolean;
  LastErr: Integer;
  RestoreErr: Integer;
begin
  Result := '';

  AppDir := RemoveBackslashUnlessRoot(ExpandConstant('{app}'));
  if AppDir = '' then
  begin
    Result := 'Installation directory is empty. Installation was aborted.';
    Exit;
  end;

  // The installation directory itself may be a junction or symbolic link the user
  // chose; backups and moves stay inside it, so follow the link here. Only the Studio
  // directories that get moved below must not be links.
  AppExists := DirExists(AppDir);
  if (not AppExists) and FileExists(AppDir) then
  begin
    Result :=
      'Refusing to proceed because the installation directory at "' + AppDir +
      '" is an existing file instead of a directory. Move or rename the file and try again.';
    Exit;
  end;

  if not AppExists then
    Exit;

  ModStudioDir := AddBackslash(AppDir) + 'ModStudio';
  if not InspectStudioDirectoryPath(ModStudioDir, 'legacy ModStudio directory', HasModStudio, ErrorMsg) then
  begin
    Result := ErrorMsg;
    Exit;
  end;

  ToolsDir := AddBackslash(AppDir) + 'Tools';
  if not InspectStudioDirectoryPath(ToolsDir, 'Tools directory', ToolsExists, ErrorMsg) then
  begin
    Result := ErrorMsg;
    Exit;
  end;

  HasModTools := False;
  ModToolsDir := AddBackslash(ToolsDir) + 'ModTools';
  if ToolsExists then
  begin
    if not InspectStudioDirectoryPath(ModToolsDir, 'legacy ModTools directory', HasModTools, ErrorMsg) then
    begin
      Result := ErrorMsg;
      Exit;
    end;
  end;

  if (not HasModStudio) and (not HasModTools) then
    Exit;

  if not CreateExclusiveStudioBackupDir(AppDir, BackupDir, ErrorMsg) then
  begin
    Result := ErrorMsg;
    Exit;
  end;

  Log('Created exclusive Studio backup directory: ' + BackupDir);

  MovedModStudio := False;
  if HasModStudio then
  begin
    BackupModStudioDir := AddBackslash(BackupDir) + 'ModStudio';
    if MoveFileExW(ModStudioDir, BackupModStudioDir, 0) = 0 then
    begin
      LastErr := DLLGetLastError;
      Log('Failed to move "' + ModStudioDir + '" to "' + BackupModStudioDir + '" (Win32 error ' + IntToStr(LastErr) + ')');
      Result :=
        'Failed to move "' + ModStudioDir + '" to "' + BackupModStudioDir +
        '" (Win32 error ' + IntToStr(LastErr) +
        '). No existing directories were moved, and the empty backup directory remains at "' + BackupDir + '".';
      Exit;
    end;
    MovedModStudio := True;
    Log('Moved legacy ModStudio directory to: ' + BackupModStudioDir);
  end;

  if HasModTools then
  begin
    BackupModToolsDir := AddBackslash(BackupDir) + 'ModTools';
    if MoveFileExW(ModToolsDir, BackupModToolsDir, 0) = 0 then
    begin
      LastErr := DLLGetLastError;
      Log('Failed to move "' + ModToolsDir + '" to "' + BackupModToolsDir + '" (Win32 error ' + IntToStr(LastErr) + ')');
      if MovedModStudio then
      begin
        if MoveFileExW(BackupModStudioDir, ModStudioDir, 0) <> 0 then
        begin
          Log('Restored ModStudio directory from "' + BackupModStudioDir + '" to "' + ModStudioDir + '"');
          Result :=
            'Failed to move "' + ModToolsDir + '" to "' + BackupModToolsDir +
            '" (Win32 error ' + IntToStr(LastErr) +
            '). ModStudio was restored to "' + ModStudioDir +
            '", and the unused backup directory remains at "' + BackupDir + '".';
        end
        else
        begin
          RestoreErr := DLLGetLastError;
          Log('Failed to restore ModStudio directory from "' + BackupModStudioDir + '" to "' + ModStudioDir + '" (Win32 error ' + IntToStr(RestoreErr) + ')');
          Result :=
            'Failed to move "' + ModToolsDir + '" to "' + BackupModToolsDir +
            '" (Win32 error ' + IntToStr(LastErr) +
            '), and restoring ModStudio to "' + ModStudioDir +
            '" also failed (Win32 error ' + IntToStr(RestoreErr) +
            '). Recover your ModStudio directory from "' + BackupModStudioDir +
            '" (backup directory: "' + BackupDir + '").';
        end;
      end
      else
      begin
        Result :=
          'Failed to move "' + ModToolsDir + '" to "' + BackupModToolsDir +
          '" (Win32 error ' + IntToStr(LastErr) +
          '). The original ModTools directory remains at "' + ModToolsDir +
          '", and the empty backup directory remains at "' + BackupDir + '".';
      end;
      Exit;
    end;
    Log('Moved legacy ModTools directory to: ' + BackupModToolsDir);
  end;

  Log('Backed up legacy Studio directories to: ' + BackupDir);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtosteam') then
      if not Exec(AddBackslash(ExpandConstant('{app}')) + '{#MyAppExeName}',
        '--add-steam --silent', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
        MsgBox('The Steam shortcut could not be added. Exit Steam completely, then open Core Critical and use Settings > System > Add to Steam Library. Your launcher installation is ready.', mbInformation, MB_OK);
end;
#endif
