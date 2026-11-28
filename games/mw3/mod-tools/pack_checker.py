"""Check a content pack and show what the game would say about it.

Usage, from the repository root:
    python games/mw3/mod-tools/pack_checker.py <pack folder or .mw3pack> \
        [--runtime <mw3 executable>] [--install <game folder>]

The checker first runs the contract 1 pack check from tools/packs/check_pack.py
(imported, not copied) on the pack and prints each problem with its problem code.
When that check fails it stops there with exit 1 and never asks the runtime.

With --runtime, the checker also puts the pack in a temporary pack library and runs

    mw3 --content-report --install <game folder> --write-dir <temporary folder> --pack-library <temporary library>

with a time limit, reads the JSON document the runtime prints on standard output
(contract 3 in docs/packs/contracts.md), checks it against the rules a reader must
enforce — a known first number in report_version, the required fields present, no
unknown field — and prints in plain words what the game would see: what the pack
adds by kind, which items are not used, and every problem with its code, severity,
message, and file and line when present, errors before warnings. A report that fails
those rules is reported as "the runtime's report could not be read", exit 2, never
as a clean pack.

Exit codes: 0 the pack has no errors (warnings are allowed and counted in the last
line); 1 the pack has errors; 2 the check itself could not run — no runtime found
when one was asked for, a timeout, an unreadable report, an unsafe pack or a bad
argument. With no --runtime the checker runs the contract 1 check only and says
plainly that the game was not asked.

A .mw3pack file is unpacked into a temporary folder with the builder's safety rules
— no entry path may leave the folder and no entry may be a link — and the temporary
folder is removed afterwards; the archive itself is only read. A pack folder is
never modified. The runtime is started through run_content_report, the one function
the tests replace, so no test runs a real mw3 executable.

Example packs are in tests/fixtures/packs/; the report's form is
docs/packs/schemas/content-report-v1.schema.json with an example beside the packs.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile
from collections.abc import Iterator
from pathlib import Path
from typing import Any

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


def unpack_archive(archive_path: Path, destination: Path) -> None:
    """Unpack a .mw3pack archive (a ZIP with pack.json at its root) into destination.

    Every entry name must be a safe pack-relative path — check_pack.path_is_safe
    refuses absolute paths, "..", backslashes and the reserved characters, so no
    entry can land outside destination — and no entry may be a link. The archive
    itself is only read, never modified.
    """
    destination.mkdir(parents=True)
    try:
        archive = zipfile.ZipFile(archive_path)
    except (OSError, zipfile.BadZipFile) as error:
        raise UnsafeArchiveError(
            f"{archive_path} is not a readable ZIP archive: {error}"
        ) from error
    with archive:
        try:
            for info in archive.infolist():
                raw_name = info.filename
                is_directory = raw_name.endswith("/")
                name = raw_name[:-1] if is_directory else raw_name
                if not check_pack.path_is_safe(name):
                    raise UnsafeArchiveError(
                        f"refusing to unpack: {raw_name!r} is not a safe pack-relative path"
                    )
                if _is_link_entry(info):
                    raise UnsafeArchiveError(f"refusing to unpack: {raw_name!r} is a link")
                # name is safe, so destination / name stays inside destination.
                target = destination / name
                if is_directory:
                    target.mkdir(parents=True, exist_ok=True)
                    continue
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(info) as entry, open(target, "wb") as sink:
                    shutil.copyfileobj(entry, sink)
        except (OSError, RuntimeError, zipfile.BadZipFile) as error:
            # A truncated or corrupt archive fails partway through; that is
            # reported, never half-unpacked and accepted.
            raise UnsafeArchiveError(f"could not unpack {archive_path}: {error}") from error


@contextlib.contextmanager
def pack_folder_argument(argument: str) -> Iterator[Path]:
    """Yield the pack folder to check for a folder or .mw3pack argument.

    A folder is yielded as it lies; the checker never writes to it. A .mw3pack is
    unpacked into a temporary folder that is removed when the block ends; the
    archive itself is only read, never modified.
    """
    path = Path(argument)
    if path.is_dir():
        yield path
        return
    if path.is_file() and path.suffix.lower() == ARCHIVE_SUFFIX:
        with tempfile.TemporaryDirectory(prefix="mw3pack-check-") as temporary:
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


def run_content_report(
    runtime_exe: Path, install_dir: Path, write_dir: Path, pack_library: Path
) -> str:
    """Run the runtime's content report command and return its standard output.

    This is the one function that starts the game executable, so the tests replace
    it and no test runs a real mw3. The command is contract 3's:
    `mw3 --content-report --install <game folder> --write-dir <folder> --pack-library <folder>`.
    It raises subprocess.TimeoutExpired when the runtime does not answer within
    RUNTIME_TIMEOUT_SECONDS, FileNotFoundError when no such executable is found,
    and RuntimeFailedError when it exits nonzero.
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
    completed = subprocess.run(
        command,
        capture_output=True,
        text=True,
        timeout=RUNTIME_TIMEOUT_SECONDS,
        check=False,
    )
    if completed.returncode != 0:
        detail = (completed.stderr or completed.stdout).strip()
        message = f"the runtime exited with code {completed.returncode}"
        raise RuntimeFailedError(f"{message}: {detail}" if detail else message)
    return completed.stdout


