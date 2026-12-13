#!/usr/bin/env python3
"""The build stamp written into a published page (docs/web-trial.md,
Publishing): every __BUILD__ in index.html (the ?v= on its scripts and fonts)
and mw3-page.js (its own stamp, which also goes on the game's script and wasm)
replaced by the stamp (the commit), so a
browser never puts one publish's page with another's scripts or wasm (each
file is cached apart). Refuses when a file lacks the placeholder or keeps one.

  stamp_page.py <the published folder> <stamp>
"""
import os
import re
import sys

FILES = {  # each file and the stamped references it must end with
    "index.html": ["game-folder.js?v=", "mw3-page.js?v=", "font.ttf?v=", "font_body.ttf?v="],
    "mw3-page.js": ['kBuildSelf = "'],
}


def main():
    if len(sys.argv) != 3 or not re.fullmatch(r"[0-9A-Za-z._-]{1,64}", sys.argv[2]):
        sys.exit("usage: stamp_page.py <folder> <stamp: letters, digits, . _ ->")
    folder, stamp = sys.argv[1:]
    for name, refs in FILES.items():
        path = os.path.join(folder, name)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        if "__BUILD__" not in text:
            sys.exit(f"{name}: no __BUILD__ to stamp")
        text = text.replace("__BUILD__", stamp)
        missing = [r for r in refs if r + stamp not in text]
        if missing:
            sys.exit(f"{name}: not stamped: {missing}")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        print(f"{name}: stamped {stamp}")


if __name__ == "__main__":
    main()
