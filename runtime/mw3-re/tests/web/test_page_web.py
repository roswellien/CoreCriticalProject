#!/usr/bin/env python3
"""The page itself (docs/web-trial.md, The page): what it says when the browser
lacks something, and the game's frame in it.

Headless, muted Chrome through DevTools (tools/web_trial/cdp.py), a fresh
profile each step, the test server's game listing (no picker) unless said:

  1. what's missing, said instead of "Loading", the game never loaded:
     a. plain http on a name that isn't this machine's (Chrome's host map
        sends it here): not a secure context; the https link built from the
        page's own address;
     b. no WebGL 2 (Chrome's --disable-3d-apis);
     c. no WebAssembly (taken away before the page's scripts run);
     d. no folder access (the picker and the site's storage taken away);
     and the page as served here, which loads the game: none of them said;
  2. the frame (Module.mw3InputStatus): a first start draws 16:9 at the
     screen's height, filling a 16:9 window, letterboxed in a taller one and
     pillarboxed in a wider one as the window is resized; the canvas follows
     the window (a 1920x1080 page and screen set through DevTools, then the
     window itself resized); Alt+Enter goes full screen and back; the bar goes away once
     the game runs and comes back near the top;
  3. a mission at 16:9: the frame kept, the pointer lock taken by a click,
     the bar away under it;
  4. ?wide=0 (as a check's run): the original's 640x480, letterboxed;
  5. the page as a player first opens it (served as a static host serves it,
     no game listing): a. the start box and its button up within 3 s with
     the game's wasm never arriving (blocked), the saves note silent until the
     saves are read (never "will not last" early); b. a stamped copy
     (tools/web_trial/stamp_page.py) passes the live check
     (check_live_web.py: one stamp on every file, the box at once, the saves
     said kept, no script error); c. a mixed publish (the page from one
     stamp, its script from another) reloads once, then stays.

With --shots DIR, a picture of each of the page's states (the start box, the
menu with and without the bar, a mission, the problem box) at 1920x1080 and
at 900x1000.

  test_page_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir> [--shots DIR]

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import base64
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8779
BASE = f"http://127.0.0.1:{PORT}/mech3/"

HIDE_WASM = "Object.defineProperty(window, 'WebAssembly', {value: undefined, configurable: true});"
HIDE_FOLDERS = ("Object.defineProperty(window, 'showDirectoryPicker', {value: undefined, configurable: true});"
                "Object.defineProperty(StorageManager.prototype, 'getDirectory', {value: undefined, configurable: true});")


class Server:
    def __init__(self, a, out, page=None, game=True):
        self.a, self.out, self.page, self.game = a, out, page or os.path.join(a.web, "web"), game
        os.makedirs(out, exist_ok=True)

    def __enter__(self):
        self.p = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", self.page, "--out", self.out, "--port", str(PORT)]
            + (["--game", self.a.game, "--skip", "video"] if self.game else []),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.0)
        return self

    def __exit__(self, *exc):
        self.p.terminate()
        self.p.wait(10)


def wait(fn, secs):
    end = time.time() + secs
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.1)
    return None


PAGE_STATE = """(() => {
  const $ = (id) => document.getElementById(id);
  const link = $('problem-say').querySelector('a');
  return { problem: !$('problem').hidden, title: $('problem-title').textContent, say: $('problem-say').textContent,
           link: link ? link.href : null, status: $('status').textContent,
           loaded: [...document.scripts].some((s) => /mw3(-jspi)?\\.js(\\?|$)/.test(s.src)),
           bar: !$('bar').classList.contains('away'), inner: [innerWidth, innerHeight],
           full: !!document.fullscreenElement };
})()"""


def status(c):
    return c.eval("typeof Module !== 'undefined' && Module.mw3InputStatus ? Module.mw3InputStatus() : null") or {}


def shot(c, a, name):
    if not a.shots:
        return
    r = c.call("Page.captureScreenshot", format="png")
    with open(os.path.join(a.shots, name + ".png"), "wb") as f:
        f.write(base64.b64decode(r["data"]))


def view(c, w, h):
    """The page and the screen exactly w x h (DevTools' metrics), as a real screen of that size; headless Chrome's
    own window has no screen of its size."""
    c.call("Emulation.setDeviceMetricsOverride", width=w, height=h, deviceScaleFactor=1, mobile=False,
           screenWidth=w, screenHeight=h)


def resize(c, w, h):
    win = c.call("Browser.getWindowForTarget")["windowId"]
    c.call("Browser.setWindowBounds", windowId=win, bounds={"windowState": "normal"})
    c.call("Browser.setWindowBounds", windowId=win, bounds={"width": w, "height": h})


def fitted(fw, fh, ww, wh):
    """Where a frame of fw x fh sits in a window of ww x wh (sdl_fit.h fit_rect)."""
    k = min(ww / fw, wh / fh)
    w, h = round(fw * k), round(fh * k)
    return [(ww - w) // 2, (wh - h) // 2, w, h]


def main():
    from cdp import Chrome
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome", default=None)
    ap.add_argument("--shots", default=None)
    ap.add_argument("--only", choices=["missing", "frame", "mission", "narrow", "open"], default=None)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    if a.shots:
        os.makedirs(a.shots, exist_ok=True)
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {detail}")

    def profile(name):
        return os.path.join(work, "profiles", name)

    # 1. What's missing.
    if a.only in (None, "missing"):
        cases = [
            ("1a not a secure context", ["--host-resolver-rules=MAP insecure.test 127.0.0.1"], None,
             f"http://insecure.test:{PORT}/mech3/?from=test#top", "This page needs a secure connection"),
            ("1b no WebGL 2", ["--disable-3d-apis"], None, BASE, "This browser can't draw the game"),
            ("1c no WebAssembly", [], HIDE_WASM, BASE, "This browser can't run the game"),
            ("1d no folder access", [], HIDE_FOLDERS, BASE + "?source=folder", "This browser can't reach your game files"),
        ]
        with Server(a, os.path.join(work, "missing")):
            for name, flags, script, url, title in cases:
                for size, tag in (((1920, 1080), ""), ((900, 1000), "-narrow")):
                    if tag and name[:2] != "1a":
                        continue
                    with Chrome(profile(name[:2] + tag), a.chrome, size=size, flags=flags) as c:
                        view(c, *size)
                        if script:
                            c.call("Page.enable")
                            c.call("Page.addScriptToEvaluateOnNewDocument", source=script)
                        c.open(url)
                        s = wait(lambda: (lambda v: v if v and v["problem"] else None)(c.eval(PAGE_STATE)), 15) or c.eval(PAGE_STATE) or {}
                        time.sleep(1.0)  # long enough for a game script to have been added, were it to be
                        s = c.eval(PAGE_STATE) or s
                        ok = s.get("problem") and s.get("title") == title and s.get("status") == title and not s.get("loaded")
                        if name[:2] == "1a":
                            ok = ok and s.get("link") == f"https://insecure.test:{PORT}/mech3/?from=test#top"
                        if not tag:
                            check(name + ": said, the game not loaded", ok, s)
                        shot(c, a, "problem-insecure" + tag if name[:2] == "1a" else "problem-" + name[3:].replace(" ", "-"))
            with Chrome(profile("1e"), a.chrome, size=(1920, 1080)) as c:
                c.open(BASE)
                s = wait(lambda: (lambda v: v if v and v["loaded"] else None)(c.eval(PAGE_STATE)), 15) or {}
                check("1e as served here: nothing missing, the game loaded", s.get("loaded") and not s.get("problem"), s)

    # 2. The frame.
    if a.only in (None, "frame"):
        with Server(a, os.path.join(work, "frame")):
            with Chrome(profile("2"), a.chrome, size=(1920, 1080)) as c:
                view(c, 1920, 1080)
                c.open(BASE)
                st = wait(lambda: (lambda v: v if v.get("frame") and v["frame"] != [640, 480] else None)(status(c)), 120) or status(c)
                p = c.eval(PAGE_STATE) or {}
                fw, fh = (st.get("frame") or [0, 0])
                check("2a a first start on a 1920x1080 screen: 1920x1080, kept by its shape",
                      [fw, fh] == [1920, 1080] and st.get("fit") is True, st)
                time.sleep(4.0)  # the menu drawn
                st = status(c)
                p = c.eval(PAGE_STATE) or {}
                iw, ih = p.get("inner", [0, 0])
                check("2b the canvas fills the page", st.get("window") == [iw, ih] and st.get("pixels") == [iw, ih], {"status": st, "inner": p.get("inner")})
                check("2c the frame fills a 16:9 page, no bars", [iw, ih] == [1920, 1080] and st.get("rect") == [0, 0, 1920, 1080],
                      {"rect": st.get("rect"), "inner": [iw, ih]})
                c.move(iw // 2, ih // 2)
                time.sleep(2.5)
                p = c.eval(PAGE_STATE) or {}
                check("2d the bar away once the game runs", p.get("status") == "Running" and not p.get("bar"), p)
                shot(c, a, "menu-1920x1080")
                c.move(iw // 2, 20)
                time.sleep(0.6)
                p = c.eval(PAGE_STATE) or {}
                check("2e the bar back near the top", p.get("bar"), p.get("bar"))
                shot(c, a, "menu-1920x1080-bar")
                c.call("Emulation.clearDeviceMetricsOverride")  # from here the window's own size
                for (w, h), kind in (((1280, 1000), "letterboxed"), ((2200, 900), "pillarboxed")):
                    resize(c, w, h)
                    time.sleep(1.5)
                    st, p = status(c), c.eval(PAGE_STATE) or {}
                    iw, ih = p.get("inner", [0, 0])
                    r = st.get("rect") or [0, 0, 0, 0]
                    want = fitted(fw, fh, iw, ih)
                    bars = r[1] > 0 if kind == "letterboxed" else r[0] > 0
                    check(f"2f resized to {iw}x{ih}: the canvas follows, the frame {kind}",
                          st.get("window") == [iw, ih] and st.get("pixels") == [iw, ih] and r == want and bars,
                          {"rect": r, "want": want, "window": st.get("window")})
                resize(c, 1920, 1080)
                time.sleep(1.0)
                for want_full in (True, False):
                    for kind in ("keyDown", "keyUp"):
                        c.call("Input.dispatchKeyEvent", type=kind, modifiers=1, key="Enter", code="Enter",
                               windowsVirtualKeyCode=13, nativeVirtualKeyCode=13)
                    full = wait(lambda: (lambda v: v if v and v["full"] == want_full else None)(c.eval(PAGE_STATE)), 5)
                    time.sleep(1.0)
                    st, p = status(c), c.eval(PAGE_STATE) or {}
                    check(f"2g Alt+Enter: {'full screen' if want_full else 'back'}, the canvas its size",
                          full is not None and st.get("window") == p.get("inner"), {"full": p.get("full"), "inner": p.get("inner"),
                                                                                   "window": st.get("window"), "state": st.get("state")})

    # 3. A mission at 16:9, the pointer lock.
    if a.only in (None, "mission"):
        with Server(a, os.path.join(work, "mission")):
            with Chrome(profile("3"), a.chrome, size=(1920, 1080)) as c:
                view(c, 1920, 1080)
                c.open(BASE + "?mission=c1m1")
                st = wait(lambda: (lambda v: v if v.get("state") == "core" else None)(status(c)), 180) or status(c)
                time.sleep(3.0)
                st = status(c)
                fw, fh = st.get("frame") or [0, 0]
                check("3a the mission 16:9", fh > 0 and abs(fw * 9 - fh * 16) <= 16 and st.get("state") == "core", st)
                p = c.eval(PAGE_STATE) or {}
                iw, ih = p.get("inner", [0, 0])
                c.click(iw // 2, ih // 2)
                time.sleep(1.0)
                st, p = status(c), c.eval(PAGE_STATE) or {}
                check("3b a click takes the pointer lock, the bar away", st.get("locked") and not p.get("bar"), {"locked": st.get("locked"), "bar": p.get("bar")})
                c.move(iw // 2, 10)
                time.sleep(0.6)
                p = c.eval(PAGE_STATE) or {}
                check("3c under the lock the bar stays away", not p.get("bar"), p.get("bar"))
                shot(c, a, "mission-1920x1080")
                c.eval("document.exitPointerLock()")
                time.sleep(0.8)
                c.move(iw // 2, ih // 2)
                c.move(iw // 2, 10)
                time.sleep(0.6)
                p = c.eval(PAGE_STATE) or {}
                check("3d the lock let go: the bar near the top again", p.get("bar"), p.get("bar"))

    # 4. A check's run, and the pictures at a narrow window.
    if a.only in (None, "narrow"):
        with Server(a, os.path.join(work, "narrow")):
            with Chrome(profile("4"), a.chrome, size=(900, 1000)) as c:
                view(c, 900, 1000)
                c.open(BASE + "?wide=0")
                st = wait(lambda: (lambda v: v if v.get("frame") else None)(status(c)), 120) or status(c)
                time.sleep(4.0)
                st, p = status(c), c.eval(PAGE_STATE) or {}
                iw, ih = p.get("inner", [0, 0])
                check("4a ?wide=0: the original's 640x480, letterboxed", st.get("frame") == [640, 480] and
                      st.get("rect") == fitted(640, 480, iw, ih), {"frame": st.get("frame"), "rect": st.get("rect"), "inner": [iw, ih]})
            with Chrome(profile("4b"), a.chrome, size=(900, 1000)) as c:
                view(c, 900, 1000)
                c.open(BASE)
                wait(lambda: (lambda v: v if v.get("frame") and v["frame"] != [640, 480] else None)(status(c)), 120)
                time.sleep(4.0)
                c.move(450, 20)
                time.sleep(0.6)
                shot(c, a, "menu-900x1000-bar")
            for size, tag in (((1920, 1080), "1920x1080"), ((900, 1000), "900x1000")):
                with Chrome(profile("4c-" + tag), a.chrome, size=size) as c:
                    view(c, *size)
                    c.open(BASE + "?source=folder")
                    s = wait(lambda: c.eval("(() => { const f = document.getElementById('folder');"
                                            " return f && !f.hidden ? document.getElementById('folder-say').textContent : null; })()"), 30)
                    time.sleep(0.5)
                    if tag == "1920x1080":
                        check("4c a static host: the start box asks for the folder", bool(s), s)
                    shot(c, a, "start-" + tag)

    if a.only in (None, "open"):
        # 5a. The box before the game: its wasm blocked, so only the page's own scripts run.
        with Server(a, os.path.join(work, "5a")), Chrome(os.path.join(work, "5a-profile"), a.chrome) as c:
            view(c, 1920, 1080)
            c.call("Network.enable")
            c.call("Network.setBlockedURLs", urls=["*.wasm*"])
            t = time.time()
            c.open(BASE + "?source=folder")
            box = wait(lambda: c.eval("(() => { const f = document.getElementById('folder');"
                                      " const b = [...f.querySelectorAll('button')].find((x) => !x.hidden);"
                                      " return !f.hidden && b ? b.textContent : null; })()"), 3)
            took = time.time() - t
            time.sleep(2.0)
            st = c.eval(PAGE_STATE)
            note = c.eval("document.getElementById('saves-note').textContent")
            check("5a the start box up at once, the wasm never arriving", bool(box) and st["status"].startswith("Waiting"),
                  f"{box!r} in {took:.1f} s, status {st['status']!r}")
            check("5a the saves note silent until the saves are read", note == "", repr(note))
        if a.shots:  # the opening state as a player sees it: the game loading behind the box
            with Server(a, os.path.join(work, "5a-shot")), Chrome(os.path.join(work, "5a-shot-profile"), a.chrome) as c:
                for w, h, tag in ((1920, 1080, ""), (900, 1000, "-narrow")):
                    view(c, w, h)
                    c.open(BASE + "?source=folder")
                    wait(lambda: c.eval("!document.getElementById('folder').hidden"), 5)
                    time.sleep(1.0)
                    shot(c, a, f"open-{w}x{h}" if not tag else "open" + tag)
        # 5b. A stamped copy, served as Pages serves it (no listing), through the live check.
        stamped = os.path.join(work, "5b-page")
        shutil.copytree(os.path.join(a.web, "web"), stamped)
        subprocess.run([sys.executable, os.path.join(TOOLS, "stamp_page.py"), stamped, "s1"], check=True,
                       stdout=subprocess.DEVNULL)
        with Server(a, os.path.join(work, "5b"), page=stamped, game=False):
            r = subprocess.run([sys.executable, os.path.join(HERE, "check_live_web.py"), "--url", BASE, "--stamp", "s1"]
                               + (["--chrome", a.chrome] if a.chrome else []), capture_output=True, text=True, timeout=300)
            lines = [l for l in r.stdout.splitlines() if l.startswith(("ok", "FAIL"))]
            check("5b a stamped copy passes the live check", r.returncode == 0 and len(lines) >= 16,
                  [l for l in lines if l.startswith("FAIL")] or f"{len(lines)} checks")
        # 5c. The page from publish s1, its script from s2 (a host's caches mixing two publishes): one reload.
        with open(os.path.join(stamped, "mw3-page.js")) as f:
            js = f.read()
        with open(os.path.join(stamped, "mw3-page.js"), "w") as f:
            f.write(js.replace('kBuildSelf = "s1"', 'kBuildSelf = "s2"'))
        with Server(a, os.path.join(work, "5c"), page=stamped, game=False), \
                Chrome(os.path.join(work, "5c-profile"), a.chrome) as c:
            c.open(BASE)
            time.sleep(4.0)
            r = c.eval("({ nav: performance.getEntriesByType('navigation')[0].type,"
                       " once: sessionStorage.getItem('mw3.reloadedFor'), box: !document.getElementById('folder').hidden })")
            check("5c a mixed publish reloads once, then stays", r == {"nav": "reload", "once": "s2", "box": True}, r)

    print("all page checks pass" if not bad else f"{bad} page checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
