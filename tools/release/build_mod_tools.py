"""Build a local Mod Tools source-preview ZIP from an explicit reviewed file list.

No recursive packaging: new game files, exports, geometry and caches cannot
enter this archive just because they appeared beside the editor's source.
The Mech3AX programs enter only from the archive given on the command line,
through the checked pins in mech3ax.json. This creates a review candidate
only; it does not publish a GitHub release.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = Path(__file__).with_name("mod-tools-files.json")
ARCHIVE_NAME = "mw3-mod-tools-source-preview-2026-10-21.zip"

# The Mech3AX programs ship in the ZIP from the local archive, never from Git.
_RELEASE_DIR = Path(__file__).resolve().parent
if str(_RELEASE_DIR) not in sys.path:
    sys.path.insert(0, str(_RELEASE_DIR))
import mech3ax_package  # noqa: E402


def package_entries(root: Path, manifest: Path = MANIFEST) -> dict[str, bytes]:
    """Read listed inputs; reject path escapes, duplicate names and missing files."""
    document = json.loads(manifest.read_text(encoding="utf-8"))
    if document.get("schema_version") != 1:
        raise ValueError("Unsupported package file-list schema.")
    entries = {}
    for name in document["files"]:
        relative = Path(name)
        if relative.is_absolute() or ".." in relative.parts or "\\" in name or ":" in name:
            raise ValueError(f"Invalid package path: {name}")
        path = (root / relative).resolve()
        if not path.is_relative_to(root.resolve()) or not path.is_file():
            raise ValueError(f"Missing or external package input: {name}")
        if name in entries:
            raise ValueError(f"Duplicate package input: {name}")
        entries[name] = path.read_bytes()
    return entries


def build(output_dir: Path, *, root: Path = ROOT, manifest: Path = MANIFEST,
          mech3ax_archive: Path | None = None, mech3ax_source: Path | None = None,
          mech3ax_notices: Path | None = None, mech3ax_pins: Path | None = None) -> Path:
    """Write a fresh source ZIP, content inventory and SHA-256 checksum file.

    Explicit inputs and third-party pins are checked before creating the ZIP.
    The Mech3AX programs come from the given archive and are pinned in
    mech3ax.json; they land under third-party/mech3ax/ like in an install.
    Sorted entries, fixed timestamps and file-mode metadata make repeated builds
    reproducible with the same inputs/tooling. Outputs remain review candidates;
    this function neither uploads them nor asserts editor/gameplay readiness.
    """
    missing = [
        flag for flag, value in (
            ("--mech3ax-archive", mech3ax_archive),
            ("--mech3ax-source", mech3ax_source),
            ("--mech3ax-notices", mech3ax_notices),
        )
        if value is None
    ]
    if missing:
        raise ValueError("Required Mech3AX inputs are missing: " + ", ".join(missing))
    entries = package_entries(root, manifest)
    # Verify third-party source identities, not just the presence of a notice.
    browser_dir = "games/mw3/mod-tools/editor/web/static/js/"
    provenance = json.loads(entries[browser_dir + "third-party.json"])
    for item in provenance["files"]:
        if hashlib.sha256(entries[browser_dir + item["file"]]).hexdigest() != item["sha256"]:
            raise ValueError(f"Third-party file changed: {item['file']}")
    pins_path = Path(mech3ax_pins) if mech3ax_pins is not None else mech3ax_package.PINS
    for relative, data in mech3ax_package.collect(
        Path(mech3ax_archive), Path(mech3ax_source), Path(mech3ax_notices),
        pins_path=pins_path,
    ).items():
        if relative in entries:
            raise ValueError(f"Duplicate package input: {relative}")
        entries[relative] = data
    inventory = {
        "schema_version": 1,
        "package": "Mod Tools source preview; no game runtime or game content",
        "files": [
            {"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in sorted(entries.items())
        ],
    }
    entries["PACKAGE-CONTENTS.json"] = (json.dumps(inventory, indent=2) + "\n").encode()
    output_dir.mkdir(parents=True, exist_ok=True)
    archive = output_dir / ARCHIVE_NAME
    checksum = output_dir / "SHA256SUMS.txt"
    if archive.exists() or checksum.exists():
        raise ValueError("Candidate files already exist; choose a fresh output directory.")
    with archive.open("xb") as stream:
        with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_DEFLATED) as package:
            for name, data in sorted(entries.items()):
                info = zipfile.ZipInfo(name, date_time=(2026, 10, 21, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = 0o100644 << 16
                package.writestr(info, data)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    checksum.write_text(f"{digest}  {archive.name}\n", encoding="ascii")
    return archive


def main() -> int:
    """Build a fresh local source candidate; never upload or publish a release."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output-dir",
        type=Path,
        required=True,
        help="Fresh local candidate folder, normally under reports/",
    )
    parser.add_argument(
        "--mech3ax-archive",
        type=Path,
        required=True,
        help="The original mech3ax-v0.7.0-rc3-windows.zip archive, by path",
    )
    parser.add_argument(
        "--mech3ax-source",
        type=Path,
        required=True,
        help="The Mech3AX source ZIP for the pinned commit",
    )
    parser.add_argument(
        "--mech3ax-notices",
        type=Path,
        required=True,
        help="The list of Rust libraries built into the Mech3AX programs",
    )
    parser.add_argument(
        "--mech3ax-pins",
        type=Path,
        help="Pin document override (default: mech3ax.json beside this script)",
    )
    args = parser.parse_args()
    try:
        print(build(args.output_dir, mech3ax_archive=args.mech3ax_archive,
                    mech3ax_source=args.mech3ax_source, mech3ax_notices=args.mech3ax_notices,
                    mech3ax_pins=args.mech3ax_pins))
        return 0
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        parser.exit(1, f"Package build failed: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
