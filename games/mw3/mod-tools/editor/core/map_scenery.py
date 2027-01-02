"""In-memory GameZ object placement and terrain height editing for map packs.

Operates strictly on parsed GameZ `nodes` and `models` documents without
reading settings, touching the game install, or importing `map_pack`.

All public mutations are all-or-nothing: every input, template, partition cell,
transform, and shared-model constraint is validated before any field in the
caller's documents is changed, so a raised `SceneryError` leaves `nodes` and
`models` untouched without deep-copying large scene documents.
"""

from __future__ import annotations

import copy
import math
import re
from collections.abc import Iterable, Mapping
from dataclasses import dataclass
from typing import Any

TERRAIN_MATCH_TOLERANCE = 0.1
TERRAIN_MATCH_EPSILON = 1e-9
# Exact binary float larger than the match tolerance, so any matching vertex
# lies within the 3x3 neighborhood of the request's grid bucket.
TERRAIN_HASH_CELL_SIZE = 0.25
HEIGHT_CHANGE_EPSILON = 1e-4
TRANSFORM_EPSILON = 1e-6
# How far, in metres, a corner may lie off its polygon's plane before the polygon counts as bent.
# The engine's own model builder uses this tolerance in play (model_add_polygon, gmod_const.cpp).
FLAT_POLYGON_TOLERANCE = 0.002
# A terrain point this close to a neighbour's edge lies on it: the stock maps' own seams are up to
# 0.3 m off. Nearer than SEAM_END_CLEARANCE to an end, it is that end, not a point between: an edit
# at the end moves it too, because requests match points within the same distance.
SEAM_DISTANCE = 0.3
SEAM_END_CLEARANCE = TERRAIN_MATCH_TOLERANCE
SEAM_GRID_CELL_SIZE = 16.0
TERRAIN_TOO_NARROW = (
    "terrain: the ground is too narrow here to split around these edits. "
    "Undo one of them, or move the points beside it by the same amount."
)

# The zones whose objects can be copied to the surface: 1 is the open ground, and -1 is drawn
# and hit in every zone, as c1's repair stations are. Any other zone is a room or a tunnel, and
# its objects are left out while the camera is on the surface.
# Evidence: zone_visible in the runtime's gmod_cull.cpp, where -1 is the byte 0xff.
SURFACE_ZONES = (1, -1)

# The kinds of parts a copy may have. A Lod is the distance its parts are drawn at, as in c1's
# crates, and holds no node numbers.
COPIED_PARTS = {"Object3d", "Lod"}

# Ours (#1363): resolve a surface template from each named family in the owner's cache.
# Whole objects only: comcntr and tripod guns leave their separate bodies behind.
OBJECT_TEMPLATES: dict[str, dict[str, str]] = {
    "c1": {
        "turret_srm": "tur_srm", "turret_streak": "tur_stk",
        "bunker": "rbunk", "city_building": "citybuild", "crate": "crate",
        "barrels": "brlstk", "repair_station": "mfb_station", "factory": "mechfact",
    },
    "c2": {
        "boat": "boat", "cabin": "cabin", "crate": "crate", "farm": "xfarm",
        "turret_lbx": "tur_lbx", "turret_small_laser": "tur_smalas", "turret_srm": "tur_srm",
    },
    "c3": {
        "turret_ams": "tur_ams", "turret_laser": "tur_las",
        "turret_srm": "tur_srm", "turret_ultra": "tur_ult",
    },
    "c4": {
        "hangar": "hangr", "turret_ams": "tur_ams", "turret_lrm": "tur_lrm",
        "turret_ppc": "tur_ppc", "turret_srm": "tur_srm", "turret_ultra": "tur_ult",
    },
    "c4b": {"crate": "crate", "turret_ultra": "tur_ult"},
}
OBJECT_LIMIT = 200
ADDED_NODE_LIMIT = 4000
DESTRUCTION_ACTIVATIONS = {"WeaponHit", "CollideHit", "WeaponOrCollideHit"}


class SceneryError(Exception):
    """A '<context>: <message>' refusal for object or terrain scenery edits.

    For a terrain refusal, `request_keys` names the requests that caused it.
    """

    def __init__(self, message: str, request_keys: Iterable[str] = ()) -> None:
        super().__init__(message)
        self.request_keys = tuple(request_keys)


@dataclass
class TerrainEditResult:
    """Outcome of applying height modifications to terrain models."""

    changed_vertices: int
    unmatched: list[str]
    malformed: list[str]


@dataclass(frozen=True)
class _NodeTransform:
    tx: float
    ty: float
    tz: float
    rx: float
    ry: float
    rz: float
    sx: float
    sy: float
    sz: float
    is_translation_only: bool


class _WorldGrid:
    """Partition grid derived from the GameZ World node's area and partitions."""

    def __init__(self, nodes: list[Any], context: str) -> None:
        if not isinstance(nodes, list) or not nodes or not isinstance(nodes[0], dict):
            raise SceneryError(f"{context}: GameZ document has no World node at index 0.")
        data = nodes[0].get("data")
        world = data.get("World") if isinstance(data, dict) else None
        if not isinstance(world, dict):
            raise SceneryError(f"{context}: node 0 is not a GameZ World node.")

        area = world.get("area")
        partitions = world.get("partitions")
        if not isinstance(area, dict) or not isinstance(partitions, list) or not partitions:
            raise SceneryError(f"{context}: World node has no valid area or partition grid.")

        left = _as_finite_float(area.get("left"))
        right = _as_finite_float(area.get("right"))
        top = _as_finite_float(area.get("top"))
        bottom = _as_finite_float(area.get("bottom"))
        if left is None or right is None or top is None or bottom is None:
            raise SceneryError(f"{context}: World area bounds must be finite numbers.")

        min_x = min(left, right)
        max_x = max(left, right)
        min_z = min(top, bottom)
        max_z = max(top, bottom)
        if max_x <= min_x or max_z <= min_z:
            raise SceneryError(f"{context}: World area has zero or inverted size.")

        first_row = partitions[0]
        if not isinstance(first_row, list) or not first_row:
            raise SceneryError(f"{context}: World partition rows must be non-empty lists.")
        columns = len(first_row)
        rows = len(partitions)

        for row_index, row in enumerate(partitions):
            if not isinstance(row, list) or len(row) != columns:
                raise SceneryError(
                    f"{context}: World partition row {row_index} does not match column count."
                )
            for col_index, cell in enumerate(row):
                if not _cell_is_valid(cell):
                    raise SceneryError(
                        f"{context}: World partition cell ({col_index}, {row_index}) is malformed."
                    )

        # In GameZ partitions, columns increase with x from left to right and rows
        # increase with decreasing z from high z down to low z.
        first_min_x = float(partitions[0][0]["min"]["x"])
        last_max_x = float(partitions[0][-1]["max"]["x"])
        first_max_z = float(partitions[0][0]["max"]["z"])
        last_min_z = float(partitions[-1][0]["min"]["z"])
        tolerance = 1e-3
        if (
            abs(first_min_x - min_x) > tolerance
            or abs(last_max_x - max_x) > tolerance
            or abs(first_max_z - max_z) > tolerance
            or abs(last_min_z - min_z) > tolerance
        ):
            raise SceneryError(
                f"{context}: World partition bounds do not match the World area."
            )

        self.partitions: list[list[dict[str, Any]]] = partitions
        self.rows = rows
        self.columns = columns
        self.min_x = min_x
        self.max_x = max_x
        self.min_z = min_z
        self.max_z = max_z
        self.cell_width = (max_x - min_x) / columns
        self.cell_depth = (max_z - min_z) / rows

    def cell_for_position(self, x: float, z: float, label: str) -> tuple[int, int]:
        """Return (row, column) for (x, z), refusing positions outside the grid."""
        if x < self.min_x or x > self.max_x or z < self.min_z or z > self.max_z:
            raise SceneryError(
                f"object: {label}: position ({x}, {z}) is outside the world area."
            )

        # Match the engine's WorldPartition flooring rule: x measured right from the
        # left edge, z measured downward from the high-z edge. Positions on the
        # outermost right or bottom edge belong to the last cell.
        column = math.floor((x - self.min_x) / self.cell_width)
        if column == self.columns:
            column = self.columns - 1
        row = math.floor((self.max_z - z) / self.cell_depth)
        if row == self.rows:
            row = self.rows - 1

        if not (0 <= row < self.rows and 0 <= column < self.columns):
            raise SceneryError(
                f"object: {label}: position ({x}, {z}) resolved outside partition bounds."
            )

        cell = self.partitions[row][column]
        cell_min_x = float(cell["min"]["x"])
        cell_max_x = float(cell["max"]["x"])
        cell_min_z = float(cell["min"]["z"])
        cell_max_z = float(cell["max"]["z"])
        if not (cell_min_x <= x <= cell_max_x and cell_min_z <= z <= cell_max_z):
            raise SceneryError(
                f"object: {label}: chosen partition cell ({column}, {row}) does not contain "
                f"position ({x}, {z})."
            )
        return row, column


def _as_finite_float(value: Any) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    if not math.isfinite(number):
        return None
    return number


