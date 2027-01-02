#!/usr/bin/env python3

"""MW3 Authentic In-Game 3D Asset Extractor.

Extracts real 3D geometry (vertices & polygons) directly from MW3 GameZ
and MechLib archives, normalizing them for rendering in the 3D Web Studio.
"""

import json
import math
import os
import sys
import zipfile
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from editor.config import cache_directory, game_directory, tool_directory

ROOT = Path(__file__).resolve().parents[5]
OUTPUT_JSON = ROOT / "games/mw3/mod-tools/editor/web/static/assets/game_assets_3d.json"
TEMP_MECHLIB_ZIP = ROOT / "local/temp_mechlib.zip"


def __getattr__(name):
    """Keep legacy path imports available without reading settings during import."""
    if name == "C1_GAMEZ_DIR":
        return cache_directory() / "c1_gamez"
    if name == "MECHLIB_ZBD":
        return game_directory() / "zbd/mechlib.zbd"
    if name == "UNZBD_EXE":
        return tool_directory() / "unzbd.exe"
    raise AttributeError(name)


def make_transform_matrix(t, r, s):
    """Build a row-major affine matrix using radian Euler angles and column vectors.

    Scale applies per local axis, followed by X/Y/Z rotation and translation.
    Keeping this convention explicit prevents preview extraction from transposing
    or changing the handedness of the original scene's placement hierarchy.
    """
    cx, sx = math.cos(r["x"]), math.sin(r["x"])
    cy, sy = math.cos(r["y"]), math.sin(r["y"])
    cz, sz = math.cos(r["z"]), math.sin(r["z"])

    r00 = cz * cy
    r01 = cz * sy * sx - sz * cx
    r02 = cz * sy * cx + sz * sx
    r10 = sz * cy
    r11 = sz * sy * sx + cz * cx
    r12 = sz * sy * cx - cz * sx
    r20 = -sy
    r21 = cy * sx
    r22 = cy * cx

    r00 *= s["x"]
    r01 *= s["y"]
    r02 *= s["z"]
    r10 *= s["x"]
    r11 *= s["y"]
    r12 *= s["z"]
    r20 *= s["x"]
    r21 *= s["y"]
    r22 *= s["z"]

    return [
        [r00, r01, r02, t["x"]],
        [r10, r11, r12, t["y"]],
        [r20, r21, r22, t["z"]],
        [0.0, 0.0, 0.0, 1.0],
    ]


def mat_mul(a, b):
    """Compose parent/local 4x4 transforms; callers supply ordinary row lists."""
    res = [[0.0] * 4 for _ in range(4)]
    for i in range(4):
        for j in range(4):
            res[i][j] = sum(a[i][k] * b[k][j] for k in range(4))
    return res


def transform_pt(m, pt):
    """Transform a source position and round preview coordinates to three decimals."""
    x = m[0][0] * pt["x"] + m[0][1] * pt["y"] + m[0][2] * pt["z"] + m[0][3]
    y = m[1][0] * pt["x"] + m[1][1] * pt["y"] + m[1][2] * pt["z"] + m[1][3]
    z = m[2][0] * pt["x"] + m[2][1] * pt["y"] + m[2][2] * pt["z"] + m[2][3]
    return [round(x, 3), round(y, 3), round(z, 3)]


