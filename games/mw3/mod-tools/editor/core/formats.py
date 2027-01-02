"""Convert MW3 archives with call-time tool paths and transactional output publication.

Original installations remain read-only. Converter success does not establish native
compatibility; outputs belong in local cache folders.
"""

import json
import os
import shutil
import stat
import subprocess
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

from pack_builder import _is_link

from ..config import tool_directory

ROOT = Path(__file__).resolve().parents[5]


def __getattr__(name):
    """Retain old path imports without reading settings while the module imports."""
    if name == "DEFAULT_MECH3AX_DIR":
        return tool_directory()
    if name in ("UNZBD_EXE", "REZBD_EXE"):
        executable = "unzbd.exe" if name == "UNZBD_EXE" else "rezbd.exe"
        return tool_directory() / executable
    raise AttributeError(name)


def converter_path(executable: str, *, mech3ax_dir: Path | None = None) -> Path:
    """Name both the missing executable and its requested folder in errors."""
    folder = Path(mech3ax_dir) if mech3ax_dir is not None else tool_directory()
    converter = folder / executable
    if not converter.is_file():
        raise FileNotFoundError(f"Missing {executable} in {folder}")
    return converter


def verify_tools_available(*, mech3ax_dir: Path | None = None) -> bool:
    """Check extraction and reconstruction tools without caching settings."""
    folder = Path(mech3ax_dir) if mech3ax_dir is not None else tool_directory()
    return (folder / "unzbd.exe").is_file() and (folder / "rezbd.exe").is_file()


def _run_converter(converter: Path, kind: str, source: Path, output: Path) -> None:
    command = [str(converter), "mw", kind, str(source), str(output)]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"{converter.name} {kind} failed for {source}: {result.stderr.strip()}")
    if not output.is_file():
        raise RuntimeError(f"{converter.name} {kind} produced no output for {source}")


def _refuse_links(path: Path) -> None:
    # The parents of a relative path stop at ".", which would hide a linked working folder.
    path = Path(path).absolute()
    for candidate in (path, *path.parents):
        if _is_link(candidate):
            raise ValueError(f"Path is a link: {candidate}")


def _check_zip_member(entry: zipfile.ZipInfo) -> PurePosixPath:
    """Return the member's path, refusing any that could leave the output folder."""
    # Backslashes and drive names also have path meaning on Windows. A POSIX path is used
    # because Windows doesn't count "/name", which has no drive, as absolute.
    member = PurePosixPath(entry.filename.replace("\\", "/"))
    mode = entry.external_attr >> 16
    leaves_folder = member.is_absolute() or ".." in member.parts or ":" in entry.filename
    if leaves_folder or stat.S_ISLNK(mode):
        raise ValueError(f"Unsafe converter ZIP member: {entry.filename}")
    return member


def _publish_documents(staging: Path, output_dir: Path, backup: Path) -> None:
    """Retain old files until every extracted document has been published."""
    existed = output_dir.exists()
    published = []
    saved = []
    created_directories = []
    try:
        for source in sorted(staging.rglob("*")):
            relative = source.relative_to(staging)
            target = output_dir / relative
            _refuse_links(target)
            if source.is_dir():
                if not target.exists():
                    target.mkdir(parents=True)
                    created_directories.append(target)
                elif not target.is_dir():
                    raise ValueError(f"Extraction folder is occupied by a file: {target}")
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            if target.exists():
                if not target.is_file():
                    raise ValueError(f"Extraction file is occupied by a folder: {target}")
                previous = backup / relative
                previous.parent.mkdir(parents=True, exist_ok=True)
                os.replace(target, previous)
                saved.append((previous, target))
            os.replace(source, target)
            published.append(target)
        output_dir.mkdir(parents=True, exist_ok=True)
    except BaseException:
        for target in reversed(published):
            target.unlink()
        for previous, target in reversed(saved):
            os.replace(previous, target)
        for directory in reversed(created_directories):
            directory.rmdir()
        if not existed and output_dir.exists():
            shutil.rmtree(output_dir)
        raise


def _unpack_archive(zbd_path, output_dir, kind, mech3ax_dir):
    converter = converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    output_dir = Path(output_dir)
    _refuse_links(output_dir)
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".map-convert-", dir=output_dir.parent) as temporary:
        temporary = Path(temporary)
        archive_path = temporary / "archive.zip"
        staging = temporary / "documents"
        staging.mkdir()
        _run_converter(converter, kind, zbd_path, archive_path)
        with zipfile.ZipFile(archive_path) as archive:
            for entry in archive.infolist():
                _check_zip_member(entry)
            archive.extractall(staging)
        _publish_documents(staging, output_dir, temporary / "backup")
    return output_dir


def unpack_reader_zbd(zbd_path: Path, output_dir: Path, *,
                      mech3ax_dir: Path | None = None) -> Path:
    """Extract reader JSON, preserving pre-existing files on failure."""
    return _unpack_archive(zbd_path, output_dir, "reader", mech3ax_dir)


def unpack_gamez_zbd(zbd_path: Path, output_dir: Path, *,
                     mech3ax_dir: Path | None = None) -> Path:
    """Extract GameZ nodes, models, materials and textures into JSON documents."""
    return _unpack_archive(zbd_path, output_dir, "gamez", mech3ax_dir)


# Ours (#1363): map copies need the owner's definitions without shipping a whole anim bank.
def unpack_anim_zbd(zbd_path: Path, output_dir: Path, *,
                    mech3ax_dir: Path | None = None) -> Path:
    """Extract animation definitions and their script documents transactionally."""
    return _unpack_archive(zbd_path, output_dir, "anim", mech3ax_dir)


