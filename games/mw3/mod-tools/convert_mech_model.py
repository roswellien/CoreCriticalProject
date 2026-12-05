"""Convert rigid Blender/GLB mech art to prepared model/texture LOD pairs."""

import argparse
import sys
from pathlib import Path

from mech_model_converter import ConversionError, convert


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("output", type=Path, help="fresh output directory")
    parser.add_argument(
        "--blender", type=Path, help="modder-supplied Blender executable (never downloaded)"
    )
    args = parser.parse_args()
    try:
        report = convert(args.project, args.output, blender=args.blender)
    except (ConversionError, OSError, ValueError) as error:
        print(f"mech-model-converter: {error}", file=sys.stderr)
        return 1
    print(f"mech-model-converter: {report['model']} exported LOD 0 and LOD 1 to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
