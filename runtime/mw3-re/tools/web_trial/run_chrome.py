#!/usr/bin/env python3
"""A page in headless Chrome until it posts its result (docs/web-trial.md).

  run_chrome.py <url> <out dir> <seconds> [--chrome <path>]

The page posts to the test server (serve.py), which writes result.json into
the out dir; Chrome is stopped when it arrives or the time is up. Its profile
is a fresh folder in the out dir, so nothing of the user's browser is touched.
Its audio is muted (nothing reaches the speakers; sound is checked by its
samples), and Web Audio may start without a click, standing in for the
player's.
Exit 0 when the result arrived.
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

CHROMES = [
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "google-chrome", "google-chrome-stable", "chromium", "chromium-browser",
]


def find_chrome(given):
    for c in ([given] if given else CHROMES):
        path = c if os.path.isabs(c) else shutil.which(c)
        if path and os.path.exists(path):
            return path
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("url")
    ap.add_argument("out")
    ap.add_argument("secs", type=float)
    ap.add_argument("--chrome")
    a = ap.parse_args()
    chrome = find_chrome(a.chrome)
    if not chrome:
        print("run_chrome: no Chrome found (--chrome)")
        return 2
    os.makedirs(a.out, exist_ok=True)
    result = os.path.join(a.out, "result.json")
    for f in ("result.json", "page.log"):
        try:
            os.remove(os.path.join(a.out, f))
        except FileNotFoundError:
            pass
    profile = os.path.join(a.out, "profile")
    shutil.rmtree(profile, ignore_errors=True)
    p = subprocess.Popen([chrome, "--headless=new", "--user-data-dir=" + profile, "--mute-audio",
                          "--autoplay-policy=no-user-gesture-required", "--no-first-run",
                          "--no-default-browser-check", "--disable-extensions", "--enable-unsafe-swiftshader",
                          "--window-size=1300,1000", a.url],
                         stdout=subprocess.DEVNULL, stderr=open(os.path.join(a.out, "chrome.err"), "w"))
    t0 = time.time()
    while time.time() - t0 < a.secs and p.poll() is None:
        if os.path.exists(result) and os.path.getsize(result) > 0:
            break
        time.sleep(0.25)
    got = os.path.exists(result) and os.path.getsize(result) > 0
    p.terminate()
    try:
        p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill()
    print(f"run_chrome: {time.time() - t0:.1f} s, result {'arrived' if got else 'missing'}")
    return 0 if got else 1


if __name__ == "__main__":
    sys.exit(main())