def _parse_numeric_value(value: Any) -> float | None:
    """Parse a finite numeric value from int, float, or numeric string; reject bool."""
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, float)):
        number = float(value)
        return number if math.isfinite(number) else None
    if isinstance(value, str):
        stripped = value.strip()
        if not stripped:
            return None
        try:
            number = float(stripped)
        except ValueError:
            return None
        return number if math.isfinite(number) else None
    return None


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _vec3_values(mapping: Any) -> tuple[float, float, float] | None:
    if not isinstance(mapping, dict):
        return None
    x = _as_finite_float(mapping.get("x"))
    y = _as_finite_float(mapping.get("y"))
    z = _as_finite_float(mapping.get("z"))
    if x is None or y is None or z is None:
        return None
    return x, y, z


def _cell_is_valid(cell: Any) -> bool:
    if not isinstance(cell, dict):
        return False
    if _vec3_values(cell.get("min")) is None or _vec3_values(cell.get("max")) is None:
        return False
    return isinstance(cell.get("node_indices"), list)


def _box_corners(box: Any) -> tuple[tuple[float, float, float], tuple[float, float, float]] | None:
    if not isinstance(box, dict):
        return None
    corner_a = _vec3_values(box.get("a"))
    corner_b = _vec3_values(box.get("b"))
    if corner_a is None or corner_b is None:
        return None
    return corner_a, corner_b


def _box_is_used(box: Any) -> bool:
    """An all-zero {0,0,0}-{0,0,0} box means unused in GameZ."""
    corners = _box_corners(box)
    if corners is None:
        return False
    corner_a, corner_b = corners
    return any(coord != 0.0 for coord in (*corner_a, *corner_b))


def _asset_label(asset: Any) -> str:
    name = getattr(asset, "name", "")
    if isinstance(name, str) and name.strip():
        return name.strip()
    asset_id = getattr(asset, "asset_id", "")
    if isinstance(asset_id, str) and asset_id.strip():
        return asset_id.strip()
    return "<unnamed>"


def _widen_cell_bounds(cell: dict[str, Any], min_y: float, max_y: float) -> None:
    """Widen a partition cell's y bounds and any optional bounding sphere."""
    cell_min = cell["min"]
    cell_max = cell["max"]
    new_min_y = min(float(cell_min["y"]), min_y)
    new_max_y = max(float(cell_max["y"]), max_y)
    cell_min["y"] = new_min_y
    cell_max["y"] = new_max_y

    min_x = float(cell_min["x"])
    max_x = float(cell_max["x"])
    min_z = float(cell_min["z"])
    max_z = float(cell_max["z"])

    center_x = 0.5 * (min_x + max_x)
    center_y = 0.5 * (new_min_y + new_max_y)
    center_z = 0.5 * (min_z + max_z)
    half_diag = 0.5 * math.sqrt(
        (max_x - min_x) ** 2 + (new_max_y - new_min_y) ** 2 + (max_z - min_z) ** 2
    )

    if (
        isinstance(cell.get("bbox_mid"), dict)
        and _as_finite_float(cell.get("bbox_diag")) is not None
    ):
        cell["bbox_mid"] = {"x": center_x, "y": center_y, "z": center_z}
        cell["bbox_diag"] = max(float(cell["bbox_diag"]), half_diag)

    corners = (
        (min_x, new_min_y, min_z),
        (min_x, new_min_y, max_z),
        (min_x, new_max_y, min_z),
        (min_x, new_max_y, max_z),
        (max_x, new_min_y, min_z),
        (max_x, new_min_y, max_z),
        (max_x, new_max_y, min_z),
        (max_x, new_max_y, max_z),
    )

    for sphere_key in ("bounding_sphere", "sphere"):
        sphere = cell.get(sphere_key)
        if not isinstance(sphere, dict):
            continue
        radius = _as_finite_float(sphere.get("radius"))
        if radius is None:
            continue
        center = (
            _vec3_values(sphere.get("center"))
            or _vec3_values(sphere.get("mid"))
            or _vec3_values(sphere)
        )
        if center is None:
            continue
        sx, sy, sz = center
        max_distance = max(
            math.sqrt((cx - sx) ** 2 + (cy - sy) ** 2 + (cz - sz) ** 2)
            for cx, cy, cz in corners
        )
        sphere["radius"] = max(radius, max_distance)


def _node_world_y_range(node: dict[str, Any], y: float, scale_y: float) -> tuple[float, float]:
    """Compute world y range for a node placed at height y with scale_y.

    Because placed objects only rotate around the vertical Y axis, rotation does
    not change vertical extents; only local boxes (node, model and child boxes
    when used) scaled by scale_y and shifted by y contribute.
    """
    world_min_y = y
    world_max_y = y
    for box_key in ("node_bbox", "model_bbox", "child_bbox"):
        box = node.get(box_key)
        if not _box_is_used(box):
            continue
        corner_a, corner_b = _box_corners(box)  # type: ignore[misc]
        low_y = y + corner_a[1] * scale_y
        high_y = y + corner_b[1] * scale_y
        world_min_y = min(world_min_y, low_y, high_y)
        world_max_y = max(world_max_y, low_y, high_y)
    return world_min_y, world_max_y


# Ours (#1363): names must avoid records and definitions as well as visible scenery.
def document_names(document: Any) -> set[str]:
    names: set[str] = set()
    pending = [document]
    while pending:
        value = pending.pop()
        if isinstance(value, str):
            names.add(value)
        elif isinstance(value, Mapping):
            names.update(str(key) for key in value)
            pending.extend(value.values())
        elif isinstance(value, (list, tuple)):
            pending.extend(value)
    return names


def _new_name(original: str, names: set[str], limit: int = 19) -> str:
    suffix = ".flt" if original.endswith(".flt") else ""
    bare = original[:-4] if suffix else original
    stem = re.sub(r"[0-9]+$", "", bare)
    if not stem or not re.fullmatch(r"[A-Za-z0-9_-]+", stem):
        raise SceneryError(f"object: unsafe template name {original!r}.")
    pattern = re.compile(re.escape(stem) + r"([0-9]+)(?:\.flt)?$", re.IGNORECASE)
    highest = 0
    for name in names:
        match = pattern.fullmatch(name)
        if match:
            highest = max(highest, int(match[1]))
    candidate = f"{stem}{highest + 1:02d}{suffix}"
    if len(candidate) > limit:
        raise SceneryError(f"object: no name of at most {limit} characters for {original!r}.")
    names.add(candidate)
    return candidate


def _free_chain_tail(nodes: list[dict], metadata: Mapping[str, Any]) -> int | None:
    """Find the free link into the implicit slots after the serialized node list."""
    capacity = metadata.get("node_array_size")
    current = metadata.get("node_last_free")
    if not _is_int(capacity) or capacity < len(nodes) or not _is_int(current):
        raise SceneryError("object: GameZ has invalid node capacity or free-chain head.")
    visited: set[int] = set()
    tail = None
    while current != len(nodes):
        if current in visited or not 0 <= current < len(nodes):
            raise SceneryError("object: GameZ free chain does not end at the node list length.")
        node = nodes[current]
        if node.get("data") != "Empty":
            raise SceneryError("object: GameZ free chain visits a live node.")
        parents = node.get("parent_indices")
        if not isinstance(parents, list) or len(parents) != 1 or not _is_int(parents[0]):
            raise SceneryError("object: GameZ Empty node has an invalid free link.")
        visited.add(current)
        tail = current
        current = parents[0]
    empties = {index for index, node in enumerate(nodes) if node.get("data") == "Empty"}
    if visited != empties:
        raise SceneryError("object: GameZ free chain leaves out an Empty node.")
    return tail


def _template_index(nodes: list[dict], family: str, kind: str,
                    definitions: list[dict]) -> int:
    pattern = re.compile(re.escape(family) + r"[0-9]*$")
    candidates = []
    for index, node in enumerate(nodes):
        name = node.get("name", "")
        if not isinstance(name, str) or not pattern.fullmatch(name):
            continue
        if node.get("parent_indices") != [0] or node.get("zone_id") not in SURFACE_ZONES:
            continue
        transform = _extract_node_transform(node)
        data = node.get("data")
        object_data = data.get("Object3d", {}) if isinstance(data, dict) else {}
        raw_transform = object_data.get("transform")
        if (transform is None or not isinstance(raw_transform, dict)
                or "RotateTranslateScale" not in raw_transform):
            continue
        if not isinstance(node.get("flags", {}), dict):
            raise SceneryError(f"object: {name}: template has invalid flags.")
        destructible = any(
            definition.get("name") == name
            and definition.get("activation") in DESTRUCTION_ACTIVATIONS
            for definition in definitions
        )
        # These five types already had verified placement support before copies were added.
        previous_type = kind in {
            "turret_srm", "bunker", "city_building", "repair_station", "factory"
        }
        if kind.startswith("turret_") or destructible or previous_type:
            candidates.append(index)
    if not candidates:
        raise SceneryError(f"object: no surface template for {kind!r} ({family}) in GameZ.")
    return min(candidates, key=lambda index: nodes[index]["name"])


