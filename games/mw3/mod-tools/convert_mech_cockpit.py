"""Convert a mech's cockpit to the HD cockpit and the native base a complete mech pack needs.

See docs/packs/mech-model-converter.md (Cockpit) and the Hatamoto guide's cockpit step.
Needs a source checkout with NumPy for the native base, like build_mech_base.py.
"""

import argparse
import sys
from pathlib import Path

# Fixed shipped-layout import: under `python -I -B` the script's directory is not on
# sys.path, so add this file's own directory explicitly (same in checkout and bundle).
MOD_TOOLS_DIR = Path(__file__).resolve().parent
if str(MOD_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS_DIR))

from mech_model_converter import ConversionError
from mech_model_converter.cockpit import convert_cockpit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path, help="mech model project with a cockpit section")
    parser.add_argument("output", type=Path, help="fresh output directory")
    parser.add_argument(
        "--blender", type=Path, help="modder-supplied Blender executable (never downloaded)"
    )
    parser.add_argument(
        "--materials-input",
        type=Path,
        help="final distance materials.json from build_mech_base.py (generate/authored bases)",
    )
    parser.add_argument(
        "--overlays-input",
        type=Path,
        help="existing named-overlays.json to extend with the base's images",
    )
    args = parser.parse_args()
    try:
        report = convert_cockpit(
            args.project,
            args.output,
            blender=args.blender,
            materials_input=args.materials_input,
            overlays_input=args.overlays_input,
        )
    except (ConversionError, OSError, ValueError, OverflowError) as error:
        print(f"mech-cockpit-converter: {error}", file=sys.stderr)
        return 1
    eye = " ".join(report["eye"]["torso"])
    print(
        f"mech-cockpit-converter: {report['model']} cockpit ({report['mode']}) written to "
        f"{args.output}; eye {eye}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
