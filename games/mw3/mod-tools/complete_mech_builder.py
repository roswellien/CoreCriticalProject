"""Build a complete added mech from mech-source.json and a schema 3 payload/.

The build-only recipe never enters the archive. Native admission reads a private
snapshot; the generic builder packages only that admitted payload. Stock is an
explicit read-only checker input and is never a copy/export source.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import pack_builder


def _refuse(message: str) -> None:
    raise pack_builder.PackBuildError(
        [pack_builder.check_pack.Problem("mech-closure-invalid", message)]
    )


def _snapshot(folder: Path) -> dict[str, str]:
    return {
        name: pack_builder._file_sha256(folder / name) for name in pack_builder._pack_files(folder)
    }


def build_complete_mech(
    source_folder: Path,
    output_dir: Path,
    *,
    native_runtime: Path | None = None,
    stock_root: Path | None = None,
    local_mod_studio: bool = False,
) -> Path:
    # local_mod_studio is the explicit local Mod Studio development context, forwarded
    # to the generic builder: it is the only thing that accepts the reserved development
    # min_engine_version 0.0.0, and it relaxes no other check.
    source, output = Path(source_folder), Path(output_dir)
    if pack_builder._is_link(source):
        raise pack_builder.UnsafeSourceError(f"source is a link: {source}")
    resolved, destination = source.resolve(), output.resolve()
    if destination == resolved or resolved in destination.parents:
        raise pack_builder.OutputExistsError(output, "output is inside the authoring source")
    pack_builder._reject_unsafe_entries(source)
    clash = pack_builder.find_case_clash(pack_builder._pack_files(source))
    if clash:
        raise pack_builder.UnsafeSourceError(f"case collision: {clash[0]} and {clash[1]}")
    recipe = source / "mech-source.json"
    if not recipe.is_file() or recipe.stat().st_size > 128 * 1024:
        _refuse("mech-source.json is missing or exceeds 128 KiB")
    try:
        value = json.loads(
            recipe.read_text(encoding="utf-8"),
            object_pairs_hook=pack_builder._reject_duplicate_keys,
        )
        if (
            not isinstance(value, dict)
            or type(value.get("version")) is not int
            or value["version"] != 1
        ):
            _refuse("unsupported mech-source.json version")
    except (OSError, ValueError, RecursionError) as error:
        _refuse(f"mech-source.json: {error}")
    if not (source / "payload/pack.json").is_file():
        _refuse("payload/pack.json is required")
    if native_runtime is None or stock_root is None:
        _refuse(
            "complete closure requires --native-runtime and --stock-root; resolution not verified"
        )
    # Keep both staging passes on the requested output volume, including the
    # generic builder's own temporary copy. No data or profile root is inferred.
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="complete-mech-", dir=output) as temporary:
        staging = Path(temporary) / "source"
        staging.mkdir()
        shutil.copyfile(recipe, staging / recipe.name)
        shutil.copytree(source / "payload", staging / "payload")
        before = _snapshot(staging)
        command = [
            str(native_runtime.resolve()),
            "--check-mech-source",
            str(staging.resolve()),
            "--install",
            str(stock_root.resolve()),
        ]
        try:
            environment = os.environ.copy()
            environment["TEMP"] = environment["TMP"] = environment["TMPDIR"] = str(
                Path(temporary).resolve()
            )
            result = subprocess.run(
                command,
                check=False,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=180,
                env=environment,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            _refuse(f"native complete-mech validation unavailable: {error}")
        report = result.stdout + result.stderr
        if result.returncode or "mech-source-v1: valid" not in report.splitlines():
            _refuse("native complete-mech validation refused: " + report[-12000:].strip())
        if _snapshot(staging) != before:
            _refuse("source snapshot changed during native admission")
        # tempfile.tempdir is process-global; avoid changing it. The generic
        # builder accepts a private staging parent solely for this second copy.
        return pack_builder.build_pack(
            staging / "payload",
            output,
            native_runtime=native_runtime,
            stock_root=stock_root,
            temporary_dir=Path(temporary),
            local_mod_studio=local_mod_studio,
        )


def main(arguments: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_folder", type=Path)
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("--native-runtime", type=Path, required=True)
    parser.add_argument("--stock-root", type=Path, required=True)
    parser.add_argument(
        "--local-mod-studio",
        action="store_true",
        help="accept the reserved development min_engine_version 0.0.0; only for a local "
        "Mod Studio development pack, never for a shared or published one",
    )
    args = parser.parse_args(arguments)
    try:
        archive = build_complete_mech(
            args.source_folder,
            args.output_dir,
            native_runtime=args.native_runtime,
            stock_root=args.stock_root,
            local_mod_studio=args.local_mod_studio,
        )
    except (
        pack_builder.PackBuildError,
        pack_builder.UnsafeSourceError,
        pack_builder.OutputExistsError,
        OSError,
    ) as error:
        print(f"build failed: {error}", file=sys.stderr)
        return 1
    print(f"wrote {archive} (sha256 {pack_builder._file_sha256(archive)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
