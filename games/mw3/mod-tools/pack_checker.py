"""Check a content pack and show what the game would say about it.

Usage, from the repository root:
    python games/mw3/mod-tools/pack_checker.py <pack folder or .mw3pack> \
        [--runtime <mw3 executable>] [--install <game folder>] [--local-mod-studio]

The checker first runs the contract 1 pack check from tools/packs/check_pack.py
(imported, not copied) on the pack and prints each problem with its problem code.
When that check fails it stops there with exit 1 and never asks the runtime.

With --runtime, the checker also puts the pack in a temporary pack library and runs

    mw3 --content-report --install <game folder> --write-dir <temporary folder> --pack-library <temporary library>

with a time limit, reads the JSON document the runtime prints on standard output —
at most MAX_REPORT_BYTES of it, decoded strictly as UTF-8; anything longer, or any
byte that is not UTF-8, is not a report this tool can read —
(contract 3 in docs/packs/contracts.md), checks it against the rules a reader must
enforce — a known first number in report_version, the required fields present, no
unknown field, the checked pack named exactly once — and prints in plain words what
the game would see: what the pack
adds by kind, which items are not used, and every problem with its code, severity,
message, and file and line when present, errors before warnings. A report that fails
those rules is reported as "the runtime's report could not be read", exit 2, never
as a clean pack.

Exit codes: 0 the pack has no errors (warnings are allowed and counted in the last
line); 1 the pack has errors; 2 the check itself could not run — an unsafe or
ambiguous pack or archive, a bad argument, or anything that went wrong while asking
the runtime: no runtime found when one was asked for, a runtime that could not be
started or exited nonzero, a timeout, more output than the checker reads, or
standard output that is not UTF-8. Every exit 2 that comes from the runtime call
starts with "the runtime's report could not be read" followed by the reason, and
so does an unreadable report. With no
--runtime the checker runs the contract 1 check only and says plainly that the
game was not asked.

A .mw3pack file is unpacked into a temporary folder only after the whole archive has
been accepted: no entry path may leave the folder, no entry may be a link, no two
entry names may repeat or clash when letter case is ignored (a file and a folder of
the same name included), the entry count and the total declared uncompressed size
must stay within MAX_ARCHIVE_ENTRIES and MAX_ARCHIVE_UNCOMPRESSED_BYTES, and no entry
is copied past its declared size, so a lying header cannot fill the disk. The
temporary folder is removed afterwards; the archive itself is only read. A pack
folder is never modified either, and a folder that is itself a link or junction, or
whose file paths clash when letter case is ignored, is refused. The runtime is
started through run_content_report, the one function the tests replace, so no test
runs a real mw3 executable.

Example packs are in tests/fixtures/packs/; the report's form is
docs/packs/schemas/content-report-v1.schema.json with an example beside the packs.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile
import zlib
from collections.abc import Iterator
from pathlib import Path
from typing import Any, BinaryIO

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
sys.path.insert(0, str(MOD_TOOLS_DIR))
# Workstream A owns the pack tools in tools/packs; the checker imports the check and
# the schema reader from there instead of copying their code, as pack_builder.py does.
sys.path.insert(0, str(REPO_ROOT / "tools" / "packs"))

import check_pack
import json_schema_subset
import pack_builder

MANIFEST_NAME = "pack.json"
ARCHIVE_SUFFIX = pack_builder.ARCHIVE_SUFFIX
REPORT_SCHEMA_PATH = REPO_ROOT / "docs" / "packs" / "schemas" / "content-report-v1.schema.json"
# Contract 3: a reader refuses a report_version whose first number it does not know.
KNOWN_REPORT_MAJOR_VERSIONS = frozenset({"1"})
# The runtime gets this long to print its report. The command mounts nothing and
# starts no game, so anything longer means it is stuck.
RUNTIME_TIMEOUT_SECONDS = 60
# The kinds of a report's "adds", in the order they are printed.
ADD_KINDS = ("mechs", "weapons", "skins", "maps", "missions", "campaigns", "visuals")
# Unpacking is bounded, so a corrupt or hostile archive can neither fill the disk
# nor make the check hang. The size limit is the launcher's own install limit
# (MaxExpandedBytes in tools/mw3-remaster-launcher/Core/PackStorage.cs), so a pack the
# launcher would install is never refused here: an HD visual pack is several gibibytes.
# The entry limit is far above any real pack and only stops an absurd archive.
MAX_ARCHIVE_ENTRIES = 200_000
MAX_ARCHIVE_UNCOMPRESSED_BYTES = 16 * 1024 * 1024 * 1024
# An archive entry is copied in chunks of this size, and never past its declared
# size plus one byte.
ARCHIVE_COPY_CHUNK_SIZE = 64 * 1024
# The runtime's report is a small JSON document, so at most this much of its standard
# output is accepted; a bigger output file is an unreadable report, which also keeps
# a runtime that prints without end from filling memory. The report file is read once,
# at most MAX_REPORT_BYTES + 1 bytes of it, and more than MAX_REPORT_BYTES is too long.
MAX_REPORT_BYTES = 1024 * 1024
# Only this much of the runtime's standard error is kept for the failure message,
# read from the end of its file: standard error is shown to a person, never parsed.
MAX_RUNTIME_DETAIL_BYTES = 64 * 1024
# Every exit 2 that comes from the runtime call starts with this phrase, followed by
# the reason; the README promises the same words.
REPORT_UNREADABLE_MESSAGE = "the runtime's report could not be read"


class InputError(Exception):
    """The argument is neither a pack folder nor a .mw3pack file."""


class UnsafeArchiveError(Exception):
    """The .mw3pack holds an entry that is not a safe, non-link pack path."""


class UnsafePackError(Exception):
    """The pack folder holds a link or an entry that is not a regular file or folder."""


class RuntimeFailedError(Exception):
    """The runtime ran but exited nonzero, so there is no report on standard output."""


class ReportUnreadableError(Exception):
    """The runtime's document is not a content report this tool can read."""


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    # The same rule the pack check applies: json.loads would silently keep the last
    # of two equal keys, and two readers could then disagree about the report.
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"the key {key!r} appears twice")
        result[key] = value
    return result


