#!/usr/bin/env python3
"""The install from the disc in the page (upgrades/web/web_install.cpp,
game-folder.js's install; docs/web-trial.md, Disc images): the native
install_from_disc run in the browser on a picked disc, its files kept in the
site's storage as they are written, the finished install made the game's
copy.

The disc is the native tests' made-up one (tests/test_program.cpp,
disc_fixture_for_the_web: the 1.2 patch's cabinet built into an ISO 9660
image, a cue sheet with a data and an audio track, and the disc's folder),
written with the native install of each form beside it (the cue's with its
music, the image's also with the patch). In headless, muted Chrome, served as
a static host would serve it, a new profile per case:
  - the cue sheet, through the picker's files (Firefox, Safari), with a stray
    file beside it: its audio track the copy's music;
  - the image, picked in place (Chrome: a folder handle, the kind the picker
    gives, from the site's storage);
  - the disc's folder, its parent picked, through the picker's files;
  - a ZIP of the cue and its tracks (deflated), the big button in place:
    inflated as read;
  - the image, and the cue with its tracks, the big button's file input;
  - a ZIP of the image (stored, read where it lies) with the official 1.2
    patch's folder, through the picker's files: the copy the native install
    with the patch;
  - the image with the patch's own ZIP, in place: the same.
For each: found and installing at once, no second button (the box's states
recorded through a MutationObserver), its progress and the note beneath
(naming the patch when there is one); installed; the copy file for file the
same as the native install (SHA-256), the movies left out, the mark last; no
staging left; the next visit plays from the copy (?filecheck=, the CRC32 of a
file read through fopen). Through the big button: a ZIP of the cue in place
(its picker handed the handles), the image and the cue with its tracks through
its file input (DevTools' setFileInputFiles: the files where they lie); a cue
alone through the file input, asked for its tracks with nothing started.
Then what must be refused, with nothing kept: a damaged image (one byte of
the cabinet changed), a damaged ZIP (one byte of a deflated track), a damaged
patch (one byte of its cabinet).

With --real-zip <a ZIP of the disc's cue and tracks> and --reference <the
installed 1.0 folder>: the real disc installed from the ZIP, read in place
where it lies (never changed), compared with that folder, its CD audio the
music. A second --real-zip is given through the picker's files, with
--patch-zip <the official patch's ZIP>: the copy the 1.0 folder with the
patch's 28 data files as --reference-12 <the installed 1.2 folder> has them
(the importer takes those; the exe and readmes stay the disc's).

  test_disc_web.py --web <build-web dir> --native <build dir> --work <scratch dir> [--real-zip X ...]

Nothing leaves this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import struct
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
TOOLS = os.path.join(ROOT, "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8781


class Page:
    def __init__(self, a, out, files, singles=()):
        self.a, self.out, self.files, self.singles, self.last = a, out, files, singles, None
        os.makedirs(out, exist_ok=True)

    def __enter__(self):
        self.server = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(self.a.web, "web"), "--out", self.out,
             "--files", self.files, "--port", str(PORT)] + [f"--file={rel}={path}" for rel, path in self.singles],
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
                time.sleep(0.2)
                with open(path) as f:
                    r = json.load(f)
                os.remove(path)
                self.last = r
                return r
            time.sleep(0.1)
        return None


BOX_FN = """() => { const p = document.getElementById('folder'); if (!p || p.hidden) return null;
  const t = (id) => { const e = document.getElementById(id); return e && !e.hidden ? e.textContent : null; };
  return { mode: p.dataset.mode, say: t('folder-say'), step: t('folder-step'), progress: t('folder-progress'),
           note: t('folder-note') }; }"""
BOX = f"({BOX_FN})()"
# Every state the box shows from now on, kept in sessionStorage (it outlives the page's reload into the game).
RECORD = """(() => { const box = """ + BOX_FN + """;
  const snap = () => { const s = box(); if (!s) return; const k = JSON.stringify(s);
    const all = JSON.parse(sessionStorage.getItem('mw3.seen') || '[]');
    if (all[all.length - 1] !== k) all.push(k), sessionStorage.setItem('mw3.seen', JSON.stringify(all.slice(-500))); };
  new MutationObserver(snap).observe(document.getElementById('folder'),
                                     { subtree: true, childList: true, characterData: true, attributes: true });
  snap(); return true; })()"""
SEEN = "JSON.parse(sessionStorage.getItem('mw3.seen') || '[]').map((k) => JSON.parse(k))"


def boxed(c, mode, secs=60, want=None):
    """Waits for the game files box in `mode` (start, said, choose, busy), and `want` of it; its words, else None."""
    for _ in range(secs * 10):
        s = c.eval(BOX)
        if s and s["mode"] == mode and (want is None or want(s)):
            return s
        time.sleep(0.1)
    return None


def set_input(c, paths):
    """The big button's file input given files from this machine, as the picker would (DevTools; its change fires)."""
    doc = c.call("DOM.getDocument")["root"]["nodeId"]
    node = c.call("DOM.querySelector", nodeId=doc, selector="#files-input")["nodeId"]
    c.call("DOM.setFileInputFiles", nodeId=node, files=paths)


