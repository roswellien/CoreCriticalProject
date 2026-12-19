#!/bin/sh
# Builds the Linux package (docs/linux.md, Packaging): an AppImage with mw3,
# mw3import (the movie importer, on FFmpeg's libraries), the launcher's art, the
# read-me and the notices, and the SDL3, SDL3_ttf and SDL3_sound libraries
# they load. Nothing from the game. Its own build tree, build-linux-pkg,
# configured with MW3_PACKAGE (no development copy of the game in the
# programs). Vulkan, X11, Wayland and the audio servers are the system's
# (loaded by SDL at run time), as an AppImage expects.
# Usage: tools/linux/make-appimage.sh [PREFIX] [TOOLS]
#   PREFIX: where SDL3, SDL3_ttf, SDL3_sound and FFmpeg are installed
#           (tools/deps/build_deps.sh linux's build-deps/linux/prefix;
#           default ../prefix); TOOLS: the folder whose appimage-tools/ holds the AppImage
#           tools, pinned and fetched by get_appimage_tools.sh (default ../deps).
# For the combined package (tools/package/combined.sh, docs/release.md):
#   MW3_PKG_PM_BIN=<mw3pm built on pm>  adds Pirate's Moon beside mw3 (its libraries gathered as mw3's)
#   MW3_PKG_MW1_DIR=<mw1's build tree>  adds MechWarrior 1 Remake: mw1 and its mw1data/ beside the launcher
#   MW3_PKG_STEM=<stem>                 the AppImage's name: <stem>-<version>-x86_64.AppImage (default MW3-Rebuild;
#                                       MW3 alone is Mech3 (MW3-alone before 1.8.3), which the launcher's updater never takes)
#   MW3_PKG_KEEP_BUILD=1                reuse build-linux-pkg's build (a second package from it)
#   MW3_PKG_LAUNCHER_ONLY=1             the launcher alone, no game in it: the combined package since the launcher
#                                       downloads each game (2026-11-22; docs/launcher.md, Games on demand)
#   MW3_PKG_CORECRITICAL=1              standalone CoreCritical development preview, with no upstream updates
set -e
cd "$(dirname "$0")/../.."
CORECRITICAL="${MW3_PKG_CORECRITICAL:-}"
BUILD_DIR=build-linux-pkg
if [ -n "$CORECRITICAL" ]; then
  if [ "$CORECRITICAL" != 1 ] || [ -n "${MW3_PKG_PM_BIN:-}${MW3_PKG_MW1_DIR:-}${MW3_PKG_LAUNCHER_ONLY:-}${MW3_PKG_NO_IMPORT:-}${MW3_PKG_KEEP_BUILD:-}" ]; then
    echo "MW3_PKG_CORECRITICAL=1 requires a fresh standalone build with the movie importer." >&2
    exit 1
  fi
  if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
    echo "CoreCritical.AppImage requires a Linux x86-64 builder." >&2
    exit 1
  fi
  BUILD_DIR=build-linux-corecritical-pkg
fi
PREFIX=$(cd "${1:-../prefix}" && pwd)
TOOLS="${2:-../deps}"; mkdir -p "$TOOLS"; TOOLS=$(cd "$TOOLS" && pwd)
TOOLS="$TOOLS/appimage-tools"  # pinned by checksum; downloaded here when missing
sh tools/linux/get_appimage_tools.sh "$TOOLS"
export APPIMAGE_EXTRACT_AND_RUN=1  # no FUSE needed (WSL, containers)
# FFmpeg's libraries from the prefix too (tools/deps/build_deps.sh linux:
# the minimal LGPL build mw3import needs), found through pkg-config.
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

if [ -n "${MW3_PKG_PM_BIN:-}" ] && [ ! -x "$MW3_PKG_PM_BIN" ]; then echo "MW3_PKG_PM_BIN: no program at $MW3_PKG_PM_BIN" >&2; exit 1; fi
if [ -n "${MW3_PKG_MW1_DIR:-}" ] && { [ ! -x "$MW3_PKG_MW1_DIR/mw1" ] || [ ! -f "$MW3_PKG_MW1_DIR/mw1data/zbd/mw1image.zbd" ]; }; then
  echo "MW3_PKG_MW1_DIR: no mw1 and mw1data/zbd/mw1image.zbd in $MW3_PKG_MW1_DIR" >&2; exit 1