def _reject_non_json_constant(name: str) -> Any:
    # NaN, Infinity and -Infinity are not JSON; a reader in another language
    # refuses them, so this one does too.
    raise ValueError(f"{name} is not a JSON value")


def _is_link_entry(info: zipfile.ZipInfo) -> bool:
    """Whether a ZIP entry is a symbolic link.

    A ZIP stores the Unix file type in the high bits of external_attr, so an entry
    with S_IFLNK there is a link, which Python's extract would materialise on POSIX.
    """
    return stat.S_ISLNK(info.external_attr >> 16)


def _copy_entry(entry: BinaryIO, sink: BinaryIO, declared_size: int, raw_name: str) -> None:
    """Copy one archive entry to sink, stopping once it passes its declared size.

    The ZIP header's uncompressed size is only a claim, so at most declared_size + 1
    bytes are copied: one byte more than declared means the header lied, and a lying
    header must not be allowed to fill the disk.
    """
    copied = 0
    while copied <= declared_size:
        chunk = entry.read(min(ARCHIVE_COPY_CHUNK_SIZE, declared_size + 1 - copied))
        if not chunk:
            break
        sink.write(chunk)
        copied += len(chunk)
    if copied > declared_size:
        raise UnsafeArchiveError(
            f"refusing to unpack: {raw_name!r} holds more than its declared {declared_size} bytes"
        )


