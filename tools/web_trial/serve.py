#!/usr/bin/env python3
"""The web trial's local test server (docs/web-trial.md).

Serves the built page on 127.0.0.1 only, with the COOP/COEP headers a
threaded build would need, the MW3 folder under /game/ (to this machine
only: it stands for the player's own folder) and its file list at
/game-manifest.json. The page's log lines and its result arrive by POST and
go to files in --out.

  serve.py --page <built page dir> [--game <MW3 folder>] [--out <dir>] [--port 8770] [--skip video] [--files <dir>]
           [--async jspi|asyncify]

Without --game the page has no listing and asks for the player's own folder,
as on a static host (a try by hand: tools/web_trial/README.md). Without --out
the page's posts are dropped. --async (else $MW3_WEB_ASYNC) makes the page
load that build whatever the browser has, so the tests run either.

--files serves a folder at /files/ (a renderer recording, docs/web-trial.md),
--file REL=FILE one file there (a disc image the tests read where it lies);
a POST to /file/<name> writes <name> into --out (the replay's frames).
--extra REL=FILE (repeatable) adds FILE to the game folder as REL (a test's
made-up music track), listed and served as if it were there. A GET
with a Range header (bytes=a-b) gets those bytes, as the page reads the game's
files in pieces.

--base (default /mech3/) is where the page sits, as on the published site:
every path above is under it (/mech3/game/..., /mech3/files/...), / serves
the site's root page (src/frontend/web/site/index.html), and anything else
is not found, so a path the page made absolute fails in the tests. Each such
request is listed in --out's outside.log.
"""
import argparse
import http.server
import re
import json
import os
import sys
import urllib.parse


def manifest(game, skip):
    out = []
    for root, dirs, files in os.walk(game):
        dirs.sort()
        rel_root = os.path.relpath(root, game).replace(os.sep, "/")
        if rel_root != "." and rel_root.split("/")[0].lower() in skip:
            continue
        for f in sorted(files):
            rel = f if rel_root == "." else rel_root + "/" + f
            out.append([rel, os.path.getsize(os.path.join(root, f))])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--page", required=True)
    ap.add_argument("--game", default=None)
    ap.add_argument("--out", default=None)
    ap.add_argument("--async", dest="build", default=os.environ.get("MW3_WEB_ASYNC", ""), choices=["", "jspi", "asyncify"])
    ap.add_argument("--port", type=int, default=8770)
    ap.add_argument("--skip", action="append", default=[], help="a top folder left out (video)")
    ap.add_argument("--files", default=None, help="a folder served at /files/")
    ap.add_argument("--extra", action="append", default=[], help="REL=FILE: a file added to the game folder")
    ap.add_argument("--file", action="append", default=[], help="REL=FILE: one file served at /files/REL")
    ap.add_argument("--base", default="/mech3/", help="the page's folder on the site (/ for the root)")
    a = ap.parse_args()
    base = "/" + a.base.strip("/") + "/" if a.base.strip("/") else "/"
    root_page = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "frontend", "web", "site",
                             "index.html")
    page = os.path.realpath(a.page)
    game = os.path.realpath(a.game) if a.game else None
    out = os.path.realpath(a.out) if a.out else None
    files = os.path.realpath(a.files) if a.files else None
    if out:
        os.makedirs(out, exist_ok=True)
    extras = {}
    for e in a.extra:
        rel, _, path = e.partition("=")
        extras[rel.strip("/")] = os.path.realpath(path)
    singles = {}
    for e in a.file:
        rel, _, path = e.partition("=")
        singles[rel.strip("/")] = os.path.realpath(path)
    listing = json.dumps(manifest(game, {s.lower() for s in a.skip}) +
                         [[rel, os.path.getsize(p)] for rel, p in extras.items()]).encode() if game else None

    class Handler(http.server.SimpleHTTPRequestHandler):
        def end_headers(self):
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            self.send_header("Cache-Control", "no-store")
            super().end_headers()

        def inside(self):
            """Takes the base off self.path; False when the request was answered here."""
            if base == "/":
                return True
            p = urllib.parse.urlsplit(self.path).path
            if p.startswith(base):
                self.path = "/" + self.path[len(base):]
                return True
            if p == base.rstrip("/"):
                self.send_response(301)
                self.send_header("Location", base)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return False
            if p == "/" and self.command == "GET":
                with open(root_page, "rb") as f:
                    body = f.read()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return False
            if out and p != "/favicon.ico":  # the browser's own ask
                with open(os.path.join(out, "outside.log"), "a") as f:
                    f.write(f"{self.command} {self.path}\n")
            self.send_error(404)
            return False

        def translate_path(self, path):
            p = urllib.parse.unquote(urllib.parse.urlsplit(path).path)
            if p.startswith("/game/") and p[len("/game/"):] in extras:
                return extras[p[len("/game/"):]]
            if p.startswith("/files/") and p[len("/files/"):] in singles:
                return singles[p[len("/files/"):]]
            if p.startswith("/game/"):
                if not game:
                    return os.path.join(page, "-")
                base, rel = game, p[len("/game/"):]
            elif p.startswith("/files/") and files:
                base, rel = files, p[len("/files/"):]
            else:
                base, rel = page, p.lstrip("/")
            full = os.path.realpath(os.path.join(base, rel))
            return full if full == base or full.startswith(base + os.sep) else os.path.join(page, "-")

        def do_GET(self):
            if not self.inside():
                return
            if self.path.split("?")[0] in ("/", "/index.html") and a.build:  # the build the test asked for
                with open(os.path.join(page, "index.html"), "rb") as f:
                    body = f.read().replace(b'<script src="game-folder.js">',
                                            f'<script>window.mw3Async = "{a.build}";</script>\n<script src="game-folder.js">'.encode())
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path.split("?")[0] == "/game-manifest.json" and listing is not None:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(listing)))
                self.end_headers()
                self.wfile.write(listing)
                return
            m = re.fullmatch(r"bytes=(\d+)-(\d*)", self.headers.get("Range", "").strip())
            full = self.translate_path(self.path)
            if m and os.path.isfile(full):
                size = os.path.getsize(full)
                first = int(m.group(1))
                last = min(int(m.group(2)) if m.group(2) else size - 1, size - 1)
                if first > last:
                    self.send_response(416)
                    self.send_header("Content-Range", f"bytes */{size}")
                    self.end_headers()
                    return
                with open(full, "rb") as f:
                    f.seek(first)
                    body = f.read(last - first + 1)
                self.send_response(206)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            super().do_GET()

        def do_HEAD(self):
            if self.inside():
                super().do_HEAD()

        def do_POST(self):
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            if not self.inside():
                return
            name = {"/log": "page.log", "/result": "result.json"}.get(self.path)
            if self.path.startswith("/file/"):
                n = os.path.basename(urllib.parse.unquote(self.path[len("/file/"):]))
                name = n if n and not n.startswith(".") and n not in ("page.log", "result.json") else None
            if name and out:
                with open(os.path.join(out, name), "ab" if name == "page.log" else "wb") as f:
                    f.write(body)
            self.send_response(204)
            self.end_headers()

        def log_message(self, *args):
            pass

    http.server.SimpleHTTPRequestHandler.extensions_map[".wasm"] = "application/wasm"
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    games = f"{len(json.loads(listing))} game files" if listing else "no game files: the page asks for your folder"
    print(f"serving on http://127.0.0.1:{a.port}{base} ({games})", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    sys.exit(main())
