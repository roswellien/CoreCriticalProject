"""Convert a mech's cockpit scene into the HD cockpit a pack binds (contract 4, Cockpits).

The HD cockpit is a BWMESH2 mesh, BWTEX1 textures and cockpit-marks-v1 marks, all in the
torso node's space: the native cockpit tree hangs on the torso part node at zero offset and
the runtime draws the HD cockpit at that pose with no further transform. The modder authors
the cockpit in the mech's world rest pose, aligned with the exterior; this module converts
it. NumPy-free: the native base is cockpit_base.py. See docs/packs/mech-model-converter.md.
"""

import hashlib
import json
import math
import struct
import subprocess
import sys
import tempfile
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


FLOAT32_MAX = 3.402823466e38


def _float32(values, context):
    """Refuse values a float32 field cannot hold (BWMESH2 corners, the eye's text)."""
    require_cockpit(
        all(math.isfinite(v) and abs(v) <= FLOAT32_MAX for v in values),
        context,
        "cockpit-geometry-invalid",
        "a value exceeds float32 range",
    )
    return values


def _direction(inv, value, context):
    """A normal through the inverse transpose: `inv` is the transform's inverse."""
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
        try:
            budget.corners(len(obj["vertices"]), context, "prepared")
        except CockpitError:
            raise
        except ConversionError as error:
            raise CockpitError(context, "cockpit-limit", str(error)) from error
    mirrored = _determinant(transform) < 0
    inv = inverse(transform)  # for the normals, once per scene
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
        require_cockpit(
            isinstance(label, str) and isinstance(material, str),
            context,
            "cockpit-geometry-invalid",
            "object name and material must be text",
        )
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
                direction = _direction(inv, _finite_vector(vertex["normal"], 3, where), where)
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
    except (
        ConversionError,
        OSError,
        ValueError,
        KeyError,
        TypeError,
        RecursionError,
        subprocess.TimeoutExpired,
    ) as error:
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
    eye = _float32(point(transform, source_eye), "cockpit eye")
    offset, scale = [0.0, 0.0, 0.0], 1.0
    if base["mode"] == "stock":
        # Replacement fit: the eye lands on the stock eye; scale only when asked.
        stock = _float32([float(v) for v in base["stock_eye"]], "cockpit.base.stock_eye")
        scale = float(base.get("scale", 1))
        offset = [stock[axis] - eye[axis] for axis in range(3)]
        for label, values in corners.items():
            corners[label] = [
                (_float32([stock[a] + scale * (p[a] - eye[a]) for a in range(3)], label), n, uv)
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
    textures = _images(
        lambda: core.write_textures(
            cockpit["materials"], used, base_dir, bindings, glb=glb, budget=budget
        )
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
    reader.check(len({image[0] for image in images}) == count, "duplicate texture names")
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


def _images(work):
    """Run an image step with coded errors: sizes and budgets are cockpit-limit; a missing,
    unreadable or alpha image, or source_base_color without a GLB, is cockpit-source-invalid.
    """
    try:
        return work()
    except CockpitError:
        raise
    except ConversionError as error:
        text = str(error)
        limits = ("dimensions", "exceeds", "budget")
        code = "cockpit-limit" if any(word in text for word in limits) else "cockpit-source-invalid"
        raise CockpitError("cockpit images", code, text) from error
    except OSError as error:
        raise CockpitError("cockpit images", "cockpit-source-invalid", str(error)) from error


def material_images(materials, labels, base_dir, glb, budget):
    """Decode the assigned images of `labels` the way BWTEX1 stores them: label ->
    (width, height, RGB565 bytes, flipped top to bottom)."""
    records = _images(lambda: core._textures(materials, labels, Path(base_dir), glb, budget))
    images = {}
    for label, record in zip(labels, records):
        width, height, _identity = struct.unpack_from("<IIQ", record, 32)
        images[label] = (width, height, bytes(record[48:]))
    return images


# ---------------------------------------------------------------------------------------
# The whole cockpit: outputs, self-check, report and the atomic file publish
# ---------------------------------------------------------------------------------------


@dataclass
class CockpitOutputs:
    files: dict  # relative path -> bytes, the report included
    report: dict


def _json(value, compact=False):
    if compact:
        return json.dumps(value, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"
    return (json.dumps(value, indent=2, allow_nan=False) + "\n").encode("utf-8")


def file_names(model):
    return {
        "mesh": f"{model}-cockpit.bwmesh",
        "textures": f"{model}-cockpit.bwtex",
        "marks": f"{model}-cockpit-marks.json",
        "visual": "cockpit-visual.json",
        "report": "cockpit-report.json",
        "tree": f"mech_{model}_hud.flt.json",
        "materials": "materials.json",
        "overlays": "named-overlays.json",
    }


def build_cockpit(
    project,
    scene,
    base_scene,
    base_dir,
    *,
    glb=None,
    base_glb=None,
    materials=None,
    overlays=None,
    budget=None,
):
    """Every cockpit output as bytes, self-checked; no file is read or written here.

    `project` must already have passed core._project. `materials`/`overlays` are the parsed
    --materials-input/--overlays-input (generate and authored modes).
    """
    budget = budget if budget is not None else Budget()
    cockpit = project["cockpit"]
    model = project["model"]
    mode = cockpit["base"]["mode"]
    names = file_names(model)
    hd = hd_cockpit(project, scene, base_dir, glb=glb, budget=budget)
    check_hd(hd)
    texts, values = format_eye(hd.eye)
    files = {
        names["mesh"]: hd.mesh,
        names["textures"]: hd.textures,
        names["marks"]: _json(hd.marks),
    }
    visual = {"target": f"mech-model:{model}", "kind": "cockpit"}
    warnings = [
        "Set min_engine_version in pack.json to the first release that supports cockpit "
        "visuals (check_pack.py cockpit-min-engine-missing).",
    ]
    away = facing_away(hd, project)
    if away > 0.5:
        warnings.append(
            f"{round(away * 100)}% of the cockpit's static faces point away from the eye "
            "(by their winding). The native renderer culls back faces, so with HD off they "
            "would not draw from inside; check the faces' winding and normals."
        )
    native = None
    if mode == "stock":
        warnings.append(
            "Stock mode writes no native base. Add needs_gameplay: true to the visual entry "
            "for a complete new mech that borrows a stock cockpit; leave it out for a "
            "replacement pack. The damage cross-check relies on the stock cockpit's nine "
            "damage nodes."
        )
        low = [min(c[0][a] for v in hd.triangles.values() for c in v) for a in range(3)]
        high = [max(c[0][a] for v in hd.triangles.values() for c in v) for a in range(3)]
        inside = all(low[a] - 0.25 <= values[a] <= high[a] + 0.25 for a in range(3))
        if not inside:
            warnings.append("The stock eye is outside the HD cockpit's box grown by 0.25.")
        box = {"min": low, "max": high, "source": "hd", "eye_inside": inside}
    else:
        visual["needs_gameplay"] = True
        from . import cockpit_base

        native = cockpit_base.native_base(
            project,
            hd,
            base_dir,
            materials=materials,
            overlays=overlays,
            base_scene=base_scene,
            glb=glb,
            base_glb=base_glb,
            budget=budget,
        )
        tree_bytes = _json(native.tree, compact=True)
        require_cockpit(
            len(tree_bytes) <= 16 * 1024 * 1024,
            "cockpit.base",
            "cockpit-limit",
            "the base JSON exceeds the native 16 MiB text limit",
        )
        materials_bytes = _json(native.materials, compact=True)
        files[names["tree"]] = tree_bytes
        files[names["materials"]] = materials_bytes
        files[names["overlays"]] = _json(native.overlays)
        for image, data in native.images.items():
            files[f"images/{image}.zimg"] = data
        # The self-check reads the encoded files back, not the objects that made them.
        cockpit_base.check_base(
            json.loads(tree_bytes),
            json.loads(materials_bytes),
            native.images,
            hd.marks,
            model,
            core.cockpit_cage(project),
            native.first_material,
        )
        cockpit_base.eye_precheck(native.box, texts, values)
        low, high = native.box
        box = {"min": list(low), "max": list(high), "source": "native", "eye_inside": True}
    visual["files"] = {
        "mesh": f"visuals/{names['mesh']}",
        "textures": f"visuals/{names['textures']}",
        "marks": f"visuals/{names['marks']}",
    }
    files[names["visual"]] = _json(visual)
    report = {
        "version": 1,
        "model": model,
        "mode": mode,
        "eye": {
            "source": hd.source_eye,
            "torso": texts,
            "definition_line": definition_line(texts),
            "box": dict(box, margin=0.25),
        },
        "batches": [
            dict(batch, role=_role_name(core.cockpit_roles(cockpit).get(batch["source"])))
            for batch in hd.batches
        ],
        "warnings": warnings,
    }
    if mode == "stock":
        report["stock_fit"] = {"offset": hd.offset, "scale": hd.scale}
    else:
        report["eye"]["cage_line"] = f'"hud" ("cage" ("{core.cockpit_cage(project)}"))'
        report["native"] = {
            "nodes": len(native.tree["nodes"]),
            "models": len(native.tree["models"]),
            "triangles": native.triangles,
            "materials_appended": len(native.materials) - native.first_material,
            "images": sorted(native.images),
        }
    report["files"] = {
        name: {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
        for name, data in sorted(files.items())
    }
    files[names["report"]] = _json(report)
    return CockpitOutputs(files, report)


def facing_away(hd, project):
    """The share of the static (role-less) HD faces' area that faces away from the eye.

    Faces are judged by their winding, as the native renderer culls them. A cockpit is seen
    from inside, so most of its faces should face the eye; the tool cannot know intent and
    only warns.
    """
    roles = core.cockpit_roles(project["cockpit"])
    away = total = 0.0
    for label, corners in hd.triangles.items():
        if roles.get(label) is not None:
            continue
        for start in range(0, len(corners), 3):
            a, b, c = (corners[start + k][0] for k in range(3))
            ab = [b[i] - a[i] for i in range(3)]
            ac = [c[i] - a[i] for i in range(3)]
            cross = [
                ab[1] * ac[2] - ab[2] * ac[1],
                ab[2] * ac[0] - ab[0] * ac[2],
                ab[0] * ac[1] - ab[1] * ac[0],
            ]
            area = math.sqrt(sum(v * v for v in cross)) / 2
            toward_eye = [hd.eye[i] - (a[i] + b[i] + c[i]) / 3 for i in range(3)]
            total += area
            if sum(cross[i] * toward_eye[i] for i in range(3)) < 0:
                away += area
    return away / total if total > 0 else 0.0


def _role_name(role):
    if role is None:
        return "static"
    if role == "glass":
        return "glass"
    return f"{role[0]} {role[1]}"


def _read_input(path, flag):
    try:
        return read_json(Path(path), 16 * 1024 * 1024)
    except (ConversionError, OSError, ValueError, RecursionError) as error:
        raise CockpitError(flag, "cockpit-base-invalid", str(error)) from error


def convert_cockpit(
    project_path, output, *, blender=None, materials_input=None, overlays_input=None
):
    """Convert a project's cockpit into a fresh output directory, all files or none.

    Relative paths resolve against the project; no game or profile root is inferred.
    """
    project_path, output = Path(project_path).resolve(), Path(output).resolve()
    try:
        project = read_json(project_path)
        core._project(project)
    except CockpitError:
        raise
    except (
        ValueError,
        KeyError,
        IndexError,
        TypeError,
        AttributeError,
        OverflowError,
        RecursionError,
    ) as error:
        raise ConversionError(f"project {project_path.name}: {error}") from error
    require_cockpit(
        "cockpit" in project,
        project_path.name,
        "cockpit-section-missing",
        "add a cockpit section to convert a cockpit",
    )
    cockpit = project["cockpit"]
    base = cockpit["base"]
    mode = base["mode"]
    base_inputs = materials_input is not None or overlays_input is not None
    require_cockpit(
        mode != "stock" or not base_inputs,
        "cockpit.base",
        "cockpit-base-invalid",
        "stock mode writes no native base; leave out --materials-input and --overlays-input",
    )
    require_cockpit(
        mode == "stock" or materials_input is not None,
        "--materials-input",
        "cockpit-base-invalid",
        "the final distance materials.json from build_mech_base.py is required",
    )
    require_cockpit(
        not output.exists(), output, "cockpit-output-exists", "choose a fresh directory"
    )
    folder = project_path.parent
    inputs = [project_path, folder / cockpit["source"]]
    if mode == "authored":
        inputs.append(folder / base.get("source", cockpit["source"]))
    inputs += [folder / m["image"] for m in cockpit["materials"].values() if "image" in m]
    inputs += [Path(p) for p in (materials_input, overlays_input) if p is not None]
    require_cockpit(
        all(output != p.resolve() and output not in p.resolve().parents for p in inputs),
        output,
        "cockpit-output-exists",
        "the output folder contains an input",
    )
    materials = _read_input(materials_input, "--materials-input") if materials_input else None
    overlays = _read_input(overlays_input, "--overlays-input") if overlays_input else None
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mech-cockpit-", dir=output.parent) as temporary:
        temporary = Path(temporary)
        budget = Budget()
        scene, glb = load_scene(
            project_path, cockpit["source"], cockpit, "cockpit", blender, temporary, budget
        )
        base_scene = base_glb = None
        if mode == "authored":
            base_scene, base_glb = load_scene(
                project_path,
                base.get("source", cockpit["source"]),
                base,
                "cockpit-base",
                blender,
                temporary,
                budget,
            )
        try:
            outputs = build_cockpit(
                project,
                scene,
                base_scene,
                folder,
                glb=glb,
                base_glb=base_glb,
                materials=materials,
                overlays=overlays,
                budget=budget,
            )
        except CockpitError:
            raise
        except (
            OSError,
            ValueError,
            KeyError,
            IndexError,
            TypeError,
            OverflowError,
            struct.error,
        ) as error:
            raise ConversionError(f"cockpit: {error}") from error
        staging = temporary / "payload"
        for name, data in outputs.files.items():
            path = staging / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        require_cockpit(
            not output.exists(),
            output,
            "cockpit-output-exists",
            "output appeared during conversion",
        )
        staging.rename(output)
    return outputs.report


__all__ = [
    "ConversionError",
    "CockpitOutputs",
    "build_cockpit",
    "convert_cockpit",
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
