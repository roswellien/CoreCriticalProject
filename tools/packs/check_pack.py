"""Check an unpacked content pack against contracts 1 and 4 (docs/packs/contracts.md).

Usage, from the repository root:
    python tools/packs/check_pack.py <pack folder> [--native-runtime MW3 --stock-root STOCK]

Prints one line per problem, each starting with its problem code, and exits 1 when
there is any. Stock shares require the native validator and a read-only stock root; other checks
use the pack alone. Whether a visual's
target exists in the game is known only to the runtime (contract 3).
"""

from __future__ import annotations

import hashlib
import json
import argparse
import subprocess
import math
import os
import re
import stat
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import json_schema_subset

REPO_ROOT = Path(__file__).resolve().parents[2]
MANIFEST_SCHEMA_PATH = REPO_ROOT / "docs/packs/schemas/pack-manifest-v3.schema.json"
MANIFEST_NAME = "pack.json"
HUD_SCHEMA_PATH = REPO_ROOT / "docs/packs/schemas/hud-artwork-v1.schema.json"
HUD_PROFILE = "modular-hud-v1"
MAX_HUD_REGISTRY_BYTES = 1_048_576
MAX_HUD_DECODED_BYTES = 536_870_912
MAX_CAMPAIGN_TEXT_BYTES = 1_048_576
MAX_CAMPAIGN_PICTURE_DIMENSION = 1024
COCKPIT_MARKS_SCHEMA_PATH = REPO_ROOT / "docs/packs/schemas/cockpit-marks-v1.schema.json"
# A marks file names at most 64 glass materials, 16 screens and 64 damage materials,
# so a few KiB is plenty; the bound only stops the check from reading a huge file into
# memory.
MAX_COCKPIT_MARKS_BYTES = 65_536

# Contract 1, "Data only": a pack never carries anything that can run.
EXECUTABLE_SUFFIXES = {
    ".bat", ".cmd", ".com", ".dll", ".dylib", ".exe", ".jar", ".js", ".lua", ".msi",
    ".ps1", ".py", ".scr", ".sh", ".so", ".vbs",
}  # fmt: skip
# Names Windows treats as devices whatever their extension, so they can never be files.
WINDOWS_DEVICE_NAME = re.compile(
    r"\A(CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9]|LPT[0-9])\Z", re.IGNORECASE
)
MAX_PATH_LENGTH = 240
# Contract 4: what a visual may dress, and how each kind of target is named.
TARGET_PATTERNS = (
    re.compile(r"\A(mech-model|world):[a-z0-9][a-z0-9_-]{0,31}\Z"),
    re.compile(r"\Amission:[a-z0-9][a-z0-9_-]{0,31}/[0-9]{1,2}\Z"),
    re.compile(r"\Agame:mw3\Z"),
)


@dataclass(frozen=True)
class VisualKind:
    """One row of contract 4's "Kinds and their files" table."""

    # The target kinds ("<target kind>:<name>") a visual of this kind may dress.
    allowed_target_kinds: frozenset[str]
    # The roles the visual's files must hold, and the extra ones it may hold.
    required_roles: frozenset[str]
    optional_roles: frozenset[str]
    # Fields the visual must have besides target, kind and files ("lod", "name").
    required_fields: frozenset[str]
    # Fields the visual must not have, because the kind gives them no meaning.
    forbidden_fields: frozenset[str] = frozenset()


# Contract 4, "Kinds and their files". The manifest schema's kind enum must list
# exactly these kinds; test_example_packs.py checks that the two stay in step.
_GAME_REGISTRY_KIND = VisualKind(
    allowed_target_kinds=frozenset({"game"}),
    required_roles=frozenset({"registry"}),
    optional_roles=frozenset(),
    required_fields=frozenset(),
)
VISUAL_KINDS: dict[str, VisualKind] = {
    "model": VisualKind(
        allowed_target_kinds=frozenset({"mech-model"}),
        required_roles=frozenset({"mesh", "textures"}),
        optional_roles=frozenset({"normals", "materials", "emission"}),
        required_fields=frozenset({"lod"}),
    ),
    "skin": VisualKind(
        allowed_target_kinds=frozenset({"mech-model"}),
        required_roles=frozenset({"textures"}),
        optional_roles=frozenset({"normals"}),
        required_fields=frozenset({"name"}),
    ),
    # Contract 4, "Cockpits": one HD cockpit per mech model, so it has no LOD and no
    # Mech Lab name. "marks" names the glass and screen materials.
    "cockpit": VisualKind(
        allowed_target_kinds=frozenset({"mech-model"}),
        required_roles=frozenset({"mesh", "textures", "marks"}),
        optional_roles=frozenset({"normals", "materials"}),
        required_fields=frozenset(),
        forbidden_fields=frozenset({"lod", "name"}),
    ),
    "environment": VisualKind(
        allowed_target_kinds=frozenset({"world", "mission"}),
        required_roles=frozenset({"registry"}),
        optional_roles=frozenset(),
        required_fields=frozenset(),
    ),
    "ui": _GAME_REGISTRY_KIND,
    "music": _GAME_REGISTRY_KIND,
    "cinematic": _GAME_REGISTRY_KIND,
}


