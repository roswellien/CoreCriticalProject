#!/usr/bin/env python3
"""The install from the disc in the page (upgrades/web/web_install.cpp,
game-folder.js's install; docs/web-trial.md, Disc images): the native
install_from_disc run in the browser on a picked disc, its files kept in the
site's storage as they are written, the finished install made the game's
copy.

The disc is the native tests' made-up one (tests/test_program.cpp,
disc_fixture_for_the_web: the 1.2 patch's cabinet built into an ISO 9660
image, a cue sheet with a data and an audio track, and the disc's folder),
written with the native install of each form beside it. In headless, muted
Chrome, served as a static host would serve it, a new profile per case:
  - the cue sheet, through the picker's files (Firefox, Safari), with a stray
    file beside it;
  - the image, picked in place (Chrome: a folder handle, the kind the picker
    gives, from the site's storage);
  - the disc's folder, its parent picked, through the picker's files.
For each: the page offers the install; installed; the copy file for file the
same as the native install (SHA-256), the movies left out, the mark last; the
staging folder gone; the next visit plays from the copy (?filecheck=, the
CRC32 of a file read through fopen).
Then a damaged image (one byte of the cabinet changed): the install fails,
the page says so, nothing is kept.

With --real-cue <a disc's .cue> and --reference <its installed 1.0 folder>:
the real disc installed the same way and compared with that folder.

  test_disc_web.py --web <build-web dir> --native <build dir> --work <scratch dir> [--real-cue X --reference Y]

Nothing leaves this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
TOOLS = os.path.join(ROOT, "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8781


class Page:
    def __init__(self, a, out, files):
        self.a, self.out, self.files, self.last = a, out, files, None
        os.makedirs(out, exist_ok=True)

    def __enter__(self):
        self.server = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(self.a.web, "web"), "--out", self.out,
             "--files", self.files, "--port", str(PORT)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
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


def panel(c, button, secs=60):
    for _ in range(secs * 10):
        s = c.eval(f"(() => {{ const p = document.getElementById('folder'), b = document.getElementById('{button}');"
                   " return p && !p.hidden && b && !b.hidden ? document.getElementById('folder-say').textContent : null; })()")
        if s is not None:
            return s
        time.sleep(0.1)
    return None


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
STAGE_LEFT = """(async () => { try { await (await navigator.storage.getDirectory()).getDirectoryHandle('mw3-install-stage');
  return true; } catch (e) { return false; } })()"""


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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--native", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome", default=None)
    ap.add_argument("--real-cue", default=None)
    ap.add_argument("--reference", default=None)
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
    files_url = lambda rel: "/files/" + "/".join(p for p in rel.split("/"))
    base = f"http://127.0.0.1:{PORT}/index.html?source=folder"
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {str(detail)[:400]}")

    def install_case(name, route, give, native, reference_sha=None, secs=300):
        out = os.path.join(work, name.split()[0])
        profile = os.path.join(work, "profile-" + name.split()[0])
        url = f"{base}&route={route}" + ("&pickfrom=opfs&pickdir=picked" if route == "inplace" else "")
        with Page(a, out, fixture if not a.real_cue or reference_sha is None else os.path.dirname(a.real_cue)) as p, \
                Chrome(profile, a.chrome) as c:
            c.open(url)
            pick = "folder-pick" if route == "inplace" else "folder-copy"
            panel(c, pick)
            t = time.time()
            if route == "inplace":
                c.eval(opfs_folder("picked", give))
                press(c, "folder-pick")
            else:
                c.eval(picked_files(give))
            say = panel(c, "folder-install")
            check(f"{name}: the install offered", bool(say) and "looks like the MechWarrior 3 disc" in say, say)
            press(c, "folder-install")
            r = (p.result(secs) or {}).get("install", {})
            took = time.time() - t
            heap = (p.last or {}).get("js_heap_mb")
            sha = c.eval(COPY_SHA) or {}
            want = dict(reference_sha if reference_sha is not None else sha_tree(os.path.join(fixture, native)))
            mark = sha.pop("copy-complete.json", None)
            # Named apart: the install's note (it names where the disc was) and its record of the files (the native
            # one lists the movies, the copy has none), each compared as text less those lines.
            if reference_sha is None:
                ref_dir = os.path.join(fixture, native)
                page_text = lambda rel: c.eval(f"(async () => {{ let d = await (await navigator.storage.getDirectory())"
                                               f".getDirectoryHandle('mw3-game'); return await (await (await d.getFileHandle("
                                               f"'{rel}')).getFile()).text(); }})()") or ""
                for rel, keep in (("mw3-install.txt", lambda l: not l.startswith("source=")),
                                  ("rebuild-files.sha256", lambda l: "video/" not in l.lower() and "mw3-install.txt" not in l)):
                    with open(os.path.join(ref_dir, rel)) as f:
                        native_lines = [l for l in f.read().splitlines() if keep(l)]
                    page_lines = [l for l in page_text(rel).splitlines() if keep(l)]
                    if rel in sha and native_lines == page_lines and native_lines:
                        sha[rel] = want[rel]

            differ = sorted(k for k in set(want) | set(sha) if want.get(k) != sha.get(k)
                            and not (reference_sha is not None and k not in want
                                     and k in ("mw3-install.txt", "rebuild-files.sha256")))  # the installer's own
            check(f"{name}: installed ({took:.0f} s), the copy the native install's file for file",
                  r.get("ok") and not differ and mark and not any(k.lower().startswith("video/") for k in sha),
                  {"ok": r.get("ok"), "summary": r.get("summary"), "files": r.get("copy"), "differ": differ[:8],
                   "of": len(want), "heap_mb": heap})
            check(f"{name}: no staging left", c.eval(STAGE_LEFT) is False, "")
            time.sleep(2.0)  # the page starts over into the copy
            c.open(url + "&filecheck=zbd/reader.zbd")
            r2 = p.result(60) or {}
            got = (r2.get("files") or {}).get("zbd/reader.zbd", {}).get("crc")
            with open(os.path.join(fixture if reference_sha is None else a.reference, native if reference_sha is None else "",
                                   "zbd", "reader.zbd"), "rb") as f:
                want_crc = zlib.crc32(f.read())
            check(f"{name}: the next visit plays from the copy", r2.get("source") == "copy" and got == want_crc,
                  {"source": r2.get("source"), "crc": got == want_crc})

    install_case("cue, the picker's files", "copy",
                 [[files_url(n), "Picked/" + n] for n in ["disc.cue", "disc (Track 1).bin", "disc (Track 2).bin"]]
                 + [[files_url("disc.cue"), "Picked/readme.txt"]], "native-cue")
    install_case("iso, in place", "inplace", [[files_url("disc.iso"), "disc.iso"]], "native-iso")
    install_case("drive, its parent picked", "copy",
                 [[files_url("drive/" + n), "Picked/MW3 CD/" + n] for n in ["DATA1.CAB", "DATA1.HDR", "SETUP.EXE"]]
                 + [[files_url("drive/VIDEO/" + n), "Picked/MW3 CD/VIDEO/" + n] for n in ["C1.AVI", "INTRO.AVI"]],
                 "native-drive")

    # A damaged image.
    out = os.path.join(work, "damaged")
    with Page(a, out, fixture) as p, Chrome(os.path.join(work, "profile-damaged"), a.chrome) as c:
        c.open(f"{base}&route=copy")
        panel(c, "folder-copy")
        c.eval(picked_files([[files_url("bad/disc.iso"), "Picked/disc.iso"]]))
        panel(c, "folder-install")
        press(c, "folder-install")
        r = (p.result(120) or {}).get("install", {})
        say = panel(c, "folder-copy", 10)
        copy = c.eval(COPY_SHA)
        check("damaged: refused, said, nothing kept", r.get("ok") is False and copy is None and bool(say)
              and c.eval(STAGE_LEFT) is False, {"summary": r.get("summary"), "say": say, "copy": copy})

    if a.real_cue and a.reference:
        cue_dir = os.path.dirname(os.path.abspath(a.real_cue))
        names = sorted(os.listdir(cue_dir))
        ref = sha_tree(a.reference)
        install_case("the real disc, the picker's files", "copy",
                     [["/files/" + n, "Picked/" + n] for n in names if n.lower().endswith((".cue", ".bin"))],
                     "", reference_sha=ref, secs=900)

    print("all disc checks pass" if not bad else f"{bad} disc checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
