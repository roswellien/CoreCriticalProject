"""Convert a mech's cockpit scene into the HD cockpit a pack binds (contract 4, Cockpits).

The HD cockpit is a BWMESH2 mesh, BWTEX1 textures and cockpit-marks-v1 marks, all in the
torso node's space: the native cockpit tree hangs on the torso part node at zero offset and
the runtime draws the HD cockpit at that pose with no further transform. The modder authors
the cockpit in the mech's world rest pose, aligned with the exterior; this module converts
it. NumPy-free: the native base is cockpit_base.py. See docs/packs/mech-model-converter.md.
"""

import math
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

from . import core
from .data import (
    Budget,
    CockpitError,
    ConversionError,
    inverse,
    multiply,
    normalization,
    point,
    read_json,
    require_cockpit,
    safe_name,
)
from .glb import Glb

# Native -> donor axes, row-major: donor (x, y, z) = (-z, -x, y). The same matrix as the
# runtime's mw34::donor::axis() (runtime/mw3-re/src/frontend/core_critical/renderer/
# donor_retarget.hpp), which builds each donor reference pose as axis * native * axis^-1
# (prepared_models.cpp donor_pose). A test compares the two.
NATIVE_TO_DONOR = [0, 0, -1, 0, -1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1]
# Its inverse (a rotation, so the transpose): native (x, y, z) = (-y, z, -x).
DONOR_TO_NATIVE = [0, -1, 0, 0, 0, 0, 1, 0, -1, 0, 0, 0, 0, 0, 0, 1]
EYE_MARKER = "cockpit_eye"
# The game's cockpit camera default (player_view.cpp make_cameras); admission refuses it.
GAME_DEFAULT_EYE = (0.0, 2.0, 0.0)
OWNER = "cockpit"


@dataclass
class HdCockpit:
    """The converted HD cockpit and what the native base and the report need from it."""

    mesh: bytes
    textures: bytes
    marks: dict
    # (output name, source material, corner count) per batch, in file order.
    batches: list
    # Source material -> torso-space corners [(position, normal, uv)], three per triangle.
    triangles: dict
    eye: list  # torso space, as the definition gets it (stock mode: the stock eye)
    source_eye: list
    offset: list = field(default_factory=lambda: [0.0, 0.0, 0.0])
    scale: float = 1.0
    warnings: list = field(default_factory=list)


def torso_transform(project):
    """Source world -> torso node space: native axes after undoing the torso's rest pose.

    p_torso = A^-1 * R^-1 * N * p, where N is the project normalization (source -> donor),
    R the donor-space rest of the "torso" reference and A the native -> donor axis map.
    R = A * T * A^-1 for the native torso rest T (every HD reference must agree with its
    native control), so this equals T^-1 * A^-1 * N * p.
    """
    torso = next(r for r in project["rig"]["references"] if r["name"] == "torso")
    to_donor = normalization(project["normalization"])
    return multiply(DONOR_TO_NATIVE, multiply(inverse(torso["rest"]), to_donor))


def _determinant(m):
    return (
        m[0] * (m[5] * m[10] - m[6] * m[9])
        - m[1] * (m[4] * m[10] - m[6] * m[8])
        + m[2] * (m[4] * m[9] - m[5] * m[8])
    )


def _finite_vector(value, length, context):
    require_cockpit(
        isinstance(value, list)
        and len(value) == length
        and all(type(v) in (int, float) and math.isfinite(v) for v in value),
        context,
        "cockpit-geometry-invalid",
        f"expected {length} finite numbers",
    )
    return [float(v) for v in value]


def _direction(transform, value, context):
    """A normal through the inverse transpose of `transform`, unit length."""
    inv = inverse(transform)
    result = [sum(inv[k * 4 + row] * value[k] for k in range(3)) for row in range(3)]
    length = math.sqrt(sum(v * v for v in result))
    require_cockpit(
        math.isfinite(length) and length > 1e-12,
        context,
        "cockpit-geometry-invalid",
        "degenerate normal",
    )
    return [v / length for v in result]


def scene_eye(scene):
    """The cockpit_eye marker of a normalized cockpit scene, or None."""
    markers = scene.get("markers", {})
    return markers.get(EYE_MARKER)


def check_scene(scene, context):
    """The normalized intermediate, version 1, with an optional markers object."""
    invalid = "cockpit-geometry-invalid"
    require_cockpit(isinstance(scene, dict), context, invalid, "expected an object")
    require_cockpit(
        scene.keys() <= {"version", "objects", "markers"} and "objects" in scene,
        context,
        invalid,
        "expected version, objects and optional markers",
    )
    require_cockpit(
        type(scene.get("version")) is int and scene["version"] == 1,
        context,
        invalid,
        "unsupported intermediate version",
    )
    require_cockpit(
        isinstance(scene["objects"], list) and scene["objects"],
        context,
        invalid,
        "missing cockpit geometry",
    )
    markers = scene.get("markers", {})
    require_cockpit(
        isinstance(markers, dict) and markers.keys() <= {EYE_MARKER},
        f"{context} markers",
        invalid,
        f"only {EYE_MARKER} is a marker",
    )
    if EYE_MARKER in markers:
        _finite_vector(markers[EYE_MARKER], 3, f"{context} {EYE_MARKER}")


