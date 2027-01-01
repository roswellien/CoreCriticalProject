"""Build a schema version 3 content pack archive from a folder of authored content.

Usage, from the repository root:
    python games/mw3/mod-tools/pack_builder.py <source folder> [output folder] [--native-runtime MW3 --stock-root STOCK]

The source folder holds a `pack.json` plus the pack's payload files. Authors may
omit `files` and `provides`, except that required per-file `format` declarations
belong in `files`. The builder preserves those declarations while recomputing
sizes, SHA-256 hashes and `provides`. It assembles a copy in a
temporary folder, runs the contract 1 check from tools/packs/check_pack.py on it,
including additive named sound/image registries under the gameplay root,
including native stock-share resolution when --native-runtime and --stock-root are supplied,
and only when that check is clean writes `<id>-<version>.mw3pack` into the output
folder (the current folder by default).

The source folder is never modified, and the output file must not already exist. The
build is refused, with no archive, when the source contains a symbolic link or
junction, an entry that is not a regular file or a folder (a named pipe would make the
copy hang), or two pack-relative paths that collide when letter case is ignored —
including a file beside a folder of the same name — which the launcher's installer
would reject because it compares names without regard to case, or when the output
folder is the source folder or a folder inside it. A pack that fails the check
produces no archive; every problem is printed with its problem code. The archive is
written under a temporary name in the output folder and renamed to its final name only
once the ZIP is closed, so a failed write leaves no partial archive behind and never
removes or replaces a file that existed before the build.

Building the same source twice gives a byte-identical archive on any platform,
because the archive's entry order, the manifest's key order and the timestamps are
fixed, so a pack's hash is reproducible.

The archive is a ZIP with `pack.json` at its root, the form the launcher's
PackStorage.Install reads. The manifest's fields are contract 1 in
docs/packs/contracts.md; example packs are in tests/fixtures/packs/.
"""

from __future__ import annotations

import argparse
import errno
import hashlib
import json
import os
import posixpath
import re
import shutil
import stat
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath
from typing import Any, BinaryIO

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
# Workstream A owns the pack tools in tools/packs; the builder imports them from
# there instead of copying their code.
sys.path.insert(0, str(REPO_ROOT / "tools" / "packs"))

import check_pack
import fill_file_table

MANIFEST_NAME = "pack.json"
ARCHIVE_SUFFIX = ".mw3pack"
# The archive is assembled under this temporary name in the output folder and renamed
# to its final name only after the ZIP is closed, so a failed write leaves no partial
# archive behind.
PARTIAL_SUFFIX = ".partial"
# One fixed timestamp for every archive entry (the earliest the ZIP format holds),
# so two builds of the same source are byte-identical whatever the clock says.
FIXED_ARCHIVE_DATE_TIME = (1980, 1, 1, 0, 0, 0)
# A pinned compression level: the library default can differ between zlib builds.
ARCHIVE_COMPRESSION_LEVEL = 9
# The finished archive is hashed in chunks of this size, so printing its SHA-256
# never needs the whole archive in memory at once.
HASH_CHUNK_SIZE = 1024 * 1024
# Stock worlds recognized by the runtime (found_worlds.cpp game_world_name).
STOCK_WORLDS = frozenset({"c1", "c2", "c3", "c4", "c4b", "t1", "lab", "dev1", "dev2"})
_WORLD_FILE_SUFFIXES = ("gamez.zbd", "gamez/metadata.json", "gamez.zip")
_MISSION_FILE_SUFFIXES = (".zbd", ".zbd.entries", ".zip")
_MAX_REPORTABLE_MISSION_NAME = 80
_UNSAFE_PATH_PATTERN = re.compile(r"[a-zA-Z]:[\\/]|\\\\|file:[\\/]+", re.IGNORECASE)


class PackBuildError(Exception):
    """The assembled pack failed the contract 1 check; `problems` says why."""

    def __init__(self, problems: list[check_pack.Problem]) -> None:
        self.problems = problems
        super().__init__("; ".join(problem.line() for problem in problems))


class OutputExistsError(Exception):
    """The build's output path cannot be used: it is taken, or it lies inside the source."""

    def __init__(self, path: Path, message: str | None = None) -> None:
        self.path = path
        super().__init__(message if message is not None else f"output already exists: {path}")


class UnsafeSourceError(Exception):
    """The source holds an entry that makes packaging it unsafe or ambiguous."""


