"""Campaign pack discovery, validation, build and check handlers for studio_bridge.py.

Loaded directly by exact sibling path from studio_bridge.py after isolated-mode
import paths are configured. This module has no CLI and never writes JSON to
stdout or raises SystemExit on import; studio_bridge.py owns argument parsing,
dispatch and the single-JSON-object stdout contract.
"""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import re
import stat
import subprocess
import tempfile
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
from typing import Any, TypeVar

# Import pack_builder and pack_checker before check_pack because those modules
# ensure tools/packs is on sys.path when invoked outside studio_bridge.py.
import pack_builder
import pack_checker
import check_pack
from editor.core import campaign

MANIFEST_NAME = "pack.json"
# Cap installed manifest and mod.txt reads at 1 MiB so a huge stray file cannot
# exhaust memory during discovery or replacement checks.
MAX_MANIFEST_BYTES = 1024 * 1024
MAX_MOD_TXT_BYTES = 1024 * 1024
MAX_PROJECT_BYTES = 4 * 1024 * 1024

SEMVER_PATTERN = re.compile(r"[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}", re.ASCII)
# Contract 3 standalone mission rule: readerm<n>.zbd with n in 1..99 and no
# leading zero, matched without regard to case.
STANDALONE_MISSION_PATTERN = re.compile(
    r"readerm([1-9][0-9]?)\.zbd", re.IGNORECASE | re.ASCII
)
MISSION_NUMBER_PATTERN = re.compile(r"[1-9][0-9]?", re.ASCII)

_ResultT = TypeVar("_ResultT")


@dataclass(frozen=True)
class _InstalledGameplayPack:
    """An installed schema 3 gameplay pack folder found in the player's library."""

    id: str
    folder: Path
    manifest: dict[str, Any]
    gameplay_root: str
    fingerprint: str


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"the key {key!r} appears twice")
        result[key] = value
    return result


def _reject_non_json_constant(name: str) -> Any:
    raise ValueError(f"{name} is not a JSON value")


def _run_capturing_diagnostics(action: Callable[[], _ResultT]) -> _ResultT:
    """Run tool code while keeping stray stdout/stderr off bridge stdout."""
    diagnostics = io.StringIO()
    try:
        with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
            return action()
    except Exception as error:
        captured = diagnostics.getvalue()
        if captured:
            raise RuntimeError(f"{error}\n{captured}") from error
        raise


def _read_bounded_bytes(path: Path, max_bytes: int, label: str) -> bytes:
    """Read at most max_bytes from a regular file, refusing oversized inputs."""
    with path.open("rb") as stream:
        raw = stream.read(max_bytes + 1)
    if len(raw) > max_bytes:
        raise ValueError(f"{label} exceeds the {max_bytes} byte limit")
    return raw


def _parse_json_object(raw: bytes, label: str) -> dict[str, Any]:
    """Decode strict UTF-8 JSON (accepting a leading BOM) and require an object."""
    text = raw.decode("utf-8").removeprefix("\ufeff")
    parsed = json.loads(
        text,
        object_pairs_hook=_reject_duplicate_keys,
        parse_constant=_reject_non_json_constant,
    )
    if not isinstance(parsed, dict):
        raise ValueError(f"{label} is not a JSON object")
    return parsed


def _load_project(project_path: Path) -> dict[str, Any]:
    """Load a campaign project JSON file without modifying it."""
    path = Path(project_path)
    if not path.is_file():
        raise RuntimeError(f"project: file not found: {path}")
    try:
        raw = _read_bounded_bytes(path, MAX_PROJECT_BYTES, path.name)
        return _parse_json_object(raw, path.name)
    except (OSError, UnicodeDecodeError, ValueError, RecursionError) as error:
        raise RuntimeError(f"project: {error}") from error


def _parse_version(text: Any) -> tuple[int, int, int] | None:
    """Parse a three-part version string for numeric comparison."""
    if not isinstance(text, str) or not SEMVER_PATTERN.fullmatch(text):
        return None
    major, minor, patch = text.split(".")
    return (int(major), int(minor), int(patch))


def _is_regular_non_link_file(path: Path) -> bool:
    if pack_builder._is_link(path):
        return False
    try:
        return stat.S_ISREG(os.lstat(path).st_mode)
    except OSError:
        return False


def _is_real_directory(path: Path) -> bool:
    if pack_builder._is_link(path):
        return False
    try:
        return stat.S_ISDIR(os.lstat(path).st_mode)
    except OSError:
        return False


def _safe_gameplay_dir(pack_folder: Path, gameplay_root: str) -> Path | None:
    """Resolve gameplay_root inside pack_folder, refusing unsafe paths and links."""
    if not isinstance(gameplay_root, str) or not check_pack.path_is_safe(gameplay_root):
        return None
    current = pack_folder
    for part in gameplay_root.split("/"):
        current = current / part
        if not _is_real_directory(current):
            return None
    return current


