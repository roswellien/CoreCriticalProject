"""Export, import, build and update prepared mech skins without changing input packs.

All outputs are fresh directories, published only after validation succeeds.
Projects and PNGs are authoring inputs, never runtime payloads. Pack output uses
the existing schema 3 builder/checker; prepared format code lives in the converter
and the launcher's shared readers. Pillow is the converter's existing dependency.
"""

import argparse
import hashlib
import json
import re
import shutil
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

import pack_builder
import pack_checker
from mech_model_converter.core import write_textures
from mech_model_converter.data import Budget, fields, read_json, require
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/remaster-launcher"))
from normal_materials import pack_normals, pack_surface_bindings, uncached_pixel_hash
from surface_materials import mesh_uv_batches, texture_records


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def target_key(value):
    require(
        isinstance(value, str) and re.fullmatch(r"mech-model:[a-z0-9][a-z0-9_-]{0,31}", value),
        "target",
        "expected mech-model:<model name>",
    )
    return value


def skin_name(value):
    # A deliberately small display-safe authoring subset. Resolution retains the
    # exact authored name, including case and spaces; it never uses a row number.
    require(
        isinstance(value, str)
        and 1 <= len(value) <= 64
        and value.strip() == value
        and all(32 <= ord(c) <= 126 and c not in "/\\:" for c in value),
        "skin name",
        "use 1-64 printable ASCII characters without paths or surrounding spaces",
    )
    return value


def inside(root, relative):
    require(
        isinstance(relative, str) and pack_builder.check_pack.path_is_safe(relative),
        "path",
        "unsafe project/pack path",
    )
    path = root / relative
    require(root.resolve() in path.resolve().parents, "path", "escapes input folder")
    for component in (path, *path.parents):
        require(not pack_builder._is_link(component), "path", "symbolic link or junction refused")
        if component == root:
            break
    return path


def read_payload(path):
    require(not pack_builder._is_link(path), path, "symbolic link or junction refused")
    require(
        path.is_file() and path.stat().st_size <= 512 * 1024**2,
        path.name,
        "missing or oversized prepared file",
    )
    return path.read_bytes()


@contextmanager
def fresh_output(output, inputs=()):
    output = Path(output).absolute()
    require(
        not (output.exists() or pack_builder._is_link(output)),
        output,
        "output already exists; choose a fresh directory",
    )
    for source in inputs:
        if source is not None:
            pack_builder.check_output_location(source, output, allow_parent=False)
    missing_parents = []
    parent = output.parent
    while not parent.exists() and parent != parent.parent:
        missing_parents.append(parent)
        parent = parent.parent
    require(parent.exists(), output, "output root does not exist")
    created_parents = []
    try:
        for parent in reversed(missing_parents):
            parent.mkdir()
            created_parents.append(parent)
        with tempfile.TemporaryDirectory(prefix="skin-build-", dir=output.parent) as temporary:
            staging = Path(temporary) / "result"
            staging.mkdir()
            yield staging
            require(
                not (output.exists() or pack_builder._is_link(output)),
                output,
                "output appeared during build",
            )
            staging.rename(output)
    finally:
        # Only rmdir our own empty parents. Preserve existing folders and any
        # files another writer created while this command was running.
        for parent in reversed(created_parents):
            try:
                parent.rmdir()
            except OSError:
                break


