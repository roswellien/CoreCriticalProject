"""Prepare immutable map data generations outside the original game installation.

Readers follow small atomic JSON pointers. Writers hold folder_lock, convert in
staging, and rehash inputs before publishing. An interrupted refresh therefore
leaves the previous pointer usable. No settings are read by this module.
"""

import errno
import hashlib
import json
import math
import os
import re
import shutil
import stat
import tempfile
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Callable

from pack_builder import _is_link

from . import formats
from .exporter import compute_sha256
from .map_catalog import parse_maps_catalog

EXTRACTOR_VERSION = "map-tools-1"
STAGING_PREFIX = ".map-tools-stage-"
IDENTITY_PATTERN = re.compile(r"[0-9a-f]{64}")
CACHE_NAME_PATTERN = re.compile(r"[a-z0-9][a-z0-9_-]*")


class CacheError(Exception):
    """A '<context>: <plain sentence>' error suitable for the bridge's error reply."""


@dataclass(frozen=True)
class BaseWorld:
    mission_number: int
    has_instant_action: bool
    # The mission's name in maps.zrd. The campaign calls c4b's missions c4m4 to c4m6.
    recon_name: str


BASE_WORLDS = {
    "c1": BaseWorld(1, True, "c1m1"),
    "c2": BaseWorld(1, True, "c2m1"),
    "c3": BaseWorld(1, True, "c3m1"),
    "c4": BaseWorld(1, True, "c4m1"),
    "c4b": BaseWorld(4, False, "c4m4"),
}


@dataclass(frozen=True)
class CacheSource:
    """Conversion kind and install-relative source names used by one cache."""

    kind: str
    sources: tuple[tuple[str, Path], ...]


def _refuse_link_path(path: Path) -> None:
    for candidate in (path, *path.parents):
        if _is_link(candidate):
            raise CacheError(f"cache: Refusing linked path {candidate}.")


def _validate_cache_root(cache_dir: Path, game_root: Path | None = None) -> Path:
    cache_dir = Path(cache_dir).absolute()
    _refuse_link_path(cache_dir)
    if game_root is not None and cache_dir.resolve().is_relative_to(Path(game_root).resolve()):
        raise CacheError("cache: Cache folder must be outside the game install.")
    if cache_dir.exists() and not cache_dir.is_dir():
        raise CacheError(f"cache: Cache folder is not a directory: {cache_dir}.")
    return cache_dir


def _validate_name(name: str) -> None:
    if not isinstance(name, str) or not CACHE_NAME_PATTERN.fullmatch(name):
        raise CacheError("cache: Invalid cache name.")


@contextmanager
def folder_lock(folder: Path, purpose: str):
    """Acquire an OS lock immediately or refuse; closing releases it, never unlinking.

    The persistent file is the shared lock identity. Removing it would let another
    writer lock a different inode while the first still owns its original file.
    """
    folder = _validate_cache_root(folder)
    lock_file = folder / ".map-tools.lock"
    handle = None
    try:
        folder.mkdir(parents=True, exist_ok=True)
        _refuse_link_path(lock_file)
        flags = os.O_RDWR | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0)
        descriptor = os.open(lock_file, flags, 0o600)
        handle = os.fdopen(descriptor, "r+b")
        if not stat.S_ISREG(os.fstat(handle.fileno()).st_mode):
            raise CacheError(f"cache: Lock is not a regular file: {lock_file}.")
        try:
            if os.name == "nt":
                import msvcrt

                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            if error.errno in (errno.EACCES, errno.EAGAIN, errno.EDEADLK):
                raise CacheError(f"busy: Another operation is using {folder} for {purpose}.") from error
            raise
        # Windows byte-range locks can extend past EOF. Write only after acquisition,
        # so opening an empty leftover lock never changes another owner's file.
        if os.fstat(handle.fileno()).st_size == 0:
            handle.write(b"\0")
            handle.flush()
    except OSError as error:
        if handle is not None:
            handle.close()
        raise CacheError(f"cache: Cannot lock {folder}: {error}.") from error
    except BaseException:
        if handle is not None:
            handle.close()
        raise
    try:
        yield
    finally:
        handle.close()