def extract_gamez_node(
    nodes, models, root_idx, ignore=None, *, split_ngons=False, as_placed=False
):
    """Flatten a chosen node subtree into a centred preview triangle mesh.

    Node/model indices belong to the selected extraction. Ignored visual names
    exclude destroyed/debris/shadow variants; this is a static preview extraction,
    not an exporter of gameplay hierarchy, collision or animation behavior.
    When `split_ngons` is true, polygons with more than four corners and triangle
    strips are triangulated via `polygon_triangles`; the default keeps legacy
    web-editor output unchanged.
    When `as_placed` is true, the mesh is relative to the point and heading the map builder
    gives a placed object: the node's own rotation is dropped and its height is kept. A
    factory's foundation then reaches below its point, as it does in the game.
    """
    if ignore is None:
        ignore = ["destr", "debris", "smoke", "shadow"]
    all_verts = []
    all_faces = []

    # Root offset removal so model is centered at (0,0,0)

    root_tr = nodes[root_idx].get("data", {}).get("Object3d", {}).get("transform", {})
    root_t = {"x": 0, "y": 0, "z": 0}
    if isinstance(root_tr, dict) and "RotateTranslateScale" in root_tr:
        root_t = root_tr["RotateTranslateScale"]["translate"]
    base_mat = [
        [1, 0, 0, -root_t["x"]],
        [0, 1, 0, -root_t["y"]],
        [0, 0, 1, -root_t["z"]],
        [0, 0, 0, 1],
    ]

    def walk(idx, parent_mat):
        n = nodes[idx]
        name = n.get("name", "").lower()
        if any(ign in name for ign in ignore):
            return
        tr = n.get("data", {}).get("Object3d", {}).get("transform", {})
        if isinstance(tr, dict) and "RotateTranslateScale" in tr:
            rts = tr["RotateTranslateScale"]
            rotate = rts["rotate"]
            if as_placed and idx == root_idx:
                rotate = {"x": 0.0, "y": 0.0, "z": 0.0}
            loc_mat = make_transform_matrix(rts["translate"], rotate, rts["scale"])
            cur_mat = mat_mul(parent_mat, loc_mat)
        else:
            cur_mat = parent_mat
        mi = n.get("model_index", -1)
        if mi >= 0 and mi < len(models):
            m = models[mi]
            v_offset = len(all_verts)
            for v in m.get("vertices", []):
                all_verts.append(transform_pt(cur_mat, v))
            for p in m.get("polygons", []):
                idx_list = p.get("vertex_indices", [])
                if split_ngons:
                    flags = p.get("flags") or {}
                    is_strip = flags.get("tri_strip", False)
                    for triangle in polygon_triangles(idx_list, is_strip):
                        all_faces.append([corner + v_offset for corner in triangle])
                elif len(idx_list) == 3:
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[1] + v_offset, idx_list[2] + v_offset]
                    )
                elif len(idx_list) == 4:
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[1] + v_offset, idx_list[2] + v_offset]
                    )
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[2] + v_offset, idx_list[3] + v_offset]
                    )
        for c in n.get("child_indices", []):
            walk(c, cur_mat)

    walk(root_idx, base_mat)

    # Normalize Y to ground level

    if all_verts and not as_placed:
        min_y = min(p[1] for p in all_verts)
        all_verts = [[p[0], round(p[1] - min_y, 3), p[2]] for p in all_verts]
    return {"vertices": all_verts, "faces": all_faces}


def extract_mech_data(data):
    """Flatten a static MechLib scene and lift its lowest point to preview ground.

    This produces geometry for the browser, not the original articulated rig or
    a native model adapter. The source node transforms are accumulated recursively.
    """
    nodes = data.get("nodes", [])
    models = data.get("models", [])
    ident = [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]
    all_verts = []
    all_faces = []

    def walk(idx, parent_mat):
        n = nodes[idx]
        name = n.get("name", "").lower()
        if any(ign in name for ign in ["destr", "debris", "smoke", "cockpit_int"]):
            return
        tr = n.get("data", {}).get("Object3d", {}).get("transform", {})
        if isinstance(tr, dict) and "RotateTranslateScale" in tr:
            rts = tr["RotateTranslateScale"]
            loc_mat = make_transform_matrix(rts["translate"], rts["rotate"], rts["scale"])
            cur_mat = mat_mul(parent_mat, loc_mat)
        else:
            cur_mat = parent_mat
        mi = n.get("model_index", -1)
        if mi >= 0 and mi < len(models):
            m = models[mi]
            v_offset = len(all_verts)
            for v in m.get("vertices", []):
                all_verts.append(transform_pt(cur_mat, v))
            for p in m.get("polygons", []):
                idx_list = p.get("vertex_indices", [])
                if len(idx_list) == 3:
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[1] + v_offset, idx_list[2] + v_offset]
                    )
                elif len(idx_list) == 4:
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[1] + v_offset, idx_list[2] + v_offset]
                    )
                    all_faces.append(
                        [idx_list[0] + v_offset, idx_list[2] + v_offset, idx_list[3] + v_offset]
                    )
        for c in n.get("child_indices", []):
            walk(c, cur_mat)

    walk(0, ident)

    # Normalize Y

    if all_verts:
        min_y = min(p[1] for p in all_verts)
        all_verts = [[p[0], round(p[1] - min_y, 3), p[2]] for p in all_verts]
    return {"vertices": all_verts, "faces": all_faces}