def unpack_archive(archive_path: Path, destination: Path) -> None:
    """Unpack a .mw3pack archive (a ZIP with pack.json at its root) into destination.

    Nothing is extracted before the whole archive has been accepted: every entry
    name must be a safe pack-relative path — check_pack.path_is_safe refuses
    absolute paths, "..", backslashes and the reserved characters, so no entry can
    land outside destination — and no entry may be a link; the entry count and the
    total declared uncompressed size must stay within MAX_ARCHIVE_ENTRIES and
    MAX_ARCHIVE_UNCOMPRESSED_BYTES; and no two entry names may repeat or clash when
    letter case is ignored, compared over the entry paths and their parent folders
    with pack_builder.find_case_clash, nor may one name be both a file and a folder —
    on a case-insensitive file system two such entries would silently overwrite each
    other and the pack would then check clean while holding only one of them. The
    archive itself is only read, never modified.
    """
    try:
        archive = zipfile.ZipFile(archive_path)
    except (OSError, zipfile.BadZipFile) as error:
        raise UnsafeArchiveError(
            f"{archive_path} is not a readable ZIP archive: {error}"
        ) from error
    with archive:
        infos = archive.infolist()
        if len(infos) > MAX_ARCHIVE_ENTRIES:
            raise UnsafeArchiveError(
                f"refusing to unpack: {archive_path} has {len(infos)} entries, "
                f"more than the limit of {MAX_ARCHIVE_ENTRIES}"
            )
        total_declared = sum(info.file_size for info in infos)
        if total_declared > MAX_ARCHIVE_UNCOMPRESSED_BYTES:
            raise UnsafeArchiveError(
                f"refusing to unpack: {archive_path} declares {total_declared} uncompressed "
                f"bytes in total, more than the limit of {MAX_ARCHIVE_UNCOMPRESSED_BYTES}"
            )
        entry_names: list[str] = []
        file_names: set[str] = set()
        parent_folders: set[str] = set()
        seen_names: set[str] = set()
        for info in infos:
            raw_name = info.filename
            is_directory = raw_name.endswith("/")
            name = raw_name[:-1] if is_directory else raw_name
            if not check_pack.path_is_safe(name):
                raise UnsafeArchiveError(
                    f"refusing to unpack: {raw_name!r} is not a safe pack-relative path"
                )
            if _is_link_entry(info):
                raise UnsafeArchiveError(f"refusing to unpack: {raw_name!r} is a link")
            if name in seen_names:
                raise UnsafeArchiveError(
                    f"refusing to unpack: the entry name {name!r} appears more than once"
                )
            seen_names.add(name)
            entry_names.append(name)
            if not is_directory:
                file_names.add(name)
            prefix = name
            while "/" in prefix:
                prefix = prefix.rsplit("/", 1)[0]
                parent_folders.add(prefix)
        clash = pack_builder.find_case_clash(entry_names + sorted(parent_folders))
        if clash is not None:
            first, second = clash
            raise UnsafeArchiveError(
                f"refusing to unpack: {first!r} and {second!r} differ only in letter case"
            )
        for name in sorted(file_names):
            if name in parent_folders:
                raise UnsafeArchiveError(
                    f"refusing to unpack: {name!r} is both a file and a folder"
                )
        destination.mkdir(parents=True)
        try:
            for info in infos:
                raw_name = info.filename
                is_directory = raw_name.endswith("/")
                name = raw_name[:-1] if is_directory else raw_name
                # name is safe, so destination / name stays inside destination.
                target = destination / name
                if is_directory:
                    target.mkdir(parents=True, exist_ok=True)
                    continue
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(info) as entry, open(target, "wb") as sink:
                    _copy_entry(entry, sink, info.file_size, raw_name)
        except (OSError, RuntimeError, EOFError, zipfile.BadZipFile, zlib.error) as error:
            # A truncated or corrupt archive fails partway through; that is
            # reported, never half-unpacked and accepted. A cut-off compressed
            # entry raises EOFError and corrupt compressed bytes raise zlib.error,
            # neither of which is an OSError.
            raise UnsafeArchiveError(f"could not unpack {archive_path}: {error}") from error


