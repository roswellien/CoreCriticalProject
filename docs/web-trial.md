# The campaign in a browser: a feasibility test

The question: can the port run MW3's campaign in a web page, on the player's
own computer, from the player's own MW3 files, with nothing processed on a
server? The page would be static files (the program and the page), so any
static host could serve it.

The answer is yes. A browser build of the port starts, runs the main menu and
the campaign's pilot screen, and loads and plays a mission (c1m1) at the
display's frame rate in headless Chrome. The 3D drawing is a stub in this
test (it counts what the game draws), so the missing pieces are the 3D
renderer, sound, the movies and lasting saves. Each is covered below.

## What was built

- `src/frontend/web/web_main.cpp` (ours): the browser's front end. It sets up
  what `frontend/sdl/mw3_main.cpp` sets up for a plain start (the window,
  input, clock, sound, the 2D host, the engine and the app) without the
  launcher, network, editor, mods screens or movies, and runs the original's
  main loop (`App::run`, 0x0058fd70) as written.
- `src/frontend/web/page/`: the page (`index.html`, `mw3-page.js`) and a
  storage measurement page (`read-test.html`).
- `tools/web_trial/serve.py`: a test server for this machine only (127.0.0.1).
  It serves the page and an MW3 folder, and collects the page's log and
  result.
- CMake: the `mw3web` target, built only under Emscripten.
- The game library and seven of the SDL front end's files build for the
  browser unchanged, apart from the small fixes listed under "Changes to
  shared code".

Build and run:

```sh
emcmake cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-web --target mw3web
python3 tools/web_trial/serve.py --page build-web/web --game <MW3 folder> --out <log dir> --skip video
# then open http://127.0.0.1:8770/index.html
#   ?secs=N        stop after N seconds
#   ?mission=c1m1  straight into a mission, as --mission does
#   ?frames=N      stop after N frames of the mission
#   ?briefing=1    click CAMPAIGN, a pilot and ACCEPT, as --briefing does
#   ?trace=1       log every game file found
```

## Results

Measured in headless Chrome on an Apple M1 Ultra, with MW3 1.2.