def _find_child_directory(parent: Path, name: str) -> Path | None:
    """Find a direct real non-link subdirectory matching name without regard to case."""
    target = name.casefold()
    try:
        entries = sorted(parent.iterdir(), key=lambda item: item.name)
    except OSError:
        return None
    for entry in entries:
        if entry.name.casefold() == target and _is_real_directory(entry):
            return entry
    return None


def _world_has_script(gameplay_dir: Path, world: str) -> bool:
    """Return True when <world>.gs exists as a regular non-link file at gameplay root."""
    target = f"{world}.gs".casefold()
    try:
        entries = list(gameplay_dir.iterdir())
    except OSError:
        return False
    for entry in entries:
        if entry.name.casefold() == target and _is_regular_non_link_file(entry):
            return True
    return False


def _standalone_missions(
    gameplay_dir: Path,
    worlds: tuple[str, ...],
) -> tuple[campaign.MapMission, ...]:
    """Scan installed files under contract 3's standalone mission rule.

    Records MapMission with has_script reflecting whether <world>.gs is present so
    campaign validation can distinguish a missing mission file from a missing build
    script, while list_maps exposes only playable missions with has_script=True.
    """
    zbd_dir = _find_child_directory(gameplay_dir, "zbd")
    if zbd_dir is None:
        return ()

    missions: list[campaign.MapMission] = []
    for world in worlds:
        world_dir = _find_child_directory(zbd_dir, world)
        if world_dir is None:
            continue
        has_script = _world_has_script(gameplay_dir, world)
        numbers: set[int] = set()
        try:
            entries = list(world_dir.iterdir())
        except OSError:
            continue
        for entry in entries:
            if not _is_regular_non_link_file(entry):
                continue
            match = STANDALONE_MISSION_PATTERN.fullmatch(entry.name)
            if match is not None:
                numbers.add(int(match.group(1)))
        for number in sorted(numbers):
            missions.append(
                campaign.MapMission(world=world, number=number, has_script=has_script)
            )
    return tuple(missions)


def _source_missions(
    source: dict[str, Any],
    used_worlds: tuple[str, ...],
    gameplay_dir: Path,
) -> tuple[campaign.MapMission, ...]:
    """Return a map pack's standalone missions, dropping any adds.missions marks unused.

    The content report currently lists campaign missions without checking readerm<n>.zbd
    on disk and omits standalone map missions, so on-disk standalone discovery decides
    what exists while adds.missions can still exclude missions the runtime rejected.
    """
    excluded: set[tuple[str, int]] = set()
    adds = source.get("adds", {})
    for item in adds.get("missions", []):
        if item.get("used") is not False:
            continue
        name = item.get("name")
        if not isinstance(name, str) or "/" not in name:
            continue
        world_part, _, number_part = name.partition("/")
        if "/" in number_part or not MISSION_NUMBER_PATTERN.fullmatch(number_part):
            continue
        excluded.add((world_part.casefold(), int(number_part)))

    standalone = _standalone_missions(gameplay_dir, used_worlds)
    if not excluded:
        return standalone
    return tuple(
        mission
        for mission in standalone
        if (mission.world.casefold(), mission.number) not in excluded
    )


def _supports_capability(report: dict[str, Any], capability: str) -> bool:
    """Return True only when report['capabilities'][capability] contains int 1."""
    capabilities = report.get("capabilities")
    if not isinstance(capabilities, dict):
        return False
    versions = capabilities.get(capability)
    if not isinstance(versions, list):
        return False
    # bool is a subclass of int in Python, so require the exact int type.
    return any(type(version) is int and version == 1 for version in versions)


def _read_installed_gameplay_pack(folder: Path) -> _InstalledGameplayPack | None:
    """Read one library subfolder if it is a schema 3 gameplay pack matching its name."""
    if not _is_real_directory(folder):
        return None
    manifest_path = folder / MANIFEST_NAME
    if not _is_regular_non_link_file(manifest_path):
        return None
    try:
        raw = _read_bounded_bytes(manifest_path, MAX_MANIFEST_BYTES, MANIFEST_NAME)
        manifest = _parse_json_object(raw, MANIFEST_NAME)
    except (OSError, UnicodeDecodeError, ValueError, RecursionError):
        return None
    if type(manifest.get("schema_version")) is not int or manifest["schema_version"] != 3:
        return None
    if manifest.get("id") != folder.name:
        return None
    gameplay = manifest.get("gameplay")
    if not isinstance(gameplay, dict) or not isinstance(gameplay.get("root"), str):
        return None
    fingerprint = hashlib.sha256(raw).hexdigest()
    return _InstalledGameplayPack(
        id=folder.name,
        folder=folder,
        manifest=manifest,
        gameplay_root=gameplay["root"],
        fingerprint=fingerprint,
    )


