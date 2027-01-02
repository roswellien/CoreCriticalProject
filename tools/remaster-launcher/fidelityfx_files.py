"""The reviewed AMD FidelityFX files that give a packaged runtime FSR upscaling (#869).

They come from a local copy of the FidelityFX SDK outside Git. AMD's licence allows copies of
the two DLLs in binary form as long as its notice travels with them, so the three files are
staged together or not at all. tools/fidelityfx-probe/dependencies.json holds the pins, and the
game checks the same two DLL hashes before it loads them (renderer/fsr_upscaler.cpp).
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path

from staging_paths import _regular

PIN_FILE = "tools/fidelityfx-probe/dependencies.json"
DLL_SOURCES = ("signedbin/amd_fidelityfx_loader_vk.dll", "signedbin/amd_fidelityfx_upscaler_vk.dll")
NOTICE_SOURCE = "docs/license.md"
# Not beside mw3.exe: the game refuses to start FSR when unchecked AMD DLLs lie there, because
# the SDK's loader would look in that folder first.
STAGED_FOLDER = "resources/fidelityfx/"
STAGED_DLLS = frozenset(STAGED_FOLDER + Path(name).name for name in DLL_SOURCES)
STAGED_NOTICE = "licenses/fidelityfx/license.md"


def checked_sdk(source: Path, sdk: Path) -> tuple[str, dict[str, Path]]:
    """Return the pinned SDK version and its files, or raise when one is not the reviewed file."""
    pins = json.loads((source / PIN_FILE).read_text(encoding="utf-8"))
    files = {}
    for relative, expected_hash in pins["sdk_files"].items():
        path = _regular(sdk / relative)
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected_hash:
            raise ValueError("FidelityFX SDK file is not the reviewed version: " + relative)
        files[relative] = path
    return pins["sdk_version"], files


def staged_dlls(files: dict[str, Path]) -> tuple[tuple[str, bytes], ...]:
    return tuple((STAGED_FOLDER + Path(name).name, files[name].read_bytes())
                 for name in DLL_SOURCES)


def has_complete_bundle(generated_files) -> bool:
    return STAGED_DLLS <= {name for name, _ in generated_files}
