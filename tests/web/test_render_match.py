#!/usr/bin/env python3
"""The browser's renderer against the SDL one (docs/web-trial.md, The
renderers compared).

A native c1m1 run records what the game hands its renderer for a few frames
(MW3_R3D_RECORD); the recording is played into the SDL GPU renderer
(mw3r3dreplay) and into the browser build's WebGL2 renderer (headless Chrome,
?replay=); the frames must match within compare_frames.py's tolerance.

  test_render_match.py --native <build dir> --web <build-web dir> --game <MW3 folder> --work <scratch dir>

Exit 0 when every frame matches. The game files stay on this machine: the
test server listens on 127.0.0.1 only.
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

FROM, TO = 150, 156          # the presents recorded: c1m1's first seconds in the mission
SHOTS = "0,1,2,3,4,5"
SIZE = ("1280", "960")       # the web build's canvas; the native replay matches it
PORT = 8771


def run(cmd, env=None, timeout=600):
    r = subprocess.run(cmd, env=env, timeout=timeout, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True)
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome")
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    rec, wd, mac, web = (os.path.join(work, d) for d in ("rec", "wd", "mac", "web"))
    for d in (rec, wd, mac, web):
        os.makedirs(d)
    recording = os.path.join(rec, "c1m1.r3d")

    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", MW3_R3D_RECORD=f"{recording}:{FROM}:{TO}")
    code, out = run([os.path.join(a.native, "mw3"), "--install", a.game, "--write-dir", wd, "--hidden", "--nosound",
                     "--mission", "c1m1", "--frames", "200", "--frame-ms", "33", "--seed", "1"], env=env)
    if code != 0 or not os.path.exists(recording):
        print(f"FAIL the native run made no recording (exit {code})\n{out[-2000:]}")
        return 1
    print(f"recorded {os.path.getsize(recording) / 1048576:.1f} MB")

    code, out = run([os.path.join(a.native, "mw3r3dreplay"), recording, mac, *SIZE, SHOTS],
                    env=dict(os.environ, SDL_AUDIO_DRIVER="dummy"))
    print(out.strip().splitlines()[-1] if out.strip() else "mw3r3dreplay: no output")
    if code != 0:
        print("FAIL the SDL renderer's replay")
        return 1

    server = subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                               "--game", a.game, "--out", web, "--skip", "video", "--files", rec, "--port", str(PORT)],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1.0)
        url = f"http://127.0.0.1:{PORT}/index.html?replay=/files/c1m1.r3d&shots={SHOTS}"
        cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"), url, web, "120"]
        if a.chrome:
            cmd += ["--chrome", a.chrome]
        code, out = run(cmd)
        print(out.strip())
    finally:
        server.terminate()
        server.wait(10)
    if code != 0:
        print("FAIL the browser's replay sent no result")
        return 1

    names = sorted(n for n in os.listdir(mac) if n.endswith(".bmp"))
    bad = 0
    for n in names:
        other = os.path.join(web, n)
        if not os.path.exists(other):
            print(f"FAIL {n}: the browser sent no frame")
            bad += 1
            continue
        r = compare_frames.compare(os.path.join(mac, n), other)
        bad += not r["ok"]
        print(f"{'ok  ' if r['ok'] else 'FAIL'} frame {n}: {r}")
    print(f"{len(names) - bad} of {len(names)} frames match")
    return 1 if bad or not names else 0


if __name__ == "__main__":
    sys.exit(main())
