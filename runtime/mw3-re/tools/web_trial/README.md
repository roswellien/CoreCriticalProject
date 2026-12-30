# The web trial's tools

- `serve.py`: the local server for the page, on 127.0.0.1 only.
- `cdp.py`, `run_chrome.py`: headless Chrome driven over DevTools, for the
  tests in `tests/web/`.
- `compare_frames.py`: the renderer test's frame comparison.

## Trying the page by hand

Build the page (`emcmake cmake -B build-web && cmake --build build-web
--target mw3web mw3web_jspi`), then serve it without a game folder:

    python3 tools/web_trial/serve.py --page build-web/web --port 8780

Open <http://127.0.0.1:8780/mech3/> in Chrome or Edge. The page asks for your
MechWarrior 3 folder as it would on a static host: the folder is read where
it is, through the browser, and nothing is uploaded; the server only hands
out the page. Firefox and Safari take the copy route instead (about 400 MB
copied into the site's storage once). Ctrl-C stops the server.

What the page keeps (the folder's handle, a copy, the saves) belongs to
`http://127.0.0.1:8780` in that browser's profile. "Remove game files"
drops the first two; the browser's site settings for that address clear
everything.