def _is_link(path: Path) -> bool:
    """Whether path is a symbolic link or, on Windows, any reparse point such as a junction.

    Path.is_junction exists only from Python 3.12 — on 3.11 it silently reports
    False, so a junction would be followed — and os.path.islink does not report
    junctions either. On Windows the reparse point attribute is therefore read
    straight from lstat: every junction and symbolic link has
    FILE_ATTRIBUTE_REPARSE_POINT set, on every supported Python.
    """
    if os.name == "nt":
        try:
            attributes = os.lstat(path).st_file_attributes
        except OSError:
            return False
        return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    return os.path.islink(path)


def _reject_unsafe_entries(source_folder: Path) -> None:
    """Refuse a source with a link or an entry that is not a regular file or folder.

    shutil.copytree follows links while copying, so a link inside the source could
    package a file from outside the source folder, and a named pipe or socket would
    make the copy hang. The build stops before anything is copied, and the error
    names the entry.
    """
    for directory, dirnames, filenames in os.walk(source_folder, followlinks=False):
        # Every directory is checked when its parent is listed, before os.walk
        # descends into it: followlinks=False only skips what os.path.islink
        # reports, and on Python 3.11 that misses Windows junctions.
        for name in dirnames + filenames:
            entry = Path(directory) / name
            if _is_link(entry):
                raise UnsafeSourceError(
                    f"refusing to build: {entry} is a symbolic link or junction"
                )
            if not entry.is_file() and not entry.is_dir():
                raise UnsafeSourceError(
                    f"refusing to build: {entry} is not a regular file or a directory"
                )


def find_case_clash(paths: list[str]) -> tuple[str, str] | None:
    """The first pair of paths that collide when compared without regard to case.

    The launcher's installer compares entry names without regard to case, so on a
    case-sensitive file system a source can hold both `a/skin.bwtex` and
    `a/Skin.bwtex` — or a file `data` beside a folder `DATA/item.txt`, which cannot be
    extracted on Windows either — and the builder would pack both, only for the
    installer to reject the archive. Every parent folder prefix of each path is
    compared too, not just the whole path, so two spellings of one folder clash and
    so does a file whose name equals another path's folder. Returns the two paths,
    the earlier one first, or None when no two of them clash.
    """
    # Casefolded prefix -> (the prefix as spelled, the path it came from). A prefix
    # seen again with the same spelling is just a shared folder, not a clash.
    seen: dict[str, tuple[str, str]] = {}
    for path in paths:
        prefix = path
        while True:
            folded = prefix.casefold()
            if folded in seen:
                spelled, earlier_path = seen[folded]
                if spelled != prefix:
                    return earlier_path, path
            else:
                seen[folded] = (prefix, path)
            if "/" not in prefix:
                break
            prefix = prefix.rsplit("/", 1)[0]
    return None


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    # The same rule the pack check applies: json.loads would silently keep the last
    # of two equal keys, and two readers could then disagree about the manifest.
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"the key {key!r} appears twice")
        result[key] = value
    return result


def load_source_manifest(source_folder: Path) -> dict[str, Any]:
    """Read the source folder's pack.json, refusing what JSON cannot hold uniquely."""
    manifest_path = source_folder / MANIFEST_NAME
    if not manifest_path.is_file():
        problem = check_pack.Problem("manifest-invalid", f"no {MANIFEST_NAME} in {source_folder}")
        raise PackBuildError([problem])
    try:
        text = manifest_path.read_text(encoding="utf-8")
        manifest = json.loads(text, object_pairs_hook=_reject_duplicate_keys)
    except (OSError, ValueError, UnicodeDecodeError) as error:
        problem = check_pack.Problem("manifest-invalid", str(error))
        raise PackBuildError([problem]) from error
    if not isinstance(manifest, dict):
        problem = check_pack.Problem("manifest-invalid", f"{MANIFEST_NAME} is not a JSON object")
        raise PackBuildError([problem])
    return manifest


def archive_name(manifest: dict[str, Any]) -> str:
    """`<id>-<version>.mw3pack`, or "" while the manifest has no usable pair."""
    pack_id = manifest.get("id")
    version = manifest.get("version")
    if not isinstance(pack_id, str) or not isinstance(version, str):
        return ""
    return f"{pack_id}-{version}{ARCHIVE_SUFFIX}"


# What std::isspace accepts, in the C locale. Python's own strip() and split() also take
# Unicode spaces, which the runtime keeps as part of a value.
_RUNTIME_WHITESPACE = " \t\n\v\f\r"


def _read_runtime_lines(path: Path) -> list[str]:
    """A text file's trimmed lines, split where the runtime's std::getline splits them.

    str.splitlines() and universal newlines would also split at a lone carriage return, a
    form feed or U+2028, and so find rows the runtime reads as part of another row.
    """
    text = path.read_bytes().decode("utf-8-sig")
    return [line.strip(_RUNTIME_WHITESPACE) for line in text.split("\n")]