@contextmanager
def input_pack(source, *, native_runtime=None, stock_root=None):
    with pack_checker.pack_folder_argument(str(source)) as folder:
        pack_checker._reject_unsafe_entries(folder)
        manifest = read_json(folder / "pack.json")
        require(
            isinstance(manifest, dict) and manifest.get("schema_version") == 3,
            "pack",
            "expected schema 3 manifest",
        )
        require(
            isinstance(manifest.get("visuals", []), list)
            and all(
                isinstance(v, dict) and isinstance(v.get("files"), dict)
                for v in manifest.get("visuals", [])
            ),
            "pack",
            "invalid visual bindings",
        )
        # Authoring folders can omit the builder-owned file table. Installed
        # packs and archives must match theirs before any texture is exported;
        # an archive without one is refused by the checker rather than skipped.
        source_is_archive = Path(source).is_file()
        if "files" in manifest or source_is_archive:
            problems = pack_builder.check_pack.check_pack(
                folder, native_runtime=native_runtime, stock_root=stock_root
            )
            require(not problems, "pack", "; ".join(p.line() for p in problems))
        else:
            # The full check cannot run without the files table (the schema requires
            # it), but the reserved development min_engine_version is still refused.
            problems = pack_builder.check_pack.reserved_engine_version_problems(manifest)
            require(not problems, "pack", "; ".join(p.line() for p in problems))
        yield folder


def model_provider(folder, target):
    manifest = read_json(folder / "pack.json")
    matches = [
        v
        for v in manifest.get("visuals", [])
        if v.get("kind") == "model" and v.get("target") == target
    ]
    require(
        sorted(v.get("lod", -1) for v in matches) == [0, 1],
        "target",
        "requires exactly one prepared model for each LOD",
    )
    return manifest, sorted(matches, key=lambda v: v["lod"])


def check_mesh_pins(folder, project):
    manifest, models = model_provider(folder, project["target"])
    require(manifest["id"] == project["provider"], "target", "wrong model provider")
    for model, config in zip(models, project["lods"]):
        mesh = read_payload(inside(folder, model["files"]["mesh"]))
        require(digest(mesh) == config["mesh_sha256"], "mesh", f"LOD {model['lod']} hash mismatch")


