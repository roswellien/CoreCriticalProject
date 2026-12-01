"""Headless Chrome driven through its DevTools protocol, for the web trial's
input test (tests/web/test_input_web.py): the clicks and moves arrive as the
player's own (trusted), which a browser asks before it grants pointer lock.
Muted, with a fresh profile in the given folder; the page has the focus
(DevTools' focus emulation), as a page the player is using does.

    with Chrome(profile_dir) as c:
        c.open(url)
        c.eval("1 + 1")
        c.click(x, y); c.move(x, y)
"""
import asyncio
import json
import os
import subprocess
import time
import urllib.request

import websockets

from run_chrome import find_chrome


class Chrome:
    def __init__(self, profile, chrome=None, size=(1300, 1000), flags=()):
        self.profile, self.chrome, self.size, self.flags = profile, find_chrome(chrome), size, list(flags)
        self.loop = asyncio.new_event_loop()
        self.proc = self.ws = None
        self.n = 0
        self.at = (0, 0)

    def __enter__(self):
        os.makedirs(self.profile, exist_ok=True)
        port_file = os.path.join(self.profile, "DevToolsActivePort")
        if os.path.exists(port_file):  # a profile used before (the saves test's next load): the old port's
            os.remove(port_file)
        self.proc = subprocess.Popen(
            [self.chrome, "--headless=new", "--mute-audio", "--remote-debugging-port=0", f"--user-data-dir={self.profile}",
             f"--window-size={self.size[0]},{self.size[1]}", "--no-first-run", "--no-default-browser-check",
             "--autoplay-policy=no-user-gesture-required", *self.flags, "about:blank"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(200):
            if os.path.exists(port_file) and open(port_file).read().strip():
                break
            time.sleep(0.05)
        port = open(port_file).read().split()[0]
        tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json"))
        url = [t for t in tabs if t["type"] == "page"][0]["webSocketDebuggerUrl"]
        self.ws = self.loop.run_until_complete(websockets.connect(url, max_size=None))
        self.call("Page.bringToFront")
        self.call("Emulation.setFocusEmulationEnabled", enabled=True)
        return self

    def __exit__(self, *exc):
        if self.ws:
            self.loop.run_until_complete(self.ws.close())
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.loop.close()

    def call(self, method, timeout=None, **params):
        """A DevTools call; with `timeout` (seconds) a TimeoutError when the page doesn't answer (one spinning)."""
        async def go():
            self.n += 1
            i = self.n
            await self.ws.send(json.dumps({"id": i, "method": method, "params": params}))
            while True:
                r = json.loads(await self.ws.recv())
                if r.get("id") == i:
                    if "error" in r:
                        raise RuntimeError(f"{method}: {r['error']}")
                    return r.get("result", {})
        return self.loop.run_until_complete(asyncio.wait_for(go(), timeout) if timeout else go())

    def open(self, url):
        self.call("Page.navigate", url=url)

    def eval(self, js, timeout=None):
        r = self.call("Runtime.evaluate", timeout=timeout, expression=js, returnByValue=True, awaitPromise=True)
        if "exceptionDetails" in r:
            return None
        return r["result"].get("value")

    def move(self, x, y):
        self.call("Input.dispatchMouseEvent", type="mouseMoved", x=x, y=y)
        self.at = (x, y)

    def click(self, x, y):
        self.move(x, y)
        for kind in ("mousePressed", "mouseReleased"):
            self.call("Input.dispatchMouseEvent", type=kind, x=x, y=y, button="left", buttons=1 if kind == "mousePressed" else 0,
                      clickCount=1)