# The big button in place (Chrome): its picker handed the files of a folder in the site's storage, as handles.
OPEN_PICKER = """(() => { window.showOpenFilePicker = async () => {
  const d = await (await navigator.storage.getDirectory()).getDirectoryHandle('picked'), out = [];
  for await (const [, h] of d.entries()) if (h.kind === 'file') out.push(h);
  return out; }; return true; })()"""


def press(c, button):
    r = c.eval(f"(() => {{ const b = document.getElementById('{button}'); b.scrollIntoView({{block: 'center'}});"
               " const r = b.getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; })()")
    c.click(*r)


def sha_tree(top, skip_video=True):
    out = {}
    for r, _, fs in os.walk(top):
        rel_root = os.path.relpath(r, top).replace(os.sep, "/")
        if skip_video and rel_root.split("/")[0].lower() == "video":
            continue
        for f in fs:
            rel = f if rel_root == "." else rel_root + "/" + f
            with open(os.path.join(r, f), "rb") as h:
                out[rel] = hashlib.sha256(h.read()).hexdigest()
    return out


COPY_SHA = """(async () => {
  let d;
  try { d = await (await navigator.storage.getDirectory()).getDirectoryHandle('mw3-game'); } catch (e) { return null; }
  const out = {};
  const walk = async (h, pre) => { for await (const [n, e] of h.entries()) {
    if (e.kind === 'directory') { await walk(e, pre + n + '/'); continue; }
    const b = await (await e.getFile()).arrayBuffer();
    out[pre + n] = [...new Uint8Array(await crypto.subtle.digest('SHA-256', b))].map((x) => x.toString(16).padStart(2, '0')).join('');
  } };
  await walk(d, '');
  return out;
})()"""
STAGE_LEFT = """(async () => { const top = await navigator.storage.getDirectory(), left = [];
  for (const n of ['mw3-install-stage', 'mw3-zip-stage']) { try { await top.getDirectoryHandle(n); left.push(n); } catch (e) {} }
  return left.length ? left : false; })()"""


def picked_files(paths):
    """JS: the served files as the picker's Files, each at its path under a picked folder, handed to the page."""
    return ("(async () => { const files = []; for (const [url, path] of " + json.dumps(paths) + ") {"
            " const f = new File([await (await fetch(url)).blob()], path.split('/').pop());"
            " Object.defineProperty(f, 'webkitRelativePath', { value: path }); files.push(f); }"
            " gameFolder.pickedFiles(files); return files.length; })()")


def opfs_folder(name, paths):
    """JS: the served files into a folder in the site's storage, to be picked in place."""
    return ("(async () => { const top = await navigator.storage.getDirectory();"
            f" const d = await top.getDirectoryHandle('{name}', {{create: true}});"
            " for (const [url, path] of " + json.dumps(paths) + ") {"
            "  let dir = d; const parts = path.split('/');"
            "  for (const p of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(p, {create: true});"
            "  const w = await (await dir.getFileHandle(parts[parts.length - 1], {create: true})).createWritable();"
            "  await (await fetch(url)).body.pipeTo(w); }"
            " return true; })()")