def export_template(
    source, target, output, *, prepared=None, skin=None, native_runtime=None, stock_root=None
):
    """Export a pack/library target, or explicit stock prepared mesh/texture pairs.

    Library lookup refuses multiple model providers rather than guessing pack
    order. --skin exports an existing named skin's textures with model UVs.
    """
    target_key(target)
    inputs = [source] if prepared is None else [Path(p).parent for pair in prepared for p in pair]
    if prepared is not None:
        require(
            source is None and skin is None and len(prepared) == 2,
            "source",
            "use pack/library or two explicit prepared LOD pairs",
        )
        for pair in prepared:
            for path in pair:
                require(
                    not pack_builder._is_link(Path(path).parent),
                    path,
                    "symbolic link or junction refused",
                )
        pairs = [
            (read_payload(Path(mesh)), read_payload(Path(texture)), "BWNRM2")
            for mesh, texture in prepared
        ]
        provider = None
    else:
        require(source is not None, "source", "pack/library or prepared LODs required")
        source = Path(source)
        require(not pack_builder._is_link(source), "source", "symbolic link or junction refused")
        if source.is_dir() and not (source / "pack.json").is_file():
            pack_checker._reject_unsafe_entries(source)
            candidates = []
            for child in sorted(source.iterdir()):
                if child.is_dir() and (child / "pack.json").is_file():
                    manifest = read_json(child / "pack.json")
                    if not isinstance(manifest, dict):
                        continue
                    visuals = manifest.get("visuals", [])
                    if not isinstance(visuals, list):
                        continue
                    if any(
                        isinstance(v, dict)
                        and v.get("kind") == "model"
                        and v.get("target") == target
                        for v in visuals
                    ):
                        candidates.append(child)
            require(len(candidates) == 1, "target", "library must have one matching model provider")
            source = candidates[0]
        with input_pack(source, native_runtime=native_runtime, stock_root=stock_root) as folder:
            manifest, models = model_provider(folder, target)
            provider = manifest["id"]
            pairs = []
            for lod, model in enumerate(models):
                visual = model
                if skin is not None:
                    matches = [
                        v
                        for v in manifest.get("visuals", [])
                        if v.get("kind") == "skin"
                        and v.get("target") == target
                        and v.get("name") == skin
                        and v.get("lod", lod) == lod
                    ]
                    require(len(matches) == 1, "skin", f"missing or ambiguous LOD {lod}")
                    visual = matches[0]
                normal_path = model["files"].get("normals")
                normal_format = "BWNRM2"
                if normal_path:
                    magic = read_payload(inside(folder, normal_path))[:8]
                    require(
                        magic in (b"BWNRM1\0\0", b"BWNRM2\0\0", b"BWSNR2\0\0"),
                        "normals",
                        "unsupported model normal format",
                    )
                    normal_format = "BWSNR2" if magic == b"BWSNR2\0\0" else "BWNRM2"
                pairs.append(
                    (
                        read_payload(inside(folder, model["files"]["mesh"])),
                        read_payload(inside(folder, visual["files"]["textures"])),
                        normal_format,
                    )
                )
    from PIL import Image, ImageDraw

    project = {"version": 1, "target": target, "provider": provider, "lods": []}
    with fresh_output(output, inputs) as staging:
        for lod, (mesh, textures, normal_format) in enumerate(pairs):
            uv_batches = mesh_uv_batches(mesh)
            indices, records = texture_records(textures)
            require(len(uv_batches) == len(indices), "model", "mesh/texture batch count mismatch")
            budget = Budget()
            config = {
                "lod": lod,
                "mesh_sha256": digest(mesh),
                "textures_sha256": digest(textures),
                "source": f"source-lod{lod}.bwtex",
                "normal_format": normal_format,
                "slots": [],
            }
            (staging / config["source"]).write_bytes(textures)
            for index, record in enumerate(records):
                width, height = record["size"]
                budget.image(width * height, "template")
                # BWTEX1 stores bottom-up RGB565. Bit replication makes the
                # PNG human-editable and re-quantizes to the same 565 bits.
                image = Image.frombytes("RGB", (width, height), record["pixels"], "raw", "BGR;16")
                image = image.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
                filename = f"lod{lod}-{index:02d}.png"
                image.save(staging / filename)
                overlay_name = f"lod{lod}-{index:02d}-uv.png"
                overlay = Image.new("RGBA", (width, height))
                draw = ImageDraw.Draw(overlay)
                for batch_index, coordinates in enumerate(uv_batches):
                    if indices[batch_index] != index:
                        continue
                    for offset in range(0, len(coordinates), 3):
                        # Clip out-of-tile UVs to the image. The overlay shows
                        # the primary tile; paint still follows native wrapping.
                        triangle = [
                            (
                                max(-width, min(width * 2, u * (width - 1))),
                                max(-height, min(height * 2, (1 - v) * (height - 1))),
                            )
                            for u, v in coordinates[offset : offset + 3]
                        ]
                        draw.line(triangle + triangle[:1], fill=(255, 255, 255, 220), width=1)
                overlay.save(staging / overlay_name)
                config["slots"].append(
                    {
                        "material": record["name"],
                        "size": [width, height],
                        "png": filename,
                        "uv": overlay_name,
                        "png_sha256": digest((staging / filename).read_bytes()),
                    }
                )
            project["lods"].append(config)
        write_json(staging / "skin-project.json", project)
    return project


