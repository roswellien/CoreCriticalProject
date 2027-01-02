"""Asset-free tests for the campaign compiler and studio_bridge campaign commands.

Authors minimal map packs from scratch in temporary directories and patches
pack_checker.run_content_report with a schema-valid fake runtime report builder so
no original game data or native executable is needed.
"""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path
from typing import Any
from unittest.mock import patch

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
BRIDGE_SCRIPT = MOD_TOOLS_DIR / "studio_bridge.py"

for _import_dir in (str(MOD_TOOLS_DIR), str(REPO_ROOT / "tools" / "packs")):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

import check_pack  # noqa: E402
import fill_file_table  # noqa: E402
import pack_builder  # noqa: E402
import pack_checker  # noqa: E402
import studio_bridge  # noqa: E402
import studio_bridge_campaign  # noqa: E402
from editor.core import campaign  # noqa: E402


def _tree_digest(folder: Path) -> str:
    """Hash every file's relative path and bytes to prove a folder stayed untouched."""
    digest = hashlib.sha256()
    if not folder.exists():
        return digest.hexdigest()
    for path in sorted(folder.rglob("*")):
        if path.is_file():
            digest.update(path.relative_to(folder).as_posix().encode("utf-8"))
            digest.update(b"\x00")
            digest.update(path.read_bytes())
            digest.update(b"\x00")
    return digest.hexdigest()


def _fold_ascii(text: str) -> str:
    """Lowercase ASCII letters only, like the game's byte-wise std::tolower.

    Python's str.lower() also folds non-ASCII letters (U+212A KELVIN SIGN becomes
    "k"), which the game's byte-wise fold never does, so targets are folded here
    with this instead.
    """
    return "".join(chr(ord(ch) + 32) if "A" <= ch <= "Z" else ch for ch in text)


def _parse_campaign_file(
    text: str, *, allow_card_keys: bool = False, allow_branches: bool = False
) -> dict[str, Any]:
    """Small Python copy of runtime/mw3-re/src/mech3/mod_campaign.cpp campaign_parse.

    Tests use this to verify generated campaign text only uses keys the runtime
    accepts; the native runtime remains the authority. With allow_branches, the
    campaign-branches keys are accepted too: `id=` as an extra word on a mission
    line, and `next=` / `branch=<condition> <target>` lines after the mission they
    belong to, where a target is `end` or the id of a strictly later mission.
    """
    accepted_single = {"name", "movie_start", "movie_end", "stock"}
    if allow_card_keys:
        accepted_single = accepted_single | {"author", "description", "picture"}

    branch_conditions = {"secondary_complete", "secondary_failed"}
    mission_id_pattern = re.compile(r"[A-Za-z0-9_-]{1,64}", re.ASCII)

    name = ""
    author = ""
    description = ""
    picture = ""
    missions: list[tuple[str, int]] = []
    mission_ids: list[str] = []
    nexts: list[str | None] = []
    branches: list[dict[str, str]] = []
    seen_single: set[str] = set()
    current_mission = -1

    for line_no, raw in enumerate(text.splitlines(), start=1):
        if line_no == 1:
            raw = raw.removeprefix("\ufeff")
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            raise ValueError(f"line {line_no}: no key=value here")
        key_raw, _, value_raw = line.partition("=")
        key = key_raw.strip().lower()
        value = value_raw.strip()
        if key in accepted_single:
            if not value:
                raise ValueError(f"line {line_no}: no value for {key}=")
            if key != "stock" and key in seen_single:
                raise ValueError(f"line {line_no}: a second {key}= line")
            seen_single.add(key)
            if key == "name":
                name = value
            elif key == "author":
                if len(value.encode("utf-8")) > 80:
                    raise ValueError(f"line {line_no}: author exceeds 80 UTF-8 bytes")
                author = value
            elif key == "description":
                if len(value.encode("utf-8")) > 300:
                    raise ValueError(f"line {line_no}: description exceeds 300 UTF-8 bytes")
                description = value
            elif key == "picture":
                picture = value
        elif key == "mission":
            words = value.split()
            if len(words) < 2 or len(words) > 3:
                raise ValueError(f"line {line_no}: invalid mission= syntax")
            if len(words) == 3 and not (allow_branches and words[2].startswith("id=")):
                raise ValueError(f"line {line_no}: invalid mission= syntax")
            world = words[0]
            if any(ch in "/\\. \t" for ch in world):
                raise ValueError(f"line {line_no}: invalid world name {world!r}")
            if not re.fullmatch(r"[0-9]{1,4}", words[1]):
                raise ValueError(f"line {line_no}: invalid mission number {words[1]!r}")
            number = int(words[1])
            if not (1 <= number <= 99):
                raise ValueError(f"line {line_no}: mission number out of range")
            if len(missions) >= 99:
                raise ValueError(f"line {line_no}: more than 99 missions")
            mission_ids.append(words[2][3:] if len(words) == 3 else "")
            missions.append((world, number))
            nexts.append(None)
            branches.append({})
            current_mission = len(missions) - 1
        elif key == "next":
            if not allow_branches:
                raise ValueError(f"line {line_no}: unknown key {key!r}")
            if current_mission < 0:
                raise ValueError(f"line {line_no}: next= before any mission= line")
            if not value:
                raise ValueError(f"line {line_no}: empty next=")
            words = value.split()
            # The game requires words.size() == 1: a target is one word.
            if len(words) != 1:
                raise ValueError(f"line {line_no}: next= takes exactly one target word")
            if nexts[current_mission] is not None:
                raise ValueError(f"line {line_no}: a second next= for this mission")
            nexts[current_mission] = words[0]
        elif key == "branch":
            if not allow_branches:
                raise ValueError(f"line {line_no}: unknown key {key!r}")
            if current_mission < 0:
                raise ValueError(f"line {line_no}: branch= before any mission= line")
            words = value.split()
            if len(words) != 2:
                raise ValueError(f"line {line_no}: branch= needs a condition and a target")
            condition, target = words
            if condition not in branch_conditions:
                raise ValueError(f"line {line_no}: unknown branch condition {condition!r}")
            if condition in branches[current_mission]:
                raise ValueError(f"line {line_no}: a second branch={condition} for this mission")
            branches[current_mission][condition] = target
        elif key == "op":
            if not value:
                raise ValueError(f"line {line_no}: empty op=")
            # The game resets its pending mission on op=, so a next= or branch= after
            # an op= line belongs to no mission.
            current_mission = -1
        else:
            raise ValueError(f"line {line_no}: unknown key {key!r}")

    if allow_branches:
        seen_ids: set[str] = set()
        for mission_id in mission_ids:
            if not mission_id:
                continue
            if not mission_id_pattern.fullmatch(mission_id):
                raise ValueError(f"invalid mission id {mission_id!r}")
            if _fold_ascii(mission_id) == "end":
                raise ValueError("a mission id must never be 'end'")
            if _fold_ascii(mission_id) in seen_ids:
                raise ValueError(f"duplicate mission id {mission_id!r}")
            seen_ids.add(_fold_ascii(mission_id))
        folded_ids = [
            _fold_ascii(mission_id) if mission_id else "" for mission_id in mission_ids
        ]
        for index in range(len(missions)):
            targets = ([] if nexts[index] is None else [nexts[index]])
            targets.extend(branches[index].values())
            for target in targets:
                folded_target = _fold_ascii(target)
                if folded_target == "end":
                    continue
                if folded_target not in seen_ids:
                    raise ValueError(f"target {target!r} names no mission in the file")
                if folded_ids.index(folded_target) <= index:
                    raise ValueError(f"target {target!r} is not a later mission")

    if not name:
        raise ValueError("no name= line")
    if not missions:
        raise ValueError("no mission= line")
    return {
        "name": name,
        "author": author,
        "description": description,
        "picture": picture,
        "missions": missions,
        "mission_ids": mission_ids,
        "nexts": nexts,
        "branches": branches,
    }


def _rewrite_manifest_files(pack_folder: Path) -> str:
    """Recompute files table in pack.json and return its new SHA-256 fingerprint."""
    manifest_path = pack_folder / "pack.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    table = fill_file_table.build_file_table(pack_folder, {})
    manifest["files"] = {path: table[path] for path in sorted(table)}
    raw = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    manifest_path.write_bytes(raw)
    return hashlib.sha256(raw).hexdigest()


def _install_map_pack(
    pack_library: Path,
    pack_id: str,
    *,
    name: str | None = None,
    version: str = "1.0.0",
    worlds: dict[str, list[int]] | None = None,
    include_script: bool = True,
    include_world_file: bool = True,
    case_variant: bool = False,
    extra_files: dict[str, bytes] | None = None,
) -> tuple[Path, str]:
    """Author and install a tiny schema 3 map pack into pack_library/<pack_id>."""
    if worlds is None:
        worlds = {f"w_{pack_id}": [1]}
    folder = pack_library / pack_id
    mod_dir = folder / "mod"
    mod_dir.mkdir(parents=True, exist_ok=True)

    mod_lines = [
        f"name={name or pack_id}",
        f"version={version}",
        "for=mw3 1.2",
    ]
    for world_name, mission_numbers in worlds.items():
        mod_lines.append(f"world={world_name}")
        zbd_segment = "ZBD" if case_variant else "zbd"
        world_segment = world_name.upper() if case_variant else world_name
        world_dir = mod_dir / zbd_segment / world_segment
        world_dir.mkdir(parents=True, exist_ok=True)
        if include_world_file:
            (world_dir / "gamez.zbd").write_bytes(f"world:{pack_id}:{world_name}".encode("utf-8"))
        for number in mission_numbers:
            filename = f"READERM{number}.ZBD" if case_variant else f"readerm{number}.zbd"
            (world_dir / filename).write_bytes(
                f"mission:{pack_id}:{world_name}:{number}".encode("utf-8")
            )
        if include_script:
            script_name = f"{world_name.upper()}.GS" if case_variant else f"{world_name}.gs"
            (mod_dir / script_name).write_bytes(f"script:{world_name}\n".encode("utf-8"))

    (mod_dir / "mod.txt").write_bytes(("\n".join(mod_lines) + "\n").encode("utf-8"))
    for relative, payload in (extra_files or {}).items():
        target = folder / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(payload)

    manifest = {
        "schema_version": 3,
        "game_id": "mw3",
        "id": pack_id,
        "name": name or f"Map {pack_id}",
        "version": version,
        "gameplay": {"root": "mod"},
        "files": {},
    }
    (folder / "pack.json").write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    fingerprint = _rewrite_manifest_files(folder)
    return folder, fingerprint


def _install_non_campaign_pack(pack_library: Path, pack_id: str, version: str = "1.0.0") -> Path:
    """Install a schema 3 gameplay mech pack (no world= or campaign= rows)."""
    folder = pack_library / pack_id
    mod_dir = folder / "mod"
    mod_dir.mkdir(parents=True, exist_ok=True)
    (mod_dir / "mod.txt").write_bytes(
        (
            f"name=Mech {pack_id}\n"
            f"version={version}\n"
            "for=mw3 1.2\n"
            "mech=sample_mech tech=clan mass=70 class=heavy model=thor title=Sample\n"
        ).encode("utf-8")
    )
    manifest = {
        "schema_version": 3,
        "game_id": "mw3",
        "id": pack_id,
        "name": f"Mech {pack_id}",
        "version": version,
        "gameplay": {"root": "mod"},
        "files": {},
    }
    (folder / "pack.json").write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    _rewrite_manifest_files(folder)
    return folder