def _runtime_words(value: str) -> list[str]:
    """Split at the whitespace the runtime's `stream >> word` splits at, ASCII only."""
    return [word for word in re.split(f"[{_RUNTIME_WHITESPACE}]+", value) if word]


def _campaign_reference(value: str) -> str:
    """A `campaign=` row's path with the harmless `.` parts and doubled slashes removed.

    The runtime normalizes the path before opening it. It refuses any `..` and any path that
    names a folder, so those are returned as they are, for the pack path check to refuse.
    """
    reference = value.replace("\\", "/")
    names_a_folder = reference.endswith(("/", "/."))
    if not reference or reference.startswith("/") or names_a_folder or ".." in reference:
        return reference
    return posixpath.normpath(reference)


def _mod_file_rows(path: Path) -> list[tuple[str, str]]:
    """The `key=value` rows of a mod.txt-style file, with keys lowercased.

    mod.txt and a campaign file are `key=value` lines, the key in any case, spaces
    around either side trimmed, `#` starting a comment line, and a campaign file may
    begin with a UTF-8 mark (runtime/mw3-re/docs/modding-reference.md).
    """
    rows: list[tuple[str, str]] = []
    for stripped in _read_runtime_lines(path):
        if not stripped or stripped.startswith("#") or "=" not in stripped:
            continue
        key, _, value = stripped.partition("=")
        rows.append(
            (key.strip(_RUNTIME_WHITESPACE).lower(), value.strip(_RUNTIME_WHITESPACE))
        )
    return rows


def _first_word(value: str) -> str:
    words = value.split()
    return words[0] if words else ""


def _file_inside(source_folder: Path, relative: str) -> Path | None:
    """The file at a pack-relative path, or None when it is not safe to read there.

    Contract 1's path rules decide what may be opened, so a gameplay root or campaign
    file that could leave the source folder is never read; the pack check reports it.
    """
    if not check_pack.path_is_safe(relative):
        return None
    candidate = source_folder / relative
    return candidate if candidate.is_file() else None


def _ascii_lower(text: str) -> str:
    """Lowercase ASCII letters only, matching content_io::lower in the runtime."""
    return "".join(
        chr(ord(character) + 32) if "A" <= character <= "Z" else character
        for character in text
    )


def _is_ascii_letter(character: str) -> bool:
    return ("a" <= character <= "z") or ("A" <= character <= "Z")


def _world_name_ok(name: str) -> bool:
    """Match found_worlds.cpp world_name_ok."""
    return bool(name) and not any(character in name for character in "/\\. ")


def _plain_campaign_name(text: str) -> bool:
    """Match mod_campaign.cpp plain_name."""
    return bool(text) and not any(character in text for character in "/\\. \t")


def _parse_campaign_number(text: str, low: int, high: int) -> int | None:
    """Match mod_campaign.cpp number(s, lo, hi): 1-4 ASCII digits in [low, high]."""
    if not text or len(text) > 4:
        return None
    if not all("0" <= character <= "9" for character in text):
        return None
    value = int(text)
    return value if low <= value <= high else None


def _mission_file_number(filename: str) -> int | None:
    """Match found_worlds.cpp mission_file_number: readerm<1..99>.zbd, no leading zero."""
    folded = _ascii_lower(filename)
    prefix = "readerm"
    extension = ".zbd"
    shortest = len(prefix) + 1 + len(extension)
    longest = shortest + 1
    if not (shortest <= len(folded) <= longest):
        return None
    if not folded.startswith(prefix) or not folded.endswith(extension):
        return None
    digits = folded[len(prefix) : -len(extension)]
    if not all("0" <= character <= "9" for character in digits) or digits[0] == "0":
        return None
    return int(digits)


def _display_safe_text(name: str) -> bool:
    """Match content_report.cpp display_safe_text (Windows path and control-char rules)."""
    if name and (
        name[0] in ("/", "\\")
        or (len(name) >= 2 and _is_ascii_letter(name[0]) and name[1] == ":")
    ):
        return False
    if _UNSAFE_PATH_PATTERN.search(name):
        return False
    for index, character in enumerate(name):
        codepoint = ord(character)
        if codepoint <= 0x1F or 0x7F <= codepoint <= 0x9F:
            return False
        if index == 0 or name[index - 1] != "/":
            continue
        before_slash = name[index - 2] if index >= 2 else ""
        allowed_prefix = index >= 2 and (
            _is_ascii_letter(before_slash)
            or ("0" <= before_slash <= "9")
            or before_slash in "_:/\\-"
        )
        is_whitespace = (
            codepoint in (0x20, 0xA0, 0x1680, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000)
            or 0x2000 <= codepoint <= 0x200A
        )
        if not allowed_prefix and not is_whitespace:
            return False
    return True


