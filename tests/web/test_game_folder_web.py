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
  2. copy: the box at once (the big button, "Or pick a folder", the drop), the
     copy's step, percent and note, the copy made (no movies, the mark last),
     the files read;
  3. copy again: used without asking;
  4. in place, the parent of the game folder picked: found, read;
  5. in place again: used without asking where the browser still allows the
     folder; where it asks again (queryPermission said "prompt"), "Continue";
  6. "Remove game files": two clicks; the copy and the remembered folder
     gone, the box asks again; the saves still there (?savecheck=read);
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
 11. picked in place, a packed image (.7z), a .bin without its .cue and a Nero
     image (.nrg): each told what to do, the buttons there again;
 12. the patch alone, and a folder of something else (what was looked for and
     how many files);
 13. every copy the page sees in what was given, from names and sizes: the
     disc's three forms, the patch beside them (a folder or inside a ZIP; of
     two the smaller cabinet's), an image beside a big cabinet two copies, an
     installed game loose and in a ZIP; and why there is none;
 15. a folder with a ZIP of the game and the game unpacked: asked which, both
     listed; the one chosen started;
 16. a folder of 1,502 other files: "Looking through ... (N files)" rising as
     it goes, then what was looked for and the count;
 17. the folder picker closed (as Chrome's ends on a folder it keeps from
     pages) and refused: each said, the big button suggested;
 18. a .cue dropped on the page without its tracks: asked for them together;
 14. the root page sends visitors on, and nothing was asked for outside
     /mech3/.

  test_game_folder_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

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


BOX = """(() => { const p = document.getElementById('folder'); if (!p || p.hidden) return null;
  const t = (id) => { const e = document.getElementById(id); return e && !e.hidden ? e.textContent : null; };
  return { mode: p.dataset.mode, say: t('folder-say'), what: t('folder-what'), step: t('folder-step'),
           note: t('folder-note'), files: t('folder-files'), pick: t('folder-pick'), cont: t('folder-continue'),
           choices: [...document.querySelectorAll('#folder-choices button')].map((b) => b.textContent) }; })()"""


def boxed(c, mode, secs=30, want=None):
    """Waits for the game files box in `mode` (start, said, choose, busy), and `want` of it; its words, else None."""
    for _ in range(secs * 10):
        s = c.eval(BOX)
        if s and s["mode"] == mode and (want is None or want(s)):
            return s
        time.sleep(0.1)
    return None