def _pack_file_paths(pack_folder: Path) -> list[str]:
    """Every file in the pack folder as a pack-relative path, in a fixed order.

    os.walk with followlinks=False, like the unsafe-entry check below, so a link is
    never walked into.
    """
    paths: list[str] = []
    for directory, _dirnames, filenames in os.walk(pack_folder, followlinks=False):
        for name in filenames:
            paths.append((Path(directory) / name).relative_to(pack_folder).as_posix())
    return sorted(paths)


def _reject_case_clash(pack_folder: Path) -> None:
    """Refuse a pack folder with two file paths that collide when letter case is ignored.

    The launcher's installer compares entry names without regard to case, so a pack
    holding both `mod/skin.bwtex` and `mod/Skin.bwtex` would check clean on a
    case-sensitive disk and then lose one of the two when installed. The builder
    refuses the same clash when it packs a source folder (pack_builder.find_case_clash).
    """
    clash = pack_builder.find_case_clash(_pack_file_paths(pack_folder))
    if clash is not None:
        first, second = clash
        raise UnsafePackError(f"refusing to check: {first} and {second} differ only in letter case")


@contextlib.contextmanager
def pack_folder_argument(argument: str) -> Iterator[Path]:
    """Yield the pack folder to check for a folder or .mw3pack argument.

    A folder is yielded as it lies; the checker never writes to it. A .mw3pack is
    unpacked into a temporary folder that is removed when the block ends; the
    archive itself is only read, never modified.
    """
    path = Path(argument)
    if path.is_dir():
        # os.walk never looks at the top folder itself, so its own link test is
        # here, before anything else: a junction would otherwise be walked into
        # as if it were a plain folder.
        if pack_builder._is_link(path):
            raise UnsafePackError(f"refusing to check: {path} is a symbolic link or junction")
        _reject_case_clash(path)
        yield path
        return
    if path.is_file() and path.suffix.lower() == ARCHIVE_SUFFIX:
        # ignore_cleanup_errors: on Windows a process that outlives the runtime can
        # still hold a file in the temporary folder for a moment, so removing the
        # folder can fail once; that failure is ignored, so cleanup never prints a
        # traceback or a path.
        with tempfile.TemporaryDirectory(
            prefix="mw3pack-check-", ignore_cleanup_errors=True
        ) as temporary:
            unpacked = Path(temporary) / "pack"
            unpack_archive(path, unpacked)
            yield unpacked
        return
    raise InputError(f"not a pack folder or a {ARCHIVE_SUFFIX} file: {argument}")


def _reject_unsafe_entries(pack_folder: Path) -> None:
    """Refuse a pack folder holding a link or an entry that is not a regular file or folder.

    The builder refuses the same things in a source folder, because the pack is
    copied into the temporary pack library below: a link could pull a file from
    outside the pack into that copy, and a named pipe would make the copy hang.
    The link test is the builder's, which on Windows reads the reparse-point
    attribute, so a junction is caught on every supported Python.
    """
    for directory, dirnames, filenames in os.walk(pack_folder, followlinks=False):
        # Every directory is checked when its parent lists it, before os.walk
        # descends into it; followlinks=False alone misses Windows junctions on
        # Python 3.11.
        for name in dirnames + filenames:
            entry = Path(directory) / name
            if pack_builder._is_link(entry):
                raise UnsafePackError(f"refusing to check: {entry} is a symbolic link or junction")
            if not entry.is_file() and not entry.is_dir():
                raise UnsafePackError(
                    f"refusing to check: {entry} is not a regular file or a directory"
                )


def _copy_pack(source: Path, destination: Path) -> None:
    """Copy the pack folder to destination, which the runtime reads as the library's pack.

    Links and non-regular entries were refused first, so the copy cannot pull in
    anything from outside the pack. The source folder is only read, never modified.
    """
    shutil.copytree(source, destination)


def _without_temporary_root(text: str, temporary_root: Path) -> str:
    """Every spelling of the temporary folder's path in text, replaced.

    The runtime was given paths inside the temporary folder on its command line and
    may repeat them in either slash spelling, so both spellings are replaced; on
    Windows the match ignores letter case, as the file system there does.
    """
    spellings = {
        str(temporary_root).replace("/", "\\"),
        str(temporary_root).replace("\\", "/"),
    }
    for spelling in spellings:
        if os.name == "nt":
            text = re.sub(re.escape(spelling), "<temporary folder>", text, flags=re.IGNORECASE)
        else:
            text = text.replace(spelling, "<temporary folder>")
    return text