def find_install_file(game_root: Path, relative: str | Path) -> Path:
    """Find a regular install file with case-insensitive lookup at each path part."""
    relative_text = str(relative).replace("\\", "/")
    relative_path = PurePosixPath(relative_text)
    if (relative_path.is_absolute() or not relative_path.parts
            or ".." in relative_path.parts or ":" in relative_text):
        raise CacheError(f"install: Invalid relative source name {relative}.")
    current = Path(game_root)
    try:
        if not current.is_dir():
            raise CacheError(f"install: Missing game install folder {game_root}.")
        for part in relative_path.parts:
            matches = [child for child in current.iterdir() if child.name.casefold() == part.casefold()]
            if len(matches) != 1:
                raise CacheError(f"install: Missing or ambiguous source {relative} in {game_root}.")
            current = matches[0]
            if _is_link(current):
                raise CacheError(f"install: Refusing linked source {relative}.")
        if not current.is_file():
            raise CacheError(f"install: Source is not a regular file: {relative}.")
        return current
    except OSError as error:
        raise CacheError(f"install: Cannot read source {relative}: {error}.") from error


def required_sources(base, game_root, mech3ax_dir) -> dict[str, CacheSource]:
    """Describe every extraction a build reads, including recon's two dependencies."""
    if base not in BASE_WORLDS:
        raise CacheError(f"base: Unsupported base {base}.")
    if mech3ax_dir is None:
        # converter_path would fall back to the user's settings, which this module never reads.
        raise CacheError("converter: No Mech3AX folder was given.")
    try:
        formats.converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    except OSError as error:
        raise CacheError(f"converter: {error}.") from error
    definition = BASE_WORLDS[base]
    descriptions = {}

    def add(name, kind, relatives):
        sources = tuple((relative, find_install_file(game_root, relative)) for relative in relatives)
        descriptions[name] = CacheSource(kind, sources)

    add(f"{base}_gamez", "gamez", [f"zbd/{base}/gamez.zbd"])
    # Ours (#1363): definitions are extracted from the same base as the object templates.
    add(f"{base}_anim", "anim", [f"zbd/{base}/anim.zbd"])
    add(f"{base}_reader", "reader", [f"zbd/{base}/reader.zbd"])
    mission_reader = f"readerm{definition.mission_number}"
    add(f"{base}_{mission_reader}", "reader", [f"zbd/{base}/{mission_reader}.zbd"])
    if definition.has_instant_action:
        add(f"{base}_readeria1", "reader", [f"zbd/{base}/readeria1.zbd"])
    add("global_reader", "reader", ["zbd/reader.zbd"])
    add("interp", "interp", ["zbd/interp.zbd"])
    add(f"{base}_recon", "recon", ["zbd/rimage.zbd", "zbd/reader.zbd"])
    return descriptions


def _hash_sources(descriptions, converter):
    paths = {converter}
    for description in descriptions.values():
        paths.update(path for relative, path in description.sources)
    hashes = {}
    for path in sorted(paths):
        if _is_link(path) or not path.is_file():
            raise CacheError(f"source: Missing or linked source {path}.")
        hashes[path] = compute_sha256(path)
    return hashes


def _cache_identity(name, description, hashes, converter):
    # JSON preserves field boundaries, unlike concatenating path and hash strings.
    document = {
        "name": name,
        "extractor_version": EXTRACTOR_VERSION,
        "converter": ["unzbd.exe", hashes[converter]],
        "sources": sorted((relative, hashes[path]) for relative, path in description.sources),
    }
    encoded = json.dumps(document, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _unique_json_fields(pairs):
    document = {}
    for key, value in pairs:
        if key in document:
            raise ValueError("Duplicate JSON pointer field")
        document[key] = value
    return document


def current_generation(cache_dir: Path, name: str) -> Path | None:
    """Follow only strictly valid pointers to existing, unlinked generation folders."""
    _validate_name(name)
    try:
        cache_dir = _validate_cache_root(cache_dir)
        pointer = cache_dir / f"{name}.json"
        if _is_link(pointer) or not pointer.is_file():
            return None
        document = json.loads(pointer.read_text(encoding="utf-8"),
                              object_pairs_hook=_unique_json_fields)
        if not isinstance(document, dict) or set(document) != {"schema_version", "identity"}:
            return None
        identity = document["identity"]
        if type(document["schema_version"]) is not int or document["schema_version"] != 1:
            return None
        if not isinstance(identity, str) or not IDENTITY_PATTERN.fullmatch(identity):
            return None
        generation = cache_dir / name / identity
        _refuse_link_path(generation)
        if generation.is_dir():
            return generation
    except (OSError, ValueError, CacheError):
        return None
    return None


def _check_generation_tree(folder):
    _refuse_link_path(folder)
    for directory, folders, files in os.walk(folder, followlinks=False):
        for name in folders + files:
            path = Path(directory) / name
            if _is_link(path):
                raise CacheError(f"cache: Refusing linked cache content {path}.")
            mode = path.stat().st_mode
            if not stat.S_ISREG(mode) and not stat.S_ISDIR(mode):
                raise CacheError(f"cache: Refusing non-regular cache content {path}.")


def _remove_owned_child(parent, child):
    """Remove only our direct children, after checking links and resolved containment."""
    if child.parent != parent or _is_link(child):
        return
    if not (IDENTITY_PATTERN.fullmatch(child.name) or child.name.startswith(STAGING_PREFIX)):
        return
    if not child.resolve().is_relative_to(parent.resolve()):
        return
    if child.is_dir():
        _check_generation_tree(child)
        shutil.rmtree(child)
    elif child.name.startswith(STAGING_PREFIX) and child.is_file():
        child.unlink()


def _cleanup_generations(cache_dir, name, identity):
    parent = cache_dir / name
    for child in parent.iterdir():
        if child.name != identity:
            try:
                _remove_owned_child(parent, child)
            except (OSError, CacheError):
                # Cleanup is best effort after publication; retry on the next refresh.
                continue


def _write_pointer(cache_dir, name, identity):
    pointer = cache_dir / f"{name}.json"
    _refuse_link_path(pointer)
    descriptor, temporary_name = tempfile.mkstemp(prefix=STAGING_PREFIX, dir=cache_dir)
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            json.dump({"schema_version": 1, "identity": identity}, handle, separators=(",", ":"))
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, pointer)
    finally:
        temporary.unlink(missing_ok=True)