def wav_sha(pcm_chunks, size):
    """The SHA-256 of a CD track as the installer writes it: a plain 44-byte WAV header (16-bit stereo, 44.1 kHz)."""
    h = hashlib.sha256(b"RIFF" + struct.pack("<I", 36 + size) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 2, 44100, 176400, 4, 16)
                       + b"data" + struct.pack("<I", size))
    for c in pcm_chunks:
        h.update(c)
    return h.hexdigest()


def music_of_zip(path):
    """music/trackNN.wav's SHA-256s for a ZIP of a cue sheet and its .bin tracks: each AUDIO track from its INDEX 01."""
    out = {}
    with zipfile.ZipFile(path) as z:
        cue = next(n for n in z.namelist() if n.lower().endswith(".cue"))
        file, track, audio = None, None, False
        for line in z.read(cue).decode("latin-1").splitlines():
            w = line.split()
            if w[:1] == ["FILE"]:
                file = line[line.index('"') + 1:line.rindex('"')]
            elif w[:1] == ["TRACK"]:
                track, audio = int(w[1]), w[2] == "AUDIO"
            elif w[:2] == ["INDEX", "01"] and audio:
                m, sec, fr = (int(x) for x in w[2].split(":"))
                skip = ((m * 60 + sec) * 75 + fr) * 2352
                entry = (os.path.dirname(cue) + "/" if os.path.dirname(cue) else "") + file
                size = z.getinfo(entry).file_size - skip
                with z.open(entry) as f:
                    f.read(skip)
                    out[f"music/track{track:02d}.wav"] = wav_sha(iter(lambda: f.read(1 << 20), b""), size)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--native", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome", default=None)
    ap.add_argument("--real-zip", action="append", default=[])
    ap.add_argument("--patch-zip", default=None)
    ap.add_argument("--reference", default=None)
    ap.add_argument("--reference-12", default=None)
    a = ap.parse_args()
    from cdp import Chrome
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    fixture = os.path.join(work, "fixture")
    os.makedirs(fixture)
    env = dict(os.environ, MW3_DISC_FIXTURE=fixture, MW3_TEST="disc_fixture_for_the_web", SDL_AUDIO_DRIVER="dummy")
    made = subprocess.run([os.path.join(a.native, "mw3tests")], env=env, capture_output=True, text=True)
    if made.returncode or not os.path.isdir(os.path.join(fixture, "native-iso")):
        print("FAIL the made-up disc: " + made.stdout[-500:] + made.stderr[-500:])
        return 1
    # A damaged image: one byte of the cabinet (the image's first file, at sector 20) changed.
    with open(os.path.join(fixture, "disc.iso"), "rb") as f:
        img = bytearray(f.read())
    cab = os.path.getsize(os.path.join(fixture, "drive", "DATA1.CAB"))
    img[20 * 2048 + cab // 2 + 977] ^= 0x10
    os.makedirs(os.path.join(fixture, "bad"))
    with open(os.path.join(fixture, "bad", "disc.iso"), "wb") as f:
        f.write(img)
    # The official 1.2 patch: its folder, its ZIP, and its folder with one byte of the cabinet changed.
    patch_dir = os.path.join(ROOT, "game", "patch-1.2", "MechWarrior-3_Patch_Win_EN_Patch-12-US")
    shutil.copytree(patch_dir, os.path.join(fixture, "patch"))
    shutil.copy(patch_dir + ".zip", os.path.join(fixture, "patch.zip"))
    shutil.copytree(patch_dir, os.path.join(fixture, "badpatch"))
    with open(os.path.join(fixture, "badpatch", "data1.cab"), "r+b") as f:
        f.seek(os.path.getsize(f.name) // 2 + 333)
        b = f.read(1)
        f.seek(-1, 1)
        f.write(bytes([b[0] ^ 0x10]))
    patch_names = sorted(os.listdir(patch_dir))
    # ZIPs of the disc: the cue and its tracks deflated, the image stored; a damaged one (a byte of Track 1's data).
    cue_files = ["disc.cue", "disc (Track 1).bin", "disc (Track 2).bin"]
    with zipfile.ZipFile(os.path.join(fixture, "cue.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        for n in cue_files:
            z.write(os.path.join(fixture, n), "MW3/" + n)
    with zipfile.ZipFile(os.path.join(fixture, "iso.zip"), "w", zipfile.ZIP_STORED) as z:
        z.write(os.path.join(fixture, "disc.iso"), "disc.iso")
    with zipfile.ZipFile(os.path.join(fixture, "cue.zip")) as z:
        info = z.getinfo("MW3/disc (Track 1).bin")
    with open(os.path.join(fixture, "cue.zip"), "rb") as f:
        zb = bytearray(f.read())
    zb[info.header_offset + 30 + len(info.filename.encode()) + len(info.extra) + info.compress_size // 2] ^= 0x10
    os.makedirs(os.path.join(fixture, "badzip"))
    with open(os.path.join(fixture, "badzip", "cue.zip"), "wb") as f:
        f.write(zb)
    files_url = lambda rel: "files/" + "/".join(p for p in rel.split("/"))
    base = f"http://127.0.0.1:{PORT}/mech3/index.html?source=folder"
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {str(detail)[:400]}")

    def install_case(name, route, give, native=None, music=None, reference=None, extra_sha=None, serve=(),
                     patch=False, secs=300, want_tree=None, how="folder", found=None):
        """native: the fixture's install to match (music: its music folder); reference: an installed folder to
        match instead, the installer's note and record and extra_sha's files (the music) on top. how: "folder"
        (or a picked folder), "files" (the big button: in place its picker's handles, else its file input given
        `give`'s fixture files from this machine); found: words the box says it found."""
        out = os.path.join(work, name.split()[0].strip(",") + str(len(os.listdir(work))))
        profile = out + "-profile"
        url = f"{base}&route={route}" + ("&pickfrom=opfs&pickdir=picked" if route == "inplace" else "")
        with Page(a, out, fixture, serve) as p, \
                Chrome(profile, a.chrome) as c:
            c.open(url)
            boxed(c, "start")
            c.eval(RECORD)
            t = time.time()
            if route == "inplace":
                c.eval(opfs_folder("picked", give))
                if how == "files":
                    c.eval(OPEN_PICKER)
                press(c, "folder-files" if how == "files" else "folder-pick")
            elif how == "files":
                set_input(c, [os.path.join(fixture, rel) for rel in give])
            else:
                c.eval(picked_files(give))
            # One copy found: installing at once, no second button; the progress with its note beneath.
            r = (p.result(secs) or {}).get("install", {})
            states = c.eval(SEEN) or (time.sleep(2.0), c.eval(SEEN))[1] or []  # read again past the reload
            b = next((x for x in states if x["mode"] == "busy" and (x["step"] or "").startswith("Installing:")
                      and "%" in (x["progress"] or "")), None)
            check(f"{name}: found, installing at once with its progress and the note", bool(b)
                  and "Installs about 400 MB into this browser's private storage; nothing is sent anywhere." in b["note"]
                  and ("official 1.2 patch goes in too" in b["note"]) == patch and (b["say"] or "").startswith("Found ")
                  and (found is None or found in b["say"]) and not any(x["mode"] in ("said", "choose") for x in states),
                  b or states[-4:])
            took = time.time() - t
            heap = (p.last or {}).get("js_heap_mb")
            sha = c.eval(COPY_SHA) or {}
            if reference is None:
                want = dict(sha_tree(os.path.join(fixture, native)))
                if music:
                    want.update({"music/" + k: v for k, v in sha_tree(os.path.join(fixture, music)).items()})
            else:
                want = dict(want_tree if want_tree is not None else sha_tree(reference))
                want.update(extra_sha or {})
            mark = sha.pop("copy-complete.json", None)
            # Named apart: the install's note (it names where the disc was) and its record of the files (the native
            # one lists the movies and not the music, which it puts elsewhere), each compared as text less those lines.
            if reference is None:
                ref_dir = os.path.join(fixture, native)
                page_text = lambda rel: c.eval(f"(async () => {{ let d = await (await navigator.storage.getDirectory())"
                                               f".getDirectoryHandle('mw3-game'); return await (await (await d.getFileHandle("
                                               f"'{rel}')).getFile()).text(); }})()") or ""
                for rel, keep in (("mw3-install.txt", lambda l: not l.startswith("source=")),
                                  ("rebuild-files.sha256", lambda l: not any(x in l.lower() for x in
                                                                             ("video/", "music/", "mw3-install.txt")))):
                    with open(os.path.join(ref_dir, rel)) as f:
                        native_lines = [l for l in f.read().splitlines() if keep(l)]
                    page_lines = [l for l in page_text(rel).splitlines() if keep(l)]
                    if rel in sha and native_lines == page_lines and native_lines:
                        sha[rel] = want[rel]

            differ = sorted(k for k in set(want) | set(sha) if want.get(k) != sha.get(k)
                            and not (reference is not None and k not in want
                                     and k in ("mw3-install.txt", "rebuild-files.sha256")))  # the installer's own
            check(f"{name}: installed ({took:.0f} s), the copy the native install's file for file",
                  r.get("ok") and not differ and mark and not any(k.lower().startswith("video/") for k in sha),
                  {"ok": r.get("ok"), "summary": r.get("summary"), "version": r.get("version"), "files": r.get("copy"),
                   "differ": differ[:8], "of": len(want), "music": sorted(k for k in sha if k.startswith("music/")),
                   "heap_mb": heap})
            left = c.eval(STAGE_LEFT)
            check(f"{name}: no staging left", left is False, left)
            time.sleep(2.0)  # the page starts over into the copy
            c.open(url + "&filecheck=zbd/reader.zbd")
            r2 = p.result(60) or {}
            got = (r2.get("files") or {}).get("zbd/reader.zbd", {}).get("crc")
            with open(os.path.join(fixture, native, "zbd", "reader.zbd") if reference is None
                      else os.path.join(reference, "zbd", "reader.zbd"), "rb") as f:
                want_crc = zlib.crc32(f.read())
            check(f"{name}: the next visit plays from the copy", r2.get("source") == "copy" and got == want_crc,
                  {"source": r2.get("source"), "crc": got == want_crc})

    def refused_case(name, give, words, secs=120):
        out = os.path.join(work, "refused" + str(len(os.listdir(work))))
        with Page(a, out, fixture) as p, Chrome(out + "-profile", a.chrome) as c:
            c.open(f"{base}&route=copy")
            boxed(c, "start")
            c.eval(picked_files(give))
            r = (p.result(secs) or {}).get("install", {})
            say = (boxed(c, "said", 10) or {}).get("say")
            copy = c.eval(COPY_SHA)
            left = c.eval(STAGE_LEFT)
            check(f"{name}: refused, said, nothing kept", r.get("ok") is False and copy is None and bool(say)
                  and words in (say or "") and left is False, {"summary": r.get("summary"), "say": say, "copy": copy,
                                                                "left": left})

    patch_give = lambda under: [[files_url("patch/" + n), under + n] for n in patch_names]
    install_case("cue, the picker's files", "copy",
                 [[files_url(n), "Picked/" + n] for n in cue_files] + [[files_url("disc.cue"), "Picked/readme.txt"]],
                 "native-cue", music="native-cue-music")
    install_case("iso, in place", "inplace", [[files_url("disc.iso"), "disc.iso"]], "native-iso")
    install_case("drive, its parent picked", "copy",
                 [[files_url("drive/" + n), "Picked/MW3 CD/" + n] for n in ["DATA1.CAB", "DATA1.HDR", "SETUP.EXE"]]
                 + [[files_url("drive/VIDEO/" + n), "Picked/MW3 CD/VIDEO/" + n] for n in ["C1.AVI", "INTRO.AVI"]],
                 "native-drive")
    install_case("a ZIP of the cue (deflated), the big button in place", "inplace",
                 [[files_url("cue.zip"), "MechWarrior 3.zip"]], "native-cue", music="native-cue-music", how="files",
                 found='"MechWarrior 3.zip › MW3/disc.cue": the disc image (.cue and .bin)')
    install_case("the image, the big button's file input", "copy", ["disc.iso"], "native-iso", how="files",
                 found='"disc.iso": the disc image')
    install_case("the cue with its tracks, the big button's file input", "copy", cue_files, "native-cue",
                 music="native-cue-music", how="files", found='"disc.cue": the disc image (.cue and .bin)')
    install_case("a stored ZIP of the image with the patch's folder, the picker's files", "copy",
                 [[files_url("iso.zip"), "Picked/MW3.zip"]] + patch_give("Picked/MW3 1.2 patch/"), "native-iso-patch",
                 patch=True)
    install_case("the image with the patch's ZIP, in place", "inplace",
                 [[files_url("disc.iso"), "disc.iso"], [files_url("patch.zip"), "MechWarrior-3_Patch_Win_EN_Patch-12-US.zip"]],
                 "native-iso-patch", patch=True)

    # A cue sheet given without its tracks: asked for them together, nothing started.
    out = os.path.join(work, "nobins")
    with Page(a, out, fixture) as p, Chrome(out + "-profile", a.chrome) as c:
        c.open(f"{base}&route=copy")
        boxed(c, "start")
        set_input(c, [os.path.join(fixture, "disc.cue")])
        s = boxed(c, "said", 30) or {}
        check("a cue without its tracks, the big button's file input: asked for together", '"disc.cue" needs its .bin files '
              "(disc (Track 1).bin, disc (Track 2).bin). Pick the .cue and its .bin files together" in (s.get("say") or "")
              and c.eval(COPY_SHA) is None and not os.path.exists(os.path.join(out, "result.json")), s)

    refused_case("a damaged image", [[files_url("bad/disc.iso"), "Picked/disc.iso"]], "could not be read")
    refused_case("a damaged ZIP", [[files_url("badzip/cue.zip"), "Picked/disc.zip"]],
                 "disc (Track 1).bin is damaged inside its ZIP")
    refused_case("a damaged patch", [[files_url("disc.iso"), "Picked/disc.iso"]] + [
        [files_url("badpatch/" + n), "Picked/patch/" + n] for n in patch_names], "1.2 patch")

    for i, z in enumerate(a.real_zip[:2]):
        z = os.path.abspath(z)
        if not a.reference or (i == 1 and not (a.patch_zip and a.reference_12)):
            continue
        serve = [("real.zip", z)] + ([("patch.zip", os.path.abspath(a.patch_zip))] if i == 1 else [])
        music = music_of_zip(z)
        if i == 0:  # where it lies, through a folder handle: the page reads the ZIP in place
            install_case("the real disc's ZIP, in place", "inplace", [["files/real.zip", os.path.basename(z)]],
                         reference=a.reference, extra_sha=music, serve=serve, secs=1200)
        else:
            # The 1.0 folder with the patch's 28 data files from the 1.2 folder: the importer takes those and no
            # more. Mech3.exe and the readmes, which the 1.2 folder took from the patch's own setup, stay the disc's.
            ref10, ref12 = sha_tree(a.reference), sha_tree(a.reference_12)
            setup_only = {"Mech3.exe", "readme.doc", "readme.txt", "README-1.0.TXT"}
            patched = {k: v for k, v in ref12.items() if k not in setup_only and ref10.get(k) != v}
            check("the 1.2 folder's patched files are the patch's 28", len(patched) == 28, sorted(patched)[:30])
            install_case("the real disc's ZIP with the real patch's, the picker's files", "copy",
                         [["files/real.zip", "Picked/" + os.path.basename(z)],
                          ["files/patch.zip", "Picked/" + os.path.basename(a.patch_zip)]],
                         reference=a.reference_12, want_tree=dict(ref10, **patched), extra_sha=music, serve=serve,
                         patch=True, secs=1200)

    print("all disc checks pass" if not bad else f"{bad} disc checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