def _read_stderr_detail(stderr_path: Path, temporary_root: Path) -> str:
    """At most MAX_RUNTIME_DETAIL_BYTES from the end of the runtime's standard error.

    Standard error is only ever shown to a person in a failure message, never
    parsed, so it is decoded with replacement and an invalid byte is not fatal.
    The end is kept because a runtime that floods standard error leaves its last
    words there. The temporary folder's path is replaced first, in both slash
    spellings: the runtime was given paths inside it on its command line and may
    repeat them, and this tool never prints an absolute path from this machine that
    nobody gave it.
    """
    size = stderr_path.stat().st_size
    with open(stderr_path, "rb") as error_file:
        if size > MAX_RUNTIME_DETAIL_BYTES:
            error_file.seek(-MAX_RUNTIME_DETAIL_BYTES, os.SEEK_END)
        detail_bytes = error_file.read(MAX_RUNTIME_DETAIL_BYTES)
    detail = detail_bytes.decode("utf-8", errors="replace").strip()
    return _without_temporary_root(detail, temporary_root)


def run_content_report(
    runtime_exe: Path, install_dir: Path, write_dir: Path, pack_library: Path
) -> str:
    """Run the runtime's content report command and return its standard output.

    Tests replace this content-report call; contract validation may separately
    invoke the native stock-share checker. The command is contract 3's:
    `mw3 --content-report --install <game folder> --write-dir <folder> --pack-library <folder>`.

    The runtime's standard output and standard error each go to their own file in
    the temporary folder of the run — the folder that holds write_dir — passed to
    subprocess.run as open files, with stdin=DEVNULL, the command as a list of
    arguments with no shell, and timeout=RUNTIME_TIMEOUT_SECONDS. A file cannot
    fill and block the runtime the way a pipe can, and a child process that
    inherits the handle cannot make this function wait once the runtime is gone,
    so the timeout is the only wait. When the limit passes, subprocess.run kills
    the runtime and raises subprocess.TimeoutExpired.

    Once the runtime has ended, the output file is read once — at most
    MAX_REPORT_BYTES + 1 bytes — and more than MAX_REPORT_BYTES is raised as
    ReportUnreadableError. Those bytes are decoded strictly as UTF-8 —
    a leading byte order mark is accepted — and a decoding error is also raised as
    ReportUnreadableError, never repaired. The function raises FileNotFoundError
    when no such executable is found, and RuntimeFailedError when the runtime
    exits nonzero, with at most MAX_RUNTIME_DETAIL_BYTES of its standard error in
    the message.
    """
    command = [
        str(runtime_exe),
        "--content-report",
        "--install",
        str(install_dir),
        "--write-dir",
        str(write_dir),
        "--pack-library",
        str(pack_library),
    ]
    # The temporary folder check_pack_folder made for this run holds write_dir and
    # pack_library; the two capture files sit beside them, where the runtime — told
    # only about write_dir and pack_library — never looks.
    temporary_root = write_dir.parent
    stdout_path = temporary_root / "content-report.stdout"
    stderr_path = temporary_root / "content-report.stderr"
    with open(stdout_path, "wb") as stdout_file, open(stderr_path, "wb") as stderr_file:
        completed = subprocess.run(
            command,
            stdin=subprocess.DEVNULL,
            stdout=stdout_file,
            stderr=stderr_file,
            timeout=RUNTIME_TIMEOUT_SECONDS,
            # A failing runtime is reported below with its own message, so the exit
            # code is read by hand and no exception is wanted here.
            check=False,
        )
    # The report file is read once, at most one byte past the limit: more than
    # MAX_REPORT_BYTES means the runtime printed without end. stat is not called;
    # the length is what the one read returns.
    with open(stdout_path, "rb") as report_file:
        report_bytes = report_file.read(MAX_REPORT_BYTES + 1)
    if len(report_bytes) > MAX_REPORT_BYTES:
        raise ReportUnreadableError(f"its standard output is longer than {MAX_REPORT_BYTES} bytes")
    if completed.returncode != 0:
        detail = _read_stderr_detail(stderr_path, temporary_root)
        message = f"the runtime exited with code {completed.returncode}"
        raise RuntimeFailedError(f"{message}: {detail}" if detail else message)
    try:
        text = report_bytes.decode("utf-8")
    except UnicodeDecodeError as error:
        raise ReportUnreadableError(f"its standard output is not UTF-8: {error}") from error
    # A leading byte order mark is accepted and dropped.
    return text.removeprefix("\ufeff")