def _scan_gameplay_packs(pack_library: Path) -> dict[str, _InstalledGameplayPack]:
    """List real schema 3 gameplay pack folders directly inside pack_library."""
    if not pack_library.exists() and not pack_builder._is_link(pack_library):
        return {}
    if pack_builder._is_link(pack_library):
        raise RuntimeError(
            f"pack-library: pack library is a symbolic link or junction: {pack_library}"
        )
    if not pack_library.is_dir():
        raise RuntimeError(f"pack-library: not a folder: {pack_library}")

    packs: dict[str, _InstalledGameplayPack] = {}
    try:
        entries = sorted(pack_library.iterdir(), key=lambda item: item.name)
    except OSError as error:
        raise RuntimeError(f"pack-library: could not read {pack_library}: {error}") from error

    for entry in entries:
        installed = _read_installed_gameplay_pack(entry)
        if installed is not None:
            packs[installed.id] = installed
    return packs


def _run_report(
    runtime: Path,
    install: Path,
    write_dir: Path,
    pack_library: Path,
) -> dict[str, Any]:
    """Ask the runtime for a content report and validate it via pack_checker."""
    prefix = f"runtime: {pack_checker.REPORT_UNREADABLE_MESSAGE}"
    try:
        output_text = pack_checker.run_content_report(
            Path(runtime), Path(install), write_dir, pack_library
        )
    except subprocess.TimeoutExpired as error:
        raise RuntimeError(
            f"{prefix}: the runtime did not answer within "
            f"{pack_checker.RUNTIME_TIMEOUT_SECONDS} seconds"
        ) from error
    except FileNotFoundError as error:
        raise RuntimeError(f"{prefix}: no runtime found: {runtime}") from error
    except OSError as error:
        raise RuntimeError(f"{prefix}: the runtime could not be started: {error}") from error
    except pack_checker.RuntimeFailedError as error:
        raise RuntimeError(f"{prefix}: {error}") from error
    except pack_checker.ReportUnreadableError as error:
        raise RuntimeError(f"{prefix}: {error}") from error

    try:
        return pack_checker.parse_report(output_text)
    except pack_checker.ReportUnreadableError as error:
        raise RuntimeError(f"{prefix}: {error}") from error


def _write_ia_ticks(write_dir: Path, pack_ids: list[str]) -> None:
    """Write campaigns/ia/mods.txt inside a temporary write directory with LF endings."""
    ticks_path = write_dir / "campaigns" / "ia" / "mods.txt"
    ticks_path.parent.mkdir(parents=True, exist_ok=True)
    text = "".join(f"mod={pack_id}\n" for pack_id in pack_ids)
    ticks_path.write_bytes(text.encode("utf-8"))


def _looks_like_map_pack(
    candidate: _InstalledGameplayPack,
    gameplay_dir: Path | None,
) -> bool:
    """Return True if an errored pack declares maps in pack.json or world= in mod.txt.

    The runtime omits adds when a pack fails manifest, file-table or mod.txt checks, so
    this keeps broken map packs visible as unusable instead of misreporting them missing.
    """
    provides = candidate.manifest.get("provides")
    if isinstance(provides, dict):
        provided_maps = provides.get("maps")
        if isinstance(provided_maps, list) and len(provided_maps) > 0:
            return True

    if gameplay_dir is None:
        return False
    mod_txt = gameplay_dir / "mod.txt"
    if not _is_regular_non_link_file(mod_txt):
        return False
    try:
        _read_bounded_bytes(mod_txt, MAX_MOD_TXT_BYTES, "mod.txt")
        rows = pack_builder._mod_file_rows(mod_txt)
    except (OSError, UnicodeDecodeError, ValueError):
        return False
    return any(key == "world" and bool(value) for key, value in rows)


