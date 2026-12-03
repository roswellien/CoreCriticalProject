"""Package the offline studio and its existing local build dependencies."""

import argparse
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

ROOT = Path(__file__).resolve().parents[4]
STUDIO = Path("games/mw3/mod-tools/muzzle-marker-studio")
MOD_TOOLS = STUDIO.parent
THREE = MOD_TOOLS / "editor/web/static/js"
FILES = [
    *(STUDIO / name for name in (
        "index.html", "studio.css", "studio.js", "prepared-mesh.js", "draft.js",
        "build_firepoint_pack.py", "README.md", "vendor/GLTFLoader.js", "vendor/STLLoader.js",
        "vendor/third-party.json",
    )),
    *(THREE / name for name in ("three.min.js", "OrbitControls.js", "THREE-LICENSE.txt", "third-party.json")),
    *(MOD_TOOLS / name for name in ("pack_builder.py", "editor/config.py", "editor/core/extract_assets_3d.py")),
    *(Path("tools/packs") / name for name in ("check_pack.py", "fill_file_table.py", "json_schema_subset.py")),
    Path("docs/packs/schemas/pack-manifest-v3.schema.json"),
    Path("LICENSE"),
]


def package(destination):
    with ZipFile(destination, "x", compression=ZIP_DEFLATED) as archive:
        archive.writestr(
            "OPEN-STUDIO.html",
            '<!doctype html><meta charset="utf-8"><title>Muzzle Marker Studio</title>'
            '<a href="games/mw3/mod-tools/muzzle-marker-studio/index.html">Open Muzzle Marker Studio</a>',
        )
        for filename in FILES:
            archive.write(ROOT / filename, filename.as_posix())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    package(parser.parse_args().output)