def scene_corners(scene, config, materials, transform, context, budget):
    """Transform every triangle of a normalized scene into torso space, by source material.

    Weights are read for shape only: the cockpit follows the torso alone.
    """
    check_scene(scene, context)
    for obj in scene["objects"]:
        require_cockpit(
            isinstance(obj, dict) and isinstance(obj.get("vertices"), list),
            context,
            "cockpit-geometry-invalid",
            "expected triangle corners",
        )
        budget.corners(len(obj["vertices"]), context, "prepared")
    mirrored = _determinant(transform) < 0
    corners = {}
    names = set()
    for obj in scene["objects"]:
        require_cockpit(
            obj.keys() == {"name", "material", "vertices"},
            context,
            "cockpit-geometry-invalid",
            "objects need name, material and vertices",
        )
        label, material = obj["name"], obj["material"]
        at = f"{context}, object {label}, material {material}"
        names.add(label)
        require_cockpit(
            material in materials,
            at,
            "cockpit-material-unmapped",
            "assign it in cockpit.materials",
        )
        vertices = obj["vertices"]
        require_cockpit(
            len(vertices) > 0 and len(vertices) % 3 == 0,
            at,
            "cockpit-geometry-invalid",
            "expected triangle corners",
        )
        out = corners.setdefault(material, [])
        for offset in range(0, len(vertices), 3):
            triangle = []
            for index in range(offset, offset + 3):
                where = f"{at}, corner {index}"
                vertex = vertices[index]
                require_cockpit(
                    isinstance(vertex, dict)
                    and vertex.keys() == {"position", "normal", "uv", "weights"}
                    and isinstance(vertex["weights"], list),
                    where,
                    "cockpit-geometry-invalid",
                    "expected position, normal, uv and weights",
                )
                position = point(transform, _finite_vector(vertex["position"], 3, where))
                direction = _direction(transform, _finite_vector(vertex["normal"], 3, where), where)
                uv = _finite_vector(vertex["uv"], 2, where)
                require_cockpit(
                    all(abs(v) <= 3.402823466e38 for v in position + uv),
                    where,
                    "cockpit-geometry-invalid",
                    "corner exceeds float32 range",
                )
                triangle.append((position, direction, uv))
            if mirrored:
                triangle[1], triangle[2] = triangle[2], triangle[1]
            out.extend(triangle)
    if "objects" in config:
        require_cockpit(
            names == set(config["objects"]),
            context,
            "cockpit-source-invalid",
            "object selection differs from the extracted scene",
        )
    return corners


def load_scene(project_path, source_value, config, selector, blender, temporary, budget):
    """Read one cockpit selection into the normalized intermediate: (scene, glb or None).

    `selector` is "cockpit" (the HD cockpit, with its cockpit_eye marker) or "cockpit-base"
    (an authored low-poly base; markers are not read).
    """
    context = "cockpit" if selector == "cockpit" else "cockpit.base"
    source = Path(project_path).parent / source_value
    where = f"{context} ({source.name})"
    require_cockpit(
        source.is_file(), where, "cockpit-source-invalid", f"source file not found: {source_value}"
    )
    suffix = source.suffix.lower()
    glb = None
    try:
        if suffix == ".blend":
            require_cockpit(
                blender is not None and Path(blender).is_file(),
                where,
                "cockpit-source-invalid",
                ".blend requires --blender PATH",
            )
            scene = core.blender_scene(blender, source, project_path, selector, temporary, context)
        elif suffix == ".glb":
            glb = Glb(source, budget)
            scene = glb.scene(config.get("objects"))
            if selector == "cockpit":
                found = glb.markers(EYE_MARKER)
                require_cockpit(
                    len(found) <= 1,
                    where,
                    "cockpit-eye-ambiguous",
                    f"{len(found)} GLB nodes are named {EYE_MARKER}",
                )
                if found:
                    scene["markers"] = {EYE_MARKER: found[0]}
        else:
            scene = read_json(source, 512 * 1024 * 1024)
    except CockpitError:
        raise
    except (ConversionError, OSError, ValueError, KeyError, TypeError) as error:
        # blender_export.py names the eye code in its own refusal text.
        code = "cockpit-eye-ambiguous" if "cockpit-eye-ambiguous" in str(error) else None
        raise CockpitError(where, code or "cockpit-source-invalid", str(error)) from error
    if selector != "cockpit" and isinstance(scene, dict):
        scene.pop("markers", None)
    return scene, glb