@dataclass(frozen=True)
class Problem:
    code: str
    message: str

    def line(self) -> str:
        return f"{self.code}: {self.message}"


class DuplicateKeyError(ValueError):
    pass


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    # json.loads keeps the last of two equal keys silently. Two readers could then
    # disagree about what the manifest says, so a repeated key is an error.
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise DuplicateKeyError(f"the key {key!r} appears twice")
        result[key] = value
    return result


def _reject_non_json_constant(name: str) -> Any:
    # json.loads accepts NaN, Infinity and -Infinity unless told not to, but they
    # are not JSON: a reader in another language refuses the same file, so the pack
    # check refuses it too (contract 1, manifest rules).
    raise ValueError(f"{name} is not a JSON value")


def path_is_safe(path: str) -> bool:
    """Whether a pack-relative path stays inside the pack on every operating system."""
    if not path or len(path) > MAX_PATH_LENGTH or "\\" in path:
        return False
    for part in path.split("/"):
        if part in ("", ".", ".."):
            return False
        # Windows drops a trailing dot or space, so "a." and "a" would be one file.
        if part.endswith((".", " ")):
            return False
        has_control_character = any(ord(character) < 32 for character in part)
        has_reserved_character = any(character in '<>:"|?*' for character in part)
        if has_control_character or has_reserved_character:
            return False
        name_before_first_dot = part.split(".")[0]
        if WINDOWS_DEVICE_NAME.match(name_before_first_dot):
            return False
    return True


def target_is_well_formed(target: str) -> bool:
    return any(pattern.match(target) for pattern in TARGET_PATTERNS)


def _schema_problems(manifest: Any) -> list[Problem]:
    schema = json.loads(MANIFEST_SCHEMA_PATH.read_text(encoding="utf-8"))
    # Typed bindings have their own closed schema and diagnostic precedence. Let
    # that check report them even when they also fail the legacy binding schema.
    visuals = manifest.get("visuals", []) if isinstance(manifest, dict) else []
    typed_binding_paths = tuple(
        f"/visuals/{index}"
        for index, visual in enumerate(visuals if isinstance(visuals, list) else [])
        if _is_typed_hud(visual)
    )
    # Violation paths join names with a slash and do not escape one inside a name, so
    # an unknown top-level field named "visuals/1" has the same path as the binding
    # visuals[1]. Skip nothing in that case, or the unknown field would go unreported;
    # the manifest is rejected either way.
    top_level_names = manifest if isinstance(manifest, dict) else {}
    if any(name.startswith("visuals/") for name in top_level_names):
        typed_binding_paths = ()
    problems = []
    for violation in json_schema_subset.find_violations(manifest, schema):
        # A violation on the binding itself (a missing field) has the binding's own
        # path; one inside it has that path and a slash before the rest.
        is_inside_typed_binding = any(
            violation.path == binding_path or violation.path.startswith(binding_path + "/")
            for binding_path in typed_binding_paths
        )
        if is_inside_typed_binding:
            continue
        where = violation.path or "/"
        is_unknown_field = violation.keyword == "additionalProperties"
        code = "manifest-unknown-field" if is_unknown_field else "manifest-invalid"
        problems.append(Problem(code, f"{where}: {violation.message}"))
    return problems


def _files_on_disk(pack_folder: Path) -> set[str]:
    found = set()
    for path in pack_folder.rglob("*"):
        if path.is_file():
            relative = path.relative_to(pack_folder).as_posix()
            if relative != MANIFEST_NAME:
                found.add(relative)
    return found


def _file_table_problems(pack_folder: Path, file_table: dict[str, Any]) -> list[Problem]:
    problems = []
    on_disk = _files_on_disk(pack_folder)
    for path in sorted(on_disk - set(file_table)):
        problems.append(Problem("file-undeclared", f"{path} is in the pack but not in files"))
    for path, entry in sorted(file_table.items()):
        if not path_is_safe(path):
            problems.append(Problem("path-unsafe", f"{path} could leave the pack folder"))
            continue
        if Path(path).suffix.lower() in EXECUTABLE_SUFFIXES:
            problems.append(Problem("payload-executable", f"{path} is a program or script"))
        if path not in on_disk:
            problems.append(Problem("file-missing", f"{path} is in files but not in the pack"))
            continue
        # Hash in chunks: a prepared HUD image can be hundreds of MiB.
        size = 0
        digest = hashlib.sha256()
        with (pack_folder / path).open("rb") as content:
            for chunk in iter(lambda: content.read(64 * 1024), b""):
                size += len(chunk)
                digest.update(chunk)
        size_matches = size == entry.get("bytes")
        hash_matches = digest.hexdigest() == entry.get("sha256")
        if not (size_matches and hash_matches):
            problems.append(Problem("file-hash-mismatch", f"{path} differs from its files entry"))
    return problems


def _gameplay_problems(manifest: dict[str, Any], file_table: dict[str, Any]) -> list[Problem]:
    gameplay = manifest.get("gameplay")
    if gameplay is None:
        return []
    root = gameplay["root"]
    if not path_is_safe(root):
        return [Problem("path-unsafe", f"gameplay root {root} could leave the pack folder")]
    # The runtime recognises a mod by its mod.txt; a root without one is not a mod.
    if f"{root}/mod.txt" not in file_table:
        return [Problem("gameplay-root-invalid", f"{root}/mod.txt is not listed in files")]
    return []