def _mission_name_reportable(name: str) -> bool:
    """Contract 3: whole '<world>/<n>' is valid UTF-8, <= 80 chars, and display-safe."""
    if len(name) > _MAX_REPORTABLE_MISSION_NAME:
        return False
    try:
        name.encode("utf-8")
    except UnicodeEncodeError:
        return False
    return _display_safe_text(name)


def _lookup_entry(root: Path, relative: str) -> Path | None:
    """Resolve a pack-relative path without regard to case and without following links."""
    if not relative or "\\" in relative or _is_link(root) or not root.is_dir():
        return None
    current = root
    for part in relative.split("/"):
        if part in ("", ".", "..") or not current.is_dir():
            return None
        target_lower = _ascii_lower(part)
        try:
            entries = sorted(current.iterdir(), key=lambda entry: entry.name)
        except OSError:
            return None
        matched: Path | None = None
        for entry in entries:
            if _ascii_lower(entry.name) == target_lower:
                matched = entry
                break
        if matched is None or _is_link(matched):
            return None
        current = matched
    return current


def _regular_file(root: Path, relative: str) -> Path | None:
    entry = _lookup_entry(root, relative)
    if entry is None or _is_link(entry):
        return None
    try:
        return entry if stat.S_ISREG(entry.stat().st_mode) else None
    except OSError:
        return None


def _regular_dir(root: Path, relative: str) -> Path | None:
    entry = _lookup_entry(root, relative)
    if entry is None or _is_link(entry):
        return None
    try:
        return entry if stat.S_ISDIR(entry.stat().st_mode) else None
    except OSError:
        return None


def _has_world_file(gameplay_dir: Path, world: str) -> bool:
    if not _world_name_ok(world):
        return False
    return any(
        _regular_file(gameplay_dir, f"zbd/{world}/{suffix}") is not None
        for suffix in _WORLD_FILE_SUFFIXES
    )


def _has_mission_file(gameplay_dir: Path, world: str, number: int) -> bool:
    if not _world_name_ok(world):
        return False
    return any(
        _regular_file(gameplay_dir, f"zbd/{world}/readerm{number}{suffix}") is not None
        for suffix in _MISSION_FILE_SUFFIXES
    )


def _take_campaign_bases(words: list[str]) -> tuple[bool, list[str]]:
    """Validate and remove one optional `bases=0..3` token, matching mod_campaign.cpp."""
    for index, word in enumerate(words):
        if _ascii_lower(word).startswith("bases="):
            if _parse_campaign_number(word[6:], 0, 3) is None:
                return False, words
            return True, words[:index] + words[index + 1 :]
    return True, words


def _parse_campaign_missions(path: Path) -> list[tuple[str, int]] | None:
    """Parse a campaign file using mod_campaign.cpp's rules; None when it would not load."""
    try:
        lines = _read_runtime_lines(path)
    except (OSError, UnicodeDecodeError):
        return None

    name = ""
    movie_start = ""
    movie_end = ""
    waiting_for_op_mission = False
    missions: list[tuple[str, int]] = []

    for line in lines:
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            return None
        raw_key, _, raw_value = line.partition("=")
        key = _ascii_lower(raw_key.strip(_RUNTIME_WHITESPACE))
        value = raw_value.strip(_RUNTIME_WHITESPACE)

        if key in ("name", "movie_start", "movie_end", "stock"):
            if not value:
                return None
            if key == "name":
                if name:
                    return None
                name = value
            elif key == "movie_start":
                if movie_start or not _plain_campaign_name(value):
                    return None
                movie_start = value
            elif key == "movie_end":
                if movie_end or not _plain_campaign_name(value):
                    return None
                movie_end = value
            elif key == "stock":
                if _ascii_lower(value) != "default":
                    return None
        elif key == "op":
            ok, words = _take_campaign_bases(_runtime_words(value))
            if not ok or not words or waiting_for_op_mission:
                return None
            waiting_for_op_mission = True
        elif key == "mission":
            ok, words = _take_campaign_bases(_runtime_words(value))
            if not ok or len(words) < 2 or len(words) > 4:
                return None
            world = words[0]
            number = _parse_campaign_number(words[1], 1, 99)
            if not _plain_campaign_name(world) or number is None:
                return None
            for extra in words[2:]:
                if extra != "-" and not _plain_campaign_name(extra):
                    return None
            waiting_for_op_mission = False
            if len(missions) >= 99:
                return None
            missions.append((world, number))
        else:
            return None

    if waiting_for_op_mission or not name or not missions:
        return None
    return missions