class FakeContentReportRuntime:
    """Schema-valid stand-in for pack_checker.run_content_report.

    Inspects the pack library handed to it and produces a contract-3 v1.4 report
    that passes the real pack_checker.parse_report validator.
    """

    def __init__(
        self,
        *,
        allow_card_keys: bool = False,
        allow_branches: bool = False,
        emit_map_missions: bool = False,
        errored_packs: dict[str, str] | None = None,
        unused_campaigns: set[str] | None = None,
        unused_missions: dict[str, set[str]] | None = None,
        noisy_output: bool = False,
    ) -> None:
        self.allow_card_keys = allow_card_keys
        self.allow_branches = allow_branches
        self.emit_map_missions = emit_map_missions
        self.errored_packs = dict(errored_packs or {})
        self.unused_campaigns = set(unused_campaigns or set())
        self.unused_missions = {
            pack_id: {name.casefold() for name in names}
            for pack_id, names in (unused_missions or {}).items()
        }
        self.noisy_output = noisy_output
        self.calls: list[dict[str, Any]] = []

    def __call__(
        self,
        runtime_exe: Path,
        install_dir: Path,
        write_dir: Path,
        pack_library: Path,
    ) -> str:
        if self.noisy_output:
            print("noisy runtime stdout")
            print("noisy runtime stderr", file=sys.stderr)

        pack_library = Path(pack_library)
        write_dir = Path(write_dir)
        ticks_file = write_dir / "campaigns" / "ia" / "mods.txt"
        ticked_ids: list[str] = []
        if ticks_file.is_file():
            for line in ticks_file.read_text(encoding="utf-8").splitlines():
                if line.startswith("mod="):
                    ticked_ids.append(line[4:])

        self.calls.append(
            {
                "runtime_exe": Path(runtime_exe),
                "install_dir": Path(install_dir),
                "write_dir": write_dir,
                "pack_library": pack_library,
                "ticked_ids": ticked_ids,
            }
        )

        # First pass: collect valid worlds from all packs in the library.
        available_worlds: set[str] = set()
        pack_folders = sorted(
            (entry for entry in pack_library.iterdir() if entry.is_dir()),
            key=lambda item: item.name,
        )
        parsed_packs: list[tuple[Path, dict[str, Any], list[tuple[str, str]]]] = []
        for folder in pack_folders:
            manifest_path = folder / "pack.json"
            if not manifest_path.is_file():
                continue
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            if manifest.get("schema_version") != 3:
                continue
            gameplay = manifest.get("gameplay")
            rows: list[tuple[str, str]] = []
            pack_id = manifest.get("id")
            if isinstance(gameplay, dict) and isinstance(gameplay.get("root"), str):
                mod_txt = folder / gameplay["root"] / "mod.txt"
                if mod_txt.is_file():
                    rows = pack_builder._mod_file_rows(mod_txt)
                    if pack_id not in self.errored_packs:
                        for key, value in rows:
                            if key == "world" and self._has_world_file(
                                folder / gameplay["root"], value
                            ):
                                available_worlds.add(value.casefold())
            parsed_packs.append((folder, manifest, rows))

        sources: list[dict[str, Any]] = []
        for folder, manifest, rows in parsed_packs:
            pack_id = manifest["id"]
            gameplay = manifest.get("gameplay")
            gameplay_dir = (
                folder / gameplay["root"]
                if isinstance(gameplay, dict) and isinstance(gameplay.get("root"), str)
                else None
            )
            adds: dict[str, list[dict[str, Any]]] = {}
            problems: list[dict[str, Any]] = []
            used = True

            map_items: list[dict[str, Any]] = []
            mission_items: list[dict[str, Any]] = []
            campaign_items: list[dict[str, Any]] = []

            if pack_id in self.errored_packs:
                # Mirror content_report.cpp: a pack with manifest or mod.txt errors is
                # marked unused and leaves adds empty.
                used = False
                problems.append(
                    {
                        "code": "mod-invalid",
                        "severity": "error",
                        "message": self.errored_packs[pack_id],
                        "file": "mod.txt",
                    }
                )
            else:
                for key, value in rows:
                    if key == "world" and gameplay_dir is not None:
                        world_ok = self._has_world_file(gameplay_dir, value)
                        map_items.append(
                            {"name": value, "kind": "world", "used": used and world_ok}
                        )
                        if not world_ok:
                            problems.append(
                                {
                                    "code": "mod-world-invalid",
                                    "severity": "error",
                                    "message": "A world row has no usable world file.",
                                    "file": "mod.txt",
                                }
                            )
                        elif self.emit_map_missions:
                            rejected = self.unused_missions.get(pack_id, set())
                            for number in self._world_mission_numbers(gameplay_dir, value):
                                mission_name = f"{value}/{number}"
                                mission_used = used and mission_name.casefold() not in rejected
                                mission_items.append(
                                    {"name": mission_name, "used": mission_used}
                                )
                    elif key == "campaign" and gameplay_dir is not None:
                        campaign_path = gameplay_dir / value
                        stem = Path(value).stem
                        entry_name = f"{pack_id}~{stem}"
                        if not campaign_path.is_file():
                            campaign_items.append(
                                {"name": entry_name, "title": manifest["name"], "used": False}
                            )
                            problems.append(
                                {
                                    "code": "mod-campaign-invalid",
                                    "severity": "error",
                                    "message": "Campaign file is missing.",
                                    "file": "mod.txt",
                                }
                            )
                            continue
                        try:
                            parsed = _parse_campaign_file(
                                campaign_path.read_text(encoding="utf-8"),
                                allow_card_keys=self.allow_card_keys,
                                allow_branches=self.allow_branches,
                            )
                        except ValueError as error:
                            campaign_items.append(
                                {"name": entry_name, "title": manifest["name"], "used": False}
                            )
                            problems.append(
                                {
                                    "code": "mod-campaign-invalid",
                                    "severity": "error",
                                    "message": f"Campaign file failed to parse ({error}).",
                                    "file": "mod.txt",
                                }
                            )
                            continue
                        missing_picture = bool(parsed["picture"]) and not (
                            gameplay_dir / parsed["picture"]
                        ).is_file()
                        missing_world = any(
                            world.casefold() not in available_worlds
                            for world, _number in parsed["missions"]
                        )
                        campaign_used = (
                            used
                            and not missing_world
                            and not missing_picture
                            and pack_id not in self.unused_campaigns
                        )
                        if missing_picture:
                            problems.append(
                                {
                                    "code": "mod-campaign-invalid",
                                    "severity": "error",
                                    "message": "Campaign card picture file is missing.",
                                    "file": "mod.txt",
                                }
                            )
                        if missing_world:
                            problems.append(
                                {
                                    "code": "mod-campaign-invalid",
                                    "severity": "error",
                                    "message": "A campaign mission names an unavailable world.",
                                    "file": "mod.txt",
                                }
                            )
                        campaign_items.append(
                            {"name": entry_name, "title": parsed["name"], "used": campaign_used}
                        )
                        for world, number in parsed["missions"]:
                            mission_items.append(
                                {"name": f"{world}/{number}", "used": campaign_used}
                            )

            if map_items:
                adds["maps"] = sorted(map_items, key=lambda item: item["name"])
            if mission_items:
                adds["missions"] = sorted(mission_items, key=lambda item: item["name"])
            if campaign_items:
                adds["campaigns"] = sorted(campaign_items, key=lambda item: item["name"])

            sources.append(
                {
                    "id": pack_id,
                    "name": manifest.get("name", pack_id),
                    "version": manifest.get("version", ""),
                    "origin": "pack",
                    "location": str(folder),
                    "used": used,
                    "counts_for_multiplayer": gameplay_dir is not None,
                    "adds": adds,
                    "ticked_for": ["ia"] if pack_id in ticked_ids else [],
                    "problems": problems,
                }
            )

        report = {
            "report_version": "1.4",
            "game_id": "mw3",
            "runtime_version": "0.0.0-test",
            "sources": sorted(sources, key=lambda item: (item["origin"], item["id"])),
            "problems": [],
        }
        return json.dumps(report)

    @staticmethod
    def _find_dir_ci(parent: Path, name: str) -> Path | None:
        if not parent.is_dir():
            return None
        for entry in parent.iterdir():
            if entry.is_dir() and entry.name.casefold() == name.casefold():
                return entry
        return None

    def _has_world_file(self, gameplay_dir: Path, world: str) -> bool:
        zbd = self._find_dir_ci(gameplay_dir, "zbd")
        world_dir = self._find_dir_ci(zbd, world) if zbd is not None else None
        if world_dir is None:
            return False
        return any(
            entry.is_file() and entry.name.casefold() == "gamez.zbd"
            for entry in world_dir.iterdir()
        )

    def _world_mission_numbers(self, gameplay_dir: Path, world: str) -> list[int]:
        zbd = self._find_dir_ci(gameplay_dir, "zbd")
        world_dir = self._find_dir_ci(zbd, world) if zbd is not None else None
        if world_dir is None:
            return []
        numbers: set[int] = set()
        for entry in world_dir.iterdir():
            if not entry.is_file():
                continue
            match = re.fullmatch(r"readerm([1-9][0-9]?)\.zbd", entry.name, re.IGNORECASE)
            if match is not None:
                numbers.add(int(match.group(1)))
        return sorted(numbers)


@contextlib.contextmanager
def _patch_report_with_capabilities(
    runtime: FakeContentReportRuntime,
    capabilities: Any,
):
    """Patch run_content_report and attach capabilities after real schema validation."""
    real_parse_report = pack_checker.parse_report

    def parse_with_capabilities(text: str) -> dict[str, Any]:
        report = real_parse_report(text)
        report["capabilities"] = capabilities
        return report

    with (
        patch.object(pack_checker, "run_content_report", runtime),
        patch.object(pack_checker, "parse_report", parse_with_capabilities),
    ):
        yield


def _run_bridge_cli(*arguments: str) -> tuple[int, dict[str, Any]]:
    """Run studio_bridge.py under python -I and parse its single JSON stdout line."""
    completed = subprocess.run(
        [sys.executable, "-B", "-I", str(BRIDGE_SCRIPT), *arguments],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=60,
        check=False,
    )
    lines = [line for line in completed.stdout.splitlines() if line.strip()]
    if len(lines) != 1:
        raise AssertionError(
            f"Expected 1 JSON line on stdout, got {len(lines)}: "
            f"stdout={completed.stdout!r}, stderr={completed.stderr!r}"
        )
    payload = json.loads(lines[0])
    if not isinstance(payload, dict):
        raise AssertionError(f"Expected JSON object, got {type(payload).__name__}")
    return completed.returncode, payload


def _make_pack(
    pack_id: str,
    *,
    version: str = "1.0.0",
    fingerprint: str = "a" * 64,
    worlds: tuple[str, ...] = ("alpha",),
    missions: tuple[campaign.MapMission, ...] | None = None,
    usable: bool = True,
    problem: str = "",
) -> campaign.InstalledMapPack:
    if missions is None:
        missions = tuple(campaign.MapMission(world=w, number=1, has_script=True) for w in worlds)
    return campaign.InstalledMapPack(
        id=pack_id,
        name=f"Map {pack_id}",
        version=version,
        fingerprint=fingerprint,
        folder=Path(f"packs/{pack_id}"),
        usable=usable,
        problem=problem,
        worlds=worlds,
        missions=missions,
    )