def load_project(path, target):
    target_key(target)
    path = Path(path)
    project = read_json(path)
    fields(project, ["version", "target", "provider", "lods"], [], "skin project")
    require(
        type(project["version"]) is int and project["version"] == 1,
        "project",
        "unsupported version",
    )
    require(project["target"] == target, "target", "does not match skin project")
    provider = project["provider"]
    require(
        provider is None
        or isinstance(provider, str)
        and re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,39}", provider),
        "provider",
        "invalid pack id",
    )
    require(
        isinstance(project["lods"], list) and len(project["lods"]) == 2,
        "project",
        "two LODs required",
    )
    payloads = []
    seen_paths = set()
    for lod, config in enumerate(project["lods"]):
        fields(
            config,
            ["lod", "mesh_sha256", "textures_sha256", "source", "normal_format", "slots"],
            [],
            f"LOD {lod}",
        )
        require(type(config["lod"]) is int and config["lod"] == lod, "project", "invalid LOD")
        require(config["normal_format"] in ("BWNRM2", "BWSNR2"), "normals", "unsupported format")
        raw = read_payload(inside(path.parent, config["source"]))
        require(digest(raw) == config["textures_sha256"], "source", "texture hash mismatch")
        indices, records = texture_records(raw)
        require(
            isinstance(config["slots"], list) and len(config["slots"]) == len(records),
            "slots",
            "every material slot must be filled",
        )
        for slot, record in zip(config["slots"], records):
            fields(slot, ["material", "size", "png", "uv", "png_sha256"], [], "slot")
            require(
                slot["material"] == record["name"] and slot["size"] == list(record["size"]),
                "slot",
                "material name or size differs from pinned source",
            )
            inside(path.parent, slot["png"])
            require(slot["png"].lower() not in seen_paths, "slot", "duplicate PNG path")
            seen_paths.add(slot["png"].lower())
        payloads.append((indices, records))
    return project, payloads


def read_paint(path, size, budget, *, normal_map=False):
    from PIL import Image

    require(path.is_file(), path.name, "missing material slot image")
    require(path.stat().st_size <= 128 * 1024**2, path.name, "oversized PNG")
    with Image.open(path) as image:
        require(image.format == "PNG", path.name, "expected PNG")
        require(image.size == tuple(size), path.name, f"wrong size; expected {size}")
        require(image.mode in ("RGB", "RGBA"), path.name, "colour mode must be RGB or RGBA")
        budget.image(image.width * image.height, path.name)
        require(
            normal_map or image.convert("RGBA").getchannel("A").getextrema() == (255, 255),
            path.name,
            "alpha must be fully opaque",
        )
        # Existing normal writers preserve linear RGBA, including normal alpha.
        return image.convert("RGBA" if normal_map else "RGB")


