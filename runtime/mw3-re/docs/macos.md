# The macOS app

`tools/macos/make_app.sh` makes the release for Mac players:
`build-mac/dist/MechWarrior 3.app` (the app as installed: CFBundleName and
the display name "MechWarrior 3") and
`build-mac/dist/MW3-Rebuild-<git describe>-mac.dmg`. Run from the repo root.
MechWarrior 3 alone (`MW3_PKG_STEM=Mech3`, 2026-11-28) makes two images of
the same signed app: `Mech3-*-mac.dmg` holds the game's folder,
`MechWarrior 3/MechWarrior 3.app`, beside `Read me.txt` and the Applications
link, so the folder dragged to Applications is the game's (the setup kit's
DESIGN.md, Where a game lives); `MW3-alone-*-mac.dmg` is flat (the app at the
root) for released copies' updates (release.md, Old names). An app already
dragged straight into Applications moves itself into
`BattleTech/MechWarrior 3` at its next plain start and starts again from there
(the kit's `move_loose_mac_app_at_start`; a start with arguments, a hidden or
scripted run never moves).
The release form is `tools/macos/make_app.sh --deps` (after
`tools/deps/build_deps.sh mac`, docs/deps.md): universal (arm64, x86_64),
macOS 12 and later, against the libraries built from their release sources
(about 70 s at `CMAKE_BUILD_PARALLEL_LEVEL=4`). Without `--deps` it takes
Homebrew's (this Mac's macOS, arm64 only) and says it is not for release:
THIRD-PARTY.txt describes the `--deps` build.

- A package build (`-DMW3_PACKAGE=ON`, Release, its own tree
  `build-mac-pkg/`): no development copy of the game compiled in.
- `Contents/MacOS/mw3launcher`, the app's executable (the launcher,
  launcher.md, The two programs), and `Contents/MacOS/mw3`, the game it
  starts; every library outside the system, followed through
  the ones those load, copied into `Contents/Frameworks` and every
  reference rewritten to `@rpath/<name>`, with the rpath
  `@executable_path/../Frameworks`. The script stops if any reference is
  left outside the bundle. With `/opt/homebrew` unreadable
  (`sandbox-exec`), the app still starts c1m1; the development build does
  not even load.
- `Contents/Resources`: `mw3.icns` (our placeholder, `make_icon.py`'s
  drawing at each iconset size), the README, `LICENSE.txt`,
  `THIRD-PARTY.txt`, and each bundled library's licence files under
  `licenses/<library>/<source>/` (with `--deps`, from the source trees;
  FreeType's FTL.TXT too), or `licenses/<formula>/` from Homebrew's kegs.
- `Info.plist`: bundle id `com.owenmorgan.mw3rebuild`, the version from
  git, `LSMinimumSystemVersion` from the binary (see below), games
  category.
- Signed and notarized (see Signing, below): every Mach-O, then the app,
  then the DMG. `tools/macos/mw3.entitlements` grants nothing: the app needs
  no exception.

The game's files, settings and saves go to the write dir,
`~/Library/Application Support/BattleTech/MechWarrior 3/`, as for the
development build; with no console, nothing else changes on the Mac (the
terminal shows the output when it is started from one).

## Building it yourself

`tools/macos/install_app.sh` builds the app from source and puts it in
`/Applications` (`~/Applications` when that is not writable; `--to DIR` for
another folder) in one step: it installs whatever Homebrew formulae are
missing (cmake, ninja, sdl3, sdl3_ttf, sdl3_sound, libarchive), runs
`make_app.sh`, and replaces an earlier copy of this app (one with another bundle id is left alone). With the game installed
(mw3.cfg's `install=`, or `--exe path/to/Mech3.exe`), the app's icon is the
player's own Mech3.exe's, read by `tools/macos/exe_icon.py` (its 32x32 image
scaled by nearest neighbour) and the bundle signed ad hoc again; without one
it keeps the placeholder. No game art is in the repo.

Homebrew's libraries can name each other `@rpath/<file>` (libbrotlidec
names libbrotlicommon so): `make_app.sh` finds those beside the library that
loads them, or in Homebrew's lib, and bundles them too. Before that, the app
stopped at launch with "Library not loaded: @rpath/libbrotlicommon.1.dylib".

## Signing (2026-11-26)

Releases are Developer ID signed and notarized from the next one on (every
release before was signed ad hoc, with no identity, and macOS asked once
before the first open). `make_app.sh` does it through the setup kit's
`extern/re-setup-kit/tools/macos/sign_notarize.sh`, the script every game's
build and the launcher's use (the kit's README, Mac signing). It takes the
identity and the notary profile from the environment, so no name or team ID
is ever in the repo: `RE_SIGN_IDENTITY` (the keychain's Developer ID
Application identity, its name or SHA-1) and `RE_NOTARY_PROFILE` (a
`xcrun notarytool store-credentials` profile); the `MW3_SIGN_IDENTITY`,
`MW3_NOTARY_PROFILE` and `MW3_ALLOW_UNSIGNED` names are read too. This
replaces the 2026-10-30 rule (ad hoc, no identity in the signature): the
legal name and team ID appear only in the Developer ID signature of the Mac
packages; nowhere else (release.md, Privacy).

