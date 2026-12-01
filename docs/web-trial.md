# The campaign in a browser: a feasibility test

The question: can the port run MW3's campaign in a web page, on the player's
own computer, from the player's own MW3 files, with nothing processed on a
server? The page would be static files (the program and the page), so any
static host could serve it.

The answer is yes. A browser build of the port starts, runs the main menu and
the campaign's pilot screen, and loads and plays a mission (c1m1) at the
display's frame rate in headless Chrome. The first test stubbed the 3D
drawing; the WebGL2 renderer has since replaced the stub and draws c1m1 the
same as the native build (Rendering, below). Sound, the movies and lasting
saves are still missing. Each is covered below.

## What was built

- `src/frontend/web/web_main.cpp` (ours): the browser's front end. It sets up
  what `frontend/sdl/mw3_main.cpp` sets up for a plain start (the window,
  input, clock, sound, the 2D host, the engine and the app) without the
  launcher, network, editor, mods screens or movies, and runs the original's
  main loop (`App::run`, 0x0058fd70) as written.
- `src/frontend/web/web_render3d.cpp` (ours): the WebGL2 `platform::Render3D`
  (Rendering, below). The 2D frames go through the native builds'
  `SdlScreen2D`, over this renderer.
- `src/platform/render_record.cpp`, `tools/r3dreplay/` and
  `tests/web/test_render_match.py`: the renderers compared (below).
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
# then open http://127.0.0.1:8770/mech3/
#   ?secs=N        stop after N seconds
#   ?mission=c1m1  straight into a mission, as --mission does
#   ?frames=N      stop after N frames of the mission
#   ?briefing=1    click CAMPAIGN, a pilot and ACCEPT, as --briefing does
#   ?trace=1       log every game file found
#   ?replay=<url>&shots=0,1  a renderer recording played, frames posted back (below)

# The renderers compared (needs build/mw3 and build/mw3r3dreplay too):
python3 tests/web/test_render_match.py --native build --web build-web --game <MW3 folder> --work <scratch dir>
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
| The same, with the WebGL2 renderer | 7.4 ms average with Asyncify, still 60 fps; 637 textures (15.4 MB with their mip levels) |
| What a c1m1 frame asks of the 3D | about 1,000 draw calls and 4,000 vertices; 636 textures (10.6 MB) at load |
| Game files read for the menus | 8 files, 130 MB |
| Game files read for the menus and c1m1 | 25 files, 192 MB of the 406 MB without video, held whole; 45 MB read in pieces since (The file layer) |
| Memory in the mission | 69 MB of wasm heap and about 196 MB of JS heap with files held whole; 100 MB and 12 MB read in pieces |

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
3. A read from a game file that the cache doesn't hold (The file layer).

All three are FIX (A), in the web front end only. Two toolchain options do
the pausing:

- **Asyncify** works in every browser. It rewrites the program so it can
  unwind and rewind its own stack, which makes the wasm about 65% larger
  (9.9 MB against 6.0 MB) and the game's frame about 7% slower.
- **JSPI** uses the browser's own stack switching. It is smaller and faster,
  but only browsers that have shipped it can run it.

Both are built from the same objects: `mw3-jspi.js` (6.2 MB of wasm) and
`mw3.js` (Asyncify, 10.1 MB). The page loads the JSPI build where
`WebAssembly.Suspending` exists, else Asyncify; `?async=jspi|asyncify`
overrides. The test server's `--async` (or `MW3_WEB_ASYNC`) makes the page
load one build whatever the browser has, so every web test runs on either.
All of them pass on both. `tests/web/test_async_web.py` checks the choice:

- Chrome as it is: JSPI.
- With `WebAssembly.Suspending` removed before the page runs: Asyncify.
- `?async=asyncify`: Asyncify.

Each case's files are read right through that build. Breaks, each caught:
always Asyncify fails the first case; always JSPI fails the second (the
JSPI build does not run there).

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

## Hosting

The page is published to GitHub Pages by `.github/workflows/web-trial.yml`
and served at `play.reverse-engineered.com`. Requests go to GitHub; nothing
runs on our own servers.

- **The workflow:** on a push to `main` that touches the code, it builds
  both builds (JSPI and Asyncify) on Ubuntu with a pinned Emscripten (7.0.1,
  emsdk at a fixed commit; the build fails if `emcc` reports another
  version), as a check. Publishing is a run started by hand: Actions, Web
  trial, Run workflow, with "Publish to GitHub Pages" ticked. The SDK is
  cached by its version and emsdk commit. Emscripten's own cache (the SDL3
  and SDL3_ttf ports it builds) is cached apart, by the version and
  `CMakeLists.txt`.
- **What is published:** the game's page at `/mech3/`
  (`play.reverse-engineered.com/mech3/`): exactly ten files in `mech3/`,
  copied by name: `index.html`, `game-folder.js`, `mw3-page.js`, `mw3.js`,
  `mw3.wasm`, `mw3-jspi.js`, `mw3-jspi.wasm`, and the launcher's two fonts
  with their licence, `font.ttf`, `font_body.ttf` and `font-OFL.txt` (The
  page, below). Beside the folder, only the
  site's root page (`src/frontend/web/site/index.html`), which sends
  visitors on to `mech3/` (a meta refresh and a plain link, no script). The
  step fails if either folder holds anything else. No game files: the page
  reads the player's own. The build folder's test page (`read-test.html`)
  stays out.
