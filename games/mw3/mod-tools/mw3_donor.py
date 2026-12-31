"""Bounded orchestration of the native MW3 donor reader; no game-bank decoding.

Executable and stock selection belong to launcher settings. Requests contain only
the selected roster and a fresh project output directory. A private staging sibling
keeps cancellation or validation failure from publishing a partial snapshot.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import shutil
import stat
import subprocess
import tempfile
import time
from pathlib import Path
from typing import Any

from json_schema_subset import find_violations

ROOT = Path(__file__).resolve().parents[3]
SCHEMAS = ROOT / "docs/packs/schemas"
MAX_REQUEST = 128 * 1024
MAX_JSON = 64 * 1024 * 1024
MAX_OUTPUT = 128 * 1024 * 1024
MAX_LOG = 4 * 1024 * 1024
TIMEOUT = 120


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def local_path(path: Path) -> Path:
    _require(path.is_absolute() and not str(path).replace("\\", "/").startswith("//"),
             "Paths must be absolute local machine-setting or project paths.")
    _require(".." not in path.parts, "Parent path escapes are forbidden.")
    _require(all(":" not in part and not any(ord(char) < 32 for char in part)
                 for part in path.parts[1:]), "Path aliases and streams are forbidden.")
    for part in (path, *path.parents):
        try:
            attributes = getattr(part.lstat(), "st_file_attributes", 0)
        except FileNotFoundError:
            attributes = 0
        _require(not part.is_symlink() and not getattr(part, "is_junction", lambda: False)(),
                 "Linked paths are forbidden.")
        _require(not attributes & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0), "Reparse paths are forbidden.")
    return path


def _pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        _require(key not in result, "Duplicate JSON key: " + key)
        result[key] = value
    return result


def decode(data: bytes, limit: int = MAX_JSON) -> Any:
    _require(len(data) <= limit, "JSON byte limit exceeded.")
    # Bound nesting before the recursive JSON decoder allocates its tree.
    depth, quoted, escaped = 0, False, False
    for byte in data:
        if quoted:
            if escaped:
                escaped = False
            elif byte == 92:
                escaped = True
            elif byte == 34:
                quoted = False
        elif byte == 34:
            quoted = True
        elif byte in (91, 123):
            depth += 1
            _require(depth <= 64, "JSON nesting exceeds 64.")
        elif byte in (93, 125):
            depth -= 1
    def finite(text: str) -> float:
        value = float(text)
        _require(math.isfinite(value), "Nonfinite JSON number.")
        return value
    return json.loads(data, object_pairs_hook=_pairs, parse_float=finite,
                      parse_constant=lambda _: (_ for _ in ()).throw(ValueError("Nonfinite JSON.")))


def _schema(value: Any, name: str) -> None:
    schema = decode((SCHEMAS / f"{name}-v1.schema.json").read_bytes())
    problems = find_violations(value, schema)
    _require(not problems, f"{name}: {problems[:1]}")


def _run(runtime: Path, roster: str, install: Path, output: Path, *,
         cancellation: Any = None, timeout: float = TIMEOUT) -> dict[str, Any]:
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        process = subprocess.Popen(
            [str(runtime), "--export-mech-donor", roster, "--install", str(install),
             "--output", str(output)], cwd=runtime.parent, stdout=stdout, stderr=stderr,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        deadline = time.monotonic() + min(timeout, TIMEOUT)
        try:
            while True:
                _require(cancellation is None or not cancellation.is_set(), "Donor reading cancelled.")
                _require(time.monotonic() < deadline, "Native donor reader timed out.")
                _require(os.fstat(stdout.fileno()).st_size <= MAX_JSON and
                         os.fstat(stderr.fileno()).st_size <= MAX_LOG, "Native reader output limit exceeded.")
                if process.poll() is not None:
                    break
                time.sleep(0.05)
            stdout.seek(0)
            result = decode(stdout.read(MAX_JSON + 1))
            _require(isinstance(result, dict), "Native reader returned no JSON object.")
            _require(process.returncode == 0, str(result.get("message", "Native donor reading failed.")))
            return result
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()


def _output_files(staging: Path, summary: dict[str, Any]) -> None:
    records = [summary["definition"], *summary["controllers"], *summary["motions"].values()]
    expected = {record["path"] for record in records}
    _require(len(expected) == len(records), "Ambiguous donor output paths.")
    actual, size = set(), 0
    for path in staging.rglob("*"):
        local_path(path)
        if path.is_dir():
            continue
        _require(path.is_file(), "Unexpected donor output type.")
        relative = path.relative_to(staging).as_posix()
        size += path.stat().st_size
        _require(size <= MAX_OUTPUT and len(actual) < 4096, "Donor output byte/member limit exceeded.")
        actual.add(relative)
    _require(actual == expected, "Native output inventory differs from its summary.")
    for record in records:
        path = staging / record["path"]
        local_path(path)
        _require(path.is_file() and path.stat().st_size == record["bytes"] <= MAX_JSON,
                 "Native output size differs from its summary.")
        data = path.read_bytes()
        _require(hashlib.sha256(data).hexdigest() == record["sha256"], "Native output digest mismatch.")
        decoded = decode(data)
        if record in summary["controllers"]:
            _schema(decoded, "mw3-controller")
            _require(decoded["lod"] == summary["controllers"].index(record), "Controller LOD identity mismatch.")


def read_controller(request: Path, runtime: Path, install: Path, *,
                    cancellation: Any = None, timeout: float = TIMEOUT) -> dict[str, Any]:
    for path in (request, runtime, install):
        local_path(path)
    _require(request.is_file() and request.stat().st_size <= MAX_REQUEST, "Request is missing or exceeds 128 KiB.")
    value = decode(request.read_bytes(), MAX_REQUEST)
    _schema(value, "mw3-read-controller-request")
    _require(runtime.is_file() and install.is_dir(), "Runtime or stock installation is missing; open launcher setup.")
    output = local_path(Path(value["output"]))
    _require(not output.exists(), "Output must be new.")
    _require(request.parent in output.parents, "Output must be inside the request's project directory.")
    _require(output != install and install not in output.parents, "Output cannot be inside the stock installation.")
    # Only create missing ancestors inside the request's project directory.
    # On failure remove these empty directories, never a pre-existing parent.
    missing, ancestor = [], output.parent
    while not ancestor.exists():
        missing.append(ancestor)
        ancestor = ancestor.parent
    created: list[Path] = []
    staging: Path | None = None
    try:
        for directory in reversed(missing):
            directory.mkdir()
            created.append(directory)
        staging = Path(tempfile.mkdtemp(prefix=".mw3-donor-", dir=output.parent))
        native_output = staging / "snapshot"
        summary = _run(runtime, value["motion_donor"], install, native_output,
                       cancellation=cancellation, timeout=timeout)
        _schema(summary, "stock-summary")
        _require(summary["motion_donor"] == value["motion_donor"], "Native donor identity mismatch.")
        _output_files(native_output, summary)
        (native_output / "stock-summary.json").write_text(json.dumps(summary, allow_nan=False), encoding="utf-8")
        _require(cancellation is None or not cancellation.is_set(), "Donor reading cancelled.")
        # Both paths are siblings on one volume. Refuse a destination created meanwhile.
        _require(not output.exists(), "Output appeared during donor reading.")
        native_output.rename(output)
    finally:
        if staging is not None:
            shutil.rmtree(staging)
        if not output.exists():
            for directory in reversed(created):
                try:
                    directory.rmdir()
                except OSError:
                    pass
    return {"ok": True, "definition": str(output / summary["definition"]["path"]),
            "controllers": [str(output / row["path"]) for row in summary["controllers"]],
            "motions": str(output / "motions"), "summary": str(output / "stock-summary.json")}