def _visual_problems(
    pack_folder: Path, manifest: dict[str, Any], file_table: dict[str, Any]
) -> list[Problem]:
    problems = []
    has_gameplay = "gameplay" in manifest
    # Contract 4: inside one pack a model is keyed by target and lod, a skin by
    # target, name and LOD (no lod covers both); a second binding with an
    # occupied key is a duplicate.
    seen_model_keys: set[tuple[str, Any]] = set()
    seen_skin_keys: set[tuple[str, Any, int]] = set()
    # A cockpit is keyed by its target alone.
    seen_cockpit_targets: set[str] = set()
    has_cockpit_binding = False
    seen_hud_profile = False
    for index, visual in enumerate(manifest.get("visuals", [])):
        is_typed_hud = _is_typed_hud(visual)
        if is_typed_hud:
            binding_problems = _hud_binding_problems(visual, index)
            supported = visual["options"]["hud_profile"] == HUD_PROFILE
            duplicate = supported and seen_hud_profile
            seen_hud_profile = seen_hud_profile or supported
            if binding_problems:
                problems.extend(binding_problems)
                continue
            if duplicate:
                registry = visual["files"]["registry"]
                message = f"visual {index}, {registry}: use only one {HUD_PROFILE} binding"
                problems.append(Problem("visual-duplicate-binding", message))
                continue
        target = visual["target"]
        kind = visual["kind"]
        # The schema's kind enum and VISUAL_KINDS name the same kinds (a test checks
        # it) and the schema check has already run, so this lookup cannot fail.
        kind_rule = VISUAL_KINDS[kind]
        well_formed = target_is_well_formed(target)
        if not well_formed:
            problems.append(Problem("visual-target-invalid", f"visual {index}: {target}"))
        if visual.get("needs_gameplay") and not has_gameplay:
            message = f"visual {index} needs a gameplay payload this pack does not have"
            problems.append(Problem("visual-needs-gameplay", message))
        # The kind-against-target rule needs a well-formed target: a malformed one
        # is already reported as visual-target-invalid, not piled on.
        if well_formed:
            target_kind = target.split(":", 1)[0]
            if target_kind not in kind_rule.allowed_target_kinds:
                message = f"visual {index}: a {kind} cannot dress {target}"
                problems.append(Problem("visual-kind-target-mismatch", message))
        files = visual["files"]
        for role in sorted(kind_rule.required_roles - set(files)):
            message = f"visual {index}: a {kind} needs a {role} file"
            problems.append(Problem("visual-role-missing", message))
        for role in sorted(files):
            if role not in kind_rule.required_roles | kind_rule.optional_roles:
                message = f"visual {index}: {role} is not a file role of a {kind}"
                problems.append(Problem("visual-role-unknown", message))
        for field in sorted(kind_rule.required_fields):
            if field not in visual:
                message = f"visual {index}: a {kind} needs a {field}"
                problems.append(Problem("visual-field-missing", message))
        for field in sorted(kind_rule.forbidden_fields):
            if field in visual:
                message = f"visual {index}: remove {field}; a {kind} does not use it"
                problems.append(Problem("visual-field-forbidden", message))
        if kind == "model":
            key = (target, visual.get("lod"))
            if key in seen_model_keys:
                lod = visual.get("lod")
                message = f"visual {index}: {target} already has a model with lod {lod}"
                problems.append(Problem("visual-duplicate-binding", message))
            seen_model_keys.add(key)
        elif kind == "skin":
            # Contract 4: a skin is keyed by target, name and LOD. A binding
            # without lod occupies both LODs, so it overlaps any other binding
            # of the same target and name, whatever the array order; one repeated
            # binding is reported exactly once.
            name = visual.get("name")
            occupied_lods = (0, 1) if "lod" not in visual else (visual["lod"],)
            repeated = any((target, name, lod) in seen_skin_keys for lod in occupied_lods)
            if repeated:
                message = (
                    f"visual {index}: {target} already has a skin named {name!r} "
                    "on an overlapping LOD"
                )
                problems.append(Problem("visual-duplicate-binding", message))
            for lod in occupied_lods:
                seen_skin_keys.add((target, name, lod))
        elif kind == "cockpit":
            has_cockpit_binding = True
            if target in seen_cockpit_targets:
                message = f"visual {index}: {target} already has a cockpit"
                problems.append(Problem("visual-duplicate-binding", message))
            seen_cockpit_targets.add(target)
        for role, path in sorted(files.items()):
            if path not in file_table:
                message = f"visual {index}, {role}: {path} is not listed in files"
                problems.append(Problem("visual-file-undeclared", message))
        if is_typed_hud:
            # Only the first supported profile reaches registry checks, so its
            # decoded-image budget is also the pack's named-image budget.
            problems += _hud_registry_problems(pack_folder, visual, index, file_table)
        if kind == "cockpit":
            problems += _cockpit_marks_problems(pack_folder, visual, index, file_table)
    # Older runtimes and launchers reject the cockpit kind outright, so a pack that
    # uses it must say which release it needs (contract 4, Cockpits).
    if has_cockpit_binding and "min_engine_version" not in manifest:
        message = "set min_engine_version to the first release that supports cockpit visuals"
        problems.append(Problem("cockpit-min-engine-missing", message))
    return problems