def _discover_installed_packs(
    runtime: Path,
    install: Path,
    pack_library: Path,
) -> tuple[list[campaign.InstalledMapPack], dict[str, list[str]], bool, bool, bool]:
    """Discover installed map packs, world ownership and runtime capability support.

    Returns the map packs, the world owners map, whether the runtime reports the
    campaign-card-keys capability, whether it reports campaign-branches, and whether
    the runtime was actually asked (False when the pack library holds no gameplay
    packs, so the game is not started for nothing and its silence means nothing).
    """
    library = Path(pack_library)
    candidates = _scan_gameplay_packs(library)
    if not candidates:
        # An empty or missing library has no installed gameplay packs, so avoid
        # spawning the runtime unnecessarily; nothing was asked of the game.
        return [], {}, False, False, False

    install_dir = Path(install)
    if not install_dir.is_dir():
        raise RuntimeError(f"install: no game folder at {install_dir}")

    # pack_checker.run_content_report writes its stdout/stderr capture files beside
    # write_dir, so write_dir must live inside a fresh temporary directory.
    with tempfile.TemporaryDirectory(
        prefix="mw3campaign-report-", ignore_cleanup_errors=True
    ) as temporary:
        write_dir = Path(temporary) / "write-dir"
        _write_ia_ticks(write_dir, sorted(candidates))
        report = _run_report(runtime, install_dir, write_dir, library)

    card_keys_supported = _supports_capability(report, campaign.CARD_KEYS_CAPABILITY)
    branches_supported = _supports_capability(report, campaign.BRANCHES_CAPABILITY)

    # Record every usable source declaring each world (casefolded). write_dir is a
    # fresh temporary folder, so this checks packs in pack_library only; player mods
    # in the real profile are left to the runtime's own refusal at start.
    world_owners: dict[str, list[str]] = {}
    for source in report.get("sources", []):
        if not source.get("used"):
            continue
        source_id = source.get("id", "")
        for item in source.get("adds", {}).get("maps", []):
            if item.get("kind") == "world" and item.get("used") is not False:
                world_name = item.get("name", "")
                if world_name:
                    bucket = world_owners.setdefault(world_name.casefold(), [])
                    if source_id and source_id not in bucket:
                        bucket.append(source_id)

    map_packs: list[campaign.InstalledMapPack] = []
    for source in report.get("sources", []):
        if source.get("origin") != "pack":
            continue
        pack_id = source.get("id")
        if pack_id not in candidates:
            continue

        candidate = candidates[pack_id]
        gameplay_dir = _safe_gameplay_dir(candidate.folder, candidate.gameplay_root)
        error_problems = [
            problem
            for problem in source.get("problems", [])
            if problem.get("severity") == "error"
        ]
        world_items = [
            item
            for item in source.get("adds", {}).get("maps", [])
            if item.get("kind") == "world"
        ]
        source_rejected = not source.get("used") or bool(error_problems)
        if not world_items and not (
            source_rejected and _looks_like_map_pack(candidate, gameplay_dir)
        ):
            continue

        seen_worlds: set[str] = set()
        used_worlds_list: list[str] = []
        for item in world_items:
            if item.get("used") is False:
                continue
            world_name = item.get("name", "")
            if world_name and world_name.casefold() not in seen_worlds:
                seen_worlds.add(world_name.casefold())
                used_worlds_list.append(world_name)
        used_worlds = tuple(used_worlds_list)

        if gameplay_dir is None:
            usable = False
            problem_text = "The map pack's gameplay root is unsafe, linked or missing."
        elif not source.get("used") or error_problems:
            usable = False
            messages = [
                pack_checker._printable_message(problem["message"])
                for problem in error_problems
            ]
            problem_text = "; ".join(messages) or "The runtime left this map pack out."
        elif not used_worlds:
            usable = False
            problem_text = "The runtime left this map pack's worlds out."
        else:
            usable = True
            problem_text = ""

        if usable and gameplay_dir is not None:
            missions = _source_missions(source, used_worlds, gameplay_dir)
        else:
            missions = ()

        shown_name = source.get("name") or candidate.manifest.get("name") or pack_id
        shown_version = source.get("version") or candidate.manifest.get("version") or ""
        map_packs.append(
            campaign.InstalledMapPack(
                id=pack_id,
                name=str(shown_name),
                version=str(shown_version),
                fingerprint=candidate.fingerprint,
                folder=candidate.folder,
                usable=usable,
                problem=problem_text,
                worlds=used_worlds,
                missions=missions,
            )
        )

    return map_packs, world_owners, card_keys_supported, branches_supported, True


def _check_replacement_safety(pack_id: str, pack_library: Path) -> None:
    """Refuse when pack_library already holds a non-campaign pack with this ID."""
    if not pack_library.exists() and not pack_builder._is_link(pack_library):
        return
    if pack_builder._is_link(pack_library):
        raise RuntimeError(
            f"pack-library: pack library is a symbolic link or junction: {pack_library}"
        )
    if not pack_library.is_dir():
        raise RuntimeError(f"pack-library: not a folder: {pack_library}")

    target_fold = pack_id.casefold()
    try:
        entries = list(pack_library.iterdir())
    except OSError as error:
        raise RuntimeError(f"pack-library: could not read {pack_library}: {error}") from error

    for existing in entries:
        if existing.name.casefold() != target_fold:
            continue
        if not _is_real_directory(existing):
            raise RuntimeError(
                f"pack: an installed entry named '{existing.name}' is not a campaign "
                "pack and would be replaced"
            )
        installed = _read_installed_gameplay_pack(existing)
        if installed is None:
            raise RuntimeError(
                f"pack: an installed pack named '{existing.name}' has no campaign= row "
                "in mod.txt and would be replaced"
            )
        gameplay_dir = _safe_gameplay_dir(installed.folder, installed.gameplay_root)
        if gameplay_dir is None:
            raise RuntimeError(
                f"pack: an installed pack named '{existing.name}' has no readable "
                "campaign= row in mod.txt and would be replaced"
            )
        mod_txt = gameplay_dir / "mod.txt"
        if not _is_regular_non_link_file(mod_txt):
            raise RuntimeError(
                f"pack: an installed pack named '{existing.name}' has no mod.txt with "
                "a campaign= row and would be replaced"
            )
        try:
            _read_bounded_bytes(mod_txt, MAX_MOD_TXT_BYTES, "mod.txt")
            rows = pack_builder._mod_file_rows(mod_txt)
        except (OSError, UnicodeDecodeError, ValueError) as error:
            raise RuntimeError(
                f"pack: could not read installed mod.txt for '{existing.name}': {error}"
            ) from error
        has_campaign_row = any(key == "campaign" and bool(value) for key, value in rows)
        if not has_campaign_row:
            raise RuntimeError(
                f"pack: an installed pack named '{existing.name}' has no campaign= row "
                "in mod.txt and would be replaced"
            )