def polygon_triangles(corners, is_strip):
    """Split one GameZ polygon into triangles, as lists of its vertex indices.

    MW3 polygons can have any number of corners (C1 terrain has up to seven), so every
    polygon is split, not only triangles and quads. An ordinary polygon becomes a fan from
    its first corner, which assumes it is convex, as the game's own inside test does.

    A polygon flagged as a strip is split the way the game's ground query splits it: each
    triangle takes the next three corners, and every odd-numbered triangle swaps its last
    two so that all of them keep the same winding. Fewer than three corners give none.

    sub_0054C5F0: tests probe points against a model's polygons, splitting strips this way
    (likely; evidence: games/mw3/docs/functions/terrain.md#sub_0054c5f0).
    """
    triangles = []
    for k in range(2, len(corners)):
        if not is_strip:
            triangles.append([corners[0], corners[k - 1], corners[k]])
            continue
        triangle_is_odd = k % 2 == 1
        if triangle_is_odd:
            triangles.append([corners[k - 2], corners[k], corners[k - 1]])
        else:
            triangles.append([corners[k - 2], corners[k - 1], corners[k]])
    return triangles


def extract_welded_terrain(nodes, models):
    """Extract and weld authentic in-game terrain mesh from GameZ nodes."""
    all_verts = []
    all_faces = []
    vert_map = {}
    terrain_nodes = [n for n in nodes if n.get("flags", {}).get("terrain") and n.get("model_index", -1) >= 0]

    for n in terrain_nodes:
        mi = n["model_index"]
        m = models[mi]
        tr = n.get("data", {}).get("Object3d", {}).get("transform", {})
        t = {"x": 0, "y": 0, "z": 0}
        if isinstance(tr, dict) and "RotateTranslateScale" in tr:
            t = tr["RotateTranslateScale"]["translate"]

        local_to_global = []
        for v in m.get("vertices", []):
            gx = round(v["x"] + t["x"], 1)
            gy = round(v["y"] + t["y"], 1)
            gz = round(v["z"] + t["z"], 1)
            key = (gx, gy, gz)
            if key not in vert_map:
                vert_map[key] = len(all_verts)
                all_verts.append([gx, gy, gz])
            local_to_global.append(vert_map[key])

        for p in m.get("polygons", []):
            corners = p.get("vertex_indices", [])
            flags = p.get("flags") or {}
            is_strip = flags.get("tri_strip", False)
            for triangle in polygon_triangles(corners, is_strip):
                all_faces.append([local_to_global[corner] for corner in triangle])

    return {"vertices": all_verts, "faces": all_faces}