- **Paths:** the page names everything relative to itself (its scripts,
  the wasm, the test server's `game/`, `files/`, `log` and `result`), so it
  works from any folder. The test server puts it at `/mech3/` as the site
  does (`serve.py --base`), answers only there and at `/` (the root page),
  and lists anything else asked for; the game folder test checks that list
  stays empty and that the root page lands on `/mech3/`.
- **More games later:** one domain points at one Pages site, so another
  game's page is another folder in this same published site (say `mech3pm/`
  from the `pm` branch's build), and the root page becomes a list of them.
  The workflow's copy step and the root page are what change; each game's
  page already works from its own folder.
- **Headers:** none needed (above). Pages serves with gzip and its own
  10-minute cache, for each file apart.
- **The build stamp:** because each file is cached apart, a browser could
  meet a page from one publish and a script from the next (a player who
  came back within ten minutes of a publish saw the new page sit at
  "Loading" with the old scripts). The publishing step stamps the page
  (`tools/web_trial/stamp_page.py`, the commit's first 12 characters):
  `index.html` asks for its scripts and fonts with `?v=<stamp>`, and
  `mw3-page.js` asks for the game's script and wasm with the same one
  (Emscripten's `locateFile`), so one publish's files load together. The
  page itself stays short-cached. `mw3-page.js` also carries the stamp it
  was built with: if it differs from the one it was asked for with (an old
  page cached, a new script served), the page reloads once. The local test
  server serves the unstamped placeholder, which the page takes as it is.
- **The live check** (`tests/web/check_live_web.py --url <page>`): the page
  stamped (with `--stamp`, the one just published) and one stamp on its
  four references; every published file there with that stamp and its type
  (the wasm as `application/wasm`, starting with the wasm magic), and
  `mw3-page.js` of the same build; then (unless `--no-browser`) a fresh
  headless Chrome profile in real time: the start box and its button up
  within 5 s, every script, wasm and font asked for with the stamp, the
  saves said kept, no script error. The workflow runs its HTTP part after
  each publish (up to five minutes, while Pages catches up), so a publish
  that serves the wrong files fails its run. Run it with the browser by
  hand after a publish.
- **The repository's Pages settings** (Settings, Pages): Source "GitHub
  Actions"; Custom domain `play.reverse-engineered.com`; "Enforce HTTPS"
  ticked once GitHub has issued the certificate (it does so after the DNS
  record resolves). With the Actions source no `CNAME` file is needed in the
  published folder. The same through the API:
  `gh api -X POST repos/telltaleatheist/mech3-re/pages -f build_type=workflow`,
  then `gh api -X PUT repos/telltaleatheist/mech3-re/pages -f cname=play.reverse-engineered.com`
  (and `-F https_enforced=true` once the certificate is there).
- **The DNS record**, in the `reverse-engineered.com` zone:

  ```
  play.reverse-engineered.com.  3600  IN  CNAME  telltaleatheist.github.io.
  ```

  The record points at the account's Pages host, not at the repository;
  GitHub routes it to the repository whose settings name the domain.
  Verifying the domain for the account (Settings, Pages, Verified domains:
  a TXT record GitHub gives) keeps another account from claiming it.

## The file layer

The page lays out the player's folder at `/mw3` at the start, every file
empty but reporting its real size. The game's listings, existence checks and
size checks see the real tree without reading anything.

The game reads its files through `std::FILE` (`fopen`, `fseek`, `fread`),
and so do libc++'s file streams and SDL's. The browser build links `fopen`
to its own (`-Wl,--wrap=fopen`, `src/frontend/web/web_files.cpp`, FIX (A)).
A game file under `/mw3` opened for reading becomes a stream whose reads come
from a block cache:
- The cache holds 64 KB blocks, 32 MB in all, the least recently used let go
  first.
- A miss reads the missing blocks from the player's file, up to 1 MB at a
  time. The page reads the range and the game waits for it through Asyncify,
  as at the other yields.
- A read of 256 KB or more (a whole image, a sound) goes straight to the
  game's buffer and isn't kept.
- Anything else (the saves, a write) is `fopen`'s own.

The archives are read as the game asks: soundsH.zbd (89 MB) for the sounds
it plays, rimage.zbd for the images on screen, rmechtex.zbd for the mechs in
the mission. A game file opened any other way would get no bytes, so the page
reports any open past `fopen` as a miss: there were none on the menus or in
c1m1.

The first test instead held each file whole once found (the hook
`zutl::on_found`, set in the browser build only; it now only traces finds
with `?trace=1`). The change, for the menus and c1m1:

| | Whole files | Ranges |
|---|---|---|
| Read from the player's files | 192 MB (25 files) | 45 MB (594 reads) |
| JS heap | 196 MB | 12 MB |
| wasm heap | 69 MB | 100 MB (the 32 MB cache in it) |
| Page open to the mission's first frame | 4.9 s | 5.2 s |
| The game's own time per frame | 7.4 ms | 8.2 ms |

About 112 MB in all instead of 265 MB. Over a campaign the whole-file way
would keep growing with every new file read; the cache stays at its budget.
The time read from the test server is local; reads from a folder in place
measured 0.5 ms per 64 KB slice (below).

`tests/web/test_files_ranged.py` reads six game files through `fopen` in a
shuffled order of mixed pieces (`?filecheck=`): single bytes, pieces across
blocks, pieces past the direct size, the end of the file. soundsH.zbd is
larger than the cache, so blocks are let go and read again. Each file's
CRC32 matches the file's own, and every read's count and position are
right. Breaks, each restored from a saved copy:

| Break | Caught |
|---|---|
| Cached bytes copied from one byte late | All six files' CRC32s wrong |
| `SEEK_CUR` taken as `SEEK_SET` (`ftell` wrong) | All six files, sizes read as 0 |
| A direct read leaving the position where it was | The three files with pieces of 256 KB or more: wrong positions and CRC32s |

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

### The game folder in the page (`page/game-folder.js`)

Built as above. The game asks one source for a listing and byte ranges
(`source.manifest()`, `source.readRange()`), and the page picks the source
before the game starts.

**The box** shows as the page opens (The page), with one big button, "Pick
your game files to play", then a plainer "Or pick a folder" and "or drop the
files or the folder here". Under them, what it takes: the installed game,
or the disc image (an `.iso`, or a `.cue` with its `.bin` files), loose or
in a `.zip`, read where they are. Each way in leads to the same look
(`take`):

- **The big button** opens a file picker for several files at once:
  `showOpenFilePicker({multiple: true})` on the in-place route (handles,
  read where they are), else `<input type=file multiple>`.
- **Or pick a folder:** `showDirectoryPicker` in place, else
  `<input webkitdirectory>`. The folder is the installed game or any folder
  holding one of the above, up to six folders down.
- **A drop** anywhere on the page while the box asks: Chrome's
  `getAsFileSystemHandle` (in place), else the dropped items' entries (a
  folder walked; Firefox, Safari), else the plain files.
- **Looking:** "Looking through "Downloads"… (1,502 files)" as the count
  rises, then "Looking inside the .zip…". Then every copy of the game in it
  is listed (`copiesIn`; Disc images has the rules for the disc and the
  patch). An installed copy is `zbd/reader.zbd` beside `Mech3Msg.dll`, in
  any case, which is what the native start check needs, inside a ZIP too.
  A `.cue` must have every track its `FILE` lines name beside it.
- **Exactly one copy:** straight on, with no second button. An installed
  copy is read in place where it can be: a folder on the in-place route,
  remembered. Otherwise it is copied into the site's storage. A disc
  installs. Each shows a progress bar with its step, the percent and the MB
  so far, and a line of text beneath it: "Installs about 400 MB into this
  browser's private storage; nothing is sent anywhere." (the copy's says
  the same for its copy). Then the game starts.
- **More than one:** "<what was given> holds N copies of MechWarrior 3.
  Which one?", with a button for each, e.g. ""MechWarrior 3": MechWarrior
  3, installed" and ""MW3 backup.zip › MW3": MechWarrior 3, installed".
- **None:** "No MechWarrior 3 in "Pictures" (3 files looked through). The
  page looks for ..." and what it looks for. A `.cue` without its tracks:
  ""disc.cue" needs its .bin files (...). Pick the .cue and its .bin files
  together". The patch alone, a `.7z` or `.rar`, a Nero image (`.nrg`: the
  kit's installer reads none) and a `.bin` without its `.cue` each get
  their own sentence. The buttons stay, to try again.
- **A folder the browser refuses:** Chrome keeps some folders from pages
  (the home folder, Desktop, Downloads). It says it can't open the folder,
  and the picker then ends as if closed. The page says so and suggests
  picking the files themselves with the big button, or a folder inside.
  The files Chrome does give.

The rest:

- **In place** (Chrome, Edge): the picked folder's handle is kept in
  IndexedDB. On the next visit, a folder the browser still allows (Chrome's
  lasting permission) is used without asking. Otherwise the box offers
  "Continue with ...", and the browser asks once.
- **A copy** (Firefox, Safari, and anything given as files rather than a
  folder handle): the files, without `video`, go into OPFS (`mw3-game/`).
  `copy-complete.json` is written last, so a copy without it is treated as
  unfinished and made again. If the copy fails, nothing is kept and the
  page says the browser may be short of space. Writing uses
  `createWritable`, or a worker's sync access handle where a browser lacks
  it (older Safari). The in-place route uses a copy only if it made it
  itself (the mark's `from`: from a ZIP, from files, or installed from the
  disc).
- **A month unused:** each start of the copy records the time
  (`localStorage`). The first visit after 30 days drops the copy before
  anything else, and says so. The saves are kept.
- **"Remove game files"** (its tip says the saves stay): two clicks within
  five seconds, the first turning it to "Click again: remove (saves stay)".
  It drops the copy and forgets the folder, then the page starts over. The
  saves are in their own storage (Saves) and stay.
- **The start check:** `web_main` runs the native check
  (`setup::start_check`, the launcher's PLAY check) on what was found. A
  folder the game cannot start from is refused in the launcher's words,
  on the page. Missions that won't load are noted, and the game still
  starts.
- The local test server stays a source: a page served with its game
  listing uses it, unless `?source=folder`.

### Disc images

Many players have only the disc, often as a Redump set (`MechWarrior 3
(USA).cue` with Tracks 1 to 3 `.bin`), or a zip of it. The page installs from
a cue sheet, an ISO image or the disc's own folder, loose or in a ZIP, with
the native SETUP's `setup::install_from_disc`, unchanged: the 1.0 data, the
cue's CD audio as the music, and the official 1.2 patch put in when the
player gives it too. Nothing is fetched; the page reaches only its own files.

- **What counts as the disc:** each `.cue` (its tracks beside it), each
  `.iso`/`.img` that no cue names, and each `DATA1.HDR` beside a big
  cabinet or the disc's movies (the disc's folder), ZIPs' entries
  included. Each is a copy in the box's list (The game folder in the page).
  With one, the install starts at once on both routes. A `.7z` or `.rar` is
  told to be unpacked first (there is no libarchive in the page). A `.nrg`
  is told to be converted to an `.iso` (the kit reads no Nero images). A
  `.bin` without its `.cue` is told to give them together.
- **The patch:** a folder (loose or in a ZIP) holding a `DATA1.HDR` beside
  a small cabinet (under 50 MB: the patch's is 5 MB, the disc's 200) and no
  `VIDEO` folder is the official patch. It goes with every disc found, the
  smallest such cabinet's when there are two. Given alone, the page says it
  needs the disc. The progress note says the patch goes in too. Its folder's own files are
  mounted apart at `/src/#patch`, since the importer reads every cabinet
  and ZIP under the folder it is given, and the disc must not be among
  them. A damaged or wrong patch stops the install, in the installer's
  words.
- **ZIPs** (game-folder.js, ZIPs): each picked `.zip`'s entries are listed
  from its central directory (ZIP64 too) and mounted beside it as
  `<zip>#/<entry>`. A stored entry is read where it lies, as a slice of the
  ZIP. A deflated one is inflated on its first read by the browser's
  `DecompressionStream` into a staging file in the site's storage (with
  progress on the page), its CRC-32 and size checked, so only what the
  install reads is unpacked; the staging is dropped when the install ends,
  or at the next start if the page was closed meanwhile. A damaged entry
  stops the install: "<file> is damaged inside its ZIP".