def _is_typed_hud(visual: Any) -> bool:
    # Contract 1, "Typed HUD binding": the option alone selects the typed check, so a
    # binding of another kind that carries it fails the closed schema instead of
    # passing as a legacy binding.
    has_options = isinstance(visual, dict) and isinstance(visual.get("options"), dict)
    return has_options and "hud_profile" in visual["options"]


def _hud_binding_problems(visual: dict[str, Any], index: int) -> list[Problem]:
    files = visual.get("files")
    registry = "(missing registry)"
    if isinstance(files, dict):
        registry = files.get("registry", registry)
    where = f"visual {index}, {registry}"
    if visual["options"]["hud_profile"] != HUD_PROFILE:
        return [Problem("hud-profile-unsupported", f"{where}: use HUD profile {HUD_PROFILE}")]
    manifest_schema = json.loads(MANIFEST_SCHEMA_PATH.read_text(encoding="utf-8"))
    binding_schema = {"$ref": "#/$defs/hud_visual", "$defs": manifest_schema["$defs"]}
    violations = json_schema_subset.find_violations(visual, binding_schema)
    if violations:
        detail = "; ".join(f"{item.path or '/'}: {item.message}" for item in violations)
        return [Problem("hud-binding-invalid", f"{where}: fix the HUD binding ({detail})")]
    return []


def _is_link(path: Path) -> bool:
    """Include Windows junctions, including broken ones, on Python 3.11."""
    if path.is_symlink():
        return True
    if os.name == "nt":
        try:
            attributes = os.lstat(path).st_file_attributes
        except FileNotFoundError:
            return False
        return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    return False


def _refuse_links(pack_folder: Path, relative_path: str, what: str) -> None:
    """Raise ValueError when a file is reached through a link or leaves the pack."""
    path = pack_folder / relative_path
    # Check every component as well as containment: a link inside the pack must
    # not turn an otherwise portable path into a different filesystem root.
    for component in (path, *path.parents):
        if component == pack_folder:
            break
        if _is_link(component):
            raise ValueError(f"replace the {what} link with a regular file inside the pack")
    if not path.resolve().is_relative_to(pack_folder.resolve()):
        raise ValueError(f"keep the {what} inside the pack")


def _hud_image_bytes(
    pack_folder: Path, image: str, *, max_side: int = 8192, what: str = "image"
) -> int | None:
    """Validate only the header and file size; pixels are already hashed in chunks."""
    path = pack_folder / image
    _refuse_links(pack_folder, image, what)
    try:
        metadata = path.stat()
    except FileNotFoundError:
        # Contract 1 already reports file-missing for a declared missing image.
        return None
    if not stat.S_ISREG(metadata.st_mode):
        raise ValueError(f"replace the {what} with a regular file")
    with path.open("rb") as stream:
        header = stream.read(28)
    if len(header) != 28:
        raise ValueError("supply the complete 28-byte MW3H-v1 header")
    magic, width, height, u0, v0, u1, v1 = struct.unpack("<4sII4f", header)
    if magic != b"MW3H":
        raise ValueError("supply an MW3H-v1 image beginning with MW3H")
    if not (1 <= width <= max_side and 1 <= height <= max_side):
        raise ValueError(f"use image width and height from 1 to {max_side}")
    if not (
        all(math.isfinite(value) for value in (u0, v0, u1, v1))
        and 0 <= u0 < u1 <= 1
        and 0 <= v0 < v1 <= 1
    ):
        raise ValueError("use finite UVs with 0 <= u0 < u1 <= 1 and 0 <= v0 < v1 <= 1")
    decoded_bytes = width * height * 4
    if metadata.st_size != 28 + decoded_bytes:
        raise ValueError("supply exactly width * height * 4 pixel bytes after the header")
    return decoded_bytes


