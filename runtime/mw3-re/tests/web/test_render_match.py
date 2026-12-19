#!/usr/bin/env python3
"""The browser's renderer against the SDL one (docs/web-trial.md, The
renderers compared).

For each case, a native run records what the game hands its renderer for a
few frames (MW3_R3D_RECORD); the recording is played into the SDL GPU
renderer (mw3r3dreplay) and into the browser build's WebGL2 renderer
(headless Chrome, ?replay=); the frames must match within compare_frames.py's
tolerance. The recordings are made here, in --work, never kept.

  test_render_match.py --native <build dir> --web <build-web dir> --game <MW3 folder> --work <scratch dir> [--cases a,b]

Exit 0 when every frame of every case matches. The game files stay on this
machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
import compare_frames  # noqa: E402

# name: (the native run's arguments, presents [from, to) recorded, the frames compared, counted from `from`).
# Every run has a fixed 33 ms frame clock and seed 1, so the same frames come each time.
CASES = {
    # c1m1's first seconds in the mission: the cockpit, sky, water, the town, the HUD.
    "c1m1": (["--mission", "c1m1"], 150, 153, "0,1,2"),
    # The mission's fade in: the still drawn once, then darkened by blended quads over the kept back buffer.
    "fade": (["--mission", "c1m1"], 10, 51, "0,20,40"),
    # A Shadow Cat 40 m ahead hit by the large lasers: the beams, the hit's flare, the shot's light on the
    # cockpit, the mechs' shadows (the multiply pass).
    "lasers": (["--mission", "c2m1", "--mech-ahead", "40", "--fire", "105", "--fire-group", "4"], 110, 114, "0,2,3"),
    # LRMs at a mech 60 m ahead: the missiles, their flares and smoke trails (puffers), in c1m1's dust.
    "missiles": (["--mission", "c1m1", "--mech-ahead", "60", "--fire", "100", "--fire-group", "5"], 123, 126, "0,2"),
    # Night, in heavy dark fog (c3).
    "night": (["--mission", "c3m1"], 150, 152, "0,1"),
    # c4's red sky and volcanic ground.
    "red": (["--mission", "c4m1"], 150, 152, "0,1"),
}
SIZE = ("1280", "960")  # the web build's canvas; the native replay matches it
PORT = 8771


def run(cmd, env=None, timeout=600):
    r = subprocess.run(cmd, env=env, timeout=timeout, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def record(a, name, work):
    args, first, last, shots = CASES[name]
    rec = os.path.join(work, "rec", name + ".r3d")
    wd = os.path.join(work, "wd", name)
    os.makedirs(wd)
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", MW3_R3D_RECORD=f"{rec}:{first}:{last}")
    code, out = run([os.path.join(a.native, "mw3"), "--install", a.game, "--write-dir", wd, "--hidden", "--nosound",
                     *args, "--frames", str(last + 10), "--frame-ms", "33", "--seed", "1"], env=env)
    if code != 0 or not os.path.exists(rec):
        print(f"FAIL {name}: the native run made no recording (exit {code})\n{out[-2000:]}")
        return False
    mac = os.path.join(work, "mac", name)
    os.makedirs(mac)
    code, out = run([os.path.join(a.native, "mw3r3dreplay"), rec, mac, *SIZE, shots],
                    env=dict(os.environ, SDL_AUDIO_DRIVER="dummy"))
    last_line = out.strip().splitlines()[-1] if out.strip() else "no output"
    print(f"{name}: recorded {os.path.getsize(rec) / 1048576:.1f} MB; {last_line}")
    if code != 0:
        print(f"FAIL {name}: the SDL renderer's replay")
        return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True)
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--cases", default=",".join(CASES))
    ap.add_argument("--chrome")
    a = ap.parse_args()
    names = [n for n in a.cases.split(",") if n]
    unknown = [n for n in names if n not in CASES]
    if unknown:
        print(f"unknown cases: {unknown}; there are {list(CASES)}")
        return 2
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    for d in ("rec", "wd", "mac", "web"):
        os.makedirs(os.path.join(work, d))
    web = os.path.join(work, "web")

    bad = 0
    ready = [n for n in names if record(a, n, work)]
    bad += len(names) - len(ready)

    server = subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                               "--game", a.game, "--out", web, "--skip", "video", "--files",
                               os.path.join(work, "rec"), "--port", str(PORT)],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1.0)
        for n in ready:
            shots = CASES[n][3]
            url = f"http://127.0.0.1:{PORT}/mech3/index.html?replay=files/{n}.r3d&shots={shots}&name={n}"
            cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"), url, web, "120"]
            if a.chrome:
                cmd += ["--chrome", a.chrome]
            code, out = run(cmd)
            if code != 0:
                print(f"FAIL {n}: the browser's replay sent no result ({out.strip()})")
                bad += 1
    finally:
        server.terminate()
        server.wait(10)

    frames = 0
    for n in ready:
        mac = os.path.join(work, "mac", n)
        for f in sorted(os.listdir(mac), key=lambda f: int(f.split(".")[0])):
            frames += 1
            other = os.path.join(web, f"{n}-{f}")
            if not os.path.exists(other):
                print(f"FAIL {n} frame {f}: the browser sent no frame")
                bad += 1
                continue
            r = compare_frames.compare(os.path.join(mac, f), other)
            bad += not r["ok"]
            print(f"{'ok  ' if r['ok'] else 'FAIL'} {n} frame {f}: {r}")
    print(f"{frames - bad} of {frames} frames match ({len(ready)} of {len(names)} cases recorded)")
    return 1 if bad or not frames else 0


if __name__ == "__main__":
    sys.exit(main())