def import_skin(project_path, target, output):
    """Validate painted slots and encode both LODs, without modifying the project.

    A missing/unchanged LOD 1 slot follows changed LOD 0 by material name. Albedo
    uses Pillow LANCZOS on sRGB channel values at the original LOD 1 dimensions;
    an explicitly repainted LOD 1 always wins. Normal channels are linear data
    and use nearest-neighbour so resampling never changes vector lengths.
    """
    from PIL import Image

    project_path = Path(project_path)
    project, payloads = load_project(project_path, target)
    report = {"target": target, "generated": [], "warnings": [], "files": {}}
    close_images, close_changed, close_normals = {}, {}, {}
    with fresh_output(output, [project_path.parent]) as staging:
        for lod, (config, (indices, records)) in enumerate(zip(project["lods"], payloads)):
            budget = Budget()
            normal_budget = Budget()
            assignments, normal_images = {}, {}
            work = staging / f"images{lod}"
            work.mkdir()
            for slot_index, slot in enumerate(config["slots"]):
                material = slot["material"]
                path = inside(project_path.parent, slot["png"])
                unchanged = path.is_file() and pack_builder._file_sha256(path) == slot["png_sha256"]
                generate = lod == 1 and (
                    not path.exists() or unchanged and close_changed.get(material)
                )
                if generate:
                    require(
                        material in close_images,
                        material,
                        "missing LOD 1 slot has no matching LOD 0 material",
                    )
                    budget.image(slot["size"][0] * slot["size"][1], material)
                    image = close_images[material].resize(
                        tuple(slot["size"]), Image.Resampling.LANCZOS
                    )
                    report["generated"].append(slot["png"])
                else:
                    image = read_paint(path, slot["size"], budget)
                destination = work / f"{slot_index:02d}.png"
                image.save(destination)
                assignments[material] = {"image": destination.name}
                normal_path = inside(
                    project_path.parent, Path(slot["png"]).with_suffix(".normal.png").as_posix()
                )
                normal = None
                if normal_path.exists():
                    normal = read_paint(normal_path, slot["size"], normal_budget, normal_map=True)
                elif lod == 1 and material in close_normals:
                    normal_budget.image(slot["size"][0] * slot["size"][1], material)
                    normal = close_normals[material].resize(
                        tuple(slot["size"]), Image.Resampling.NEAREST
                    )
                normal_images[material] = (
                    (
                        normal.size[0],
                        normal.size[1],
                        normal.convert("RGBA").transpose(Image.Transpose.FLIP_TOP_BOTTOM).tobytes(),
                    )
                    if normal
                    else None
                )
                if lod == 0:
                    close_images[material], close_changed[material] = image, not unchanged
                    if normal:
                        close_normals[material] = normal
            names = [r["name"] for r in records]
            raw = write_textures(
                assignments, names, work, indices, originals=[r["record"] for r in records]
            )
            filename = f"lod{lod}.bwtex"
            (staging / filename).write_bytes(raw)
            report["files"][filename] = digest(raw)
            if any(normal_images.values()):
                if config["normal_format"] == "BWSNR2":
                    _, painted_records = texture_records(raw)
                    entries = []
                    by_key = {}
                    for record in painted_records:
                        key = (*record["size"], 1, uncached_pixel_hash(record["pixels"]))
                        normal = normal_images[record["name"]]
                        require(
                            key not in by_key or by_key[key] == normal,
                            "normals",
                            "identical albedos have conflicting surface normals",
                        )
                        by_key[key] = normal
                    entries = list(by_key.items())
                    normal_raw = pack_surface_bindings(entries, cache_hashes=False)
                else:
                    normal_raw = pack_normals(
                        [names[i] for i in indices], normal_images, cache_hashes=False
                    )
                normal_name = f"lod{lod}.normals"
                (staging / normal_name).write_bytes(normal_raw)
                report["files"][normal_name] = digest(normal_raw)
            shutil.rmtree(work)
        if any(name.endswith(".normals") for name in report["files"]):
            report["warnings"].append(
                "Per-skin normals need issue 809 runtime support; not proven by this build."
            )
        write_json(staging / "import-report.json", report)
    return report


def list_skins(pack, *, native_runtime=None, stock_root=None):
    with input_pack(pack, native_runtime=native_runtime, stock_root=stock_root) as folder:
        manifest = read_json(folder / "pack.json")
        result = {}
        for visual in manifest.get("visuals", []):
            if visual.get("kind") == "skin":
                key = (visual["target"], visual["name"])
                result.setdefault(key, set()).update([visual["lod"]] if "lod" in visual else [0, 1])
        return [{"target": t, "name": n, "lods": sorted(lods)} for (t, n), lods in result.items()]


def skin_bindings(imported, target, name, prefix, binding, lods):
    require(
        binding in ("per-lod", "both")
        and lods
        and len(set(lods)) == len(lods)
        and all(type(lod) is int and lod in (0, 1) for lod in lods),
        "binding",
        "invalid LOD selection",
    )
    if binding == "both":
        require(tuple(lods) == (0, 1), "binding", "both binding requires both LODs")
        require(
            (imported / "lod0.bwtex").read_bytes() == (imported / "lod1.bwtex").read_bytes(),
            "binding",
            "both-LOD binding requires byte-identical LOD textures; use per-lod",
        )
        for lod in (0, 1):
            path = imported / f"lod{lod}.normals"
            if path.exists():
                other = imported / f"lod{1 - lod}.normals"
                require(
                    other.exists() and path.read_bytes() == other.read_bytes(),
                    "binding",
                    "both-LOD binding requires identical normals",
                )
    result = []
    for lod in (0,) if binding == "both" else lods:
        files = {"textures": f"{prefix}/lod{lod}.bwtex"}
        if (imported / f"lod{lod}.normals").is_file():
            files["normals"] = f"{prefix}/lod{lod}.normals"
        visual = {"kind": "skin", "target": target, "name": name, "files": files}
        if binding != "both":
            visual["lod"] = lod
        result.append(visual)
    return result