def _resolve_dependencies(
    manifest: dict[str, Any],
    pack_library: Path,
) -> list[tuple[str, Path]]:
    """Verify every non-optional dependency is installed at min_version or newer."""
    pack_id = manifest["id"]
    dependencies = manifest.get("dependencies")
    if not isinstance(dependencies, list) or not dependencies:
        raise RuntimeError("pack: campaign pack manifest must declare its map dependencies")

    exact_children: dict[str, Path] = {}
    if pack_library.exists() or pack_builder._is_link(pack_library):
        if pack_builder._is_link(pack_library):
            raise RuntimeError(
                f"pack-library: pack library is a symbolic link or junction: {pack_library}"
            )
        if not pack_library.is_dir():
            raise RuntimeError(f"pack-library: not a folder: {pack_library}")
        try:
            for entry in pack_library.iterdir():
                exact_children[entry.name] = entry
        except OSError as error:
            raise RuntimeError(
                f"pack-library: could not read {pack_library}: {error}"
            ) from error

    resolved: list[tuple[str, Path]] = []
    seen_ids: set[str] = set()
    for dependency in dependencies:
        dep_id = dependency["id"]
        is_optional = bool(dependency.get("optional", False))
        min_version_text = dependency.get("min_version")
        if dep_id == pack_id:
            raise RuntimeError(f"dependencies: campaign '{pack_id}' cannot depend on itself")
        if dep_id in seen_ids:
            continue

        dep_folder = exact_children.get(dep_id)
        installed = _read_installed_gameplay_pack(dep_folder) if dep_folder is not None else None
        if installed is None:
            if is_optional:
                continue
            raise RuntimeError(
                f"dependencies: required map pack '{dep_id}' is not installed in the "
                "pack library"
            )

        if min_version_text is not None:
            installed_version_text = installed.manifest.get("version")
            installed_version = _parse_version(installed_version_text)
            required_version = _parse_version(min_version_text)
            if (
                installed_version is None
                or required_version is None
                or installed_version < required_version
            ):
                if is_optional:
                    continue
                raise RuntimeError(
                    f"dependencies: map pack '{dep_id}' is version "
                    f"{installed_version_text!r}, but at least {min_version_text!r} "
                    "is required"
                )

        try:
            pack_checker._reject_unsafe_entries(installed.folder)
        except pack_checker.UnsafePackError as error:
            raise RuntimeError(f"dependencies: {error}") from error

        seen_ids.add(dep_id)
        resolved.append((dep_id, installed.folder))

    return resolved


def _parse_needs_id(value: str) -> str:
    """Return the mod ID from a mod.txt needs= value, stripping any trailing version.

    Matches runtime mod_parse: the last space/tab-separated word is a version when it
    starts with an ASCII digit, or 'v'/'V' followed by an ASCII digit.
    """
    stripped = value.strip()
    if not stripped:
        return ""
    last_sep = max(stripped.rfind(" "), stripped.rfind("\t"))
    if last_sep < 0:
        return stripped
    last_word = stripped[last_sep + 1 :]
    starts_with_digit = bool(last_word) and last_word[0].isascii() and last_word[0].isdigit()
    starts_with_v_digit = (
        len(last_word) > 1
        and last_word[0] in ("v", "V")
        and last_word[1].isascii()
        and last_word[1].isdigit()
    )
    if starts_with_digit or starts_with_v_digit:
        return stripped[:last_sep].strip()
    return stripped


def _installed_world_owners(
    pack_library: Path,
    *,
    exclude_pack_id: str,
) -> dict[str, list[str]]:
    """Map each casefolded world name to installed gameplay pack IDs declaring world=.

    Uses bounded plain file reads with link guards and skips unreadable packs so one
    damaged unrelated pack does not block checking other campaigns. Excludes the
    campaign's own installed older copy because installing the checked pack replaces it.
    """
    owners: dict[str, list[str]] = {}
    exclude_fold = exclude_pack_id.casefold()
    for installed in _scan_gameplay_packs(pack_library).values():
        if installed.id.casefold() == exclude_fold:
            continue
        gameplay_dir = _safe_gameplay_dir(installed.folder, installed.gameplay_root)
        if gameplay_dir is None:
            continue
        mod_txt = gameplay_dir / "mod.txt"
        if not _is_regular_non_link_file(mod_txt):
            continue
        try:
            _read_bounded_bytes(mod_txt, MAX_MOD_TXT_BYTES, "mod.txt")
            rows = pack_builder._mod_file_rows(mod_txt)
        except (OSError, UnicodeDecodeError, ValueError):
            continue
        for key, value in rows:
            if key == "world" and value:
                bucket = owners.setdefault(value.casefold(), [])
                if installed.id not in bucket:
                    bucket.append(installed.id)
    return owners