def _campaign_id(reference: str) -> str:
    """Derive a campaign's id from its filename, stripping a trailing '.txt' if longer."""
    stem = PurePosixPath(reference).name
    if len(stem) > 4 and _ascii_lower(stem).endswith(".txt"):
        stem = stem[:-4]
    return stem


def discover_missions(source_folder: Path, gameplay_root: str) -> list[tuple[str, int]]:
    """Return distinct (world, number) pairs a gameplay pack provides.

    Follows contract 3's mission rules using only what the pack itself contains:
    - Each campaign is judged whole. The first campaign file that loads holds
      its id (compared without case) even when incomplete; later files with the
      same id supply nothing.
    - Stock-world missions with a valid number (1-99) pass. Missions on the
      pack's own worlds require a valid `world=` row, a build script, and a
      mission file (`.zbd`, `.zbd.entries`, or `.zip`). A script that could
      only live in the pack's `interp.zbd`, or a mission on another pack's
      world, cannot be confirmed here: the campaign still supplies its missions
      but does not suppress the standalone world fallback.
    - When no campaign has every mission confirmed, each valid `world=` row
      with a loose `<world>.gs` contributes its regular `readerm<1..99>.zbd`
      files (canonical ASCII digits, no leading zero).

    Returns every discovered mission regardless of display safety; callers
    writing `provides` filter unreportable names separately.
    """
    source_folder = Path(source_folder)
    if not isinstance(gameplay_root, str) or not check_pack.path_is_safe(gameplay_root):
        return []
    gameplay_dir = _regular_dir(source_folder, gameplay_root)
    if gameplay_dir is None:
        return []
    mod_txt = _regular_file(gameplay_dir, "mod.txt")
    if mod_txt is None:
        return []

    rows = _mod_file_rows(mod_txt)
    declared_worlds: set[str] = set()
    valid_worlds: list[str] = []
    valid_worlds_lower: set[str] = set()
    campaign_refs: list[str] = []
    seen_campaign_paths: set[str] = set()

    for key, value in rows:
        if key == "world":
            world_lower = _ascii_lower(value)
            if world_lower:
                declared_worlds.add(world_lower)
            if (
                _world_name_ok(value)
                and world_lower not in STOCK_WORLDS
                and world_lower not in valid_worlds_lower
                and _has_world_file(gameplay_dir, value)
            ):
                valid_worlds.append(value)
                valid_worlds_lower.add(world_lower)
        elif key == "campaign":
            reference = _campaign_reference(value)
            full_relative = f"{gameplay_root}/{reference}"
            if check_pack.path_is_safe(full_relative):
                norm_key = _ascii_lower(PurePosixPath(reference).as_posix())
                if norm_key in seen_campaign_paths:
                    continue
                seen_campaign_paths.add(norm_key)
            campaign_refs.append(reference)

    has_pack_interp = _regular_file(gameplay_dir, "zbd/interp.zbd") is not None
    claimed_ids: set[str] = set()
    missions: list[tuple[str, int]] = []
    seen_missions: set[tuple[str, int]] = set()
    any_confirmed_campaign = False

    for reference in campaign_refs:
        if not check_pack.path_is_safe(f"{gameplay_root}/{reference}"):
            continue
        campaign_path = _regular_file(gameplay_dir, reference)
        if campaign_path is None:
            continue
        campaign_missions = _parse_campaign_missions(campaign_path)
        if campaign_missions is None:
            continue
        id_key = _ascii_lower(_campaign_id(reference))
        if id_key in claimed_ids:
            continue
        # First campaign file that loads claims its id even if a mission fails below.
        claimed_ids.add(id_key)

        campaign_failed = False
        all_confirmed = True
        for world, number in campaign_missions:
            world_lower = _ascii_lower(world)
            if world_lower in STOCK_WORLDS:
                continue
            is_own_world = world_lower in declared_worlds or _has_world_file(gameplay_dir, world)
            if is_own_world:
                if world_lower not in valid_worlds_lower:
                    campaign_failed = True
                    break
                if not _has_mission_file(gameplay_dir, world, number):
                    campaign_failed = True
                    break
                if _regular_file(gameplay_dir, f"{world}.gs") is not None:
                    continue
                if has_pack_interp:
                    # A script that could only live in the pack's interp.zbd cannot be
                    # confirmed here, so do not let it suppress the world fallback.
                    all_confirmed = False
                    continue
                campaign_failed = True
                break
            else:
                # Another pack's world cannot be confirmed without seeing other packs.
                all_confirmed = False

        if campaign_failed:
            continue
        for pair in campaign_missions:
            if pair not in seen_missions:
                seen_missions.add(pair)
                missions.append(pair)
        if all_confirmed:
            any_confirmed_campaign = True

    if not any_confirmed_campaign:
        for world in valid_worlds:
            if _regular_file(gameplay_dir, f"{world}.gs") is None:
                continue
            world_dir = _regular_dir(gameplay_dir, f"zbd/{world}")
            if world_dir is None:
                continue
            numbers: set[int] = set()
            try:
                children = list(world_dir.iterdir())
            except OSError:
                continue
            for entry in children:
                number = _mission_file_number(entry.name)
                if number is None or _is_link(entry):
                    continue
                try:
                    is_regular = stat.S_ISREG(entry.stat().st_mode)
                except OSError:
                    continue
                if is_regular:
                    numbers.add(number)
            for number in sorted(numbers):
                pair = (world, number)
                if pair not in seen_missions:
                    seen_missions.add(pair)
                    missions.append(pair)

    return missions