def main(*, game_root: Path | None = None, cache_dir: Path | None = None,
         output_json: Path | None = None, mech3ax_dir: Path | None = None):
    """Write ignored preview geometry from configured local archives/extractions."""
    game_root = Path(game_root) if game_root is not None else game_directory()
    cache_dir = Path(cache_dir) if cache_dir is not None else cache_directory()
    tool_folder = Path(mech3ax_dir) if mech3ax_dir is not None else tool_directory()
    unzbd_exe = tool_folder / "unzbd.exe"
    output_json = Path(output_json) if output_json is not None else OUTPUT_JSON
    mechlib_zbd = game_root / "zbd/mechlib.zbd"
    temp_mechlib_zip = TEMP_MECHLIB_ZIP
    print("Extracting authentic MW3 in-game 3D assets...")
    assets = {}

    # 1. Extract Buildings & Turrets from GameZ

    nodes_path = cache_dir / "c1_gamez/nodes.json"
    models_path = cache_dir / "c1_gamez/models.json"
    if nodes_path.is_file() and models_path.is_file():
        c1_nodes = json.loads(nodes_path.read_text(encoding="utf-8"))
        c1_models = json.loads(models_path.read_text(encoding="utf-8"))

        building_targets = {
            "turret_srm": 7936,
            "turret_laser": 7359,
            "bunker": 4790,
            "comm_center": 4865,
            "fuel_tank": 7537,
            "city_building": 5117,
            "bridge_span": 5715,
            "ramp": 4278,
            "dock": 4343,
            "defense_wall": 2720,
            "security_gate": 7525,
            "powerline_pole": 8303,
        }

        for k, root_idx in building_targets.items():
            mesh = extract_gamez_node(c1_nodes, c1_models, root_idx)
            assets[k] = mesh
            print(
                f"  [OK] Extracted {k}: {len(mesh['vertices'])} verts, {len(mesh['faces'])} faces"
            )
    # 2. Extract BattleMechs from MechLib

    if not temp_mechlib_zip.is_file() and mechlib_zbd.is_file():
        import subprocess

        if not unzbd_exe.is_file():
            raise FileNotFoundError(f"Missing unzbd.exe in {tool_folder}")
        temp_mechlib_zip.parent.mkdir(parents=True, exist_ok=True)
        result = subprocess.run(
            [str(unzbd_exe), "mw", "mechlib", str(mechlib_zbd), str(temp_mechlib_zip)],
            capture_output=True,
        )
        if result.returncode != 0:
            temp_mechlib_zip.unlink(missing_ok=True)
            raise RuntimeError(f"unzbd mechlib failed for {mechlib_zbd}: {result.stderr!r}")
    if temp_mechlib_zip.is_file():
        with zipfile.ZipFile(temp_mechlib_zip) as z:
            mech_targets = {
                "mech_madcat": "mech_madcat.flt.json",
                "mech_bushwacker": "mech_bushwacker.flt.json",
                "mech_thor": "mech_thor.flt.json",
                "mech_shadowcat": "mech_shadowcat.flt.json",
                "mech_vulture": "mech_vulture.flt.json",
                "mech_daishi": "mech_daishi.flt.json",
            }
            for k, arc_name in mech_targets.items():
                if arc_name in z.namelist():
                    data = json.loads(z.read(arc_name).decode("utf-8"))
                    mesh = extract_mech_data(data)
                    assets[k] = mesh
                    print(
                        f"  [OK] Extracted {k}: {len(mesh['vertices'])} verts, {len(mesh['faces'])} faces"
                    )
    output_json.parent.mkdir(parents=True, exist_ok=True)
    output_json.write_text(json.dumps(assets), encoding="utf-8")
    print(
        f"\nSaved {len(assets)} in-game 3D assets to {output_json} "
        f"({output_json.stat().st_size} bytes)"
    )

    # 3. Extract Authentic In-Game Terrains for All Operations
    print("\nExtracting authentic in-game terrain environments...")
    terrains_dir = ROOT / "games/mw3/mod-tools/editor/web/static/assets/terrains"
    terrains_dir.mkdir(parents=True, exist_ok=True)

    # C1 from local cache
    if nodes_path.is_file() and models_path.is_file():
        c1_terrain = extract_welded_terrain(c1_nodes, c1_models)
        out_c1 = terrains_dir / "c1.json"
        out_c1.write_text(json.dumps(c1_terrain), encoding="utf-8")
        print(f"  [OK] Saved C1 (Coastal Basin) terrain: {len(c1_terrain['vertices'])} verts, {len(c1_terrain['faces'])} faces -> {out_c1.stat().st_size // 1024} KB")

    # C2, C3, C4, T1 from zip or extract
    import subprocess
    for op in ["c2", "c3", "c4", "t1"]:
        zip_path = ROOT / f"local/temp_{op}.zip"
        zbd_path = game_root / f"zbd/{op}/gamez.zbd"
        if not zip_path.is_file() and zbd_path.is_file():
            if not unzbd_exe.is_file():
                raise FileNotFoundError(f"Missing unzbd.exe in {tool_folder}")
            zip_path.parent.mkdir(parents=True, exist_ok=True)
            result = subprocess.run(
                [str(unzbd_exe), "mw", "gamez", str(zbd_path), str(zip_path)],
                capture_output=True,
            )
            if result.returncode != 0:
                zip_path.unlink(missing_ok=True)
                raise RuntimeError(f"unzbd gamez failed for {zbd_path}: {result.stderr!r}")

        if zip_path.is_file():
            with zipfile.ZipFile(zip_path) as z:
                nd = json.loads(z.read("nodes.json").decode("utf-8"))
                md = json.loads(z.read("models.json").decode("utf-8"))
                op_terrain = extract_welded_terrain(nd, md)
                out_op = terrains_dir / f"{op}.json"
                out_op.write_text(json.dumps(op_terrain), encoding="utf-8")
                print(f"  [OK] Saved {op.upper()} terrain: {len(op_terrain['vertices'])} verts, {len(op_terrain['faces'])} faces -> {out_op.stat().st_size // 1024} KB")


if __name__ == "__main__":
    main()