def _raise_walk_error(error: OSError) -> None:
    """Stop at a folder that can't be listed; os.walk would leave its files out silently."""
    raise error


def _pack_archive(source_dir, output_zbd, kind, mech3ax_dir):
    converter = converter_path("rezbd.exe", mech3ax_dir=mech3ax_dir)
    source_dir = Path(source_dir)
    output_zbd = Path(output_zbd)
    _refuse_links(output_zbd)
    if output_zbd.resolve().is_relative_to(source_dir.resolve()):
        raise ValueError(f"Output archive is inside its source folder: {output_zbd}")
    output_zbd.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".map-convert-", dir=output_zbd.parent) as temporary:
        temporary = Path(temporary)
        archive_path = temporary / "input.zip"
        with zipfile.ZipFile(archive_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            _refuse_links(source_dir)
            for root, folders, files in os.walk(source_dir, onerror=_raise_walk_error):
                # os.walk leaves out a linked folder's content without saying so.
                for folder in folders:
                    _refuse_links(Path(root) / folder)
                for filename in files:
                    if filename.startswith("_temp_"):
                        continue
                    path = Path(root) / filename
                    # A link could bring a file from outside the folder into the archive.
                    _refuse_links(path)
                    archive.write(path, path.relative_to(source_dir).as_posix())
        converted = temporary / "output.zbd"
        _run_converter(converter, kind, archive_path, converted)
        os.replace(converted, output_zbd)
    return output_zbd


def pack_reader_zbd(source_dir: Path, output_zbd: Path, *,
                    mech3ax_dir: Path | None = None) -> Path:
    """Reconstruct reader JSON; converter success alone does not prove fidelity."""
    return _pack_archive(source_dir, output_zbd, "reader", mech3ax_dir)


def pack_gamez_zbd(source_dir: Path, output_zbd: Path, *,
                   mech3ax_dir: Path | None = None) -> Path:
    """Reconstruct GameZ JSON and atomically publish the converted archive."""
    return _pack_archive(source_dir, output_zbd, "gamez", mech3ax_dir)


def unpack_interp_zbd(interp_zbd: Path, output_json: Path, *,
                      mech3ax_dir: Path | None = None) -> Path:
    """Interp conversion produces one JSON file rather than a ZIP of documents."""
    converter = converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    output_json = Path(output_json)
    _refuse_links(output_json)
    output_json.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".map-convert-", dir=output_json.parent) as temporary:
        converted = Path(temporary) / "interp.json"
        _run_converter(converter, "interp", interp_zbd, converted)
        document = json.loads(converted.read_text(encoding="utf-8"))
        if not isinstance(document, list):
            raise ValueError("unzbd interp output must be a JSON list")
        os.replace(converted, output_json)
    return output_json


def extract_single_texture(rimage_zbd: Path, texture_name: str, output_png: Path, *,
                           mech3ax_dir: Path | None = None) -> bool:
    """Extract one image; return False for a failed conversion or absent bitmap."""
    converter = converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    output_png = Path(output_png)
    _refuse_links(output_png)
    output_png.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".map-convert-", dir=output_png.parent) as temporary:
        temporary = Path(temporary)
        archive_path = temporary / "rimage.zip"
        command = [str(converter), "mw", "textures", str(rimage_zbd), str(archive_path)]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode != 0 or not archive_path.is_file():
            return False
        with zipfile.ZipFile(archive_path) as archive:
            candidates = [name for name in archive.namelist()
                          if name.lower() in (texture_name.lower(), f"{texture_name.lower()}.png")]
            if not candidates:
                return False
            converted = temporary / "image.png"
            converted.write_bytes(archive.read(candidates[0]))
            os.replace(converted, output_png)
    return True


def extract_textures_subset(
    texture_zbd: Path,
    targets: dict[str, str],
    output_dir: Path,
    *,
    mech3ax_dir: Path | None = None,
) -> set[str]:
    """Extract requested textures from one texture archive as <stem>.png into output_dir.

    `targets` maps lowercase output stem -> original texture name from GameZ.
    Returns the set of output stems extracted from this archive.
    """
    if not targets:
        return set()
    converter = converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    output_dir = Path(output_dir)
    _refuse_links(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    extracted: set[str] = set()
    with tempfile.TemporaryDirectory(prefix=".map-convert-", dir=output_dir.parent) as temporary:
        temporary = Path(temporary)
        archive_path = temporary / "textures.zip"
        _run_converter(converter, "textures", texture_zbd, archive_path)
        with zipfile.ZipFile(archive_path) as archive:
            by_name: dict[str, str] = {}
            for entry in archive.infolist():
                member = _check_zip_member(entry)
                if entry.is_dir():
                    continue
                by_name.setdefault(member.name.lower(), entry.filename)

            for stem, raw_name in targets.items():
                raw_leaf = Path(raw_name.replace("\\", "/")).name.lower()
                candidates = (
                    f"{stem}.png",
                    raw_leaf,
                    f"{raw_leaf}.png",
                    stem,
                )
                matched = next((by_name[name] for name in candidates if name in by_name), None)
                if matched is None:
                    continue
                destination = output_dir / f"{stem}.png"
                _refuse_links(destination)
                staged = temporary / f"{stem}.png"
                staged.write_bytes(archive.read(matched))
                os.replace(staged, destination)
                extracted.add(stem)
    return extracted