def _hud_registry_problems(
    pack_folder: Path, visual: dict[str, Any], index: int, file_table: dict[str, Any]
) -> list[Problem]:
    registry_path = visual["files"]["registry"]
    path = pack_folder / registry_path
    where = f"visual {index}, {registry_path}"
    if registry_path not in file_table or not path_is_safe(registry_path) or not path.is_file():
        return []
    try:
        _refuse_links(pack_folder, registry_path, "registry")
    except (OSError, ValueError) as error:
        # The contract names no separate code for a linked registry; it is a registry
        # the check must not read, so it is reported as an invalid one. An OSError
        # here means a folder on the way to the registry could not be examined.
        return [Problem("hud-registry-invalid", f"{where}: {error}")]
    limit_message = f"{where}: reduce the registry to at most {MAX_HUD_REGISTRY_BYTES} bytes"
    try:
        if path.stat().st_size > MAX_HUD_REGISTRY_BYTES:
            return [Problem("hud-limit-exceeded", limit_message)]
        with path.open("rb") as stream:
            raw = stream.read(MAX_HUD_REGISTRY_BYTES + 1)
        if len(raw) > MAX_HUD_REGISTRY_BYTES:
            return [Problem("hud-limit-exceeded", limit_message)]
        registry = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_non_json_constant,
        )
    except (OSError, ValueError, RecursionError) as error:
        return [Problem("hud-registry-invalid", f"{where}: supply valid UTF-8 JSON ({error})")]
    # Only a version or profile that is present and different is "unsupported", and
    # each is judged on its own: a later registry version may rename the other field.
    # A registry that leaves one out and states nothing unsupported has a bad shape,
    # which the schema check reports.
    states_other_version = False
    states_other_profile = False
    if isinstance(registry, dict):
        if "schema_version" in registry:
            version = registry["schema_version"]
            # bool is a subclass of int, so compare the exact type: true is not version 1.
            states_other_version = type(version) is not int or version != 1
        if "profile" in registry:
            states_other_profile = registry["profile"] != HUD_PROFILE
    if states_other_version or states_other_profile:
        message = f"{where}: use schema_version 1 and profile {HUD_PROFILE}"
        return [Problem("hud-registry-unsupported", message)]
    schema = json.loads(HUD_SCHEMA_PATH.read_text(encoding="utf-8"))
    names = set(schema["$defs"]["artwork_name"]["enum"])
    image_schema = schema["properties"]["artwork"]["items"]["properties"]["image"]
    # Name membership and image spelling are record errors, not registry errors.
    # Keep their string types in the shape check, then use the original rules below.
    schema["$defs"]["artwork_name"] = {"type": "string"}
    schema["properties"]["artwork"]["items"]["properties"]["image"] = {"type": "string"}
    try:
        violations = json_schema_subset.find_violations(registry, schema)
    except RecursionError as error:
        # A registry that parses can still be nested too deeply for the schema walk.
        message = f"{where}: nest the registry less deeply ({error})"
        return [Problem("hud-registry-invalid", message)]
    if violations:
        detail = "; ".join(f"{item.path or '/'}: {item.message}" for item in violations)
        return [Problem("hud-registry-invalid", f"{where}: fix the registry ({detail})")]
    records = registry["artwork"]
    seen_names = set()
    for record in records:
        name = record["name"]
        if name in seen_names:
            message = f"{where}, artwork {name!r}: keep only one record for this name"
            return [Problem("hud-artwork-duplicate", message)]
        seen_names.add(name)
    problems = []
    charged_images = set()
    decoded_total = 0
    for record in sorted(records, key=lambda item: item["name"]):
        name, image = record["name"], record["image"]
        record_where = f"{where}, artwork {name!r}, image {image!r}"
        if name not in names:
            message = f"{record_where}: choose a name from the HUD catalogue"
            problems.append(Problem("hud-name-unknown", message))
            continue
        try:
            if not path_is_safe(image) or json_schema_subset.find_violations(image, image_schema):
                raise ValueError("use a safe pack-relative path ending in lowercase .rgba")
            if image not in file_table:
                raise ValueError("list the image in the manifest files table")
            decoded_bytes = _hud_image_bytes(pack_folder, image)
            if decoded_bytes is None:
                continue
            if file_table[image].get("format") != "MW3H-v1":
                raise ValueError("declare format MW3H-v1 in the image's files entry")
        except (OSError, ValueError) as error:
            problems.append(Problem("hud-resource-invalid", f"{record_where}: {error}"))
            continue
        if image in charged_images:
            continue
        if decoded_total + decoded_bytes > MAX_HUD_DECODED_BYTES:
            message = (
                f"{record_where}: reduce decoded HUD images to at most "
                f"{MAX_HUD_DECODED_BYTES} bytes"
            )
            problems.append(Problem("hud-limit-exceeded", message))
            continue
        charged_images.add(image)
        decoded_total += decoded_bytes
    return problems


def _cockpit_marks_problems(
    pack_folder: Path, visual: dict[str, Any], index: int, file_table: dict[str, Any]
) -> list[Problem]:
    """Check a cockpit's marks file: bounded, link-free, schema-valid, unique slots and
    damage materials marked once.

    The marked names are not matched against the mesh here: "mesh" and "materials" are
    binary prepared-model files. The runtime matches them when it loads the cockpit.
    """
    marks_path = visual["files"].get("marks")
    if marks_path is None:
        # visual-role-missing already reports the absent role.
        return []
    path = pack_folder / marks_path
    where = f"visual {index}, {marks_path}"
    # An undeclared, unsafe or missing file is already reported under its own code.
    if marks_path not in file_table or not path_is_safe(marks_path) or not path.is_file():
        return []
    try:
        _refuse_links(pack_folder, marks_path, "marks file")
        if path.stat().st_size > MAX_COCKPIT_MARKS_BYTES:
            raise ValueError(f"reduce the marks file to at most {MAX_COCKPIT_MARKS_BYTES} bytes")
        with path.open("rb") as stream:
            raw = stream.read(MAX_COCKPIT_MARKS_BYTES + 1)
        if len(raw) > MAX_COCKPIT_MARKS_BYTES:
            raise ValueError(f"reduce the marks file to at most {MAX_COCKPIT_MARKS_BYTES} bytes")
        marks = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_non_json_constant,
        )
    except (OSError, ValueError, RecursionError) as error:
        return [Problem("cockpit-marks-invalid", f"{where}: supply valid marks JSON ({error})")]
    try:
        violations = cockpit_marks_violations(marks)
    except RecursionError as error:
        # Marks that parse can still be nested too deeply for the schema walk.
        return [Problem("cockpit-marks-invalid", f"{where}: nest the marks less deeply ({error})")]
    if violations:
        return [Problem("cockpit-marks-invalid", f"{where}: {violations[0]}")]
    return []


