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
    run_donor_fit,
)

# One box for each bone with a surface: its centre and half its size. The model faces +X with
# its left along +Y, like every fitted model, and stands from 0 to 4 high.
BOXES = {
    "Pelvis": ((0, 0, 2.05), (0.3, 0.35, 0.2)),
    "Torso_Pitch": ((0.1, 0, 3.5), (0.4, 0.5, 0.5)),
}
for side, sign in (("Left", 1), ("Right", -1)):
    BOXES[f"Upperarm_{side}"] = ((0, sign * 1.45, 3), (0.15, 0.4, 0.15))
    BOXES[f"Forearm_{side}"] = ((0.1, sign * 2.25, 3), (0.25, 0.2, 0.2))
    BOXES[f"Thigh_{side}"] = ((-0.2, sign * 0.5, 1.5), (0.15, 0.15, 0.4))
    BOXES[f"Calf_{side}"] = ((-0.2, sign * 0.5, 0.6), (0.15, 0.15, 0.35))
    BOXES[f"Foot0_{side}"] = ((0.1, sign * 0.5, 0.1), (0.35, 0.2, 0.1))

# The far-away model differs from the close one here: this box's top has an extra middle corner.
DETAILED_BONE = "Torso_Pitch"
DETAILED_FACES = 4


def box_side(centre, half, axis, direction, bone):
    """Return the four corners of one side, counter-clockwise as seen from outside."""
    normal = [0, 0, 0]
    normal[axis] = direction
    across, along = [other for other in range(3) if other != axis]
    # The two other axes turn clockwise around Y, unlike around X and Z.
    clockwise = (direction < 0) != (axis == 1)
    turns = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
    if clockwise:
        turns.reverse()
    corners = []
    for first, second in turns:
        position = list(centre)
        position[axis] += direction * half[axis]
        position[across] += first * half[across]
        position[along] += second * half[along]
        uv = [(first + 1) / 2, (second + 1) / 2]
        corners.append({"position": position, "normal": normal, "uv": uv, "bone": bone})
    return corners


def authored_surface():
    surface = []
    for bone, (centre, half) in BOXES.items():
        sides = [(axis, direction) for axis in (2, 1, 0) for direction in (1, -1)]
        for axis, direction in sides:
            corners = box_side(centre, half, axis, direction, bone)
            is_top = (axis, direction) == (2, 1)
            if bone == DETAILED_BONE and is_top:
                position = [centre[0], centre[1], centre[2] + half[2]]
                middle = dict(corners[0], position=position, uv=[0.5, 0.5])
                for index in range(DETAILED_FACES):
                    surface += [corners[index], corners[(index + 1) % 4], middle]
            else:
                surface += [corners[0], corners[1], corners[2]]
                surface += [corners[0], corners[2], corners[3]]
    return surface


def write_distance_model(folder):
    """Save a hand-made far-away model: the fitted one without the extra middle corner."""
    settings = json.loads((folder / "fit.json").read_text())
    del settings["authored_lod1"]
    (folder / "fit.json").write_text(json.dumps(settings))
    run_donor_fit(folder / "request.json")
    scene = json.loads((folder / "fit/run-002/lod0.json").read_text())
    part = next(item for item in scene["objects"] if item["name"].endswith(DETAILED_BONE))
    fan, rest = part["vertices"][: DETAILED_FACES * 3], part["vertices"][DETAILED_FACES * 3 :]
    corners = [fan[index * 3] for index in range(DETAILED_FACES)]
    first_half = [corners[0], corners[1], corners[2]]
    second_half = [corners[0], corners[2], corners[3]]
    part["vertices"] = first_half + second_half + rest
    (folder / "authored-lod1.json").write_text(json.dumps(scene))


def main():
    folder = Path(sys.argv[1]).resolve()
    folder.mkdir(parents=True)
    authored_project(folder, surface=authored_surface())
    write_distance_model(folder)

    # How far the fitter thinks the MW3 mech reaches, so Studio's own drawing can be compared.
    controller = json.loads((folder / "stock/controller-0.json").read_text())
    stand = json.loads((folder / "stock/stand.json").read_text())
    _, worlds = controller_standing(controller, stand)
    points = _controller_geometry(controller, worlds)
    extents = {"minimum": points.min(axis=0).tolist(), "maximum": points.max(axis=0).tolist()}
    (folder / "standing.json").write_text(json.dumps(extents))


if __name__ == "__main__":
    main()