def _subtree_indices(nodes: list[dict], root: int, label: str) -> list[int]:
    indices = []
    visited: set[int] = set()
    pending = [root]
    while pending:
        index = pending.pop()
        if not _is_int(index) or not 0 < index < len(nodes) or index in visited:
            raise SceneryError(f"object: {label}: template has invalid or repeated child links.")
        node = nodes[index]
        data = node.get("data")
        if data == "Empty":
            raise SceneryError(f"object: {label}: template links to a free node.")
        if not isinstance(data, dict) or not COPIED_PARTS.intersection(data):
            # A light, sound or camera holds node numbers of its own, which a copy would share.
            raise SceneryError(f"object: {label}: template has a part that can't be copied.")
        children = node.get("child_indices")
        parents = node.get("parent_indices")
        if not isinstance(children, list) or not isinstance(parents, list):
            raise SceneryError(f"object: {label}: template has invalid parent or child links.")
        if not all(_is_int(parent) for parent in parents):
            raise SceneryError(f"object: {label}: template has invalid parent indices.")
        visited.add(index)
        indices.append(index)
        pending.extend(reversed(children))
    for index in indices:
        parents = nodes[index]["parent_indices"]
        if index == root:
            continue
        if not parents or any(parent not in visited for parent in parents):
            raise SceneryError(f"object: {label}: template has a parent outside its subtree.")
        for parent in parents:
            if index not in nodes[parent]["child_indices"]:
                raise SceneryError(f"object: {label}: template parent and child links disagree.")
    for index in indices:
        for child in nodes[index]["child_indices"]:
            if index not in nodes[child]["parent_indices"]:
                raise SceneryError(f"object: {label}: template parent and child links disagree.")
    return indices


def animation_key(definition: Mapping[str, Any]) -> str:
    """Match the native per-definition filename, omitting any .flt suffix."""
    name, animation, root = (
        str(definition[field]).removesuffix(".flt")
        for field in ("name", "anim_name", "anim_root_name")
    )
    return f"{name}-{animation}" + (f"-{root}" if name != root else "")


def _count_model_uses(
    nodes: list[dict[str, Any]], models: list[dict[str, Any]] | None
) -> dict[int, int]:
    """How often the nodes use each model.

    The game frees a model when its `parent_count` reaches 0, so copies that aren't counted
    would take the model away from the objects that still show it.
    """
    uses: dict[int, int] = {}
    for node in nodes:
        model_index = node.get("model_index")
        if not _is_int(model_index) or model_index < 0:
            continue  # The node has no model.
        if models is None or model_index >= len(models):
            raise SceneryError(f"object: {node.get('name')}: its model isn't in GameZ.")
        if not _is_int(models[model_index].get("parent_count")):
            raise SceneryError(f"object: {node.get('name')}: its model has no use count.")
        uses[model_index] = uses.get(model_index, 0) + 1
    return uses