def _require_mission_files(
    pack_folder: Path,
    manifest: dict[str, Any],
    dependencies: list[tuple[str, Path]],
    pack_library: Path,
) -> None:
    """Refuse a campaign missing scripts, mission files, needs= rows or unique worlds.

    The content report checks only that a campaign's worlds exist and does not model
    --entry-play's needs= mounting or conflicting world= declarations in pack_library.
    The game leaves the campaign out at start when any of these fail, so check them here.
    """
    available: dict[tuple[str, int], tuple[str, campaign.MapMission]] = {}
    for dep_id, dep_folder in dependencies:
        installed = _read_installed_gameplay_pack(dep_folder)
        gameplay_dir = (
            _safe_gameplay_dir(installed.folder, installed.gameplay_root) if installed else None
        )
        if gameplay_dir is None:
            continue
        dep_mod_txt = gameplay_dir / "mod.txt"
        if not _is_regular_non_link_file(dep_mod_txt):
            continue
        _read_bounded_bytes(dep_mod_txt, MAX_MOD_TXT_BYTES, "mod.txt")
        mod_rows = pack_builder._mod_file_rows(dep_mod_txt)
        worlds = tuple(value for key, value in mod_rows if key == "world" and value)
        for mission in _standalone_missions(gameplay_dir, worlds):
            available[(mission.world.casefold(), mission.number)] = (dep_id, mission)

    campaign_root = _safe_gameplay_dir(pack_folder, manifest["gameplay"]["root"])
    if campaign_root is None:
        raise RuntimeError("pack: the campaign pack's gameplay root is unsafe or missing")
    campaign_mod_txt = campaign_root / "mod.txt"
    if not _is_regular_non_link_file(campaign_mod_txt):
        raise RuntimeError("pack: the campaign pack has no readable mod.txt")
    _read_bounded_bytes(campaign_mod_txt, MAX_MOD_TXT_BYTES, "mod.txt")
    campaign_mod_rows = pack_builder._mod_file_rows(campaign_mod_txt)
    campaign_files = [
        value for key, value in campaign_mod_rows if key == "campaign" and value
    ]
    if len(campaign_files) != 1 or not check_pack.path_is_safe(campaign_files[0]):
        raise RuntimeError("pack: the campaign pack must name exactly one campaign file")
    campaign_file = campaign_root / campaign_files[0]
    if not _is_regular_non_link_file(campaign_file):
        raise RuntimeError("pack: the campaign pack's campaign file is missing or linked")
    _read_bounded_bytes(campaign_file, MAX_MOD_TXT_BYTES, campaign_files[0])

    needed_ids = {
        needed.casefold()
        for key, value in campaign_mod_rows
        if key == "needs"
        for needed in (_parse_needs_id(value),)
        if needed
    }
    library_world_owners = _installed_world_owners(
        pack_library, exclude_pack_id=manifest["id"]
    )

    campaign_rows = pack_builder._mod_file_rows(campaign_file)
    mission_values = [value for key, value in campaign_rows if key == "mission"]
    problems: list[str] = []
    seen_missing_needs: set[str] = set()
    seen_clashed_worlds: set[str] = set()
    for position, value in enumerate(mission_values, start=1):
        words = value.split()
        if len(words) < 2 or not MISSION_NUMBER_PATTERN.fullmatch(words[1]):
            problems.append(f"Mission {position} has an invalid mission row")
            continue
        world, number = words[0], int(words[1])
        world_fold = world.casefold()
        owners = library_world_owners.get(world_fold, [])
        if len(owners) > 1 and world_fold not in seen_clashed_worlds:
            seen_clashed_worlds.add(world_fold)
            owner_list = ", ".join(owners)
            problems.append(
                f"World '{world}' is declared by more than one installed pack ({owner_list})"
            )
        provided = available.get((world_fold, number))
        if provided is None:
            problems.append(
                f"Mission {position} needs mission {number} of world '{world}', which no "
                "required map pack provides"
            )
        else:
            provider_id, mission = provided
            if not mission.has_script:
                problems.append(
                    f"Mission {position} needs '{world}.gs', which its map pack lacks"
                )
            if provider_id.casefold() not in needed_ids and provider_id not in seen_missing_needs:
                seen_missing_needs.add(provider_id)
                problems.append(
                    f"Map pack '{provider_id}' provides a campaign mission but has no "
                    "needs= row in mod.txt"
                )
    if problems:
        raise RuntimeError("campaign: " + "\n".join(problems))