def publish_generation(cache_dir: Path, name: str, identity: str,
                       fill: Callable[[Path], None]) -> Path:
    """Publish one immutable generation; caller owns the cache lock and input checks.

    An existing identity folder is a complete atomic rename from an earlier run.
    Reuse it even when that run stopped before writing its pointer.
    """
    _validate_name(name)
    if not isinstance(identity, str) or not IDENTITY_PATTERN.fullmatch(identity):
        raise CacheError(f"cache: Invalid identity for {name}.")
    cache_dir = _validate_cache_root(cache_dir)
    parent = cache_dir / name
    generation = parent / identity
    staging = None
    try:
        _refuse_link_path(generation)
        parent.mkdir(parents=True, exist_ok=True)
        if generation.exists():
            if not generation.is_dir():
                raise CacheError(f"cache: Generation for {name} is not a directory.")
            _check_generation_tree(generation)
        else:
            staging = Path(tempfile.mkdtemp(prefix=STAGING_PREFIX, dir=parent))
            fill(staging)
            _check_generation_tree(staging)
            os.rename(staging, generation)
            staging = None
        _write_pointer(cache_dir, name, identity)
    except CacheError:
        raise
    except Exception as error:
        raise CacheError(f"{name}: Could not publish cache: {error}.") from error
    finally:
        if staging is not None:
            try:
                _remove_owned_child(parent, staging)
            except (OSError, CacheError):
                pass
    try:
        _cleanup_generations(cache_dir, name, identity)
    except (OSError, CacheError):
        pass
    return generation


def _fill_cache(name, description, folder, *, base, mech3ax_dir, global_reader):
    source = description.sources[0][1]
    if description.kind == "gamez":
        formats.unpack_gamez_zbd(source, folder, mech3ax_dir=mech3ax_dir)
    elif description.kind == "anim":
        formats.unpack_anim_zbd(source, folder, mech3ax_dir=mech3ax_dir)
    elif description.kind == "reader":
        formats.unpack_reader_zbd(source, folder, mech3ax_dir=mech3ax_dir)
    elif description.kind == "interp":
        formats.unpack_interp_zbd(source, folder / "interp.json", mech3ax_dir=mech3ax_dir)
    elif description.kind == "recon":
        mission = BASE_WORLDS[base].recon_name
        catalog = parse_maps_catalog(json.loads((global_reader / "maps.zrd.json")
                                               .read_text(encoding="utf-8")))
        calibration = catalog.get(mission)
        if calibration is None:
            raise CacheError(f"{name}: Missing maps.zrd calibration for {mission}.")
        offset = calibration["offset"]
        if (not math.isfinite(calibration["mpp"]) or calibration["mpp"] == 0
                or len(offset) != 3 or not all(math.isfinite(value) for value in offset)):
            raise CacheError(f"{name}: Invalid maps.zrd calibration for {mission}.")
        image = folder / "recon.png"
        extracted = formats.extract_single_texture(source, calibration["bitmap"], image,
                                                  mech3ax_dir=mech3ax_dir)
        if not extracted or not image.is_file():
            raise CacheError(f"{name}: Could not extract bitmap {calibration['bitmap']} for {mission}.")
        (folder / "calibration.json").write_text(json.dumps(calibration), encoding="utf-8")
    else:
        raise CacheError(f"{name}: Unknown extraction kind {description.kind}.")