def place_objects(
    nodes: list[dict[str, Any]],
    assets: Iterable[Any],
    base: str,
    *,
    metadata: dict[str, Any] | None = None,
    models: list[dict[str, Any]] | None = None,
    definitions: Iterable[dict[str, Any]] = (),
    reserved_names: Iterable[str] = (),
) -> list[dict[str, Any]]:
    """Append independent template trees; leave all base object transforms untouched.

    Validate copies, links, names and limits before publishing any mutations. Returned
    records include the copied definitions for the builder's map-specific anim folder.
    """
    definitions = list(definitions)
    names = document_names(nodes) | document_names(definitions) | set(reserved_names)
    subtrees: dict[str, list[int]] = {}  # The template of each type already placed, root first.
    templates = OBJECT_TEMPLATES.get(base, {})
    additions: list[dict] = []
    records: list[dict] = []
    links: list[tuple[int, int, bool, bool, float, float]] = []
    grid = None
    tail = None
    for asset in assets:
        kind = getattr(asset, "asset_type", "")
        if isinstance(kind, str) and kind.startswith("trig_"):
            continue
        label = _asset_label(asset)
        if not isinstance(kind, str) or kind not in templates:
            raise SceneryError(f"object: {label}: unsupported object type {kind!r} for base {base!r}.")
        if len(records) >= OBJECT_LIMIT:
            raise SceneryError(f"object: {label}: a map has room for {OBJECT_LIMIT} objects.")
        coordinates = [_as_finite_float(getattr(asset, axis, None)) for axis in ("x", "y", "z")]
        yaw = _as_finite_float(getattr(asset, "yaw_deg", 0.0))
        if any(value is None for value in coordinates) or yaw is None:
            raise SceneryError(f"object: {label}: position and yaw must be finite numbers.")
        x, y, z = coordinates
        if grid is None:
            grid = _WorldGrid(nodes, "object")
            if metadata is None:
                raise SceneryError("object: GameZ metadata is required to preserve its free chain.")
            tail = _free_chain_tail(nodes, metadata)
        row, column = grid.cell_for_position(x, z, label)
        if kind not in subtrees:
            template = _template_index(nodes, templates[kind], kind, definitions)
            subtrees[kind] = _subtree_indices(nodes, template, label)
        indices = subtrees[kind]
        root = indices[0]
        if len(additions) + len(indices) > ADDED_NODE_LIMIT:
            raise SceneryError(f"object: {label}: a map has room for {ADDED_NODE_LIMIT} added nodes.")
        # One place must stay free: the chain of free nodes has to end at a real one.
        if len(nodes) + len(additions) + len(indices) >= metadata["node_array_size"]:
            raise SceneryError(f"object: {label}: added nodes exceed GameZ node capacity.")
        remapped = {index: len(nodes) + len(additions) + offset
                    for offset, index in enumerate(indices)}
        # Only the root gets a name of its own, as in the base worlds. The game finds the parts
        # (`healthy`, `destroyed`, `gun`) by their usual names inside the object.
        template_name = nodes[root]["name"]
        root_name = _new_name(template_name, names)
        copied_definitions = []
        for definition in definitions:
            # An OnCall definition is shared: a turret's is started for whichever turret is hit.
            if (definition.get("name") != template_name
                    or definition.get("activation") not in DESTRUCTION_ACTIVATIONS):
                continue
            copied = copy.deepcopy(definition)
            copied["name"] = root_name
            if copied.get("anim_root_name") == template_name:
                copied["anim_root_name"] = root_name  # Else it would start at the base's object.
            animation_name = definition.get("anim_name")
            if not isinstance(animation_name, str):
                raise SceneryError(
                    f"object: {label}: a destruction animation of {template_name} has no name."
                )
            copied["anim_name"] = _new_name(animation_name, names, 31)
            copied_definitions.append(copied)
        # A destruction animation switches the wreck off when the mission starts. The repair
        # station has none of its own, and its copy would show the wreck inside the station.
        has_loose_wreck = not copied_definitions and not kind.startswith("turret_")
        for index in indices:
            node = copy.deepcopy(nodes[index])
            if index == root:
                node["name"] = root_name
            elif has_loose_wreck and node.get("name") == "destroyed":
                node.setdefault("flags", {})["active"] = False
            node["child_indices"] = [remapped[child] for child in node["child_indices"]]
            node["parent_indices"] = (
                [0] if index == root else [remapped[parent] for parent in node["parent_indices"]]
            )
            additions.append(node)
        copied_root = additions[remapped[root] - len(nodes)]
        transform = copied_root["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        transform["translate"] = {"x": x, "y": y, "z": z}
        transform["rotate"] = {"x": 0.0, "y": math.radians(yaw), "z": 0.0}
        # The template's own matrix, where the file has one, would win over the new place.
        transform["original"] = None
        copied_root.setdefault("flags", {})["active"] = True
        in_cell = any(root in cell["node_indices"] for cells in grid.partitions for cell in cells)
        in_children = root in nodes[0]["child_indices"]
        if not in_cell and not in_children:
            raise SceneryError(f"object: {label}: template is not linked to the World.")
        partition = copied_root.get("area_partition")
        if partition is not None:
            if (not isinstance(partition, dict) or not _is_int(partition.get("x"))
                    or not _is_int(partition.get("z"))
                    or not 0 <= partition["x"] < grid.columns
                    or not 0 <= partition["z"] < grid.rows):
                raise SceneryError(f"object: {label}: template has an invalid area_partition.")
            copied_root["area_partition"] = {"x": column, "z": row}
        scale = transform.get("scale") or {"x": 1.0, "y": 1.0, "z": 1.0}
        minimum_y, maximum_y = _node_world_y_range(copied_root, y, scale["y"])
        links.append((row, column, in_cell, in_children, minimum_y, maximum_y))
        # The game finds an object's parts by their usual names inside the copy, so a
        # destruction goal needs a "healthy" part to watch; the names survive the copy.
        has_healthy_subnode = any(nodes[index].get("name") == "healthy" for index in indices)
        records.append({
            "asset_id": str(getattr(asset, "asset_id", "")), "asset_type": kind,
            "node_index": remapped[root], "name": copied_root["name"],
            "cell": {"x": column, "z": row}, "definitions": copied_definitions,
            "has_healthy_subnode": has_healthy_subnode,
        })
    if not additions:
        return []
    added_model_uses = _count_model_uses(additions, models)
    # The allocator follows Empty.parent_indices, never the live-node links.
    new_length = len(nodes) + len(additions)
    if tail is None:
        metadata["node_last_free"] = new_length
    else:
        nodes[tail]["parent_indices"] = [new_length]
    nodes.extend(additions)
    for model_index, uses in added_model_uses.items():
        models[model_index]["parent_count"] += uses
    for record, (row, column, in_cell, in_children, minimum_y, maximum_y) in zip(records, links):
        if in_children:
            nodes[0]["child_indices"].append(record["node_index"])
        if in_cell:
            cell = grid.partitions[row][column]
            cell["node_indices"].append(record["node_index"])
            _widen_cell_bounds(cell, minimum_y, maximum_y)
    return records

def _extract_node_transform(node: dict[str, Any]) -> _NodeTransform | None:
    """Return translation/rotation/scale for a terrain node, or None if malformed."""
    data = node.get("data")
    if not isinstance(data, dict):
        return _NodeTransform(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, True)
    obj3d = data.get("Object3d")
    if not isinstance(obj3d, dict):
        return _NodeTransform(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, True)
    transform = obj3d.get("transform")
    if transform is None or transform == "Initial":
        return _NodeTransform(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, True)
    if not isinstance(transform, dict) or "RotateTranslateScale" not in transform:
        return None
    rts = transform["RotateTranslateScale"]
    if not isinstance(rts, dict):
        return None

    translate = rts.get("translate")
    rotate = rts.get("rotate")
    scale = rts.get("scale")

    t_vec = (0.0, 0.0, 0.0) if translate is None else _vec3_values(translate)
    r_vec = (0.0, 0.0, 0.0) if rotate is None else _vec3_values(rotate)
    s_vec = (1.0, 1.0, 1.0) if scale is None else _vec3_values(scale)
    if t_vec is None or r_vec is None or s_vec is None:
        return None

    zero_rotation = all(abs(angle) <= TRANSFORM_EPSILON for angle in r_vec)
    unit_scale = all(abs(factor - 1.0) <= TRANSFORM_EPSILON for factor in s_vec)
    return _NodeTransform(
        tx=t_vec[0],
        ty=t_vec[1],
        tz=t_vec[2],
        rx=r_vec[0],
        ry=r_vec[1],
        rz=r_vec[2],
        sx=s_vec[0],
        sy=s_vec[1],
        sz=s_vec[2],
        is_translation_only=zero_rotation and unit_scale,
    )


def _rotated_xz_candidates(
    vx: float,
    vy: float,
    vz: float,
    transform: _NodeTransform,
) -> list[tuple[float, float]]:
    """Candidate world (x, z) positions for a rotated or scaled terrain vertex.

    A hit on a rotated or non-unit-scaled terrain node is always refused rather
    than guessed, so indexing both scaled-unrotated and Euler-rotated positions
    catches requests targeting such a node under either handedness.
    """
    sx = vx * transform.sx
    sy = vy * transform.sy
    sz = vz * transform.sz
    candidates: list[tuple[float, float]] = [(sx + transform.tx, sz + transform.tz)]

    for sign in (1.0, -1.0):
        rx = transform.rx * sign
        ry = transform.ry * sign
        rz = transform.rz * sign
        # Apply Rx, then Ry, then Rz.
        cos_x, sin_x = math.cos(rx), math.sin(rx)
        y1 = sy * cos_x - sz * sin_x
        z1 = sy * sin_x + sz * cos_x
        x1 = sx

        cos_y, sin_y = math.cos(ry), math.sin(ry)
        x2 = x1 * cos_y + z1 * sin_y
        z2 = -x1 * sin_y + z1 * cos_y
        y2 = y1

        cos_z, sin_z = math.cos(rz), math.sin(rz)
        x3 = x2 * cos_z - y2 * sin_z
        z3 = z2

        point = (x3 + transform.tx, z3 + transform.tz)
        if point not in candidates:
            candidates.append(point)
    return candidates


def _parse_height_request(key: Any, value: Any) -> tuple[float, float, float] | None:
    if not isinstance(key, str):
        return None
    parts = key.split(",")
    if len(parts) != 2:
        return None
    req_x = _parse_numeric_value(parts[0])
    req_z = _parse_numeric_value(parts[1])
    req_y = _parse_numeric_value(value)
    if req_x is None or req_z is None or req_y is None:
        return None
    return req_x, req_z, req_y


def _optional_world_partitions(nodes: list[Any]) -> list[list[dict[str, Any]]] | None:
    """Return the World partition grid if present, or None for minimal fixtures."""
    if not nodes or not isinstance(nodes[0], dict):
        return None
    data = nodes[0].get("data")
    world = data.get("World") if isinstance(data, dict) else None
    if not isinstance(world, dict):
        return None
    partitions = world.get("partitions")
    if not isinstance(partitions, list) or not partitions:
        return None
    return partitions


def _widen_local_bbox_y(bbox: Any, min_y: float, max_y: float) -> None:
    """Widen a GameZ local 'a'/'b' bounding box on y only, never narrowing it."""
    if not isinstance(bbox, dict):
        return
    corner_a = bbox.get("a")
    corner_b = bbox.get("b")
    if not isinstance(corner_a, dict) or not isinstance(corner_b, dict):
        return
    old_min_y = _as_finite_float(corner_a.get("y"))
    old_max_y = _as_finite_float(corner_b.get("y"))
    if old_min_y is None or old_max_y is None:
        return
    corner_a["y"] = min(old_min_y, min_y)
    corner_b["y"] = max(old_max_y, max_y)


def _polygon_normal(points: list[tuple[float, float, float]]) -> tuple[float, float, float]:
    """Newell's normal: uses every corner, and is twice the polygon's area long."""
    normal = [0.0, 0.0, 0.0]
    for index, point in enumerate(points):
        following = points[(index + 1) % len(points)]
        for axis in range(3):
            left, right = (axis + 1) % 3, (axis + 2) % 3
            normal[axis] += (point[left] - following[left]) * (point[right] + following[right])
    return tuple(normal)


def _polygon_is_bent(
    points: list[tuple[float, float, float]], tolerance: float = FLAT_POLYGON_TOLERANCE
) -> bool:
    """Whether the corners no longer lie in one plane.

    The engine hides or draws a whole polygon by its last three corners (draw_polygon,
    gmod_draw.cpp), so a bent polygon can vanish while part of it faces the camera.
    """
    normal = _polygon_normal(points)
    length = math.sqrt(sum(component * component for component in normal))
    if length <= 1e-12:
        return True
    center = [sum(point[axis] for point in points) / len(points) for axis in range(3)]
    return any(
        abs(sum((point[axis] - center[axis]) * normal[axis] for axis in range(3)))
        > tolerance * length
        for point in points
    )


def _terrain_ears(
    points: list[tuple[float, float, float]],
    original_normal: tuple[float, float, float],
    request_keys: set[str],
) -> list[tuple[int, int, int]]:
    """Choose well-shaped ears without losing collinear seam corners."""
    dropped_axis = max(range(3), key=lambda axis: abs(original_normal[axis]))
    axes = [axis for axis in range(3) if axis != dropped_axis]
    projected = [(point[axes[0]], point[axes[1]]) for point in points]

    def cross(first: int, middle: int, last: int) -> float:
        a, b, c = projected[first], projected[middle], projected[last]
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])

    signed_area = sum(
        projected[index][0] * projected[(index + 1) % len(points)][1]
        - projected[(index + 1) % len(points)][0] * projected[index][1]
        for index in range(len(points))
    )
    winding = 1.0 if signed_area > 0.0 else -1.0
    remaining = list(range(len(points)))
    triangles = []
    while len(remaining) > 3:
        best_ear = None
        best_quality = -1.0
        for offset, middle in enumerate(remaining):
            first = remaining[offset - 1]
            last = remaining[(offset + 1) % len(remaining)]
            area = winding * cross(first, middle, last)
            if area <= 1e-10:
                continue
            # Boundary points must block the ear too: clipping across a seam point
            # would recreate the very T-junction that the inserted corner repairs.
            if any(
                winding * cross(first, middle, other) >= -1e-10
                and winding * cross(middle, last, other) >= -1e-10
                and winding * cross(last, first, other) >= -1e-10
                for other in remaining
                if other not in (first, middle, last)
            ):
                continue
            longest_side_squared = max(
                sum((projected[a][axis] - projected[b][axis]) ** 2 for axis in range(2))
                for a, b in ((first, middle), (middle, last), (last, first))
            )
            quality = area / longest_side_squared
            if quality > best_quality:
                best_quality = quality
                best_ear = (offset, (first, middle, last))
        if best_ear is None:
            raise SceneryError(TERRAIN_TOO_NARROW, request_keys)
        offset, triangle = best_ear
        triangles.append(triangle)
        remaining.pop(offset)
    if winding * cross(*remaining) <= 1e-10:
        raise SceneryError(TERRAIN_TOO_NARROW, request_keys)
    triangles.append(tuple(remaining))
    return triangles