def parse_report(text: str) -> dict[str, Any]:
    """Read the runtime's content report, enforcing the rules a reader must enforce.

    Returns the report. Raises ReportUnreadableError when the document is not JSON,
    is not an object, has a report_version whose first number this tool does not
    know, or breaks the report schema — a missing required field, an unknown field,
    a wrong type. Such a document is never treated as a clean pack.
    """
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
    return report


def find_pack_source(report: dict[str, Any], pack_id: str) -> dict[str, Any] | None:
    """The report's source for this pack, or None when the report does not name it."""
    for source in report["sources"]:
        if source["origin"] == "pack" and source["id"] == pack_id:
            return source
    return None


def _item_line(item: dict[str, Any]) -> str:
    text = item["name"]
    if item.get("title"):
        text += f" ({item['title']})"
    if item.get("target"):
        text += f", target {item['target']}"
    if item.get("kind"):
        text += f", {item['kind']}"
    if item.get("used") is False:
        text += " -- not used"
    return text


def _problem_line(problem: dict[str, Any]) -> str:
    text = f"{problem['severity']} {problem['code']}: {problem['message']}"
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


def check_pack_folder(pack: Path, runtime: str | None, install: str | None) -> int:
    """Run the whole check on a pack folder and return the exit code."""
    _reject_unsafe_entries(pack)
    problems = check_pack.check_pack(pack)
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
    if not install_dir.is_dir():
        print(f"no game folder at {install_dir}")
        return 2
    # The check passed, so pack.json is valid and has an id; the pack's folder in
    # the temporary library is named by it (contract 2).
    manifest = json.loads((pack / MANIFEST_NAME).read_text(encoding="utf-8"))
    pack_id = manifest["id"]
    with tempfile.TemporaryDirectory(prefix="mw3pack-check-") as temporary:
        temporary_root = Path(temporary)
        pack_library = temporary_root / "pack-library"
        _copy_pack(pack, pack_library / pack_id)
        write_dir = temporary_root / "write-dir"
        write_dir.mkdir()
        try:
            output_text = run_content_report(Path(runtime), install_dir, write_dir, pack_library)
        except subprocess.TimeoutExpired:
            print(f"the runtime did not answer within {RUNTIME_TIMEOUT_SECONDS} seconds")
            return 2
        except FileNotFoundError:
            print(f"no runtime found: {runtime}")
            return 2
        except OSError as error:
            print(f"the runtime could not be started: {error}")
            return 2
        except RuntimeFailedError as error:
            print(error)
            return 2
    try:
        report = parse_report(output_text)
    except ReportUnreadableError as error:
        print(f"the runtime's report could not be read: {error}")
        return 2
    source = find_pack_source(report, pack_id)
    if source is None:
        print(f"the runtime's report could not be read: it does not name pack {pack_id}")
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
            return check_pack_folder(pack, args.runtime, args.install)
    except InputError as error:
        print(error)
        return 2
    except (UnsafeArchiveError, UnsafePackError) as error:
        print(error)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
