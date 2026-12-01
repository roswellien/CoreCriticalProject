#!/usr/bin/env python3
"""The player's game folder in the browser (game-folder.js; docs/web-trial.md,
The game folder): read in place, or copied into the site's storage without
the movies; remembered; removed by the button with the saves kept; a copy
unused for a month dropped.

The page is served as a static host would serve it (?source=folder: the test
server's game listing not used). Headless Chrome has no folder picker, so:
the copy is made from the test server's files (?copyfrom=server) as the
picker's files would be; "in place" is handed a folder in the site's storage
(?pickfrom=opfs), the same kind of folder handle the picker gives. The
buttons are pressed with trusted clicks. Each step's game files are checked
by the web build's ?filecheck= (the CRC32 of each file read through fopen
against the file itself).

One headless, muted Chrome profile, a new browser process per step:
  1. saves written (?savecheck=write, from the test server), to see them kept
     through the removal;
  2. copy: the panel, the copy made (no movies, the mark last), the files read;
  3. copy again: used without asking;
  4. in place, the parent of the game folder picked: found, read;
  5. in place again: "Continue" with the remembered folder, read;
  6. "Remove game files": two clicks; the copy and the remembered folder
     gone, the panel asks again; the saves still there (?savecheck=read);
  7. copy through a worker's sync handle (?opfswrite=worker, as on a browser
     without createWritable), read;
  8. the copy's last use set back 31 days: dropped on the next visit, the
     page says so, the saves kept;
  9. copy from the picker's files (Firefox, Safari): the files its change
     event hands over, made here with their paths under a parent folder
     (DevTools cannot give the input a folder): the game found inside,
     copied without the movies, read;
 10. a folder with an empty zbd/reader.zbd picked: the game does not start,
     and the page says why in the launcher's words;
 11. picked in place, a packed image (.7z) and a .bin without its .cue: each
     told what to do;
 12. for the copy: the disc's own files (DATA1.CAB): the install offered
     (test_disc_web.py installs); a folder of something else, told what to
     pick;
 13. what the page takes as the disc and the patch, from names and sizes: an
     image before a folder, the patch beside it (a folder or inside a ZIP),
     of two disc folders the bigger cabinet's, one folder alone the disc
     (the patch alone said so), a big cabinet beside an image not the patch;
     the patch alone picked: said so.

  test_game_folder_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8778
FILES = ["zbd/reader.zbd", "zbd/interp.zbd", "zbd/rimage.zbd", "zbd/c1/gamez.zbd", "Mech3Msg.dll"]


def crc_of(path):
    c = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                return c
            c = zlib.crc32(b, c)


class Page:
    def __init__(self, a, work, name):
        self.a, self.out = a, os.path.join(work, name)
        os.makedirs(self.out)

    def __enter__(self):
        self.server = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(self.a.web, "web"), "--game",
             self.a.game, "--out", self.out, "--port", str(PORT)],  # the movies listed: the copy must leave them
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.0)
        return self

    def __exit__(self, *exc):
        self.server.terminate()
        self.server.wait(10)

    def result(self, secs=120):
        path = os.path.join(self.out, "result.json")
        for _ in range(secs * 10):
            if os.path.exists(path):
                with open(path) as f:
                    return json.load(f)
            time.sleep(0.1)
        return None


def panel(c, button, secs=30):
    """Waits for the folder panel to show `button`; its text."""
    for _ in range(secs * 10):
        s = c.eval(f"(() => {{ const p = document.getElementById('folder'), b = document.getElementById('{button}');"
                   " return p && !p.hidden && b && !b.hidden ? document.getElementById('folder-say').textContent : null; })()")
        if s is not None:
            return s
        time.sleep(0.1)
    return None


def press(c, button):
    r = c.eval(f"(() => {{ const b = document.getElementById('{button}'); b.scrollIntoView({{block: 'center'}});"
               " const r = b.getBoundingClientRect();"
               " return [r.left + r.width / 2, r.top + r.height / 2]; })()")
    c.click(*r)


OPFS_BYTES = """(async () => {
  const d = await (await navigator.storage.getDirectory()).getDirectoryHandle('mw3-game');
  let n = 0;
  const walk = async (h) => { for await (const [name, e] of h.entries())
    if (e.kind === 'directory') await walk(e); else if (name !== 'copy-complete.json') n += (await e.getFile()).size; };
  await walk(d);
  const mark = JSON.parse(await (await (await d.getFileHandle('copy-complete.json')).getFile()).text());
  return [n, mark.bytes];
})()"""

OPFS_COPY = """(async () => {
  let d;
  try { d = await (await navigator.storage.getDirectory()).getDirectoryHandle('mw3-game'); } catch (e) { return null; }
  const top = [];
  for await (const [n] of d.entries()) top.push(n);
  return top.sort();
})()"""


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
    base = f"http://127.0.0.1:{PORT}/mech3/index.html"
    check_files = "&filecheck=" + ",".join(FILES)
    want = {f: crc_of(os.path.join(a.game, f)) for f in FILES}
    bytes_want = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(a.game) for f in fs
                     if os.path.relpath(r, a.game).split(os.sep)[0].lower() != "video")
    top_want = sorted([n for n in os.listdir(a.game) if n.lower() != "video"] + ["copy-complete.json"])
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {str(detail)[:300]}")

    def files_ok(r, route):
        got = {k: v.get("crc") for k, v in (r or {}).get("files", {}).items()}
        return bool(r) and r.get("source") == route and got == want and not r.get("misses"), \
            {"source": (r or {}).get("source"), "abort": (r or {}).get("abort"), "wrong": [k for k in want if got.get(k) != want[k]]}

    # 1. Saves, from the test server as before.
    with Page(a, work, "1-saves") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=write")
        check("1 saves written", bool(p.result()), "")
        c.eval("Module.mw3Saves.flushed()")

    # 2. The copy made.
    copy_url = base + "?source=folder&route=copy&copyfrom=server" + check_files
    with Page(a, work, "2-copy") as p, Chrome(profile, a.chrome) as c:
        c.open(copy_url)
        say = panel(c, "folder-copy")
        check("2 the panel asks for the folder to copy", bool(say) and "copied" in say, say)
        t = time.time()
        press(c, "folder-copy")
        r = p.result(600)
        ok, d = files_ok(r, "copy")
        check(f"2 copied ({time.time() - t:.0f} s) and read", ok, d)
        top = c.eval(OPFS_COPY)
        check("2 the copy: everything but the movies, the mark", top == top_want, top)
        n = c.eval(OPFS_BYTES)
        check("2 the copy's bytes: the folder's without the movies", n == [bytes_want, bytes_want], [n, bytes_want])

    # 3. The copy used again without asking.
    with Page(a, work, "3-copy-again") as p, Chrome(profile, a.chrome) as c:
        c.open(copy_url)
        ok, d = files_ok(p.result(), "copy")
        hidden = c.eval("document.getElementById('folder').hidden")
        check("3 the copy used again, no panel", ok and hidden, d)

    # 4. In place: the folder above the game picked.
    place_url = base + "?source=folder&route=inplace&pickfrom=opfs&pickdir=." + check_files
    with Page(a, work, "4-inplace") as p, Chrome(profile, a.chrome) as c:
        c.open(place_url)
        say = panel(c, "folder-pick")
        check("4 the panel asks for the installed folder or the disc image", bool(say) and "read where it is" in say
              and "your installed MechWarrior 3 folder (the one with Mech3.exe), or the folder with your disc image" in say, say)
        press(c, "folder-pick")
        ok, d = files_ok(p.result(), "inplace")
        check("4 the game found inside the picked folder, read in place", ok, d)

    # 5. In place, remembered.
    with Page(a, work, "5-inplace-again") as p, Chrome(profile, a.chrome) as c:
        c.open(place_url)
        say = panel(c, "folder-continue")
        check("5 the folder remembered", bool(say) and "remembered" in say, say)
        press(c, "folder-continue")
        ok, d = files_ok(p.result(), "inplace")
        check("5 continued and read", ok, d)

    # 6. Removed, the saves kept.
    with Page(a, work, "6-remove") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace")
        panel(c, "folder-continue")
        press(c, "remove-game")
        time.sleep(0.3)
        press(c, "remove-game")
        time.sleep(2.0)  # removed; the page starts over
        say = panel(c, "folder-pick")
        copy = c.eval(OPFS_COPY)
        cont = c.eval("document.getElementById('folder-continue').hidden")
        check("6 removed: no copy, the folder forgotten", copy is None and cont and say and "Pick your installed" in say,
              {"copy": copy, "say": say})
    with Page(a, work, "6-saves") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=read")
        files = (p.result() or {}).get("files", {})
        check("6 the saves kept", "pilots/Bob.mw3" in files and "settings.reg" in files, sorted(files))

    # 7. The copy through a worker's sync handle.
    with Page(a, work, "7-worker") as p, Chrome(profile, a.chrome) as c:
        c.open(copy_url + "&opfswrite=worker")
        panel(c, "folder-copy")
        t = time.time()
        press(c, "folder-copy")
        ok, d = files_ok(p.result(600), "copy")
        top = c.eval(OPFS_COPY)
        check(f"7 copied by the worker ({time.time() - t:.0f} s) and read", ok and top == top_want, d)

    # 8. A month unused.
    with Page(a, work, "8-month") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=read")
        p.result()
        c.eval(f"localStorage.setItem('mw3.gameCopy.lastUse', String(Date.now() - 31 * 24 * 3600 * 1000))")
        c.open(base + "?source=folder&route=copy")
        say = panel(c, "folder-copy")
        copy = c.eval(OPFS_COPY)
        check("8 dropped after a month, said", copy is None and bool(say) and "a month unused" in say, {"copy": copy, "say": say})
    with Page(a, work, "8-saves") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=read")
        files = (p.result() or {}).get("files", {})
        check("8 the saves kept", "pilots/Bob.mw3" in files, sorted(files))

    # 9. The copy from the picker's files (Firefox, Safari): what the folder input's change hands over, made here
    # (DevTools cannot give that input a folder): every file as a File with its path under the picked folder, the
    # game one level down with its movies, a stray file beside it.
    picked = """(async () => {
      const list = await (await fetch('game-manifest.json')).json();
      const files = [];
      const add = (blob, path) => { const f = new File([blob], path.split('/').pop());
        Object.defineProperty(f, 'webkitRelativePath', { value: path }); files.push(f); };
      for (const [rel] of list)
        add(await (await fetch('game/' + rel.split('/').map(encodeURIComponent).join('/'))).blob(), 'Games/MechWarrior 3/' + rel);
      add(new Blob(['notes']), 'Games/notes.txt');
      gameFolder.pickedFiles(files);
      return files.length;
    })()"""
    with Page(a, work, "9-picked") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=copy" + check_files)
        panel(c, "folder-copy")
        t = time.time()
        given = c.eval(picked)
        ok, d = files_ok(p.result(300), "copy")
        top = c.eval(OPFS_COPY)
        n = c.eval(OPFS_BYTES)
        check(f"9 copied from the picker's {given} files ({time.time() - t:.0f} s) and read", ok and top == top_want
              and n == [bytes_want, bytes_want], {**d, "bytes": n})

    # 10. A folder the game cannot start from (an empty zbd/reader.zbd): said on the page as the launcher says it.
    broken = """(async () => {
      const top = await navigator.storage.getDirectory();
      const d = await top.getDirectoryHandle('broken', {create: true});
      const put = async (dir, name, text) => { const w = await (await dir.getFileHandle(name, {create: true})).createWritable();
        await w.write(text); await w.close(); };
      await put(d, 'Mech3Msg.dll', 'x');
      await put(await d.getDirectoryHandle('zbd', {create: true}), 'reader.zbd', '');
      return true;
    })()"""
    with Page(a, work, "10-broken") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace&pickfrom=opfs&pickdir=broken")
        panel(c, "folder-pick")
        c.eval(broken)
        press(c, "folder-pick")
        r = p.result(60) or {}
        status = c.eval("document.getElementById('problem').textContent")
        check("10 a folder the game cannot start from, said", "cannot start" in r.get("problem", "")
              and "the folder has an empty or missing zbd" in (status or ""), {"problem": r.get("problem"), "page": status})

    # 11, 12. What is not an installed game, said plainly: a packed image and a .bin without its .cue in place; the
    # disc's own files (the install offered: tests/web/test_disc_web.py installs) and a folder of something else.
    folder_of = lambda name, files: ("(async () => { const top = await navigator.storage.getDirectory();"
                                     f" const d = await top.getDirectoryHandle('{name}', {{create: true}});"
                                     " for (const n of " + json.dumps(files) + ")"
                                     " { const w = await (await d.getFileHandle(n, {create: true})).createWritable();"
                                     " await w.write('x'); await w.close(); } return true; })()")
    for case, files, want in (("7z", ["MechWarrior 3 (USA).7z"], "Unpack it first"),
                              ("bin", ["MechWarrior 3 (USA) (Track 1).bin"], "Keep the .cue beside it")):
        with Page(a, work, "11-" + case) as p, Chrome(profile, a.chrome) as c:
            c.open(base + f"?source=folder&route=inplace&pickfrom=opfs&pickdir={case}")
            panel(c, "folder-pick")
            c.eval(folder_of(case, files))
            press(c, "folder-pick")
            time.sleep(1.0)
            say = panel(c, "folder-pick")
            check(f"11 a {case} picked in place, said", bool(say) and want in say and "your disc image" in say, say)
    picked_as = lambda paths: ("(() => { const f = " + json.dumps(paths) + ".map((p) => { const x = new File(['x'], p.split('/').pop());"
                               " Object.defineProperty(x, 'webkitRelativePath', { value: p }); return x; });"
                               " gameFolder.pickedFiles(f); return f.length; })()")
    with Page(a, work, "12-not-game") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace")
        panel(c, "folder-pick")
        c.eval("gameFolder.removeGameFiles()")  # step 9's copy dropped, so the copy route asks again
        c.open(base + "?source=folder&route=copy")
        panel(c, "folder-copy")
        c.eval(picked_as(["MW3 CD/DATA1.CAB", "MW3 CD/DATA1.HDR", "MW3 CD/SETUP.EXE", "MW3 CD/VIDEO/C1.AVI"]))
        disc = panel(c, "folder-install", 10)
        c.eval(picked_as(["Pictures/a.png", "Pictures/b.png"]))
        time.sleep(0.5)
        other = panel(c, "folder-copy")
        check("12 the disc's own files picked for the copy: the install offered", bool(disc)
              and "looks like the MechWarrior 3 disc" in disc, disc)
        c.eval(picked_as(["MW3 1.2 patch/data1.hdr", "MW3 1.2 patch/data1.cab", "MW3 1.2 patch/Setup.exe"]))
        time.sleep(0.5)
        alone = panel(c, "folder-copy")
        check("12 the patch alone, said", bool(alone) and "has the official 1.2 patch, but not the disc" in alone, alone)
        check("12 a folder of something else, said", bool(other) and "has no MechWarrior 3 in it. Pick your installed" in other, other)

    # 13. The disc and the patch from names and sizes (the cabinets: the disc's about 200 MB, the patch's 5).
    M = 1 << 20
    rules = [
        ("a cue and its tracks", {"MW3/a.cue": 1, "MW3/a (Track 1).bin": 600 * M}, {"source": "MW3/a.cue"}),
        ("an image with the patch's folder", {"a.iso": 600 * M, "p/data1.hdr": 1, "p/data1.cab": 5 * M},
         {"source": "a.iso", "patch": "p"}),
        ("an image with the patch's ZIP", {"a.iso": 600 * M, "p.zip": 5 * M, "p.zip#/P12/data1.hdr": 1,
                                           "p.zip#/P12/data1.cab": 5 * M}, {"source": "a.iso", "patch": "p.zip#/P12"}),
        ("a cue in a ZIP", {"d.zip": 500 * M, "d.zip#/x.cue": 1, "d.zip#/x.bin": 600 * M}, {"source": "d.zip#/x.cue"}),
        ("the disc's folder and the patch's", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M, "a/b/data1.hdr": 1,
                                               "a/b/data1.cab": 5 * M}, {"source": "CD", "patch": "a/b"}),
        ("the same, the patch's shallower", {"x/y/CD/DATA1.HDR": 1, "x/y/CD/DATA1.CAB": 200 * M, "data1.hdr": 1,
                                             "data1.cab": 5 * M}, {"source": "x/y/CD", "patch": ""}),
        ("one folder alone, its movies beside", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 5 * M, "CD/VIDEO/C1.AVI": 9},
         {"source": "CD"}),
        ("one folder alone, a big cabinet", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M}, {"source": "CD"}),
        ("the patch alone", {"P12/data1.hdr": 1, "P12/data1.cab": 5 * M, "P12/Setup.exe": 9}, {"patchOnly": True}),
        ("an image beside a big cabinet: no patch", {"a.iso": 600 * M, "CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M},
         {"source": "a.iso"}),
        ("a .7z", {"a.7z": 500 * M}, {"packed": True}),
        ("a .bin alone", {"a.bin": 600 * M}, {"nocue": True}),
        ("nothing of the disc", {"a.png": 1}, None),
    ]
    with Page(a, work, "13") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=copy")
        panel(c, "folder-copy")
        for name, sizes, want in rules:
            got = c.eval("(() => { const s = " + json.dumps(sizes) + ";"
                         " return gameFolder.discIn(Object.keys(s), (n) => s[n] || 0); })()")
            check(f"13 {name}", got == want, got)

    # 14. The site's layout: the root page sends visitors on to /mech3/, and no step asked the server for anything
    # outside /mech3/ (serve.py lists such requests): the page's paths are all relative.
    with Page(a, work, "14-root") as p, Chrome(profile, a.chrome) as c:
        c.open(f"http://127.0.0.1:{PORT}/")
        at = None
        for _ in range(100):
            at = c.eval("location.pathname + '|' + !!document.getElementById('folder-pick')")
            if at == "/mech3/|true":
                break
            time.sleep(0.1)
        check("14 the root page sends visitors on to the game's page", at == "/mech3/|true", at)
    outside = {}
    for d in sorted(os.listdir(work)):
        log = os.path.join(work, d, "outside.log")
        if os.path.exists(log):
            with open(log) as f:
                outside[d] = f.read().split("\n")[:5]
    check("14 nothing asked for outside /mech3/", not outside, outside)

    print("all game folder checks pass" if not bad else f"{bad} game folder checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
