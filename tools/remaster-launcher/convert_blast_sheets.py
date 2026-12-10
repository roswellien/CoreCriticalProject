"""Convert the explosion flipbook sheets (#939) from PNG to MW3H-v1 for --cc-blast-sheets.

The sheets are straight-alpha RGBA PNGs, 8 square frames across, made offline
(local/explosion-assets-2026-12-09; never in Git). The runtime has no PNG
decoder, so each becomes an MW3H-v1 file: a 28-byte header ("MW3H", little-endian
width and height, float32 u0, v0, u1, v1 = 0, 0, 1, 1) and the raw RGBA bytes.
The runtime premultiplies them when it reads them (platform/prepared_hud.cpp).
"""

import argparse
import struct
from pathlib import Path

from PIL import Image

# Must match platform/blast_sheets.h: file stem and rows of 8 frames.
SHEETS = {
    "fireball_radial": 8,
    "fireball_dome": 8,
    "reactor_mushroom": 8,
    "smoke_billow": 8,
    "smoke_wisp": 8,
    "dust_burst": 8,
    "flames_burning": 4,
}
COLUMNS = 8


def convert(source_folder: Path, output_folder: Path) -> list[Path]:
    output_folder.mkdir(parents=True, exist_ok=True)
    written = []
    for stem, rows in SHEETS.items():
        with Image.open(source_folder / f"{stem}.png") as image:
            rgba = image.convert("RGBA")
        width, height = rgba.size
        frame_size = width // COLUMNS
        sheet_is_right_shape = width % COLUMNS == 0 and height == frame_size * rows
        if not sheet_is_right_shape:
            raise ValueError(f"{stem}.png is {width}x{height}, not 8 square frames by {rows} rows")
        output = output_folder / f"{stem}.mw3h"
        header = struct.pack("<4sII4f", b"MW3H", width, height, 0.0, 0.0, 1.0, 1.0)
        output.write_bytes(header + rgba.tobytes())
        written.append(output)
    return written


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="folder with the sheet PNGs")
    parser.add_argument("output", type=Path, help="folder to write the .mw3h files to")
    arguments = parser.parse_args()
    for path in convert(arguments.source, arguments.output):
        print(path)


if __name__ == "__main__":
    main()