def build_provides(source_folder: Path, manifest: dict[str, Any]) -> dict[str, list[str]]:
    """The `provides` summary that contract 1 reserves for the pack tool.

    The names come from what the pack contains: mech and weapon names from mod.txt's
    `mech=` and `weapon=` rows, map names from its `ia_world=` rows, campaign names
    from the campaign files its `campaign=` rows name, missions from
    `discover_missions()`, and skin names from the manifest's `visuals`. Empty groups
    are left out.
    """
    mechs: list[str] = []
    weapons: list[str] = []
    skins: list[str] = []
    maps: list[str] = []
    missions: list[str] = []
    campaigns: list[str] = []

    def add(names: list[str], name: str) -> None:
        if name and name not in names:
            names.append(name)

    gameplay = manifest.get("gameplay")
    if isinstance(gameplay, dict) and isinstance(gameplay.get("root"), str):
        root = gameplay["root"]
        mod_txt = _file_inside(source_folder, f"{root}/mod.txt")
        if mod_txt is not None:
            for key, value in _mod_file_rows(mod_txt):
                if key in ("mech", "weapon"):
                    add(mechs if key == "mech" else weapons, _first_word(value))
                elif key == "ia_world":
                    # `ia_world=<folder> <name>`: the map's shown name is the rest.
                    parts = value.split(None, 1)
                    add(maps, parts[1].strip() if len(parts) > 1 else _first_word(value))
                elif key == "campaign":
                    # The runtime's mod loader also accepts backslash separators in
                    # a campaign reference on Windows; normalize before the pack-path
                    # check, or the campaign would be dropped.
                    campaign_reference = _campaign_reference(value)
                    campaign = _file_inside(source_folder, f"{root}/{campaign_reference}")
                    if campaign is None:
                        continue
                    for campaign_key, campaign_value in _mod_file_rows(campaign):
                        if campaign_key == "name":
                            add(campaigns, campaign_value)
            omitted_missions: set[str] = set()
            for world, number in discover_missions(source_folder, root):
                mission_name = f"{world}/{number}"
                if _mission_name_reportable(mission_name):
                    add(missions, mission_name)
                else:
                    omitted_missions.add(mission_name)
            if omitted_missions:
                # Write warnings to stderr so callers capturing stdout as structured
                # JSON (such as studio_bridge) never have their output corrupted.
                print(
                    f"warning: omitted {len(omitted_missions)} mission(s) from provides "
                    "because their names cannot be shown",
                    file=sys.stderr,
                )
    visuals = manifest.get("visuals")
    if isinstance(visuals, list):
        for visual in visuals:
            if isinstance(visual, dict) and visual.get("kind") == "skin":
                name = visual.get("name")
                if isinstance(name, str):
                    add(skins, name)

    provides: dict[str, list[str]] = {}
    for key, names in (
        ("mechs", mechs),
        ("weapons", weapons),
        ("skins", skins),
        ("maps", maps),
        ("missions", missions),
        ("campaigns", campaigns),
    ):
        if names:
            provides[key] = names
    return provides


def _serialize_manifest(manifest: dict[str, Any]) -> bytes:
    # The same layout tools/packs/fill_file_table.py writes, so a pack rebuilt from
    # an example folder keeps the form its fixture has.
    return (json.dumps(manifest, indent=2) + "\n").encode("utf-8")


def _pack_files(pack_folder: Path) -> list[str]:
    """Every file in the pack folder as a pack-relative path, in a fixed order."""
    return sorted(
        path.relative_to(pack_folder).as_posix()
        for path in pack_folder.rglob("*")
        if path.is_file()
    )


