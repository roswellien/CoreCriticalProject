"""Engine gates for donor-import packs: the assigned first supporting releases.

tools/release/donor-import-engine-gates.json records, per donor-import feature, the
first release that supports it (null while unassigned) together with the supporting
commit evidence. The release maintainer assigns real releases before shipping; the
reserved development value 0.0.0 is never a real release and is forbidden there.

Release-mode preparation takes the later required release by integer-component
comparison; while a needed gate is still null, release mode is refused. Development
mode uses the reserved 0.0.0 that only an explicit local Mod Studio context accepts
(see tools/packs/check_pack.py).
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path
from typing import Any, Iterable

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
# The pack tools own the JSON Schema subset reader, as pack_builder.py imports it.
sys.path.insert(0, str(REPO_ROOT / "tools" / "packs"))

import json_schema_subset

GATES_PATH = REPO_ROOT / "tools" / "release" / "donor-import-engine-gates.json"
GATES_SCHEMA_PATH = REPO_ROOT / "docs" / "packs" / "schemas" / "donor-import-engine-gates-v1.schema.json"

# The reserved development min_engine_version, matching tools/packs/check_pack.py.
DEVELOPMENT_ENGINE_VERSION = "0.0.0"
# The features a donor pack can need, named as the metadata's first_release keys.
GATES = ("stock_shares_v1", "cockpit_visual_v1")

_VERSION_PATTERN = re.compile(r"\A([0-9]{1,5})\.([0-9]{1,5})\.([0-9]{1,5})\Z")


def parse_version(value: Any) -> tuple[int, int, int]:
    """The three integer components of a numeric version string such as "1.4.0".

    Raises ValueError for anything else, so an unknown version format is refused
    rather than compared loosely.
    """
    if not isinstance(value, str):
        raise ValueError(f"not a version number: {value!r}")
    match = _VERSION_PATTERN.match(value)
    if match is None:
        raise ValueError(f"unknown version format: {value!r}")
    return (int(match.group(1)), int(match.group(2)), int(match.group(3)))


def compare_versions(first: str, second: str) -> int:
    """Compare two numeric versions by integer component: -1, 0 or 1.

    "1.10.0" is later than "1.9.0", which a plain string comparison would get wrong.
    """
    left, right = parse_version(first), parse_version(second)
    return (left > right) - (left < right)


def load_gates(path: Path | None = None) -> dict[str, Any]:
    """Load and validate the engine-gates metadata against its closed schema.

    Raises ValueError when the file is not readable JSON or breaks the schema, which
    includes an assigned release of the reserved 0.0.0 (also refused explicitly
    below, so the clearer message wins).
    """
    gates_path = Path(path) if path is not None else GATES_PATH
    document = json.loads(gates_path.read_text(encoding="utf-8"))
    if isinstance(document, dict) and isinstance(document.get("first_release"), dict):
        first_release = document["first_release"]
        for feature in GATES:
            assigned = first_release.get(feature)
            # Any spelling of zero is the reserved value, not only the text "0.0.0".
            if isinstance(assigned, str) and re.fullmatch(r"0+\.0+\.0+", assigned):
                raise ValueError(
                    f"{gates_path}: first_release.{feature} is the reserved development "
                    f"value {DEVELOPMENT_ENGINE_VERSION}, which is never an assigned release"
                )
    schema = json.loads(GATES_SCHEMA_PATH.read_text(encoding="utf-8"))
    violations = json_schema_subset.find_violations(document, schema)
    if violations:
        detail = "; ".join(f"{violation.path or '/'}: {violation.message}" for violation in violations)
        raise ValueError(f"{gates_path}: {detail}")
    return document


def release_minimum(features: Iterable[str], gates: dict[str, Any] | None = None) -> str:
    """The release-mode minimum engine version for the needed features.

    Takes the later of the features' assigned first releases by integer-component
    comparison. Refuses while a needed gate is null (or unknown, or the set is empty):
    an unassigned gate blocks release export and publishing, so release mode never
    invents a version.
    """
    gates = load_gates() if gates is None else gates
    needed = sorted(set(features))
    unknown = [feature for feature in needed if feature not in GATES]
    if unknown:
        raise ValueError(f"unknown engine gates: {unknown}")
    if not needed:
        raise ValueError("no needed features: release mode needs at least one engine gate")
    releases = []
    for feature in needed:
        assigned = gates["first_release"][feature]
        if assigned is None:
            raise ValueError(
                f"engine gate {feature} has no assigned first release; release mode is "
                "blocked while it is null"
            )
        releases.append(assigned)
    return max(releases, key=parse_version)


def development_minimum() -> str:
    """The development-mode min_engine_version: the reserved 0.0.0."""
    return DEVELOPMENT_ENGINE_VERSION