def cockpit_marks_violations(marks: Any) -> list[str]:
    """The cockpit-marks-v1 rules for parsed marks: the schema, then each slot number
    once and each damage material once and never also glass or a screen.

    Returns problem texts without a file location; empty means valid. The mech cockpit
    converter checks its own marks with this, so both tools apply the same rules. Raises
    RecursionError for marks nested too deeply for the schema walk.
    """
    schema = json.loads(COCKPIT_MARKS_SCHEMA_PATH.read_text(encoding="utf-8"))
    violations = json_schema_subset.find_violations(marks, schema)
    if violations:
        detail = "; ".join(f"{item.path or '/'}: {item.message}" for item in violations)
        return [f"fix the marks ({detail})"]
    # JSON Schema cannot say "each slot number once", so check it here.
    seen_slots = set()
    for screen in marks.get("screens", []):
        slot = screen["slot"]
        if slot in seen_slots:
            return [f"screen slot {slot} appears more than once"]
        seen_slots.add(slot)
    # Damage materials: each once, and never also glass or a screen (a damage
    # batch is hidden at rest, so it cannot also be drawn as one of those).
    screen_materials = {screen["material"] for screen in marks.get("screens", [])}
    glass_or_screen = set(marks["glass"]) | screen_materials
    seen_damage = set()
    for entry in marks.get("damage", []):
        material = entry["material"]
        if material in seen_damage:
            return [f"damage material {material!r} appears more than once"]
        if material in glass_or_screen:
            return [f"damage material {material!r} is also marked as glass or a screen"]
        seen_damage.add(material)
    return []


def _named_overlay_problems(
    pack_folder: Path, manifest: dict[str, Any], file_table: dict[str, Any]
) -> list[Problem]:
    """Validate additive gameplay-root records, never visual-only payloads."""
    gameplay = manifest.get("gameplay")
    if not gameplay or not path_is_safe(gameplay["root"]):
        return []
    root = gameplay["root"]
    relative = f"{root}/zbd/named-overlays.json"
    path = pack_folder / relative
    try:
        _refuse_links(pack_folder, relative, "named registry")
        if not path.exists():
            return []
        if relative not in file_table:
            raise ValueError("declare the named registry in files")
        if path.stat().st_size > 1_048_576:
            raise ValueError("registry exceeds 1 MiB")
        with path.open("rb") as stream:
            raw = stream.read(1_048_577)
        if len(raw) > 1_048_576:
            raise ValueError("registry exceeds 1 MiB")
        registry = json.loads(raw.decode("utf-8"), object_pairs_hook=_reject_duplicate_keys,
                              parse_constant=_reject_non_json_constant)
        schema = json.loads((REPO_ROOT / "docs/packs/schemas/named-overlays-v1.schema.json").read_text(encoding="utf-8"))
        violations = json_schema_subset.find_violations(registry, schema)
        if violations:
            raise ValueError(f"{violations[0].path}: {violations[0].message}")
        total = 0
        for kind in ("sounds", "images"):
            names: set[str] = set()
            for record in registry[kind]:
                if record["name"] in names:
                    raise ValueError(f"duplicate {kind} name {record['name']}")
                names.add(record["name"])
                resource = record["file"]
                sound = kind == "sounds"
                suffix = ".wav" if sound else ".zimg"
                if not path_is_safe(resource) or Path(resource).suffix != suffix:
                    raise ValueError(f"unsafe or wrong-extension {kind} resource")
                declared = f"{root}/{resource}"
                if declared not in file_table:
                    raise ValueError(f"declare {declared} in files")
                _refuse_links(pack_folder, declared, "named media")
                media = pack_folder / declared
                metadata = media.stat()
                if not stat.S_ISREG(metadata.st_mode):
                    raise ValueError("named media must be a regular file")
                size = metadata.st_size
                limit = 8 * 1024 * 1024 if sound else 16 + 1024 * 1024 * 3 + 512
                if size > limit:
                    raise ValueError("named media exceeds its file byte limit")
                total += size
                if total > 64 * 1024 * 1024:
                    raise ValueError("named media exceeds 64 MiB per registry")
                with media.open("rb") as stream:
                    header = stream.read(44 if sound else 16)
                    if len(header) != (44 if sound else 16):
                        raise ValueError("truncated named media header")
                    if sound:
                        (riff, riff_size, wave, fmt, fmt_size, codec, channels, rate,
                         byte_rate, align, bits, data, samples) = struct.unpack("<4sI4s4sIHHIIHH4sI", header)
                        if not (riff == b"RIFF" and wave == b"WAVE" and fmt == b"fmt " and
                                fmt_size == 16 and codec == 1 and data == b"data" and
                                channels in (1, 2) and bits in (8, 16) and 8000 <= rate <= 48000 and
                                align == channels * (bits // 8) and byte_rate == rate * align and
                                samples > 0 and samples % align == 0 and
                                size == 44 + samples and riff_size == size - 8):
                            raise ValueError("supply a canonical exact-size PCM WAV")
                    else:
                        flags, width, height, _, palette, stretch = struct.unpack("<IHHIHH", header)
                        if not (flags & 1 and not flags & ~15 and 1 <= width <= 1024 and
                                1 <= height <= 1024 and palette <= 256 and stretch <= 3):
                            raise ValueError("invalid zimg dimensions, flags, palette or stretch")
                        pixels = width * height
                        needed = 16 + pixels * (1 if palette else 2) + (pixels if flags & 8 else 0) + palette * 2
                        if size != needed:
                            raise ValueError("supply exact zimg pixels, alpha and inline palette")
                        if palette:
                            indices = stream.read(pixels)
                            if len(indices) != pixels or max(indices) >= palette:
                                raise ValueError("zimg pixel index exceeds its inline palette")
    except (OSError, ValueError, RecursionError) as error:
        return [Problem("named-overlay-invalid", f"{relative}: {error}")]
    return []

def _stock_share_problems(pack_folder: Path, manifest: dict[str, Any], file_table: dict[str, Any],
                          native_runtime: Path | None, stock_root: Path | None) -> list[Problem]:
    gameplay = manifest.get("gameplay")
    if not gameplay or not path_is_safe(gameplay["root"]):
        return []
    relative = f"{gameplay['root']}/zbd/mech-stock-shares.json"
    try:
        _refuse_links(pack_folder, relative, "stock shares")
        if not (pack_folder / relative).exists():
            return []
        if relative not in file_table:
            raise ValueError("declare the stock share registry in files")
        if native_runtime is None or stock_root is None:
            raise ValueError("stock shares require --native-runtime and --stock-root; resolution not verified")
        command = [str(native_runtime.resolve()), "--check-stock-shares",
                   str((pack_folder / gameplay["root"]).resolve()), "--install", str(stock_root.resolve())]
        result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=60)
        output = result.stdout + result.stderr
        if result.returncode or "stock-shares-v1: valid" not in output.splitlines():
            raise ValueError("native stock share validation refused: " + output[-4000:].strip())
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        return [Problem("stock-share-invalid", f"{relative}: {error}")]
    return []


