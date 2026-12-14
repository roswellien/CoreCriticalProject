"""Bounded JSON, diagnostics and row-major affine math shared by the importers."""

import json
import math
import re
from pathlib import Path

MAX_TOTAL_CORNERS = 1_000_000
MAX_ALLOCATION_BYTES = 512 * 1024 * 1024
MAX_DECODED_IMAGE_BYTES = 128 * 1024 * 1024


class Budget:
    """Per-LOD work reservations, made before expansion (conservative byte estimates).

    Source dictionaries and prepared corners coexist, so their allocations add.
    Corner limits apply independently to the two representations. Reservations
    are never released: repeated small inputs must not evade the work limits.
    """

    def __init__(self):
        self.corner_counts = {}
        self.allocated = 0
        self.decoded = 0

    def allocate(self, size, context):
        require(
            self.allocated + size <= MAX_ALLOCATION_BYTES, context, "allocation budget exceeded"
        )
        self.allocated += size

    def corners(self, count, context, stage="source"):
        total = self.corner_counts.get(stage, 0) + count
        require(total <= MAX_TOTAL_CORNERS, context, "cumulative corner budget exceeded")
        self.corner_counts[stage] = total
        self.allocate(count * (1024 if stage == "source" else 256), context)

    def image(self, pixels, context):
        require(
            self.decoded + pixels * 4 <= MAX_DECODED_IMAGE_BYTES,
            context,
            "decoded image budget exceeded",
        )
        self.decoded += pixels * 4
        # RGBA/RGB copies, flip, alpha and packed/serialized pixels can coexist.
        self.allocate(pixels * 24 + 48, context)


class ConversionError(ValueError):
    """An authoring error, with its source object or project field in the message."""


class CockpitError(ConversionError):
    """A cockpit authoring error with a stable code (docs/packs/mech-model-converter.md).

    The text keeps the converter's "<context>: <message>" shape with the code first in the
    message, so the Mod Studio bridge still splits off the context at the first ": ".
    """

    def __init__(self, context, code, message):
        super().__init__(f"{context}: {code}: {message}")
        self.code = code


def require(condition, context, message):
    if not condition:
        raise ConversionError(f"{context}: {message}")


def require_cockpit(condition, context, code, message):
    if not condition:
        raise CockpitError(context, code, message)


def safe_name(value):
    """True for a BWTEX/BWMESH name: printable ASCII without / \\ :, 1-31 bytes."""
    return (
        isinstance(value, str)
        and 0 < len(value) < 32
        and all(32 <= ord(c) <= 126 and c not in "/\\:" for c in value)
    )


def fields(value, required, optional, context):
    require(isinstance(value, dict), context, "expected an object")
    require(set(required) <= value.keys(), context, f"required fields: {', '.join(required)}")
    require(value.keys() <= set(required) | set(optional), context, "unknown field")


def unique_pairs(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, key, "duplicate JSON key")
        result[key] = value
    return result


def read_json(path, limit=32 * 1024 * 1024):
    path = Path(path)
    require(path.stat().st_size <= limit, path, "JSON exceeds size limit")
    return json.loads(
        path.read_text(encoding="utf-8"),
        object_pairs_hook=unique_pairs,
        parse_constant=lambda value: number(float(value), str(path)),
    )


def number(value, context):
    try:
        finite = type(value) in (int, float) and math.isfinite(value)
    except OverflowError:
        finite = False
    require(finite, context, "expected finite number")
    return float(value)


def vector(value, length, context):
    require(isinstance(value, list) and len(value) == length, context, f"expected {length} numbers")
    return [number(part, context) for part in value]


def name(value, context, optional=False):
    require(
        isinstance(value, str)
        and (optional or value)
        and len(value) < 32
        and all(32 <= ord(c) <= 126 and c not in "/\\:" for c in value),
        context,
        "expected safe ASCII name of 1–31 bytes",
    )
    return value


def identifier(value, context):
    require(
        isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9_]{0,14}", value),
        context,
        "expected lowercase model identifier, at most 15 bytes",
    )
    return value


def identity():
    return [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0]


def multiply(left, right):
    return [
        sum(left[row * 4 + k] * right[k * 4 + col] for k in range(4))
        for row in range(4)
        for col in range(4)
    ]


def point(matrix, value, direction=False):
    return [
        sum(matrix[row * 4 + k] * value[k] for k in range(3))
        + (0 if direction else matrix[row * 4 + 3])
        for row in range(3)
    ]


def inverse(matrix):
    rows = [matrix[i * 4 : i * 4 + 4] + identity()[i * 4 : i * 4 + 4] for i in range(4)]
    for col in range(4):
        pivot = max(range(col, 4), key=lambda i: abs(rows[i][col]))
        require(
            math.isfinite(rows[pivot][col]) and rows[pivot][col] != 0,
            "matrix",
            "singular transform",
        )
        rows[col], rows[pivot] = rows[pivot], rows[col]
        scale = rows[col][col]
        rows[col] = [v / scale for v in rows[col]]
        for i in range(4):
            if i != col:
                factor = rows[i][col]
                rows[i] = [a - factor * b for a, b in zip(rows[i], rows[col])]
    return [v for row in rows for v in row[4:]]


def matrix(value, context):
    value = vector(value, 16, context)
    require(value[12:] == [0, 0, 0, 1], context, "expected affine row-major matrix")
    # Same double-precision expression and inclusive boundary as Reader::matrix.
    determinant = (
        value[0] * (value[5] * value[10] - value[6] * value[9])
        - value[1] * (value[4] * value[10] - value[6] * value[8])
        + value[2] * (value[4] * value[9] - value[5] * value[8])
    )
    require(
        math.isfinite(determinant) and abs(determinant) >= 1e-12,
        context,
        "singular transform (nonfinite or small determinant)",
    )
    return value


def normal(transform, value, context):
    inv = inverse(transform)
    result = [sum(inv[k * 4 + row] * value[k] for k in range(3)) for row in range(3)]
    length = math.sqrt(sum(v * v for v in result))
    require(math.isfinite(length) and length > 1e-12, context, "degenerate normal")
    return [v / length for v in result]


def normalization(config):
    fields(config, ["axes", "units", "offset"], [], "normalization")
    axes = config["axes"]
    require(
        isinstance(axes, list)
        and len(axes) == 3
        and all(a in ("+X", "-X", "+Y", "-Y", "+Z", "-Z") for a in axes)
        and len({a[1] for a in axes}) == 3,
        "normalization.axes",
        "expected signed axis permutation",
    )
    units = number(config["units"], "normalization.units")
    require(0 < units <= 10000, "normalization.units", "must be positive, at most 10000")
    result = identity()
    offset = vector(config["offset"], 3, "normalization.offset")
    for row, axis in enumerate(axes):
        result[row * 4 : row * 4 + 4] = [0.0, 0.0, 0.0, offset[row]]
        result[row * 4 + "XYZ".index(axis[1])] = units * (-1 if axis[0] == "-" else 1)
    return result