fi
# A package without the movie importer is not one to release (v1.0.5's AppImage went out without it: the prefix
# given had SDL and no FFmpeg, and this script went on). So FFmpeg must be in PREFIX, before anything is built;
# MW3_PKG_NO_IMPORT=1 says a package without movies is meant (a quick check, never a release).
if [ -z "${MW3_PKG_NO_IMPORT:-}" ]; then
  for lib in libavformat libavcodec libswscale libavutil; do
    if [ ! -f "$PREFIX/lib/pkgconfig/$lib.pc" ]; then
      echo "make-appimage.sh: no $lib in $PREFIX (no lib/pkgconfig/$lib.pc): mw3import cannot be built, and the package would have no movie importer." >&2
      echo "  PREFIX is tools/deps/build_deps.sh linux's build-deps/linux/prefix (SDL and FFmpeg); MW3_PKG_NO_IMPORT=1 builds without the importer." >&2
      exit 1
    fi
  done
fi
if [ -z "${MW3_PKG_KEEP_BUILD:-}" ]; then rm -rf "$BUILD_DIR"; else rm -rf "$BUILD_DIR/AppDir"; fi
set -- -DMW3_PACKAGE=ON
if [ -n "$CORECRITICAL" ]; then
  set -- "$@" -DMW3_CORE_CRITICAL_LINUX_PREVIEW=ON -DMW3_CORE_CRITICAL_VULKAN=OFF -DMW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES=ON
fi
cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PREFIX" "$@"
if [ -n "$CORECRITICAL" ]; then
  cmake --build "$BUILD_DIR" --target mw3
else
  cmake --build "$BUILD_DIR" --target mw3 mw3launcher
fi
if [ -z "${MW3_PKG_NO_IMPORT:-}" ]; then
  cmake --build "$BUILD_DIR" --target mw3import
  [ -x "$BUILD_DIR/mw3import" ] || { echo "make-appimage.sh: mw3import was not built" >&2; exit 1; }
else
  echo "MW3_PKG_NO_IMPORT: the package has no movie importer (not for release)"
fi

VER=$(git describe --tags --match 'v[0-9]*' --always --dirty 2>/dev/null || echo dev)
APPDIR="$BUILD_DIR/AppDir"
mkdir -p "$APPDIR/usr/bin/assets/launcher/ui" "$APPDIR/usr/share/doc/mw3/licenses"
# The launcher is the AppImage's entry (mw3.desktop's Exec); the game beside it.
LAUNCHER_ONLY="${MW3_PKG_LAUNCHER_ONLY:-}"
if [ -n "$LAUNCHER_ONLY" ] && { [ -n "${MW3_PKG_PM_BIN:-}" ] || [ -n "${MW3_PKG_MW1_DIR:-}" ]; }; then
  echo "MW3_PKG_LAUNCHER_ONLY carries no game: no MW3_PKG_PM_BIN or MW3_PKG_MW1_DIR" >&2; exit 1
fi
# MechWarrior 3 alone (MW3_PKG_STEM=Mech3, or its old name MW3-alone; no other game): mw3 is the entry and there is no launcher in it (the
# launcher is its own package since the split; 2026-11-28).
ALONE=""
if [ "${MW3_PKG_STEM:-}" = "Mech3" ] || [ "${MW3_PKG_STEM:-}" = "MW3-alone" ] && [ -z "${MW3_PKG_PM_BIN:-}${MW3_PKG_MW1_DIR:-}$LAUNCHER_ONLY" ]; then ALONE=1; fi
if [ -n "$CORECRITICAL" ]; then ALONE=1; fi
MAIN=mw3launcher
if [ -n "$ALONE" ]; then MAIN=mw3; fi
EXES=""
if [ -z "$ALONE" ]; then
  cp "$BUILD_DIR/mw3launcher" "$APPDIR/usr/bin/"
  EXES="-e $APPDIR/usr/bin/mw3launcher"
fi
if [ -z "$LAUNCHER_ONLY" ]; then
  cp "$BUILD_DIR/mw3" "$APPDIR/usr/bin/"
  EXES="$EXES -e $APPDIR/usr/bin/mw3"
fi
if [ -x "$BUILD_DIR/mw3import" ] && [ -z "$LAUNCHER_ONLY" ]; then
  cp "$BUILD_DIR/mw3import" "$APPDIR/usr/bin/"
  EXES="$EXES -e $APPDIR/usr/bin/mw3import"
fi
# The combined package: Pirate's Moon beside it (the launcher finds it there, launcher.md).
if [ -n "${MW3_PKG_PM_BIN:-}" ]; then
  cp "$MW3_PKG_PM_BIN" "$APPDIR/usr/bin/mw3pm"
  EXES="$EXES -e $APPDIR/usr/bin/mw3pm"
