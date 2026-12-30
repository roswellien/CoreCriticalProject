#!/usr/bin/env python3
"""The mouse and gamepads in the browser build (web_input.cpp, the page;
docs/web-trial.md, Input).

Gamepads: the page's made-up pads as Chrome describes real ones (an Xbox pad,
"XInput STANDARD GAMEPAD", and a DualShock 4, "STANDARD GAMEPAD Vendor: 054c")
read through SdlInput as the game reads a joystick (?padcheck=). Each must
read as tests/test_sdl_frontend.cpp's virtual gamepad does natively: five
axes, all centred at rest; then the right trigger, the left stick right, the
right stick up, A, Start and the d-pad down-left give X 1000, Z -1000,
RY -1000, buttons 0 and 7, the hat at 22500.

The mouse in a mission (c1m1), through DevTools' trusted input in headless,
muted Chrome, the game's own mouse reads counted (web_input_status):
  1. Before any click the game asks for the mouse; the pointer is not locked,
     and moving over the page moves nothing (SDL's own rule, checked here).
  2. A click takes the lock, and that click is not the game's.
  3. Moving right and down under the lock is the game's motion, the same way.
  4. The browser taking the lock back (as Escape does) lets go: SDL's relative
     mode off, the game sees no motion.
  5. A click inside takes it back, again not the game's; motion counts again.
  6. A click under the lock is the game's (one press).

  test_input_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8776


def serve(a, out):
    return subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                             "--game", a.game, "--out", out, "--skip", "video", "--port", str(PORT)],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def check_pads(a, work):
    out = os.path.join(work, "pads")
    os.makedirs(out)
    server = serve(a, out)
    try:
        time.sleep(1.0)
        cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"),
               f"http://127.0.0.1:{PORT}/mech3/index.html?padcheck=1&pads=xbox,ds4", out, "60"]
        if a.chrome:
            cmd += ["--chrome", a.chrome]
        subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    finally:
        server.terminate()
        server.wait(10)
    try:
        with open(os.path.join(out, "result.json")) as f:
            pads = json.load(f)["pads"]
    except (OSError, ValueError, KeyError) as e:
        print(f"FAIL pads: no result ({e})")
        return 1
    bad = 0 if len(pads) == 2 else 1
    for p in pads:
        ok = (p["gamepad"] and p["axes"] == 5 and p["rest"] == [0] * 6 and p["x"] == 1000 and p["z"] == -1000
              and p["ry"] == -1000 and p["a"] == 0x80 and p["b"] == 0 and p["start"] == 0x80 and p["pov"] == 22500)
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} pad {p['name']}: {p}")
    return bad


class Mission:
    def __init__(self, chrome):
        self.c = chrome

    def status(self):
        return self.c.eval("Module.mw3InputStatus ? Module.mw3InputStatus() : null") or {}

    def settle(self, secs=0.4):
        time.sleep(secs)
        return self.status()


def check_mouse(a, work):
    from cdp import Chrome
    out = os.path.join(work, "mouse")
    os.makedirs(out)
    server = serve(a, out)
    bad = 0

    def step(name, ok, s):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {s}")

    try:
        time.sleep(1.0)
        with Chrome(os.path.join(out, "profile"), a.chrome) as c:
            m = Mission(c)
            c.open(f"http://127.0.0.1:{PORT}/mech3/index.html?mission=c1m1&secs=120")
            s = {}
            for _ in range(600):  # the mission running, a second in
                s = m.status()
                if s.get("state") == "core":
                    break
                time.sleep(0.1)
            if s.get("state") != "core":
                step("into the mission", False, s)
                return bad
            s = m.settle(1.0)
            box = c.eval("(() => { const r = document.querySelector('canvas').getBoundingClientRect();"
                         " return [r.left, r.top, r.width, r.height]; })()")
            cx, cy = int(box[0] + box[2] / 2), int(box[1] + box[3] / 2)

            # 1. Asked for, not locked: the page's pointer moves nothing.
            before = m.status()
            for k in range(1, 6):
                c.move(cx + 20 * k, cy + 10 * k)
            s = m.settle()
            step("1 before the lock: no motion", before.get("relative") and not s["locked"] and s["dx"] == before["dx"]
                 and s["dy"] == before["dy"], s)
            # 2. A click takes the lock, unseen by the game.
            before = s
            c.click(cx, cy)
            s = m.settle()
            step("2 the click takes the lock, not fired", s["locked"] and s["presses"] == before["presses"], s)
            # 3. Under the lock: the game's motion, right and down.
            before = s
            for k in range(1, 6):
                c.move(cx + 15 * k, cy + 5 * k)
            s = m.settle()
            step("3 under the lock: motion right and down", s["dx"] > before["dx"] and s["dy"] > before["dy"], s)
            # 4. The browser takes it back: let go, no motion.
            c.eval("document.exitPointerLock()")
            s = m.settle()
            before = s
            for k in range(1, 6):
                c.move(cx - 15 * k, cy - 5 * k)
            s = m.settle()
            step("4 taken back: let go, no motion", not s["locked"] and not s["relative"] and not s["captured"]
                 and s["let_go"] == 1 and s["dx"] == before["dx"] and s["dy"] == before["dy"], s)
            # 5. A click inside takes it back, unseen; motion counts again.
            before = s
            c.click(cx, cy)
            s = m.settle()
            ok = s["locked"] and s["relative"] and s["presses"] == before["presses"]
            before2 = s
            for k in range(1, 6):
                c.move(cx + 15 * k, cy)
            s = m.settle()
            step("5 a click takes it back, not fired; motion again", ok and s["dx"] > before2["dx"], s)
            # 6. A click under the lock fires.
            before = s
            c.click(cx, cy)
            s = m.settle()
            step("6 a click under the lock: one press", s["locked"] and s["presses"] == before["presses"] + 1, s)
    finally:
        server.terminate()
        server.wait(10)
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome", default=None)
    ap.add_argument("--only", choices=["pads", "mouse"], default=None)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    bad = 0
    if a.only != "mouse":
        bad += check_pads(a, work)
    if a.only != "pads":
        bad += check_mouse(a, work)
    print("all input checks pass" if not bad else f"{bad} input checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