def write_mesh2(batches):
    """BWMESH2: batch count, then owner, visibility, corner count, colour and <8f corners.

    The owner is "cockpit" and the visibility the batch's output material name: both are
    labels only, since the runtime draws every cockpit batch every frame
    (platform/prepared_visuals.cpp read_mesh).
    """
    mesh = bytearray(b"BWMESH2\0" + struct.pack("<I", len(batches)))
    for output, corners in batches:
        mesh += core._field(OWNER) + core._field(output)
        mesh += struct.pack("<II", len(corners), 0xFFFFFFFF)
        for position, direction, uv in corners:
            mesh += struct.pack("<8f", *position, *direction, *uv)
    return bytes(mesh)


def format_eye(eye):
    """The eye as the definition gets it: 6 decimals, at least one, no negative zero.

    Returns the three texts and their float32 values, which is what zrdr reads.
    """
    texts, values = [], []
    for component in eye:
        rounded = round(component, 6)
        if rounded == 0:
            rounded = 0.0
        text = f"{rounded:.6f}".rstrip("0")
        if text.endswith("."):
            text += "0"
        texts.append(text)
        values.append(struct.unpack("<f", struct.pack("<f", float(text)))[0])
    return texts, values


def definition_line(texts):
    return f'"camera" ("attach" ("desired_pos" ({" ".join(texts)})))'


def hd_cockpit(project, scene, base_dir, *, glb=None, budget=None):
    """Convert the cockpit scene: torso-space BWMESH2, BWTEX1 and marks, and the eye."""
    budget = budget if budget is not None else Budget()
    cockpit = project["cockpit"]
    base = cockpit["base"]
    transform = torso_transform(project)
    corners = scene_corners(scene, cockpit, cockpit["materials"], transform, "cockpit", budget)
    marker = scene_eye(scene)
    require_cockpit(
        marker is not None,
        "cockpit",
        "cockpit-eye-missing",
        f"add an empty named {EYE_MARKER} at the eye position",
    )
    source_eye = [float(v) for v in marker]
    eye = point(transform, source_eye)
    offset, scale = [0.0, 0.0, 0.0], 1.0
    if base["mode"] == "stock":
        # Replacement fit: the eye lands on the stock eye; scale only when asked.
        stock = [float(v) for v in base["stock_eye"]]
        scale = float(base.get("scale", 1))
        offset = [stock[axis] - eye[axis] for axis in range(3)]
        for label, values in corners.items():
            corners[label] = [
                ([stock[a] + scale * (p[a] - eye[a]) for a in range(3)], n, uv)
                for p, n, uv in values
            ]
        eye = stock
    roles = core.cockpit_roles(cockpit)
    for label in roles:
        require_cockpit(
            label in corners,
            f"cockpit material {label}",
            "cockpit-mark-unused",
            "no triangle uses this marked material",
        )
    used = sorted(corners, key=lambda label: core.cockpit_output_name(cockpit, label))
    batches, bindings, listing = [], [], []
    for image, label in enumerate(used):
        output = core.cockpit_output_name(cockpit, label)
        values = corners[label]
        for start in range(0, len(values), core.MAX_CORNERS):
            chunk = values[start : start + core.MAX_CORNERS]
            batches.append((output, chunk))
            bindings.append(image)
            listing.append({"material": output, "source": label, "corners": len(chunk)})
    require_cockpit(
        len(batches) <= core.MAX_BATCHES,
        "cockpit",
        "cockpit-limit",
        f"{len(batches)} batches, at most {core.MAX_BATCHES}",
    )
    mesh = write_mesh2(batches)
    textures = core.write_textures(
        cockpit["materials"], used, base_dir, bindings, glb=glb, budget=budget
    )
    require_cockpit(
        len(mesh) <= 512 * 1024 * 1024 and len(textures) <= 512 * 1024 * 1024,
        "cockpit",
        "cockpit-limit",
        "prepared payload exceeds 512 MiB",
    )
    marks = {
        "version": 1,
        "glass": [core.cockpit_output_name(cockpit, g) for g in cockpit["glass"]],
    }
    if cockpit.get("screens"):
        marks["screens"] = [
            {"slot": s["slot"], "material": core.cockpit_output_name(cockpit, s["material"])}
            for s in cockpit["screens"]
        ]
    if cockpit.get("damage"):
        marks["damage"] = [
            {"material": core.cockpit_output_name(cockpit, d["material"]), "piece": d["piece"]}
            for d in cockpit["damage"]
        ]
    return HdCockpit(
        mesh=mesh,
        textures=textures,
        marks=marks,
        batches=listing,
        triangles=corners,
        eye=eye,
        source_eye=source_eye,
        offset=offset,
        scale=scale,
    )