def _write_archive(pack_folder: Path, archive_file: BinaryIO) -> None:
    """Write the pack folder as a ZIP archive into the open binary file archive_file.

    Entry order, timestamps, attributes and compression level are all fixed, so the
    same folder always gives the same bytes. The launcher's PackStorage.Install
    reads a plain ZIP like this one. The caller opens the file — exclusively, so a
    file already sitting at its path is never overwritten — and closes it once the
    ZIP is complete.
    """
    with zipfile.ZipFile(
        archive_file,
        "w",
        compression=zipfile.ZIP_DEFLATED,
        compresslevel=ARCHIVE_COMPRESSION_LEVEL,
    ) as archive:
        for relative in _pack_files(pack_folder):
            info = zipfile.ZipInfo(relative, date_time=FIXED_ARCHIVE_DATE_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            # Unix, so the entry's attributes are read as a plain regular-file mode.
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, (pack_folder / relative).read_bytes())


def _rename_exclusive(source: Path, destination: Path) -> None:
    """Rename source to destination, failing when destination already exists.

    os.rename silently replaces an existing destination on POSIX, so the final name
    is claimed with a hard link first — os.link fails with EEXIST when the name is
    taken on every platform — and the temporary name is dropped afterwards. Where
    the file system has no hard links, fall back to os.rename after checking the
    name is free (on Windows os.rename itself refuses to replace an existing file).
    """
    try:
        os.link(source, destination)
    except OSError as error:
        if error.errno == errno.EEXIST:
            raise FileExistsError(f"output already exists: {destination}") from error
        if destination.exists() or os.path.islink(destination):
            raise FileExistsError(f"output already exists: {destination}") from error
        # Fallback for a file system without hard links: rename after checking the
        # name is free. On a platform where rename replaces an existing file, a
        # second process creating the final name between that check and this
        # rename could be overwritten here; that is accepted, because two builds
        # of the same pack into the same folder at the same instant is not a
        # supported use.
        os.rename(source, destination)
        return
    os.unlink(source)


def check_output_location(source_folder: Path, output_dir: Path, *, allow_parent=True) -> None:
    """Refuse writing inside a source; fresh tree publishers also refuse its parents."""
    source_resolved = Path(source_folder).resolve()
    output_resolved = Path(output_dir).resolve()
    if output_resolved == source_resolved or source_resolved in output_resolved.parents:
        raise OutputExistsError(
            output_dir, f"output folder is the source folder or inside it: {output_dir}"
        )
    if not allow_parent and output_resolved in source_resolved.parents:
        raise OutputExistsError(output_dir, f"output folder contains an input: {output_dir}")


