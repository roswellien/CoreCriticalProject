"""Writes the authored donor import and MW3 mech that the Mod Studio checks fit.

Usage: python authored_donor_fit.py <new folder>
"""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_donor_fit import (  # noqa: E402
    _controller_geometry,
    authored_project,
    controller_standing,
)


def main():
    folder = Path(sys.argv[1]).resolve()
    folder.mkdir(parents=True)
    authored_project(folder)

    # How far the fitter thinks the MW3 mech reaches, so Studio's own drawing can be compared.
    controller = json.loads((folder / "stock/controller-0.json").read_text())
    stand = json.loads((folder / "stock/stand.json").read_text())
    _, worlds = controller_standing(controller, stand)
    points = _controller_geometry(controller, worlds)
    extents = {"minimum": points.min(axis=0).tolist(), "maximum": points.max(axis=0).tolist()}
    (folder / "standing.json").write_text(json.dumps(extents))


if __name__ == "__main__":
    main()