def parse_report(text: str) -> dict[str, Any]:
    """Read the runtime's content report, enforcing the rules a reader must enforce.

    Returns the report. Raises ReportUnreadableError when the document is not JSON,
    is not an object, has a report_version whose first number this tool does not
    know, or breaks the report schema — a missing required field, an unknown field,
    a wrong type. Such a document is never treated as a clean pack.
    """
    if len(text) > MAX_REPORT_BYTES:
        # run_content_report already reads at most this much; the check here also
        # covers a report handed to this function any other way.
        raise ReportUnreadableError(f"it is longer than {MAX_REPORT_BYTES} bytes")
    try:
        report = json.loads(
            text,
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_non_json_constant,
        )
    except ValueError as error:
        raise ReportUnreadableError(f"it is not JSON: {error}") from error
    if not isinstance(report, dict):
        raise ReportUnreadableError("it is not a JSON object")
    version = report.get("report_version")
    if not isinstance(version, str) or "." not in version:
        raise ReportUnreadableError(f"report_version {version!r} is not a version number")
    major = version.split(".", 1)[0]
    if major not in KNOWN_REPORT_MAJOR_VERSIONS:
        known = ", ".join(sorted(KNOWN_REPORT_MAJOR_VERSIONS))
        raise ReportUnreadableError(
            f"report_version {version!r}: this tool reads major version {known} only"
        )
    schema = json.loads(REPORT_SCHEMA_PATH.read_text(encoding="utf-8"))
    violations = json_schema_subset.find_violations(report, schema)
    if violations:
        details = "; ".join(
            f"{violation.path or '/'}: {violation.message}" for violation in violations
        )
        raise ReportUnreadableError(f"it breaks the report schema: {details}")
    # Validate file paths separately from the free-text message sanitization.
    for problems in [report["problems"], *(source["problems"] for source in report["sources"])]:
        for problem in problems:
            if "file" in problem and not check_pack.path_is_safe(problem["file"]):
                raise ReportUnreadableError("it contains an unsafe file path")
    return report


def find_pack_source(report: dict[str, Any], pack_id: str) -> dict[str, Any] | None:
    """The report's source for this pack, or None when the report does not name it.

    Raises ReportUnreadableError when more than one source is the checked pack: two
    sources for one pack make the report ambiguous — one may be clean while the
    other holds an error — so it is not a report this tool can read.
    """
    matches = [
        source
        for source in report["sources"]
        if source["origin"] == "pack" and source["id"] == pack_id
    ]
    if len(matches) > 1:
        raise ReportUnreadableError(f"it names pack {pack_id} more than once")
    return matches[0] if matches else None


def _item_line(item: dict[str, Any]) -> str:
    text = item["name"]
    if "lod" in item:
        text += f" (LOD {item['lod']})"
    if item.get("title"):
        text += f" ({item['title']})"
    if item.get("target"):
        text += f", target {item['target']}"
    if item.get("kind"):
        text += f", {item['kind']}"
    if item.get("used") is False:
        text += " -- not used"
    return text