def _points_inside_edge(
    first: tuple[float, float, float],
    last: tuple[float, float, float],
    grid: dict[tuple[int, int, int], list[tuple[float, float, float]]],
) -> list[tuple[float, float, tuple[float, float, float]]]:
    """Terrain points on an edge between its ends, as (fraction along it, distance off it, point)."""
    direction = tuple(last[axis] - first[axis] for axis in range(3))
    length_squared = sum(component * component for component in direction)
    if length_squared == 0.0:
        return []
    # Walk the grid cells along the edge instead of filling its 3D bounding box. The neighbouring
    # cells cover both rounding and the seam distance.
    steps = max(1, math.ceil(max(abs(value) for value in direction) / SEAM_GRID_CELL_SIZE))
    buckets = set()
    for step in range(steps + 1):
        center = [
            math.floor((first[axis] + direction[axis] * step / steps) / SEAM_GRID_CELL_SIZE)
            for axis in range(3)
        ]
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    buckets.add((center[0] + dx, center[1] + dy, center[2] + dz))
    candidates = []
    for bucket in buckets:
        for point in grid.get(bucket, []):
            relative = tuple(point[axis] - first[axis] for axis in range(3))
            fraction = sum(relative[axis] * direction[axis] for axis in range(3)) / length_squared
            # Measured along the edge, so a point just above or beside an end counts as that end.
            distance_to_nearer_end = min(fraction, 1.0 - fraction) * math.sqrt(length_squared)
            if distance_to_nearer_end <= SEAM_END_CLEARANCE:
                continue
            distance = math.hypot(
                *(relative[axis] - fraction * direction[axis] for axis in range(3))
            )
            # The small allowance keeps a point that is exactly SEAM_DISTANCE away despite rounding.
            if distance <= SEAM_DISTANCE + 1e-9:
                candidates.append((fraction, distance, point))
    return candidates


def _seam_points_by_edge(
    corners: list[tuple[float, float, float]],
    corner_moved: list[bool],
    all_grid: dict[tuple[int, int, int], list[tuple[float, float, float]]],
    moved_grid: dict[tuple[int, int, int], list[tuple[float, float, float]]],
) -> list[list[tuple[float, tuple[float, float, float]]]]:
    """For each edge of a polygon, the points that must become corners on it, in order.

    Edge n runs from corner n to the next one. Each point is (fraction along the edge, point).
    """
    found = []
    for edge, first in enumerate(corners):
        following = (edge + 1) % len(corners)
        last = corners[following]
        # An edge that stays straight needs no new corners. Once an end or any point on it moves,
        # it needs all of them: the points that stay put would otherwise be left below or above
        # the new slope.
        moved_points = {point for _, _, point in _points_inside_edge(first, last, moved_grid)}
        if corner_moved[edge] or corner_moved[following] or moved_points:
            for fraction, distance, point in _points_inside_edge(first, last, all_grid):
                found.append((point not in moved_points, distance, edge, fraction, point))
    # A point used twice would fold the polygon onto itself. That can happen in a narrow polygon,
    # where a point is near two edges or a corner is near the opposite edge, and with copies of one
    # point in several models, which can differ by rounding. So the polygon's own corners count as
    # used, and every other point becomes a corner once, on its nearest edge. Of two points that
    # close, the one that moved is kept, so an edit is never lost to an unmoved neighbour.
    by_edge: list[list[tuple[float, tuple[float, float, float]]]] = [[] for _ in corners]
    used = list(corners)
    for _, _, edge, fraction, point in sorted(found):
        if all(math.dist(point, other) > TERRAIN_MATCH_TOLERANCE for other in used):
            used.append(point)
            by_edge[edge].append((fraction, point))
    return [sorted(edge_points) for edge_points in by_edge]


def _interpolate_corner(first: Any, last: Any, fraction: float) -> Any:
    """A uv or colour part of the way from one corner to the next."""
    if fraction == 0.0:
        return first  # An original corner keeps its stored values exactly.
    if isinstance(first, dict) and isinstance(last, dict):
        result = dict(first)
        for key in first.keys() & last.keys():
            if isinstance(first[key], (int, float)) and isinstance(last[key], (int, float)):
                result[key] = first[key] + fraction * (last[key] - first[key])
        return result
    return first + fraction * (last - first)


def _plan_terrain_polygons(
    nodes: list[dict[str, Any]],
    models: list[dict[str, Any]],
    transforms: dict[int, _NodeTransform | None],
    model_users: dict[int, list[int]],
    final_heights: dict[tuple[int, int], float],
    vertex_keys: dict[tuple[int, int], set[str]],
    model_keys: dict[int, set[str]],
) -> tuple[dict[int, list[dict[str, Any]]], dict[int, list[dict[str, Any]]]]:
    """Stage seam vertices and replacement polygons before the caller mutates anything."""
    # A point can occur in multiple models or twice in one model; its original
    # world position is its identity, rather than any particular vertex index.
    points: dict[tuple[float, float, float], tuple[float, set[str]]] = {}
    for node_index, transform in transforms.items():
        # Rotated/scaled terrain-marked objects are separate props, not ground seams.
        if transform is None or not transform.is_translation_only:
            continue
        model_index = nodes[node_index]["model_index"]
        for vertex_index, vertex in enumerate(models[model_index]["vertices"]):
            local = _vec3_values(vertex)
            if local is None:
                continue
            world = (local[0] + transform.tx, local[1] + transform.ty, local[2] + transform.tz)
            height = final_heights.get((model_index, vertex_index), local[1])
            if abs(height - local[1]) <= HEIGHT_CHANGE_EPSILON:
                height = local[1]
            keys = vertex_keys.get((model_index, vertex_index), set())
            if world in points:
                points[world][1].update(keys)
            else:
                points[world] = (height + transform.ty, set(keys))

    all_grid: dict[tuple[int, int, int], list[tuple[float, float, float]]] = {}
    moved_grid: dict[tuple[int, int, int], list[tuple[float, float, float]]] = {}
    for point, (height, _) in points.items():
        bucket = tuple(math.floor(component / SEAM_GRID_CELL_SIZE) for component in point)
        all_grid.setdefault(bucket, []).append(point)
        if abs(height - point[1]) > HEIGHT_CHANGE_EPSILON:
            moved_grid.setdefault(bucket, []).append(point)
    if not moved_grid:
        return {}, {}

    added_vertices: dict[int, list[dict[str, Any]]] = {}
    replaced_polygons: dict[int, list[dict[str, Any]]] = {}
    for node_index, transform in transforms.items():
        if transform is None or not transform.is_translation_only:
            continue
        model_index = nodes[node_index]["model_index"]
        # Every instance needs seam validation: another node can need a corner
        # even after this shared model was triangulated for an earlier instance.
        model = models[model_index]
        vertices = model["vertices"]
        polygons = model.get("polygons")
        if not isinstance(polygons, list):
            continue
        # Compare in world space so subtracting a translation cannot round an
        # existing local coordinate differently and create a duplicate seam vertex.
        world_lookup = {}
        for vertex_index, vertex in enumerate(vertices):
            position = _vec3_values(vertex)
            if position is not None:
                world_position = (
                    position[0] + transform.tx,
                    position[1] + transform.ty,
                    position[2] + transform.tz,
                )
                world_lookup[world_position] = vertex_index
        planned_vertices: list[dict[str, Any]] = []
        planned_polygons = []
        changed = False
        for polygon in polygons:
            corners = polygon.get("vertex_indices", [])
            if len(corners) < 3 or (polygon.get("flags") or {}).get("tri_strip"):
                planned_polygons.append(polygon)
                continue
            original = [_vec3_values(vertices[index]) for index in corners]
            if any(point is None for point in original):
                planned_polygons.append(polygon)
                continue
            world = [
                (point[0] + transform.tx, point[1] + transform.ty, point[2] + transform.tz)
                for point in original
            ]
            corner_keys: set[str] = set()
            expanded_indices = []
            expanded_original = []
            # Each entry describes the source edge and interpolation fraction.
            sources = []
            inserted = False
            corner_moved = [
                abs(points[corner][0] - corner[1]) > HEIGHT_CHANGE_EPSILON for corner in world
            ]
            seam_points = _seam_points_by_edge(world, corner_moved, all_grid, moved_grid)
            for offset, first in enumerate(world):
                expanded_indices.append(corners[offset])
                expanded_original.append(original[offset])
                sources.append((offset, offset, 0.0))
                if corner_moved[offset]:
                    corner_keys.update(points[first][1])
                for fraction, point in seam_points[offset]:
                    corner_keys.update(points[point][1])
                    local = (point[0] - transform.tx, point[1] - transform.ty,
                             point[2] - transform.tz)
                    vertex_index = world_lookup.get(point)
                    if vertex_index is None:
                        vertex_index = len(vertices) + len(planned_vertices)
                        world_lookup[point] = vertex_index
                        planned_vertices.append({
                            "x": local[0], "y": points[point][0] - transform.ty, "z": local[2],
                        })
                    elif vertex_index < len(vertices):
                        local = _vec3_values(vertices[vertex_index])
                    expanded_indices.append(vertex_index)
                    expanded_original.append(local)
                    sources.append((offset, (offset + 1) % len(world), fraction))
                    inserted = True

            if inserted and len(model_users[model_index]) > 1:
                raise SceneryError(
                    f"terrain: node {node_index} ({nodes[node_index].get('name', '')}) "
                    f"needs a seam corner in shared model {model_index}.",
                    corner_keys,
                )
            final_points = []
            for index, position in zip(expanded_indices, expanded_original):
                if index < len(vertices):
                    height = final_heights.get((model_index, index), position[1])
                    if abs(height - position[1]) <= HEIGHT_CHANGE_EPSILON:
                        height = position[1]
                else:
                    height = planned_vertices[index - len(vertices)]["y"]
                final_points.append((position[0], height, position[2]))
            must_split = inserted or (len(corners) > 3 and corner_keys
                                      and _polygon_is_bent(final_points))
            if not must_split:
                planned_polygons.append(polygon)
                continue
            triangles = _terrain_ears(expanded_original, _polygon_normal(original), corner_keys)
            model_keys.setdefault(model_index, set()).update(corner_keys)
            changed = True
            per_corner = [polygon.get("vertex_colors"), polygon.get("normal_indices")]
            per_corner += [material.get("uv_coords") for material in polygon.get("materials") or []]
            if any(values is not None and len(values) != len(corners) for values in per_corner):
                raise SceneryError(
                    f"terrain: node {node_index} ({nodes[node_index].get('name', '')}) has a "
                    "polygon whose colours, normals or uvs don't match its corners.",
                    corner_keys,
                )
            expanded_fields = {}
            for field in ("vertex_colors", "normal_indices"):
                values = polygon.get(field)
                if values is not None:
                    expanded_fields[field] = [
                        values[first if fraction <= 0.5 else last]
                        if field == "normal_indices"
                        else _interpolate_corner(values[first], values[last], fraction)
                        for first, last, fraction in sources
                    ]
            for triangle in triangles:
                replacement = dict(polygon)
                replacement["vertex_indices"] = [expanded_indices[index] for index in triangle]
                for field, values in expanded_fields.items():
                    replacement[field] = [values[index] for index in triangle]
                if isinstance(polygon.get("materials"), list):
                    materials = []
                    for material in polygon["materials"]:
                        copy_material = dict(material)
                        values = material.get("uv_coords")
                        if values is not None:
                            expanded_uv = [
                                _interpolate_corner(values[first], values[last], fraction)
                                for first, last, fraction in sources
                            ]
                            copy_material["uv_coords"] = [expanded_uv[index] for index in triangle]
                        materials.append(copy_material)
                    replacement["materials"] = materials
                planned_polygons.append(replacement)
        if changed:
            replaced_polygons[model_index] = planned_polygons
        if planned_vertices:
            added_vertices[model_index] = planned_vertices
    return added_vertices, replaced_polygons