def _minimal_png_header(width: int, height: int) -> bytes:
    """Build a tiny PNG with only IHDR and IEND for bomb-guard header tests."""

    def chunk(chunk_type: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IEND", b"")


def _sample_project(
    *,
    campaign_id: str = "iron_march",
    title: str = "Iron March",
    version: str = "1.0.0",
    author: str = "Lance Leader",
    description: str = "Three-world custom campaign.",
    missions: list[dict[str, Any]] | None = None,
) -> dict[str, Any]:
    if missions is None:
        missions = [
            {
                "mission_id": "m1",
                "pack_id": "map_a",
                "world": "alpha",
                "mission_number": 1,
                "pack_version": "1.0.0",
                "pack_fingerprint": "a" * 64,
                "next_mission_id": None,
                "branch_conditions": {},
            }
        ]
    return {
        "format": "MW3_CAMPAIGN_V1",
        "campaign_id": campaign_id,
        "campaign_title": title,
        "version": version,
        "author": author,
        "description": description,
        "missions": missions,
    }


class CampaignCompilerTests(unittest.TestCase):
    """Step 1 tests for editor.core.campaign validation and pack compilation."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def _three_map_fixture(
        self,
    ) -> tuple[dict[str, Any], list[campaign.InstalledMapPack], dict[str, list[str]]]:
        pack_a = _make_pack(
            "map_a",
            version="1.2.0",
            fingerprint="1" * 64,
            worlds=("alpha",),
            missions=(
                campaign.MapMission("alpha", 1),
                campaign.MapMission("alpha", 2),
            ),
        )
        pack_b = _make_pack(
            "map_b",
            version="2.0.1",
            fingerprint="2" * 64,
            worlds=("bravo",),
            missions=(
                campaign.MapMission("bravo", 1),
                campaign.MapMission("bravo", 2),
            ),
        )
        pack_c = _make_pack(
            "map_c",
            version="1.10.0",
            fingerprint="3" * 64,
            worlds=("charlie",),
            missions=(campaign.MapMission("charlie", 1),),
        )
        # Mission list deliberately uses map_b twice (1st and 4th) so first-use order
        # deduplication is verified: map_b, map_a, map_c. No mission sets a branch
        # target, so this project exports the plain campaign file on any runtime.
        project = _sample_project(
            campaign_id="tri_sector",
            title="Tri Sector Offensive",
            version="1.4.2",
            author="Campaign Author",
            description="Push through Bravo, Alpha and Charlie.",
            missions=[
                {
                    "mission_id": "m01",
                    "pack_id": "map_b",
                    "world": "bravo",
                    "mission_number": 1,
                    "pack_version": "2.0.1",
                    "pack_fingerprint": "2" * 64,
                    "next_mission_id": None,
                    "branch_conditions": {},
                },
                {
                    "mission_id": "m02",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 2,
                    "pack_version": "1.2.0",
                    "pack_fingerprint": "1" * 64,
                    "next_mission_id": None,
                    "branch_conditions": {},
                },
                {
                    "mission_id": "m03",
                    "pack_id": "map_c",
                    "world": "charlie",
                    "mission_number": 1,
                    "pack_version": "1.10.0",
                    "pack_fingerprint": "3" * 64,
                    "next_mission_id": None,
                    "branch_conditions": {},
                },
                {
                    "mission_id": "m04",
                    "pack_id": "map_b",
                    "world": "bravo",
                    "mission_number": 2,
                    "pack_version": "2.0.1",
                    "pack_fingerprint": "2" * 64,
                    "next_mission_id": None,
                    "branch_conditions": {},
                },
            ],
        )
        owners = {"alpha": ["map_a"], "bravo": ["map_b"], "charlie": ["map_c"]}
        return project, [pack_a, pack_b, pack_c], owners

    def test_three_map_build_passes_check_pack_and_writes_exact_files(self) -> None:
        project, packs, owners = self._three_map_fixture()
        output = self.root / "out"
        archive = campaign.build_mw3pack(
            project, packs, owners, output, card_keys_supported=False
        )
        self.assertEqual(archive, output / "tri_sector-1.4.2.mw3pack")

        unpacked = self.root / "unpacked"
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(unpacked)

        self.assertEqual(check_pack.check_pack(unpacked), [])

        mod_bytes = (unpacked / "mod" / "mod.txt").read_bytes()
        campaign_bytes = (unpacked / "mod" / "tri_sector.txt").read_bytes()
        manifest_bytes = (unpacked / "pack.json").read_bytes()

        # Generated text uses LF line endings and UTF-8 without a BOM.
        for raw in (mod_bytes, campaign_bytes, manifest_bytes):
            self.assertFalse(raw.startswith(b"\xef\xbb\xbf"))
            self.assertNotIn(b"\r", raw)

        expected_mod = (
            "name=Tri Sector Offensive\n"
            "version=1.4.2\n"
            "author=Campaign Author\n"
            "for=mw3 1.2\n"
            "kind=campaign\n"
            "campaign=tri_sector.txt\n"
            "needs=map_b 2.0.1\n"
            "needs=map_a 1.2.0\n"
            "needs=map_c 1.10.0\n"
        )
        self.assertEqual(mod_bytes.decode("utf-8"), expected_mod)
        packs_by_id = {pack.id: pack for pack in packs}
        self.assertEqual(campaign.mod_txt_text(project, packs_by_id), expected_mod)

        expected_campaign = (
            "name=Tri Sector Offensive\n"
            "mission=bravo 1\n"
            "mission=alpha 2\n"
            "mission=charlie 1\n"
            "mission=bravo 2\n"
        )
        self.assertEqual(campaign_bytes.decode("utf-8"), expected_campaign)
        self.assertEqual(campaign.campaign_file_text(project, False), expected_campaign)

        parsed = _parse_campaign_file(expected_campaign, allow_card_keys=False)
        self.assertEqual(parsed["name"], "Tri Sector Offensive")
        self.assertEqual(
            parsed["missions"],
            [("bravo", 1), ("alpha", 2), ("charlie", 1), ("bravo", 2)],
        )

        manifest = json.loads(manifest_bytes.decode("utf-8"))
        self.assertEqual(manifest["id"], "tri_sector")
        self.assertEqual(manifest["name"], "Tri Sector Offensive")
        self.assertEqual(manifest["version"], "1.4.2")
        self.assertEqual(manifest["author"], "Campaign Author")
        self.assertEqual(manifest["description"], "Push through Bravo, Alpha and Charlie.")
        self.assertEqual(manifest["gameplay"], {"root": "mod"})
        self.assertEqual(
            manifest["dependencies"],
            [
                {"id": "map_b", "min_version": "2.0.1"},
                {"id": "map_a", "min_version": "1.2.0"},
                {"id": "map_c", "min_version": "1.10.0"},
            ],
        )
        self.assertEqual(
            manifest["provides"],
            {
                "missions": ["bravo/1", "alpha/2", "charlie/1", "bravo/2"],
                "campaigns": ["Tri Sector Offensive"],
            },
        )

    def test_rebuild_is_byte_identical(self) -> None:
        project, packs, owners = self._three_map_fixture()
        first = campaign.build_mw3pack(
            project, packs, owners, self.root / "out1", card_keys_supported=False
        )
        second = campaign.build_mw3pack(
            project, packs, owners, self.root / "out2", card_keys_supported=False
        )
        self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_needs_and_dependencies_use_installed_version(self) -> None:
        # When project omits recorded pack_version, installed version is written.
        pack_a = _make_pack("map_a", version="2.3.4", fingerprint="1" * 64, worlds=("alpha",))
        project = _sample_project(
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "",
                    "pack_fingerprint": "1" * 64,
                }
            ]
        )
        archive = campaign.build_mw3pack(
            project, [pack_a], {"alpha": ["map_a"]}, self.root / "out", card_keys_supported=False
        )
        with zipfile.ZipFile(archive) as zf:
            mod_text = zf.read("mod/mod.txt").decode("utf-8")
            manifest = json.loads(zf.read("pack.json").decode("utf-8"))
        self.assertIn("needs=map_a 2.3.4\n", mod_text)
        self.assertEqual(manifest["dependencies"], [{"id": "map_a", "min_version": "2.3.4"}])

    def test_every_problem_code_individually(self) -> None:
        base_pack = _make_pack("map_a", version="1.0.0", fingerprint="a" * 64, worlds=("alpha",))
        base_owners = {"alpha": ["map_a"]}
        base_project = _sample_project()
        self.assertEqual(campaign.campaign_problems(base_project, [base_pack], base_owners), [])

        cases: list[
            tuple[
                str,
                dict[str, Any],
                list[campaign.InstalledMapPack],
                dict[str, list[str]],
                str,
                int | None,
            ]
        ] = [
            (
                "campaign-id-bad",
                _sample_project(campaign_id="Bad_ID"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-id-device",
                _sample_project(campaign_id="con"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-id-official",
                _sample_project(campaign_id="mw3"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-id-ia",
                _sample_project(campaign_id="ia"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-id-mp",
                _sample_project(campaign_id="mp"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-id-map-clash",
                _sample_project(campaign_id="map_a"),
                [base_pack],
                base_owners,
                "campaign-id",
                None,
            ),
            (
                "campaign-title-empty",
                _sample_project(title="   "),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-title-slash",
                _sample_project(title="Op / One"),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-title-colon",
                _sample_project(title="Op: One"),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-title-backslash",
                _sample_project(title="Op\\One"),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-title-newline",
                _sample_project(title="Op\nOne"),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-title-long",
                _sample_project(title="A" * 81),
                [base_pack],
                base_owners,
                "campaign-title",
                None,
            ),
            (
                "campaign-version-bad",
                _sample_project(version="1.0"),
                [base_pack],
                base_owners,
                "campaign-version",
                None,
            ),
            (
                "campaign-author-long",
                _sample_project(author="A" * 81),
                [base_pack],
                base_owners,
                "campaign-author",
                None,
            ),
            (
                "campaign-author-newline",
                _sample_project(author="One\nTwo"),
                [base_pack],
                base_owners,
                "campaign-author",
                None,
            ),
            (
                "campaign-description-long",
                _sample_project(description="D" * 2001),
                [base_pack],
                base_owners,
                "campaign-description",
                None,
            ),
            (
                "campaign-description-ctrl",
                _sample_project(description="Bad\x00Desc"),
                [base_pack],
                base_owners,
                "campaign-description",
                None,
            ),
            (
                "campaign-empty",
                _sample_project(missions=[]),
                [base_pack],
                base_owners,
                "campaign-empty",
                None,
            ),
            (
                "mission-id-invalid",
                _sample_project(
                    missions=[{**base_project["missions"][0], "mission_id": "bad id!"}]
                ),
                [base_pack],
                base_owners,
                "mission-id",
                0,
            ),
            (
                "mission-id-duplicate",
                _sample_project(
                    missions=[
                        dict(base_project["missions"][0]),
                        dict(base_project["missions"][0]),
                    ]
                ),
                [base_pack],
                base_owners,
                "mission-id",
                1,
            ),
            (
                "mission-unchosen",
                _sample_project(
                    missions=[{"mission_id": "m1", "pack_id": "map_a"}]
                ),
                [base_pack],
                base_owners,
                "mission-unchosen",
                0,
            ),
            (
                "branch-target-next",
                _sample_project(
                    missions=[{**base_project["missions"][0], "next_mission_id": "missing_m"}]
                ),
                [base_pack],
                base_owners,
                "branch-target",
                0,
            ),
            (
                "branch-condition-unknown",
                _sample_project(
                    missions=[
                        {**base_project["missions"][0], "branch_conditions": {"win": "ghost"}}
                    ]
                ),
                [base_pack],
                base_owners,
                "branch-condition",
                0,
            ),
            (
                "branch-target-self",
                _sample_project(
                    missions=[{**base_project["missions"][0], "next_mission_id": "m1"}]
                ),
                [base_pack],
                base_owners,
                "branch-target",
                0,
            ),
            (
                "branch-target-earlier",
                _sample_project(
                    missions=[
                        dict(base_project["missions"][0]),
                        {**base_project["missions"][0], "mission_id": "m2",
                         "next_mission_id": "m1"},
                    ]
                ),
                [base_pack],
                base_owners,
                "branch-target",
                1,
            ),
            (
                "branch-target-branch-earlier",
                _sample_project(
                    missions=[
                        dict(base_project["missions"][0]),
                        {**base_project["missions"][0], "mission_id": "m2",
                         "branch_conditions": {"on_secondary_failed": "m1"}},
                    ]
                ),
                [base_pack],
                base_owners,
                "branch-target",
                1,
            ),
            (
                "mission-id-end",
                _sample_project(
                    missions=[{**base_project["missions"][0], "mission_id": "end"}]
                ),
                [base_pack],
                base_owners,
                "mission-id",
                0,
            ),
            ("map-missing", base_project, [], {}, "map-missing", 0),
            (
                "map-unusable",
                base_project,
                [_make_pack("map_a", usable=False, problem="bad world")],
                base_owners,
                "map-unusable",
                0,
            ),
            (
                "map-changed-fingerprint",
                base_project,
                [_make_pack("map_a", version="1.0.0", fingerprint="b" * 64)],
                base_owners,
                "map-changed",
                0,
            ),
            (
                "map-changed-version",
                base_project,
                [_make_pack("map_a", version="1.1.0", fingerprint="a" * 64)],
                base_owners,
                "map-changed",
                0,
            ),
            (
                "map-mission-missing",
                base_project,
                [_make_pack("map_a", missions=(campaign.MapMission("alpha", 2),))],
                base_owners,
                "map-mission-missing",
                0,
            ),
            (
                "map-script-missing",
                base_project,
                [
                    _make_pack(
                        "map_a",
                        missions=(campaign.MapMission("alpha", 1, has_script=False),),
                    )
                ],
                base_owners,
                "map-script-missing",
                0,
            ),
            (
                "world-clash",
                base_project,
                [base_pack, _make_pack("map_b", worlds=("alpha",))],
                {"alpha": ["map_a", "map_b"]},
                "world-clash",
                0,
            ),
        ]

        for label, project, packs, owners, expected_code, expected_mission in cases:
            with self.subTest(case=label):
                # branches_supported=True keeps the capability problem out of the way so
                # each case shows exactly its own rule.
                problems = campaign.campaign_problems(
                    project, packs, owners, branches_supported=True
                )
                self.assertEqual([p["code"] for p in problems], [expected_code], problems)
                self.assertEqual(problems[0]["mission"], expected_mission)
                if expected_mission is not None:
                    self.assertIn(f"Mission {expected_mission + 1}", problems[0]["message"])

    def test_several_problems_collected_at_once(self) -> None:
        pack_a = _make_pack("map_a", version="1.0.0", fingerprint="f" * 64, worlds=("alpha",))
        project = _sample_project(
            campaign_id="BAD",
            title="Bad: Title",
            version="nope",
            author="A" * 85,
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "0" * 64,
                    "next_mission_id": "m_missing",
                },
                {
                    "mission_id": "m1",
                    "pack_id": "map_absent",
                    "world": "beta",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "1" * 64,
                },
            ],
        )
        problems = campaign.campaign_problems(project, [pack_a], {"alpha": ["map_a"]})
        codes = {problem["code"] for problem in problems}
        self.assertEqual(
            codes,
            {
                "campaign-id",
                "campaign-title",
                "campaign-version",
                "campaign-author",
                "map-changed",
                "branch-target",
                "mission-id",
                "map-missing",
                "branches-unsupported",
            },
        )
        output = self.root / "refused-out"
        with self.assertRaises(campaign.CampaignProblemsError) as raised:
            campaign.build_mw3pack(
                project, [pack_a], {"alpha": ["map_a"]}, output, card_keys_supported=False
            )
        self.assertEqual({p["code"] for p in raised.exception.problems}, codes)
        self.assertFalse(output.exists())

    def test_boundaries_id_length_mission_count_and_map_limit(self) -> None:
        pack_a = _make_pack("map_a", worlds=("alpha",))
        owners = {"alpha": ["map_a"]}

        # Campaign ID: 32 characters passes; 33 fails.
        self.assertEqual(
            campaign.campaign_problems(_sample_project(campaign_id="a" * 32), [pack_a], owners),
            [],
        )
        problems_33 = campaign.campaign_problems(
            _sample_project(campaign_id="a" * 33), [pack_a], owners
        )
        self.assertEqual([p["code"] for p in problems_33], ["campaign-id"])

        # Missions: 99 passes; 100 fails with campaign-too-long.
        def _n_missions(count: int) -> list[dict[str, Any]]:
            return [
                {
                    "mission_id": f"m{idx:03d}",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "a" * 64,
                }
                for idx in range(count)
            ]

        self.assertEqual(
            campaign.campaign_problems(
                _sample_project(missions=_n_missions(99)), [pack_a], owners
            ),
            [],
        )
        problems_100 = campaign.campaign_problems(
            _sample_project(missions=_n_missions(100)), [pack_a], owners
        )
        self.assertEqual([p["code"] for p in problems_100], ["campaign-too-long"])
        self.assertIsNone(problems_100[0]["mission"])

        # Map packs: 32 distinct packs passes; 33 fails with map-limit.
        many_packs = [
            _make_pack(
                f"map_{idx:02d}",
                fingerprint=f"{idx:064x}",
                worlds=(f"w{idx:02d}",),
            )
            for idx in range(33)
        ]
        many_owners = {f"w{idx:02d}": [f"map_{idx:02d}"] for idx in range(33)}
        missions_32 = [
            {
                "mission_id": f"m{idx:02d}",
                "pack_id": f"map_{idx:02d}",
                "world": f"w{idx:02d}",
                "mission_number": 1,
                "pack_version": "1.0.0",
                "pack_fingerprint": f"{idx:064x}",
            }
            for idx in range(32)
        ]
        missions_33 = missions_32 + [
            {
                "mission_id": "m32",
                "pack_id": "map_32",
                "world": "w32",
                "mission_number": 1,
                "pack_version": "1.0.0",
                "pack_fingerprint": f"{32:064x}",
            }
        ]
        self.assertEqual(
            campaign.campaign_problems(
                _sample_project(missions=missions_32), many_packs, many_owners
            ),
            [],
        )
        problems_33_maps = campaign.campaign_problems(
            _sample_project(missions=missions_33), many_packs, many_owners
        )
        self.assertEqual([p["code"] for p in problems_33_maps], ["map-limit"])
        self.assertIsNone(problems_33_maps[0]["mission"])

    def test_world_clash_in_both_orders(self) -> None:
        pack_a = _make_pack("map_a", fingerprint="a" * 64, worlds=("contested",))
        pack_b = _make_pack("map_b", fingerprint="b" * 64, worlds=("contested",))
        for chosen_pack, fp in (("map_a", "a" * 64), ("map_b", "b" * 64)):
            for owners_order in (["map_a", "map_b"], ["map_b", "map_a"]):
                for pack_order in ([pack_a, pack_b], [pack_b, pack_a]):
                    with self.subTest(
                        chosen=chosen_pack,
                        owners=owners_order,
                        packs=[p.id for p in pack_order],
                    ):
                        project = _sample_project(
                            missions=[
                                {
                                    "mission_id": "m1",
                                    "pack_id": chosen_pack,
                                    "world": "contested",
                                    "mission_number": 1,
                                    "pack_version": "1.0.0",
                                    "pack_fingerprint": fp,
                                }
                            ]
                        )
                        problems = campaign.campaign_problems(
                            project, pack_order, {"contested": owners_order}
                        )
                        self.assertEqual([p["code"] for p in problems], ["world-clash"])
                        self.assertEqual(problems[0]["mission"], 0)

        # A clash on a world this campaign does NOT use must not trigger world-clash.
        safe_pack = _make_pack("map_safe", fingerprint="c" * 64, worlds=("peaceful",))
        safe_project = _sample_project(
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_safe",
                    "world": "peaceful",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "c" * 64,
                }
            ]
        )
        self.assertEqual(
            campaign.campaign_problems(
                safe_project,
                [safe_pack, pack_a, pack_b],
                {"peaceful": ["map_safe"], "contested": ["map_a", "map_b"]},
            ),
            [],
        )

    def test_card_keys_compiler_behaviour_and_limits(self) -> None:
        pack_a = _make_pack("map_a", worlds=("alpha",))
        owners = {"alpha": ["map_a"]}

        # Without card keys: multi-line description is allowed in pack.json and omitted
        # from mod/<id>.txt.
        multiline_project = _sample_project(
            author="Pilot One",
            description="First line.\nSecond line.",
        )
        self.assertEqual(campaign.campaign_problems(multiline_project, [pack_a], owners), [])
        archive_plain = campaign.build_mw3pack(
            multiline_project,
            [pack_a],
            owners,
            self.root / "plain",
            card_keys_supported=False,
        )
        with zipfile.ZipFile(archive_plain) as zf:
            camp_text = zf.read("mod/iron_march.txt").decode("utf-8")
            manifest = json.loads(zf.read("pack.json").decode("utf-8"))
        self.assertNotIn("author=", camp_text)
        self.assertNotIn("description=", camp_text)
        self.assertEqual(manifest["author"], "Pilot One")
        self.assertEqual(manifest["description"], "First line.\nSecond line.")

        # With card keys: valid one-line description and author are written to mod/<id>.txt.
        one_line_project = _sample_project(
            author="Pilot One",
            description="One concise card line.",
        )
        archive_cards = campaign.build_mw3pack(
            one_line_project,
            [pack_a],
            owners,
            self.root / "cards",
            card_keys_supported=True,
        )
        with zipfile.ZipFile(archive_cards) as zf:
            cards_text = zf.read("mod/iron_march.txt").decode("utf-8")
        self.assertIn("author=Pilot One\n", cards_text)
        self.assertIn("description=One concise card line.\n", cards_text)
        parsed = _parse_campaign_file(cards_text, allow_card_keys=True)
        self.assertEqual(parsed["author"], "Pilot One")
        self.assertEqual(parsed["description"], "One concise card line.")

        # Empty or whitespace-only descriptions (even with line breaks) and padded text
        # that fits once stripped are accepted when card keys are supported.
        whitespace_desc_project = _sample_project(author="", description="  \n  ")
        self.assertEqual(
            campaign.campaign_problems(
                whitespace_desc_project, [pack_a], owners, card_keys_supported=True
            ),
            [],
        )
        empty_cards_text = campaign.campaign_file_text(whitespace_desc_project, True)
        self.assertNotIn("author=", empty_cards_text)
        self.assertNotIn("description=", empty_cards_text)

        padded_exact_project = _sample_project(
            author="  " + "é" * 40 + "  ",
            description="  " + "x" * 300 + "  ",
        )
        self.assertEqual(
            campaign.campaign_problems(
                padded_exact_project, [pack_a], owners, card_keys_supported=True
            ),
            [],
        )
        padded_archive = campaign.build_mw3pack(
            padded_exact_project,
            [pack_a],
            owners,
            self.root / "padded-cards",
            card_keys_supported=True,
        )
        with zipfile.ZipFile(padded_archive) as zf:
            padded_text = zf.read("mod/iron_march.txt").decode("utf-8")
        self.assertIn("author=" + "é" * 40 + "\n", padded_text)
        self.assertIn("description=" + "x" * 300 + "\n", padded_text)

        # Card-key violations pass without the capability, fail campaign_problems when
        # card_keys_supported=True, and are reported once (not duplicated) by build_mw3pack.
        card_limit_cases = [
            ("multiline-desc", multiline_project, {"campaign-description"}),
            ("long-ascii-desc", _sample_project(description="x" * 301), {"campaign-description"}),
            ("long-utf8-desc", _sample_project(description="é" * 151), {"campaign-description"}),
            ("long-utf8-author", _sample_project(author="é" * 41), {"campaign-author"}),
        ]
        for label, bad_project, expected_codes in card_limit_cases:
            with self.subTest(case=label):
                self.assertEqual(
                    campaign.campaign_problems(bad_project, [pack_a], owners),
                    [],
                )
                card_problems = campaign.campaign_problems(
                    bad_project, [pack_a], owners, card_keys_supported=True
                )
                self.assertEqual(len(card_problems), len(expected_codes))
                self.assertEqual({p["code"] for p in card_problems}, expected_codes)
                out_dir = self.root / f"refused-{label}"
                with self.assertRaises(campaign.CampaignProblemsError) as raised:
                    campaign.build_mw3pack(
                        bad_project,
                        [pack_a],
                        owners,
                        out_dir,
                        card_keys_supported=True,
                    )
                self.assertEqual(len(raised.exception.problems), len(expected_codes))
                self.assertEqual({p["code"] for p in raised.exception.problems}, expected_codes)
                self.assertFalse(out_dir.exists())

    def test_malformed_project_json_types_never_raise(self) -> None:
        pack_a = _make_pack("map_a", worlds=("alpha",))
        owners = {"alpha": ["map_a"]}

        malformed_top = {
            "campaign_id": 123,
            "campaign_title": ["not", "a", "string"],
            "version": 1.0,
            "author": {"nested": True},
            "description": False,
            "missions": "not a list",
        }
        top_problems = campaign.campaign_problems(malformed_top, [pack_a], owners)
        self.assertEqual(
            {p["code"] for p in top_problems},
            {
                "campaign-id",
                "campaign-title",
                "campaign-version",
                "campaign-author",
                "campaign-description",
                "campaign-empty",
            },
        )

        malformed_missions = _sample_project(
            missions=[
                "not-a-dict",
                {
                    "mission_id": 42,
                    "pack_id": ["map_a"],
                    "world": 99,
                    "mission_number": True,
                    "next_mission_id": 7,
                    "branch_conditions": ["bad"],
                },
                {
                    "mission_id": "m3",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": 100,
                    "pack_fingerprint": ["abc"],
                    "branch_conditions": {"win": 999},
                },
            ]
        )
        mission_problems = campaign.campaign_problems(malformed_missions, [pack_a], owners)
        self.assertEqual(
            {(p["code"], p["mission"]) for p in mission_problems},
            {
                ("mission-id", 0),
                ("mission-unchosen", 0),
                ("mission-id", 1),
                ("mission-unchosen", 1),
                ("branch-target", 1),
                ("map-changed", 2),
                ("branch-condition", 2),
            },
        )

    def test_card_picture_validation_rules_and_bomb_guard(self) -> None:
        from PIL import Image, ImageOps

        pack_a = _make_pack("map_a", worlds=("alpha",))
        owners = {"alpha": ["map_a"]}
        project_dir = self.root / "pic-project"
        project_dir.mkdir()

        # Absent and empty card_picture are valid without a project folder.
        self.assertEqual(campaign.campaign_problems(_sample_project(), [pack_a], owners), [])
        empty_project = _sample_project()
        empty_project["card_picture"] = ""
        self.assertEqual(campaign.campaign_problems(empty_project, [pack_a], owners), [])

        # Valid PNG, JPEG and BMP files pass.
        for filename, fmt in (("card.png", "PNG"), ("card.jpg", "JPEG"), ("card.bmp", "BMP")):
            Image.new("RGB", (16, 12), (40, 80, 120)).save(project_dir / filename, format=fmt)
            project = _sample_project()
            project["card_picture"] = filename
            self.assertEqual(
                campaign.campaign_problems(
                    project, [pack_a], owners, project_dir=project_dir
                ),
                [],
                filename,
            )

        # Non-string values fail with campaign-picture.
        for bad_value in (None, 42, True, ["card.png"], {"file": "card.png"}):
            with self.subTest(bad_type=bad_value):
                project = _sample_project()
                project["card_picture"] = bad_value
                problems = campaign.campaign_problems(
                    project, [pack_a], owners, project_dir=project_dir
                )
                self.assertEqual([p["code"] for p in problems], ["campaign-picture"])
                self.assertIsNone(problems[0]["mission"])

        # Non-plain file names fail and name the bad value.
        for bad_name in (
            "sub/card.png",
            "sub\\card.png",
            "../card.png",
            ".",
            "..",
            "CON.png",
            "card.png ",
            "card.png.",
            "   ",
            "card:1.png",
            "card\n.png",
        ):
            with self.subTest(bad_name=bad_name):
                project = _sample_project()
                project["card_picture"] = bad_name
                problems = campaign.campaign_problems(
                    project, [pack_a], owners, project_dir=project_dir
                )
                self.assertEqual([p["code"] for p in problems], ["campaign-picture"])
                self.assertIn(bad_name, problems[0]["message"])

        # Setting card_picture without project_dir fails cleanly.
        no_dir_project = _sample_project()
        no_dir_project["card_picture"] = "card.png"
        no_dir_problems = campaign.campaign_problems(no_dir_project, [pack_a], owners)
        self.assertEqual([p["code"] for p in no_dir_problems], ["campaign-picture"])
        self.assertIn("card.png", no_dir_problems[0]["message"])

        # Missing file fails and names the file.
        missing_project = _sample_project()
        missing_project["card_picture"] = "missing.png"
        missing_problems = campaign.campaign_problems(
            missing_project, [pack_a], owners, project_dir=project_dir
        )
        self.assertEqual([p["code"] for p in missing_problems], ["campaign-picture"])
        self.assertIn("missing.png", missing_problems[0]["message"])

        # Link refusal (patched so it runs on Windows without symlink privileges).
        link_target = project_dir / "card.png"
        link_project = _sample_project()
        link_project["card_picture"] = "card.png"
        with patch.object(Path, "is_symlink", lambda path: path == link_target):
            link_problems = campaign.campaign_problems(
                link_project, [pack_a], owners, project_dir=project_dir
            )
        self.assertEqual([p["code"] for p in link_problems], ["campaign-picture"])
        self.assertIn("card.png", link_problems[0]["message"])

        # Non-regular file (directory) is refused.
        (project_dir / "subdir.png").mkdir()
        dir_project = _sample_project()
        dir_project["card_picture"] = "subdir.png"
        dir_problems = campaign.campaign_problems(
            dir_project, [pack_a], owners, project_dir=project_dir
        )
        self.assertEqual([p["code"] for p in dir_problems], ["campaign-picture"])
        self.assertIn("subdir.png", dir_problems[0]["message"])

        # 64 MiB limit (exact boundary passes, 1 byte over fails).
        self.assertEqual(campaign.MAX_CARD_PICTURE_BYTES, 64 * 1024 * 1024)
        sample_size = (project_dir / "card.png").stat().st_size
        size_project = _sample_project()
        size_project["card_picture"] = "card.png"
        with patch.object(campaign, "MAX_CARD_PICTURE_BYTES", sample_size):
            self.assertEqual(
                campaign.campaign_problems(
                    size_project, [pack_a], owners, project_dir=project_dir
                ),
                [],
            )
        with patch.object(campaign, "MAX_CARD_PICTURE_BYTES", sample_size - 1):
            oversize_problems = campaign.campaign_problems(
                size_project, [pack_a], owners, project_dir=project_dir
            )
        self.assertEqual([p["code"] for p in oversize_problems], ["campaign-picture"])
        self.assertIn("card.png", oversize_problems[0]["message"])

        # Unreadable bytes, unsupported Pillow format (GIF) and truncated PNG fail.
        (project_dir / "garbage.png").write_bytes(b"not an image")
        Image.new("RGB", (8, 8), (10, 20, 30)).save(project_dir / "anim.gif", format="GIF")
        valid_png_bytes = (project_dir / "card.png").read_bytes()
        (project_dir / "truncated.png").write_bytes(valid_png_bytes[: len(valid_png_bytes) // 2])
        for bad_file in ("garbage.png", "anim.gif", "truncated.png"):
            with self.subTest(bad_file=bad_file):
                project = _sample_project()
                project["card_picture"] = bad_file
                problems = campaign.campaign_problems(
                    project, [pack_a], owners, project_dir=project_dir
                )
                self.assertEqual([p["code"] for p in problems], ["campaign-picture"])
                self.assertIn(bad_file, problems[0]["message"])

        # Decompression bomb guard: >8192 pixels on a side is refused before decoding.
        bomb_cases = (
            ("wide_8193.png", 8193, 1),
            ("tall_8193.png", 1, 8193),
            ("huge_20000.png", 20000, 20000),
        )
        for bomb_name, width, height in bomb_cases:
            (project_dir / bomb_name).write_bytes(_minimal_png_header(width, height))
            project = _sample_project()
            project["card_picture"] = bomb_name
            with (
                self.subTest(bomb=bomb_name),
                patch.object(
                    Image.Image,
                    "load",
                    side_effect=AssertionError("oversized image must not be decoded"),
                ),
                patch.object(
                    ImageOps,
                    "exif_transpose",
                    side_effect=AssertionError("oversized image must not be transposed"),
                ),
            ):
                problems = campaign.campaign_problems(
                    project, [pack_a], owners, project_dir=project_dir
                )
            self.assertEqual([p["code"] for p in problems], ["campaign-picture"])
            self.assertIn(bomb_name, problems[0]["message"])

    def test_card_picture_export_mw3h_alpha_resize_exif_and_determinism(self) -> None:
        from PIL import Image

        pack_a = _make_pack("map_a", worlds=("alpha",))
        owners = {"alpha": ["map_a"]}
        project_dir = self.root / "export-pic"
        project_dir.mkdir()

        # 1. Small RGBA PNG with transparent, semi-transparent and opaque pixels:
        # never enlarged, composited over black to opaque RGBA, deterministic bytes.
        small = Image.new("RGBA", (3, 2), (0, 0, 0, 0))
        small.putpixel((0, 0), (255, 0, 0, 255))
        small.putpixel((1, 0), (0, 255, 0, 128))
        small.putpixel((2, 0), (255, 0, 255, 0))
        small.putpixel((0, 1), (0, 0, 255, 255))
        small.putpixel((1, 1), (200, 100, 50, 255))
        small.putpixel((2, 1), (10, 20, 30, 0))
        small.save(project_dir / "card.png", format="PNG")

        project = _sample_project(campaign_id="pic_camp", title="Pic Camp")
        project["card_picture"] = "card.png"

        archive1 = campaign.build_mw3pack(
            project,
            [pack_a],
            owners,
            self.root / "pic-out-1",
            card_keys_supported=True,
            project_dir=project_dir,
        )
        archive2 = campaign.build_mw3pack(
            project,
            [pack_a],
            owners,
            self.root / "pic-out-2",
            card_keys_supported=True,
            project_dir=project_dir,
        )
        self.assertEqual(archive1.read_bytes(), archive2.read_bytes())

        unpacked = self.root / "pic-unpacked"
        with zipfile.ZipFile(archive1) as zf:
            zf.extractall(unpacked)
        self.assertEqual(check_pack.check_pack(unpacked), [])

        camp_text = (unpacked / "mod" / "pic_camp.txt").read_text(encoding="utf-8")
        self.assertIn("picture=pic_camp-card.rgba\n", camp_text)
        parsed = _parse_campaign_file(camp_text, allow_card_keys=True)
        self.assertEqual(parsed["picture"], "pic_camp-card.rgba")

        manifest = json.loads((unpacked / "pack.json").read_text(encoding="utf-8"))
        pic_entry = manifest["files"]["mod/pic_camp-card.rgba"]
        self.assertEqual(pic_entry["format"], "MW3H-v1")

        raw = (unpacked / "mod" / "pic_camp-card.rgba").read_bytes()
        self.assertEqual(pic_entry["bytes"], len(raw))
        self.assertEqual(pic_entry["sha256"], hashlib.sha256(raw).hexdigest())
        self.assertEqual(
            check_pack._hud_image_bytes(unpacked, "mod/pic_camp-card.rgba"), 3 * 2 * 4
        )

        magic, width, height, u0, v0, u1, v1 = struct.unpack("<4sII4f", raw[:28])
        self.assertEqual(magic, b"MW3H")
        self.assertEqual((width, height), (3, 2))
        self.assertEqual((u0, v0, u1, v1), (0.0, 0.0, 1.0, 1.0))
        pixels = raw[28:]
        self.assertEqual(len(pixels), 3 * 2 * 4)
        # Every pixel is opaque, transparent magenta becomes black, alpha=128 blends over black.
        decoded_pixels = [
            tuple(pixels[offset : offset + 4]) for offset in range(0, len(pixels), 4)
        ]
        self.assertTrue(all(px[3] == 255 for px in decoded_pixels))
        self.assertEqual(decoded_pixels[0], (255, 0, 0, 255))
        self.assertEqual(decoded_pixels[1], (0, 128, 0, 255))
        self.assertEqual(decoded_pixels[2], (0, 0, 0, 255))
        self.assertEqual(decoded_pixels[3], (0, 0, 255, 255))
        self.assertEqual(decoded_pixels[4], (200, 100, 50, 255))
        self.assertEqual(decoded_pixels[5], (0, 0, 0, 255))

        # 2. Oversized landscape (>1024) shrinks keeping aspect ratio.
        Image.new("RGB", (2048, 1024), (10, 20, 30)).save(project_dir / "wide.png", format="PNG")
        wide_project = _sample_project(campaign_id="wide_camp", title="Wide Camp")
        wide_project["card_picture"] = "wide.png"
        wide_archive = campaign.build_mw3pack(
            wide_project,
            [pack_a],
            owners,
            self.root / "wide-out",
            card_keys_supported=True,
            project_dir=project_dir,
        )
        with zipfile.ZipFile(wide_archive) as zf:
            wide_raw = zf.read("mod/wide_camp-card.rgba")
        _, wide_w, wide_h, _, _, _, _ = struct.unpack("<4sII4f", wide_raw[:28])
        self.assertEqual((wide_w, wide_h), (1024, 512))
        self.assertEqual(len(wide_raw), 28 + 1024 * 512 * 4)

        # 3. Oversized portrait BMP shrinks keeping aspect ratio.
        Image.new("RGB", (1024, 2048), (40, 50, 60)).save(project_dir / "tall.bmp", format="BMP")
        tall_project = _sample_project(campaign_id="tall_camp", title="Tall Camp")
        tall_project["card_picture"] = "tall.bmp"
        tall_archive = campaign.build_mw3pack(
            tall_project,
            [pack_a],
            owners,
            self.root / "tall-out",
            card_keys_supported=True,
            project_dir=project_dir,
        )
        with zipfile.ZipFile(tall_archive) as zf:
            tall_raw = zf.read("mod/tall_camp-card.rgba")
        _, tall_w, tall_h, _, _, _, _ = struct.unpack("<4sII4f", tall_raw[:28])
        self.assertEqual((tall_w, tall_h), (512, 1024))

        # 4. EXIF orientation 6 (90 deg CW) swaps 16x8 landscape to 8x16 portrait
        # and moves left-half red to top-half red.
        exif_img = Image.new("RGB", (16, 8), (0, 0, 255))
        for y in range(8):
            for x in range(8):
                exif_img.putpixel((x, y), (255, 0, 0))
        exif = Image.Exif()
        exif[274] = 6
        exif_img.save(
            project_dir / "rotated.jpg",
            format="JPEG",
            quality=100,
            subsampling=0,
            exif=exif.tobytes(),
        )
        exif_project = _sample_project(campaign_id="exif_camp", title="Exif Camp")
        exif_project["card_picture"] = "rotated.jpg"
        exif_archive = campaign.build_mw3pack(
            exif_project,
            [pack_a],
            owners,
            self.root / "exif-out",
            card_keys_supported=True,
            project_dir=project_dir,
        )
        with zipfile.ZipFile(exif_archive) as zf:
            exif_raw = zf.read("mod/exif_camp-card.rgba")
        _, exif_w, exif_h, _, _, _, _ = struct.unpack("<4sII4f", exif_raw[:28])
        self.assertEqual((exif_w, exif_h), (8, 16))
        exif_pixels = exif_raw[28:]
        top_offset = (2 * 8 + 4) * 4
        bottom_offset = (13 * 8 + 4) * 4
        top_rgba = tuple(exif_pixels[top_offset : top_offset + 4])
        bottom_rgba = tuple(exif_pixels[bottom_offset : bottom_offset + 4])
        self.assertGreater(top_rgba[0], 200)
        self.assertLess(top_rgba[2], 50)
        self.assertEqual(top_rgba[3], 255)
        self.assertGreater(bottom_rgba[2], 200)
        self.assertLess(bottom_rgba[0], 50)
        self.assertEqual(bottom_rgba[3], 255)

        # 5. Without card_keys_supported, picture is omitted and archive matches a build
        # without a picture.
        plain_no_pic = campaign.build_mw3pack(
            _sample_project(campaign_id="pic_camp", title="Pic Camp"),
            [pack_a],
            owners,
            self.root / "plain-no-pic",
            card_keys_supported=False,
        )
        plain_with_pic = campaign.build_mw3pack(
            project,
            [pack_a],
            owners,
            self.root / "plain-with-pic",
            card_keys_supported=False,
            project_dir=project_dir,
        )
        self.assertEqual(plain_with_pic.read_bytes(), plain_no_pic.read_bytes())
        with zipfile.ZipFile(plain_with_pic) as zf:
            self.assertNotIn("mod/pic_camp-card.rgba", zf.namelist())
            self.assertNotIn("picture=", zf.read("mod/pic_camp.txt").decode("utf-8"))

    def _branch_fixture(
        self,
    ) -> tuple[
        dict[str, Any],
        list[campaign.InstalledMapPack],
        dict[str, list[str]],
        list[dict[str, Any]],
    ]:
        pack_a = _make_pack(
            "map_a",
            worlds=("alpha",),
            missions=(
                campaign.MapMission("alpha", 1),
                campaign.MapMission("alpha", 2),
                campaign.MapMission("alpha", 3),
            ),
        )
        owners = {"alpha": ["map_a"]}

        def _mission(mission_id: str, number: int, **extra: Any) -> dict[str, Any]:
            return {
                "mission_id": mission_id,
                "pack_id": "map_a",
                "world": "alpha",
                "mission_number": number,
                "pack_version": "1.0.0",
                "pack_fingerprint": "a" * 64,
                **extra,
            }

        missions = [
            _mission(
                "m1",
                1,
                next_mission_id="m2",
                branch_conditions={
                    "on_secondary_complete": "m3",
                    "on_secondary_failed": "end",
                },
            ),
            _mission("m2", 2, next_mission_id="end"),
            _mission("m3", 3),
        ]
        return _sample_project(missions=missions), [pack_a], owners, missions

    def test_branch_target_rules(self) -> None:
        project, packs, owners, missions = self._branch_fixture()
        pack_a = packs[0]

        # A later target and "end" are fine with the capability.
        self.assertEqual(
            campaign.campaign_problems(project, packs, owners, branches_supported=True),
            [],
        )

        # Without the capability the same project is a single campaign-wide problem
        # with the exact message, and nothing is silently dropped.
        problems = campaign.campaign_problems(project, packs, owners)
        self.assertEqual([p["code"] for p in problems], ["branches-unsupported"])
        self.assertEqual(problems[0]["message"], campaign.BRANCHES_UNSUPPORTED_MESSAGE)
        self.assertEqual(
            campaign.BRANCHES_UNSUPPORTED_MESSAGE,
            "This campaign uses branches or a chosen next mission, which the installed "
            "game version cannot play. Update the game, or clear them.",
        )
        self.assertIsNone(problems[0]["mission"])

        # A project without any target is fine on any runtime.
        plain = _sample_project(missions=[dict(missions[2])])
        self.assertEqual(campaign.campaign_problems(plain, packs, owners), [])
        # An empty-string target means "no branch", not "uses branches".
        empty_target = _sample_project(
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "a" * 64,
                    "branch_conditions": {"on_secondary_complete": ""},
                },
                {
                    "mission_id": "m2",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 2,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "a" * 64,
                },
            ]
        )
        self.assertEqual(campaign.campaign_problems(empty_target, packs, owners), [])

        def _problems_for(mission_overrides: list[dict[str, Any]]) -> list[dict[str, Any]]:
            changed = _sample_project(missions=mission_overrides)
            return campaign.campaign_problems(changed, packs, owners, branches_supported=True)

        # A target-free mission used as the base of the rule cases below.
        plain_mission = dict(missions[2])

        # Targeting an earlier mission names both missions.
        backward = _problems_for(
            [dict(plain_mission, mission_id="m1"),
             dict(plain_mission, mission_id="m2", next_mission_id="m1")]
        )
        self.assertEqual([p["code"] for p in backward], ["branch-target"])
        self.assertEqual(backward[0]["mission"], 1)
        self.assertIn("m2", backward[0]["message"])
        self.assertIn("m1", backward[0]["message"])

        # Targeting the mission itself is the same problem.
        self_target = _problems_for(
            [dict(plain_mission, mission_id="m1", next_mission_id="m1"),
             dict(plain_mission, mission_id="m2")]
        )
        self.assertEqual([p["code"] for p in self_target], ["branch-target"])
        self.assertIn("m1", self_target[0]["message"])

        # A branch target that is not later is the same problem on the branch.
        branch_backward = _problems_for(
            [dict(plain_mission, mission_id="m1"),
             dict(plain_mission, mission_id="m2",
                  branch_conditions={"on_secondary_failed": "m1"})]
        )
        self.assertEqual([p["code"] for p in branch_backward], ["branch-target"])
        self.assertIn("on_secondary_failed", branch_backward[0]["message"])
        self.assertIn("m1", branch_backward[0]["message"])

        # An unknown target mission is a branch-target problem.
        unknown = _problems_for(
            [dict(plain_mission, mission_id="m1",
                  branch_conditions={"on_secondary_complete": "ghost"}),
             dict(plain_mission, mission_id="m2")]
        )
        self.assertEqual([p["code"] for p in unknown], ["branch-target"])
        self.assertIn("ghost", unknown[0]["message"])

        # Any other condition name is a branch-condition problem naming the two that work.
        bad_condition = _problems_for(
            [dict(plain_mission, mission_id="m1", branch_conditions={"stealth": "m2"}),
             dict(plain_mission, mission_id="m2")]
        )
        self.assertEqual([p["code"] for p in bad_condition], ["branch-condition"])
        self.assertIn("stealth", bad_condition[0]["message"])
        self.assertIn("on_secondary_complete", bad_condition[0]["message"])
        self.assertIn("on_secondary_failed", bad_condition[0]["message"])

        # A mission whose ID is "end" is a mission-id problem.
        end_id = _problems_for(
            [dict(plain_mission, mission_id="end"), dict(plain_mission, mission_id="m2")]
        )
        self.assertEqual([p["code"] for p in end_id], ["mission-id"])
        self.assertIn("end", end_id[0]["message"])

    def test_ids_and_targets_ignore_case_like_the_game(self) -> None:
        project, packs, owners, missions = self._branch_fixture()

        def codes() -> list[str]:
            problems = campaign.campaign_problems(project, packs, owners, branches_supported=True)
            return [problem["code"] for problem in problems]

        missions[0]["next_mission_id"] = "M2"
        missions[1]["next_mission_id"] = "END"
        self.assertEqual(codes(), [])
        text = campaign.campaign_file_text(project, False, True)
        self.assertEqual(
            _parse_campaign_file(text, allow_branches=True)["nexts"], ["M2", "END", None]
        )

        original_id = missions[2]["mission_id"]
        missions[2]["mission_id"] = "M1"
        self.assertIn("mission-id", codes())
        missions[2]["mission_id"] = "End"
        self.assertIn("mission-id", codes())
        missions[2]["mission_id"] = original_id
        self.assertEqual(codes(), [])

    def test_malformed_earlier_entries_do_not_shift_later_targets(self) -> None:
        # A malformed or ID-less earlier mission must not shift the later-mission window:
        # mission 2's target "m3" is valid even when mission 1 has no usable ID.
        pack_a = _make_pack(
            "map_a",
            worlds=("alpha",),
            missions=tuple(campaign.MapMission("alpha", number) for number in (1, 2, 3)),
        )
        owners = {"alpha": ["map_a"]}

        def _mission(mission_id: str, number: int, **extra: Any) -> dict[str, Any]:
            return {
                "mission_id": mission_id,
                "pack_id": "map_a",
                "world": "alpha",
                "mission_number": number,
                "pack_version": "1.0.0",
                "pack_fingerprint": "a" * 64,
                **extra,
            }

        for label, first in (("empty-id", _mission("", 1)), ("malformed", "not-a-dict")):
            with self.subTest(case=label):
                project = _sample_project(
                    missions=[
                        first,
                        _mission(
                            "m2",
                            2,
                            next_mission_id="m3",
                            branch_conditions={"on_secondary_complete": "m3"},
                        ),
                        _mission("m3", 3),
                    ]
                )
                problems = campaign.campaign_problems(
                    project, [pack_a], owners, branches_supported=True
                )
                self.assertNotIn(
                    "branch-target", [p["code"] for p in problems], problems
                )

    def test_non_ascii_target_is_never_a_valid_id(self) -> None:
        # U+212A KELVIN SIGN lowercases to "k" in Python, but the game folds byte-wise,
        # so "\u212a1" can never name mission "k1".
        pack_a = _make_pack(
            "map_a",
            worlds=("alpha",),
            missions=(campaign.MapMission("alpha", 1), campaign.MapMission("alpha", 2)),
        )
        owners = {"alpha": ["map_a"]}
        kelvin = "\u212a"

        def _mission(mission_id: str, number: int, **extra: Any) -> dict[str, Any]:
            return {
                "mission_id": mission_id,
                "pack_id": "map_a",
                "world": "alpha",
                "mission_number": number,
                "pack_version": "1.0.0",
                "pack_fingerprint": "a" * 64,
                **extra,
            }

        project = _sample_project(
            missions=[
                _mission("m1", 1, next_mission_id=kelvin + "1"),
                _mission("k1", 2),
            ]
        )
        problems = campaign.campaign_problems(
            project, [pack_a], owners, branches_supported=True
        )
        self.assertEqual([p["code"] for p in problems], ["branch-target"])
        self.assertIn(kelvin + "1", problems[0]["message"])

        # The exported file would carry the target verbatim, and the runtime's
        # byte-wise parser refuses it.
        text = campaign.campaign_file_text(project, False, True)
        self.assertIn(f"next={kelvin}1\n", text)
        with self.assertRaises(ValueError):
            _parse_campaign_file(text, allow_branches=True)

    def test_mission_titles_become_headings(self) -> None:
        project, _packs, _owners, missions = self._branch_fixture()
        missions[0]["title"] = "  Farm   Raid\nbases=2 "
        missions[1]["title"] = " \t"
        missions[2]["title"] = "Der lange Weg zurück"
        text = campaign.campaign_file_text(project, False, True)
        self.assertEqual(
            text,
            "name=Iron March\n"
            "op=Farm Raid\n"
            "mission=alpha 1 id=m1\n"
            "next=m2\n"
            "branch=secondary_complete m3\n"
            "branch=secondary_failed end\n"
            "op=Mission 2\n"
            "mission=alpha 2 id=m2\n"
            "next=end\n"
            "op=Der lange Weg zurück\n"
            "mission=alpha 3 id=m3\n",
        )

        parsed = _parse_campaign_file(text, allow_branches=True)
        self.assertEqual(parsed["mission_ids"], ["m1", "m2", "m3"])
        self.assertEqual(parsed["nexts"], ["m2", "end", None])

        # The map packs' own reader of campaign files accepts the headings too, whatever the
        # title says. A very long title is cut, so the file stays small.
        plain = _sample_project()
        campaign_file = self.root / "titled.txt"
        headings = {
            "Farm Raid": "Farm Raid",
            "# Zurück = BASES=99 bases=foo 1": "# Zurück = 1",
            "x" * 79 + " tail": "x" * 79,
            "y" * 5000: "y" * 80,
        }
        for title, heading in headings.items():
            plain["missions"][0]["title"] = title
            titled_text = campaign.campaign_file_text(plain, False)
            self.assertEqual(titled_text, f"name=Iron March\nop={heading}\nmission=alpha 1\n")
            campaign_file.write_bytes(titled_text.encode("utf-8"))
            self.assertEqual(
                pack_builder._parse_campaign_missions(campaign_file), [("alpha", 1)]
            )

        # A title that isn't text or says nothing leaves the plain file as it was.
        for no_title in (None, 7, "", "bases=3"):
            plain["missions"][0]["title"] = no_title
            self.assertEqual(
                campaign.campaign_file_text(plain, False), "name=Iron March\nmission=alpha 1\n"
            )

    def test_campaign_file_text_branch_lines_and_plain_unchanged(self) -> None:
        project, packs, owners, _missions = self._branch_fixture()

        expected = (
            "name=Iron March\n"
            "mission=alpha 1 id=m1\n"
            "next=m2\n"
            "branch=secondary_complete m3\n"
            "branch=secondary_failed end\n"
            "mission=alpha 2 id=m2\n"
            "next=end\n"
            "mission=alpha 3 id=m3\n"
        )
        self.assertEqual(campaign.campaign_file_text(project, False, True), expected)
        parsed = _parse_campaign_file(expected, allow_branches=True)
        self.assertEqual(parsed["mission_ids"], ["m1", "m2", "m3"])
        self.assertEqual(parsed["nexts"], ["m2", "end", None])
        self.assertEqual(
            parsed["branches"][0],
            {"secondary_complete": "m3", "secondary_failed": "end"},
        )
        self.assertEqual(parsed["branches"][1], {})
        self.assertEqual(parsed["branches"][2], {})

        # A project without targets keeps the plain file byte for byte, whatever the
        # capability is.
        plain = _sample_project()
        plain_text = campaign.campaign_file_text(plain, False)
        self.assertEqual(plain_text, "name=Iron March\nmission=alpha 1\n")
        self.assertEqual(campaign.campaign_file_text(plain, False, True), plain_text)
        self.assertEqual(campaign.campaign_file_text(plain, True, False), (
            "name=Iron March\n"
            "author=Lance Leader\n"
            "description=Three-world custom campaign.\n"
            "mission=alpha 1\n"
        ))

        # Using branches without the capability refuses instead of dropping them.
        with self.assertRaises(campaign.CampaignProblemsError) as raised:
            campaign.campaign_file_text(project, False, False)
        self.assertEqual(
            [p["code"] for p in raised.exception.problems], ["branches-unsupported"]
        )

    def test_build_with_branches_writes_lines_and_refuses_without_capability(self) -> None:
        project, packs, owners, _missions = self._branch_fixture()

        refused_out = self.root / "branch-refused"
        with self.assertRaises(campaign.CampaignProblemsError) as raised:
            campaign.build_mw3pack(
                project, packs, owners, refused_out, card_keys_supported=False
            )
        self.assertEqual(
            [p["code"] for p in raised.exception.problems], ["branches-unsupported"]
        )
        self.assertFalse(refused_out.exists())

        archive = campaign.build_mw3pack(
            project,
            packs,
            owners,
            self.root / "branch-out",
            card_keys_supported=False,
            branches_supported=True,
        )
        with zipfile.ZipFile(archive) as zf:
            text = zf.read("mod/iron_march.txt").decode("utf-8")
        self.assertEqual(
            text,
            "name=Iron March\n"
            "mission=alpha 1 id=m1\n"
            "next=m2\n"
            "branch=secondary_complete m3\n"
            "branch=secondary_failed end\n"
            "mission=alpha 2 id=m2\n"
            "next=end\n"
            "mission=alpha 3 id=m3\n",
        )
        parsed = _parse_campaign_file(text, allow_branches=True)
        self.assertEqual(parsed["mission_ids"], ["m1", "m2", "m3"])

        # The same project without targets builds the plain file on any runtime.
        plain = _sample_project()
        plain_archive = campaign.build_mw3pack(
            plain, packs, owners, self.root / "plain-out", card_keys_supported=False
        )
        with zipfile.ZipFile(plain_archive) as zf:
            plain_text = zf.read("mod/iron_march.txt").decode("utf-8")
        self.assertEqual(plain_text, "name=Iron March\nmission=alpha 1\n")


class CampaignBridgeTests(unittest.TestCase):
    """Step 2 tests for studio_bridge_campaign.py and studio_bridge.py dispatch."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.install.mkdir()
        self.library = self.root / "pack-library"
        self.library.mkdir()
        self.runtime = self.root / "fake-mw3.exe"

    def _run_main(self, arguments: list[str]) -> tuple[int, dict[str, Any]]:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = studio_bridge.main(arguments)
        self.assertEqual(err.getvalue(), "")
        payload = json.loads(out.getvalue())
        self.assertIsInstance(payload, dict)
        return code, payload

    def test_empty_and_missing_library_skip_runtime(self) -> None:
        for library_path in (self.library, self.root / "no-such-library"):
            with self.subTest(library=library_path.name):
                with patch.object(
                    pack_checker,
                    "run_content_report",
                    side_effect=AssertionError("runtime must not be called for empty library"),
                ):
                    result = studio_bridge_campaign.list_maps(
                        self.runtime, self.install, library_path
                    )
                self.assertEqual(
                    result,
                    {"ok": True, "card_keys_supported": False, "branches_supported": False,
                     "runtime_queried": False, "packs": []},
                )

    def test_branches_unsupported_only_when_the_game_was_asked(self) -> None:
        # A branching project whose map pack is not installed: with an empty library the
        # runtime is never asked, so validate must not claim the game cannot play
        # branches (it reports the missing map instead), while export still refuses.
        project = _sample_project(
            campaign_id="asked_camp",
            title="Asked Camp",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "a" * 64,
                    "next_mission_id": "m2",
                },
                {
                    "mission_id": "m2",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 2,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": "a" * 64,
                },
            ],
        )
        project_path = self.root / "asked-campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        with patch.object(
            pack_checker,
            "run_content_report",
            side_effect=AssertionError("runtime must not be called for empty library"),
        ):
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertNotIn(
                "branches-unsupported", [p["code"] for p in validated["problems"]]
            )
            self.assertIn("map-missing", [p["code"] for p in validated["problems"]])
            with self.assertRaises(RuntimeError) as raised:
                studio_bridge_campaign.build(
                    project_path,
                    self.root / "asked-out",
                    self.runtime,
                    self.install,
                    self.library,
                )
        # Export still refuses: the capability is not confirmed.
        self.assertIn("cannot play", str(raised.exception))
        self.assertFalse((self.root / "asked-out").exists())

        # A library with only a non-map gameplay pack still asks the game: list_maps
        # reports runtime_queried and no packs, and validate blames the game's answer.
        _install_non_campaign_pack(self.library, "mech_only")
        fake_runtime = FakeContentReportRuntime(allow_branches=True)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            maps = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            self.assertEqual(maps["packs"], [])
            self.assertTrue(maps["runtime_queried"])
            self.assertFalse(maps["branches_supported"])
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
        self.assertIn("branches-unsupported", [p["code"] for p in validated["problems"]])
        self.assertEqual(len(fake_runtime.calls), 2)

        # With the capability reported, the same validate is clean of that problem.
        with _patch_report_with_capabilities(
            fake_runtime, {campaign.BRANCHES_CAPABILITY: [1]}
        ):
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
        self.assertNotIn(
            "branches-unsupported", [p["code"] for p in validated["problems"]]
        )

    def test_parse_campaign_file_matches_the_game_on_next_and_op(self) -> None:
        base = "name=T\nmission=alpha 1\n"
        # next= with more than one word is refused (the game requires words.size() == 1).
        with self.assertRaisesRegex(ValueError, "exactly one target word"):
            _parse_campaign_file(
                "name=T\nmission=alpha 1\nnext=m2 m3\nmission=alpha 2 id=m2\n",
                allow_branches=True,
            )
        # op= ends the mission block: a next= after it belongs to no mission.
        with self.assertRaisesRegex(ValueError, "before any mission"):
            _parse_campaign_file(base + "op=One\nnext=m2\n", allow_branches=True)
        # A single-word next= after a mission still parses.
        parsed = _parse_campaign_file(base + "next=end\n", allow_branches=True)
        self.assertEqual(parsed["nexts"], ["end"])
        # A non-ASCII target does not fold to an ASCII id the way Python's .lower() would.
        with self.assertRaisesRegex(ValueError, "names no mission"):
            _parse_campaign_file(
                "name=T\nmission=alpha 1 id=m1\nnext=\u212a1\nmission=alpha 2 id=k1\n",
                allow_branches=True,
            )

    def test_list_maps_standalone_discovery_and_adds_missions(self) -> None:
        # Case-mixed standalone files + invalid readerm names that must be ignored.
        _folder_a, fp_a = _install_map_pack(
            self.library,
            "map_mixed",
            name="Mixed Case World",
            version="1.2.0",
            worlds={"Valley": [2, 1]},
            case_variant=True,
            extra_files={
                "mod/ZBD/VALLEY/readerm0.zbd": b"zero",
                "mod/ZBD/VALLEY/readerm01.zbd": b"leading zero",
                "mod/ZBD/VALLEY/readerm100.zbd": b"over 99",
            },
        )
        # Map pack missing <world>.gs: omitted from list_maps missions, but validate
        # reports map-script-missing when referenced.
        _folder_b, fp_b = _install_map_pack(
            self.library,
            "map_no_gs",
            worlds={"bare": [1]},
            include_script=False,
        )
        # Non-map gameplay pack must not appear in list_maps.
        _install_non_campaign_pack(self.library, "mech_only")

        library_before = _tree_digest(self.library)
        fake_runtime = FakeContentReportRuntime(emit_map_missions=False)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)

        self.assertTrue(result["ok"])
        self.assertFalse(result["card_keys_supported"])
        packs_by_id = {pack["id"]: pack for pack in result["packs"]}
        self.assertEqual(set(packs_by_id), {"map_mixed", "map_no_gs"})
        self.assertEqual(packs_by_id["map_mixed"]["fingerprint"], fp_a)
        self.assertEqual(
            packs_by_id["map_mixed"]["missions"],
            [{"world": "Valley", "number": 1}, {"world": "Valley", "number": 2}],
        )
        self.assertEqual(packs_by_id["map_no_gs"]["fingerprint"], fp_b)
        self.assertEqual(packs_by_id["map_no_gs"]["missions"], [])
        self.assertEqual(_tree_digest(self.library), library_before)

        # Verify adds.missions path when a runtime reports world missions directly.
        fake_with_missions = FakeContentReportRuntime(emit_map_missions=True)
        with patch.object(pack_checker, "run_content_report", fake_with_missions):
            result_direct = studio_bridge_campaign.list_maps(
                self.runtime, self.install, self.library
            )
        direct_by_id = {pack["id"]: pack for pack in result_direct["packs"]}
        self.assertEqual(
            direct_by_id["map_mixed"]["missions"],
            [{"world": "Valley", "number": 1}, {"world": "Valley", "number": 2}],
        )

    def test_validate_build_and_check_three_maps_preserve_library_and_project(self) -> None:
        _, fp_a = _install_map_pack(
            self.library, "map_a", version="1.2.0", worlds={"alpha": [1, 2]}
        )
        _, fp_b = _install_map_pack(
            self.library, "map_b", version="2.0.1", worlds={"bravo": [1]}
        )
        _, fp_c = _install_map_pack(
            self.library, "map_c", version="1.10.0", worlds={"charlie": [1]}
        )

        project = _sample_project(
            campaign_id="north_front",
            title="North Front",
            version="1.0.0",
            author="Commander",
            description="Three map campaign.",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 2,
                    "pack_version": "1.2.0",
                    "pack_fingerprint": fp_a,
                },
                {
                    "mission_id": "m2",
                    "pack_id": "map_b",
                    "world": "bravo",
                    "mission_number": 1,
                    "pack_version": "2.0.1",
                    "pack_fingerprint": fp_b,
                },
                {
                    "mission_id": "m3",
                    "pack_id": "map_c",
                    "world": "charlie",
                    "mission_number": 1,
                    "pack_version": "1.10.0",
                    "pack_fingerprint": fp_c,
                },
            ],
        )
        project_path = self.root / "campaign.json"
        project_bytes = (json.dumps(project, indent=2) + "\n").encode("utf-8")
        project_path.write_bytes(project_bytes)

        library_before = _tree_digest(self.library)
        fake_runtime = FakeContentReportRuntime(allow_card_keys=False)

        with patch.object(pack_checker, "run_content_report", fake_runtime):
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(validated, {"ok": True, "problems": []})

            output_dir = self.root / "build-out"
            built = studio_bridge_campaign.build(
                project_path, output_dir, self.runtime, self.install, self.library
            )
            self.assertTrue(built["ok"])
            self.assertEqual(built["entry"], "north_front~north_front")
            self.assertEqual(len(built["notes"]), 1)
            self.assertIn("campaign-card-keys", built["notes"][0])
            archive_path = Path(built["archive"])
            self.assertTrue(archive_path.is_file())

            checked = studio_bridge_campaign.check(
                archive_path, self.runtime, self.install, self.library
            )
            self.assertTrue(checked["ok"])
            self.assertEqual(checked["entry"], "north_front~north_front")
            self.assertEqual(checked["pack"], str(archive_path.absolute()))
            self.assertIn("north_front", checked["message"])

        self.assertEqual(_tree_digest(self.library), library_before)
        self.assertEqual(project_path.read_bytes(), project_bytes)

    def test_changed_fingerprint_lost_mission_missing_script_removed_map_and_clash(self) -> None:
        folder_a, fp_a = _install_map_pack(
            self.library, "map_a", version="1.0.0", worlds={"alpha": [1]}
        )
        project = _sample_project(
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": fp_a,
                }
            ]
        )
        project_path = self.root / "campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        fake_runtime = FakeContentReportRuntime()

        # 1. Changed fingerprint (same version, modified payload).
        (folder_a / "mod" / "zbd" / "alpha" / "gamez.zbd").write_bytes(b"updated world")
        new_fp = _rewrite_manifest_files(folder_a)
        self.assertNotEqual(new_fp, fp_a)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual([p["code"] for p in result["problems"]], ["map-changed"])
            with self.assertRaises(RuntimeError) as raised:
                studio_bridge_campaign.build(
                    project_path,
                    self.root / "out-changed",
                    self.runtime,
                    self.install,
                    self.library,
                )
            self.assertTrue(str(raised.exception).startswith("campaign: "))

        # Accept fingerprint update, then remove <world>.gs -> map-script-missing.
        (folder_a / "mod" / "alpha.gs").unlink()
        project["missions"][0]["pack_fingerprint"] = _rewrite_manifest_files(folder_a)
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual([p["code"] for p in result["problems"]], ["map-script-missing"])

        # Restore script, remove readerm1.zbd -> map-mission-missing.
        (folder_a / "mod" / "alpha.gs").write_bytes(b"script:alpha\n")
        (folder_a / "mod" / "zbd" / "alpha" / "readerm1.zbd").unlink()
        project["missions"][0]["pack_fingerprint"] = _rewrite_manifest_files(folder_a)
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual([p["code"] for p in result["problems"]], ["map-mission-missing"])

        # Restore readerm1.zbd and add a second pack with the same world -> world-clash.
        (folder_a / "mod" / "zbd" / "alpha" / "readerm1.zbd").write_bytes(b"mission:1")
        project["missions"][0]["pack_fingerprint"] = _rewrite_manifest_files(folder_a)
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")
        folder_b, _ = _install_map_pack(
            self.library, "map_b", version="1.0.0", worlds={"alpha": [1]}
        )
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual([p["code"] for p in result["problems"]], ["world-clash"])
        shutil.rmtree(folder_b)

        # Remove map_a completely -> map-missing.
        shutil.rmtree(folder_a)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual([p["code"] for p in result["problems"]], ["map-missing"])

    def test_card_keys_capability_through_bridge_and_defensive_parsing(self) -> None:
        _, fp_a = _install_map_pack(self.library, "map_a", version="1.0.0", worlds={"alpha": [1]})
        project = _sample_project(
            campaign_id="card_test",
            title="Card Test",
            author="Pilot Author",
            description="Single line card summary.",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": fp_a,
                }
            ],
        )
        project_path = self.root / "campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        # Without capability: absent in campaign file, note returned.
        runtime_no_cards = FakeContentReportRuntime(allow_card_keys=False)
        with patch.object(pack_checker, "run_content_report", runtime_no_cards):
            maps_no = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            self.assertFalse(maps_no["card_keys_supported"])
            built_no = studio_bridge_campaign.build(
                project_path,
                self.root / "out-no-cards",
                self.runtime,
                self.install,
                self.library,
            )
            self.assertTrue(built_no["notes"])
            with zipfile.ZipFile(built_no["archive"]) as zf:
                text_no = zf.read("mod/card_test.txt").decode("utf-8")
            self.assertNotIn("author=", text_no)
            self.assertNotIn("description=", text_no)

        # With capability [1]: written to campaign file, no omission note.
        runtime_cards = FakeContentReportRuntime(allow_card_keys=True)
        with _patch_report_with_capabilities(runtime_cards, {campaign.CARD_KEYS_CAPABILITY: [1]}):
            maps_yes = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            self.assertTrue(maps_yes["card_keys_supported"])
            built_yes = studio_bridge_campaign.build(
                project_path, self.root / "out-cards", self.runtime, self.install, self.library
            )
            self.assertEqual(built_yes["notes"], [])
            with zipfile.ZipFile(built_yes["archive"]) as zf:
                text_yes = zf.read("mod/card_test.txt").decode("utf-8")
            self.assertIn("author=Pilot Author\n", text_yes)
            self.assertIn("description=Single line card summary.\n", text_yes)

        # validate() enforces card-key limits when the runtime advertises capability [1].
        over_limit_project = _sample_project(
            campaign_id="card_bad",
            title="Card Bad",
            author="é" * 41,
            description="Line one.\nLine two.",
            missions=project["missions"],
        )
        over_limit_path = self.root / "card-bad.json"
        over_limit_path.write_text(json.dumps(over_limit_project, indent=2), encoding="utf-8")
        with patch.object(pack_checker, "run_content_report", runtime_no_cards):
            validated_no_cards = studio_bridge_campaign.validate(
                over_limit_path, self.runtime, self.install, self.library
            )
            self.assertEqual(validated_no_cards, {"ok": True, "problems": []})
        with _patch_report_with_capabilities(runtime_cards, {campaign.CARD_KEYS_CAPABILITY: [1]}):
            validated_with_cards = studio_bridge_campaign.validate(
                over_limit_path, self.runtime, self.install, self.library
            )
            self.assertEqual(
                {problem["code"] for problem in validated_with_cards["problems"]},
                {"campaign-author", "campaign-description"},
            )

        whitespace_desc_path = self.root / "card-whitespace.json"
        whitespace_desc_path.write_text(
            json.dumps(
                _sample_project(
                    campaign_id="card_ws",
                    title="Card Whitespace",
                    author="Pilot Author",
                    description="  \n  ",
                    missions=project["missions"],
                ),
                indent=2,
            ),
            encoding="utf-8",
        )
        with _patch_report_with_capabilities(runtime_cards, {campaign.CARD_KEYS_CAPABILITY: [1]}):
            validated_ws = studio_bridge_campaign.validate(
                whitespace_desc_path, self.runtime, self.install, self.library
            )
            self.assertEqual(validated_ws, {"ok": True, "problems": []})

        # Defensive parsing: non-dict, non-list, bool True, or wrong version all mean False.
        for bad_caps in (
            None,
            [],
            {campaign.CARD_KEYS_CAPABILITY: 1},
            {campaign.CARD_KEYS_CAPABILITY: [True]},
            {campaign.CARD_KEYS_CAPABILITY: ["1"]},
            {campaign.CARD_KEYS_CAPABILITY: [2]},
        ):
            with self.subTest(capabilities=bad_caps):
                with _patch_report_with_capabilities(runtime_no_cards, bad_caps):
                    maps = studio_bridge_campaign.list_maps(
                        self.runtime, self.install, self.library
                    )
                    self.assertFalse(maps["card_keys_supported"])

    def test_branches_capability_through_bridge(self) -> None:
        _, fp_a = _install_map_pack(
            self.library, "map_a", version="1.0.0", worlds={"alpha": [1, 2, 3]}
        )

        def _mission(mission_id: str, number: int, **extra: Any) -> dict[str, Any]:
            return {
                "mission_id": mission_id,
                "pack_id": "map_a",
                "world": "alpha",
                "mission_number": number,
                "pack_version": "1.0.0",
                "pack_fingerprint": fp_a,
                **extra,
            }

        project = _sample_project(
            campaign_id="branch_camp",
            title="Branch Camp",
            missions=[
                _mission(
                    "m1",
                    1,
                    next_mission_id="m2",
                    branch_conditions={"on_secondary_complete": "m3"},
                ),
                _mission("m2", 2, next_mission_id="end"),
                _mission("m3", 3),
            ],
        )
        project_path = self.root / "branch-campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        # The fake runtime accepts branch lines in campaign files, like the real one.
        runtime_plain = FakeContentReportRuntime(allow_branches=True)

        # Without the capability: campaign-maps reports false, validate lists the
        # branches-unsupported problem with the exact message, and build refuses.
        with patch.object(pack_checker, "run_content_report", runtime_plain):
            maps = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            self.assertFalse(maps["branches_supported"])
            self.assertFalse(maps["card_keys_supported"])
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(
                [p["code"] for p in validated["problems"]], ["branches-unsupported"]
            )
            self.assertEqual(
                validated["problems"][0]["message"],
                "This campaign uses branches or a chosen next mission, which the "
                "installed game version cannot play. Update the game, or clear them.",
            )
            with self.assertRaises(RuntimeError) as raised:
                studio_bridge_campaign.build(
                    project_path,
                    self.root / "branch-out-no",
                    self.runtime,
                    self.install,
                    self.library,
                )
            self.assertIn("cannot play", str(raised.exception))
            self.assertIn("Update the game, or clear them.", str(raised.exception))
        self.assertFalse((self.root / "branch-out-no").exists())

        # With campaign-branches [1]: reported, validated clean, built with the
        # branch lines, and the built pack passes the runtime check.
        capabilities = {campaign.BRANCHES_CAPABILITY: [1]}
        with _patch_report_with_capabilities(runtime_plain, capabilities):
            maps = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            self.assertTrue(maps["branches_supported"])
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(validated, {"ok": True, "problems": []})
            built = studio_bridge_campaign.build(
                project_path,
                self.root / "branch-out-yes",
                self.runtime,
                self.install,
                self.library,
            )
            self.assertTrue(built["ok"])
            with zipfile.ZipFile(built["archive"]) as zf:
                text = zf.read("mod/branch_camp.txt").decode("utf-8")
            self.assertEqual(
                text,
                "name=Branch Camp\n"
                "mission=alpha 1 id=m1\n"
                "next=m2\n"
                "branch=secondary_complete m3\n"
                "mission=alpha 2 id=m2\n"
                "next=end\n"
                "mission=alpha 3 id=m3\n",
            )
            parsed = _parse_campaign_file(text, allow_branches=True)
            self.assertEqual(parsed["mission_ids"], ["m1", "m2", "m3"])
            self.assertEqual(parsed["nexts"], ["m2", "end", None])
            self.assertEqual(
                parsed["branches"][0], {"secondary_complete": "m3"}
            )
            checked = studio_bridge_campaign.check(
                Path(built["archive"]), self.runtime, self.install, self.library
            )
            self.assertTrue(checked["ok"])

        # Defensive parsing: malformed campaign-branches capability values mean False.
        for bad_caps in (
            None,
            [],
            {campaign.BRANCHES_CAPABILITY: 1},
            {campaign.BRANCHES_CAPABILITY: [True]},
            {campaign.BRANCHES_CAPABILITY: ["1"]},
            {campaign.BRANCHES_CAPABILITY: [2]},
        ):
            with self.subTest(capabilities=bad_caps):
                with _patch_report_with_capabilities(runtime_plain, bad_caps):
                    maps = studio_bridge_campaign.list_maps(
                        self.runtime, self.install, self.library
                    )
                    self.assertFalse(maps["branches_supported"])

    def test_card_picture_through_bridge_with_and_without_capability(self) -> None:
        from PIL import Image

        _, fp_a = _install_map_pack(self.library, "map_a", version="1.0.0", worlds={"alpha": [1]})
        project_dir = self.root / "bridge-pic-project"
        project_dir.mkdir()
        Image.new("RGBA", (32, 16), (20, 120, 220, 255)).save(
            project_dir / "card.png", format="PNG"
        )

        project = _sample_project(
            campaign_id="bridge_pic",
            title="Bridge Picture",
            author="",
            description="",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": fp_a,
                }
            ],
        )
        project["card_picture"] = "card.png"
        project_path = project_dir / "campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        # Without capability: picture passes validate, is omitted from build, and note names it
        # even when author and description are empty.
        runtime_no_cards = FakeContentReportRuntime(allow_card_keys=False)
        with patch.object(pack_checker, "run_content_report", runtime_no_cards):
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(validated, {"ok": True, "problems": []})
            built_no = studio_bridge_campaign.build(
                project_path,
                self.root / "bridge-pic-no-cards",
                self.runtime,
                self.install,
                self.library,
            )
            self.assertEqual(len(built_no["notes"]), 1)
            self.assertIn("picture", built_no["notes"][0].lower())
            self.assertIn("campaign-card-keys", built_no["notes"][0])
            with zipfile.ZipFile(built_no["archive"]) as zf:
                self.assertNotIn("mod/bridge_pic-card.rgba", zf.namelist())
                self.assertNotIn("picture=", zf.read("mod/bridge_pic.txt").decode("utf-8"))

        # With capability [1]: picture is written, declared MW3H-v1 and passes check, no note.
        runtime_cards = FakeContentReportRuntime(allow_card_keys=True)
        with _patch_report_with_capabilities(runtime_cards, {campaign.CARD_KEYS_CAPABILITY: [1]}):
            built_yes = studio_bridge_campaign.build(
                project_path,
                self.root / "bridge-pic-cards",
                self.runtime,
                self.install,
                self.library,
            )
            self.assertEqual(built_yes["notes"], [])
            with zipfile.ZipFile(built_yes["archive"]) as zf:
                self.assertIn("mod/bridge_pic-card.rgba", zf.namelist())
                self.assertIn(
                    "picture=bridge_pic-card.rgba\n",
                    zf.read("mod/bridge_pic.txt").decode("utf-8"),
                )
                manifest = json.loads(zf.read("pack.json").decode("utf-8"))
                self.assertEqual(
                    manifest["files"]["mod/bridge_pic-card.rgba"]["format"], "MW3H-v1"
                )

        # Missing card picture beside campaign.json is reported by bridge validate.
        (project_dir / "card.png").unlink()
        with patch.object(pack_checker, "run_content_report", runtime_no_cards):
            missing_result = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(
                [p["code"] for p in missing_result["problems"]], ["campaign-picture"]
            )
            self.assertIn("card.png", missing_result["problems"][0]["message"])

    def test_errored_map_pack_without_adds_is_kept_as_unusable(self) -> None:
        _, fp_mod = _install_map_pack(self.library, "map_mod_world", worlds={"alpha": [1]})
        provides_folder, _ = _install_map_pack(
            self.library, "map_provides", worlds={"bravo": [1]}
        )
        manifest_path = provides_folder / "pack.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["provides"] = {"maps": ["bravo"]}
        manifest_path.write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
        # Simulate a damaged mod.txt with no world= row; provides.maps still identifies it.
        (provides_folder / "mod" / "mod.txt").write_bytes(b"damaged\n")
        _rewrite_manifest_files(provides_folder)
        _install_non_campaign_pack(self.library, "mech_broken")

        errored_runtime = FakeContentReportRuntime(
            errored_packs={
                "map_mod_world": "bad mod.txt",
                "map_provides": "missing declared file",
                "mech_broken": "bad mech",
            }
        )
        with patch.object(pack_checker, "run_content_report", errored_runtime):
            listed = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            packs_by_id = {pack["id"]: pack for pack in listed["packs"]}
            self.assertEqual(set(packs_by_id), {"map_mod_world", "map_provides"})
            self.assertFalse(packs_by_id["map_mod_world"]["usable"])
            self.assertIn("bad mod.txt", packs_by_id["map_mod_world"]["problem"])
            self.assertEqual(packs_by_id["map_mod_world"]["missions"], [])
            self.assertFalse(packs_by_id["map_provides"]["usable"])
            self.assertIn("missing declared file", packs_by_id["map_provides"]["problem"])
            self.assertEqual(packs_by_id["map_provides"]["missions"], [])

            project_path = self.root / "errored-map-campaign.json"
            project_path.write_text(
                json.dumps(
                    _sample_project(
                        missions=[
                            {
                                "mission_id": "m1",
                                "pack_id": "map_mod_world",
                                "world": "alpha",
                                "mission_number": 1,
                                "pack_version": "1.0.0",
                                "pack_fingerprint": fp_mod,
                            }
                        ]
                    )
                ),
                encoding="utf-8",
            )
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(
                [problem["code"] for problem in validated["problems"]], ["map-unusable"]
            )
            self.assertIn("bad mod.txt", validated["problems"][0]["message"])

    def test_source_missions_verifies_on_disk_files_and_keeps_unlisted_standalone(self) -> None:
        folder, _ = _install_map_pack(
            self.library,
            "map_hybrid",
            worlds={"alpha": [1, 2]},
            extra_files={
                "mod/hybrid_camp.txt": b"name=Hybrid\nmission=alpha 1\nmission=alpha 3\n",
            },
        )
        mod_txt = folder / "mod" / "mod.txt"
        mod_txt.write_bytes(mod_txt.read_bytes() + b"campaign=hybrid_camp.txt\n")
        fp = _rewrite_manifest_files(folder)

        # adds.missions reports alpha/1 and missing alpha/3, omitting standalone alpha/2.
        # Only on-disk standalone missions (1 and 2) should be offered.
        with patch.object(pack_checker, "run_content_report", FakeContentReportRuntime()):
            listed = studio_bridge_campaign.list_maps(self.runtime, self.install, self.library)
            packs_by_id = {pack["id"]: pack for pack in listed["packs"]}
            self.assertEqual(
                packs_by_id["map_hybrid"]["missions"],
                [{"world": "alpha", "number": 1}, {"world": "alpha", "number": 2}],
            )

            project_path = self.root / "missing-reported-mission.json"
            project_path.write_text(
                json.dumps(
                    _sample_project(
                        missions=[
                            {
                                "mission_id": "m1",
                                "pack_id": "map_hybrid",
                                "world": "alpha",
                                "mission_number": 3,
                                "pack_version": "1.0.0",
                                "pack_fingerprint": fp,
                            }
                        ]
                    )
                ),
                encoding="utf-8",
            )
            validated = studio_bridge_campaign.validate(
                project_path, self.runtime, self.install, self.library
            )
            self.assertEqual(
                [problem["code"] for problem in validated["problems"]],
                ["map-mission-missing"],
            )

        # When adds.missions explicitly marks a standalone mission used:false, omit it.
        runtime_rejects_m2 = FakeContentReportRuntime(
            emit_map_missions=True,
            unused_missions={"map_hybrid": {"alpha/2"}},
        )
        with patch.object(pack_checker, "run_content_report", runtime_rejects_m2):
            listed_filtered = studio_bridge_campaign.list_maps(
                self.runtime, self.install, self.library
            )
            filtered_by_id = {pack["id"]: pack for pack in listed_filtered["packs"]}
            self.assertEqual(
                filtered_by_id["map_hybrid"]["missions"],
                [{"world": "alpha", "number": 1}],
            )

    def test_check_requires_needs_rows_and_refuses_installed_world_clash(self) -> None:
        _, fp_a = _install_map_pack(self.library, "map_a", version="1.0.0", worlds={"alpha": [1]})
        project = _sample_project(
            campaign_id="needs_camp",
            title="Needs Campaign",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.0.0",
                    "pack_fingerprint": fp_a,
                }
            ],
        )
        project_path = self.root / "needs-campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        fake_runtime = FakeContentReportRuntime()
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            built = studio_bridge_campaign.build(
                project_path, self.root / "needs-out", self.runtime, self.install, self.library
            )
        archive = Path(built["archive"])

        def _repack_mod_txt(label: str, mod_text: str) -> Path:
            staging = self.root / f"repack-{label}"
            with zipfile.ZipFile(archive) as zf:
                zf.extractall(staging)
            (staging / "mod" / "mod.txt").write_bytes(mod_text.encode("utf-8"))
            return pack_builder.build_pack(staging, self.root / f"repack-out-{label}")

        base_mod_lines = [
            "name=Needs Campaign",
            "version=1.0.0",
            "for=mw3 1.2",
            "kind=campaign",
            "campaign=needs_camp.txt",
        ]

        # Omitted or misspelled needs= row is refused even when pack.json dependencies list it.
        for label, extra_lines in (
            ("missing", []),
            ("misspelled", ["needs=map_wrong 1.0.0"]),
        ):
            repacked = _repack_mod_txt(label, "\n".join(base_mod_lines + extra_lines) + "\n")
            with (
                self.subTest(needs_case=label),
                patch.object(pack_checker, "run_content_report", fake_runtime),
                self.assertRaisesRegex(RuntimeError, r"^campaign:.*needs= row"),
            ):
                studio_bridge_campaign.check(
                    repacked, self.runtime, self.install, self.library
                )

        # needs= without a version or with a v-prefixed version is accepted.
        for label, needs_line in (
            ("no-version", "needs=map_a"),
            ("v-version", "needs=map_a v1.0.0"),
        ):
            repacked = _repack_mod_txt(label, "\n".join(base_mod_lines + [needs_line]) + "\n")
            with (
                self.subTest(needs_case=label),
                patch.object(pack_checker, "run_content_report", fake_runtime),
            ):
                checked = studio_bridge_campaign.check(
                    repacked, self.runtime, self.install, self.library
                )
                self.assertTrue(checked["ok"])

        # A conflicting pack declaring the same world installed after export is refused.
        clash_folder, _ = _install_map_pack(
            self.library, "map_b", version="1.0.0", worlds={"alpha": [2]}
        )
        with (
            patch.object(pack_checker, "run_content_report", fake_runtime),
            self.assertRaisesRegex(RuntimeError, r"^campaign:.*map_a.*map_b"),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)

        # Two dependencies both declaring world=alpha are also refused.
        shared_staging = self.root / "shared-world-staging"
        (shared_staging / "mod").mkdir(parents=True)
        (shared_staging / "pack.json").write_bytes(
            (
                json.dumps(
                    {
                        "schema_version": 3,
                        "game_id": "mw3",
                        "id": "shared_camp",
                        "name": "Shared World Campaign",
                        "version": "1.0.0",
                        "gameplay": {"root": "mod"},
                        "dependencies": [
                            {"id": "map_a", "min_version": "1.0.0"},
                            {"id": "map_b", "min_version": "1.0.0"},
                        ],
                    },
                    indent=2,
                )
                + "\n"
            ).encode("utf-8")
        )
        (shared_staging / "mod" / "mod.txt").write_bytes(
            (
                "name=Shared World Campaign\n"
                "version=1.0.0\n"
                "for=mw3 1.2\n"
                "kind=campaign\n"
                "campaign=shared_camp.txt\n"
                "needs=map_a 1.0.0\n"
                "needs=map_b 1.0.0\n"
            ).encode("utf-8")
        )
        (shared_staging / "mod" / "shared_camp.txt").write_bytes(
            b"name=Shared World Campaign\nmission=alpha 1\nmission=alpha 2\n"
        )
        shared_archive = pack_builder.build_pack(shared_staging, self.root / "shared-out")
        with (
            patch.object(pack_checker, "run_content_report", fake_runtime),
            self.assertRaisesRegex(RuntimeError, r"^campaign:.*map_a.*map_b"),
        ):
            studio_bridge_campaign.check(
                shared_archive, self.runtime, self.install, self.library
            )
        shutil.rmtree(clash_folder)

        # An unreadable unrelated pack in pack_library is skipped during world scanning.
        unreadable = self.library / "unreadable_pack"
        (unreadable / "mod").mkdir(parents=True)
        (unreadable / "pack.json").write_bytes(
            json.dumps(
                {
                    "schema_version": 3,
                    "game_id": "mw3",
                    "id": "unreadable_pack",
                    "name": "Unreadable",
                    "version": "1.0.0",
                    "gameplay": {"root": "mod"},
                }
            ).encode("utf-8")
        )
        (unreadable / "mod" / "mod.txt").write_bytes(b"\xff\xfeinvalid")
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            checked = studio_bridge_campaign.check(
                archive, self.runtime, self.install, self.library
            )
            self.assertTrue(checked["ok"])
        shutil.rmtree(unreadable)

        # The campaign's own installed older copy does not count toward world clashes.
        older_copy = self.library / "needs_camp"
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(older_copy)
        older_mod = older_copy / "mod" / "mod.txt"
        older_mod.write_bytes(older_mod.read_bytes() + b"world=alpha\n")
        _rewrite_manifest_files(older_copy)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            checked = studio_bridge_campaign.check(
                archive, self.runtime, self.install, self.library
            )
            self.assertTrue(checked["ok"])
        shutil.rmtree(older_copy)

    def test_check_refuses_a_map_without_its_mission_file_or_script(self) -> None:
        # The report calls such a campaign used, but the game leaves it out at start.
        folder, fingerprint = _install_map_pack(self.library, "map_a", worlds={"alpha": [1]})
        mission = {
            "mission_id": "m1",
            "pack_id": "map_a",
            "world": "alpha",
            "mission_number": 1,
            "pack_version": "1.0.0",
            "pack_fingerprint": fingerprint,
        }
        project_path = self.root / "campaign.json"
        project_path.write_text(json.dumps(_sample_project(missions=[mission])), encoding="utf-8")

        with patch.object(pack_checker, "run_content_report", FakeContentReportRuntime()):
            built = studio_bridge_campaign.build(
                project_path, self.root / "out", self.runtime, self.install, self.library
            )
            mission_file = folder / "mod" / "zbd" / "alpha" / "readerm1.zbd"
            script_file = folder / "mod" / "alpha.gs"
            cases = ((mission_file, "needs mission 1 of world 'alpha'"), (script_file, "alpha.gs"))
            for removed_file, expected_message in cases:
                saved = removed_file.read_bytes()
                removed_file.unlink()
                with (
                    self.subTest(removed=removed_file.name),
                    self.assertRaisesRegex(RuntimeError, expected_message),
                ):
                    studio_bridge_campaign.check(
                        Path(built["archive"]), self.runtime, self.install, self.library
                    )
                removed_file.write_bytes(saved)

    def test_world_names_the_game_cannot_read_are_refused(self) -> None:
        # The runtime's report accepts these names, but a mission row cannot carry them.
        for world in ("al\tpha", "al pha", "al.pha", "al:pha", "a" * 78):
            with self.subTest(world=world):
                project = _sample_project()
                project["missions"][0]["world"] = world
                problems = campaign.campaign_problems(
                    project, [_make_pack("map_a", worlds=(world,))], {world: ["map_a"]}
                )
                self.assertEqual([problem["code"] for problem in problems], ["map-unusable"])

    def test_mission_without_a_fingerprint_must_accept_the_installed_map(self) -> None:
        project = _sample_project()
        del project["missions"][0]["pack_fingerprint"]
        problems = campaign.campaign_problems(
            project, [_make_pack("map_a")], {"alpha": ["map_a"]}
        )
        self.assertEqual([problem["code"] for problem in problems], ["map-changed"])

    def test_check_refuses_bad_deps_unused_campaign_and_non_campaign_replace(self) -> None:
        folder_a, fp_a = _install_map_pack(
            self.library, "map_a", version="1.2.0", worlds={"alpha": [1]}
        )
        folder_b, fp_b = _install_map_pack(
            self.library, "map_b", version="1.10.0", worlds={"bravo": [1]}
        )
        project = _sample_project(
            campaign_id="check_camp",
            title="Check Campaign",
            missions=[
                {
                    "mission_id": "m1",
                    "pack_id": "map_a",
                    "world": "alpha",
                    "mission_number": 1,
                    "pack_version": "1.2.0",
                    "pack_fingerprint": fp_a,
                },
                {
                    "mission_id": "m2",
                    "pack_id": "map_b",
                    "world": "bravo",
                    "mission_number": 1,
                    "pack_version": "1.10.0",
                    "pack_fingerprint": fp_b,
                },
            ],
        )
        project_path = self.root / "campaign.json"
        project_path.write_text(json.dumps(project, indent=2), encoding="utf-8")

        fake_runtime = FakeContentReportRuntime()
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            built = studio_bridge_campaign.build(
                project_path, self.root / "out", self.runtime, self.install, self.library
            )
        archive = Path(built["archive"])

        # 1. Errored dependency in runtime report.
        before = _tree_digest(self.library)
        errored_runtime = FakeContentReportRuntime(errored_packs={"map_a": "broken map"})
        with (
            patch.object(pack_checker, "run_content_report", errored_runtime),
            self.assertRaisesRegex(RuntimeError, "map_a"),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)
        self.assertEqual(_tree_digest(self.library), before)

        # 2. Campaign item marked used: false.
        unused_runtime = FakeContentReportRuntime(unused_campaigns={"check_camp"})
        with (
            patch.object(pack_checker, "run_content_report", unused_runtime),
            self.assertRaisesRegex(RuntimeError, "left out"),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)
        self.assertEqual(_tree_digest(self.library), before)

        # 3. Replacing an installed non-campaign pack with the same ID is refused.
        clash_folder = _install_non_campaign_pack(self.library, "check_camp")
        clash_before = _tree_digest(self.library)
        with (
            patch.object(pack_checker, "run_content_report", fake_runtime),
            self.assertRaisesRegex(RuntimeError, "campaign="),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)
        self.assertEqual(_tree_digest(self.library), clash_before)
        shutil.rmtree(clash_folder)

        # 4. Replacing an installed campaign pack with the same ID is allowed.
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(self.library / "check_camp")
        replace_before = _tree_digest(self.library)
        with patch.object(pack_checker, "run_content_report", fake_runtime):
            ok_replace = studio_bridge_campaign.check(
                archive, self.runtime, self.install, self.library
            )
            self.assertTrue(ok_replace["ok"])
            self.assertEqual(ok_replace["entry"], "check_camp~check_camp")
        self.assertEqual(_tree_digest(self.library), replace_before)
        shutil.rmtree(self.library / "check_camp")

        # 5. Dependency too old: 1.2.0 < 1.10.0 must compare numerically (not as strings).
        shutil.rmtree(folder_b)
        _install_map_pack(self.library, "map_b", version="1.2.0", worlds={"bravo": [1]})
        old_before = _tree_digest(self.library)
        with (
            patch.object(pack_checker, "run_content_report", fake_runtime),
            self.assertRaisesRegex(RuntimeError, "1.10.0"),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)
        self.assertEqual(_tree_digest(self.library), old_before)

        # 6. Missing dependency (restore map_b so only map_a is missing).
        shutil.rmtree(folder_b)
        _install_map_pack(self.library, "map_b", version="1.10.0", worlds={"bravo": [1]})
        shutil.rmtree(folder_a)
        missing_before = _tree_digest(self.library)
        with (
            patch.object(pack_checker, "run_content_report", fake_runtime),
            self.assertRaisesRegex(RuntimeError, "map_a"),
        ):
            studio_bridge_campaign.check(archive, self.runtime, self.install, self.library)
        self.assertEqual(_tree_digest(self.library), missing_before)

    def test_bridge_dispatch_captures_noisy_diagnostics(self) -> None:
        _install_map_pack(self.library, "map_a", version="1.0.0", worlds={"alpha": [1]})
        noisy_runtime = FakeContentReportRuntime(noisy_output=True)
        with patch.object(pack_checker, "run_content_report", noisy_runtime):
            code, payload = self._run_main(
                [
                    "campaign-maps",
                    "--runtime",
                    str(self.runtime),
                    "--install",
                    str(self.install),
                    "--pack-library",
                    str(self.library),
                ]
            )
        self.assertEqual(code, 0)
        self.assertTrue(payload["ok"])
        self.assertEqual([p["id"] for p in payload["packs"]], ["map_a"])

    def test_isolated_cli_argument_error_and_empty_library(self) -> None:
        # Missing required arguments on each campaign command emits one JSON error.
        for command in (
            "campaign-maps",
            "campaign-validate",
            "campaign-build",
            "campaign-check",
        ):
            with self.subTest(command=command):
                code, payload = _run_bridge_cli(command)
                self.assertEqual(code, 1)
                self.assertEqual(set(payload), {"ok", "context", "message"})
                self.assertFalse(payload["ok"])
                self.assertEqual(payload["context"], "arguments")

        # Empty library runs cleanly under `python -I` and emits one JSON object.
        code, payload = _run_bridge_cli(
            "campaign-maps",
            "--runtime",
            str(self.runtime),
            "--install",
            str(self.install),
            "--pack-library",
            str(self.library),
        )
        self.assertEqual(code, 0, payload)
        self.assertEqual(
            payload,
            {"ok": True, "card_keys_supported": False, "branches_supported": False,
             "runtime_queried": False, "packs": []},
        )


if __name__ == "__main__":
    unittest.main()
