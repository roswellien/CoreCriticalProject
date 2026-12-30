@echo off
rem A release's packages on Windows (docs/release.md): MechWarrior 3 from a vX.Y.Z tag on main, Pirate's Moon from a
rem pm-vX.Y.Z tag on pm, MechWarrior 1 Remake from an mw1-vX.Y.Z tag on mw1, each built in a clean worktree of its own;
rem then, in build-pkg\dist\windows\ (no launcher, 2026-11-29: only the hub's release carries launchers, and launchers
rem in MW3 1.8.x look for updates here too):
rem   Mech3-Setup-<v>.exe and Mech3-<v>-win64.zip               mw3: MechWarrior 3's own download (and byte copies
rem                                                             under the old names: old_names.txt)
rem   Mech3-PM-Setup-<pm v>.exe and Mech3-PM-<pm v>-win64.zip   mw3pm alone (branch pm's own package; byte copies
rem                                                             under its old names: old_names.txt)
rem   Mech1-Remake-<v>-win64.zip                                 mw1 and mw1data\ (mw1\tools\package on mw1), with a third ref
rem   Mech1-Remake-Setup-<v>.exe                                 its installer, when that ref's script makes one (from 1.1.0)
rem   and each zip's <zip>-portable.zip                         the same with portable.txt, for people (never an updater's:
rem                                                             no catalog, recipe or old name; docs/windows.md, Packaging)
rem and their SHA256SUMS (tools\package\sums.py; again over every platform's files once collected).
rem Usage: tools\package\combined.cmd <main ref> <pm ref> [<mw1 ref>]   e.g. v1.3.0 pm-v1.2.4 mw1-v1.0.7
rem The worktrees are build-pkg\main, build-pkg\pm and build-pkg\mw1 (ours, replaced each run); deps\ is joined into each.
setlocal
cd /d "%~dp0\..\.."
set ROOT=%CD%
if "%~2"=="" (echo Usage: tools\package\combined.cmd ^<main ref^> ^<pm ref^> & exit /b 2)
set W=%ROOT%\build-pkg
set OUT=%W%\dist\windows
if not exist "%W%" mkdir "%W%"
call :worktree main %1 || exit /b 1
call :worktree pm %2 || exit /b 1
if not "%~3"=="" call :worktree mw1 %3 || exit /b 1
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%" || exit /b 1

rem Pirate's Moon alone (pm's own script), which also leaves mw3pm.exe built.
pushd "%W%\pm" || exit /b 1
call tools\windows\package.cmd || (popd & exit /b 1)
popd
copy /y "%W%\pm\build-win\dist\Mech3-PM-Setup-*.exe" "%OUT%\" >nul || exit /b 1
copy /y "%W%\pm\build-win\dist\Mech3-PM-*-win64.zip" "%OUT%\" >nul || exit /b 1
copy /y "%W%\pm\build-win\dist\Mech3-PM-*-win64-portable.zip" "%OUT%\" >nul || exit /b 1

rem MechWarrior 1 Remake alone, when asked for (its own script on mw1, beside pm's untouched ones).
if not "%~3"=="" (
  pushd "%W%\mw1" || exit /b 1
  call mw1\tools\package\package.cmd || (popd & exit /b 1)
  popd
  copy /y "%W%\mw1\build-mw1-win\dist\Mech1-Remake-*-win64.zip" "%OUT%\" >nul || exit /b 1
  copy /y "%W%\mw1\build-mw1-win\dist\Mech1-Remake-*-win64-portable.zip" "%OUT%\" >nul || exit /b 1
  copy /y "%W%\mw1\build-mw1-win\dist\Mech1-Remake-Setup-*.exe" "%OUT%\" >nul || exit /b 1
)

rem MechWarrior 3 alone.
pushd "%W%\main" || exit /b 1
set MW3_PKG_STEM=Mech3
call tools\windows\package.cmd || (popd & exit /b 1)
set MW3_PKG_STEM=
popd
copy /y "%W%\main\build-win\dist\Mech3-Setup-*.exe" "%OUT%\" >nul || exit /b 1
copy /y "%W%\main\build-win\dist\Mech3-*-win64.zip" "%OUT%\" >nul || exit /b 1
copy /y "%W%\main\build-win\dist\Mech3-*-win64-portable.zip" "%OUT%\" >nul || exit /b 1
rem Every program in the Windows zips carries the UTF-8 code page in its manifest (tools\package\code_page.py).
python tools\package\code_page.py "%OUT%" || exit /b 1
python tools\package\old_names.py "%OUT%" || exit /b 1
python tools\package\sums.py "%OUT%" || exit /b 1
python tools\package\old_names.py --check "%OUT%" || exit /b 1
dir /b "%OUT%"
exit /b 0

rem A clean worktree at the ref in build-pkg\<name>: an earlier one of ours removed first (only these two paths),
rem deps\ (the SDL, FFmpeg and libarchive builds package.cmd reads) joined in.
:worktree
set DIR=%W%\%1
if exist "%DIR%" (
  if exist "%DIR%\deps" rmdir "%DIR%\deps"
  git worktree remove --force "%DIR%" || (echo %DIR% is not a worktree of ours: remove it yourself. & exit /b 1)
)
git worktree prune
git worktree add --detach "%DIR%" %2 >nul || exit /b 1
git -C "%DIR%" submodule update --init --quiet || exit /b 1
if exist "%ROOT%\deps" mklink /J "%DIR%\deps" "%ROOT%\deps" >nul || exit /b 1
for /f "usebackq delims=" %%v in (`git -C "%DIR%" describe --tags --always --dirty`) do echo %1: %%v
exit /b 0