fi
# MechWarrior 1 Remake, its data beside it (SDL_GetBasePath()/mw1data).
if [ -n "${MW3_PKG_MW1_DIR:-}" ]; then
  cp "$MW3_PKG_MW1_DIR/mw1" "$APPDIR/usr/bin/mw1"
  cp -R "$MW3_PKG_MW1_DIR/mw1data" "$APPDIR/usr/bin/mw1data"
  # Its read-me and notices (mw1/dist on its branch), with mw3-re's in usr/share/doc/mw3.
  mkdir -p "$APPDIR/usr/share/doc/mw3"
  for f in README-MW1.txt THIRD-PARTY-MW1.txt; do
    if [ -f "$MW3_PKG_MW1_DIR/../mw1/dist/$f" ]; then cp "$MW3_PKG_MW1_DIR/../mw1/dist/$f" "$APPDIR/usr/share/doc/mw3/$f"
    else echo "warning: no $f in mw1/dist (an mw1 before its notices): not for release" >&2; fi
  done
  EXES="$EXES -e $APPDIR/usr/bin/mw1"
fi
# The launcher's art (ours): beside the program, where SDL_GetBasePath finds it.
cp assets/launcher/ui/* "$APPDIR/usr/bin/assets/launcher/ui/"
cp assets/launcher/*.png assets/launcher/font.ttf assets/launcher/font_body.ttf assets/launcher/click.wav assets/launcher/hover.wav "$APPDIR/usr/bin/assets/launcher/"
mkdir -p "$APPDIR/usr/bin/assets/fonts" "$APPDIR/usr/share/doc/mw3/licenses/liberation" "$APPDIR/usr/share/doc/mw3/licenses/anton"
cp assets/fonts/*.ttf "$APPDIR/usr/bin/assets/fonts/"
cp assets/fonts/Liberation-OFL.txt "$APPDIR/usr/share/doc/mw3/licenses/liberation/OFL.txt"
cp assets/fonts/Anton-OFL.txt "$APPDIR/usr/share/doc/mw3/licenses/anton/OFL.txt"
mkdir -p "$APPDIR/usr/share/doc/mw3/licenses/saira-condensed"
cp assets/launcher/font-OFL.txt "$APPDIR/usr/share/doc/mw3/licenses/saira-condensed/OFL.txt"
mkdir -p "$APPDIR/usr/share/doc/mw3/licenses/rmlui"
cp third_party/rmlui/LICENSE.txt "$APPDIR/usr/share/doc/mw3/licenses/rmlui/"
cp third_party/rmlui/Include/RmlUi/Core/Containers/LICENSE.txt "$APPDIR/usr/share/doc/mw3/licenses/rmlui/LICENSE-containers.txt"
cp tools/linux/README.txt tools/windows/dist/THIRD-PARTY.txt "$APPDIR/usr/share/doc/mw3/"
[ -f LICENSE ] && cp LICENSE "$APPDIR/usr/share/doc/mw3/LICENSE.txt"
# Each library's licence files: from its source tree when the prefix is
# build_deps.sh's (FFmpeg installs none), else what the prefix installed.
if [ -d "$PREFIX/../work/src" ]; then
  for d in "$PREFIX"/../work/src/*/; do
    n=$(basename "$d"); mkdir -p "$APPDIR/usr/share/doc/mw3/licenses/$n"
    for f in "$d"LICENSE* "$d"COPYING* "$d"LICENSE.txt "$d"docs/LICENSE.TXT "$d"docs/FTL.TXT "$d"docs/GPLv2.TXT; do
      [ -f "$f" ] && cp "$f" "$APPDIR/usr/share/doc/mw3/licenses/$n/"
    done
  done
else
  for lib in SDL3 SDL3_ttf SDL3_sound; do
    mkdir -p "$APPDIR/usr/share/doc/mw3/licenses/$lib"
    find "$PREFIX/share" -ipath "*$lib*" \( -iname "LICENSE*" -o -iname "COPYING*" \) -exec cp {} "$APPDIR/usr/share/doc/mw3/licenses/$lib/" \; 2>/dev/null || true
  done
fi

# The AppImage's own start program and the libfuse in it (LGPL): its notice and licences.
cp -R tools/linux/appimage-runtime "$APPDIR/usr/share/doc/mw3/licenses/appimage-runtime"
# libarchive, zlib and liblzma are linked in: build_deps.sh keeps their licences in the prefix.
[ -d "$PREFIX/share/licenses" ] && cp -R "$PREFIX/share/licenses/." "$APPDIR/usr/share/doc/mw3/licenses/"
# The combined package is named BattleTech in menus (it holds more than MW3; 2026-11-20), found by its
# games' names too (Keywords).
DESKTOP=tools/linux/mw3.desktop
if [ -n "$CORECRITICAL" ]; then
  DESKTOP=tools/linux/corecritical.desktop
elif [ -n "${MW3_PKG_PM_BIN:-}" ] || [ -n "$LAUNCHER_ONLY" ]; then
  mkdir -p "$BUILD_DIR/desktop" && DESKTOP="$BUILD_DIR/desktop/mw3.desktop"
  sed -e 's/^Name=.*/Name=BattleTech/' -e "s/^Comment=.*/Comment=MechWarrior 3, Pirate's Moon and MechWarrior 1 rebuilt, with your own game files/" tools/linux/mw3.desktop > "$DESKTOP"