# ---------------------------------------------------------------------------------------
# Reading the converter's own files back (the self-check, docs/packs/mech-model-converter.md)
# ---------------------------------------------------------------------------------------


class _Reader:
    def __init__(self, data, magic):
        self.data, self.offset = data, 0
        self.check(data.startswith(magic), "wrong magic")
        self.offset = len(magic)

    @staticmethod
    def check(condition, message):
        require_cockpit(condition, "self-check", "cockpit-self-check", message)

    def take(self, count):
        self.check(self.offset + count <= len(self.data), "truncated file")
        value = self.data[self.offset : self.offset + count]
        self.offset += count
        return value

    def unpack(self, fmt):
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))

    def name(self, optional=False):
        raw = self.take(32)
        self.check(b"\0" in raw, "unterminated name")
        text = raw.split(b"\0")[0]
        self.check(optional or text, "empty name")
        decoded = text.decode("ascii", "replace")
        self.check(not text or safe_name(decoded), f"unsafe name {decoded!r}")
        return decoded

    def finish(self):
        self.check(self.offset == len(self.data), "trailing bytes")


def read_mesh2(data):
    """BWMESH2 with read_mesh's rules (platform/prepared_visuals.cpp). The reader allows an
    empty visibility name for BWMESH2; the converter always writes one, so it is required.
    """
    reader = _Reader(data, b"BWMESH2\0")
    (count,) = reader.unpack("<I")
    reader.check(1 <= count <= 256, "batch count must be 1-256")
    batches = []
    for _ in range(count):
        owner, visibility = reader.name(), reader.name()
        vertices, _colour = reader.unpack("<II")
        reader.check(0 < vertices <= 65535 and vertices % 3 == 0, "invalid corner count")
        corners = []
        for _ in range(vertices):
            values = reader.unpack("<8f")
            reader.check(all(math.isfinite(v) for v in values), "non-finite corner")
            length = sum(float(v) * v for v in values[3:6])
            reader.check(length >= 1e-12, "degenerate vertex normal")
            corners.append(values)
        batches.append((owner, visibility, corners))
    reader.finish()
    return batches


def read_textures(data):
    """BWTEX1: (bindings, [(name, width, height, pixels)])."""
    reader = _Reader(data, b"BWTEX1\0\0")
    batches, count = reader.unpack("<II")
    reader.check(1 <= batches <= 256 and 1 <= count <= 256, "invalid texture counts")
    bindings = reader.unpack(f"<{batches}I")
    images = []
    for _ in range(count):
        label = reader.name()
        width, height, _identity = reader.unpack("<IIQ")
        reader.check(1 <= width <= 4096 and 1 <= height <= 4096, "invalid texture size")
        images.append((label, width, height, reader.take(width * height * 2)))
    reader.finish()
    reader.check(all(index < count for index in bindings), "invalid texture binding")
    return list(bindings), images


def _check_pack_module():
    tools = Path(__file__).resolve().parents[4] / "tools/packs"
    if str(tools) not in sys.path:
        sys.path.insert(0, str(tools))
    import check_pack

    return check_pack


def check_hd(hd):
    """Read the HD files back and apply the pack checker's and the runtime's marks rules."""
    batches = read_mesh2(hd.mesh)
    bindings, images = read_textures(hd.textures)
    check = _Reader.check
    check(len(bindings) == len(batches), "texture bindings differ from the mesh batches")
    violations = _check_pack_module().cockpit_marks_violations(hd.marks)
    check(not violations, "; ".join(violations))
    # The runtime drops a cockpit whose marked material is no batch's image
    # (prepared_cockpits.cpp resolve_marks).
    bound = {images[index][0] for index in bindings}
    marked = list(hd.marks["glass"])
    marked += [s["material"] for s in hd.marks.get("screens", [])]
    marked += [d["material"] for d in hd.marks.get("damage", [])]
    for label in marked:
        check(label in bound, f"marks material {label} is not in the mesh")
    return batches, bindings, images


def material_images(materials, labels, base_dir, glb, budget):
    """Decode the assigned images of `labels` the way BWTEX1 stores them: label ->
    (width, height, RGB565 bytes, flipped top to bottom)."""
    records = core._textures(materials, labels, Path(base_dir), glb, budget)
    images = {}
    for label, record in zip(labels, records):
        width, height, _identity = struct.unpack_from("<IIQ", record, 32)
        images[label] = (width, height, bytes(record[48:]))
    return images


__all__ = [
    "ConversionError",
    "CockpitError",
    "HdCockpit",
    "check_hd",
    "definition_line",
    "format_eye",
    "hd_cockpit",
    "load_scene",
    "material_images",
    "read_mesh2",
    "read_textures",
    "torso_transform",
]