def _error_summary(problems: list[dict[str, Any]], fallback: str) -> str:
    messages = [
        f"{problem['code']}: {pack_checker._printable_message(problem['message'])}"
        for problem in problems
    ]
    return "; ".join(messages) if messages else fallback


def _check_impl(
    pack: Path,
    runtime: Path,
    install: Path,
    pack_library: Path,
) -> dict[str, Any]:
    """Core campaign pack check implementation (caller captures diagnostics)."""
    try:
        folder_context = pack_checker.pack_folder_argument(str(pack))
        with folder_context as pack_folder:
            pack_checker._reject_unsafe_entries(pack_folder)
            contract_problems = check_pack.check_pack(pack_folder)
            if contract_problems:
                details = "\n".join(problem.line() for problem in contract_problems)
                raise RuntimeError(f"pack: {details}")

            manifest = json.loads(
                (pack_folder / MANIFEST_NAME).read_text(encoding="utf-8")
            )
            pack_id = manifest["id"]
            if "gameplay" not in manifest:
                raise RuntimeError("pack: campaign pack manifest must have a gameplay section")
            if not manifest.get("dependencies"):
                raise RuntimeError(
                    "pack: campaign pack manifest must declare its map dependencies"
                )

            library = Path(pack_library)
            _check_replacement_safety(pack_id, library)
            dependencies = _resolve_dependencies(manifest, library)
            try:
                _require_mission_files(pack_folder, manifest, dependencies, library)
            except (OSError, UnicodeDecodeError, ValueError) as error:
                raise RuntimeError(f"pack: could not read the mission files: {error}") from error

            install_dir = Path(install)
            if not install_dir.is_dir():
                raise RuntimeError(f"install: no game folder at {install_dir}")

            with tempfile.TemporaryDirectory(
                prefix="mw3campaign-check-", ignore_cleanup_errors=True
            ) as temporary:
                temp_root = Path(temporary)
                temp_library = temp_root / "pack-library"
                temp_library.mkdir()
                pack_checker._copy_pack(pack_folder, temp_library / pack_id)
                for dep_id, dep_folder in dependencies:
                    pack_checker._copy_pack(dep_folder, temp_library / dep_id)

                write_dir = temp_root / "write-dir"
                tick_ids = [pack_id] + [dep_id for dep_id, _ in dependencies]
                _write_ia_ticks(write_dir, tick_ids)
                report = _run_report(runtime, install_dir, write_dir, temp_library)
    except (
        pack_checker.InputError,
        pack_checker.UnsafeArchiveError,
        pack_checker.UnsafePackError,
    ) as error:
        raise RuntimeError(f"pack: {error}") from error

    try:
        campaign_source = pack_checker.find_pack_source(report, pack_id)
    except pack_checker.ReportUnreadableError as error:
        raise RuntimeError(
            f"runtime: {pack_checker.REPORT_UNREADABLE_MESSAGE}: {error}"
        ) from error
    if campaign_source is None:
        raise RuntimeError(
            f"runtime: {pack_checker.REPORT_UNREADABLE_MESSAGE}: "
            f"it does not name pack {pack_id}"
        )

    global_errors = [
        problem for problem in report.get("problems", []) if problem.get("severity") == "error"
    ]
    if global_errors:
        raise RuntimeError(
            f"runtime: {_error_summary(global_errors, 'the content report has errors')}"
        )

    for dep_id, _ in dependencies:
        try:
            dep_source = pack_checker.find_pack_source(report, dep_id)
        except pack_checker.ReportUnreadableError as error:
            raise RuntimeError(
                f"runtime: {pack_checker.REPORT_UNREADABLE_MESSAGE}: {error}"
            ) from error
        if dep_source is None:
            raise RuntimeError(
                f"runtime: {pack_checker.REPORT_UNREADABLE_MESSAGE}: "
                f"it does not name dependency {dep_id}"
            )
        dep_errors = [
            problem
            for problem in dep_source.get("problems", [])
            if problem.get("severity") == "error"
        ]
        if not dep_source.get("used") or dep_errors:
            summary = _error_summary(dep_errors, "the runtime left the dependency out")
            raise RuntimeError(f"dependencies: map pack '{dep_id}' failed check: {summary}")

    campaign_errors = [
        problem
        for problem in campaign_source.get("problems", [])
        if problem.get("severity") == "error"
    ]
    if not campaign_source.get("used") or campaign_errors:
        summary = _error_summary(campaign_errors, "the runtime left this campaign pack out")
        raise RuntimeError(f"campaign: {summary}")

    campaigns = campaign_source.get("adds", {}).get("campaigns", [])
    if len(campaigns) != 1:
        raise RuntimeError(
            f"campaign: expected exactly 1 campaign entry in the runtime report, "
            f"found {len(campaigns)}"
        )
    campaign_item = campaigns[0]
    if campaign_item.get("used") is False:
        raise RuntimeError(
            f"campaign: campaign entry '{campaign_item.get('name', pack_id)}' was left "
            "out by the runtime"
        )

    entry = campaign_item["name"]
    report_lines, _errors, _warnings = pack_checker.format_report(report, campaign_source)
    return {
        "ok": True,
        "pack": str(Path(pack).absolute()),
        "entry": entry,
        "message": "\n".join(report_lines),
    }