def _read_bounded_utf8_text(
    pack_folder: Path, relative: str, limit: int, what: str
) -> str | None:
    """Read a regular non-link UTF-8 text file up to `limit` bytes, stripping one UTF-8 BOM."""
    _refuse_links(pack_folder, relative, what)
    path = pack_folder / relative
    try:
        metadata = path.stat()
    except FileNotFoundError:
        return None
    if not stat.S_ISREG(metadata.st_mode):
        raise ValueError(f"replace the {what} with a regular file")
    if metadata.st_size > limit:
        raise ValueError(f"reduce the {what} to at most {limit} bytes")
    with path.open("rb") as stream:
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise ValueError(f"reduce the {what} to at most {limit} bytes")
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    return raw.decode("utf-8")


def _campaign_picture_path_valid(value: str) -> bool:
    if not value or any(ord(character) < 32 or ord(character) == 127 for character in value):
        return False
    if not path_is_safe(value):
        return False
    extension = ".rgba"
    if len(value) <= len(extension) or not value.endswith(extension):
        return False
    return value[-len(extension) - 1] != "/"


def _campaign_manifest_key(
    root_prefix: str, campaign_rel: str, file_table: dict[str, Any]
) -> str | None:
    """The manifest's name for a campaign= file, or None when the manifest doesn't list it.

    The game also opens "./camp.txt", "sub\\camp.txt" and, on Windows, "CAMP.TXT", so those
    spellings must not hide a campaign from the picture check.
    """
    parts = [part for part in campaign_rel.replace("\\", "/").split("/") if part not in ("", ".")]
    wanted = (root_prefix + "/".join(parts)).lower()
    for key in file_table:
        if key.lower() == wanted and path_is_safe(key):
            return key
    return None


