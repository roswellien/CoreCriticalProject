"""Multi-Mission Campaign Architecture and Pack Compiler for MechWarrior 3.

Compiles branching or linear campaign projects into standalone campaign packs
under mods/campaign-packs/<campaign_id>/ with progression validation, salvage
continuity rules, pilot roster management, and a unified multi-stage launcher.
"""

from __future__ import annotations

import io
import json
import os
import re
import stat
import struct
import tempfile
import warnings
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional


def campaign_directory(campaigns_root: Path, campaign_id: str) -> Path:
    """Resolve one campaign directory safely within its root folder."""
    if not isinstance(campaign_id, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", campaign_id):
        raise ValueError("Campaign ID must be 1–64 ASCII letters, digits, hyphens or underscores.")
    root = campaigns_root.resolve()
    destination = (root / campaign_id).resolve()
    if not destination.is_relative_to(root):
        raise ValueError("Campaign directory resolves outside the campaigns folder.")
    return destination


@dataclass
class CampaignMission:
    """A single mission node within a linear or branching campaign graph."""

    mission_id: str
    pack_id: str
    title: str
    briefing_text: str = ""
    theater: str = "Tranquil"
    audio_track: str = "action_theme_1"
    video_intro: str = ""
    video_outro: str = ""
    primary_objectives: List[Dict[str, Any]] = field(default_factory=list)
    secondary_objectives: List[Dict[str, Any]] = field(default_factory=list)
    next_mission_id: Optional[str] = None
    branch_conditions: Dict[str, str] = field(default_factory=dict)
    salvage_config: Dict[str, Any] = field(
        default_factory=lambda: {
            "enabled": True,
            "carryover_chassis": True,
            "carryover_weapons": True,
            "repair_points": 500,
        }
    )
    pilot_roster: List[Dict[str, Any]] = field(default_factory=list)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "mission_id": self.mission_id,
            "pack_id": self.pack_id,
            "title": self.title,
            "briefing_text": self.briefing_text,
            "theater": self.theater,
            "audio_track": self.audio_track,
            "video_intro": self.video_intro,
            "video_outro": self.video_outro,
            "primary_objectives": self.primary_objectives,
            "secondary_objectives": self.secondary_objectives,
            "next_mission_id": self.next_mission_id,
            "branch_conditions": self.branch_conditions,
            "salvage_config": self.salvage_config,
            "pilot_roster": self.pilot_roster,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> CampaignMission:
        return cls(
            mission_id=data.get("mission_id", f"m_{int(id(data))}"),
            pack_id=data.get("pack_id", ""),
            title=data.get("title", "Untitled Mission"),
            briefing_text=data.get("briefing_text", ""),
            theater=data.get("theater", "Tranquil"),
            audio_track=data.get("audio_track", "action_theme_1"),
            video_intro=data.get("video_intro", ""),
            video_outro=data.get("video_outro", ""),
            primary_objectives=data.get("primary_objectives", []),
            secondary_objectives=data.get("secondary_objectives", []),
            next_mission_id=data.get("next_mission_id"),
            branch_conditions=data.get("branch_conditions", {}),
            salvage_config=data.get(
                "salvage_config",
                {
                    "enabled": True,
                    "carryover_chassis": True,
                    "carryover_weapons": True,
                    "repair_points": 500,
                },
            ),
            pilot_roster=data.get("pilot_roster", []),
        )


@dataclass
class CampaignProject:
    """Serializable campaign definition with multi-mission routing and continuity."""

    campaign_id: str
    campaign_title: str
    author: str = "Community Modder"
    version: str = "1.0.0"
    description: str = "Dynamic custom campaign for MechWarrior 3"
    faction: str = "Inner Sphere"  # Inner Sphere, Clan Smoke Jaguar, Mercenary
    theater: str = "Tranquil Sector"
    missions: List[CampaignMission] = field(default_factory=list)
    continuity_rules: Dict[str, Any] = field(
        default_factory=lambda: {
            "salvage_enabled": True,
            "loss_permitted": False,
            "shared_pilots": True,
            "starting_salvage_points": 1000,
        }
    )

    def to_dict(self) -> Dict[str, Any]:
        return {
            "format": "MW3_CAMPAIGN_V1",
            "campaign_id": self.campaign_id,
            "campaign_title": self.campaign_title,
            "author": self.author,
            "version": self.version,
            "description": self.description,
            "faction": self.faction,
            "theater": self.theater,
            "continuity_rules": self.continuity_rules,
            "missions": [m.to_dict() for m in self.missions],
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> CampaignProject:
        missions = [CampaignMission.from_dict(m) for m in data.get("missions", [])]
        return cls(
            campaign_id=data.get("campaign_id", "custom_campaign"),
            campaign_title=data.get("campaign_title", "Custom Campaign"),
            author=data.get("author", "Community Modder"),
            version=data.get("version", "1.0.0"),
            description=data.get("description", ""),
            faction=data.get("faction", "Inner Sphere"),
            theater=data.get("theater", "Tranquil Sector"),
            continuity_rules=data.get(
                "continuity_rules",
                {
                    "salvage_enabled": True,
                    "loss_permitted": False,
                    "shared_pilots": True,
                    "starting_salvage_points": 1000,
                },
            ),
            missions=missions,
        )


class CampaignBuilder:
    """Validates and packages a campaign project into an executable mod directory."""

    def __init__(self, campaigns_root: Path, map_packs_root: Path, game_root: Path):
        self.campaigns_root = Path(campaigns_root)
        self.map_packs_root = Path(map_packs_root)
        self.game_root = Path(game_root)

    def validate_campaign(self, campaign: CampaignProject) -> None:
        """Validate ID constraints, mission continuity, and branch references."""
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", campaign.campaign_id):
            raise ValueError(f"Invalid campaign ID format: {campaign.campaign_id}")

        if not campaign.missions:
            raise ValueError("Campaign must define at least one mission.")

        mission_ids = set()
        for idx, m in enumerate(campaign.missions):
            if not m.mission_id or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", m.mission_id):
                raise ValueError(f"Invalid mission ID format at index {idx}: {m.mission_id}")
            if m.mission_id in mission_ids:
                raise ValueError(f"Duplicate mission ID in campaign: {m.mission_id}")
            mission_ids.add(m.mission_id)

        # Validate branching and next mission pointers
        for m in campaign.missions:
            if m.next_mission_id and m.next_mission_id not in mission_ids:
                raise ValueError(
                    f"Mission '{m.mission_id}' points to unknown next_mission_id: '{m.next_mission_id}'"
                )
            for cond_name, target_id in m.branch_conditions.items():
                if target_id and target_id not in mission_ids:
                    raise ValueError(
                        f"Mission '{m.mission_id}' branch '{cond_name}' points to unknown target: '{target_id}'"
                    )

    def build(self, campaign: CampaignProject) -> Path:
        """Compile campaign manifest and generate multi-stage launcher."""
        self.validate_campaign(campaign)

        self.campaigns_root.mkdir(parents=True, exist_ok=True)
        out_dir = campaign_directory(self.campaigns_root, campaign.campaign_id)
        out_dir.mkdir(parents=True, exist_ok=True)

        # 1. Write campaign.json
        campaign_file = out_dir / "campaign.json"
        campaign_file.write_text(json.dumps(campaign.to_dict(), indent=2), encoding="utf-8")

        # 2. Write manifest.json
        manifest = {
            "format": "MW3_CAMPAIGN_MANIFEST_V1",
            "campaign_id": campaign.campaign_id,
            "campaign_title": campaign.campaign_title,
            "author": campaign.author,
            "version": campaign.version,
            "description": campaign.description,
            "faction": campaign.faction,
            "theater": campaign.theater,
            "total_missions": len(campaign.missions),
            "mission_ids": [m.mission_id for m in campaign.missions],
            "salvage_enabled": campaign.continuity_rules.get("salvage_enabled", True),
        }
        manifest_file = out_dir / "manifest.json"
        manifest_file.write_text(json.dumps(manifest, indent=2), encoding="utf-8")

        # 3. Generate multi-stage interactive launcher: Play Campaign - <id>.cmd
        launcher_file = out_dir / f"Play Campaign - {campaign.campaign_id}.cmd"
        self._generate_campaign_launcher(campaign, launcher_file)

        return out_dir

    def _generate_campaign_launcher(self, campaign: CampaignProject, launcher_path: Path) -> None:
        """Generate a Windows batch / PowerShell interactive campaign runner."""
        mission_menu_lines = []
        mission_dispatch_cases = []

        for idx, m in enumerate(campaign.missions, start=1):
            mission_menu_lines.append(f"echo   [{idx}] {m.title} ({m.mission_id})")
            # Batch case block
            mission_dispatch_cases.append(f"if \"%CHOICE%\"==\"{idx}\" goto run_m_{idx}")

        mission_launch_blocks = []
        for idx, m in enumerate(campaign.missions, start=1):
            pack_id = m.pack_id or campaign.campaign_id
            mission_launch_blocks.append(
                f"""
:run_m_{idx}
echo.
echo ===============================================================================
echo  Executing Mission {idx}: {m.title}
echo ===============================================================================
echo  Map Pack: {pack_id}
echo  Theater:  {m.theater}
echo.
set MW34_CAMPAIGN_ID={campaign.campaign_id}
set MW34_MISSION_ID={m.mission_id}
set MW34_MAP_PACK={pack_id}
set MW34_WEATHER=1

REM Find launcher for this mission's map pack
set PACK_LAUNCHER=%PROJECT_ROOT%\\mods\\map-packs\\{pack_id}\\Play Map - {pack_id}.cmd
if exist "%PACK_LAUNCHER%" (
    call "%PACK_LAUNCHER%"
) else (
    echo [ERROR] Map pack launcher not found: %PACK_LAUNCHER%
    echo Please export map pack '%pack_id%' from Map Studio before launching.
    pause
)
goto menu
"""
            )

        cmd_content = f"""@echo off
setlocal enabledelayedexpansion
title MechWarrior 3 Campaign - {campaign.campaign_title}

set SCRIPT_DIR=%~dp0
set PROJECT_ROOT=%SCRIPT_DIR%..\\..\\..
pushd "%PROJECT_ROOT%"

:menu
cls
echo ===============================================================================
echo  MECHWARRIOR 3 CAMPAIGN: {campaign.campaign_title.upper()}
echo  Author: {campaign.author}   Version: {campaign.version}
echo  Faction: {campaign.faction}   Theater: {campaign.theater}
echo ===============================================================================
echo.
echo Select Mission to Deploy:
echo.
{chr(10).join(mission_menu_lines)}
echo   [Q] Quit Campaign Launcher
echo.
set /p CHOICE="Enter mission choice (1-{len(campaign.missions)}) or Q: "

if /i "%CHOICE%"=="Q" goto done
{chr(10).join(mission_dispatch_cases)}

echo Invalid choice. Please try again.
timeout /t 2 >nul
goto menu

{chr(10).join(mission_launch_blocks)}

:done
popd
exit /b 0
"""
        launcher_path.write_text(cmd_content.strip() + "\n", encoding="utf-8")


# ---------------------------------------------------------------------------
# Schema 3 campaign pack compiler (Mod Studio Campaign section)
# ---------------------------------------------------------------------------

CARD_KEYS_CAPABILITY = "campaign-card-keys"
# The runtime reports this capability (version 1) next to campaign-card-keys when it can
# play campaign branches and a chosen next mission from the campaign file.
BRANCHES_CAPABILITY = "campaign-branches"
# Target word that ends the campaign instead of naming a mission; no mission may use it
# as its ID.
END_TARGET = "end"
# Project-side branch condition names (what the browser tool writes) mapped to the
# condition word the campaign file puts after `branch=`.
BRANCH_CONDITION_FILE_KEYS = {
    "on_secondary_complete": "secondary_complete",
    "on_secondary_failed": "secondary_failed",
}
BRANCHES_UNSUPPORTED_MESSAGE = (
    "This campaign uses branches or a chosen next mission, which the installed game "
    "version cannot play. Update the game, or clear them."
)
CARD_PICTURE_FORMAT = "MW3H-v1"
MAX_CAMPAIGN_MISSIONS = 99
MAX_CAMPAIGN_MAP_PACKS = 32
MAX_CAMPAIGN_TITLE_CHARS = 80
MAX_MANIFEST_AUTHOR_CHARS = 80
MAX_MANIFEST_DESCRIPTION_CHARS = 2000
MAX_CARD_AUTHOR_BYTES = 80
MAX_CARD_DESCRIPTION_BYTES = 300
MAX_CARD_PICTURE_BYTES = 64 * 1024 * 1024
MAX_CARD_PICTURE_INPUT_SIDE = 8192
MAX_CARD_PICTURE_OUTPUT_SIDE = 1024
ALLOWED_CARD_PICTURE_FORMATS = frozenset({"PNG", "JPEG", "BMP"})

# One ID serves as both the schema 3 pack ID and the campaign file stem
# (campaign_load caps the stem at 32 ASCII letters, digits, _ and -).
CAMPAIGN_ID_PATTERN = re.compile(r"[a-z0-9][a-z0-9_-]{0,31}", re.ASCII)
MISSION_ID_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", re.ASCII)
SEMVER_PATTERN = re.compile(r"[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}", re.ASCII)
# A mission row splits on spaces and tabs, so the game reads a world as one plain word. The pack
# lists each mission as "<world>/<n>" in at most 80 characters, which leaves 77 for the world.
WORLD_NAME_PATTERN = re.compile(r"[^\s/\\.:]{1,77}")
# Reserved Windows device names cannot be safe filenames for <id>.txt or pack folders.
WINDOWS_DEVICE_NAME_PATTERN = re.compile(
    r"(CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9]|LPT[0-9])",
    re.IGNORECASE | re.ASCII,
)
# Official campaign entries live directly under campaigns/ and cannot be reused.
RESERVED_CAMPAIGN_IDS = frozenset({"mw3", "ia", "mp"})


@dataclass(frozen=True)
class MapMission:
    """One playable mission inside an installed map pack."""

    world: str
    number: int
    has_script: bool = True


@dataclass(frozen=True)
class InstalledMapPack:
    """Summary of one installed map pack as seen by Mod Studio."""

    id: str
    name: str
    version: str
    fingerprint: str
    folder: Path
    usable: bool
    problem: str
    worlds: tuple[str, ...]
    missions: tuple[MapMission, ...]


class CampaignProblemsError(Exception):
    """Raised when a campaign project has validation problems and cannot be built."""

    def __init__(self, problems: list[dict[str, Any]]) -> None:
        self.problems = list(problems)
        super().__init__("\n".join(problem["message"] for problem in self.problems))


def _problem(code: str, message: str, mission: int | None = None) -> dict[str, Any]:
    return {"code": code, "message": message, "mission": mission}


def _has_control_character(text: str, *, allow_newlines: bool = False) -> bool:
    """Return True if text has a C0/C1 control character not allowed in this field."""
    for character in text:
        code_point = ord(character)
        if allow_newlines and character in ("\n", "\r", "\t"):
            continue
        if code_point <= 0x1F or 0x7F <= code_point <= 0x9F:
            return True
    return False


def _normalize_world_owners(world_owners: dict[str, list[str]]) -> dict[str, list[str]]:
    """Fold keys and deduplicate owner IDs while preserving first-seen order."""
    normalized: dict[str, list[str]] = {}
    for world, owners in world_owners.items():
        if not isinstance(world, str):
            continue
        bucket = normalized.setdefault(world.casefold(), [])
        for owner in owners:
            if isinstance(owner, str) and owner and owner not in bucket:
                bucket.append(owner)
    return normalized


def _unique_mission_pack_ids(missions: list[Any]) -> list[str]:
    """Return chosen map pack IDs once each, in first-use order."""
    seen: set[str] = set()
    ordered: list[str] = []
    for entry in missions:
        if not isinstance(entry, dict):
            continue
        pack_id = entry.get("pack_id")
        world = entry.get("world")
        mission_number = entry.get("mission_number")
        has_valid_triple = (
            isinstance(pack_id, str)
            and bool(pack_id.strip())
            and isinstance(world, str)
            and bool(world.strip())
            and type(mission_number) is int
            and 1 <= mission_number <= MAX_CAMPAIGN_MISSIONS
        )
        if has_valid_triple and pack_id not in seen:
            seen.add(pack_id)
            ordered.append(pack_id)
    return ordered


def _validate_campaign_header(
    project: dict[str, Any],
    used_pack_ids: list[str],
    problems: list[dict[str, Any]],
) -> None:
    """Validate top-level campaign metadata and append every problem found."""
    campaign_id = project.get("campaign_id")
    if not isinstance(campaign_id, str) or not CAMPAIGN_ID_PATTERN.fullmatch(campaign_id):
        problems.append(
            _problem(
                "campaign-id",
                "Campaign ID must be 1 to 32 lowercase letters, digits, hyphens or "
                "underscores, starting with a letter or digit.",
            )
        )
    else:
        folded_id = campaign_id.casefold()
        used_pack_ids_folded = {pack_id.casefold() for pack_id in used_pack_ids}
        if WINDOWS_DEVICE_NAME_PATTERN.fullmatch(campaign_id):
            problems.append(
                _problem(
                    "campaign-id",
                    f"Campaign ID '{campaign_id}' is a reserved Windows device name; "
                    "choose a different campaign ID.",
                )
            )
        elif folded_id in RESERVED_CAMPAIGN_IDS:
            problems.append(
                _problem(
                    "campaign-id",
                    f"Campaign ID '{campaign_id}' is reserved by the game; choose a "
                    "different campaign ID.",
                )
            )
        elif folded_id in used_pack_ids_folded:
            problems.append(
                _problem(
                    "campaign-id",
                    f"Campaign ID '{campaign_id}' matches one of this campaign's map "
                    "packs; choose a distinct campaign ID so installing does not replace "
                    "that map pack.",
                )
            )

    title = project.get("campaign_title")
    if not isinstance(title, str) or not title.strip():
        problems.append(
            _problem(
                "campaign-title",
                "Campaign title is required; enter a one-line title up to 80 characters.",
            )
        )
    elif (
        len(title) > MAX_CAMPAIGN_TITLE_CHARS
        or _has_control_character(title)
        or any(ch in "\\/:" for ch in title)
    ):
        problems.append(
            _problem(
                "campaign-title",
                "Campaign title must be one line of 1 to 80 characters without control "
                "characters or \\, / or :.",
            )
        )

    version = project.get("version")
    if not isinstance(version, str) or not SEMVER_PATTERN.fullmatch(version):
        problems.append(
            _problem(
                "campaign-version",
                "Campaign version must have three numbers such as 1.0.0.",
            )
        )

    if "author" in project:
        author = project["author"]
        if not isinstance(author, str):
            problems.append(
                _problem(
                    "campaign-author",
                    "Campaign author must be text; enter a single line up to 80 characters.",
                )
            )
        elif len(author) > MAX_MANIFEST_AUTHOR_CHARS or _has_control_character(author):
            problems.append(
                _problem(
                    "campaign-author",
                    "Campaign author must be one line of at most 80 characters with no "
                    "control characters.",
                )
            )

    if "description" in project:
        description = project["description"]
        if not isinstance(description, str):
            problems.append(
                _problem(
                    "campaign-description",
                    "Campaign description must be text up to 2000 characters.",
                )
            )
        elif (
            len(description) > MAX_MANIFEST_DESCRIPTION_CHARS
            or _has_control_character(description, allow_newlines=True)
        ):
            problems.append(
                _problem(
                    "campaign-description",
                    "Campaign description must be at most 2000 characters with no "
                    "control characters.",
                )
            )


class _CardPictureError(ValueError):
    """Raised when a campaign's card picture fails validation or decoding."""


def _is_link(path: Path) -> bool:
    """Return True for symlinks and Windows reparse points such as junctions."""
    if path.is_symlink():
        return True
    if os.name == "nt":
        try:
            attributes = os.lstat(path).st_file_attributes
        except OSError:
            return False
        return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    return False


def _is_plain_filename(name: str) -> bool:
    """Return True when name is one safe file name directly in the project folder."""
    if not name or len(name) > 240:
        return False
    if "/" in name or "\\" in name or name in (".", ".."):
        return False
    if name.endswith((".", " ")):
        return False
    if _has_control_character(name) or any(ch in '<>:"|?*' for ch in name):
        return False
    stem_before_dot = name.split(".", 1)[0]
    if WINDOWS_DEVICE_NAME_PATTERN.fullmatch(stem_before_dot):
        return False
    return True


def _decode_card_picture(project_dir: Path, filename: str) -> Any:
    """Validate and decode a project card picture without following links or bombs."""
    picture_path = Path(project_dir) / filename
    if _is_link(picture_path):
        raise _CardPictureError(
            f"Card picture '{filename}' is a symbolic link or junction; replace it with "
            "a regular PNG, JPEG or BMP file in the project folder or remove the picture."
        )
    try:
        metadata = os.lstat(picture_path)
    except FileNotFoundError as error:
        raise _CardPictureError(
            f"Card picture '{filename}' is missing from the project folder; choose "
            "another PNG, JPEG or BMP file or remove the picture."
        ) from error
    except OSError as error:
        raise _CardPictureError(
            f"Card picture '{filename}' could not be read ({error}); choose a readable "
            "PNG, JPEG or BMP file or remove the picture."
        ) from error

    if not stat.S_ISREG(metadata.st_mode):
        raise _CardPictureError(
            f"Card picture '{filename}' is not a regular file; replace it with a PNG, "
            "JPEG or BMP file or remove the picture."
        )
    if metadata.st_size > MAX_CARD_PICTURE_BYTES:
        raise _CardPictureError(
            f"Card picture '{filename}' is over 64 MiB; choose a smaller PNG, JPEG or "
            "BMP file or remove the picture."
        )

    try:
        with picture_path.open("rb") as stream:
            raw = stream.read(MAX_CARD_PICTURE_BYTES + 1)
    except OSError as error:
        raise _CardPictureError(
            f"Card picture '{filename}' could not be read ({error}); choose a readable "
            "PNG, JPEG or BMP file or remove the picture."
        ) from error
    if len(raw) > MAX_CARD_PICTURE_BYTES:
        raise _CardPictureError(
            f"Card picture '{filename}' is over 64 MiB; choose a smaller PNG, JPEG or "
            "BMP file or remove the picture."
        )

    try:
        from PIL import Image, ImageOps, UnidentifiedImageError
    except ImportError as error:
        raise _CardPictureError(
            f"Card picture '{filename}' could not be checked because Pillow is not "
            "installed; install Pillow or remove the picture."
        ) from error

    # Guard against decompression bombs before decoding pixel data: Pillow parses
    # only the header during open(), and raises DecompressionBombError on extreme sizes.
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", Image.DecompressionBombWarning)
            opened = Image.open(
                io.BytesIO(raw), formats=tuple(sorted(ALLOWED_CARD_PICTURE_FORMATS))
            )
    except Image.DecompressionBombError as error:
        raise _CardPictureError(
            f"Card picture '{filename}' is over {MAX_CARD_PICTURE_INPUT_SIDE} pixels on "
            "a side; resize it to at most 8192x8192 or choose another picture."
        ) from error
    except (UnidentifiedImageError, OSError, ValueError, SyntaxError, EOFError) as error:
        raise _CardPictureError(
            f"Card picture '{filename}' cannot be read as a PNG, JPEG or BMP image; "
            "choose a valid PNG, JPEG or BMP file or remove the picture."
        ) from error

    try:
        image_format = opened.format
        width, height = opened.size
        if image_format not in ALLOWED_CARD_PICTURE_FORMATS:
            raise _CardPictureError(
                f"Card picture '{filename}' is not a PNG, JPEG or BMP image; choose a "
                "PNG, JPEG or BMP file or remove the picture."
            )
        if (
            width < 1
            or height < 1
            or width > MAX_CARD_PICTURE_INPUT_SIDE
            or height > MAX_CARD_PICTURE_INPUT_SIDE
        ):
            raise _CardPictureError(
                f"Card picture '{filename}' is {width}x{height}, over "
                f"{MAX_CARD_PICTURE_INPUT_SIDE} pixels on a side; resize it to at most "
                "8192x8192 or choose another picture."
            )
        opened.load()
        oriented = ImageOps.exif_transpose(opened)
    except _CardPictureError:
        opened.close()
        raise
    except (OSError, ValueError, SyntaxError, EOFError) as error:
        opened.close()
        raise _CardPictureError(
            f"Card picture '{filename}' cannot be decoded as a PNG, JPEG or BMP image; "
            "choose a valid PNG, JPEG or BMP file or remove the picture."
        ) from error

    if oriented is not opened:
        opened.close()
    return oriented


def _encode_card_picture_mw3h(image: Any) -> bytes:
    """Convert an oriented Pillow image to opaque <=1024x1024 MW3H-v1 bytes."""
    from PIL import Image

    resample = getattr(Image, "Resampling", Image).LANCZOS
    rgba = image.convert("RGBA")
    try:
        black_background = Image.new("RGBA", rgba.size, (0, 0, 0, 255))
        try:
            opaque = Image.alpha_composite(black_background, rgba)
        finally:
            black_background.close()
    finally:
        if rgba is not image:
            rgba.close()

    try:
        width, height = opaque.size
        if width > MAX_CARD_PICTURE_OUTPUT_SIDE or height > MAX_CARD_PICTURE_OUTPUT_SIDE:
            if width >= height:
                target_width = MAX_CARD_PICTURE_OUTPUT_SIDE
                target_height = max(
                    1, round(height * MAX_CARD_PICTURE_OUTPUT_SIDE / width)
                )
            else:
                target_height = MAX_CARD_PICTURE_OUTPUT_SIDE
                target_width = max(
                    1, round(width * MAX_CARD_PICTURE_OUTPUT_SIDE / height)
                )
            final_image = opaque.resize((target_width, target_height), resample)
        else:
            final_image = opaque
        try:
            out_width, out_height = final_image.size
            header = struct.pack(
                "<4sII4f", b"MW3H", out_width, out_height, 0.0, 0.0, 1.0, 1.0
            )
            return header + final_image.tobytes("raw", "RGBA")
        finally:
            if final_image is not opaque:
                final_image.close()
    finally:
        opaque.close()


def _validate_card_picture(
    project: dict[str, Any],
    project_dir: Path | None,
    problems: list[dict[str, Any]],
) -> None:
    """Validate optional campaign.json card_picture and append any campaign-picture problem."""
    if "card_picture" not in project:
        return
    picture = project["card_picture"]
    if not isinstance(picture, str):
        problems.append(
            _problem(
                "campaign-picture",
                "Card picture must be a plain file name in the project folder; choose "
                "a PNG, JPEG or BMP file or remove card_picture.",
            )
        )
        return
    if not picture:
        return
    if not _is_plain_filename(picture):
        problems.append(
            _problem(
                "campaign-picture",
                f"Card picture '{picture}' must be a plain file name directly in the "
                "project folder with no folder path; choose a PNG, JPEG or BMP file in "
                "the project folder or remove the picture.",
            )
        )
        return
    if project_dir is None:
        problems.append(
            _problem(
                "campaign-picture",
                f"Card picture '{picture}' cannot be found because no project folder "
                "was given; check the campaign from its project folder or remove the "
                "picture.",
            )
        )
        return
    try:
        decoded = _decode_card_picture(Path(project_dir), picture)
        decoded.close()
    except _CardPictureError as error:
        problems.append(_problem("campaign-picture", str(error)))


def _card_key_problems(
    project: dict[str, Any],
    existing_codes: set[str],
) -> list[dict[str, Any]]:
    """Validate campaign-file card key limits when the runtime supports card keys.

    Checks the stripped text that campaign_file_text actually writes, so a
    whitespace-only description is omitted without error.
    """
    problems: list[dict[str, Any]] = []
    if "campaign-author" not in existing_codes:
        author = project.get("author", "")
        if isinstance(author, str):
            stripped_author = author.strip()
            if stripped_author:
                author_bytes = len(stripped_author.encode("utf-8"))
                if (
                    _has_control_character(stripped_author)
                    or author_bytes > MAX_CARD_AUTHOR_BYTES
                ):
                    problems.append(
                        _problem(
                            "campaign-author",
                            "Campaign card author must be one line of at most 80 UTF-8 bytes; "
                            "shorten the author field.",
                        )
                    )

    if "campaign-description" not in existing_codes:
        description = project.get("description", "")
        if isinstance(description, str):
            stripped_description = description.strip()
            if stripped_description:
                description_bytes = len(stripped_description.encode("utf-8"))
                has_line_break = "\n" in stripped_description or "\r" in stripped_description
                if (
                    has_line_break
                    or _has_control_character(stripped_description)
                    or description_bytes > MAX_CARD_DESCRIPTION_BYTES
                ):
                    problems.append(
                        _problem(
                            "campaign-description",
                            "Campaign card description must be one line of at most 300 UTF-8 "
                            "bytes; shorten it or remove line breaks.",
                        )
                    )
    return problems


def _normalized_target(value: Any) -> str | None:
    """Return a branch target string, or None when the value means "no target".

    ``None`` and ``""`` both mean no target; ``"end"`` ends the campaign and any other
    string names a mission ID.
    """
    if isinstance(value, str) and value != "":
        return value
    return None


def _project_uses_branches(missions_list: list[Any]) -> bool:
    """Return True when any mission has a next mission or branch target.

    A target is any non-empty string, including ``"end"``: a chosen next mission plays
    differently from the default next line, so it needs the capability too.
    """
    for entry in missions_list:
        if not isinstance(entry, dict):
            continue
        if _normalized_target(entry.get("next_mission_id")) is not None:
            return True
        branches = entry.get("branch_conditions")
        if isinstance(branches, dict):
            for target in branches.values():
                if _normalized_target(target) is not None:
                    return True
    return False


def _validate_mission_branches(
    mission: dict[str, Any],
    index: int,
    ordered_mission_ids: list[str | None],
    problems: list[dict[str, Any]],
) -> None:
    """Validate next_mission_id and branch_conditions pointers for one mission.

    A target is ``"end"`` or the ID of a mission later in the list; targeting an earlier
    mission or the mission itself is a problem that names both missions, because the
    runtime's save filing cannot hold loops. The game compares IDs and ``end`` without
    regard to case, so these checks do too. ``ordered_mission_ids`` holds one entry per
    mission in file order (``None`` where a mission has no usable ID), so slicing it by
    the mission's own index keeps every later mission in ``later_ids``.
    """
    position = index + 1
    mission_id = mission.get("mission_id")
    mission_label = f"'{mission_id}'" if isinstance(mission_id, str) and mission_id else ""
    origin = f"Mission {position} {mission_label}".rstrip()
    folded_ids = [
        ordered_id.lower() if ordered_id is not None else None
        for ordered_id in ordered_mission_ids
    ]
    all_ids = {folded for folded in folded_ids if folded is not None}
    later_ids = {folded for folded in folded_ids[index + 1 :] if folded is not None}

    def check_target(label: str, target: Any) -> None:
        normalized = _normalized_target(target)
        if normalized is None:
            if target is not None and not isinstance(target, str):
                problems.append(
                    _problem(
                        "branch-target",
                        f"{origin} has an invalid {label} target; set it to a mission ID "
                        "or 'end', or clear it.",
                        index,
                    )
                )
            return
        # The game lowercases byte-wise (std::tolower), so a target with non-ASCII
        # characters never matches an ID or "end": Python's .lower() would fold
        # U+212A KELVIN SIGN to "k" and let "\u212a1" pass as mission "k1".
        if normalized.isascii():
            folded = normalized.lower()
            if folded == END_TARGET or folded in later_ids:
                return
            if folded in all_ids:
                problems.append(
                    _problem(
                        "branch-target",
                        f"{origin} targets '{normalized}' with {label}, but a target must be "
                        "a later mission in the list.",
                        index,
                    )
                )
                return
        problems.append(
            _problem(
                "branch-target",
                f"{origin} {label} points to unknown mission '{normalized}'; update "
                "or clear the target.",
                index,
            )
        )

    check_target("next mission", mission.get("next_mission_id"))

    branches = mission.get("branch_conditions")
    if branches is None:
        return
    if not isinstance(branches, dict):
        problems.append(
            _problem(
                "branch-target",
                f"{origin} has invalid branch_conditions; fix or clear its branch targets.",
                index,
            )
        )
        return
    for condition_name, target_id in branches.items():
        if condition_name not in BRANCH_CONDITION_FILE_KEYS:
            problems.append(
                _problem(
                    "branch-condition",
                    f"{origin} has unknown branch condition '{condition_name}'; the two "
                    "conditions are on_secondary_complete and on_secondary_failed.",
                    index,
                )
            )
            continue
        check_target(f"branch '{condition_name}'", target_id)


def _validate_mission_map(
    mission: dict[str, Any],
    index: int,
    packs_by_id: dict[str, InstalledMapPack],
    world_owners: dict[str, list[str]],
    problems: list[dict[str, Any]],
) -> None:
    """Validate one mission's map pack, version/fingerprint, script and world ownership."""
    position = index + 1
    pack_id = mission.get("pack_id")
    world = mission.get("world")
    mission_number = mission.get("mission_number")

    valid_pack_id = isinstance(pack_id, str) and bool(pack_id.strip())
    valid_world = isinstance(world, str) and bool(world.strip())
    # bool is a subclass of int in Python, so reject True/False explicitly.
    valid_number = type(mission_number) is int and 1 <= mission_number <= MAX_CAMPAIGN_MISSIONS
    if not (valid_pack_id and valid_world and valid_number):
        problems.append(
            _problem(
                "mission-unchosen",
                f"Mission {position} has no chosen map mission; choose a map pack, "
                "world and mission number (1 to 99).",
                index,
            )
        )
        return

    if not WORLD_NAME_PATTERN.fullmatch(world):
        problems.append(
            _problem(
                "map-unusable",
                f"Mission {position} uses a world name from map pack '{pack_id}' that a "
                "campaign cannot use; world names must be one word of at most 77 characters "
                "without /, \\, . or :. Choose another mission.",
                index,
            )
        )
        return

    owners = world_owners.get(world.casefold(), [])
    if len(owners) > 1:
        owner_list = ", ".join(owners)
        problems.append(
            _problem(
                "world-clash",
                f"Mission {position} uses world '{world}', which is declared by multiple "
                f"installed sources ({owner_list}); uninstall the conflicting pack or "
                "choose a different world.",
                index,
            )
        )

    pack = packs_by_id.get(pack_id)
    if pack is None:
        problems.append(
            _problem(
                "map-missing",
                f"Mission {position} needs map pack '{pack_id}', which is not installed; "
                "install that map pack or choose a different mission.",
                index,
            )
        )
        return

    if not pack.usable:
        detail = f" ({pack.problem})" if pack.problem else ""
        problems.append(
            _problem(
                "map-unusable",
                f"Mission {position} uses map pack '{pack.id}', which the runtime cannot "
                f"use{detail}; fix or reinstall '{pack.id}' or choose another mission.",
                index,
            )
        )
        return

    recorded_version = mission.get("pack_version")
    recorded_fingerprint = mission.get("pack_fingerprint")
    version_bad_type = recorded_version is not None and not isinstance(recorded_version, str)
    fingerprint_bad_type = recorded_fingerprint is not None and not isinstance(
        recorded_fingerprint, str
    )
    if not recorded_fingerprint and not fingerprint_bad_type:
        # Without a fingerprint a changed map could not be told from the one chosen.
        problems.append(
            _problem(
                "map-changed",
                f"Mission {position} does not record which copy of map pack '{pack.id}' it "
                "was made with; accept the map update to use the installed one.",
                index,
            )
        )
    version_changed = bool(recorded_version) and recorded_version != pack.version
    fingerprint_changed = bool(recorded_fingerprint) and recorded_fingerprint != pack.fingerprint
    if version_bad_type or fingerprint_bad_type or version_changed or fingerprint_changed:
        problems.append(
            _problem(
                "map-changed",
                f"Mission {position} references an older copy of map pack '{pack.id}' "
                f"(installed version {pack.version}); accept the map update or re-select "
                "the mission.",
                index,
            )
        )

    matched_mission: MapMission | None = None
    for candidate in pack.missions:
        if candidate.world.casefold() == world.casefold() and candidate.number == mission_number:
            matched_mission = candidate
            break

    if matched_mission is None:
        problems.append(
            _problem(
                "map-mission-missing",
                f"Mission {position} uses '{world}/{mission_number}', which map pack "
                f"'{pack.id}' does not provide; choose an available mission from "
                f"'{pack.id}' or reinstall the pack.",
                index,
            )
        )
    elif not matched_mission.has_script:
        problems.append(
            _problem(
                "map-script-missing",
                f"Mission {position} uses world '{world}' in map pack '{pack.id}', "
                f"which is missing '{world}.gs'; add the world build script or choose "
                "another mission.",
                index,
            )
        )


def campaign_problems(
    project: dict[str, Any],
    packs: list[InstalledMapPack],
    world_owners: dict[str, list[str]],
    card_keys_supported: bool = False,
    branches_supported: bool | None = False,
    project_dir: Path | None = None,
) -> list[dict[str, Any]]:
    """Collect every validation problem in a campaign project without raising.

    Returns a list of ``{"code": str, "message": str, "mission": int | None}`` dicts
    where ``mission`` is a zero-based index or ``None`` for campaign-wide issues.
    ``world_owners`` maps each casefolded world name to the IDs of all installed
    sources declaring that world. When ``card_keys_supported`` is True, tighter
    campaign-file card key limits are checked too. When ``branches_supported`` is
    False, a project that uses branches or a chosen next mission gets a
    ``branches-unsupported`` problem, because exporting without them would silently
    change the story; ``None`` means the runtime was never asked, so no claim is made
    about the installed game. ``project_dir`` is the campaign project folder used to
    validate an optional ``card_picture`` file.
    """
    problems: list[dict[str, Any]] = []
    project_data = project if isinstance(project, dict) else {}
    raw_missions = project_data.get("missions")
    missions_list = raw_missions if isinstance(raw_missions, list) else []
    used_pack_ids = _unique_mission_pack_ids(missions_list)

    _validate_campaign_header(project_data, used_pack_ids, problems)
    _validate_card_picture(project_data, project_dir, problems)
    if card_keys_supported:
        existing_codes = {problem["code"] for problem in problems}
        problems.extend(_card_key_problems(project_data, existing_codes))

    if not isinstance(raw_missions, list) or not raw_missions:
        problems.append(
            _problem(
                "campaign-empty",
                "Campaign has no missions; add at least one mission from an installed "
                "map pack.",
            )
        )
        return problems

    if len(missions_list) > MAX_CAMPAIGN_MISSIONS:
        problems.append(
            _problem(
                "campaign-too-long",
                f"Campaign has {len(missions_list)} missions, more than the runtime "
                f"limit of {MAX_CAMPAIGN_MISSIONS}; remove extra missions.",
            )
        )

    if len(used_pack_ids) > MAX_CAMPAIGN_MAP_PACKS:
        problems.append(
            _problem(
                "map-limit",
                f"Campaign uses {len(used_pack_ids)} map packs, more than the manifest "
                f"limit of {MAX_CAMPAIGN_MAP_PACKS} dependencies; use fewer map packs.",
            )
        )

    packs_by_id = {pack.id: pack for pack in packs}
    normalized_owners = _normalize_world_owners(world_owners)

    # First pass collects the mission IDs in file order, one entry per mission (None
    # where the entry is malformed or its ID is invalid), so branch validation can
    # require every target to be a later mission by position, not just a known one.
    ordered_mission_ids: list[str | None] = []
    for entry in missions_list:
        mission_id = entry.get("mission_id") if isinstance(entry, dict) else None
        if isinstance(mission_id, str) and MISSION_ID_PATTERN.fullmatch(mission_id):
            ordered_mission_ids.append(mission_id)
        else:
            ordered_mission_ids.append(None)

    seen_mission_ids: set[str] = set()
    for index, entry in enumerate(missions_list):
        position = index + 1
        if not isinstance(entry, dict):
            problems.append(
                _problem(
                    "mission-id",
                    f"Mission {position} is malformed; give it a valid mission ID.",
                    index,
                )
            )
            problems.append(
                _problem(
                    "mission-unchosen",
                    f"Mission {position} is malformed; choose a map pack, world and "
                    "mission number (1 to 99).",
                    index,
                )
            )
            continue

        mission_id = entry.get("mission_id")
        if not isinstance(mission_id, str) or not MISSION_ID_PATTERN.fullmatch(mission_id):
            problems.append(
                _problem(
                    "mission-id",
                    f"Mission {position} needs an ID of 1 to 64 ASCII letters, digits, "
                    "hyphens or underscores.",
                    index,
                )
            )
        elif mission_id.lower() == END_TARGET:
            # The campaign file reads `end`, in any case, as "the campaign ends here", so no
            # mission may carry it as its ID.
            problems.append(
                _problem(
                    "mission-id",
                    f"Mission {position} uses the reserved ID 'end'; choose another "
                    "mission ID.",
                    index,
                )
            )
        elif mission_id.lower() in seen_mission_ids:
            problems.append(
                _problem(
                    "mission-id",
                    f"Mission {position} reuses mission ID '{mission_id}'; give each "
                    "mission a unique ID.",
                    index,
                )
            )
        else:
            seen_mission_ids.add(mission_id.lower())

        _validate_mission_branches(entry, index, ordered_mission_ids, problems)
        _validate_mission_map(entry, index, packs_by_id, normalized_owners, problems)

    if _project_uses_branches(missions_list) and branches_supported is False:
        # Never leave a branch out silently: the exported file would tell a
        # different story from the project. None means the runtime was not asked,
        # so the installed game is not blamed without an answer.
        problems.append(_problem("branches-unsupported", BRANCHES_UNSUPPORTED_MESSAGE))

    return problems


def _mission_headings(missions: list[dict[str, Any]]) -> list[str]:
    """Give the ``op=`` heading of each mission, or nothing when no mission has a title.

    The game shows the heading as the mission's name. A heading stays in force until the next
    one, so beside titled missions an untitled one needs its own or it would take the title
    before it.
    """
    titles = []
    for mission in missions:
        title = mission.get("title")
        if not isinstance(title, str):
            title = ""
        words = "".join(c if c.isprintable() else " " for c in title).split()
        # The game reads a word such as "bases=2" in a heading as a setting.
        heading = " ".join(word for word in words if not word.lower().startswith("bases="))
        titles.append(heading[:MAX_CAMPAIGN_TITLE_CHARS].rstrip())
    if not any(titles):
        return []
    return [title or f"Mission {position}" for position, title in enumerate(titles, start=1)]


def campaign_file_text(
    project: dict[str, Any], card_keys_supported: bool, branches_supported: bool | None = False
) -> str:
    """Format the runtime campaign file ``mod/<id>.txt`` with LF line endings.

    Branch lines (``id=`` on every mission line, then ``next=`` and ``branch=`` under
    the mission they belong to) are written only for a project that uses branches; any
    other project's file stays exactly the plain mission list. A project that uses
    branches without a confirmed capability (False or None, i.e. the runtime was not
    asked) is refused instead of dropping them.
    """
    if card_keys_supported:
        card_problems = _card_key_problems(project, set())
        if card_problems:
            raise CampaignProblemsError(card_problems)

    missions = project["missions"]
    uses_branches = _project_uses_branches(missions)
    if uses_branches and not branches_supported:
        raise CampaignProblemsError(
            [_problem("branches-unsupported", BRANCHES_UNSUPPORTED_MESSAGE)]
        )

    lines = [f"name={project['campaign_title'].strip()}"]
    if card_keys_supported:
        author = project.get("author", "")
        if isinstance(author, str) and author.strip():
            lines.append(f"author={author.strip()}")
        description = project.get("description", "")
        if isinstance(description, str) and description.strip():
            lines.append(f"description={description.strip()}")
        card_picture = project.get("card_picture", "")
        if isinstance(card_picture, str) and card_picture:
            lines.append(f"picture={project['campaign_id'].strip()}-card.rgba")

    headings = _mission_headings(missions)
    for index, mission in enumerate(missions):
        if headings:
            lines.append(f"op={headings[index]}")
        line = f"mission={mission['world']} {mission['mission_number']}"
        mission_id = mission.get("mission_id")
        if uses_branches and isinstance(mission_id, str) and mission_id:
            # Every mission carries its ID when branches are used, so targets are
            # readable even on lines that are not themselves a target.
            line += f" id={mission_id}"
        lines.append(line)
        if not uses_branches:
            continue
        next_id = _normalized_target(mission.get("next_mission_id"))
        if next_id is not None:
            lines.append(f"next={next_id}")
        branches = mission.get("branch_conditions")
        if isinstance(branches, dict):
            for condition, file_key in BRANCH_CONDITION_FILE_KEYS.items():
                target = _normalized_target(branches.get(condition))
                if target is not None:
                    lines.append(f"branch={file_key} {target}")

    return "\n".join(lines) + "\n"


def mod_txt_text(
    project: dict[str, Any],
    packs_by_id: dict[str, InstalledMapPack],
) -> str:
    """Format ``mod/mod.txt`` with LF line endings and installed dependency versions."""
    lines = [
        f"name={project['campaign_title'].strip()}",
        f"version={project['version'].strip()}",
    ]
    author = project.get("author", "")
    if isinstance(author, str) and author.strip():
        lines.append(f"author={author.strip()}")
    lines.extend(
        [
            "for=mw3 1.2",
            "kind=campaign",
            f"campaign={project['campaign_id'].strip()}.txt",
        ]
    )

    for pack_id in _unique_mission_pack_ids(project["missions"]):
        installed_pack = packs_by_id[pack_id]
        lines.append(f"needs={pack_id} {installed_pack.version}")

    return "\n".join(lines) + "\n"


def build_mw3pack(
    project: dict[str, Any],
    packs: list[InstalledMapPack],
    world_owners: dict[str, list[str]],
    output_dir: Path,
    *,
    card_keys_supported: bool,
    branches_supported: bool | None = False,
    project_dir: Path | None = None,
) -> Path:
    """Validate and compile a campaign project into a schema 3 ``.mw3pack`` archive.

    Export refuses a branching project unless ``branches_supported`` is confirmed True;
    False or None (the runtime was not asked) both mean the capability is unconfirmed.
    """
    problems = campaign_problems(
        project,
        packs,
        world_owners,
        card_keys_supported=card_keys_supported,
        branches_supported=branches_supported,
        project_dir=project_dir,
    )
    if problems:
        raise CampaignProblemsError(problems)

    # Imported lazily because mod tools run with `python -I` and the bridge sets
    # sys.path before calling into editor.core.campaign.
    import pack_builder

    packs_by_id = {pack.id: pack for pack in packs}
    unique_pack_ids = _unique_mission_pack_ids(project["missions"])
    campaign_id = project["campaign_id"].strip()
    campaign_title = project["campaign_title"].strip()
    version = project["version"].strip()
    author = project.get("author", "")
    description = project.get("description", "")
    card_picture = project.get("card_picture", "")

    card_picture_bytes: bytes | None = None
    card_picture_pack_path = f"mod/{campaign_id}-card.rgba"
    if card_keys_supported and isinstance(card_picture, str) and card_picture:
        if project_dir is None:
            raise CampaignProblemsError(
                [
                    _problem(
                        "campaign-picture",
                        f"Card picture '{card_picture}' cannot be found because no "
                        "project folder was given; build the campaign from its project "
                        "folder or remove the picture.",
                    )
                ]
            )
        try:
            oriented = _decode_card_picture(Path(project_dir), card_picture)
            try:
                card_picture_bytes = _encode_card_picture_mw3h(oriented)
            finally:
                oriented.close()
        except _CardPictureError as error:
            raise CampaignProblemsError([_problem("campaign-picture", str(error))]) from error

    manifest: dict[str, Any] = {
        "schema_version": 3,
        "game_id": "mw3",
        "id": campaign_id,
        "name": campaign_title,
        "version": version,
    }
    if isinstance(author, str) and author.strip():
        manifest["author"] = author.strip()
    if isinstance(description, str) and description:
        manifest["description"] = description
    manifest["gameplay"] = {"root": "mod"}
    manifest["dependencies"] = [
        {"id": pack_id, "min_version": packs_by_id[pack_id].version}
        for pack_id in unique_pack_ids
    ]
    if card_picture_bytes is not None:
        # pack_builder preserves per-file format declarations from pack.json's files
        # table while recomputing SHA-256 hashes and byte sizes for every file.
        manifest["files"] = {card_picture_pack_path: {"format": CARD_PICTURE_FORMAT}}

    mod_text = mod_txt_text(project, packs_by_id)
    campaign_text = campaign_file_text(project, card_keys_supported, branches_supported)

    with tempfile.TemporaryDirectory(prefix="mw3campaign-build-") as temporary:
        staging = Path(temporary) / "source"
        mod_dir = staging / "mod"
        mod_dir.mkdir(parents=True)
        # Write UTF-8 without a BOM and explicit LF bytes so builds are identical
        # across Windows and Linux.
        (staging / "pack.json").write_bytes(
            (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
        )
        (mod_dir / "mod.txt").write_bytes(mod_text.encode("utf-8"))
        (mod_dir / f"{campaign_id}.txt").write_bytes(campaign_text.encode("utf-8"))
        if card_picture_bytes is not None:
            (mod_dir / f"{campaign_id}-card.rgba").write_bytes(card_picture_bytes)
        return pack_builder.build_pack(staging, Path(output_dir))
