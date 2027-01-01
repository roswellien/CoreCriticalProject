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

import check_pack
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

    Raises ValueError when the file is not readable JSON, repeats an object key or
    holds NaN/Infinity (the same reader rules the pack check applies), when an
    assigned release is not a numeric triple or is any spelling of the reserved
    zero release, when a release lacks its commit evidence or a commit lacks its
    release, or when the document breaks the schema.
    """
    gates_path = Path(path) if path is not None else GATES_PATH
    document = json.loads(
        gates_path.read_text(encoding="utf-8"),
        object_pairs_hook=check_pack.reject_duplicate_keys,
        parse_constant=check_pack.reject_non_json_constant,
    )
    if (
        isinstance(document, dict)
        and isinstance(document.get("first_release"), dict)
        and isinstance(document.get("evidence"), dict)
    ):
        first_release = document["first_release"]
        evidence = document["evidence"]
        for feature in GATES:
            assigned = first_release.get(feature)
            feature_evidence = evidence.get(feature)
            commit = (
                feature_evidence.get("commit")
                if isinstance(feature_evidence, dict)
                else None
            )
            if assigned is None:
                # A commit without its release would claim evidence for nothing.
                if commit is not None:
                    raise ValueError(
                        f"{gates_path}: evidence.{feature}.commit is {commit!r} but "
                        f"first_release.{feature} is null; a commit needs its release"
                    )
                continue
            # parse_version refuses anything that is not a numeric triple, so an
            # unknown version format is refused rather than compared loosely.
            components = parse_version(assigned)
            # Any spelling of zero is the reserved value, not only the text "0.0.0".
            if components == (0, 0, 0):
                raise ValueError(
                    f"{gates_path}: first_release.{feature} is the reserved development "
                    f"value {DEVELOPMENT_ENGINE_VERSION}, which is never an assigned release"
                )
            if commit is None:
                raise ValueError(
                    f"{gates_path}: first_release.{feature} is {assigned!r} but "
                    f"evidence.{feature}.commit is null; a release needs its commit"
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
    comparison. Refuses while a needed gate is null (or unknown, or the set is empty),
    and refuses any spelling of the reserved zero release even when the caller passes
    the gates: an unassigned or reserved gate blocks release export and publishing, so
    release mode never invents a version.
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
        # parse_version also refuses a gate that is not a numeric triple, and the
        # reserved zero release is never a real one, whether load_gates read the file
        # or the caller passed the gates in.
        if parse_version(assigned) == (0, 0, 0):
            raise ValueError(
                f"engine gate {feature} is the reserved development value "
                f"{DEVELOPMENT_ENGINE_VERSION}, which is never an assigned release"
            )
        releases.append(assigned)
    return max(releases, key=parse_version)


def development_minimum() -> str:
    """The development-mode min_engine_version: the reserved 0.0.0."""
    return DEVELOPMENT_ENGINE_VERSION
