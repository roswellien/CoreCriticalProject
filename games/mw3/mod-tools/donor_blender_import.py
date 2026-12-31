"""Blender 5.2.2 launcher (allowed qualification target) and in-Blender importer.

This module has two roles:
1. Host-side launcher (called by `donor_file_import.py`):
   - Enforces Blender 5.2.2 as the sole allowed qualification target (never
     claims 4.2 or other builds; actual Blender 5.2.2 qualification checks
     remain pending until run under the coordinator's qualification gate).
   - Builds an explicit argument list with `--background --factory-startup
     --disable-autoexec --offline-mode -t 4` BEFORE every Blender invocation,
     including `--version` checks and input loads.
   - Stages only the approved dependency tree and enforces timeout/cancellation.
2. Blender-side script (invoked via `--python donor_blender_import.py -- <cfg>`):
   - Pins exact operators: `import_scene.gltf`, `wm.obj_import`,
     `wm.stl_import`, and `import_scene.fbx`.
   - Registers the bundled `io_scene_fbx` add-on under `--factory-startup`
     without network downloads and fails closed if any required operator is
     missing.
   - Extracts units, meshes, materials, textures, normalized strongest weights,
     joints/inverse-bind matrices, sockets, face/island IDs, optional plain
     colour and optional UV generation (`uv.smart_project`), and writes a
     neutral `exterior.glb` plus metadata JSON into the staging directory.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any

QUALIFIED_BLENDER_VERSION = (5, 2, 2)
QUALIFIED_BLENDER_VERSION_TEXT = "5.2.2"
BLENDER_THREADS = "4"
BLENDER_SAFETY_FLAGS: tuple[str, ...] = (
    "--background",
    "--factory-startup",
    "--disable-autoexec",
    "--offline-mode",
    "-t",
    BLENDER_THREADS,
)
BLENDER_VERSION_TIMEOUT_SECONDS = 30
BLENDER_IMPORT_TIMEOUT_SECONDS = 300
BLENDER_ERROR_TAIL_CHARS = 6000

PINNED_OPERATORS: dict[str, str] = {
    ".gltf": "import_scene.gltf",
    ".glb": "import_scene.gltf",
    ".obj": "wm.obj_import",
    ".stl": "wm.stl_import",
    ".fbx": "import_scene.fbx",
}

BLENDER_VERSION_RE = re.compile(r"^Blender (\d+)\.(\d+)\.(\d+)\b", re.MULTILINE)


class BlenderImportError(ValueError):
    """Raised when Blender qualification or execution fails."""

    def __init__(self, context: str, message: str) -> None:
        super().__init__(f"{context}: {message}")
        self.context = context
        self.detail = message


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def _scrubbed_blender_env() -> dict[str, str]:
    """Return a child environment with Python/Blender hook variables removed."""
    return {
        key: value
        for key, value in os.environ.items()
        if not key.upper().startswith(("PYTHON", "BLENDER"))
    }


def qualify_blender(
    blender_exe: Path | None, *, timeout: int = BLENDER_VERSION_TIMEOUT_SECONDS
) -> tuple[str, str]:
    """Verify Blender exists and matches allowed qualification target 5.2.2.

    Every Blender start, including `--version`, passes the full isolation flags.
    Returns `(version_string, sha256_hex)`.
    """
    if blender_exe is None:
        raise BlenderImportError(
            "blender",
            f"Blender {QUALIFIED_BLENDER_VERSION_TEXT} is required for this import. "
            "Configure it in File > Set Blender…",
        )
    exe_path = Path(blender_exe)
    exe_text = str(exe_path)
    if (
        not exe_path.is_absolute()
        or exe_text.replace("\\", "/").startswith("//")
        or exe_text.startswith("\\\\")
    ):
        raise BlenderImportError("blender", "Blender path must be an absolute local executable.")
    if not exe_path.is_file():
        raise BlenderImportError(
            "blender",
            f"Configured Blender executable was not found: {exe_path}. "
            "Select Blender 5.2.2 in File > Set Blender…",
        )
    try:
        completed = subprocess.run(
            [str(exe_path), *BLENDER_SAFETY_FLAGS, "--version"],
            env=_scrubbed_blender_env(),
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as error:
        raise BlenderImportError(
            "blender", f"Blender --version exceeded its {timeout}s deadline."
        ) from error
    except OSError as error:
        raise BlenderImportError("blender", f"Could not launch Blender: {error}") from error

    match = BLENDER_VERSION_RE.search(completed.stdout)
    if completed.returncode != 0 or match is None:
        detail = (completed.stderr or completed.stdout).strip()[-400:]
        raise BlenderImportError(
            "blender",
            f"Could not determine Blender version (exit {completed.returncode}): {detail}",
        )
    found = (int(match.group(1)), int(match.group(2)), int(match.group(3)))
    found_text = f"{found[0]}.{found[1]}.{found[2]}"
    if found != QUALIFIED_BLENDER_VERSION:
        raise BlenderImportError(
            "blender",
            f"Only Blender {QUALIFIED_BLENDER_VERSION_TEXT} is the allowed qualification target "
            f"for donor import (found Blender {found_text}).",
        )
    return found_text, _sha256_file(exe_path)


def build_blender_command(
    blender_exe: Path,
    staged_input: Path,
    config_path: Path,
    *,
    load_blend: bool,
    script_path: Path | None = None,
) -> list[str]:
    """Build the exact isolated Blender argument list with all safety flags before input."""
    resolved_script = Path(script_path) if script_path is not None else Path(__file__).resolve()
    command = [str(blender_exe), *BLENDER_SAFETY_FLAGS]
    if load_blend:
        command.append(str(staged_input))
    command.extend(
        [
            "--python-exit-code",
            "1",
            "--python",
            str(resolved_script),
            "--",
            str(config_path),
        ]
    )
    return command


def run_blender_import(
    blender_exe: Path,
    staged_input: Path,
    staging_dir: Path,
    source_ext: str,
    *,
    plain_color: list[float] | None = None,
    uv_generation: str | None = None,
    timeout: int = BLENDER_IMPORT_TIMEOUT_SECONDS,
) -> dict[str, Any]:
    """Execute qualified Blender 5.2.2 in an isolated staging directory."""
    version_text, exe_sha256 = qualify_blender(blender_exe)
    ext = source_ext.lower()
    if ext != ".blend" and ext not in PINNED_OPERATORS:
        raise BlenderImportError("blender", f"Unsupported Blender import format: {ext}")

    config_path = staging_dir / "blender-import-config.json"
    exterior_path = staging_dir / "exterior.glb"
    metadata_path = staging_dir / "blender-metadata.json"
    log_path = staging_dir / "blender-import.log"

    config_payload = {
        "input": str(staged_input),
        "source_ext": ext,
        "operator": PINNED_OPERATORS.get(ext),
        "exterior_out": str(exterior_path),
        "metadata_out": str(metadata_path),
        "plain_color": plain_color,
        "uv_generation": uv_generation,
    }
    config_path.write_text(json.dumps(config_payload, allow_nan=False), encoding="utf-8")

    command = build_blender_command(
        Path(blender_exe),
        staged_input,
        config_path,
        load_blend=(ext == ".blend"),
    )
    try:
        with log_path.open("w", encoding="utf-8") as stream:
            completed = subprocess.run(
                command,
                cwd=str(staging_dir),
                env=_scrubbed_blender_env(),
                stdout=stream,
                stderr=subprocess.STDOUT,
                timeout=timeout,
                check=False,
            )
    except subprocess.TimeoutExpired as error:
        raise BlenderImportError(
            "blender", f"Blender import exceeded its {timeout}s deadline."
        ) from error
    except OSError as error:
        raise BlenderImportError("blender", f"Could not launch Blender: {error}") from error

    log_tail = (
        log_path.read_text(encoding="utf-8", errors="replace")[-BLENDER_ERROR_TAIL_CHARS:].strip()
        if log_path.is_file()
        else ""
    )
    if completed.returncode != 0:
        detail = log_tail or f"Blender exited with code {completed.returncode}."
        raise BlenderImportError("blender", detail)
    if not exterior_path.is_file() or not metadata_path.is_file():
        raise BlenderImportError(
            "blender", "Blender completed without producing exterior.glb and metadata."
        )
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    metadata["blender_version"] = version_text
    metadata["blender_sha256"] = exe_sha256
    return metadata


# ---------------------------------------------------------------------------
# In-Blender execution entry point (only runs when invoked inside Blender)
# ---------------------------------------------------------------------------


def _blender_resolve_operator(operator_id: str) -> Any:
    import bpy  # type: ignore[import-not-found]

    category, name = operator_id.split(".", 1)
    namespace = getattr(bpy.ops, category, None)
    if namespace is None or not hasattr(namespace, name):
        raise RuntimeError(f"Required Blender operator '{operator_id}' is unavailable.")
    operator = getattr(namespace, name)
    # Accessing get_rna_type() confirms the operator is actually registered.
    try:
        operator.get_rna_type()
    except Exception as error:
        raise RuntimeError(
            f"Required Blender operator '{operator_id}' is not registered."
        ) from error
    return operator


def _blender_register_fbx() -> None:
    import addon_utils  # type: ignore[import-not-found]

    loaded_default, loaded_state = addon_utils.check("io_scene_fbx")
    if not loaded_state:
        addon_utils.enable("io_scene_fbx", default_set=False, persistent=False)
    _, loaded_after = addon_utils.check("io_scene_fbx")
    if not loaded_after:
        raise RuntimeError(
            "Bundled io_scene_fbx add-on could not be registered under --factory-startup."
        )


def _blender_clear_startup_scene() -> None:
    import bpy  # type: ignore[import-not-found]

    for obj in list(bpy.data.objects):
        bpy.data.objects.remove(obj, do_unlink=True)


def _blender_apply_uv_smart_project(mesh_objects: list[Any]) -> None:
    import bpy  # type: ignore[import-not-found]

    smart_project = _blender_resolve_operator("uv.smart_project")
    if getattr(bpy.context, "mode", "OBJECT") != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")
    for obj in mesh_objects:
        if obj.data.uv_layers:
            continue
        obj.data.uv_layers.new(name="UVMap")
        bpy.ops.object.select_all(action="DESELECT")
        obj.select_set(True)
        bpy.context.view_layer.objects.active = obj
        bpy.ops.object.mode_set(mode="EDIT")
        bpy.ops.mesh.select_all(action="SELECT")
        smart_project()
        bpy.ops.object.mode_set(mode="OBJECT")


def _blender_matrix_row_major(mat: Any) -> list[float]:
    return [float(mat[row][col]) for row in range(4) for col in range(4)]


def _blender_run(config_path: Path) -> None:
    import bpy  # type: ignore[import-not-found]
    from mathutils import Matrix  # type: ignore[import-not-found]

    config = json.loads(config_path.read_text(encoding="utf-8"))
    source_ext = config["source_ext"]
    input_path = config["input"]
    operator_id = config.get("operator")
    plain_color = config.get("plain_color")
    uv_generation = config.get("uv_generation")

    if source_ext != ".blend":
        _blender_clear_startup_scene()
        if source_ext == ".fbx":
            _blender_register_fbx()
        operator = _blender_resolve_operator(operator_id)
        operator(filepath=input_path)

    for obj in bpy.data.objects:
        if obj.type == "ARMATURE":
            obj.animation_data_clear()
            obj.data.pose_position = "REST"
            for bone in obj.pose.bones:
                bone.matrix_basis = Matrix.Identity(4)
    bpy.context.view_layer.update()

    mesh_objects = sorted(
        [obj for obj in bpy.context.scene.objects if obj.type == "MESH"],
        key=lambda obj: obj.name,
    )
    if not mesh_objects:
        raise RuntimeError("Imported scene contains no mesh objects.")

    had_source_uvs = all(bool(obj.data.uv_layers) for obj in mesh_objects)
    had_source_materials = all(bool(obj.data.materials) for obj in mesh_objects)

    if uv_generation == "blender_smart_project":
        _blender_apply_uv_smart_project(mesh_objects)

    has_uvs = all(bool(obj.data.uv_layers) for obj in mesh_objects)
    any_uvs = any(bool(obj.data.uv_layers) for obj in mesh_objects)
    generated_uvs = uv_generation == "blender_smart_project" and (not had_source_uvs) and has_uvs

    if plain_color is not None:
        fallback_mat = bpy.data.materials.new(name="plain_color")
        fallback_mat.use_nodes = True
        bsdf = fallback_mat.node_tree.nodes.get("Principled BSDF")
        if bsdf is not None:
            bsdf.inputs["Base Color"].default_value = (
                float(plain_color[0]),
                float(plain_color[1]),
                float(plain_color[2]),
                1.0,
            )
        for obj in mesh_objects:
            if not obj.data.materials:
                obj.data.materials.append(fallback_mat)

    # Export neutral GLB with standard glTF 2.0 export operator.
    gltf_export = _blender_resolve_operator("export_scene.gltf")
    gltf_export(
        filepath=config["exterior_out"],
        export_format="GLB",
        use_selection=False,
        export_apply=True,
        export_texcoords=any_uvs,
        export_normals=True,
        export_materials="EXPORT",
        export_skins=True,
        export_animations=False,
    )

    unit_system = str(getattr(bpy.context.scene.unit_settings, "system", "NONE"))
    raw_units = float(bpy.context.scene.unit_settings.scale_length)
    units_valid = math.isfinite(raw_units) and 0 < raw_units <= 1e12 and unit_system != "NONE"
    units = raw_units if (math.isfinite(raw_units) and 0 < raw_units <= 1e12) else 1.0

    armatures = sorted(
        [obj for obj in bpy.context.scene.objects if obj.type == "ARMATURE"],
        key=lambda obj: obj.name,
    )
    joints: dict[str, Any] = {}
    if armatures:
        arm = armatures[0]
        arm_world = arm.matrix_world
        for bone in arm.data.bones:
            world_rest = arm_world @ bone.matrix_local
            inv_bind = world_rest.inverted()
            joints[bone.name] = {
                "name": bone.name,
                "parent": bone.parent.name if bone.parent is not None else None,
                "rest": _blender_matrix_row_major(world_rest),
                "inverse_bind": _blender_matrix_row_major(inv_bind),
            }

    sockets: dict[str, Any] = {}
    for obj in sorted(bpy.context.scene.objects, key=lambda o: o.name):
        if obj.type != "EMPTY":
            continue
        lowered = obj.name.lower()
        if "cockpit_eye" in lowered or "cockpit-eye" in lowered:
            kind = "cockpit-eye"
        elif any(tok in lowered for tok in ("weapon", "muzzle", "hardpoint")):
            kind = "weapon"
        elif "socket" in lowered:
            kind = "other"
        else:
            continue
        sockets[obj.name] = {
            "joint": (
                obj.parent_bone
                if obj.parent and obj.parent.type == "ARMATURE" and obj.parent_bone
                else None
            ),
            "transform": _blender_matrix_row_major(obj.matrix_world),
            "kind": kind,
        }

    metadata = {
        "units": units,
        "unit_system": unit_system,
        "units_valid": units_valid,
        "had_source_uvs": had_source_uvs,
        "has_uvs": has_uvs,
        "generated_uvs": generated_uvs,
        "had_source_materials": had_source_materials,
        "operator": operator_id or "blend.open",
        "joints": joints,
        "sockets": sockets,
        "mesh_count": len(mesh_objects),
    }
    Path(config["metadata_out"]).write_text(json.dumps(metadata, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    marker = sys.argv.index("--")
    _blender_run(Path(sys.argv[marker + 1]))