def apply_terrain_edits(
    nodes: list[dict[str, Any]],
    models: list[dict[str, Any]],
    height_modifications: Mapping[str, Any],
) -> TerrainEditResult:
    """Apply 'x,z' -> height terrain edits in-place, all-or-nothing.

    Validates every request, transform, shared-model constraint, and partition
    reference before modifying any vertex, bounding box, model sphere, or cell.
    A raised `SceneryError` leaves both `nodes` and `models` completely
    unchanged. Unmatched and malformed request keys are returned in the result.
    """
    if not isinstance(nodes, list) or not isinstance(models, list):
        raise SceneryError("terrain: GameZ nodes and models must be lists.")
    if not height_modifications:
        return TerrainEditResult(changed_vertices=0, unmatched=[], malformed=[])
    if not isinstance(height_modifications, Mapping):
        raise SceneryError("terrain: height modifications must be a mapping.")

    valid_requests: list[tuple[str, float, float, float]] = []
    malformed: list[str] = []
    for raw_key, raw_value in height_modifications.items():
        parsed = _parse_height_request(raw_key, raw_value)
        if parsed is None:
            malformed.append(str(raw_key))
            continue
        req_x, req_z, req_y = parsed
        valid_requests.append((raw_key, req_x, req_z, req_y))

    if not valid_requests:
        return TerrainEditResult(changed_vertices=0, unmatched=[], malformed=malformed)

    # Record every node referencing each model (including non-terrain nodes) so a
    # shared model is never silently deformed at unrequested places.
    model_users: dict[int, list[int]] = {}
    terrain_transforms: dict[int, _NodeTransform | None] = {}
    spatial_grid: dict[tuple[int, int], list[tuple[int, int, int, float, float]]] = {}

    for node_index, node in enumerate(nodes):
        if not isinstance(node, dict):
            continue
        model_index = node.get("model_index")
        if not _is_int(model_index) or not (0 <= model_index < len(models)):
            continue
        model_users.setdefault(model_index, []).append(node_index)

        flags = node.get("flags")
        if not isinstance(flags, dict) or not flags.get("terrain"):
            continue
        model = models[model_index]
        vertices = model.get("vertices") if isinstance(model, dict) else None
        if not isinstance(vertices, list) or not vertices:
            continue

        transform = _extract_node_transform(node)
        terrain_transforms[node_index] = transform

        for vertex_index, vertex in enumerate(vertices):
            coords = _vec3_values(vertex)
            if coords is None:
                continue
            vx, vy, vz = coords
            if transform is None:
                points = [(vx, vz)]
            elif transform.is_translation_only:
                points = [(vx + transform.tx, vz + transform.tz)]
            else:
                points = _rotated_xz_candidates(vx, vy, vz, transform)
            for wx, wz in points:
                bucket = (
                    math.floor(wx / TERRAIN_HASH_CELL_SIZE),
                    math.floor(wz / TERRAIN_HASH_CELL_SIZE),
                )
                spatial_grid.setdefault(bucket, []).append(
                    (node_index, model_index, vertex_index, wx, wz)
                )

    match_limit = TERRAIN_MATCH_TOLERANCE + TERRAIN_MATCH_EPSILON
    unmatched: list[str] = []
    # (model_index, vertex_index) -> {node_index: desired_local_y}
    requested_heights: dict[tuple[int, int], dict[int, float]] = {}
    # The request keys behind each of those vertices and models, for a refusal to name.
    vertex_request_keys: dict[tuple[int, int], set[str]] = {}
    model_request_keys: dict[int, set[str]] = {}

    for key, req_x, req_z, req_y in valid_requests:
        base_bx = math.floor(req_x / TERRAIN_HASH_CELL_SIZE)
        base_bz = math.floor(req_z / TERRAIN_HASH_CELL_SIZE)
        matched_hits: set[tuple[int, int, int]] = set()
        for dx in (-1, 0, 1):
            for dz in (-1, 0, 1):
                entries = spatial_grid.get((base_bx + dx, base_bz + dz))
                if not entries:
                    continue
                for node_index, model_index, vertex_index, wx, wz in entries:
                    if abs(wx - req_x) <= match_limit and abs(wz - req_z) <= match_limit:
                        matched_hits.add((node_index, model_index, vertex_index))

        if not matched_hits:
            unmatched.append(key)
            continue

        for node_index, model_index, vertex_index in sorted(matched_hits):
            transform = terrain_transforms.get(node_index)
            if transform is None or not transform.is_translation_only:
                raise SceneryError(
                    f"terrain: request {key!r} hits terrain node {node_index} whose "
                    "transform has rotation or non-unit scale.",
                    [key],
                )
            desired_local_y = req_y - transform.ty
            per_node = requested_heights.setdefault((model_index, vertex_index), {})
            # Requests are processed in mapping order so later requests win.
            per_node[node_index] = desired_local_y
            vertex_request_keys.setdefault((model_index, vertex_index), set()).add(key)
            model_request_keys.setdefault(model_index, set()).add(key)

    # Validate shared-model constraints before any mutation.
    final_vertex_heights: dict[tuple[int, int], float] = {}
    affected_models: set[int] = set()
    for (model_index, vertex_index), per_node in requested_heights.items():
        users = model_users[model_index]
        request_keys = vertex_request_keys[(model_index, vertex_index)]
        if len(users) > 1:
            missing_users = [idx for idx in users if idx not in per_node]
            if missing_users:
                raise SceneryError(
                    f"terrain: model {model_index} is shared by nodes {users}; "
                    f"edit did not request all uses (missing {missing_users}).",
                    request_keys,
                )
            heights = list(per_node.values())
            reference_height = heights[0]
            if any(abs(height - reference_height) > HEIGHT_CHANGE_EPSILON for height in heights):
                raise SceneryError(
                    f"terrain: model {model_index} vertex {vertex_index} requires "
                    f"conflicting local heights across shared nodes {users}.",
                    request_keys,
                )
            final_vertex_heights[(model_index, vertex_index)] = reference_height
        else:
            final_vertex_heights[(model_index, vertex_index)] = next(iter(per_node.values()))
        affected_models.add(model_index)

    added_vertices, replaced_polygons = _plan_terrain_polygons(
        nodes, models, terrain_transforms, model_users, final_vertex_heights,
        vertex_request_keys, model_request_keys,
    )
    affected_models.update(replaced_polygons)

    partitions = _optional_world_partitions(nodes)
    if partitions is not None:
        for model_index in affected_models:
            for node_index in model_users[model_index]:
                partition = nodes[node_index].get("area_partition")
                if partition is None:
                    continue
                if (
                    not isinstance(partition, dict)
                    or not _is_int(partition.get("x"))
                    or not _is_int(partition.get("z"))
                    or not (0 <= partition["z"] < len(partitions))
                    or not isinstance(partitions[partition["z"]], list)
                    or not (0 <= partition["x"] < len(partitions[partition["z"]]))
                    or not _cell_is_valid(partitions[partition["z"]][partition["x"]])
                ):
                    raise SceneryError(
                        f"terrain: terrain node {node_index} has an invalid area_partition.",
                        model_request_keys[model_index],
                    )

    # All checks passed; apply vertex, model-sphere, node-box, and cell updates.
    changed_vertices = 0
    modified_models: set[int] = set()
    for (model_index, vertex_index), new_local_y in final_vertex_heights.items():
        vertex = models[model_index]["vertices"][vertex_index]
        if abs(float(vertex["y"]) - new_local_y) > HEIGHT_CHANGE_EPSILON:
            vertex["y"] = new_local_y
            changed_vertices += 1
            modified_models.add(model_index)

    for model_index, vertices in added_vertices.items():
        models[model_index]["vertices"].extend(vertices)
        modified_models.add(model_index)
    for model_index, polygons in replaced_polygons.items():
        models[model_index]["polygons"] = polygons

    for model_index in modified_models:
        model = models[model_index]
        vertices = model["vertices"]
        min_x = min(float(v["x"]) for v in vertices)
        max_x = max(float(v["x"]) for v in vertices)
        min_y = min(float(v["y"]) for v in vertices)
        max_y = max(float(v["y"]) for v in vertices)
        min_z = min(float(v["z"]) for v in vertices)
        max_z = max(float(v["z"]) for v in vertices)

        mid_x = 0.5 * (min_x + max_x)
        mid_y = 0.5 * (min_y + max_y)
        mid_z = 0.5 * (min_z + max_z)
        half_diag = 0.5 * math.sqrt(
            (max_x - min_x) ** 2 + (max_y - min_y) ** 2 + (max_z - min_z) ** 2
        )
        max_vertex_dist = max(
            math.sqrt(
                (float(v["x"]) - mid_x) ** 2
                + (float(v["y"]) - mid_y) ** 2
                + (float(v["z"]) - mid_z) ** 2
            )
            for v in vertices
        )
        required_radius = max(half_diag, max_vertex_dist)
        if isinstance(model.get("bbox_mid"), dict):
            model["bbox_mid"] = {"x": mid_x, "y": mid_y, "z": mid_z}
        old_diag = _as_finite_float(model.get("bbox_diag"))
        if old_diag is not None:
            # Never narrow bbox_diag while ensuring the sphere encloses every vertex.
            model["bbox_diag"] = max(old_diag, required_radius)

        for node_index in model_users[model_index]:
            node = nodes[node_index]
            _widen_local_bbox_y(node.get("node_bbox"), min_y, max_y)
            _widen_local_bbox_y(node.get("model_bbox"), min_y, max_y)
            for box_key in ("node_bbox", "model_bbox"):
                box = node.get(box_key)
                if isinstance(box, dict) and _vec3_values(box.get("a")) is not None:
                    if _vec3_values(box.get("b")) is not None:
                        for axis, low, high in (("x", min_x, max_x), ("z", min_z, max_z)):
                            box["a"][axis] = min(box["a"][axis], low)
                            box["b"][axis] = max(box["b"][axis], high)

            if partitions is not None and isinstance(node.get("area_partition"), dict):
                partition = node["area_partition"]
                cell = partitions[partition["z"]][partition["x"]]
                transform = terrain_transforms.get(node_index)
                ty = transform.ty if transform is not None else 0.0
                if model_index in added_vertices and transform is not None:
                    for axis, low, high, translation in (
                        ("x", min_x, max_x, transform.tx),
                        ("z", min_z, max_z, transform.tz),
                    ):
                        cell["min"][axis] = min(cell["min"][axis], low + translation)
                        cell["max"][axis] = max(cell["max"][axis], high + translation)
                _widen_cell_bounds(cell, min_y + ty, max_y + ty)

    return TerrainEditResult(
        changed_vertices=changed_vertices,
        unmatched=unmatched,
        malformed=malformed,
    )


