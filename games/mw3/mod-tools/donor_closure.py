"""Bounded file inventories and native final-stock collection for donor exports."""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import tempfile
import time
from pathlib import Path

from mw3_donor import _schema, decode, local_path
from donor_definition import require

MAX_FILES = 10000
MAX_BYTES = 4 * 1024 * 1024 * 1024
SOILS = ("default", "water", "grass", "dirt", "mud", "concrete", "snow", "mech", "lava", "silt", "noslip")
ACTIONS = ("fallf", "fallb", "landf", "landb", "getupf", "getupb", "collapser")
EFFECTS = ("disable", "destroy", "fwd_disable", "back_disable", "mdisable", "mdestroy",
           "fwd_mdisable", "back_mdisable", "landing_effects") + tuple(
               f"{part}_{effect}" for part in ("lthigh", "rthigh", "larm", "rarm")
               for effect in ("destroy", "detach", "stub", "mdestroy", "mdetach", "mstub"))


def relative(root, name):
    require(isinstance(name, str) and name and "\\" not in name and ":" not in name
            and all(part not in {"", ".", ".."} for part in name.split("/")), "Unsafe relative file path.")
    path = local_path(Path(root) / name)
    require(path.is_relative_to(root), "File escapes its owned root.")
    return path


def digest(path):
    path = local_path(Path(path))
    before = path.stat()
    require(path.is_file(), f"Missing regular file: {path.name}.")
    value = hashlib.sha256()
    read_bytes = 0
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            read_bytes += len(block)
            require(read_bytes <= before.st_size, f"Input grew while hashing: {path.name}.")
            value.update(block)
    local_path(path)
    after = path.stat()
    require((before.st_size, before.st_mtime_ns, before.st_ino) ==
            (after.st_size, after.st_mtime_ns, after.st_ino), f"Input changed: {path.name}.")
    return {"directory": False, "bytes": after.st_size, "sha256": value.hexdigest()}


def record(path, name):
    item = digest(path)
    return {"path": name, "bytes": item["bytes"], "sha256": item["sha256"]}


def inventory(root):
    root = local_path(Path(root))
    require(root.is_dir(), f"Missing directory {root.name}.")
    results, names, total = {}, set(), 0
    def visit(folder, depth=0):
        nonlocal total
        require(depth <= 64, 'Preparation directory depth exceeded.')
        for path in sorted(folder.iterdir()):
            local_path(path)
            name = path.relative_to(root).as_posix()
            relative(root, name)
            require(name.lower() not in names, f"Case collision: {name}.")
            names.add(name.lower())
            require(len(names) <= MAX_FILES, "Preparation file count exceeded.")
            if path.is_dir():
                results[name] = {"directory": True, "bytes": 0, "sha256": ""}
                visit(path, depth + 1)
            else:
                results[name] = digest(path)
                total += results[name]["bytes"]
                require(total <= MAX_BYTES, "Preparation byte limit exceeded.")
    visit(root)
    return results


def write_json(path, value):
    path = local_path(Path(path))
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as stream:
        stream.write((json.dumps(value, indent=2, allow_nan=False) + "\n").encode())


def native(runtime, mode, source, stock, cancellation=None):
    """Only the three non-window admission modes are permitted here."""
    require(mode in {"--inventory-mech-source", "--check-stock-shares", "--check-mech-source"},
            "Unsupported native preparation mode.")
    for path in (runtime, source, stock):
        local_path(Path(path))
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        process = subprocess.Popen([str(runtime), mode, str(source), "--install", str(stock)],
                                   stdout=stdout, stderr=stderr, cwd=Path(runtime).parent,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        deadline = time.monotonic() + 180
        try:
            while True:
                require(cancellation is None or not cancellation.is_set(), "Preparation cancelled.")
                require(time.monotonic() < deadline, f"{mode} timed out.")
                done = process.poll() is not None
                require(os.fstat(stdout.fileno()).st_size <= 16 * 1024 * 1024
                        and os.fstat(stderr.fileno()).st_size <= 4 * 1024 * 1024,
                        f"{mode} output exceeded its limit.")
                if done:
                    break
                time.sleep(.05)
            stdout.seek(0)
            stderr.seek(0)
            output, errors = stdout.read(), stderr.read()
            require(process.returncode == 0,
                    f"{mode} refused: " + (errors + output)[-12000:].decode("utf-8", "replace"))
            return output
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()


def recipe_from_inventory(report, roster, model, omissions):
    _schema(report, "stock-inventory")
    require(report["roster"] == roster and report["model"] == model
            and report["omissions"] == omissions and not report["failures"],
            "Native inventory identities, omissions or failures disagree.")
    expected = {(kind, slot) for kind in ("sound", "effect") for slot in SOILS}
    require({(row["kind"], row["slot"]) for row in report["soils"]} == expected,
            "Native inventory must cover every soil exactly once.")
    services, seen = [], set()
    for row in report["stock_services"].values():
        key = row["kind"], row["name"]
        require(key not in seen and row["name"] == row["name"].lower(),
                "Duplicate or noncanonical native stock service.")
        seen.add(key)
        if row["kind"] in {"effect", "node"} and row["source"] == "stock":
            require(set(row["worlds"]) == set(report["worlds"]),
                    f"Incomplete world coverage for {row['name']}.")
        services.append({key: row[key] for key in ("kind", "name", "source")})
    return dict(version=1, roster=roster, model=model, omissions=omissions,
                stock_services=services,
                soils=[{key: row[key] for key in ("kind", "slot", "source")} for row in report["soils"]])


def shares(roster, model, donor, omissions, definition):
    from donor_definition import get
    result = []
    def add(kind, slot, stock):
        result.append(dict(mech=roster, kind=kind, slot=slot, stock=stock))
    for action in ACTIONS:
        add("motion", action, f"{donor}_{action}")
    for effect in EFFECTS:
        add("effect", effect, f"{donor}_{effect}")
    for colour in ("red", "green", "yellow", "grey"):
        add("icon", colour, f"icon_{donor}_{colour}")
    if "chassis_voice" not in omissions:
        add("voice", "model", f"mech_{donor}")
    add("cockpit", "hud", f"mech_{donor}_hud")
    return dict(version=1, shares=result)


def file_table(payload, manifest):
    # pack.json is deliberately excluded to avoid a self-referential digest.
    manifest["files"] = {name: {"sha256": item["sha256"], "bytes": item["bytes"]}
                         for name, item in inventory(payload).items()
                         if not item["directory"] and name != "pack.json"}