def finish_pack(source, staging, report, *, native_runtime=None, stock_root=None):
    archive = pack_builder.build_pack(
        source, staging / "packs", native_runtime=native_runtime, stock_root=stock_root
    )
    # input_pack runs the same contract checker on the archived bytes. Passing
    # these options to check_pack_folder would also request a content report.
    with input_pack(archive, native_runtime=native_runtime, stock_root=stock_root) as folder:
        # Retained own-pack sources may have carried a file table. Publish the
        # builder's refreshed manifest so another edit/export can verify them.
        shutil.copyfile(folder / "pack.json", source / "pack.json")
    report["archive"] = str(archive.relative_to(staging))
    report["source"] = "source"
    report["archive_sha256"] = digest(archive.read_bytes())
    write_json(staging / "build-report.json", report)


def build_skin(
    project_path,
    target,
    name,
    output,
    *,
    pack_id=None,
    version=None,
    pack_source=None,
    binding="per-lod",
    lods=(0, 1),
    native_runtime=None,
    stock_root=None,
):
    skin_name(name)
    project, _ = load_project(project_path, target)
    with fresh_output(output, [Path(project_path).parent, pack_source]) as staging:
        imported = staging / "imported"
        imported_report = import_skin(project_path, target, imported)
        source = staging / "source"
        if pack_source is not None:
            with input_pack(
                pack_source, native_runtime=native_runtime, stock_root=stock_root
            ) as folder:
                manifest = read_json(folder / "pack.json")
                require(
                    manifest["id"] == project["provider"],
                    "target",
                    "own-pack source is not the project's model provider",
                )
                check_mesh_pins(folder, project)
                shutil.copytree(folder, source)
            require(
                not any(
                    v.get("kind") == "skin" and v.get("target") == target and v.get("name") == name
                    for v in manifest.get("visuals", [])
                ),
                "skin name",
                "duplicate skin; use update",
            )
            version = bumped_version(manifest["version"], version)
            manifest["version"] = version
        else:
            require(pack_id is not None, "pack id", "separate skin pack requires --pack-id")
            version = version or "1.0.0"
            source.mkdir()
            manifest = {
                "schema_version": 3,
                "game_id": "mw3",
                "id": pack_id,
                "name": name,
                "version": version,
                "author": "Skin author",
                "description": f"Skin for {target}",
                "visuals": [],
            }
            if project["provider"]:
                require(
                    pack_id != project["provider"],
                    "pack id",
                    "skin-only pack must have a distinct id",
                )
                manifest["dependencies"] = [{"id": project["provider"]}]
        prefix = "skins/" + digest((target + "\0" + name).encode())[:16]
        visuals = skin_bindings(imported, target, name, prefix, binding, lods)
        for visual in visuals:
            for relative in visual["files"].values():
                destination = inside(source, relative)
                require(not destination.exists(), "payload", "skin path already exists")
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(imported / destination.name, destination)
        manifest.setdefault("visuals", []).extend(visuals)
        manifest.pop("provides", None)
        write_json(source / "pack.json", manifest)
        report = {
            "target": target,
            "name": name,
            "version": version,
            "warnings": imported_report["warnings"],
        }
        if len(lods) == 1:
            report["warnings"].append(
                "visual-skin-lod-fallback: one LOD supplied; runtime uses it for the other LOD."
            )
        finish_pack(source, staging, report, native_runtime=native_runtime, stock_root=stock_root)
    return {
        **report,
        "archive": str(Path(output) / report["archive"]),
        "source": str(Path(output) / "source"),
    }