elif [ -n "$ALONE" ]; then
  mkdir -p "$BUILD_DIR/desktop" && DESKTOP="$BUILD_DIR/desktop/mw3.desktop"
  sed -e 's/^Exec=.*/Exec=mw3/' -e 's/^Keywords=.*/Keywords=MechWarrior;MechWarrior 3;MW3;BattleTech;/' tools/linux/mw3.desktop > "$DESKTOP"
fi
# The libraries they load (SDL's from PREFIX), the desktop entry and icon.
LD_LIBRARY_PATH="$PREFIX/lib:$LD_LIBRARY_PATH" "$TOOLS/linuxdeploy-x86_64.AppImage" --appdir "$APPDIR" $EXES \
  -d "$DESKTOP" -i tools/linux/mw3.png
# Both programs, the launcher as the entry (AppRun follows the desktop file's Exec); MechWarrior 3 alone, mw3 alone.
PROGRAMS="mw3launcher mw3"
if [ -n "$ALONE" ]; then
  PROGRAMS="mw3"
  [ ! -e "$APPDIR/usr/bin/mw3launcher" ] || { echo "a launcher in MechWarrior 3 alone" >&2; exit 1; }
fi
if [ -n "$LAUNCHER_ONLY" ]; then
  PROGRAMS="mw3launcher"
  for p in mw3 mw3pm mw1 mw3import; do [ ! -e "$APPDIR/usr/bin/$p" ] || { echo "$p in the launcher-only AppImage" >&2; exit 1; }; done
fi
[ -n "${MW3_PKG_PM_BIN:-}" ] && PROGRAMS="$PROGRAMS mw3pm"
if [ -n "${MW3_PKG_MW1_DIR:-}" ]; then
  PROGRAMS="$PROGRAMS mw1"
  [ -f "$APPDIR/usr/bin/mw1data/zbd/mw1image.zbd" ] || { echo "no mw1data in the AppDir" >&2; exit 1; }
fi
for p in $PROGRAMS; do [ -x "$APPDIR/usr/bin/$p" ] || { echo "no $p in the AppDir" >&2; exit 1; }; done
grep -qx "Exec=$MAIN" "$APPDIR"/*.desktop || { echo "the AppImage does not start $MAIN" >&2; exit 1; }
# The setup kit's settings file (rekit/settings.h) in the game's program_dir, the AppDir's top ($APPDIR, where the
# menu reads it and the record is), so the record lists it. A game's own: the launcher alone has no in-game menu.
if [ -z "$LAUNCHER_ONLY" ]; then cp assets/setup-kit-settings.json "$APPDIR/setup-kit-settings.json"; fi
# The game's badge for the menu's header (menu_theme in mw3_main.cpp), beside the settings file.
if [ -z "$LAUNCHER_ONLY" ]; then cp assets/launcher/badge_mw3.png "$APPDIR/badge_mw3.png"; fi
# No local path or user name in anything shipped (release.md, Privacy).
python3 -I tools/deps/check_paths.py "$APPDIR" || exit 1
# The record of the AppDir's files for the in-game menu's CHECK MY FILES (the kit's tools/files_manifest.py; the
# games find it at $APPDIR), before the AppImage squashes the folder.
python3 -I extern/re-setup-kit/tools/files_manifest.py "$APPDIR" || exit 1
if [ -z "$LAUNCHER_ONLY" ] && ! grep -q '  setup-kit-settings.json$' "$APPDIR/rebuild-files.sha256"; then
  echo "the record does not list setup-kit-settings.json" >&2; exit 1
fi
if [ -z "$LAUNCHER_ONLY" ] && ! grep -q '  badge_mw3.png$' "$APPDIR/rebuild-files.sha256"; then
  echo "the record does not list badge_mw3.png" >&2; exit 1
fi
mkdir -p "$BUILD_DIR/dist"
OUT="$BUILD_DIR/dist/${MW3_PKG_STEM:-MW3-Rebuild}-$VER-x86_64.AppImage"
if [ -n "$CORECRITICAL" ]; then
  OUT="$BUILD_DIR/dist/CoreCritical.AppImage"
fi
ARCH=x86_64 "$TOOLS/appimagetool-x86_64.AppImage" --runtime-file "$TOOLS/runtime-x86_64" "$APPDIR" "$OUT"
if [ -n "$CORECRITICAL" ]; then
  (cd "$BUILD_DIR/dist"
    git describe --always --dirty > CoreCritical.AppImage.revision
    git rev-parse HEAD >> CoreCritical.AppImage.revision
    sha256sum CoreCritical.AppImage > CoreCritical.AppImage.sha256
  )
fi
echo "$OUT"
