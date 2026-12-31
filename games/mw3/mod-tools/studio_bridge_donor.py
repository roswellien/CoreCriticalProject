"""Default-off donor bridge contracts. No import, decoding, fitting or export handlers yet.

The flag is resolved once from the process environment. Requests and projects cannot
enable it. Later donor modules extend these fixed sibling entry points.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Any

FEATURE_ENVIRONMENT = "CORE_CRITICAL_STUDIO_DONOR_IMPORT"
ENABLED = os.environ.get(FEATURE_ENVIRONMENT) == "1"
OPERATIONS = ("donor-import", "mw3-read-controller", "donor-fit", "prepare-export")

# Result spellings are shared now, while every corresponding operation still refuses.
# In particular, summary is not controller_summary, and preparation returns provenance.
RESULT_FIELDS = {
    "donor-import": ("import", "skeleton", "exterior", "cockpit"),
    "mw3-read-controller": ("definition", "controllers", "motions", "summary"),
    "donor-fit": ("candidate", "report", "lods", "cockpit"),
    "prepare-export": ("prepared_source", "report", "inventory", "provenance"),
}


def capabilities() -> dict[str, str]:
    """A test opt-in cannot advertise handlers that have not been implemented."""
    return {operation: "unavailable" if ENABLED else "guarded" for operation in OPERATIONS}


def register_commands(subparsers: Any) -> None:
    """Keep executable selection on the CLI, outside request/project data."""
    for operation in OPERATIONS:
        parser = subparsers.add_parser(operation, help="donor operation (not available yet)")
        parser.add_argument("--request", type=Path, required=True)
        if operation in ("mw3-read-controller", "prepare-export"):
            parser.add_argument("--runtime", type=Path, required=True)
            parser.add_argument("--install", type=Path, required=True)
        if operation != "mw3-read-controller":
            parser.add_argument("--blender", type=Path, default=None)


def dispatch(arguments: Any) -> dict[str, Any]:
    """Fail before opening any request, output directory, runtime or stock archive."""
    operation = arguments.command
    if not ENABLED:
        message = "Donor import is disabled in this bridge process."
    elif not _absolute_local(arguments.request):
        message = "--request must name an absolute local JSON file."
    elif operation in ("mw3-read-controller", "prepare-export") and (
        not _absolute_local(arguments.runtime) or not _absolute_local(arguments.install)
    ):
        message = "--runtime and --install must be absolute machine-setting paths."
    elif getattr(arguments, "blender", None) is not None and not _absolute_local(arguments.blender):
        message = "--blender must name an absolute local machine-setting path."
    else:
        message = "This donor operation is unavailable in this build. No files were read or written."
    return {"ok": False, "context": operation, "message": message}


def _absolute_local(path: Path) -> bool:
    return path.is_absolute() and not str(path).replace("\\", "/").startswith("//")