def build_pack(source_folder: Path, output_dir: Path, *, native_runtime: Path | None = None,
               stock_root: Path | None = None, temporary_dir: Path | None = None) -> Path:
    """Build the source folder's `<id>-<version>.mw3pack` inside `output_dir`.

    Returns the archive's path. Raises PackBuildError when the assembled pack fails
    the contract 1 check — no archive is written then —, OutputExistsError when the
    archive path is already taken or the output folder is the source or inside it, and
    UnsafeSourceError when the source contains a link, an entry that is not a regular
    file or a folder, or two pack-relative paths that collide when letter case is
    ignored. The source folder is never modified. The archive is written under a
    temporary name and renamed into place only when complete, so a failed write
    leaves no partial archive and never replaces an existing file. A temporary name
    already taken — another build running, or an earlier build interrupted — fails
    the build and is never removed, because this build did not create it.
    """
    source_folder = Path(source_folder)
    output_dir = Path(output_dir)
    # Resolve both before comparing, so a relative or ".." output cannot disguise
    # itself: writing into the source would modify it, which the builder never does.
    # Nothing has been created yet when this refuses the build.
    check_output_location(source_folder, output_dir)
    _reject_unsafe_entries(source_folder)
    # The archive's entry names are the source's file paths, so two of them colliding
    # when case is ignored — whole paths or folder prefixes — would both be packed
    # and then rejected by the launcher's installer.
    clash = find_case_clash(_pack_files(source_folder))
    if clash is not None:
        first, second = clash
        raise UnsafeSourceError(
            f"refusing to build: {first} and {second} differ only in letter case"
        )
    manifest = load_source_manifest(source_folder)

    name = archive_name(manifest)
    if name and (output_dir / name).exists():
        raise OutputExistsError(output_dir / name)

    with tempfile.TemporaryDirectory(prefix="mw3pack-build-", dir=temporary_dir) as temporary:
        # The source is only read; the pack with its written tables is assembled in
        # the copy, so the check sees exactly what the archive will hold.
        staging = Path(temporary) / "pack"
        shutil.copytree(source_folder, staging)
        # Formats are author declarations; only sizes and hashes are generated.
        previous_files = manifest.get("files")
        assembled = dict(manifest)
        # Remove any written tables first, so the two keys added below always land
        # at the end: the written key order must not depend on the source manifest,
        # or the same content would not always build to the same bytes.
        assembled.pop("files", None)
        assembled.pop("provides", None)
        provides = build_provides(staging, manifest)
        if provides:
            assembled["provides"] = provides
        file_table = fill_file_table.build_file_table(
            staging, previous_files if isinstance(previous_files, dict) else {}
        )
        # build_file_table orders its entries by Path, and Path's order is not the
        # same on every platform (Windows compares names case-insensitively), so
        # re-key the table by the plain sorted() path strings: code-point order is
        # identical everywhere, and so is the manifest serialized from it.
        assembled["files"] = {path: file_table[path] for path in sorted(file_table)}
        (staging / MANIFEST_NAME).write_bytes(_serialize_manifest(assembled))

        problems = check_pack.check_pack(staging, native_runtime=native_runtime, stock_root=stock_root)
        if problems:
            raise PackBuildError(problems)

        if output_dir.exists() and not output_dir.is_dir():
            raise OutputExistsError(output_dir)
        output_dir.mkdir(parents=True, exist_ok=True)
        archive_path = output_dir / archive_name(assembled)
        partial_path = archive_path.with_name(archive_path.name + PARTIAL_SUFFIX)
        # Whether this build created the temporary file: only a file this build
        # created is removed when the build fails. A .partial that another build
        # is writing, or that an interrupted earlier build left, was not created
        # by this build, so it is never removed or replaced.
        created_partial = False
        try:
            # The temporary name is claimed with an exclusive create, so a name
            # already taken fails here instead of being overwritten.
            with open(partial_path, "xb") as partial_file:
                created_partial = True
                # The archive is written under the temporary name; the with closes
                # the file, so the ZIP is complete and no handle is left open.
                _write_archive(staging, partial_file)
            # The archive is renamed to its final name only once the ZIP is
            # closed, so a write that fails partway leaves no partial archive and
            # a retry does not meet "output already exists". The rename refuses
            # to replace a file that existed before.
            _rename_exclusive(partial_path, archive_path)
        except FileExistsError as error:
            if created_partial:
                # The final name was taken after the earlier exists() check, so
                # the rename refused it; the temporary file is this build's, so
                # remove it and report the final path.
                partial_path.unlink(missing_ok=True)
                raise OutputExistsError(archive_path) from error
            # The exclusive create found the temporary name already taken:
            # another build may be running, or an earlier build was
            # interrupted and left the file. The file is not this build's to
            # remove; it can be deleted by hand.
            raise OutputExistsError(
                partial_path,
                f"temporary file already exists: {partial_path}; another build may "
                "be running or an earlier build was interrupted, and the file can be "
                "deleted by hand",
            ) from None
        except BaseException:
            # Whatever went wrong, the temporary archive this build created is
            # removed, so no partial file is left behind; a file this build did
            # not create is left alone.
            if created_partial:
                partial_path.unlink(missing_ok=True)
            raise
    return archive_path


def _file_sha256(path: Path) -> str:
    """The SHA-256 hex digest of a file, read in chunks rather than all at once."""
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        chunk = file.read(HASH_CHUNK_SIZE)
        while chunk:
            digest.update(chunk)
            chunk = file.read(HASH_CHUNK_SIZE)
    return digest.hexdigest()


def main(arguments: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_folder", type=Path)
    parser.add_argument("output_dir", type=Path, nargs="?", default=Path("."))
    parser.add_argument("--native-runtime", type=Path)
    parser.add_argument("--stock-root", type=Path)
    options = parser.parse_args(arguments)
    source_folder, output_dir = options.source_folder, options.output_dir
    if not source_folder.is_dir():
        print(f"not a folder: {source_folder}")
        return 2
    try:
        archive_path = build_pack(source_folder, output_dir, native_runtime=options.native_runtime,
                                  stock_root=options.stock_root)
    except OutputExistsError as error:
        print(error)
        return 1
    except UnsafeSourceError as error:
        # An unsafe or ambiguous source entry is reported by name; no archive is written.
        print(error)
        return 1
    except PackBuildError as error:
        for problem in error.problems:
            print(problem.line())
        print("no archive written")
        return 1
    except (OSError, UnicodeDecodeError) as error:
        # A payload file the builder cannot read (a mod.txt that is not UTF-8, say)
        # is reported, not silently skipped: no archive is written for it.
        print(f"build failed: {error}")
        return 1
    digest = _file_sha256(archive_path)
    print(f"wrote {archive_path} (sha256 {digest})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
