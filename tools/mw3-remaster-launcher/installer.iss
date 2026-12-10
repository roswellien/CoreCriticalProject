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
#define ModStudioExcludes ",ModStudio\hostfxr.dll,ModStudio\Core Critical Mod Studio.exe,Tools\PlannerPython\python.exe,Tools\ModTools\games\mw3\mod-tools\studio_bridge.py,Tools\ModTools\tools-version.json,Tools\ModTools\site-packages\*"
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
; These folders are installer-owned; user projects must live outside the installation.
Type: filesandordirs; Name: "{app}\ModStudio"
Type: filesandordirs; Name: "{app}\Tools\ModTools"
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

[UninstallDelete]
Type: filesandordirs; Name: "{app}\ModStudio"
Type: filesandordirs; Name: "{app}\Tools\ModTools"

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
procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtosteam') then
      if not Exec(AddBackslash(ExpandConstant('{app}')) + '{#MyAppExeName}',
        '--add-steam --silent', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
        MsgBox('The Steam shortcut could not be added. Exit Steam completely, then open Core Critical and use Settings & Steam > Add to Steam Library. Your launcher installation is ready.', mbInformation, MB_OK);
end;
#endif
