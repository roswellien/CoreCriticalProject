#!/usr/bin/env python3
"""The browser build's game files read in pieces (web_files.cpp;
docs/web-trial.md, The file layer).

The web build's ?filecheck= reads each named game file through fopen in a
shuffled order of mixed-size pieces (single bytes, pieces across the cache's
64 KB blocks, pieces past its 256 KB direct size), checks each read's count
and position and the end of file, and reports the CRC32 of what it read.
Here the CRC32 is taken of the file itself; they must agree. soundsH.zbd is
larger than the 32 MB cache, so blocks are let go and read again.

  test_files_ranged.py --web <build-web dir> --game <MW3 folder> --work <scratch dir>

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
FILES = ["zbd/soundsH.zbd", "zbd/rimage.zbd", "zbd/c1/gamez.zbd", "zbd/interp.zbd", "zbd/mech_engine_np.wav",
         "Mech3Msg.dll"]
PORT = 8772


def crc_of(path):
    c = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                return c
            c = zlib.crc32(b, c)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--chrome")
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    server = subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                               "--game", a.game, "--out", work, "--skip", "video", "--port", str(PORT)],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1.0)
        cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"),
               f"http://127.0.0.1:{PORT}/mech3/index.html?filecheck={','.join(FILES)}", work, "180"]
        if a.chrome:
            cmd += ["--chrome", a.chrome]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
        print(r.stdout.strip())
    finally:
        server.terminate()
        server.wait(10)
    try:
        with open(os.path.join(work, "result.json")) as f:
            got = json.load(f)
    except (OSError, ValueError) as e:
        print(f"FAIL no result from the page ({e})")
        return 1
    print(f"page: {got.get('range_reads')} range reads, {got.get('mb_read')} MB read, "
          f"{got.get('cached_reads')} reads from the cache, cache {got.get('cache_mb')} MB, misses {got.get('misses')}")
    bad = 0
    for rel in FILES:
        r = got.get("files", {}).get(rel, {})
        full = os.path.join(a.game, rel)
        size, crc = os.path.getsize(full), crc_of(full)
        ok = (r.get("size") == size and r.get("crc") == crc and r.get("bad") == 0 and r.get("end_ok") is True)
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {rel}: {r} (file: size {size}, crc {crc})")
    if got.get("misses"):
        print(f"FAIL game files opened past fopen: {got['misses']}")
        bad += 1
    print(f"{len(FILES) - min(bad, len(FILES))} of {len(FILES)} files read right")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
