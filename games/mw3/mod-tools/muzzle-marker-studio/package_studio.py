"""Package the offline studio and its existing local build dependencies."""

import argparse
import os
import tempfile
from pathlib import Path
from zipfile import ZIP_DEFLATED, BadZipFile, LargeZipFile, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[4]
STUDIO = Path("games/mw3/mod-tools/muzzle-marker-studio")
MOD_TOOLS = STUDIO.parent
THREE = MOD_TOOLS / "editor/web/static/js"
FILES = [
    *(
        STUDIO / name
        for name in (
            "index.html",
            "studio.css",
            "studio.js",
            "prepared-mesh.js",
            "draft.js",
            "build_firepoint_pack.py",
            "README.md",
            "vendor/GLTFLoader.js",
            "vendor/STLLoader.js",
            "vendor/third-party.json",
        )
    ),
    *(
        THREE / name
        for name in ("three.min.js", "OrbitControls.js", "THREE-LICENSE.txt", "third-party.json")
    ),
    *(
        MOD_TOOLS / name
        for name in ("pack_builder.py", "mech_controller_io.py", "editor/config.py",
                     "editor/core/extract_assets_3d.py")
    ),
    *(
        Path("tools/packs") / name
        for name in ("check_pack.py", "fill_file_table.py", "json_schema_subset.py")
    ),
    Path("docs/packs/schemas/pack-manifest-v3.schema.json"),
    Path("LICENSE"),
]


def package(destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink():
        raise ValueError("The output must not be a symbolic link")
    opener = (
        b'<!doctype html><meta charset="utf-8"><title>Muzzle Marker Studio</title>'
        b'<a href="games/mw3/mod-tools/muzzle-marker-studio/index.html">'
        b"Open Muzzle Marker Studio</a>"
    )
    temporary = None
    try:
        # A sibling keeps replacement on the same filesystem; only a complete,
        # closed archive may replace a previous successful export.
        with tempfile.NamedTemporaryFile(
            dir=destination.parent, prefix=destination.name + ".", suffix=".partial", delete=False
        ) as stream:
            temporary = Path(stream.name)
            with ZipFile(stream, "w", compression=ZIP_DEFLATED, compresslevel=9) as archive:
                members = {filename.as_posix(): filename for filename in FILES}
                members["OPEN-STUDIO.html"] = None
                for name, filename in sorted(members.items()):
                    if filename is None:
                        data = opener
                    else:
                        source = ROOT / filename
                        if source.is_symlink() or not source.is_file():
                            raise OSError(f"Expected a regular studio input: {filename}")
                        data = source.read_bytes()
                    info = ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
                    info.create_system = 3
                    info.external_attr = 0o100644 << 16
                    info.compress_type = ZIP_DEFLATED
                    archive.writestr(info, data, compresslevel=9)
        os.replace(temporary, destination)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    try:
        package(parser.parse_args(argv).output)
    except (OSError, ValueError, RuntimeError, BadZipFile, LargeZipFile) as error:
        parser.exit(1, f"Could not package studio. {error}\n")


if __name__ == "__main__":
    main()
