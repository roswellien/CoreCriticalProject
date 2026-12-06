#!/usr/bin/env python3
"""Which build the page loads (mw3-page.js, the build; docs/web-trial.md, How
the loop runs): JSPI where the browser has it, Asyncify where it does not.

Headless, muted Chrome, the test server not choosing:
  1. as Chrome is: the JSPI build, and the game's files read right through it
     (?filecheck=, the CRC32 of each file read through fopen, whose range
     reads pause the program);
  2. with WebAssembly.Suspending taken away before the page runs (a browser
     without JSPI): the Asyncify build, the same files read right;
  3. ?async=asyncify on a JSPI browser: Asyncify, as asked.

The rest of the web tests run either build through the test server
(MW3_WEB_ASYNC=jspi|asyncify).

  test_async_web.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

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
PORT = 8779
FILES = ["zbd/reader.zbd", "zbd/interp.zbd", "Mech3Msg.dll"]


def crc_of(path):
    with open(path, "rb") as f:
        return zlib.crc32(f.read())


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
    want = {f: crc_of(os.path.join(a.game, f)) for f in FILES}
    bad = 0
    cases = [("1 as Chrome is", "", None, "jspi"),
             ("2 a browser without JSPI", "", "delete WebAssembly.Suspending;", "asyncify"),
             ("3 asked for Asyncify", "&async=asyncify", None, "asyncify")]
    env = dict(os.environ)
    env.pop("MW3_WEB_ASYNC", None)  # the page chooses
    for i, (name, extra, before, build) in enumerate(cases):
        out = os.path.join(work, str(i))
        server = subprocess.Popen(
            [sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"), "--game", a.game,
             "--out", out, "--skip", "video", "--port", str(PORT)], env=env,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.0)
        try:
            with Chrome(os.path.join(work, f"profile{i}"), a.chrome) as c:
                if before:  # run before the page's own scripts (taken only with the Page domain on)
                    c.call("Page.enable")
                    c.call("Page.addScriptToEvaluateOnNewDocument", source=before)
                c.open(f"http://127.0.0.1:{PORT}/mech3/index.html?filecheck={','.join(FILES)}{extra}")
                r = None
                for _ in range(600):
                    p = os.path.join(out, "result.json")
                    if os.path.exists(p):
                        with open(p) as f:
                            r = json.load(f)
                        break
                    time.sleep(0.1)
        finally:
            server.terminate()
            server.wait(10)
        got = {k: v.get("crc") for k, v in (r or {}).get("files", {}).items()}
        ok = bool(r) and r.get("async") == build and got == want
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: the {(r or {}).get('async')} build, files {'right' if got == want else 'WRONG'}")
    print("all build choice checks pass" if not bad else f"{bad} build choice checks fail")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