- **The music:** `install_from_disc` writes a cue's audio tracks as
  `trackNN.wav` (from INDEX 01, the pregap left out) into `/install-music`,
  through the same write-through as the rest. `web_install.cpp` moves them
  into the copy's `music/`, where the game's CD player finds them
  (`zsnd_cd`, any mounted folder's `music/trackNN`).
- **Reading** (`web_files.cpp`): the picked files are mounted read-only at
  `/src` through the same range reads as the game's. The kit's
  `rekit::Disc` opens them with `fopen`, so the cue's tracks, the image's
  sectors and the cabinet are read in pieces from the player's files.
- **The install** (`src/upgrades/web/web_install.cpp`): run from `main`,
  where the program can wait on the page's reads, into `/install`, with
  progress on the page.
- **Writing** (game-folder.js, the install): each file the installer
  closes under `/install` goes into a Blob, queued for a staging folder in
  OPFS. Its memory is let go and its size kept on the node; reads of it
  (the installer hashes the data files it wrote) come back through the
  range layer from the Blob or the staging file. The movies' bytes are
  dropped at once. Renames move the node, so the installer's staging
  folder, swap and moves need nothing extra. When the install is done,
  the final tree is moved file by file into the game's copy and the mark
  is written last (`from: "disc"`). The page then starts over into the
  copy, which the in-place route uses too, since a disc has no folder to
  read in place.
- **Movies and the record of the files:** the copy keeps no movies. After
  a successful install `web_install.cpp` removes `/install/video` and
  writes the record of the files (`rebuild-files.sha256`, for CHECK MY
  FILES) again, so it matches what the copy holds.
- A failed install (a damaged disc, say) keeps nothing. The page shows the
  installer's own plain-words summary and puts its log in the console.
- **Size:** linking the installer adds 104 KB of wasm (35 KB gzipped). No
  libarchive is needed.

`tests/web/test_disc_web.py`: the native tests' made-up disc (the 1.2
patch's cabinet built into an ISO image, a cue with a data and an audio
track, and the disc's folder; `tests/test_program.cpp`,
`disc_fixture_for_the_web`), written with the native
`setup::install_from_disc` of each form beside it (the cue's with its music,
the image's also with the patch), and ZIPs of it made by the test. In
headless Chrome, served as a static host would serve it, a new profile per
case:

| Case | Checked |
|---|---|
| The cue, through the picker's files, a stray file beside it | Found and installing at once (no second button), the progress with the note beneath; installed; the copy file for file the native install's (SHA-256; its note less the source line, its record less the movies and music), the music included; no staging left; the next visit plays from the copy |
| The image, picked in place | The same |
| The disc's folder, its parent picked | The same |
| A ZIP of the cue and tracks (deflated), the big button in place (its picker's handles) | The same, the music included |
| The image, the big button's file input (DevTools' `setFileInputFiles`: the files where they lie) | The same |
| The cue with its tracks, the big button's file input | The same, the music included |
| The cue alone, the big button's file input | Asked for its tracks together ("needs its .bin files (...)"), nothing started |
| A stored ZIP of the image with the patch's folder, the picker's files | The same against the native install with the patch (its note says 1.2, the plain one's "unknown"); the progress note names the patch |
| The image with the patch's own ZIP, in place | The same |
| A damaged image (one byte of the cabinet) | Refused in the installer's words, no copy, no staging |
| A damaged ZIP (one byte of a deflated track) | Refused: "disc (Track 1).bin is damaged inside its ZIP", nothing kept |
| A damaged patch (one byte of its cabinet) | Refused in the installer's words, nothing kept |
| The real disc's ZIP (`--real-zip`, `--reference` its 1.0 install), in place where it lies | Installed in 24 to 67 s over three runs (the test's own copy of the 560 MB ZIP into the picked folder included): all 126 files the 1.0 folder's exactly, both CD tracks the music (`track02.wav`, `track03.wav`, byte for byte the cue's audio from INDEX 01), the installer's note and record on top; 2.8 MB of JS heap. The ZIP read only, its checksum unchanged |
| The same disc's other ZIP with the real patch's ZIP (`--patch-zip`, `--reference-12`), the picker's files | Installed in 29 to 63 s: the 1.0 folder with the patch's 28 data files exactly as the 1.2 folder has them (`Mech3Msg.dll`, `force_eff.ifr`, 16 `.zbd`, 10 `.wav`), the music, 2.9 MB of JS heap. The exe and readmes stay the disc's: the 1.2 folder took those from the patch's own setup, and the importer takes the 28 data files only |

