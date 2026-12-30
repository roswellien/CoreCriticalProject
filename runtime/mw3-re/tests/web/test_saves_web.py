#!/usr/bin/env python3
"""The browser build's saves (web_saves.cpp, the page's saves;
docs/web-trial.md, Saves): kept in the browser's storage across a closed
page, and exported and imported as a ZIP.

Three loads of the page in headless, muted Chrome on one profile, each a new
browser process (the last one simply ended, as a closed window is):
  1. ?savecheck=write writes the saves folder each way the game does: fopen,
     a C++ stream, the registry's file, a rename, a delete. The page stores
     the saves; Chrome is ended.
  2. ?savecheck=read: the same files, with the same bytes; nothing deleted
     comes back. The page says the saves are kept. The export (the button's
     function) is a ZIP of them, the mark first. An import made here as a
     player's tools would (deflated, in a folder) of a new pilot and other
     settings is taken, the one replaced backed up first; an archive with a
     name out of the folder is refused.
  3. ?savecheck=read: the import was kept, with its backup.

  test_saves_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import base64
import io
import json
import os
import shutil
import subprocess
import sys
import time
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8777
WROTE = {"pilots/Bob.mw3": b"bob's pilot", "pilots/games/Bob0101.mw3": b"bob's c1m1", "keys/default.cfg": b"keys"}


def crc(b):
    return zlib.crc32(b) & 0xffffffff


class Page:
    def __init__(self, a, work, name):
        self.a, self.out = a, os.path.join(work, name)
        os.makedirs(self.out)

    def __enter__(self):
        self.server = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(self.a.web, "web"), "--game",
             self.a.game, "--out", self.out, "--skip", "video", "--port", str(PORT)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.0)
        return self

    def __exit__(self, *exc):
        self.server.terminate()
        self.server.wait(10)

    def result(self, secs=60):
        path = os.path.join(self.out, "result.json")
        for _ in range(secs * 10):
            if os.path.exists(path):
                with open(path) as f:
                    return json.load(f)
            time.sleep(0.1)
        return None


def wait_stored(c, secs=20):
    for _ in range(secs * 10):
        s = c.eval("Module.mw3Saves ? JSON.stringify({kept: Module.mw3Saves.kept, syncs: Module.mw3Saves.syncs,"
                   " pending: Module.mw3Saves.pending, busy: Module.mw3Saves.busy, error: Module.mw3Saves.error}) : null")
        if s:
            s = json.loads(s)
            if s["kept"] and s["syncs"] > 0 and not s["pending"] and not s["busy"]:
                return s
        time.sleep(0.1)
    return s


def zip_of(entries, deflate):
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED if deflate else zipfile.ZIP_STORED) as z:
        for name, data in entries:
            z.writestr(name, data)
    return base64.b64encode(b.getvalue()).decode()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome", default=None)
    a = ap.parse_args()
    from cdp import Chrome
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    profile = os.path.join(work, "profile")
    url = f"http://127.0.0.1:{PORT}/mech3/index.html"
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {detail}")

    # 1. Written, stored, the browser ended.
    with Page(a, work, "1-write") as p, Chrome(profile, a.chrome) as c:
        c.open(url + "?savecheck=write")
        wrote = p.result()
        s = wait_stored(c)
        check("1 written and stored", bool(wrote) and s and s["kept"] and s["syncs"] > 0 and not s["pending"], s)

    # 2. Read back; the export; the import.
    with Page(a, work, "2-read") as p, Chrome(profile, a.chrome) as c:
        c.open(url + "?savecheck=read")
        r = p.result() or {}
        files = r.get("files", {})
        want = {k: crc(v) for k, v in WROTE.items()}
        ok = all(files.get(k) == v for k, v in want.items()) and "settings.reg" in files
        ok = ok and "pilots/Old.mw3" not in files and "keys/default.tmp" not in files
        check("2 kept across the closed page", ok, sorted(files))
        time.sleep(1.5)
        note = c.eval("document.getElementById('saves-note').textContent")
        check("2 the page says they are kept", bool(note) and note.startswith("Saves are kept"), note)
        z64 = c.eval("(() => { const z = Module.mw3Saves.exportZip(); let s = '';"
                     " for (let i = 0; i < z.length; i += 8192) s += String.fromCharCode(...z.subarray(i, i + 8192));"
                     " return btoa(s); })()")
        try:
            z = zipfile.ZipFile(io.BytesIO(base64.b64decode(z64)))
            names = z.namelist()
            ok = names[0] == "rebuild-saves.txt" and sorted(names[1:]) == sorted(list(WROTE) + ["settings.reg"])
            ok = ok and all(z.read(k) == v for k, v in WROTE.items()) and z.testzip() is None
        except Exception as e:  # noqa: BLE001
            names, ok = str(e), False
        check("2 the export", ok, names)
        good = zip_of([("MW3 saves/pilots/Carol.mw3", b"carol"), ("MW3 saves/settings.reg", b"replaced")], True)
        r = json.loads(c.eval(f"JSON.stringify(Module.mw3Saves.importZip(Uint8Array.from(atob('{good}'), ch => ch.charCodeAt(0))))"))
        check("2 an import taken, the replaced one backed up", r["ok"] and r["files"] == 2 and r["replaced"] == 1
              and "before import" in r["backup"], r)
        evil = zip_of([("settings.reg", b"x"), ("../outside.txt", b"x")], False)
        r = json.loads(c.eval(f"JSON.stringify(Module.mw3Saves.importZip(Uint8Array.from(atob('{evil}'), ch => ch.charCodeAt(0))))"))
        check("2 a name out of the folder refused", not r["ok"] and "outside" in r["error"], r)
        c.eval("Module.mw3Saves.flushed()")

    # 3. The import kept.
    with Page(a, work, "3-read") as p, Chrome(profile, a.chrome) as c:
        c.open(url + "?savecheck=read")
        files = (p.result() or {}).get("files", {})
        backups = [k for k in files if k.startswith("Backups/") and k.endswith("/settings.reg")]
        ok = files.get("pilots/Carol.mw3") == crc(b"carol") and files.get("settings.reg") == crc(b"replaced")
        ok = ok and files.get("pilots/Bob.mw3") == crc(WROTE["pilots/Bob.mw3"]) and len(backups) == 1
        check("3 the import kept, with its backup", ok, sorted(files))

    print("all saves checks pass" if not bad else f"{bad} saves checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
