# Building and running from source

For developers. Players: the downloads and the first start are in the
[README](../README.md).

## Build

Needs CMake 3.20+, a C++17 compiler and, for the program itself, SDL3,
SDL3_ttf and SDL3_sound (macOS: `brew install cmake ninja sdl3 sdl3_ttf
sdl3_sound`; the release builds them from their pinned sources,
[deps.md](deps.md)). `mw3import` also needs FFmpeg's libraries; without
them it is not built and the game is.

```bash
cmake -S . -B build -G Ninja && cmake --build build
./build/mw3tests          # the unit tests
./build/mw3sdltests       # the SDL front end's tests
```

### The test ledger

A test that passed is not run again on the same code (2026-11-27).
`tools/test_ledger.py run build/mw3sdltests --tests a,b --programs mw3,mw3launcher`
builds nothing. It fingerprints the code the test binary and the programs it starts are made from:
- every source, header and library Ninja lists for them;
- the files CMake writes into the build folder while configuring (games.json built in as text, the kit's
  embedded assets), which no build step makes; Windows' version resources stay out;
- the build commands, without the version define;
- the compiler's version.
It skips each named test that already passed on that fingerprint, runs the rest in one process (`MW3_TEST`,
under `tests/differential/run_capped.py`), and adds each `ok` or `FAIL` to the ledger. Without `--tests` it covers
all of the binary's tests. `status` shows what passed on the current code. `--force` runs them anyway; it needs
`--reason "..."`, and its lines are marked forced with that reason. A run without `--tests` (a whole
binary), or one the ledger estimates at 30 minutes or more from each test's last recorded time, is refused unless
it has a `--reason` too; the reason goes on its lines, and every line records the test's time (`secs`). The ledger is `$MW3_TEST_LEDGER`, else the machine's shared one (`KEEP_LEDGER` in the
script), else `test-ledger.jsonl` in the build folder. The data the tests read is in the fingerprint too: every file
under `assets/`, always, and under each `--data` path. The game install (`game/`) is not. It reads Ninja builds
only, and covers the test binaries that take `MW3_TEST`, not the tests ctest runs as CMake scripts.
`tools/test_ledger.py selftest` checks the tool itself.

macOS can leave a crashed process stuck exiting (`ps` state `E`), where no signal ends it and only a reboot clears it.
The runner waits 10 seconds for a test it killed, then prints its pid and "stuck exiting, needs a reboot" and ends with
the same code (124 time, 125 memory, 130 interrupted); the ledger stops reading there, as the stuck process still holds
its output. `python3 tests/differential/test_run_capped.py` checks this with a stand-in child, and the ledger's
self-test with a stand-in runner.

Per platform: [windows.md](windows.md), [macos.md](macos.md),
[linux.md](linux.md). Cutting a release: [release.md](release.md).

## Run

A development build finds the game in `game/mw3-1.2/` (`MW3_GAME_DIR`), or
take any install:

```bash
./build/mw3                              # the launcher, then the game
./build/mw3 path/to/mw3-1.2              # that install, straight to the game
./build/mw3 --mission c1m1               # straight into a mission
./build/mw3 --fly c1                     # a free camera over a mission world
./build/mw3 --original                   # the original's behaviour (bug fixes off)
```

No install? Install it from the disc, with no Windows needed: give
`--install-from` the CD drive, a disc image (`.iso`) or a `.cue`, and the
1.2 patch if you have it. The game is copied into a folder of its own (or
`--install-to DIR`) and remembered; a `.cue`'s CD audio becomes the music.
More in [assets.md](assets.md), Installing from the disc.

```bash
./build/mw3 --install-from /Volumes/MW3 --patch MechWarrior-3_Patch.zip     # the disc, macOS
./build/mw3 --install-from "MechWarrior 3 (USA).cue"                       # a Redump image
```

Music: the original plays CD audio. Rip the disc's tracks to
`music/track02.ogg`, `track03.ogg` and so on (ogg, flac, wav or mp3),
numbered as on the disc. More in [program.md](program.md).

## The differential tests

They run the original x86 code in the Unicorn emulator beside the port.
They need your game files in `game/mw3-1.2/` and Python with Unicorn:

```bash
python3 -m venv .venv && .venv/bin/pip install unicorn
tests/differential/run_all.sh
```

## Layout

- `src/gamez/<module>/`, `src/mech3/`: the rebuild, laid out like the
  original source tree recovered from the executable's debug strings
  ([module-map.md](module-map.md)).
- `src/platform/`, `src/frontend/`: SDL3 in place of Win32, DirectX and MCI.
- `docs/`: how each system works, the evidence, and the open questions.
  [fixes.md](fixes.md) is the technical record of every change.
- `tests/`: unit tests, and the differential tests against the original.
- `tools/`: the analysis scripts, the importer and the package scripts.