| | |
|---|---|
| Program size (release, Asyncify) | 9.9 MB wasm; 3.0 MB gzip, 2.2 MB brotli; 0.2 MB of JS |
| Program size (release, JSPI) | 6.0 MB wasm; 2.1 MB gzip, 1.6 MB brotli |
| Page open to the menu | about 0.9 s |
| Mission load (c1m1, Load state to Core) | 0.7 s |
| Frame rate in the mission | 60 fps (the display's) |
| The game's own time per frame (3D stubbed) | 7.9 ms average with Asyncify, 7.3 ms with JSPI; one 0.4 s first frame |
| What a c1m1 frame asks of the 3D | about 1,000 draw calls and 4,000 vertices; 636 textures (10.6 MB) at load |
| Game files read for the menus | 8 files, 130 MB |
| Game files read for the menus and c1m1 | 25 files, 192 MB of the 406 MB without video |
| Memory in the mission | 69 MB of wasm heap; about 196 MB of JS heap (the game files read, held whole) |

The menu, the pilot screen and the mission's HUD all draw correctly. The
mission prints the same warnings the native build prints (the HUD images the
original never shipped, hud.md section 16; c1's boss turrets with no ground
under them, ai.md).

## How the loop runs

A browser page gets one thread, and the page freezes unless the program hands
that thread back regularly. The original's loop never returns. Rather than
rewriting it around the browser's callbacks, the build lets C++ pause and
resume at the three places where the original also waits:

1. The pump's wait (`WaitMessage`, when the app is inactive).
2. Each present. A Flip waits for the display as well; here it waits for the
   browser's next frame (`requestAnimationFrame`).
3. A game file's first use (below).

All three are FIX (A), in the web front end only. Two toolchain options do
the pausing:

- **Asyncify** works in every browser. It rewrites the program so it can
  unwind and rewind its own stack, which makes the wasm about 65% larger
  (9.9 MB against 6.0 MB) and the game's frame about 7% slower.
- **JSPI** uses the browser's own stack switching. It is smaller and faster,
  but only browsers that have shipped it can run it. The build takes either
  (`-DMW3_WEB_ASYNC=JSPI`), so the page could pick by what the browser
  supports.

Between frames the loop spins through its passes, as it does natively
(millions of passes in a minute), so one core stays busy while the game
runs. A yield on an idle pass, after some milliseconds with no frame, would
let the browser idle; it is left for the real build.

The native builds' main thread has megabytes of stack. Emscripten's default
of 64 KB overflowed during start-up, so the build sets 8 MB.

## Threads, and COOP/COEP

**Not needed.** The game runs on one thread. Two threads of ours (none of
the original's) don't start in a build without threads:

- the slow-load watch (`mech3/load_watch`), which has nothing to watch here;
- the movie shape measurement (`mech3/movie_shape`), which isn't used
  without movies.

Without threads the page needs no cross-origin isolation headers (COOP/COEP),
so it can go on any static host, including those that don't let a site set
headers. A threaded build (the loop in a worker, which would also allow
synchronous reads from browser storage) would need those headers on every
page. Some static hosts can set them; others can't, or only through a
service-worker workaround. The single-thread build avoids the question.

## The file layer

The game's reads all go through the port's path layer (zutl: `find`,
`any_case` and `open`, which every reader uses). One FIX (A) hook there,
`zutl::on_found`, names each file the moment it is found, before it is
opened. It is unset in every other build. In the browser it:

- checks whether the file's bytes are still with the player's folder;
- if they are, pauses the game while the page fetches them and puts them in
  the build's memory file system.

The page lays out the folder's tree at the start with every file empty, so
the game's listings and existence checks see the real tree without reading
anything. In the test, any open of a file whose bytes hadn't come yet counted
as a miss: there were none, on the menus or the mission.

Found paths can arrive with `./` in them (`zbd/./interp.zbd`), so the web
front end normalizes them first.

This test holds each file whole once it is read. soundsH.zbd alone is 89 MB,
read for a handful of sounds. The real build should read ranges instead: the
measurements below show that a 64 KB slice of a file in place costs 0.5 ms.

## Where the player's files live: the two routes

The player's MW3 folder is the only source of game data. Measured for the
1.2 install (714 MB with video, 406 MB without), with the files already in
the system's disk cache. A first read from a slow disk is bounded by that
disk's speed instead.

| Route | Browsers | Setup | Space used | Reading |
|---|---|---|---|---|
| The folder, in place | Chrome, Edge (folder access) | Pick the folder once; the browser keeps the handle and asks again for permission on a later visit unless the player chose to allow it every visit | None | All 714 MB in 0.66 s; a 64 KB slice in 0.5 ms |
| A copy in the browser's private storage (OPFS) | Firefox, Safari (and the others) | Pick or drop the folder once; the page copies it | The copy's size | Copy: 406 MB in 1.7 s, 714 MB in 2.4 s. Read back whole: 0.35 s and 0.55 s |

- **The 307 MB of video can be left out of the copy.** The movies are Indeo
  5, which no browser plays (next section). Leaving them out saves 43% of
  the copy's space and time.
- **The copy can be evicted.** The browser's private storage isn't kept for
  good by default: the test profile reported it as not persisted. The page
  has to ask for lasting storage (`navigator.storage.persist()`). The same
  applies to saves kept there.
- Quota isn't a problem: the test profile offered about 10 GB.
- In place, nothing is stored; the price is the permission prompt on later
  visits.

## Movies

The cutscenes are Indeo 5 AVIs, and browsers have no Indeo decoder. The test
ran without movies (`-nofmv`, and a direct mission start). For the trial:

- Leave them out (above). This test didn't check that the campaign's
  between-mission movies are skipped cleanly when nothing can play them.
  That needs a check before a release.
- Or decode them in the page: FFmpeg has an Indeo 5 decoder that can be
  built to wasm and loaded only when a movie plays.

## Rendering

The 2D frames (menus, the HUD over a mission) are drawn through SDL's
renderer on WebGL. The 3D is the missing piece. The native renderer uses
SDL's GPU API with DXIL, SPIR-V and Metal shaders. SDL's WebGPU backend for
that API exists in SDL's development branch, but not in a release, nor in the
SDL that Emscripten ships (3.4.2). It would also need the shaders in WGSL.

The other way is a WebGL2 implementation of the port's `platform::Render3D`
interface. The interface is small (textures, transformed and lit vertices
drawn with a state, clears, fog color, present) and is already what the
counting stub implements. A c1m1 frame is about 1,000 draws of 4,000
vertices, well within WebGL2. This way works in every current browser, Safari
included, and doesn't wait on SDL.

## Sound, input, saves

- **Sound** was silent in the test. SDL's audio works in browsers through
  Web Audio, which starts only after the player clicks or presses a key on
  the page. Not tested.
- **Input**: the scripted clicks reached the menus through SDL's events.
  Holding the mouse in a mission (SDL's relative mode) needs the browser's
  pointer lock, which also starts only on a click. Some browser shortcuts
  can't be taken over by a page. Not tested beyond the clicks.
- **Saves** went to `/save` in memory for the test and were lost when the
  page closed. Every write goes to one folder (`zutl::set_write_dir`), so a
  lasting save store (that folder kept in the browser's private storage,
  asked to persist, with an export) can be added without touching the
  game's code. This was not part of the test.

## What's left, and how long

Estimates in sittings for one developer, each sitting a piece with its own
checks. They assume the WebGL2 renderer; on SDL's WebGPU backend the
renderer's line depends on when that backend reaches a release.

| Piece | Sittings | What it takes |
|---|---|---|
| WebGL2 Render3D, to a correct c1m1 | 4–5 | The native renderer's states (reversed depth, the blends and shadow multiply, fog, flat shading, alpha modulate, the sharp 2D layer, read-back for shots) as GLSL ES shaders over `platform::Render3D`; then c1m1 shot for shot against the native build |
| Range reads | 2 | Files read in pieces as the game asks, not held whole; or whole files let go once a mission has loaded. Brings the JS heap down from the 196 MB measured |
| Sound and music | 1–2 | The SDL sound output (it already builds for the browser) behind the first click's audio unlock; the music tracks from the player's folder |
| Pointer lock and gamepads | 1–2 | SDL's relative mouse as the browser's pointer lock in a mission, let go on the menus; gamepads through SDL's joystick layer (the browser's Gamepad API) |
| Saves | 2 | The write folder kept in the browser's private storage, asked to persist, written through as the game saves; export and import of the saves as one file |
| The page, with both storage routes | 2–3 | Folder access with its handle remembered (Chrome, Edge), the copy into private storage without video (Firefox, Safari), progress, the install checked as the native build checks it, the plain-words errors; JSPI where the browser has it, else Asyncify |
| Hosting on a static host | 1 | A build that writes the page's files, compressed, with cache headers; published by the repo's CI to a static host, nothing processed on our servers |
| The campaign run through | 1–2 | A whole campaign in the browser: a pilot made, missions won and lost, the between-mission screens, movies skipped cleanly, saves across a reload; the idle yield on spinning passes |

Total to a playable campaign trial: **14 to 19 sittings**. The renderer is
the largest piece and the one that most decides the total.

## Changes to shared code

All are guarded so the native builds are unchanged. The native builds and
the Windows cross-compile still compile the changed files:

- `zutl::on_found` (FIX (A)): the hook above, null-checked, unset outside
  the browser. Tested by `mounts_found_hook_names_each_found_file`.
- `zmth_matrix.cpp`, `app_engine.cpp`: our diagnostic backtraces have no
  frames in the browser, which has no backtrace call.
- `load_watch.cpp`, `movie_shape.cpp`: no thread in a browser build without
  threads (above).
- `zimg_texture.cpp`, `cls_mechlib_json.cpp`, `veh_basic_controls.cpp`: the
  missing `<cstdlib>` includes, which the native standard libraries had been
  pulling in indirectly.

## Not checked

- Any 3D drawing (stubbed), sound, the movies, lasting saves.
- A whole campaign run: the menus through the pilot screen, and a direct
  start into c1m1, were run. The pilot screen's ACCEPT needs a pilot name,
  which the scripted clicks don't type.
- Browsers other than Chrome. The single-thread Asyncify build uses nothing
  Chrome-only.
- Folder access in place through a real folder picker. That needs a person
  at the page, so the reads were measured on the same files handed to a file
  input, which reads them through the same disk-backed path.
- Slow disks, and machines slower than the one measured.
