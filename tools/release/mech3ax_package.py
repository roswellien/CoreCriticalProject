"""Collect the pinned Mech3AX programs from the original archive for release packaging.

The Mech3AX programs are never committed to Git. Release scripts take them
from the local archive, given by path, and every SHA-256 pin in mech3ax.json
is checked before anything is staged. A null pin means that part is still
missing, and a release build stops with a clear message instead of guessing.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path
import zipfile

PINS = Path(__file__).with_name("mech3ax.json")
NOTICE = Path(__file__).with_name("mech3ax-NOTICE.txt")

# Where the files land inside the Mod Tools (ToolsRoot) and the source ZIP.
SHIPPED_PREFIX = "third-party/mech3ax/"
NOTICE_NAME = "NOTICE.txt"

TOP_KEYS = {
    "schema_version",
    "package",
    "version",
    "platform",
    "licence",
    "source_commit",
    "archive_folder",
    "notice_sha256",
    "source_zip",
    "library_notices",
    "files",
}
ENTRY_KEYS = {"archive_name", "name", "sha256"}
SIDE_KEYS = {"name", "sha256"}
# The programs may only be passed on together with their licence and readme, so a pin
# document that leaves one out is refused.
REQUIRED_FILES = {"unzbd.exe", "rezbd.exe", "LICENSE", "README.md"}
SHA256_PATTERN = re.compile(r"[0-9a-f]{64}")


class PinError(ValueError):
    """A pin document or input is missing, unknown or does not match its pin."""


def _check_keys(document: dict, allowed: set[str], where: str) -> None:
    if not isinstance(document, dict):
        raise PinError(f"{where} must be a JSON object.")
    for key in document:
        if key not in allowed:
            raise PinError(f"Unknown key in {where}: {key}")
    for key in allowed:
        if key not in document:
            raise PinError(f"Missing key in {where}: {key}")


def _check_name(name: object, where: str) -> str:
    if not isinstance(name, str) or not name:
        raise PinError(f"{where} must be a non-empty string.")
    if any(character in name for character in "/\\:") or name in (".", ".."):
        raise PinError(f"Unsafe name in {where}: {name}")
    return name


def _check_sha256(value: object, where: str) -> str | None:
    # null means the part is still missing; the caller turns that into a clear stop.
    if value is None:
        return None
    if not isinstance(value, str) or not SHA256_PATTERN.fullmatch(value):
        raise PinError(f"{where} must be a lowercase SHA-256 hex string or null.")
    return value


def read_pins(path: Path = PINS) -> dict:
    """Read the pin document strictly: unknown or missing keys are errors."""
    try:
        document = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PinError(f"Cannot read Mech3AX pins from {path}: {error}") from error
    _check_keys(document, TOP_KEYS, str(path))
    if document["schema_version"] != 1:
        raise PinError(f"Unsupported Mech3AX pin schema version: {document['schema_version']}")
    for key in ("package", "version", "platform", "licence", "archive_folder"):
        _check_name(document[key], f"{path}:{key}")
    if document["licence"] != "EUPL-1.2":
        raise PinError(f"{path}:licence must be EUPL-1.2, got {document['licence']}")
    commit = document["source_commit"]
    if not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise PinError(f"{path}:source_commit must be a 40-digit hex commit.")
    _check_sha256(document["notice_sha256"], f"{path}:notice_sha256")
    for key in ("source_zip", "library_notices"):
        _check_keys(document[key], SIDE_KEYS, f"{path}:{key}")
        _check_name(document[key]["name"], f"{path}:{key}.name")
        _check_sha256(document[key]["sha256"], f"{path}:{key}.sha256")
    files = document["files"]
    if not isinstance(files, list) or not files:
        raise PinError(f"{path}:files must be a non-empty list.")
    for entry in files:
        _check_keys(entry, ENTRY_KEYS, f"{path}:files[]")
        _check_name(entry["archive_name"], f"{path}:files[].archive_name")
        _check_name(entry["name"], f"{path}:files[].name")
        _check_sha256(entry["sha256"], f"{path}:files[].sha256")
        # Only the two programs are used and agreed on, so the archive's DLL stays out.
        for name in (entry["archive_name"], entry["name"]):
            if name.lower().endswith(".dll"):
                raise PinError(f"{path}: the runtime DLL is never packaged: {name}")
    names = [entry["name"] for entry in files]
    if len(names) != len(set(names)):
        raise PinError(f"Duplicate shipped Mech3AX name in {path}.")
    if set(names) != REQUIRED_FILES:
        raise PinError(f"{path}:files must be exactly {', '.join(sorted(REQUIRED_FILES))}.")
    return document


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _required_pin(value: str | None, where: str) -> str:
    if value is None:
        raise PinError(
            f"{where} is still missing: fill in its sha256 in mech3ax.json before a release build."
        )
    return value


def _check_bytes(name: str, data: bytes, expected: str | None, where: str) -> None:
    actual = _sha256(data)
    wanted = _required_pin(expected, where)
    if actual != wanted:
        raise PinError(f"{name} does not match its pin in {where}: {actual} != {wanted}")


def collect(
    archive: Path,
    source_zip: Path | None,
    library_notices: Path | None,
    *,
    pins_path: Path = PINS,
) -> dict[str, bytes]:
    """Return {path under third-party/mech3ax/: bytes} for the pinned files.

    Only the listed archive entries are read, so the DLL and anything else in
    the archive can never be taken. Every SHA-256 pin is checked; a null pin
    stops with the name of the part that is still missing.
    """
    pins = read_pins(pins_path)
    folder = pins["archive_folder"]
    try:
        with zipfile.ZipFile(archive) as package:
            names = set(package.namelist())
            collected: dict[str, bytes] = {}
            for entry in pins["files"]:
                archive_name = f"{folder}/{entry['archive_name']}"
                if archive_name not in names:
                    raise PinError(f"The archive {archive} has no {archive_name}.")
                data = package.read(archive_name)
                _check_bytes(entry["archive_name"], data, entry["sha256"],
                             f"mech3ax.json files[] {entry['name']}")
                shipped = SHIPPED_PREFIX + entry["name"]
                collected[shipped] = data
    except zipfile.BadZipFile as error:
        raise PinError(f"{archive} is not a readable ZIP archive: {error}") from error

    for key, supplied, label in (
        ("source_zip", source_zip, "the Mech3AX source ZIP"),
        ("library_notices", library_notices, "the Mech3AX library notices"),
    ):
        pin = pins[key]
        if supplied is None:
            raise PinError(
                f"{label} is still missing: pass its file and fill in {key}.sha256 "
                "in mech3ax.json before a release build."
            )
        data = Path(supplied).read_bytes()
        _check_bytes(pin["name"], data, pin["sha256"], f"mech3ax.json {key}")
        shipped = SHIPPED_PREFIX + pin["name"]
        if shipped in collected:
            raise PinError(f"Duplicate shipped Mech3AX name: {pin['name']}")
        collected[shipped] = data

    notice = NOTICE.read_bytes()
    _check_bytes(NOTICE_NAME, notice, pins["notice_sha256"], "mech3ax.json notice_sha256")
    collected[SHIPPED_PREFIX + NOTICE_NAME] = notice
    return collected


def verify(folder: Path, *, pins_path: Path = PINS) -> None:
    """Check an already staged folder: every pinned file with the right hash, and no other file."""
    pins = read_pins(pins_path)
    expected: dict[str, str] = {}
    for entry in pins["files"]:
        expected[entry["name"]] = _required_pin(
            entry["sha256"], f"mech3ax.json files[] {entry['name']}")
    for key in ("source_zip", "library_notices"):
        pin = pins[key]
        expected[pin["name"]] = _required_pin(pin["sha256"], f"mech3ax.json {key}")
    expected[NOTICE_NAME] = _required_pin(
        pins["notice_sha256"], "mech3ax.json notice_sha256")

    staged = Path(folder)
    if not staged.is_dir():
        raise PinError(f"The staged Mech3AX folder does not exist: {staged}")
    for path in sorted(staged.rglob("*")):
        if not path.is_file():
            raise PinError(f"Unexpected folder in the staged Mech3AX folder: {path.name}")
    actual = {
        path.relative_to(staged).as_posix(): _sha256(path.read_bytes())
        for path in sorted(staged.rglob("*"))
    }
    for name, digest in sorted(actual.items()):
        if name not in expected:
            raise PinError(f"Unexpected file in the staged Mech3AX folder: {name}")
        if digest != expected[name]:
            raise PinError(f"Staged Mech3AX file changed: {name}")
    for name in sorted(expected):
        if name not in actual:
            raise PinError(f"Missing file in the staged Mech3AX folder: {name}")


def _stage(archive: Path, source_zip: Path, library_notices: Path, output: Path) -> None:
    collected = collect(archive, source_zip, library_notices)
    output = Path(output)
    if output.exists() and any(output.iterdir()):
        raise PinError(f"The Mech3AX output folder is not empty: {output}")
    output.mkdir(parents=True, exist_ok=True)
    for relative, data in sorted(collected.items()):
        destination = output / relative[len(SHIPPED_PREFIX):]
        destination.write_bytes(data)
    verify(output)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    stage = commands.add_parser("stage", help="Stage the pinned files into an output folder")
    stage.add_argument("--archive", type=Path, required=True, help="The original Mech3AX ZIP")
    stage.add_argument("--source-zip", type=Path, help="The Mech3AX source ZIP")
    stage.add_argument("--library-notices", type=Path, help="The built-in Rust library notices")
    stage.add_argument("--output", type=Path, required=True, help="Fresh output folder")
    check = commands.add_parser("verify", help="Verify an already staged folder")
    check.add_argument("--folder", type=Path, required=True,
                       help="The staged third-party/mech3ax folder")
    args = parser.parse_args(argv)
    try:
        if args.command == "stage":
            _stage(args.archive, args.source_zip, args.library_notices, args.output)
            print(f"Staged Mech3AX into {args.output}")
        else:
            verify(args.folder)
            print(f"Verified {args.folder}")
        return 0
    except (OSError, PinError, zipfile.BadZipFile) as error:
        # On standard output, because build_installer.ps1 repeats these lines in its own error.
        print(f"Mech3AX packaging failed: {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