- Signed: every Mach-O inside the app (the libraries, then mw3 and
  mw3import with `mw3.entitlements`), then the app, with the hardened runtime
  and a secure timestamp. Then the DMG.
- Notarized: the DMG, `notarytool submit --wait`; Accepted is stapled to the
  DMG and to the app beside it, `stapler validate`, and `spctl` must say
  "Notarized Developer ID" for both. A rejection prints Apple's log and fails
  the build.
- A build that would not be notarized (no identity, no profile, or the
  profile not in the keychain) is refused before anything is built unless
  `RE_ALLOW_UNSIGNED=1` (development builds; `install_app.sh` sets it). Its
  README.txt keeps the right-click > Open paragraph; a notarized one says it
  opens like any other app (`[notarized]`/`[unsigned]` in
  tools/macos/README.txt, picked by make_app.sh).

## The first open

A notarized app opens like any other. A build that is not (one built with
`install_app.sh`, or any earlier release) is blocked by Gatekeeper on
its first open. The player opens it once by right-click (or Control-click)
> Open > Open, or after a blocked attempt, System Settings > Privacy &
Security > "Open Anyway"; macOS remembers it after that. That build's README
says so. Gatekeeper checks only what carries the quarantine flag (a
browser's download): a game the launcher downloads and installs itself has
none.

## Which macOS it runs on, and Intel Macs

With `--deps` (2026-10-31): **macOS 12 or later, Apple silicon and Intel**.
SDL3 3.4.20, SDL3_ttf 3.2.2 (FreeType 2.14.3 built in, no HarfBuzz) and
SDL3_sound 3.2.0, three libraries in place of Homebrew's ten. Checked: every
binary in the bundle x86_64 + arm64 with minimum 12.0 (`LSMinimumSystemVersion`
12.0), only the bundle's rpath, the signature ad hoc with no team; with
`/opt/homebrew` unreadable (`sandbox-exec`) both slices start c1m1 and run
60 frames (`arch -arm64`, `arch -x86_64` under Rosetta), exit 0. Not yet
run on a real macOS 12 or an Intel Mac. (The bundling follows `@rpath`
names into the prefix; a universal binary's `otool -L` lists each arch under
its own header, and its rpath once per arch.)

## The movies

With `--deps` (2026-10-31) the app carries `mw3import` in `Contents/MacOS`
beside `mw3`, on the minimal FFmpeg 8.1.2 build_deps.sh builds (LGPL 2.1;
four dylibs in `Contents/Frameworks`, their licence files under
`licenses/`, THIRD-PARTY.txt's FFmpeg section with the configure line's
place). The first start converts the movies the way Windows does
(first_run_import.h): SDL's base path in an app is `Contents/Resources`, so
the importer is looked for in `../MacOS` there too. Without `--deps`
(Homebrew's FFmpeg would bring dozens of libraries) there is no importer.

Checked with `/opt/homebrew` unreadable, a fresh write dir and `--import`:
both slices convert all 19 movies (arm64 75 s, x86_64 under Rosetta 104 s)
and then start c1m1; c1m2 then plays its 475 frames in either. The arm64
slice's files are byte for byte the development importer's (Homebrew's
FFmpeg); the x86_64 slice's video differs by 0.1% in size (its FFmpeg has no
hand-written assembly), its sound and index identical.

A stray FFmpeg 7 in `/usr/local/include` (a root-owned install on this Mac)
won over the prefix's `-isystem` headers and gave mw3import another
`AVCodecContext` layout (the decoder's size read as 480x640, "no MPEG-1
encoder"); mw3import takes FFmpeg's headers by `-I`
(`NO_SYSTEM_FROM_IMPORTED`).

The launcher's art goes in `Contents/Resources/assets/launcher` (SDL's base
path). Package builds no longer compile in the source tree's `assets` path
(`MW3_ASSETS_DIR`, development builds only), which had put this Mac's path in
the release binary and found the art there instead of in the app.