def _campaign_picture_problems(
    pack_folder: Path, manifest: dict[str, Any], file_table: dict[str, Any]
) -> list[Problem]:
    """Validate each campaign's picture= entry in a gameplay pack."""
    gameplay = manifest.get("gameplay")
    if not gameplay or not path_is_safe(gameplay["root"]):
        return []
    root = gameplay["root"]
    mod_txt_key = f"{root}/mod.txt"
    if mod_txt_key not in file_table:
        return []
    try:
        mod_text = _read_bounded_utf8_text(
            pack_folder, mod_txt_key, MAX_CAMPAIGN_TEXT_BYTES, "mod.txt"
        )
    except (OSError, ValueError) as error:
        return [Problem("campaign-picture-invalid", f"{mod_txt_key}: {error}")]
    if mod_text is None:
        return []

    campaigns: list[str] = []
    seen_campaigns: set[str] = set()
    for raw_line in mod_text.split("\n"):
        line = raw_line.strip(" \t\r\n\v\f")
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key.strip(" \t\r\n\v\f").lower() == "campaign":
            campaign_rel = value.strip(" \t\r\n\v\f")
            if campaign_rel and campaign_rel not in seen_campaigns:
                seen_campaigns.add(campaign_rel)
                campaigns.append(campaign_rel)

    problems: list[Problem] = []
    checked_campaigns: set[str] = set()
    for campaign_rel in campaigns:
        campaign_key = _campaign_manifest_key(f"{root}/", campaign_rel, file_table)
        if campaign_key is None or campaign_key in checked_campaigns:
            continue
        checked_campaigns.add(campaign_key)
        try:
            campaign_text = _read_bounded_utf8_text(
                pack_folder, campaign_key, MAX_CAMPAIGN_TEXT_BYTES, "campaign file"
            )
        except (OSError, ValueError) as error:
            problems.append(Problem("campaign-picture-invalid", f"{campaign_key}: {error}"))
            continue
        if campaign_text is None:
            continue

        seen_picture = False
        for line_number, raw_line in enumerate(campaign_text.split("\n"), start=1):
            line = raw_line.strip(" \t\r\n\v\f")
            if not line or line.startswith("#") or "=" not in line:
                continue
            key_text, value_text = line.split("=", 1)
            if key_text.strip(" \t\r\n\v\f").lower() != "picture":
                continue
            where = f"{campaign_key}, line {line_number}"
            if seen_picture:
                problems.append(Problem("campaign-picture-invalid", f"{where}: a second picture= line"))
                continue
            seen_picture = True
            picture_rel = value_text.strip(" \t\r\n\v\f")
            if not picture_rel:
                problems.append(Problem("campaign-picture-invalid", f"{where}: picture= has no value"))
                continue
            if not _campaign_picture_path_valid(picture_rel):
                problems.append(
                    Problem(
                        "campaign-picture-invalid",
                        f"{where}: use a safe relative path ending in lowercase .rgba",
                    )
                )
                continue
            picture_key = f"{root}/{picture_rel}"
            if not path_is_safe(picture_key):
                problems.append(
                    Problem(
                        "campaign-picture-invalid",
                        f"{where}: {picture_key} exceeds pack path rules",
                    )
                )
                continue
            if picture_key not in file_table:
                problems.append(
                    Problem(
                        "campaign-picture-invalid",
                        f"{where}: list {picture_key} in the manifest files table",
                    )
                )
                continue
            try:
                decoded_bytes = _hud_image_bytes(
                    pack_folder,
                    picture_key,
                    max_side=MAX_CAMPAIGN_PICTURE_DIMENSION,
                    what="campaign picture",
                )
                if decoded_bytes is None:
                    # A declared but absent file stays file-missing only.
                    continue
                if file_table[picture_key].get("format") != "MW3H-v1":
                    raise ValueError("declare format MW3H-v1 in the picture's files entry")
            except (OSError, ValueError) as error:
                problems.append(
                    Problem("campaign-picture-invalid", f"{where}, {picture_key}: {error}")
                )
    return problems


def check_pack(pack_folder: Path, *, native_runtime: Path | None = None,
               stock_root: Path | None = None) -> list[Problem]:
    """Every contract 1 and contract 4 problem in a pack; an empty list means valid."""
    manifest_path = pack_folder / MANIFEST_NAME
    if not manifest_path.is_file():
        return [Problem("manifest-invalid", f"no {MANIFEST_NAME}")]
    try:
        text = manifest_path.read_text(encoding="utf-8")
        manifest = json.loads(
            text,
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_non_json_constant,
        )
    except (OSError, ValueError, RecursionError) as error:
        # json.loads raises RecursionError, which is not a ValueError, on a manifest
        # nested too deeply to parse. An unreadable file is an OSError.
        return [Problem("manifest-invalid", str(error))]

    try:
        problems = _schema_problems(manifest)
    except RecursionError as error:
        # A manifest can be shallow enough to parse and still too deep for the schema
        # walk, which uses a few more stack frames per level than the parser does.
        return [Problem("manifest-invalid", str(error))]
    if problems:
        # The later checks read fields the schema has just said are wrong or missing.
        return problems
    file_table = manifest["files"]
    problems += _file_table_problems(pack_folder, file_table)
    problems += _gameplay_problems(manifest, file_table)
    problems += _visual_problems(pack_folder, manifest, file_table)
    problems += _named_overlay_problems(pack_folder, manifest, file_table)
    problems += _campaign_picture_problems(pack_folder, manifest, file_table)
    problems += _stock_share_problems(pack_folder, manifest, file_table, native_runtime, stock_root)
    return problems


def main(arguments: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pack_folder", type=Path)
    parser.add_argument("--native-runtime", type=Path)
    parser.add_argument("--stock-root", type=Path)
    options = parser.parse_args(arguments)
    problems = check_pack(options.pack_folder, native_runtime=options.native_runtime,
                          stock_root=options.stock_root)
    for problem in problems:
        print(problem.line())
    if not problems:
        print("valid")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