def prepare_map_caches(base, *, game_root, mech3ax_dir, cache_dir) -> dict[str, Path]:
    """Lock the cache folder and prepare every generation required by this base."""
    cache_dir = _validate_cache_root(cache_dir, game_root)
    with folder_lock(cache_dir, "map preparation"):
        return prepare_map_caches_locked(base, game_root=game_root, mech3ax_dir=mech3ax_dir,
                                         cache_dir=cache_dir)


def prepare_map_caches_locked(base, *, game_root, mech3ax_dir, cache_dir) -> dict[str, Path]:
    """Prepare while the caller holds folder_lock; never acquire the same lock twice."""
    cache_dir = _validate_cache_root(cache_dir, game_root)
    try:
        descriptions = required_sources(base, game_root, mech3ax_dir)
        converter = formats.converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
        before = _hash_sources(descriptions, converter)
        identities = {name: _cache_identity(name, description, before, converter)
                      for name, description in descriptions.items()}
        cache_dir.mkdir(parents=True, exist_ok=True)
        prepared = {}
        # All conversions finish before rehashing or publishing any pointer. One
        # temporary root also lets shared sources be hashed only twice in this call.
        temporary = Path(tempfile.mkdtemp(prefix=STAGING_PREFIX, dir=cache_dir))
        try:
            for name, description in descriptions.items():
                generation = cache_dir / name / identities[name]
                _refuse_link_path(generation)
                if generation.exists():
                    if not generation.is_dir():
                        raise CacheError(f"{name}: Generation is not a directory.")
                    _check_generation_tree(generation)
                    prepared[name] = generation
                    continue
                folder = temporary / name
                folder.mkdir()
                try:
                    _fill_cache(name, description, folder, base=base, mech3ax_dir=mech3ax_dir,
                                global_reader=prepared.get("global_reader"))
                except CacheError:
                    raise
                except Exception as error:
                    raise CacheError(f"{name}: Extraction failed: {error}.") from error
                prepared[name] = folder
            after = _hash_sources(descriptions, converter)
            if before != after:
                raise CacheError("source: Source files changed during map preparation; retry it.")
            result = {}
            for name in descriptions:
                folder = prepared[name]

                def fill(staging, source_folder=folder):
                    # Moving direct children within this filesystem avoids copying
                    # large extracted GameZ documents a second time.
                    for child in source_folder.iterdir():
                        os.replace(child, staging / child.name)

                result[name] = publish_generation(cache_dir, name, identities[name], fill)
        finally:
            try:
                _remove_owned_child(cache_dir, temporary)
            except (OSError, CacheError):
                pass
        for child in cache_dir.iterdir():
            if child.name.startswith(STAGING_PREFIX):
                try:
                    _remove_owned_child(cache_dir, child)
                except (OSError, CacheError):
                    pass
        return result
    except CacheError:
        raise
    except Exception as error:
        raise CacheError(f"cache: Could not prepare map caches: {error}.") from error


def check_map_caches_with_hashes(
    base, *, game_root, mech3ax_dir, cache_dir
) -> tuple[dict[str, Path], dict[str, tuple[Path, str]]]:
    """Recompute identities without locking; also return verified install file hashes."""
    cache_dir = _validate_cache_root(cache_dir, game_root)
    try:
        descriptions = required_sources(base, game_root, mech3ax_dir)
        converter = formats.converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
        hashes = _hash_sources(descriptions, converter)
        result = {}
        source_hashes: dict[str, tuple[Path, str]] = {}
        for name, description in descriptions.items():
            generation = current_generation(cache_dir, name)
            identity = _cache_identity(name, description, hashes, converter)
            if generation is None or generation.name != identity:
                raise CacheError(
                    f"map-prepare needed: Cache {name} is missing or out of date; run map-prepare."
                )
            _check_generation_tree(generation)
            result[name] = generation
            for relative, path in description.sources:
                source_hashes[relative] = (path, hashes[path])
        return result, source_hashes
    except CacheError:
        raise
    except Exception as error:
        raise CacheError(f"map-prepare needed: Cannot check cache sources: {error}.") from error


def check_map_caches(base, *, game_root, mech3ax_dir, cache_dir) -> dict[str, Path]:
    """Recompute identities without locking; the build caller already holds the lock."""
    generations, _ = check_map_caches_with_hashes(
        base, game_root=game_root, mech3ax_dir=mech3ax_dir, cache_dir=cache_dir
    )
    return generations