def water_material_indexes(materials: list[Any]) -> frozenset[int]:
    """Which entries of a world's materials.json are water."""
    water: set[int] = set()
    for index, material in enumerate(materials):
        # Each entry is {"Textured": {...}} or {"Colored": {...}}.
        if not isinstance(material, dict):
            continue
        for values in material.values():
            if isinstance(values, dict) and values.get("soil") == "Water":
                water.add(index)
    return frozenset(water)


def _first_material(polygon: dict[str, Any]) -> int | None:
    materials = polygon.get("materials")
    first = materials[0] if isinstance(materials, list) and materials else None
    index = first.get("material_index") if isinstance(first, dict) else None
    return index if _is_int(index) else None


# How far outside a polygon's edge the game's directed test still counts a point:
# polygon_ground_point (gmod_hit.cpp 0x0054d640) needs every edge's cross value to be
# greater than -0.0001, so a point exactly on an edge counts.
GROUND_EDGE_TOLERANCE = 0.0001
# Side in metres of the xz buckets the ground polygons are filed in, so a lookup only
# tests the polygons whose bounds can cover the point.
GROUND_CELL_SIZE = 256.0

# How far above its written height the game lifts a mech it places, in metres: kStep in
# runtime/mw3-re/src/mech3/mech_place.cpp, given to ground_pick (veh_basic.cpp,
# 0x004abd90). A nav point has no such step: the game builds the nav points while no world
# is loaded (GameEngine::missions_reset in app_mission.cpp), so they keep their height.
MECH_GROUND_STEP = 10.0
KEEP_SURFACE = 0.0

# One kept polygon: its world corners, then its xz bounds widened by the edge tolerance.
_GroundFace = tuple[list[tuple[float, float, float]], float, float, float, float]


def is_free_slot(node: Any) -> bool:
    """Whether a GameZ node is only a freed place in the file, which the game never sees.

    Such a place keeps the name of the deleted node, and its parent field holds the number
    of the next free place (Node::link in runtime/mw3-re/src/gamez/zclass/cls_zbd.cpp).
    """
    return isinstance(node, dict) and node.get("data") == "Empty"


def _node_children(nodes: list[Any]) -> dict[int, list[int]]:
    """Each node index's children, from both directions the JSON stores the tree in."""
    children: dict[int, list[int]] = {}
    for index, node in enumerate(nodes):
        if not isinstance(node, dict) or is_free_slot(node):
            continue
        parents = node.get("parent_indices")
        if isinstance(parents, list):
            for parent in parents:
                if _is_int(parent) and 0 <= parent < len(nodes) and parent != index:
                    children.setdefault(parent, []).append(index)
        own = node.get("child_indices")
        if isinstance(own, list):
            for child in own:
                if _is_int(child) and 0 <= child < len(nodes) and child != index:
                    children.setdefault(index, []).append(child)
    return children


def _lod_range_min(node: dict[str, Any]) -> float | None:
    """A Lod node's range.min, or None when the node is no Lod or the range is unreadable."""
    data = node.get("data")
    lod = data.get("Lod") if isinstance(data, dict) else None
    if not isinstance(lod, dict):
        return None
    range_value = lod.get("range")
    if isinstance(range_value, dict):
        return _as_finite_float(range_value.get("min"))
    if isinstance(range_value, (list, tuple)) and range_value:
        return _as_finite_float(range_value[0])
    return None


def _object3d_local_matrix(
    transform: _NodeTransform,
) -> tuple[list[list[float]], list[float]]:
    """An Object3d's local matrix from its rotate/translate/scale: 3 rows, a translation.

    Ported from zmth::euler (runtime/mw3-re/src/gamez/zmath/zmth_matrix.cpp:315,
    0x00521670), which class.cpp's build() (class.cpp:504, run for class 5 at 0x004ecf70)
    uses to fill the node's local matrix (Object3d +0x30). The matrix is
    Ry(rotate.y) * Rx(rotate.x) * Rz(rotate.z) * diag(scale) with the translation last,
    so a point is scaled, then rotated about z, then x, then y, then translated. The
    signs are the runtime's own rotate_x / rotate_y / rotate_z (zmth_matrix.cpp:277,
    289, 301): Rx = [[1,0,0],[0,c,-s],[0,s,c]], Ry = [[c,0,s],[0,1,0],[-s,0,c]],
    Rz = [[c,-s,0],[s,c,0],[0,0,1]].
    """
    sin_x, cos_x = math.sin(transform.rx), math.cos(transform.rx)
    sin_y, cos_y = math.sin(transform.ry), math.cos(transform.ry)
    sin_z, cos_z = math.sin(transform.rz), math.cos(transform.rz)
    rows = [
        [
            sin_y * sin_x * sin_z + cos_z * cos_y,
            sin_y * sin_x * cos_z - sin_z * cos_y,
            sin_y * cos_x,
        ],
        [sin_z * cos_x, cos_z * cos_x, -sin_x],
        [
            sin_z * cos_y * sin_x - cos_z * sin_y,
            cos_z * cos_y * sin_x + sin_z * sin_y,
            cos_y * cos_x,
        ],
    ]
    scales = (transform.sx, transform.sy, transform.sz)
    for axis in range(3):
        for row in range(3):
            rows[row][axis] *= scales[axis]
    return rows, [transform.tx, transform.ty, transform.tz]


def _compose(
    parent_rows: list[list[float]],
    parent_translation: list[float],
    local_rows: list[list[float]],
    local_translation: list[float],
) -> tuple[list[list[float]], list[float]]:
    """The transform that applies the local one first and the parent's after it."""
    rows = [
        [
            sum(parent_rows[row][k] * local_rows[k][column] for k in range(3))
            for column in range(3)
        ]
        for row in range(3)
    ]
    translation = [
        sum(parent_rows[row][k] * local_translation[k] for k in range(3)) + parent_translation[row]
        for row in range(3)
    ]
    return rows, translation


def _apply_transform(
    rows: list[list[float]],
    translation: list[float],
    point: tuple[float, float, float],
) -> tuple[float, float, float]:
    """A point through the matrix: rows * point + translation."""
    return tuple(
        sum(rows[row][column] * point[column] for column in range(3)) + translation[row]
        for row in range(3)
    )