def bumped_version(old, requested):
    require(
        isinstance(old, str) and re.fullmatch(r"\d+\.\d+\.\d+", old),
        "version",
        "update requires a numeric major.minor.patch version",
    )
    parts = tuple(map(int, old.split(".")))
    new = requested or f"{parts[0]}.{parts[1]}.{parts[2] + 1}"
    require(
        isinstance(new, str)
        and re.fullmatch(r"\d+\.\d+\.\d+", new)
        and tuple(map(int, new.split("."))) > parts,
        "version",
        "must increase major.minor.patch",
    )
    return new


def update_skin(
    pack,
    project_path,
    target,
    name,
    output,
    *,
    version=None,
    pack_source=None,
    native_runtime=None,
    stock_root=None,
):
    skin_name(name)
    project, _ = load_project(project_path, target)
    inputs = [pack, Path(project_path).parent, pack_source]
    with (
        fresh_output(output, inputs) as staging,
        input_pack(pack, native_runtime=native_runtime, stock_root=stock_root) as folder,
    ):
        manifest = read_json(folder / "pack.json")
        if project["provider"] == manifest["id"]:
            check_mesh_pins(folder, project)
        elif project["provider"] is not None:
            require(pack_source is not None, "mesh", "update requires --pack-source model provider")
            with input_pack(
                pack_source, native_runtime=native_runtime, stock_root=stock_root
            ) as provider:
                check_mesh_pins(provider, project)
        problems = pack_builder.check_pack.check_pack(
            folder, native_runtime=native_runtime, stock_root=stock_root
        )
        require(not problems, "pack", "; ".join(p.line() for p in problems))
        selected = [
            v
            for v in manifest.get("visuals", [])
            if v.get("kind") == "skin" and v.get("target") == target and v.get("name") == name
        ]
        require(selected, "skin target/name", "no matching skin in pack")
        require(
            project["provider"] == manifest["id"]
            or project["provider"] in [d["id"] for d in manifest.get("dependencies", [])]
            or project["provider"] is None,
            "target",
            "skin pack does not depend on model provider",
        )
        new_version = bumped_version(manifest["version"], version)
        source = staging / "source"
        shutil.copytree(folder, source)
        imported = staging / "imported"
        imported_report = import_skin(project_path, target, imported)
        # Keep bindings and their paths unchanged. Refuse shared payload paths:
        # updating one skin must not silently alter another skin/model.
        selected_paths = {path for v in selected for path in v["files"].values()}
        other_paths = {
            path for v in manifest["visuals"] if v not in selected for path in v["files"].values()
        }
        require(not selected_paths & other_paths, "skin", "payload shared by another binding")
        if any("lod" not in v for v in selected):
            skin_bindings(imported, target, name, "unused", "both", (0, 1))
        replacements = {}
        for visual in selected:
            lod = visual.get("lod", 0)
            for role, relative in visual["files"].items():
                replacement = imported / f"lod{lod}.{'bwtex' if role == 'textures' else 'normals'}"
                # No painted normals means preserve the skin's existing maps.
                if role == "normals" and not replacement.exists():
                    previous_normal = inside(source, relative)
                    if read_payload(previous_normal)[:8] == b"BWSNR2\0\0":
                        previous_texture = inside(source, visual["files"]["textures"])
                        require(
                            previous_texture.read_bytes()
                            == (imported / f"lod{lod}.bwtex").read_bytes(),
                            "normals",
                            "repainted surface-keyed normals require normal PNGs on update",
                        )
                    continue
                raw = replacement.read_bytes()
                require(
                    relative not in replacements or replacements[relative] == raw,
                    "skin",
                    "shared LOD payload needs different images",
                )
                replacements[relative] = raw
            normal = imported / f"lod{lod}.normals"
            require(
                not normal.exists() or "normals" in visual["files"],
                "normals",
                "update cannot add a new normal binding; build a skin with normals first",
            )
        changes = []
        for relative, raw in sorted(replacements.items()):
            path = inside(source, relative)
            changes.append(
                {
                    "file": relative,
                    "before": digest(path.read_bytes()),
                    "after": digest(raw),
                    "before_bytes": path.stat().st_size,
                    "after_bytes": len(raw),
                }
            )
            path.write_bytes(raw)
        previous_version = manifest["version"]
        manifest["version"] = new_version
        write_json(source / "pack.json", manifest)
        report = {
            "target": target,
            "name": name,
            "previous_version": previous_version,
            "version": new_version,
            "changes": changes,
            "warnings": imported_report["warnings"],
        }
        finish_pack(source, staging, report, native_runtime=native_runtime, stock_root=stock_root)
    return {
        **report,
        "archive": str(Path(output) / report["archive"]),
        "source": str(Path(output) / "source"),
    }


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("export-template")
    export.add_argument("source", nargs="?", type=Path)
    export.add_argument("--skin")
    for lod in (0, 1):
        export.add_argument(f"--mesh{lod}", type=Path)
        export.add_argument(f"--textures{lod}", type=Path)
    imported = commands.add_parser("import")
    build = commands.add_parser("build")
    update = commands.add_parser("update")
    listing = commands.add_parser("list")
    listing.add_argument("pack", type=Path)
    for command in (export, listing, build, update):
        command.add_argument(
            "--native-runtime", type=Path, help="native executable for stock-share verification"
        )
        command.add_argument(
            "--stock-root",
            type=Path,
            help="read-only stock game folder for stock-share verification",
        )
    for command in (export, imported, build, update):
        command.add_argument("--target", required=True)
        command.add_argument("--output", required=True, type=Path)
    for command in (imported, build, update):
        command.add_argument("project", type=Path)
    for command in (build, update):
        command.add_argument("--name", required=True)
        command.add_argument("--version", default=None)
    build.add_argument("--pack-id")
    build.add_argument("--pack-source", type=Path)
    build.add_argument("--binding", choices=("per-lod", "both"), default="per-lod")
    build.add_argument("--lod", choices=("0", "1", "all"), default="all")
    update.add_argument("--pack", type=Path, required=True)
    update.add_argument("--pack-source", type=Path)
    args = parser.parse_args(arguments)
    try:
        if args.command == "list":
            report = list_skins(
                args.pack, native_runtime=args.native_runtime, stock_root=args.stock_root
            )
        elif args.command == "export-template":
            pairs = [(args.mesh0, args.textures0), (args.mesh1, args.textures1)]
            any_prepared = any(value is not None for pair in pairs for value in pair)
            require(
                not any_prepared or all(value is not None for pair in pairs for value in pair),
                "source",
                "all four prepared mesh/texture paths required",
            )
            report = export_template(
                args.source,
                args.target,
                args.output,
                prepared=pairs if any_prepared else None,
                skin=args.skin,
                native_runtime=args.native_runtime,
                stock_root=args.stock_root,
            )
        elif args.command == "import":
            report = import_skin(args.project, args.target, args.output)
        elif args.command == "build":
            report = build_skin(
                args.project,
                args.target,
                args.name,
                args.output,
                pack_id=args.pack_id,
                version=args.version,
                pack_source=args.pack_source,
                binding=args.binding,
                lods=(0, 1) if args.lod == "all" else (int(args.lod),),
                native_runtime=args.native_runtime,
                stock_root=args.stock_root,
            )
        else:
            report = update_skin(
                args.pack,
                args.project,
                args.target,
                args.name,
                args.output,
                version=args.version,
                pack_source=args.pack_source,
                native_runtime=args.native_runtime,
                stock_root=args.stock_root,
            )
    except (
        OSError,
        ValueError,
        KeyError,
        TypeError,
        RecursionError,
        Image.DecompressionBombError,
        pack_builder.PackBuildError,
        pack_builder.OutputExistsError,
        pack_builder.UnsafeSourceError,
        pack_checker.InputError,
        pack_checker.UnsafeArchiveError,
        pack_checker.UnsafePackError,
    ) as error:
        print(f"skin-builder: {error}", file=sys.stderr)
        return 1
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