`test_game_folder_web.py` step 13 checks what the page takes as copies of
the game, the disc and the patch from names and sizes directly (two
folders, a patch beside an image or in a ZIP, a big cabinet beside an image
two copies), which the made-up disc can't, its cabinet being the patch's.
The made-up disc installs in about 2 s per case; the whole test runs in
85 s.

| Break | Caught |
|---|---|
| Reads of the install's own files wrong | Every case: the version check and the record differ |
| A disc copy not used on the in-place route | The image's next visit |
| A cue sheet not seen | The cue case |
| The patch not passed to the installer | Both patch cases (the note says "unknown"), and the damaged patch installed |
| A stored ZIP entry read from its local header | The stored ZIP's case: not read as a disc |
| The ZIP's CRC-32 check skipped | The damaged ZIP: the installer refuses it anyway (its own cabinet check), in the wrong words |
| The ZIP's staging kept after the install | Both deflated and patch ZIP cases, and the damaged ZIP |
| The music not moved into the copy (`web_install.cpp`) | Both cue cases |
| The patch alone taken as a disc | Steps 12 and 13 of the game folder test |
| Picked loose files (no folder path) keyed as if under a folder | The big button's file input cases |
| A cue's tracks never checked | The cue alone: the install started and failed ("could not be read as a disc") |
| One disc offered as a choice instead of installed at once | The first case's "found, installing at once" (stopped there: every case would wait out its time) |
| The movies' bytes kept while staging | Not caught, by design: the copy is kept free of movies by `web_install.cpp` and the assembly; the drop saves memory and space only |
| A failed install assembled anyway | Not caught, by design: a failed install leaves no `/install` to assemble |

What the page doesn't do: `.7z` and `.rar` (unpack first), `.nrg` (convert
to an `.iso` first); the movies stay out of the copy, as before. The patch picked on its own (a small cabinet
with no `VIDEO` folder beside it) is said to need the disc beside it, not
installed: the installer would take it for a disc and make a copy of only
its files.

`tests/web/test_game_folder_web.py`: one headless Chrome profile, a new
browser process per step, the page served as a static host would serve it.
Each step checks the game files by the build's `?filecheck=` (CRC32 through
`fopen`).

1. Saves written.
2. The copy: the box at once (the big button, "Or pick a folder", the drop
   line, what it takes), the copy's step, percent and note; the files read,
   everything but the movies and the mark, and the copy's 425,937,369 bytes
   equal to the folder's without `video`.
3. The copy used again without asking.
4. In place, the folder above the game picked: the game found and read.
5. The remembered folder used again without asking; with the browser
   asking again (`queryPermission` made to say "prompt"), "Continue".
6. The remove button: no copy, the folder forgotten, the saves kept.
7. The copy through the worker's sync handle.
8. The last use set back 31 days: dropped and said, the saves kept.
9. The copy from the picker's files, 159 of them, the game one level down
   with its movies and a stray file beside it.
10. A folder with an empty `zbd/reader.zbd`: the game doesn't start, and
    the page says why.
11. Picked in place, a `.7z`, a `.bin` without its `.cue` and an `.nrg`:
    each told what to do, the buttons there again.
12. The patch alone, and a folder of something else: what was looked for,
    and how many files.
13. What counts as a copy, from names and sizes (above).
14. The root page sends visitors on; nothing asked for outside `/mech3/`.
15. A folder with a ZIP of the game and the game unpacked: asked which,
    both listed; the one chosen started.
16. A folder of 1,502 other files: "Looking through "Downloads"… (N
    files)" rising as it goes, then what was looked for and the count.
17. The folder picker closed (as Chrome's ends on a folder it keeps from
    pages) and refused outright: each said, the big button suggested.
18. A `.cue` dropped on the page without its tracks (a synthetic drop with
    a `DataTransfer`): asked for them together.

Headless Chrome has no folder picker, and DevTools can't give the folder
input a directory: it hands over no files. So step 4 picks a folder handle
from OPFS, the same kind the picker returns, and step 9 hands the input's
handler `File`s with their folder paths, made in the page. Step 17 replaces
`showDirectoryPicker` with one that throws. The buttons are pressed with
trusted clicks. In this test the copy of 406 MB took 0 to 2 s, and the whole
test 50 s.