# An absolute path of the machine the runtime ran on, in any of its three forms: a
# drive letter followed by a colon and a slash or backslash, a path starting with
# two backslashes, or a path starting with a slash. Contract 3 keeps such a path out
# of a report's message; whatever the runtime put there, this tool prints no absolute
# path of the player's machine either. A path runs to the next space or quote.
#
# A slash counts as the start of a path only at the start of the text or after a
# space, quote, bracket or one of "=,;". Without that rule the slash inside a
# pack-relative path such as "my-mod/mod.txt" would be taken for the start of an
# absolute path, and the path a modder needs to see would be cut. For the same reason
# a drive letter must not be the end of a longer word.
_ABSOLUTE_PATH_PATTERN = re.compile(
    r"""(?<![A-Za-z0-9])[A-Za-z]:[\\/][^\s"']*|\\\\[^\s"']*|(?<![^\s"'(\[=,;])/[^\s"']*"""
)


def _printable_message(message: str) -> str:
    """A problem's message to print: each absolute path in it becomes the note."""
    return _ABSOLUTE_PATH_PATTERN.sub("(a path was removed)", message)


def _problem_line(problem: dict[str, Any]) -> str:
    text = f"{problem['severity']} {problem['code']}: {_printable_message(problem['message'])}"
    if problem.get("file"):
        where = problem["file"]
        if problem.get("line") is not None:
            where += f", line {problem['line']}"
        text += f" ({where})"
    return text


def _errors_first(problem: dict[str, Any]) -> int:
    # Errors print before warnings; the sort is stable, so each group keeps the
    # runtime's own order.
    return 0 if problem["severity"] == "error" else 1


def format_report(report: dict[str, Any], source: dict[str, Any]) -> tuple[list[str], int, int]:
    """The lines that print what the game would see, with the error and warning counts."""
    lines = []
    header = f"pack {source['id']}"
    if source.get("name"):
        header += f" ({source['name']})"
    if source.get("version"):
        header += f", version {source['version']}"
    lines.append(header)
    if source["used"]:
        ticked = ", ".join(source["ticked_for"]) or "no entry"
        lines.append(f"  the game uses this pack, ticked for {ticked}")
    else:
        lines.append("  the game leaves this whole pack out")
    for kind in ADD_KINDS:
        items = source["adds"].get(kind)
        if not items:
            continue
        lines.append(f"  adds {kind}:")
        for item in items:
            lines.append(f"    {_item_line(item)}")
    # The pack's own problems plus the ones that belong to no single source.
    problems = list(source["problems"]) + list(report["problems"])
    if problems:
        lines.append("  problems:")
        for problem in sorted(problems, key=_errors_first):
            lines.append(f"    {_problem_line(problem)}")
    errors = sum(1 for problem in problems if problem["severity"] == "error")
    warnings = len(problems) - errors
    return lines, errors, warnings