def _inside_ground_polygon(corners: list[tuple[float, float, float]], x: float, z: float) -> bool:
    """The game's directed point-in-polygon test (polygon_ground_point, gmod_hit.cpp 0x0054d640).

    The point counts when it lies on the inner side of every edge (corner i to corner
    i + 1, the last closing to corner 0) within GROUND_EDGE_TOLERANCE. A face wound
    the other way, seen from below, has no inner side here and never counts.
    """
    count = len(corners)
    for index in range(count):
        corner = corners[index]
        following = corners[(index + 1) % count]
        edge = (x - corner[0]) * (following[2] - corner[2]) + (z - corner[2]) * (
            corner[0] - following[0]
        )
        if not edge > -GROUND_EDGE_TOLERANCE:
            return False
    return True


def _ground_polygon_height(corners: list[tuple[float, float, float]], x: float, z: float) -> float:
    """A ground polygon's height at (x, z), from its plane through the first corner.

    Ported from polygon_ground_point (gmod_hit.cpp 0x0054d640): the normal is
    zmth::poly_normal of the first three corners (zmth_vector.cpp:238), and a
    vertical polygon (normal.y == 0) gives its first corner's height.
    """
    ax, ay, az = corners[0]
    qx, qy, qz = corners[1][0] - ax, corners[1][1] - ay, corners[1][2] - az
    px, py, pz = corners[2][0] - ax, corners[2][1] - ay, corners[2][2] - az
    normal_x = qy * pz - py * qz
    normal_y = qz * px - pz * qx
    normal_z = qx * py - qy * px
    root = math.sqrt(normal_x * normal_x + normal_y * normal_y + normal_z * normal_z)
    if root != 0.0:
        normal_x /= root
        normal_y /= root
        normal_z /= root
    if normal_y == 0.0:
        return ay
    return ay - (normal_x * (x - ax) + normal_z * (z - az)) / normal_y


class Ground:
    """The world's ground surfaces, the way the game's ground query sees them.

    Build once per map, after the terrain edits and the placed objects are in `nodes`
    and `models`. The walk follows the game's point_node (cls_di.cpp 0x004eddb0) from
    the World's children down: a node counts only while it is active and flagged
    altitude_surface, a part named "destroyed" is left out with its children (the
    game hides it when a mission starts: turret.cpp finds the child named "destroyed"
    and calls node_set_active on it), a node whose transform is damaged is left out,
    and a Lod whose range.min is above 5 is not tested (point_node's class 6). Every
    kept polygon is stored with its world corners and xz bounds, strips as the
    triangles the game's point_polygon cuts them into (gmod_hit.cpp 0x0054be40).
    """

    def __init__(
        self,
        nodes: list[Any],
        models: list[Any],
        water_materials: frozenset[int] = frozenset(),
    ) -> None:
        if not isinstance(nodes, list) or not isinstance(models, list):
            raise SceneryError("terrain: GameZ nodes and models must be lists.")
        self._models = models
        self._water_materials = water_materials
        self._cells: dict[tuple[int, int], list[_GroundFace]] = {}
        children = _node_children(nodes)
        visited: set[int] = set()
        identity = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]

        def walk(index: int, rows: list[list[float]], translation: list[float]) -> None:
            # The game marks walked nodes, so a node with two parents is tested once.
            if index in visited:
                return
            visited.add(index)
            node = nodes[index]
            if not isinstance(node, dict):
                return
            if index != 0:
                flags = node.get("flags")
                if (
                    not isinstance(flags, dict)
                    or not flags.get("active")
                    or not flags.get("altitude_surface")
                ):
                    return  # point_node leaves the node and its children out.
                if node.get("name") == "destroyed":
                    return  # hidden when a mission starts.
                range_min = _lod_range_min(node)
                if range_min is not None and range_min > 5.0:
                    return  # point_node's class 6: past range.min 5, not tested.
                transform = _extract_node_transform(node)
                if transform is None:
                    return  # A damaged transform leaves the node and its children out.
                rows, translation = _compose(
                    rows, translation, *_object3d_local_matrix(transform)
                )
                self._keep_model_polygons(node, rows, translation)
            for child in children.get(index, []):
                walk(child, rows, translation)

        if nodes:
            walk(0, identity, [0.0, 0.0, 0.0])

    def _keep_model_polygons(
        self, node: dict[str, Any], rows: list[list[float]], translation: list[float]
    ) -> None:
        """File one node's model polygons, transformed to world corners."""
        model_index = node.get("model_index")
        if not _is_int(model_index) or not (0 <= model_index < len(self._models)):
            return
        model = self._models[model_index]
        if not isinstance(model, dict):
            return
        vertices = model.get("vertices")
        polygons = model.get("polygons")
        if not isinstance(vertices, list) or not isinstance(polygons, list):
            return
        for polygon in polygons:
            if not isinstance(polygon, dict):
                continue
            if _first_material(polygon) in self._water_materials:
                continue  # Water is no ground: a mech stands on the bed below it.
            indices = polygon.get("vertex_indices")
            if not isinstance(indices, list) or len(indices) < 3:
                continue
            corners: list[tuple[float, float, float]] = []
            for vertex_index in indices:
                if not _is_int(vertex_index) or not (0 <= vertex_index < len(vertices)):
                    corners = []
                    break
                coords = _vec3_values(vertices[vertex_index])
                if coords is None:
                    corners = []
                    break
                corners.append(_apply_transform(rows, translation, coords))
            if not corners:
                continue
            if isinstance(polygon.get("flags"), dict) and polygon["flags"].get("tri_strip"):
                # point_polygon (gmod_hit.cpp 0x0054be40): for s from 2, the triangle
                # (corner s-2, corner (s-1)|1, corner s&~1).
                faces = [
                    [corners[s - 2], corners[(s - 1) | 1], corners[s & ~1]]
                    for s in range(2, len(corners))
                ]
            else:
                faces = [corners]
            for face in faces:
                self._keep_polygon(face)

    def _keep_polygon(self, corners: list[tuple[float, float, float]]) -> None:
        """File one polygon under every xz bucket its bounds can cover."""
        min_x = min(corner[0] for corner in corners) - GROUND_EDGE_TOLERANCE
        max_x = max(corner[0] for corner in corners) + GROUND_EDGE_TOLERANCE
        min_z = min(corner[2] for corner in corners) - GROUND_EDGE_TOLERANCE
        max_z = max(corner[2] for corner in corners) + GROUND_EDGE_TOLERANCE
        entry: _GroundFace = (corners, min_x, max_x, min_z, max_z)
        first_x = math.floor(min_x / GROUND_CELL_SIZE)
        last_x = math.floor(max_x / GROUND_CELL_SIZE)
        first_z = math.floor(min_z / GROUND_CELL_SIZE)
        last_z = math.floor(max_z / GROUND_CELL_SIZE)
        for cell_x in range(first_x, last_x + 1):
            for cell_z in range(first_z, last_z + 1):
                self._cells.setdefault((cell_x, cell_z), []).append(entry)

    def heights(self, x: float, z: float) -> list[float]:
        """Every ground polygon's height over (x, z), in walk order."""
        cell = (math.floor(x / GROUND_CELL_SIZE), math.floor(z / GROUND_CELL_SIZE))
        heights: list[float] = []
        for corners, min_x, max_x, min_z, max_z in self._cells.get(cell, ()):
            if min_x <= x <= max_x and min_z <= z <= max_z and _inside_ground_polygon(corners, x, z):
                heights.append(_ground_polygon_height(corners, x, z))
        return heights

    def place(self, x: float, z: float, authored_y: float, label: str, step: float) -> float:
        """The height to write for a point authored at (x, authored_y, z).

        With a mech's `step` it is where the game puts the mech. KEEP_SURFACE gives the
        surface nearest to the authored height. It starts from the surface nearest the authored height, then repeats its pick
        (ground_pick, veh_basic.cpp 0x004abd90): the highest surface at most `step`
        above the current height, until the height no longer changes. With no ground at
        all, refuse, naming the asset.
        """
        heights = self.heights(x, z)
        if not heights:
            raise SceneryError(
                f"object: {label}: position ({x}, {z}) is outside the ground. Move it onto the map."
            )
        height = min(heights, key=lambda candidate: abs(candidate - authored_y))
        while True:
            # The current height is one of the surfaces, so it always qualifies and
            # this never comes up empty.
            lifted = max(candidate for candidate in heights if candidate - step <= height)
            if lifted == height:
                return height
            height = lifted


def ground_heights(
    nodes: list[Any],
    models: list[Any],
    x: float,
    z: float,
    water_materials: frozenset[int] = frozenset(),
) -> list[float]:
    """All world heights of ground polygons over (x, z).

    Thin wrapper over Ground, for callers that look up one point; build one Ground per
    map when placing several. Call it after apply_terrain_edits to see the edited ground.
    """
    return Ground(nodes, models, water_materials).heights(x, z)


def ground_height(
    nodes: list[Any],
    models: list[Any],
    x: float,
    z: float,
    authored_y: float,
    label: str,
    water_materials: frozenset[int] = frozenset(),
) -> float:
    """The ground height at (x, z) nearest the authored height; refuse a place without ground."""
    return Ground(nodes, models, water_materials).place(x, z, authored_y, label, KEEP_SURFACE)
