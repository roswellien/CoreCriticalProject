#!/usr/bin/env python3
"""The published page checked where players get it (docs/web-trial.md,
Publishing), run by the publishing workflow after each publish and by hand:

  1. index.html: served as HTML, stamped (no __BUILD__ left), one stamp on its
     scripts and fonts, and (--stamp) the one just published;
  2. every published file asked for with that stamp: there, with its type (the
     wasm as application/wasm, which streaming compilation needs, and starting
     with the wasm magic), mw3-page.js carrying the same stamp;
  3. (unless --no-browser) in a fresh headless Chrome profile, in real time:
     the start box and its pick button up within 5 s of opening, whatever the
     game's own files are doing; every script, wasm and font request carrying
     the stamp; no script error; once the game's script has run, the saves note
     saying they are kept (never "will not last" where the browser keeps them).

  check_live_web.py --url https://<host>/mech3/ [--stamp <commit>] [--no-browser] [--shot <png>]
"""
import argparse
import base64
import json
import os
import re
import shutil
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "web_trial"))
TYPES = {"game-folder.js": "javascript", "mw3-page.js": "javascript", "mw3.js": "javascript",
         "mw3-jspi.js": "javascript", "mw3.wasm": "application/wasm", "mw3-jspi.wasm": "application/wasm",
         "font.ttf": "font/", "font_body.ttf": "font/", "font-OFL.txt": "text/plain"}


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "web-trial-check", "Accept-Encoding": "identity"})
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, r.headers.get("Content-Type", ""), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Content-Type", ""), b""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--stamp", default=None)
    ap.add_argument("--no-browser", action="store_true")
    ap.add_argument("--chrome", default=None)
    ap.add_argument("--shot", default=None)
    a = ap.parse_args()
    base = a.url if a.url.endswith("/") else a.url + "/"
    bad = 0

    def check(name, ok, detail=""):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {str(detail)[:300]}")
        return ok

    # 1. The page, past any cache (a query of its own).
    status, ctype, body = get(base + f"index.html?check={int(time.time())}")
    html = body.decode("utf-8", "replace")
    stamps = re.findall(r'(?:game-folder\.js|mw3-page\.js|font\.ttf|font_body\.ttf)\?v=([^"\')]+)', html)
    stamp = stamps[0] if stamps else None
    check("1 index.html served as HTML", status == 200 and "text/html" in ctype, (status, ctype))
    check("1 stamped, one stamp on its 4 references", "__BUILD__" not in html and len(stamps) == 4
          and len(set(stamps)) == 1, stamps)
    if a.stamp:
        check("1 the stamp just published", stamp == a.stamp, (stamp, a.stamp))
    if not stamp:
        print("no stamp: nothing more to check")
        return 1

    # 2. Every file, with the stamp.
    for name, want in TYPES.items():
        status, ctype, data = get(f"{base}{name}?v={stamp}")
        ok = status == 200 and want in ctype and len(data) > 0
        if name.endswith(".wasm"):
            ok = ok and data[:4] == b"\0asm"
        check(f"2 {name}", ok, (status, ctype, len(data)))
        if name == "mw3-page.js":
            check("2 mw3-page.js is the same build", f'kBuildSelf = "{stamp}"'.encode() in data, stamp)

    # 3. A player's first visit.
    if not a.no_browser:
        from cdp import Chrome
        profile = tempfile.mkdtemp(prefix="live-check-")
        try:
            with Chrome(profile, a.chrome, size=(1920, 1080)) as c:
                for d in ("Runtime.enable", "Network.enable", "Page.enable"):
                    c.call(d)
                seen, errors = [], []

                def drain(secs):
                    import asyncio
                    end = time.time() + secs

                    async def run():
                        while time.time() < end:
                            try:
                                m = json.loads(await asyncio.wait_for(c.ws.recv(), 0.2))
                            except asyncio.TimeoutError:
                                continue
                            p = m.get("params", {})
                            if m.get("method") == "Network.requestWillBeSent":
                                seen.append(p["request"]["url"])
                            elif m.get("method") == "Runtime.exceptionThrown":
                                errors.append(p["exceptionDetails"].get("exception", {}).get("description", "")[:200])
                    c.loop.run_until_complete(run())

                t0 = time.time()
                c.call("Page.navigate", url=base)
                box = None
                while time.time() - t0 < 5 and not box:
                    drain(0.25)
                    box = c.eval("(() => { const f = document.getElementById('folder');"
                                 " const b = [...document.querySelectorAll('#folder button')].find((x) => !x.hidden);"
                                 " return f && !f.hidden && b ? b.textContent : null; })()")
                check("3 the start box and its button up within 5 s", bool(box), f"{box!r} after {time.time() - t0:.1f} s")
                note = ""
                while time.time() - t0 < 60 and not note:
                    drain(0.5)
                    note = c.eval("document.getElementById('saves-note').dataset.saves || ''")
                check("3 the saves note, once the saves are read: kept", note.startswith("Saves are kept"), note)
                own = [u for u in seen if u.startswith(base) and re.search(r"\.(js|wasm|ttf)(\?|$)", u)]
                unstamped = [u for u in own if f"v={stamp}" not in u]
                check("3 every script, wasm and font asked for with the stamp", len(own) >= 5 and not unstamped,
                      unstamped or len(own))
                check("3 no script error", not errors, errors)
                if a.shot:
                    shot = c.call("Page.captureScreenshot", format="png")
                    with open(a.shot, "wb") as f:
                        f.write(base64.b64decode(shot["data"]))
        finally:
            shutil.rmtree(profile, ignore_errors=True)

    print("the live page checks pass" if not bad else f"{bad} live page checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