def check_pack_folder(pack: Path, runtime: str | None, install: str | None, *,
                      local_mod_studio: bool = False) -> int:
    """Run the whole check on a pack folder and return the exit code.

    local_mod_studio is the explicit local Mod Studio development context: it is the
    only thing that lets the contract 1 check accept the reserved development
    min_engine_version 0.0.0, and it relaxes no other check.
    """
    _reject_unsafe_entries(pack)
    if install is not None and not Path(install).is_dir():
        print(f"no game folder at {Path(install)}")
        return 2
    problems = check_pack.check_pack(
        pack,
        native_runtime=Path(runtime) if runtime is not None else None,
        stock_root=Path(install) if install is not None else None,
        local_mod_studio=local_mod_studio,
    )
    for problem in problems:
        print(problem.line())
    if problems:
        print("the pack fails the contract 1 check; the game was not asked")
        return 1
    print("the pack passes the contract 1 check")
    if runtime is None:
        print("no --runtime was given: the game was not asked about this pack")
        return 0
    if install is None:
        # main refuses --runtime without --install, so this is not reachable.
        print("--runtime needs --install <game folder>")
        return 2
    install_dir = Path(install)
    # The check passed, so pack.json is valid and has an id; the pack's folder in
    # the temporary library is named by it (contract 2).
    manifest = json.loads((pack / MANIFEST_NAME).read_text(encoding="utf-8"))
    pack_id = manifest["id"]
    # The same ignore_cleanup_errors as in pack_folder_argument: on Windows a
    # process that outlives the runtime can still hold a file in the temporary
    # folder for a moment, and a cleanup failure must never print a traceback or
    # a path.
    with tempfile.TemporaryDirectory(
        prefix="mw3pack-check-", ignore_cleanup_errors=True
    ) as temporary:
        temporary_root = Path(temporary)
        pack_library = temporary_root / "pack-library"
        _copy_pack(pack, pack_library / pack_id)
        write_dir = temporary_root / "write-dir"
        write_dir.mkdir()
        if "gameplay" in manifest:
            # A new model target is provided only by enabled gameplay. Check
            # the same IA selection a fresh launcher install creates, rather
            # than reporting the pack's own model as an unknown target.
            ticks = write_dir / "campaigns/ia/mods.txt"
            ticks.parent.mkdir(parents=True)
            ticks.write_text(f"mod={pack_id}\n", encoding="utf-8", newline="\n")
            print("checking gameplay enabled for Instant Action in a temporary profile")
        try:
            output_text = run_content_report(Path(runtime), install_dir, write_dir, pack_library)
        except subprocess.TimeoutExpired:
            print(
                f"{REPORT_UNREADABLE_MESSAGE}: the runtime did not answer within "
                f"{RUNTIME_TIMEOUT_SECONDS} seconds"
            )
            return 2
        except FileNotFoundError:
            print(f"{REPORT_UNREADABLE_MESSAGE}: no runtime found: {runtime}")
            return 2
        except OSError as error:
            print(f"{REPORT_UNREADABLE_MESSAGE}: the runtime could not be started: {error}")
            return 2
        except RuntimeFailedError as error:
            print(f"{REPORT_UNREADABLE_MESSAGE}: {error}")
            return 2
        except ReportUnreadableError as error:
            print(f"{REPORT_UNREADABLE_MESSAGE}: {error}")
            return 2
    try:
        report = parse_report(output_text)
        source = find_pack_source(report, pack_id)
    except ReportUnreadableError as error:
        print(f"{REPORT_UNREADABLE_MESSAGE}: {error}")
        return 2
    if source is None:
        print(f"{REPORT_UNREADABLE_MESSAGE}: it does not name pack {pack_id}")
        return 2
    lines, errors, warnings = format_report(report, source)
    for line in lines:
        print(line)
    plural_errors = "s" if errors != 1 else ""
    plural_warnings = "s" if warnings != 1 else ""
    print(f"{errors} error{plural_errors}, {warnings} warning{plural_warnings}")
    return 1 if errors else 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Check a content pack and show the runtime's content report on it.",
    )
    parser.add_argument("pack", help="a pack folder or a .mw3pack archive")
    parser.add_argument(
        "--runtime",
        metavar="MW3",
        help="the mw3 executable to ask for its content report; needs --install",
    )
    parser.add_argument(
        "--install",
        metavar="FOLDER",
        help="the game folder to give the runtime; only used with --runtime",
    )
    parser.add_argument(
        "--local-mod-studio",
        action="store_true",
        help="accept the reserved development min_engine_version 0.0.0; only for a local "
        "Mod Studio development pack, never for a shared or published one",
    )
    return parser


def main(arguments: list[str]) -> int:
    args = build_parser().parse_args(arguments)
    if args.runtime and not args.install:
        print("--runtime needs --install <game folder>")
        return 2
    if args.install and not args.runtime:
        print("--install is only used together with --runtime")
        return 2
    try:
        with pack_folder_argument(args.pack) as pack:
            return check_pack_folder(pack, args.runtime, args.install,
                                     local_mod_studio=args.local_mod_studio)
    except InputError as error:
        print(error)
        return 2
    except (UnsafeArchiveError, UnsafePackError) as error:
        print(error)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