| Break | Caught |
|---|---|
| The movies copied | Step 2's listing and bytes, step 7 |
| Never dropped after a month | Step 8 |
| The remove keeps the copy | Step 6 |
| The folder not remembered | Step 5 |
| The remove deletes the saves too | Steps 6 and 8's saves |
| A parent folder not looked into | Step 9 |
| The start check's refusal ignored | Step 10 |
| A disc not told apart from any other folder | Steps 11 and 12 (before the install existed; the disc test's breaks since) |
| The first of several copies taken without asking | Step 15 |
| The count of files looked through left out | Steps 12 and 16 |
| A refused folder not said | Step 17 |
| No drop handler | Step 18 |
| The scan's count said only at the end | Step 16's "as it goes" |

Not checked: the real pickers by hand (Chrome's `showDirectoryPicker` and
`showOpenFilePicker`, a Firefox or Safari folder input), Chrome refusing a
real Downloads folder (the test makes the picker throw), a real drag from
the desktop (the test's drop is synthetic, so Chrome's
`getAsFileSystemHandle` and the dropped folder's entries are not
exercised), the permission prompt on a later visit, Safari at all, a disk
that fills mid-copy, and the copy from a slow disk.

## Movies

The cutscenes are Indeo 5 AVIs, and browsers have no Indeo decoder. The test
ran without movies (`-nofmv`, and a direct mission start). For the trial:

- Leave them out (above). This test didn't check that the campaign's
  between-mission movies are skipped cleanly when nothing can play them.
  That needs a check before a release.
- Or decode them in the page: FFmpeg has an Indeo 5 decoder that can be
  built to wasm and loaded only when a movie plays.

## Rendering

The native renderer uses SDL's GPU API with DXIL, SPIR-V and Metal shaders.
SDL's WebGPU backend for that API exists in SDL's development branch, but not
in a release, nor in the SDL that Emscripten ships (3.4.2). So the browser
build has its own implementation of the port's `platform::Render3D`
interface: `src/frontend/web/web_render3d.cpp`, on WebGL2, which every
current browser has, Safari included. The game library is unchanged.

It follows `sdl_render3d.cpp` step for step:
- **Shaders.** The same shader math in GLSL ES 3.00. The vertices come in
  pre-transformed, in screen pixels (Direct3D's TL vertices). Clip w = 1/rhw
  keeps the textures perspective-correct, and z = (2·sz − 1)·w puts sz itself
  in GL's depth buffer. Depth is reversed as in the original: cleared to 0,
  GEQUAL, nearer is larger.
- **The same states.** The blends (alpha, and the shadow multiply ZERO /
  SRCCOLOR), fog mixed by the specular alpha, alpha modulate, no culling,
  clamp or wrap per texture.
- **The same mip levels**, from `platform::mip_chain`, filtered between
  levels, anisotropy 8 where the browser offers it.
- **The same sharp sampling** for the 2D layer.
- **The back buffer** is kept across a frame's scenes and 2D layers, held
  and restored for the fades, read back for shots, and fitted into the
  canvas at present. Fans, strips and points become triangles as in the
  native renderer; runs of draws with one state go out as one draw.

Two virtuals moved into `platform::Render3D` for this (`viewport()` and
`flush()`, which SdlRender3D already had) so that `SdlScreen2D` draws the 2D
frames through either renderer. Wireframe, a debug mode, draws each
triangle's edges as lines, since WebGL has no line fill.

### The renderers compared

A live run can't be compared across two builds: the frame timing differs, so
the game state does too. Instead, the comparison records what the game hands
its renderer and plays the same stream into both renderers:

- `MW3_R3D_RECORD=<file>:<from>:<to>` on the native program writes presents
  [from, to) of every `Render3D` call, textures included
  (`platform::RecordingRender3D`, `src/platform/render_record.h`). It first
  writes the textures alive at `from`, the viewport, fog color and level bias.
- `mw3r3dreplay <file> <out> <w> <h> <presents>` plays it into the SDL GPU
  renderer in a hidden window and saves the chosen frames as BMPs.
- The browser build's `?replay=<url>&shots=<presents>` plays it into WebGL2
  and posts the same frames back to the test server.
- `tests/web/test_render_match.py` does all three for each case below. Every
  native run has a fixed 33 ms frame clock and seed 1, and the replays run
  at 1280 × 960. The recordings are made in the test's scratch folder and
  never kept. Then it compares the frames with
  `tools/web_trial/compare_frames.py`. A frame passes when the mean
  difference is under 1.5 levels of 255 and at most 0.5% of pixels are more
  than 48 levels off.

| Case | The native run | What it shows |
|---|---|---|
| c1m1 | c1m1, presents 150–152 | The cockpit, sky, water, the town, the HUD |
| fade | c1m1, presents 10–50 | The mission's fade in: the still drawn once, then darkened by blended quads over the kept back buffer |
| lasers | c2m1, a Shadow Cat put 40 m ahead (`--mech-ahead`), the large lasers firing | The beams, the hit's flare, the shot's light on the cockpit, the mechs' shadows (9 multiply draws a frame) |
| missiles | c1m1, a mech 60 m ahead, the LRMs firing | The missiles, their flares and smoke trails |
| night | c3m1 | Night, in heavy dark fog |
| red | c4m1 | c4's red sky and volcanic ground |

Result on the Mac (Metal) against headless Chrome (WebGL2): all 15 frames
of the six cases pass. Most frames differ by a mean of 0.001 levels or less.
The worst single pixel is 123 levels off, on one laser frame: a texel edge
filtered a little differently. The fade's frames are identical.

Breaks, each restored from a saved copy, and each fails every frame of its
case:

| Break | Case | Mean difference | Pixels far off |
|---|---|---|---|
| The fog mix inverted | c1m1 | 111 | 62% |
| The depth test flipped (LEQUAL) | c1m1 | 115 | 66% |
| Plain filtering in place of the 2D layer's sharp sampling | c1m1 | 0.9 | 1.3% |
| The shadows' multiply drawn as an alpha blend | lasers | 28 | 14% |
| The back buffer cleared at every scene (not kept) | fade | 13 to 86 | 0 to 59% |

The sharp-sampling break changes only the HUD, so the share of pixels far
off catches it, not the mean. The fade's first frame is dark enough that
only the mean catches the cleared buffer there.

## Sound

The game's sound effects go through the native builds' mixer
(`SdlSoundOutput`, docs/sound.md section 7) unchanged. SDL's browser audio
plays it through Web Audio: a ScriptProcessor whose callback pulls the
mixer on the main thread while the game waits in Asyncify. A browser starts
Web Audio only after the player clicks or presses a key on the page. Until
then SDL feeds the mixer into silence from a timer, so the game runs as
usual, and SDL resumes the context on the first click.

Music has its own player (`src/frontend/web/web_music.cpp` and the page's
`music`), because SDL3_sound, which decodes the tracks natively, has no
browser build. The game asks for CD track N as natively. The page reads
`music/trackNN.*` whole from the player's folder, the browser decodes it
(OGG, FLAC, MP3 or WAV, whichever it can), and Web Audio plays it on SDL's
context. The volume is auxSetVolume's two channels as one gain, as natively.
Pause keeps the place. The end reaches the message pump as MCI's notify did.

Both are checked by their samples, never by ear: the test's Chrome is
headless and muted (`--mute-audio`), with autoplay allowed in place of the
player's click. `tests/web/test_sound_web.py`:

- **Sounds.** Three game sounds (`menu_select`; `arrow_rollover`, set at
  VOLUME 0.7 in sounds.zrd; `com_success`, a one-second comm sound):
  - played through the browser (`?soundcheck=`), with the page's tap on SDL's
    ScriptProcessor keeping what reaches Web Audio;
  - mixed natively with no device (`mw3soundcheck --mix-to`);
  - compared once the native mix is resampled to the browser's 48 kHz, lined
    up to an eighth of a sample, and both are filtered below 10 kHz. (The
    sounds are 22 kHz recordings; above that are the mixer's stair-step
    images, which SDL's resampler and the test's treat differently.)
  - Result: length within 0.3 ms, level within 2.3%, correlation 0.999 or
    better, and every 2048-frame buffer 0.9987 or better.
- **Music.** A made-up one-second test tone (440 Hz left, 660 Hz right;
  never a game track) served as `music/track02.wav`:
  - played (`?musiccheck=`) at volume 0x8000, paused at 300 ms for 200 ms,
    turned down to 0x4000 at 800 ms;
  - the music's own tap shows 1,020 ms of tone with one 200 ms gap, 440.0 and
    660.0 Hz, half level before the pause and a quarter at the end within
    0.1%, and the end notice at 1.2 s.

Breaks, each restored from a saved copy:

| Break | Caught |
|---|---|
| The sound check's sound played at half its volume | All three sounds: level 0.32 |
| The sound cut after 20 ms | The two longer than that |
| The music's volume change ignored | Its last 200 ms at 4 times the level |
| The music's end never posted | No end notice |
| Resume starting the track from the top | 1,320 ms of tone, the end 300 ms late |

One finding along the way. If a sound starts in Web Audio's very first
buffer, while SDL is switching from its silence timer to Web Audio's own
calls, its second buffer can come 7 samples late: a jump of 0.15 ms. It
happened once in the first runs. Natively, SDL's own stream from 44.1 to
48 kHz, pulled 2,048 frames at a time as the browser pulls it
(`mw3soundcheck --stream-to`), holds a steady offset whatever the sound's
start. In the game the device runs for seconds of menus before any sound, so
it shouldn't arise. The check waits for Web Audio's own calls before
playing, and its per-buffer test would fail such a jump (it scored 0.93).

The game's own time per frame in c1m1 went from 8.2 to 9.1 ms with the
sound working, still at 60 fps.

## Input

The page is a window, so the mouse works as in a native window
(`sdl_input.h`, docs/input.md): free on the menus and held in a mission.
Holding it is SDL's relative mode, which in a browser is the pointer lock.
A browser grants the lock only on the player's click or key, and takes it
back on Escape or when the player leaves the tab. `src/frontend/web/web_input.cpp`:

- The click that takes the lock is not the game's, as natively the click
  that brings the focus back. Before the lock the pointer moves nothing
  (SDL's own rule for a relative-mode window).
- The lock taken back by the browser lets go of the mouse, as the Ctrl+Alt
  chord does natively (`SdlInput::let_go`, the chord's code moved into a
  function, unchanged). A click inside takes it back, again not the game's.

Gamepads come through SDL's joystick layer and the browser's Gamepad API.
SDL turns a pad with the browser's standard layout into XInput's order, and
its browser default mapping reads that order, so the game sees DirectInput's
XInput pad as natively. One fix: Chrome names an Xbox pad "... (XInput
STANDARD GAMEPAD)", SDL then takes it for a native XInput pad and starts its
axis 2 at a released trigger's value. In the browser that axis is the right
stick across, so it read full left until moved. The page shows SDL the name
without the word. Every device reads as a gamepad in the browser (SDL's
default), so a flight stick's axes may land elsewhere; not checked.

`tests/web/test_input_web.py`:

- Two made-up pads as Chrome describes them (an Xbox pad and a DualShock 4,
  through the page's `?pads=`) read as the native virtual gamepad test's
  does: five axes centred at rest; the right trigger, the left stick right,
  the right stick up, A, Start and the d-pad down-left as X 1000, Z -1000,
  RY -1000, buttons 0 and 7 and the hat at 22500.
- The mouse in c1m1, through DevTools' trusted input in headless, muted
  Chrome (`tools/web_trial/cdp.py`), counting the game's own mouse reads:
  no motion before the lock; the click that takes it not fired; motion right
  and down under it; the lock taken back (`exitPointerLock`, as Escape) lets
  go, relative mode off, no motion; a click takes it back, not fired; a
  click under the lock is one press.

| Break | Caught |
|---|---|
| The click that takes the lock left to the game | It fires (one press) |
| The lock's loss not letting go | Relative mode still on |
| Chrome's "XInput" shown to SDL | The Xbox pad's right stick full left at rest |

Some browser shortcuts can't be taken over by a page.

## The page

`src/frontend/web/page/index.html` and `mw3-page.js`.

**The look** is the launcher's (`assets/launcher/ui/launcher.rcss`): its
colors, its two fonts (Saira Condensed bold for titles and buttons, medium
for text; SIL Open Font License, served beside the page with the licence,
not fetched from a font service), its amber buttons for the next step and
plain plates for the rest, and its box for anything that needs the player.
No game art and no names beyond what the words need.

**The game fills the page.** The canvas is sized by the page's CSS to the
whole window. `web_main.cpp` makes SDL's window resizable, so SDL reads that
size, sets the canvas's pixels to it and reports a resize whenever the
window changes (a resize, full screen); the renderer fits the frame into the
canvas each frame, as the native window does (`sdl_fit.h`). One canvas pixel
is a CSS pixel, as natively a point (no high density). Under `?replay=` the
canvas stays 1280x960, the renderer comparison's size.

**16:9 by default**, as the native game's first start (resolution.md,
sections 6, 10 and 12). The web window passes on the frame's shape
(`WebWindow::frame_size`, as `SdlWindow::frame_size`) and gives a first start
(no InGameVMode saved) a 16:9 size at the screen's height
(`WebWindow::first_start_size`; a 1920x1080 screen plays at 1920x1080). The
menus follow it (wide menus). A window of another shape letterboxes or
pillarboxes the frame. A size the player picks in GRAPHICS is kept, as
natively. A check's run (`?frames=`, `?secs=`, `?chain=`) keeps the
original's 640x480, as natively; `?wide=1` or `?wide=0` decides it either way.

**The bar** along the top holds what the page is doing and its buttons
(EXPORT SAVES, IMPORT SAVES, REMOVE GAME FILES, FULL SCREEN). It shows until
the game runs, then only while the pointer is near the top, and never under
the pointer lock. A button clicked gives the keys back to the game. A note
that doesn't stop the game (a mission that won't load) goes under its
status line; a problem that does goes in the box.

**Full screen:** the bar's button, or Alt+Enter as natively. The game's pump
drops the key, as natively.

**What the page needs**, checked before the game is loaded. Each one missing
is said in the box, with the status line saying the same, instead of a page
left at "Loading":

| Missing | Said |
|---|---|
| A secure context (plain http on a host that isn't this machine) | "This page needs a secure connection", with the https address built from the page's own |
| WebAssembly | "This browser can't run the game" |
| WebGL 2 | "This browser can't draw the game" (hardware acceleration off, or an old browser) |
| Folder access (neither the folder picker nor the site's private storage) | "This browser can't reach your game files" |

**The start box shows at once.** `gameFolder.begin()` runs as the page
opens, before the game's script is even asked for, so the box and its
button are up within a fraction of a second while the game loads behind it
(the game's preRun waits on the player's choice). Until 2026-12-01 the box
was shown from the preRun, after the game's script had loaded and its wasm
compiled: a few seconds of black for a first visit, and a page left at
"Loading" whenever the script didn't run (a cached older script, a stalled
download). The test server's game listing is asked for only on this
machine's address (`127.0.0.1`, `localhost`); the published page never
fetches it. The saves line is said once the saves have been read, never on
a timer before (it said "Saves will not last" whenever the game had not yet
loaded a second in).

Without a secure context the browser withholds the folder picker and the
private storage, and `game-folder.js` stopped on its first line (the file
handle's class is missing there), so the page sat at "Loading". It now
loads, and the check says what is wrong. JSPI isn't checked: without it the
Asyncify build loads. IndexedDB missing isn't fatal: the saves line says
they won't last. A game script that doesn't arrive, and the game stopping
(Emscripten's abort), are said in the box too.

`tests/web/test_page_web.py` (headless Chrome through DevTools, each step a
fresh profile):

- each missing thing said, the game never loaded: plain http on
  `insecure.test` (Chrome's host map sends it here), Chrome without WebGL,
  WebAssembly and folder access taken away before the page's scripts run;
  the page as served here loads the game;
- a first start on a 1920x1080 page and screen draws 1920x1080, filling it;
  the window resized taller letterboxes it and wider pillarboxes it, the
  canvas following; Alt+Enter goes full screen and back; the bar leaves
  once the game runs and comes back near the top;
- c1m1 at 16:9: a click takes the pointer lock, the bar stays away under
  it and comes back once the lock is let go;
- `?wide=0`: 640x480, letterboxed in a 900x1000 window; on a static host
  the start box asks for the folder.
- the first visit, served as a static host serves it: the start box and its
  button up within 3 s with the game's wasm blocked (never arriving), the
  saves line silent meanwhile; a stamped copy through the live check; a
  page of one stamp with a script of another reloads once and then stays.

With `--shots DIR` it keeps a picture of each state at 1920x1080 and
900x1000.

| Break | Caught |
|---|---|
| The frame's shape not passed on (`frame_size` empty) | Stretched over the page: 2a and both resizes |
| No 16:9 first start | 640x480 pillarboxed in the 16:9 page: 2a, 2c |
| The window not resizable | The canvas keeps its first size: both resizes and full screen |
| The feature check off | All four said nothing (http: the old silent page) |
| The bar always shown | Shown under the pointer lock: 3b, 3c |
| The box begun from the preRun, as before | Never up with the wasm blocked: 5a |
| The saves line on a 1 s timer, as before | "Saves will not last" before the saves were read: 5a |
| The wasm asked for without the stamp | The live check's stamp row: 5b |
| No reload on a mixed publish | 5c (a plain navigation) |

## Saves

Every write goes to one folder (`zutl::set_write_dir`), `/save` in the
browser: pilots, saved games, `settings.reg` (the registry's keys, as
natively; the web build now keeps them there too), `mw3.cfg`, `keys`. The
game's code is unchanged.

- **Kept** (the page's `saves`): `/save` is Emscripten's IDBFS, the
  browser's IndexedDB for this site. It is read back before the game starts,
  and stored a quarter second after any change under it: a file closed after
  writing, a rename, a delete, a new folder. The page watches the file
  system's own calls, so the game's `fopen`, C++ streams and
  `std::filesystem` are all caught. It is also stored when the page is hidden
  or closed. The page asks the browser to keep the storage (persist). If the
  browser declines, the page says it may be cleared when space runs short.
  If there is no storage at all (some private windows), it says the saves
  won't last.
- **Export and import** (`src/upgrades/saves/save_archive`, plain C++ over a
  folder; the page's two buttons):
  - Export: a ZIP of the folder, with a mark first, and without the logs and
    the kit's `Backups`.
  - Import: reads an export, or the same files zipped again by the player's
    own tools (deflated, or inside one folder). Every entry is read and
    checked before anything is written. It refuses a name that would land
    outside the folder, too many or too large entries, a bad CRC, or no
    pilot, `settings.reg` or `mw3.cfg` in it. Files that would be replaced
    are backed up first (`rekit::back_up`, "before import"). Nothing is
    deleted. The page then restarts the game so it reads them.

Tests:

- `tests/test_save_archive.cpp` (mw3tests, native): a round trip; an import
  over existing saves, deflated and inside a folder, backing up the one it
  replaces and keeping the rest; six refusals (a name up and out, absolute,
  a drive, no saves, a bad CRC, not a ZIP), each leaving the folder
  unchanged.
- `tests/web/test_saves_web.py`: three loads of the page on one headless
  Chrome profile, each a new browser process, the last simply ended:
  1. `?savecheck=write` writes through `fopen`, a C++ stream, `RegFile`, a
     rename and a delete;
  2. `?savecheck=read` finds the same bytes, and nothing deleted. The page
     says the saves are kept. The export is the expected ZIP. A Python-made
     deflated import in a folder is taken with one backup, and one with
     `../` is refused;
  3. the import was kept, with its backup.

| Break | Caught |
|---|---|
| The page not watching changes | Nothing kept across the closed page |
| The stored saves not read back at start | The same |
| Any name taken | Every refusal case |
| No backup before replacing | The backup check |

Not checked: a real Escape-and-close by hand, storage over quota, Safari's
seven-day clearing of a site's storage after no visit (the export is the
answer there), two tabs of the game at once (the last to store wins).

## What's left, and how long

Estimates in sittings for one developer, each sitting a piece with its own
checks. They assume the WebGL2 renderer; on SDL's WebGPU backend the
renderer's line depends on when that backend reaches a release.

| Piece | Sittings | What it takes |
|---|---|---|
| WebGL2 Render3D, to a correct c1m1 | done | `web_render3d.cpp`; c1m1 frame for frame against the native build (Rendering) |
| Range reads | done | `web_files.cpp`: game files read in pieces through a 32 MB cache (The file layer) |
| Sound and music | done | The native mixer through Web Audio; a music player decoding the player's tracks in the page (Sound) |
| Pointer lock and gamepads | done | The browser's pointer lock as a native window's held mouse; the standard pads as natively (Input) |
| Saves | done | The write folder in IndexedDB, stored on every change; export and import as one ZIP (Saves) |
| The page, with both storage routes | done | Folder access remembered (Chrome, Edge), the copy without the movies (Firefox, Safari), dropped after a month unused, a remove button that keeps the saves, the native start check (The game folder in the page) |
| JSPI where the browser has it | done | Both builds, the page loading JSPI where the browser has it (How the loop runs) |
| Disc images | done | A cue sheet, an image or the disc's folder, loose or in a ZIP, installed in the page with the native installer; the CD music; the official 1.2 patch when given (Disc images) |
| Hosting on a static host | 1 | GitHub Pages from the repo's workflow (Hosting): written, run after the merge |
| The campaign run through | done | All 20 missions by the native chain, every line the native's on both builds (The campaign in the browser) |

Total to a playable campaign trial: **18 to 21 sittings**, of which all
but hosting's 1 are done (the campaign run took 1). Hosting is written
(Hosting) and waits on the merge.

## The campaign in the browser

`tests/web/test_campaign_web.py` plays the campaign in the page as the
native chain test plays it (`campaign_chain.h`): a new pilot, each briefing
with the lab and the salvage, LAUNCH, the mission won by Exit Mission, the
debriefing and CONTINUE, through all 20 missions, on a 33 ms frame clock with
a fixed seed. The page takes them as `?chain=new:20&framems=33&seed=1999`
(`--campaign-chain`, `--frame-ms`, `--seed`). The chain's own code is built
into the page unchanged, less its shots. The native build runs the same
chain with `-nofmv`, as the page starts the game.

Results (2026-11-30, the game served from the test server, headless Chrome):

| | Native | JSPI | Asyncify |
|---|---|---|---|
| The chain's 1,001 lines (each state at its frame, each briefing's store, salvage, slot, lance and bases, each LAUNCH, the census) | the reference | identical | identical |
| Whole run | 121 s | 303 s | 319 s |
| Loading an operation's world (before its first briefing) | | 1.6 to 1.9 s | about the same |
| A mission in a loaded world (to its briefing) | | 0.2 to 0.3 s | about the same |
| LAUNCH to play, Op 1 missions 1 to 3 | | 0.1 to 0.3 s | 0.1 to 0.2 s |
| LAUNCH to play, from Op 1 mission 4 on | 1.4 to 5.1 s (the grid alone) | 8 to 13 s (median 8.3) | 8 to 14.5 s (median 9.0) |
| The same since BT-10 (2026-12-01, the grid promised) | 16 to 54 ms (Release) | 0.1 s every mission | |
| JS heap at the end; wasm memory | | 34 MB; 172 MB | 30 MB; 172 MB |

- **The only difference from the native chain is the movies.** With them,
  the native shows a frame more at the intro and at each operation's movie
  (its frame numbers run 1 and then 2 ahead); with `-nofmv` every line is the
  same.
- **The wait at LAUNCH was ours, not the original's, and is gone (BT-10):**
  the improved AI's walkability grid (`GameEngine::nav_prebuild`, W58,
  `docs/lancemate-pathing.md`) built the 3 by 3 tiles round the player in
  one go as play started, once lancemates use the grid (Op 1 mission 4 on):
  1.4 to 5.1 s natively and 7.9 to 14.4 s in the page (nearly all segment
  queries against the world's models). The tiles are now promised: each
  place is built when the AI first reads it, the rest over the first frames.
  Measured again on 2026-12-01 (JSPI, the same chain): before, 7.8 to 11.7 s
  from Op 1 mission 4 on (median 8.2) and a whole run of 293 s; after, 0.1 s
  for every mission and 155 s. The chain's 1,001 lines are the page's and
  the native's alike, before and after.
- What isn't checked here: shots of the briefings (the chain takes them
  through the native renderer), sound and music during the run (the run is
  muted), and a player's own pace (the frame clock runs the game as fast as
  the page can draw).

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
- `platform::Render3D` gained `viewport()` and `flush()` (SdlRender3D's own,
  now overrides), and `SdlScreen2D` takes any `Render3D`. Native behavior is
  unchanged. Checked by the SdlScreen2D tests (`sdl_layer_*`,
  `sdl_layers_keep_the_3d_viewport`), the renderer's shot test and a c1m1
  run with the pause overlay (`sdl_program_frames_end_a_paused_mission`).
- `mw3_main.cpp`: `MW3_R3D_RECORD` wraps the renderer in the recorder; unset,
  nothing changes.
- `campaign_chain.cpp`: built into the browser build too (The campaign in
  the browser), its shots left out there (`#if !defined(__EMSCRIPTEN__)`
  around the native renderer's include and its capture call); the native
  build compiles exactly what it did.

## Not checked

- Scenes the six cases don't reach (the menus' 3D, a mech's death,
  explosions close up, the other worlds' missions, hold/restore). The
  recorder takes any presents, so each is another case.
- The movies. Sound in a whole mission is checked only for
  running at speed, not by its samples (the checks play single sounds and a
  test tone).
- Browsers other than Chrome. The single-thread Asyncify build uses nothing
  Chrome-only.
- Folder access in place through a real folder picker. That needs a person
  at the page, so the reads were measured on the same files handed to a file
  input, which reads them through the same disk-backed path.
- Slow disks, and machines slower than the one measured.