def list_maps(runtime: Path, install: Path, pack_library: Path) -> dict[str, Any]:
    """List installed map packs, playable missions and runtime capability support."""

    def _run() -> dict[str, Any]:
        packs, _world_owners, card_keys_supported, branches_supported, runtime_queried = (
            _discover_installed_packs(runtime, install, pack_library)
        )
        serialized_packs = [
            {
                "id": pack.id,
                "name": pack.name,
                "version": pack.version,
                "fingerprint": pack.fingerprint,
                "usable": pack.usable,
                "problem": pack.problem,
                # Expose only missions whose world has a build script on disk, matching
                # contract 3's standalone listing rule.
                "missions": [
                    {"world": mission.world, "number": mission.number}
                    for mission in pack.missions
                    if mission.has_script
                ],
            }
            for pack in packs
        ]
        return {
            "ok": True,
            "card_keys_supported": card_keys_supported,
            "branches_supported": branches_supported,
            # Whether the runtime was actually asked; readers treat a missing field as
            # "asked whenever packs were listed", so older replies still work.
            "runtime_queried": runtime_queried,
            "packs": serialized_packs,
        }

    return _run_capturing_diagnostics(_run)


def validate(
    project_path: Path,
    runtime: Path,
    install: Path,
    pack_library: Path,
) -> dict[str, Any]:
    """Validate a campaign project against the currently installed map packs."""

    def _run() -> dict[str, Any]:
        project = _load_project(project_path)
        packs, world_owners, card_keys_supported, branches_supported, runtime_queried = (
            _discover_installed_packs(runtime, install, pack_library)
        )
        problems = campaign.campaign_problems(
            project,
            packs,
            world_owners,
            card_keys_supported=card_keys_supported,
            # Only blame the installed game for lacking campaign-branches when it was
            # really asked; None keeps the branches-unsupported problem out.
            branches_supported=branches_supported if runtime_queried else None,
            project_dir=Path(project_path).parent,
        )
        return {"ok": True, "problems": problems}

    return _run_capturing_diagnostics(_run)


def build(
    project_path: Path,
    output: Path,
    runtime: Path,
    install: Path,
    pack_library: Path,
) -> dict[str, Any]:
    """Validate, compile and runtime-check a campaign pack into output."""

    def _run() -> dict[str, Any]:
        project = _load_project(project_path)
        packs, world_owners, card_keys_supported, branches_supported, _runtime_queried = (
            _discover_installed_packs(runtime, install, pack_library)
        )
        try:
            # Export keeps refusing a branching project when the capability is not
            # confirmed (False, including when the runtime was never asked).
            archive = campaign.build_mw3pack(
                project,
                packs,
                world_owners,
                Path(output),
                card_keys_supported=card_keys_supported,
                branches_supported=branches_supported,
                project_dir=Path(project_path).parent,
            )
        except campaign.CampaignProblemsError as error:
            messages = "\n".join(problem["message"] for problem in error.problems)
            raise RuntimeError(f"campaign: {messages}") from error
        except (
            pack_builder.PackBuildError,
            pack_builder.OutputExistsError,
            pack_builder.UnsafeSourceError,
            OSError,
        ) as error:
            raise RuntimeError(f"build: {error}") from error

        try:
            checked = _check_impl(archive, runtime, install, pack_library)
        except BaseException:
            # Remove the freshly built archive if the post-build runtime check refuses
            # it, so a failed build never leaves an unchecked pack behind.
            archive.unlink(missing_ok=True)
            raise

        notes: list[str] = []
        author = project.get("author", "")
        description = project.get("description", "")
        card_picture = project.get("card_picture", "")
        has_card_text = (isinstance(author, str) and bool(author.strip())) or (
            isinstance(description, str) and bool(description.strip())
        )
        has_card_picture = isinstance(card_picture, str) and bool(card_picture)
        if not card_keys_supported and (has_card_text or has_card_picture):
            notes.append(
                "Card picture, description and author were left out of the campaign file "
                "because this runtime does not report the campaign-card-keys capability; "
                "pack.json still keeps author and description."
            )

        return {
            "ok": True,
            "archive": str(Path(archive).absolute()),
            "entry": checked["entry"],
            "notes": notes,
        }

    return _run_capturing_diagnostics(_run)


def check(
    pack: Path,
    runtime: Path,
    install: Path,
    pack_library: Path,
) -> dict[str, Any]:
    """Check an exported campaign pack against the runtime and installed dependencies."""
    return _run_capturing_diagnostics(
        lambda: _check_impl(pack, runtime, install, pack_library)
    )
