"""Default-off donor bridge contracts for imports and the native MW3 snapshot handler.

The flag is resolved once from the process environment. Requests and projects cannot
enable it. Later donor modules extend these fixed sibling entry points.
"""

from __future__ import annotations

import importlib.util
import os
import re
import sys
from pathlib import Path
from types import ModuleType
from typing import Any

FEATURE_ENVIRONMENT = "CORE_CRITICAL_STUDIO_DONOR_IMPORT"
ENABLED = os.environ.get(FEATURE_ENVIRONMENT) == "1"
OPERATIONS = (
    "donor-import",
    "mw3-read-controller",
    "donor-suggest",
    "donor-fit",
    "prepare-export",
)
# These read the installed game, so they need the runtime and the game folder.
STOCK_OPERATIONS = ("mw3-read-controller", "donor-suggest", "prepare-export")
# These never start Blender.
OPERATIONS_WITHOUT_BLENDER = ("mw3-read-controller", "donor-suggest")
MOD_TOOLS_DIR = Path(__file__).resolve().parent
DONOR_IMPORT_PATH = MOD_TOOLS_DIR / "donor_import.py"

# Result spellings are shared across PRs.
# In particular, summary is not controller_summary, and preparation returns provenance.
RESULT_FIELDS = {
    "donor-import": ("import", "skeleton", "exterior", "cockpit"),
    "mw3-read-controller": ("definition", "controllers", "motions", "summary"),
    "donor-suggest": ("reverse_knees", "ranking"),
    "donor-fit": ("candidate", "report", "lods", "cockpit"),
    "prepare-export": ("prepared_source", "report", "inventory", "provenance"),
}


def capabilities() -> dict[str, str]:
    """Report guarded when disabled, and exact handler availability when enabled."""
    if not ENABLED:
        return dict.fromkeys(OPERATIONS, "guarded")
    return {
        "donor-import": "available",
        "mw3-read-controller": "available",
        "donor-suggest": "available",
        "donor-fit": "available",
        "prepare-export": "unavailable",
    }


def register_commands(subparsers: Any) -> None:
    """Keep executable selection on the CLI, outside request/project data."""
    for operation in OPERATIONS:
        help_text = {
            "donor-import": "import a local model file or decoded MW5 inventory into an immutable run",
            "mw3-read-controller": "decode an installed MW3 mech's definition, skeletons and gaits",
            "donor-suggest": "rank the installed MW3 mechs by how well an import could move like them",
        }.get(operation, "donor operation (not available yet)")
        parser = subparsers.add_parser(operation, help=help_text)
        parser.add_argument("--request", type=Path, required=True)
        if operation in STOCK_OPERATIONS:
            parser.add_argument("--runtime", type=Path, required=True)
            parser.add_argument("--install", type=Path, required=True)
        if operation not in OPERATIONS_WITHOUT_BLENDER:
            parser.add_argument("--blender", type=Path, default=None)
        if operation == "donor-import":
            parser.add_argument("--plain-color", type=str, default=None)
            parser.add_argument("--uv-generation", type=str, default=None)


def _load_fixed_sibling(module_name: str, module_path: Path) -> ModuleType:
    """Load a sibling donor module by exact path without sys.path search."""
    if not module_path.is_file():
        raise RuntimeError(f"missing local sibling {module_path.name}")
    existing = sys.modules.get(module_name)
    existing_file = getattr(existing, "__file__", None) if existing is not None else None
    if existing is not None and existing_file is not None:
        try:
            if os.path.samefile(existing_file, module_path):
                return existing
        except OSError:
            pass
    spec = importlib.util.spec_from_file_location(module_name, module_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"could not load {module_path.name}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[module_name] = module
    spec.loader.exec_module(module)
    return module


def dispatch(arguments: Any) -> dict[str, Any]:
    """Fail before opening any request, output directory, runtime or stock archive."""
    operation = arguments.command
    if not ENABLED:
        message = "Donor import is disabled in this bridge process."
    elif not _absolute_local(arguments.request):
        message = "--request must name an absolute local JSON file."
    elif operation in STOCK_OPERATIONS and (
        not _absolute_local(arguments.runtime) or not _absolute_local(arguments.install)
    ):
        message = "--runtime and --install must be absolute machine-setting paths."
    elif getattr(arguments, "blender", None) is not None and not _absolute_local(arguments.blender):
        message = "--blender must name an absolute local machine-setting path."
    elif operation == "donor-import":
        try:
            importer = _load_fixed_sibling("donor_import", DONOR_IMPORT_PATH)
            return importer.run_donor_import(
                arguments.request,
                blender=getattr(arguments, "blender", None),
                plain_color_arg=getattr(arguments, "plain_color", None),
                uv_generation=getattr(arguments, "uv_generation", None),
            )
        except Exception as error:
            context = getattr(error, "context", operation)
            detail = getattr(error, "detail", str(error))
            return {"ok": False, "context": context, "message": detail}
    elif operation == "donor-fit":
        try:
            if not arguments.request.is_file():
                raise FileNotFoundError(f"Request file is missing: {arguments.request}")
            fitter = _load_fixed_sibling("donor_fit", MOD_TOOLS_DIR / "donor_fit.py")
            return fitter.run_donor_fit(arguments.request, blender=getattr(arguments, "blender", None))
        except Exception as error:
            result = {"ok": False, "context": getattr(error, "context", operation),
                      "message": getattr(error, "detail", str(error))}
            # Tool and converter failures may lack geometry IDs. Keep a stable
            # context when possible, otherwise identify the whole fit operation.
            context = result["context"]
            fallback = context if isinstance(context,str) and re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}",context) else operation
            ids = getattr(error,"ids",None)
            valid = ids and all(isinstance(value,str) and re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}",value) for value in ids)
            result["ids"] = ids if valid else [fallback]
            return result
    elif operation == "donor-suggest":
        try:
            if not arguments.request.is_file():
                raise FileNotFoundError(f"Request file is missing: {arguments.request}")
            suggester = _load_fixed_sibling("donor_suggest", MOD_TOOLS_DIR / "donor_suggest.py")
            return suggester.run_donor_suggest(
                arguments.request, arguments.runtime, arguments.install
            )
        except Exception as error:
            context = getattr(error, "context", operation)
            return {"ok": False, "context": context, "message": getattr(error, "detail", str(error))}
    elif operation == "mw3-read-controller":
        # The dispatcher installs only fixed sibling import paths, including
        # packaged pack tools. Executable paths are never read from JSON.
        from mw3_donor import read_controller

        try:
            return read_controller(arguments.request, arguments.runtime, arguments.install)
        except Exception as error:
            return {"ok": False, "context": operation, "message": str(error)}
    else:
        message = "This donor operation is unavailable in this build. No files were read or written."
    return {"ok": False, "context": operation, "message": message}


def _absolute_local(path: Path) -> bool:
    return path.is_absolute() and not str(path).replace("\\", "/").startswith("//")


def prepare_donor_gaits(*args, **kwargs):
    """Shared preparation helper; this does not enable the future export handler."""
    generator = _load_fixed_sibling("donor_gaits", MOD_TOOLS_DIR / "donor_gaits.py")
    return generator.prepare_gaits(*args, **kwargs)