# The browser's own folder permission said to be "ask" (as after a restart, without Chrome's lasting permission):
# set before the page's scripts run, for this tab.
ASK_AGAIN = ("FileSystemHandle.prototype.queryPermission = async function () { return 'prompt'; };")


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

    # 2. The copy made: the box at once, the big button, a folder, the drop; the copy's progress and its note.
    copy_url = base + "?source=folder&route=copy&copyfrom=server" + check_files
    with Page(a, work, "2-copy") as p, Chrome(profile, a.chrome) as c:
        c.open(copy_url)
        s = boxed(c, "start") or {}
        check("2 the box asks: the big button, a folder, the drop", s.get("files") == "Pick your game files to play"
              and s.get("pick") == "Or pick a folder" and "Read where they are; nothing is sent anywhere." in (s.get("what") or "")
              and "drop the files or the folder here" in (c.eval("document.getElementById('folder-start').textContent") or ""), s)
        t = time.time()
        press(c, "folder-pick")
        b = boxed(c, "busy", 30, lambda s: "%" in (c.eval("document.getElementById('folder-progress').textContent") or ""))
        check("2 copying: the step, the percent, the note", bool(b) and b["step"] == "Copying the game into this browser"
              and (b["note"] or "").startswith("Copies about 400 MB (without the movies) into this browser's private storage"), b)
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
        check("3 the copy used again, no box", ok and hidden, d)

    # 4. In place: the folder above the game picked (the site's storage, the copy one level down).
    place_url = base + "?source=folder&route=inplace&pickfrom=opfs&pickdir=." + check_files
    with Page(a, work, "4-inplace") as p, Chrome(profile, a.chrome) as c:
        c.open(place_url)
        boxed(c, "start")
        press(c, "folder-pick")
        ok, d = files_ok(p.result(), "inplace")
        check("4 the game found inside the picked folder, read in place", ok, d)

    # 5. In place, remembered: used without asking where the browser still allows it; else "Continue".
    with Page(a, work, "5-inplace-again") as p, Chrome(profile, a.chrome) as c:
        c.open(place_url)
        ok, d = files_ok(p.result(), "inplace")
        check("5 the remembered folder used again, no box", ok and c.eval("document.getElementById('folder').hidden"), d)
    with Page(a, work, "5-continue") as p, Chrome(profile, a.chrome) as c:
        c.call("Page.enable")  # a new document's script runs only with the Page domain on
        c.call("Page.addScriptToEvaluateOnNewDocument", source=ASK_AGAIN)
        c.open(place_url)
        s = boxed(c, "start", 30, lambda s: s["cont"]) or {}
        check("5 the browser asks again: Continue offered", (s.get("cont") or "").startswith("Continue with"), s)
        press(c, "folder-continue")
        ok, d = files_ok(p.result(), "inplace")
        check("5 continued and read", ok, d)

    # 6. Removed, the saves kept.
    with Page(a, work, "6-remove") as p, Chrome(profile, a.chrome) as c:
        c.call("Page.enable")  # a new document's script runs only with the Page domain on
        c.call("Page.addScriptToEvaluateOnNewDocument", source=ASK_AGAIN)
        c.open(base + "?source=folder&route=inplace")
        boxed(c, "start", 30, lambda s: s["cont"])
        press(c, "remove-game")
        time.sleep(0.3)
        press(c, "remove-game")
        time.sleep(2.0)  # removed; the page starts over
        s = boxed(c, "start") or {}
        copy = c.eval(OPFS_COPY)
        check("6 removed: no copy, the folder forgotten", copy is None and s and not s.get("cont"), {"copy": copy, "box": s})
    with Page(a, work, "6-saves") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=read")
        files = (p.result() or {}).get("files", {})
        check("6 the saves kept", "pilots/Bob.mw3" in files and "settings.reg" in files, sorted(files))

    # 7. The copy through a worker's sync handle.
    with Page(a, work, "7-worker") as p, Chrome(profile, a.chrome) as c:
        c.open(copy_url + "&opfswrite=worker")
        boxed(c, "start")
        t = time.time()
        press(c, "folder-pick")
        ok, d = files_ok(p.result(600), "copy")
        top = c.eval(OPFS_COPY)
        check(f"7 copied by the worker ({time.time() - t:.0f} s) and read", ok and top == top_want, d)

    # 8. A month unused.
    with Page(a, work, "8-month") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?savecheck=read")
        p.result()
        c.eval(f"localStorage.setItem('mw3.gameCopy.lastUse', String(Date.now() - 31 * 24 * 3600 * 1000))")
        c.open(base + "?source=folder&route=copy")
        s = boxed(c, "start", 30, lambda s: s["say"]) or {}
        copy = c.eval(OPFS_COPY)
        check("8 dropped after a month, said", copy is None and "a month unused" in (s.get("say") or ""), {"copy": copy, "box": s})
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
        boxed(c, "start")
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
        boxed(c, "start")
        c.eval(broken)
        press(c, "folder-pick")
        r = p.result(60) or {}
        status = c.eval("document.getElementById('problem').textContent")
        check("10 a folder the game cannot start from, said", "cannot start" in r.get("problem", "")
              and "the folder has an empty or missing zbd" in (status or ""), {"problem": r.get("problem"), "page": status})
        c.eval("gameFolder.removeGameFiles()")  # the folder forgotten: the next in-place steps pick their own

    # 11. What the page cannot use, said plainly, picked in place: a packed image, a .bin without its .cue, a Nero
    # image (the installer reads none).
    def opfs_tree(name, files):
        """JS: a folder in the site's storage holding `files` ({path: text}), to be picked in place."""
        return ("(async () => { const top = await navigator.storage.getDirectory();"
                f" const d = await top.getDirectoryHandle('{name}', {{create: true}});"
                " for (const [path, text] of Object.entries(" + json.dumps(files) + ")) {"
                "  let dir = d; const parts = path.split('/');"
                "  for (const q of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(q, {create: true});"
                "  const w = await (await dir.getFileHandle(parts[parts.length - 1], {create: true})).createWritable();"
                "  await w.write(text); await w.close(); } return true; })()")
    for case, files, want in (("7z", ["MechWarrior 3 (USA).7z"], '"7z" holds a disc image packed as .7z or .rar, which the '
                                                                 "page can't unpack. Unpack it first"),
                              ("bin", ["MechWarrior 3 (USA) (Track 1).bin"], '"bin" has a disc image\'s .bin without its '
                                                                             ".cue. Give the .cue and its .bin files together."),
                              ("nrg", ["MechWarrior 3.nrg"], '"nrg" holds a Nero image (.nrg), which the page can\'t read. '
                                                             "Convert it to an .iso first")):
        with Page(a, work, "11-" + case) as p, Chrome(profile, a.chrome) as c:
            c.open(base + f"?source=folder&route=inplace&pickfrom=opfs&pickdir={case}")
            boxed(c, "start")
            c.eval(opfs_tree(case, {f: "x" for f in files}))
            press(c, "folder-pick")
            s = boxed(c, "said") or {}
            check(f"11 a {case} picked in place, said; the buttons there again", want in (s.get("say") or "")
                  and s.get("files") and s.get("pick"), s)

    # 12. The patch alone and a folder of something else, given as the picker's files, said with what was looked for.
    picked_as = lambda paths: ("(() => { const f = " + json.dumps(paths) + ".map((p) => { const x = new File(['x'], p.split('/').pop());"
                               " Object.defineProperty(x, 'webkitRelativePath', { value: p }); return x; });"
                               " gameFolder.pickedFiles(f); return f.length; })()")
    with Page(a, work, "12-not-game") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace")
        boxed(c, "start")
        c.eval("gameFolder.removeGameFiles()")  # step 9's copy dropped, so the copy route asks again
        c.open(base + "?source=folder&route=copy")
        boxed(c, "start")
        c.eval(picked_as(["MW3 1.2 patch/data1.hdr", "MW3 1.2 patch/data1.cab", "MW3 1.2 patch/Setup.exe"]))
        alone = boxed(c, "said") or {}
        check("12 the patch alone, said", '"MW3 1.2 patch" has the official 1.2 patch, but not the game or the disc. '
              "Give the patch together with your disc image." == alone.get("say"), alone)
        c.eval(picked_as(["Pictures/a.png", "Pictures/b.png", "Pictures/old/c.png"]))
        other = boxed(c, "said", 10, lambda s: "Pictures" in (s["say"] or "")) or {}
        check("12 a folder of something else: what was looked for, how many files", (other.get("say") or "").startswith(
            'No MechWarrior 3 in "Pictures" (3 files looked through). The page looks for an installed MechWarrior 3 '
            "(a folder with Mech3Msg.dll and its zbd folder) or the disc (an .iso, a .cue with its .bin files, or the "
            "disc's own files), loose or in a .zip."), other)

    # 13. Every copy in what was given, from names and sizes (the cabinets: the disc's about 200 MB, the patch's 5).
    M = 1 << 20
    D = lambda form, source, patch=None: dict({"kind": "disc", "form": form, "source": source}, **({"patch": patch} if patch is not None else {}))
    rules = [
        ("a cue and its tracks", {"MW3/a.cue": 1, "MW3/a (Track 1).bin": 600 * M}, [D("cue", "MW3/a.cue")], None),
        ("an image with the patch's folder", {"a.iso": 600 * M, "p/data1.hdr": 1, "p/data1.cab": 5 * M},
         [D("image", "a.iso", "p")], None),
        ("an image with the patch's ZIP", {"a.iso": 600 * M, "p.zip": 5 * M, "p.zip#/P12/data1.hdr": 1,
                                           "p.zip#/P12/data1.cab": 5 * M}, [D("image", "a.iso", "p.zip#/P12")], None),
        ("a cue in a ZIP", {"d.zip": 500 * M, "d.zip#/x.cue": 1, "d.zip#/x.bin": 600 * M}, [D("cue", "d.zip#/x.cue")], None),
        ("the disc's folder and the patch's", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M, "a/b/data1.hdr": 1,
                                               "a/b/data1.cab": 5 * M}, [D("folder", "CD", "a/b")], None),
        ("the same, the patch's shallower", {"x/y/CD/DATA1.HDR": 1, "x/y/CD/DATA1.CAB": 200 * M, "data1.hdr": 1,
                                             "data1.cab": 5 * M}, [D("folder", "x/y/CD", "")], None),
        ("one folder alone, its movies beside", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 5 * M, "CD/VIDEO/C1.AVI": 9},
         [D("folder", "CD")], None),
        ("one folder alone, a big cabinet", {"CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M}, [D("folder", "CD")], None),
        ("an image beside a big cabinet: two copies, no patch", {"a.iso": 600 * M, "CD/DATA1.HDR": 1, "CD/DATA1.CAB": 200 * M},
         [D("folder", "CD"), D("image", "a.iso")], None),
        ("an installed game and a ZIP of one", {"MechWarrior 3/Mech3Msg.dll": 1, "MechWarrior 3/ZBD/reader.zbd": 1,
                                                "g.zip": 9, "g.zip#/MW3/MECH3MSG.DLL": 1, "g.zip#/MW3/zbd/READER.ZBD": 1},
         [{"kind": "game", "root": "MechWarrior 3"}, {"kind": "game", "root": "g.zip#/MW3"}], None),
        ("a game's files without its zbd", {"G/Mech3Msg.dll": 1}, [], None),
        ("the patch alone", {"P12/data1.hdr": 1, "P12/data1.cab": 5 * M, "P12/Setup.exe": 9}, [], "patch"),
        ("a .7z", {"a.7z": 500 * M}, [], "packed"),
        ("a .nrg", {"a.nrg": 500 * M}, [], "nrg"),
        ("a .bin alone", {"a.bin": 600 * M}, [], "nocue"),
        ("nothing of the game", {"a.png": 1}, [], None),
    ]
    with Page(a, work, "13") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=copy")
        boxed(c, "start")
        for name, sizes, copies, why in rules:
            got = c.eval("(() => { const s = " + json.dumps(sizes) + ";"
                         " return gameFolder.copiesIn(Object.keys(s), (n) => s[n] || 0); })()")
            check(f"13 {name}", got == {"copies": copies, "why": why}, got)

    # 15. A folder with a ZIP of the game and the game unpacked beside it: both listed, the player's choice taken
    # (the unpacked one, read in place: its empty reader.zbd says it was the one started).
    game_zip = io.BytesIO()
    with zipfile.ZipFile(game_zip, "w") as z:
        z.writestr("MW3/Mech3Msg.dll", "x")
        z.writestr("MW3/zbd/reader.zbd", "x")
    zip_in = ("(async () => { const d = await (await navigator.storage.getDirectory()).getDirectoryHandle('both');"
              " const w = await (await d.getFileHandle('MW3 backup.zip', {create: true})).createWritable();"
              f" await w.write(Uint8Array.from(atob('{base64.b64encode(game_zip.getvalue()).decode()}'), (ch) => ch.charCodeAt(0)));"
              " await w.close(); return true; })()")
    with Page(a, work, "15-both") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace&pickfrom=opfs&pickdir=both")
        boxed(c, "start")
        c.eval(opfs_tree("both", {"MechWarrior 3/Mech3Msg.dll": "x", "MechWarrior 3/zbd/reader.zbd": ""}))
        c.eval(zip_in)
        press(c, "folder-pick")
        s = boxed(c, "choose") or {}
        check("15 a ZIP and an unpacked copy: asked which, both listed", s.get("say") == '"both" holds 2 copies of '
              "MechWarrior 3. Which one?" and s.get("choices") == ['"MechWarrior 3": MechWarrior 3, installed',
                                                                    '"MW3 backup.zip › MW3": MechWarrior 3, installed'], s)
        c.eval("document.querySelector('#folder-choices button').click()")
        r = p.result(60) or {}
        check("15 the one chosen started (in place)", "cannot start" in r.get("problem", "") and r.get("source") == "inplace",
              {"problem": r.get("problem"), "source": r.get("source")})
        c.eval("gameFolder.removeGameFiles()")

    # 16. A folder with nothing usable: the scan's count as it goes, then what was looked for.
    WATCH = ("(() => { window.mw3Steps = []; new MutationObserver(() => window.mw3Steps.push("
             "document.getElementById('folder-step').textContent)).observe(document.getElementById('folder-step'),"
             " { childList: true, characterData: true, subtree: true }); return true; })()")
    junk = {f"photos/{i // 100}/img{i}.jpg": "x" for i in range(1500)}
    junk.update({"notes.txt": "x", "setup.exe": "x"})
    with Page(a, work, "16-nothing") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace&pickfrom=opfs&pickdir=Downloads")
        boxed(c, "start")
        c.eval(opfs_tree("Downloads", junk))
        c.eval(WATCH)
        press(c, "folder-pick")
        s = boxed(c, "said", 60) or {}
        steps = c.eval("window.mw3Steps") or []
        counts = [int(x.rsplit("(", 1)[1].split()[0].replace(",", "")) for x in steps
                  if x.startswith('Looking through "Downloads"… (') and (x.endswith(" files)") or x.endswith("(1 file)"))]
        # Said while looking (the first file at once, then every 100 ms), not only before and after.
        check('16 the scan said as it goes: Looking through "Downloads"… (N files), rising to the whole',
              counts == sorted(counts) and counts[-1] == len(junk) and any(0 < x < len(junk) for x in counts)
              and "(1 file)" in "".join(steps), steps)
        check("16 nothing usable: what was looked for, the count", (s.get("say") or "").startswith(
            f'No MechWarrior 3 in "Downloads" ({len(junk):,} files looked through). The page looks for an installed'), s)

    # 17. The browser refusing a folder (Chrome keeps the home folder, Desktop, Downloads from pages: its picker
    # then ends as if closed), and refusing outright: each said, the big button suggested.
    for case, err, want in (("closed", "AbortError", "No folder was picked. If the browser said it can't open that "
                                                     "folder: browsers keep some folders (your home folder, Desktop, "
                                                     "Downloads) from pages. Pick the files themselves with the big button"),
                            ("refused", "SecurityError", "The browser would not let the page read that folder (not "
                                                         "allowed). Pick the files themselves with the big button")):
        with Page(a, work, "17-" + case) as p, Chrome(profile, a.chrome) as c:
            c.open(base + "?source=folder&route=inplace")
            boxed(c, "start")
            c.eval(f"window.showDirectoryPicker = async () => {{ throw new DOMException('not allowed', '{err}'); }}")
            press(c, "folder-pick")
            s = boxed(c, "said") or {}
            check(f"17 a folder the browser {case}, said", want in (s.get("say") or "") and s.get("files"), s)

    # 18. A drop on the page: files dropped (a cue sheet alone, here) are looked through as if picked.
    DROP = ("(() => { const dt = new DataTransfer(); dt.items.add(new File(['FILE \"x (Track 1).bin\" BINARY'], 'x.cue'));"
            " const at = document.getElementById('folder-start'); const r = at.getBoundingClientRect();"
            " for (const t of ['dragenter', 'dragover', 'drop']) at.dispatchEvent(new DragEvent(t, { dataTransfer: dt,"
            " bubbles: true, cancelable: true, clientX: r.left + 5, clientY: r.top + 5 })); return true; })()")
    with Page(a, work, "18-drop") as p, Chrome(profile, a.chrome) as c:
        c.open(base + "?source=folder&route=inplace")
        boxed(c, "start")
        c.eval(DROP)
        s = boxed(c, "said") or {}
        check("18 a dropped .cue without its tracks: asked for them together", s.get("say", "").startswith(
            '"x.cue" needs its .bin file (x (Track 1).bin). Pick the .cue and its .bin files together'), s)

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
