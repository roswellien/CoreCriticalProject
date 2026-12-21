#!/usr/bin/env python3
"""The campaign in the browser as the native chain plays it (campaign_chain.h;
docs/web-trial.md, The campaign in the browser): a new pilot through the
campaign's missions, each briefing with the lab and the salvage, LAUNCH, the
mission won by Exit Mission, the debriefing and CONTINUE, on a 33 ms frame
clock with a fixed seed (?chain=, ?framems=, ?seed=, as --campaign-chain,
--frame-ms and --seed).

The native build runs the same chain with -nofmv, as the page starts the
game (the trial has no movies; with them, the native shows a frame more at
the intro and at each operation's movie). Every "mw3: chain" line the two
print (each state entered at its frame, each briefing's store, salvage,
slot, lance and bases, each LAUNCH, the census) must be the same, in order;
the native's shot lines are left out (the browser's chain takes none). The
browser's wall time in each mission's load (LAUNCH to its first Core frame,
by the page log's times) is printed, with the run's.

  test_campaign_web.py --web <build-web dir> --native <build dir> --game <MW3 folder> --work <scratch dir>
                       [--chain new:20]

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
sys.path.insert(0, TOOLS)
PORT = 8782
ARGS = {"framems": "33", "seed": "1999"}


def page_lines(text):
    """The page's log as the program printed it: each line's time (ms from the page's start) and "err: " dropped."""
    return [re.sub(r"^\d+ (err: )?", "", l) for l in text.splitlines()]


def chain_lines(text):
    return [l.strip() for l in text.splitlines()
            if l.startswith("mw3: chain ") and not l.startswith("mw3: chain shot ")]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--native", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chain", default="new:20")
    ap.add_argument("--secs", type=int, default=3600)
    ap.add_argument("--chrome", default=None)
    a = ap.parse_args()
    from cdp import Chrome
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    native_dir, out = os.path.join(work, "native"), os.path.join(work, "web")
    os.makedirs(native_dir)
    bad = 0

    def check(name, ok, detail):
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {str(detail)[:600]}")

    t = time.time()
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
    native = subprocess.run([os.path.join(a.native, "mw3"), "--campaign-chain", a.chain, "--verbose", "--nosound",
                             "--hidden", "--write-dir", native_dir, "--frame-ms", ARGS["framems"], "--seed", ARGS["seed"], "-nofmv"],
                            env=env, capture_output=True, text=True, errors="replace")
    native_s = time.time() - t
    with open(os.path.join(native_dir, "run.log"), "w") as f:
        f.write(native.stdout + native.stderr)
    want = chain_lines(native.stdout)
    check(f"native chain {a.chain}", native.returncode == 0 and want, f"exit {native.returncode}, {len(want)} lines, {native_s:.0f} s")

    server = subprocess.Popen(
        [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"), "--game", a.game,
         "--out", out, "--skip", "video", "--port", str(PORT)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    r = None
    try:
        with Chrome(os.path.join(work, "profile"), a.chrome) as c:
            t = time.time()
            c.open(f"http://127.0.0.1:{PORT}/mech3/index.html?chain={a.chain}&framems={ARGS['framems']}&seed={ARGS['seed']}")
            path = os.path.join(out, "result.json")
            while time.time() - t < a.secs:
                if os.path.exists(path):
                    time.sleep(1.0)  # the log's last lines
                    with open(path) as f:
                        r = json.load(f)
                    break
                time.sleep(1.0)
            web_s = time.time() - t
            heap = None
            if r is not None:  # a page still spinning (a run that never ended) doesn't answer
                try:
                    heap = c.eval("performance.memory ? performance.memory.usedJSHeapSize / 1048576 : null", timeout=10)
                except TimeoutError:
                    pass
    finally:
        server.terminate()
        server.wait(10)
    log, raw = "", ""
    if os.path.exists(os.path.join(out, "page.log")):
        with open(os.path.join(out, "page.log"), errors="replace") as f:
            raw = f.read()
        log = "\n".join(page_lines(raw))
    got = chain_lines(log)
    first = next((i for i, (x, y) in enumerate(zip(want, got)) if x != y), None)
    if first is None and len(want) != len(got):
        first = min(len(want), len(got))
    check(f"the browser's chain {a.chain}: every chain line the native's",
          r is not None and r.get("result") == 0 and first is None,
          {"result": (r or {}).get("result"), "lines": [len(got), len(want)], "first_difference": first,
           "native": want[first] if first is not None and first < len(want) else None,
           "browser": got[first] if first is not None and first < len(got) else None})

    # Each mission's load in the browser: its LAUNCH to its first Core State, by the page log's times.
    loads, launched = [], None
    for l in raw.splitlines():
        m = re.match(r"(\d+) (?:err: )?mw3: chain (LAUNCH (.*)|state Core State)", l)
        if not m:
            continue
        if m.group(3):
            launched = (m.group(3), int(m.group(1)))
        elif launched:
            loads.append((launched[0], int(m.group(1)) - launched[1]))
            launched = None
    for name, ms in loads:
        print(f"     load {name}: {ms / 1000:.1f} s")
    if loads:
        ms = sorted(x for _, x in loads)
        print(f"     loads: {len(ms)}, median {ms[len(ms) // 2] / 1000:.1f} s, longest {ms[-1] / 1000:.1f} s")
    print(f"     wall: native {native_s:.0f} s, browser {web_s:.0f} s; browser JS heap {heap} MB; result {r}")
    print("all campaign checks pass" if not bad else f"{bad} campaign checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
