"""Authored unit tests and opt-in stock checks for GameZ object and terrain edits."""

from __future__ import annotations

import copy
import json
import math
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import map_cache, map_pack, map_scenery
from editor.core import map_scenery
from editor.core.map_pack import MapAsset, MapPackBuilder, MapPackProject, bake_terrain_heights
from editor.core.map_scenery import OBJECT_SLOTS, SceneryError, apply_terrain_edits, place_objects


def make_world_node(
    *,
    left: float = -200.0,
    top: float = -100.0,
    right: float = 100.0,
    bottom: float = 100.0,
    rows: int = 2,
    columns: int = 3,
    default_min_y: float = 0.0,
    default_max_y: float = 10.0,
) -> dict:
    """Build a synthetic GameZ World node with descending-z partition rows."""
    cell_width = (right - left) / columns
    cell_depth = (bottom - top) / rows
    partitions = []
    for row in range(rows):
        row_cells = []
        high_z = bottom - row * cell_depth
        low_z = high_z - cell_depth
        for col in range(columns):
            low_x = left + col * cell_width
            high_x = low_x + cell_width
            row_cells.append(
                {
                    "x": low_x,
                    "z": high_z,
                    "min": {"x": low_x, "y": default_min_y, "z": low_z},
                    "max": {"x": high_x, "y": default_max_y, "z": high_z},
                    "node_indices": [],
                    "values": [],
                    "nodes_ptr": 0,
                }
            )
        partitions.append(row_cells)
    return {
        "name": "World",
        "flags": {"active": True},
        "model_index": -1,
        "parent_indices": [],
        "child_indices": [],
        "data": {
            "World": {
                "area": {"left": left, "top": top, "right": right, "bottom": bottom},
                "partitions": partitions,
            }
        },
    }


def make_object_node(
    name: str,
    *,
    cell_x: int = 0,
    cell_z: int = 0,
    tx: float = -150.0,
    ty: float = 0.0,
    tz: float = 50.0,
    scale: tuple[float, float, float] = (1.0, 1.0, 1.0),
    node_bbox: tuple[tuple[float, float, float], tuple[float, float, float]] = (
        (-5.0, 0.0, -5.0),
        (5.0, 12.0, 5.0),
    ),
    child_bbox: tuple[tuple[float, float, float], tuple[float, float, float]] = (
        (0.0, 0.0, 0.0),
        (0.0, 0.0, 0.0),
    ),
    transform: object = None,
    parent_indices: list[int] | None = None,
) -> dict:
    if transform is None:
        transform = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                "translate": {"x": tx, "y": ty, "z": tz},
                "scale": {"x": scale[0], "y": scale[1], "z": scale[2]},
                "original": None,
                "custom_flag": 42,
            }
        }
    return {
        "name": name,
        "flags": {"active": False, "terrain": True, "altitude_surface": True},
        "model_index": -1,
        "area_partition": {"x": cell_x, "z": cell_z},
        "parent_indices": [0] if parent_indices is None else parent_indices,
        "child_indices": [],
        "active_bbox": "Node",
        "node_bbox": {
            "a": {"x": node_bbox[0][0], "y": node_bbox[0][1], "z": node_bbox[0][2]},
            "b": {"x": node_bbox[1][0], "y": node_bbox[1][1], "z": node_bbox[1][2]},
        },
        "model_bbox": {
            "a": {"x": 0.0, "y": 0.0, "z": 0.0},
            "b": {"x": 0.0, "y": 0.0, "z": 0.0},
        },
        "child_bbox": {
            "a": {"x": child_bbox[0][0], "y": child_bbox[0][1], "z": child_bbox[0][2]},
            "b": {"x": child_bbox[1][0], "y": child_bbox[1][1], "z": child_bbox[1][2]},
        },
        "data": {
            "Object3d": {
                "opacity": None,
                "color": None,
                "unk": 0.0,
                "transform": transform,
                "signs": 4108,
            }
        },
    }


def make_terrain_model(vertices: list[tuple[float, float, float]]) -> dict:
    min_x = min(v[0] for v in vertices)
    max_x = max(v[0] for v in vertices)
    min_y = min(v[1] for v in vertices)
    max_y = max(v[1] for v in vertices)
    min_z = min(v[2] for v in vertices)
    max_z = max(v[2] for v in vertices)
    half_diag = 0.5 * math.sqrt(
        (max_x - min_x) ** 2 + (max_y - min_y) ** 2 + (max_z - min_z) ** 2
    )
    return {
        "vertices": [{"x": vx, "y": vy, "z": vz} for vx, vy, vz in vertices],
        "normals": [],
        "polygons": [],
        "bbox_mid": {
            "x": 0.5 * (min_x + max_x),
            "y": 0.5 * (min_y + max_y),
            "z": 0.5 * (min_z + max_z),
        },
        "bbox_diag": half_diag + 0.25,
    }


def make_terrain_node(
    name: str,
    model_index: int,
    model: dict,
    *,
    cell_x: int = 0,
    cell_z: int = 0,
    transform: object = "Initial",
    is_terrain: bool = True,
) -> dict:
    vertices = model["vertices"]
    min_x = min(v["x"] for v in vertices)
    max_x = max(v["x"] for v in vertices)
    min_y = min(v["y"] for v in vertices)
    max_y = max(v["y"] for v in vertices)
    min_z = min(v["z"] for v in vertices)
    max_z = max(v["z"] for v in vertices)
    box = {
        "a": {"x": min_x, "y": min_y, "z": min_z},
        "b": {"x": max_x, "y": max_y, "z": max_z},
    }
    return {
        "name": name,
        "flags": {"active": True, "terrain": is_terrain, "altitude_surface": is_terrain},
        "model_index": model_index,
        "area_partition": {"x": cell_x, "z": cell_z},
        "parent_indices": [0],
        "child_indices": [],
        "active_bbox": "Model",
        "node_bbox": copy.deepcopy(box),
        "model_bbox": copy.deepcopy(box),
        "child_bbox": {
            "a": {"x": 0.0, "y": 0.0, "z": 0.0},
            "b": {"x": 0.0, "y": 0.0, "z": 0.0},
        },
        "data": {"Object3d": {"transform": transform}},
    }


class ObjectPlacementTests(unittest.TestCase):
    def setUp(self) -> None:
        self.world = make_world_node(
            left=-200.0, top=-100.0, right=100.0, bottom=100.0, rows=2, columns=3
        )
        self.nodes = [
            self.world,
            make_object_node(
                "rbunk01",
                cell_x=0,
                cell_z=0,
                scale=(1.0, 2.0, 1.0),
                node_bbox=((-5.0, -1.0, -5.0), (5.0, 10.0, 5.0)),
                child_bbox=((-2.0, 0.0, -2.0), (2.0, 15.0, 2.0)),
            ),
            make_object_node("rbunk02", cell_x=0, cell_z=0),
            make_object_node("comcntr", cell_x=1, cell_z=0),
        ]
        self.world["data"]["World"]["partitions"][0][0]["node_indices"] = [1, 2]
        self.world["data"]["World"]["partitions"][0][1]["node_indices"] = [3]
        self.slots = {
            "c1": {
                "bunker": ((1, "rbunk01"), (2, "rbunk02")),
                "comm_center": ((3, "comcntr"),),
            }
        }

    def test_c1_slot_table_has_verified_counts_and_unique_indices(self) -> None:
        c1_slots = OBJECT_SLOTS["c1"]
        expected_counts = {
            "turret_srm": 8,
            "bunker": 3,
            "repair_station": 4,
            "city_building": 9,
            "factory": 1,
        }
        self.assertEqual({key: len(value) for key, value in c1_slots.items()}, expected_counts)
        all_indices = [idx for slots in c1_slots.values() for idx, _ in slots]
        self.assertEqual(len(all_indices), len(set(all_indices)))

    def test_objects_whose_body_is_another_node_are_refused(self) -> None:
        for asset_type in ("comm_center", "turret_tripod"):
            with self.subTest(asset_type=asset_type):
                with self.assertRaisesRegex(SceneryError, f"unsupported object type '{asset_type}'"):
                    place_objects(
                        self.nodes, [MapAsset("a1", asset_type, "Half", 50.0, 0.0, 50.0)], "c1"
                    )

    def test_place_objects_moves_repartitions_widens_bounds_and_skips_triggers(self) -> None:
        dest_cell = self.world["data"]["World"]["partitions"][1][2]
        dest_cell["bounding_sphere"] = {
            "center": {"x": 50.0, "y": 5.0, "z": -50.0},
            "radius": 10.0,
        }
        old_cell = self.world["data"]["World"]["partitions"][0][0]
        old_cell_y = (old_cell["min"]["y"], old_cell["max"]["y"])

        assets = [
            MapAsset("trig1", "trig_evac", "Evac", 9999.0, 0.0, 9999.0),
            MapAsset("b1", "bunker", "North Bunker", 25.0, 4.0, -40.0, yaw_deg=90.0),
        ]
        with mock.patch.object(map_scenery, "OBJECT_SLOTS", self.slots):
            records = place_objects(self.nodes, assets, "c1")

        self.assertEqual(
            records,
            [
                {
                    "asset_id": "b1",
                    "asset_type": "bunker",
                    "node_index": 1,
                    "name": "rbunk01",
                    "cell": {"x": 2, "z": 1},
                }
            ],
        )
        self.assertNotIn(1, old_cell["node_indices"])
        self.assertEqual(dest_cell["node_indices"], [1])
        # Old cell keeps its y range.
        self.assertEqual((old_cell["min"]["y"], old_cell["max"]["y"]), old_cell_y)
        # scale.y = 2.0, node_bbox.y in [-1, 10], child_bbox.y in [0, 15], placed at y=4:
        # world y range = [4 + (-1)*2, 4 + 15*2] = [2, 34]. Old cell min.y was 0 -> stays 0.
        self.assertEqual(dest_cell["min"]["y"], 0.0)
        self.assertEqual(dest_cell["max"]["y"], 34.0)
        self.assertGreater(dest_cell["bounding_sphere"]["radius"], 50.0)

        node = self.nodes[1]
        self.assertEqual(node["area_partition"], {"x": 2, "z": 1})
        self.assertTrue(node["flags"]["active"])
        rts = node["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        self.assertEqual(rts["translate"], {"x": 25.0, "y": 4.0, "z": -40.0})
        self.assertAlmostEqual(rts["rotate"]["y"], math.radians(90.0))
        self.assertEqual(rts["rotate"]["x"], 0.0)
        self.assertEqual(rts["rotate"]["z"], 0.0)
        # Scale and unrelated keys are preserved, and unused model_bbox stays zero.
        self.assertEqual(rts["scale"], {"x": 1.0, "y": 2.0, "z": 1.0})
        self.assertEqual(rts["custom_flag"], 42)
        self.assertEqual(node["model_bbox"]["b"], {"x": 0.0, "y": 0.0, "z": 0.0})

    def test_exact_cell_edges_and_negative_coordinates(self) -> None:
        # Grid x in [-200, 100] (cols 0: [-200,-100], 1: [-100,0], 2: [0,100])
        # Grid z in [-100, 100] (row 0: [0,100], row 1: [-100,0])
        cases = [
            # Shared interior x=-100 goes to col 1; shared z=0 goes to row 1 (lower z).
            (-100.0, 0.0, {"x": 1, "z": 1}),
            # Outermost left (-200) and top/high-z (+100) go to (col 0, row 0).
            (-200.0, 100.0, {"x": 0, "z": 0}),
            # Outermost right (+100) and bottom/low-z (-100) go to last cell (col 2, row 1).
            (100.0, -100.0, {"x": 2, "z": 1}),
        ]
        for x, z, expected_cell in cases:
            with self.subTest(x=x, z=z):
                nodes = copy.deepcopy(self.nodes)
                with mock.patch.object(map_scenery, "OBJECT_SLOTS", self.slots):
                    records = place_objects(
                        nodes, [MapAsset("a1", "bunker", "Edge", x, 0.0, z)], "c1"
                    )
                self.assertEqual(records[0]["cell"], expected_cell)

    def test_overlapping_pools_reassign_and_exhaustion_names_object_without_mutation(self) -> None:
        overlapping_slots = {
            "c1": {
                "bunker": ((1, "rbunk01"), (2, "rbunk02")),
                "comm_center": ((1, "rbunk01"), (3, "comcntr")),
            }
        }
        # First takes 1; second skips 1 and takes 3; third has no free slot.
        with mock.patch.object(map_scenery, "OBJECT_SLOTS", overlapping_slots):
            nodes = copy.deepcopy(self.nodes)
            records = place_objects(
                nodes,
                [
                    MapAsset("a1", "bunker", "B1", -150.0, 0.0, 50.0),
                    MapAsset("a2", "comm_center", "C1", -50.0, 0.0, 50.0),
                ],
                "c1",
            )
            self.assertEqual([r["node_index"] for r in records], [1, 3])

            untouched = copy.deepcopy(self.nodes)
            with self.assertRaisesRegex(SceneryError, r"^object: .*id_overflow"):
                place_objects(
                    untouched,
                    [
                        MapAsset("a1", "bunker", "B1", -150.0, 0.0, 50.0),
                        MapAsset("a2", "comm_center", "C1", -50.0, 0.0, 50.0),
                        MapAsset("id_overflow", "comm_center", "   ", 50.0, 0.0, 50.0),
                    ],
                    "c1",
                )
            self.assertEqual(untouched, self.nodes)

    def test_refusals_leave_nodes_unchanged(self) -> None:
        # Triggers-only on non-c1 base succeeds without modifying nodes.
        nodes = copy.deepcopy(self.nodes)
        self.assertEqual(
            place_objects(nodes, [MapAsset("t1", "trig_evac", "Evac", 0.0, 0.0, 0.0)], "c2"),
            [],
        )
        self.assertEqual(nodes, self.nodes)

        refusal_cases = [
            (
                "c2",
                [MapAsset("b1", "bunker", "Desert Bunker", 0.0, 0.0, 0.0)],
                r"Desert Bunker.*c2",
            ),
            ("c1", [MapAsset("s1", "spawn", "Start", 0.0, 0.0, 0.0)], r"Start"),
            ("c1", [MapAsset("n1", "nav", "Nav Able", 0.0, 0.0, 0.0)], r"Nav Able"),
            ("c1", [MapAsset("u1", "mech_madcat", "Bad Mech", 0.0, 0.0, 0.0)], r"Bad Mech"),
            ("c1", [MapAsset("o1", "bunker", "Out East", 100.1, 0.0, 0.0)], r"Out East"),
            ("c1", [MapAsset("o2", "bunker", "Out South", 0.0, 0.0, -100.1)], r"Out South"),
            ("c1", [MapAsset("n2", "bunker", "NaN Pos", float("nan"), 0.0, 0.0)], r"NaN Pos"),
            ("c1", [MapAsset("n3", "bunker", "Inf Pos", 0.0, float("inf"), 0.0)], r"Inf Pos"),
        ]
        with mock.patch.object(map_scenery, "OBJECT_SLOTS", self.slots):
            for base, extra_assets, pattern in refusal_cases:
                with self.subTest(base=base, pattern=pattern):
                    doc = copy.deepcopy(self.nodes)
                    # Put a valid asset first on c1 to prove all-or-nothing rollback.
                    prefix = (
                        [MapAsset("ok", "bunker", "Valid", -50.0, 5.0, -50.0)]
                        if base == "c1"
                        else []
                    )
                    with self.assertRaisesRegex(SceneryError, r"^object: .*" + pattern):
                        place_objects(doc, prefix + extra_assets, base)
                    self.assertEqual(doc, self.nodes)

    def test_slot_node_validation_refuses_mismatched_gamez(self) -> None:
        mutations = [
            lambda n: n[1].__setitem__("name", "wrong_name"),
            lambda n: n[1].__setitem__("parent_indices", [2]),
            lambda n: n[1].__setitem__("area_partition", {"x": 99, "z": 0}),
            lambda n: n[1]["data"]["Object3d"].__setitem__("transform", "Initial"),
            lambda n: n[1].__setitem__("flags", None),
        ]
        with mock.patch.object(map_scenery, "OBJECT_SLOTS", self.slots):
            for mutate in mutations:
                doc = copy.deepcopy(self.nodes)
                mutate(doc)
                before = copy.deepcopy(doc)
                with self.assertRaisesRegex(SceneryError, r"^object: "):
                    place_objects(doc, [MapAsset("b1", "bunker", "B1", 0.0, 0.0, 0.0)], "c1")
                self.assertEqual(doc, before)


class TerrainEditTests(unittest.TestCase):
    def setUp(self) -> None:
        self.world = make_world_node(
            left=-100.0, top=-100.0, right=100.0, bottom=100.0, rows=2, columns=2,
            default_min_y=0.0, default_max_y=5.0,
        )
        self.models = [
            make_terrain_model([(1.0, 0.0, 1.0), (-10.0, 2.0, -20.0)]),
            make_terrain_model([(0.0, 1.0, 0.0), (5.0, 3.0, 5.0)]),
        ]
        translated = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                "translate": {"x": 20.0, "y": 10.0, "z": 30.0},
                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                "original": None,
            }
        }
        self.nodes = [
            self.world,
            make_terrain_node(
                "ground0", 0, self.models[0], cell_x=0, cell_z=1, transform="Initial"
            ),
            make_terrain_node(
                "ground1", 1, self.models[1], cell_x=1, cell_z=0, transform=translated
            ),
        ]

    def test_tolerance_edges_negative_coords_later_wins_and_widening(self) -> None:
        # 1.1 - 1.0 = 0.10000000000000009 in IEEE 754; must still pass at exact 0.1 m.
        # Translated vertex 0 of model 1 sits at world (20, 11, 30); orthogonal +0.1 on z hits it.
        requests = {
            "1.1,1.0": 15.0,
            "1.0,1.1": 22.0,  # Later request wins for vertex (1.0, 1.0).
            "-10.1,-20.1": -8.0,  # Negative coords, diagonal 0.1 m, lowers y.
            "20.0,30.1": 35.0,  # Orthogonal +0.1 on z hits translated node -> local y = 25.0.
            "1.1001,1.0": 99.0,  # Just past 0.1 m -> unmatched.
            "bad_key": 5.0,
            "1.0,1.0,1.0": 5.0,
            "1.0,nan": 5.0,
            "1.0,2.0": float("nan"),
            "3.0,4.0": float("inf"),
            "5.0,6.0": True,
            "7.0,8.0": "not-a-number",
        }
        result = apply_terrain_edits(self.nodes, self.models, requests)
        self.assertEqual(result.changed_vertices, 3)
        self.assertEqual(result.unmatched, ["1.1001,1.0"])
        self.assertEqual(
            result.malformed,
            ["bad_key", "1.0,1.0,1.0", "1.0,nan", "1.0,2.0", "3.0,4.0", "5.0,6.0", "7.0,8.0"],
        )
        self.assertEqual(self.models[0]["vertices"][0]["y"], 22.0)
        self.assertEqual(self.models[0]["vertices"][1]["y"], -8.0)
        self.assertEqual(self.models[1]["vertices"][0]["y"], 25.0)

        # Boxes widened in local frame (y only), active_bbox left as string, never narrowed.
        self.assertEqual(self.nodes[1]["active_bbox"], "Model")
        self.assertEqual(self.nodes[1]["model_bbox"]["a"]["y"], -8.0)
        self.assertEqual(self.nodes[1]["model_bbox"]["b"]["y"], 22.0)
        self.assertEqual(self.nodes[1]["node_bbox"]["a"]["y"], -8.0)
        self.assertEqual(self.nodes[1]["node_bbox"]["b"]["y"], 22.0)
        self.assertEqual(self.nodes[2]["model_bbox"]["a"]["y"], 1.0)
        self.assertEqual(self.nodes[2]["model_bbox"]["b"]["y"], 25.0)

        # Model sphere contains every vertex and never narrows.
        for model in self.models:
            mid = model["bbox_mid"]
            for vertex in model["vertices"]:
                distance = math.sqrt(
                    (vertex["x"] - mid["x"]) ** 2
                    + (vertex["y"] - mid["y"]) ** 2
                    + (vertex["z"] - mid["z"]) ** 2
                )
                self.assertLessEqual(distance, model["bbox_diag"])

        # Partition cells widened in world frame (node 2 has ty = 10 -> max world y = 35).
        cell_ground0 = self.world["data"]["World"]["partitions"][1][0]
        cell_ground1 = self.world["data"]["World"]["partitions"][0][1]
        self.assertEqual(cell_ground0["min"]["y"], -8.0)
        self.assertEqual(cell_ground0["max"]["y"], 22.0)
        self.assertEqual(cell_ground1["min"]["y"], 0.0)
        self.assertEqual(cell_ground1["max"]["y"], 35.0)

    def test_coincident_models_at_same_xz_both_update(self) -> None:
        self.models.append(make_terrain_model([(1.0, -1.0, 1.0)]))
        self.nodes.append(
            make_terrain_node("water0", 2, self.models[2], cell_x=0, cell_z=1, transform="Initial")
        )
        result = apply_terrain_edits(self.nodes, self.models, {"1.0,1.0": 12.0})
        self.assertEqual(result.changed_vertices, 2)
        self.assertEqual(self.models[0]["vertices"][0]["y"], 12.0)
        self.assertEqual(self.models[2]["vertices"][0]["y"], 12.0)

    def test_rotated_or_scaled_terrain_node_refuses_when_hit_and_allows_when_missed(self) -> None:
        rotated_transform = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": 0.5, "z": 0.0},
                "translate": {"x": 50.0, "y": 0.0, "z": 50.0},
                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
            }
        }
        scaled_transform = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                "translate": {"x": -50.0, "y": 0.0, "z": 50.0},
                "scale": {"x": 1.0, "y": 2.0, "z": 1.0},
            }
        }
        self.models.append(make_terrain_model([(0.0, 0.0, 0.0)]))
        self.models.append(make_terrain_model([(0.0, 0.0, 0.0)]))
        self.nodes.append(
            make_terrain_node(
                "rot", 2, self.models[2], cell_x=1, cell_z=0, transform=rotated_transform
            )
        )
        self.nodes.append(
            make_terrain_node(
                "scl", 3, self.models[3], cell_x=0, cell_z=0, transform=scaled_transform
            )
        )

        # Unhit rotated/scaled nodes do not block editing ground0.
        ok_nodes, ok_models = copy.deepcopy(self.nodes), copy.deepcopy(self.models)
        result = apply_terrain_edits(ok_nodes, ok_models, {"1.0,1.0": 9.0})
        self.assertEqual(result.changed_vertices, 1)

        # Hitting either refuses all-or-nothing, leaving even earlier valid edits unapplied.
        for bad_key in ("50.0,50.0", "-50.0,50.0"):
            with self.subTest(bad_key=bad_key):
                doc_nodes = copy.deepcopy(self.nodes)
                doc_models = copy.deepcopy(self.models)
                with self.assertRaisesRegex(SceneryError, r"^terrain: "):
                    apply_terrain_edits(doc_nodes, doc_models, {"1.0,1.0": 9.0, bad_key: 4.0})
                self.assertEqual(doc_nodes, self.nodes)
                self.assertEqual(doc_models, self.models)

    def test_shared_model_refuses_partial_conflicting_or_non_terrain_uses(self) -> None:
        shared_model = make_terrain_model([(0.0, 0.0, 0.0)])
        shift_b = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                "translate": {"x": 40.0, "y": 10.0, "z": 0.0},
                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
            }
        }
        base_nodes = [
            copy.deepcopy(self.world),
            make_terrain_node("use_a", 0, shared_model, cell_x=0, cell_z=0, transform="Initial"),
            make_terrain_node("use_b", 0, shared_model, cell_x=1, cell_z=0, transform=shift_b),
        ]
        base_models = [shared_model]

        # Only one use requested -> refused, input unchanged.
        nodes, models = copy.deepcopy(base_nodes), copy.deepcopy(base_models)
        with self.assertRaisesRegex(SceneryError, r"^terrain: "):
            apply_terrain_edits(nodes, models, {"0.0,0.0": 5.0})
        self.assertEqual(nodes, base_nodes)
        self.assertEqual(models, base_models)

        # Both uses requested with different local heights (5 vs 18-10=8) -> refused.
        nodes, models = copy.deepcopy(base_nodes), copy.deepcopy(base_models)
        with self.assertRaisesRegex(SceneryError, r"^terrain: "):
            apply_terrain_edits(nodes, models, {"0.0,0.0": 5.0, "40.0,0.0": 18.0})
        self.assertEqual(nodes, base_nodes)
        self.assertEqual(models, base_models)

        # Both uses requested with the same local height (5 and 15-10=5) -> succeeds.
        nodes, models = copy.deepcopy(base_nodes), copy.deepcopy(base_models)
        result = apply_terrain_edits(nodes, models, {"0.0,0.0": 5.0, "40.0,0.0": 15.0})
        self.assertEqual(result.changed_vertices, 1)
        self.assertEqual(models[0]["vertices"][0]["y"], 5.0)
        self.assertEqual(nodes[1]["model_bbox"]["b"]["y"], 5.0)
        self.assertEqual(nodes[2]["model_bbox"]["b"]["y"], 5.0)
        self.assertEqual(nodes[0]["data"]["World"]["partitions"][0][1]["max"]["y"], 15.0)

        # Shared with a non-terrain node -> refused even if terrain use is requested.
        nodes = [
            copy.deepcopy(self.world),
            make_terrain_node("use_a", 0, shared_model, cell_x=0, cell_z=0, transform="Initial"),
            make_terrain_node("prop", 0, shared_model, cell_x=1, cell_z=0, is_terrain=False),
        ]
        models = [copy.deepcopy(shared_model)]
        before_nodes, before_models = copy.deepcopy(nodes), copy.deepcopy(models)
        with self.assertRaisesRegex(SceneryError, r"^terrain: "):
            apply_terrain_edits(nodes, models, {"0.0,0.0": 5.0})
        self.assertEqual(nodes, before_nodes)
        self.assertEqual(models, before_models)

    def test_bake_keeps_a_shared_model_group_when_another_request_is_refused(self) -> None:
        def placed(model_index: int, x: float, y: float, yaw: float) -> dict:
            transform = {
                "RotateTranslateScale": {
                    "rotate": {"x": 0.0, "y": yaw, "z": 0.0},
                    "translate": {"x": x, "y": y, "z": 0.0},
                    "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                }
            }
            return {
                "flags": {"terrain": True},
                "model_index": model_index,
                "data": {"Object3d": {"transform": transform}},
            }

        # Two nodes share model 0, one node turns model 1, and two more share model 2.
        nodes = [
            placed(0, 0.0, 0.0, 0.0),
            placed(0, 40.0, 10.0, 0.0),
            placed(1, 80.0, 0.0, 1.0),
            placed(2, 120.0, 0.0, 0.0),
            placed(2, 160.0, 0.0, 0.0),
        ]
        models = [{"vertices": [{"x": 0.0, "y": 0.0, "z": 0.0}]} for _ in range(3)]
        with tempfile.TemporaryDirectory() as td:
            gamez_dir = Path(td)
            (gamez_dir / "nodes.json").write_text(json.dumps(nodes), encoding="utf-8")
            (gamez_dir / "models.json").write_text(json.dumps(models), encoding="utf-8")
            count = bake_terrain_heights(
                gamez_dir,
                {
                    "0,0": 5.0,
                    "40,0": 15.0,
                    "80,0": 9.0,  # hits the turned node
                    "120,0": 7.0,  # asks for only one of model 2's two places
                },
            )
            saved = json.loads((gamez_dir / "models.json").read_text(encoding="utf-8"))
        self.assertEqual(count, 1)
        self.assertEqual([model["vertices"][0]["y"] for model in saved], [5.0, 0.0, 0.0])

    def test_bake_keeps_the_earlier_of_two_conflicting_requests(self) -> None:
        def placed(x: float) -> dict:
            transform = {
                "RotateTranslateScale": {
                    "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                    "translate": {"x": x, "y": 0.0, "z": 0.0},
                    "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                }
            }
            return {
                "flags": {"terrain": True},
                "model_index": 0,
                "data": {"Object3d": {"transform": transform}},
            }

        # The first request reaches both uses of the model, the second only one of them.
        with tempfile.TemporaryDirectory() as td:
            gamez_dir = Path(td)
            nodes = [placed(0.0), placed(0.15)]
            models = [{"vertices": [{"x": 0.0, "y": 0.0, "z": 0.0}]}]
            (gamez_dir / "nodes.json").write_text(json.dumps(nodes), encoding="utf-8")
            (gamez_dir / "models.json").write_text(json.dumps(models), encoding="utf-8")
            self.assertEqual(bake_terrain_heights(gamez_dir, {"0.05,0": 5.0, "0,0": 7.0}), 1)
            saved = json.loads((gamez_dir / "models.json").read_text(encoding="utf-8"))
        self.assertEqual(saved[0]["vertices"][0]["y"], 5.0)

    def test_model_box_counts_toward_the_cell_height(self) -> None:
        unused = {"a": {"x": 0.0, "y": 0.0, "z": 0.0}, "b": {"x": 0.0, "y": 0.0, "z": 0.0}}
        model_box = {"a": {"x": 0.0, "y": -2.0, "z": 0.0}, "b": {"x": 0.0, "y": 100.0, "z": 0.0}}
        node = {"node_bbox": unused, "child_bbox": unused, "model_bbox": model_box}
        self.assertEqual(map_scenery._node_world_y_range(node, 20.0, 2.0), (16.0, 220.0))

    def test_bake_terrain_heights_handles_minimal_nodes_and_skips_refusals(self) -> None:
        minimal_nodes = [
            {"flags": {"terrain": True}, "model_index": 0},
            {
                "flags": {"terrain": True},
                "model_index": 1,
                "data": {
                    "Object3d": {
                        "transform": {
                            "RotateTranslateScale": {
                                "rotate": {"x": 0.0, "y": 1.0, "z": 0.0},
                                "translate": {"x": 50.0, "y": 0.0, "z": 50.0},
                                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                            }
                        }
                    }
                },
            },
        ]
        minimal_models = [
            {"vertices": [{"x": 1.0, "y": 0.0, "z": 2.0}]},
            {"vertices": [{"x": 0.0, "y": 0.0, "z": 0.0}]},
        ]
        with tempfile.TemporaryDirectory() as td:
            gamez_dir = Path(td)
            (gamez_dir / "nodes.json").write_text(json.dumps(minimal_nodes), encoding="utf-8")
            (gamez_dir / "models.json").write_text(json.dumps(minimal_models), encoding="utf-8")

            count = bake_terrain_heights(
                gamez_dir,
                {
                    "1.0,2.0": 14.0,
                    "50.0,50.0": 9.0,  # hits rotated node -> skipped, does not crash
                    "999.0,999.0": 3.0,  # unmatched -> ignored
                    "bad": 1.0,  # malformed -> ignored
                },
            )
            self.assertEqual(count, 1)
            saved_models = json.loads((gamez_dir / "models.json").read_text(encoding="utf-8"))
            self.assertEqual(saved_models[0]["vertices"][0]["y"], 14.0)
            self.assertEqual(saved_models[1]["vertices"][0]["y"], 0.0)


class TerrainPolygonTests(unittest.TestCase):
    @staticmethod
    def polygon(indices: list[int]) -> dict:
        return {
            "vertex_indices": indices,
            "normal_indices": [10 + index for index in indices],
            "vertex_colors": [
                {"r": index * 20, "g": index * 10, "b": index * 5} for index in indices
            ],
            "materials": [{
                "material_index": 7,
                "uv_coords": [{"u": index * 0.25, "v": index * 0.5} for index in indices],
            }],
            "flags": {"tri_strip": False, "textured": True},
            "priority": 3,
        }

    def scene(self, positions: list[tuple[float, float, float]]) -> tuple[list, list]:
        model = make_terrain_model(positions)
        model["polygons"] = [self.polygon(list(range(len(positions))))]
        return [make_world_node(), make_terrain_node("ground", 0, model)], [model]

    def assert_triangles(self, model: dict, original: dict, expected_area: float) -> None:
        total_area = 0.0
        for triangle in model["polygons"]:
            indices = triangle["vertex_indices"]
            self.assertEqual(len(indices), 3)
            a, b, c = [model["vertices"][index] for index in indices]
            normal_y = ((b["z"] - a["z"]) * (c["x"] - a["x"])
                        - (b["x"] - a["x"]) * (c["z"] - a["z"]))
            self.assertGreater(normal_y, 0.0)
            total_area += normal_y / 2.0
            self.assertEqual(triangle["priority"], original["priority"])
            self.assertEqual(triangle["flags"], original["flags"])
            for offset, index in enumerate(indices):
                self.assertEqual(
                    triangle["vertex_colors"][offset], original["vertex_colors"][index]
                )
                self.assertEqual(
                    triangle["normal_indices"][offset], original["normal_indices"][index]
                )
                self.assertEqual(
                    triangle["materials"][0]["uv_coords"][offset],
                    original["materials"][0]["uv_coords"][index],
                )
                self.assertEqual(triangle["materials"][0]["material_index"], 7)
        self.assertAlmostEqual(total_area, expected_area)

    def test_lifted_quad_and_concave_six_keep_area_winding_and_corner_attributes(self) -> None:
        cases = [
            ([(0, 0, 0), (8, 0, 0), (8, 0, -8), (0, 0, -8)], 64.0),
            ([(0, 0, 0), (8, 0, 0), (8, 0, -2), (3, 0, -2),
              (3, 0, -8), (0, 0, -8)], 34.0),
        ]
        for positions, area in cases:
            with self.subTest(corners=len(positions)):
                nodes, models = self.scene(positions)
                original = copy.deepcopy(models[0]["polygons"][0])
                x, _, z = positions[-1]
                result = apply_terrain_edits(nodes, models, {f"{x},{z}": 15.0})
                self.assertEqual(result.changed_vertices, 1)
                self.assertEqual(len(models[0]["polygons"]), len(positions) - 2)
                self.assert_triangles(models[0], original, area)

    def test_failed_game_run_camera_agrees_with_every_drawn_triangle(self) -> None:
        positions = [
            (-3168, -31, -1440), (-3120, -31, -1440), (-3084.5, -31, -1451.8),
            (-3072, -31, -1466.4), (-3072, -31, -1472), (-3136, -31, -1472),
        ]
        nodes, models = self.scene(positions)
        original = copy.deepcopy(models[0]["polygons"][0])
        apply_terrain_edits(nodes, models, {"-3136,-1472": 15})
        camera = (-3200.9, -24.0, -1225.1)

        def side(indices: list[int]) -> float:
            # gmod_draw reverses file corners before backface(): (b0-b1)x(b2-b1).
            points = [models[0]["vertices"][index] for index in reversed(indices[-3:])]
            vectors = [tuple(point[axis] for axis in ("x", "y", "z")) for point in points]
            first = [vectors[0][axis] - vectors[1][axis] for axis in range(3)]
            last = [vectors[2][axis] - vectors[1][axis] for axis in range(3)]
            normal = [
                first[(axis + 1) % 3] * last[(axis + 2) % 3]
                - first[(axis + 2) % 3] * last[(axis + 1) % 3]
                for axis in range(3)
            ]
            return sum(normal[axis] * (vectors[0][axis] - camera[axis]) for axis in range(3))

        # The broken polygon's single culling decision disagrees with some fan faces.
        original_indices = original["vertex_indices"]
        original_side = side(original_indices)
        self.assertTrue(any(
            original_side * side([original_indices[-1], original_indices[index],
                                  original_indices[index + 1]]) < 0
            for index in range(len(original_indices) - 2)
        ))
        self.assertEqual(len(models[0]["polygons"]), 4)
        for polygon in models[0]["polygons"]:
            indices = polygon["vertex_indices"]
            engine_side = side(indices)
            # Compute the true file-order plane independently of the engine formula.
            a, b, c = [models[0]["vertices"][index] for index in indices]
            first = [b[axis] - a[axis] for axis in ("x", "y", "z")]
            second = [c[axis] - a[axis] for axis in ("x", "y", "z")]
            normal = [
                first[(axis + 1) % 3] * second[(axis + 2) % 3]
                - first[(axis + 2) % 3] * second[(axis + 1) % 3]
                for axis in range(3)
            ]
            true_side = sum(
                normal[index] * (a[axis] - camera[index])
                for index, axis in enumerate(("x", "y", "z"))
            )
            self.assertAlmostEqual(engine_side, true_side)

    def test_flat_raise_neighbour_and_strip_survive_bent_polygon_replacement(self) -> None:
        quad = [(0, 0, 0), (8, 0, 0), (8, 0, -8), (0, 0, -8)]
        positions = quad + [(x + 30, y, z) for x, y, z in quad]
        positions += [(x + 60, y, z) for x, y, z in quad]
        positions += [(x + 90, y, z) for x, y, z in quad]
        nodes, models = self.scene(positions)
        polygons = [self.polygon(list(range(start, start + 4))) for start in (0, 4, 8, 12)]
        polygons[-1]["flags"]["tri_strip"] = True
        models[0]["polygons"] = polygons
        before = copy.deepcopy(polygons)
        requests = {f"{x},{z}": 5 for x, _, z in quad}
        requests.update({"60,0": 8, "90,0": 8})
        apply_terrain_edits(nodes, models, requests)
        after = models[0]["polygons"]
        self.assertEqual(len(after), 5)
        self.assertEqual(after[:2], before[:2])
        self.assertEqual(after[-1], before[-1])
        self.assertTrue(all(len(polygon["vertex_indices"]) == 3 for polygon in after[2:4]))

    def seam_scene(self, points: list[tuple[float, float, float]]) -> tuple[list, list]:
        nodes, models = self.scene([(0, 0, 0), (8, 0, 0), (8, 0, -8), (0, 0, -8)])
        nodes[1]["data"]["Object3d"]["transform"] = {
            "RotateTranslateScale": {"translate": {"x": 10.0, "y": 20.0, "z": 30.0}},
        }
        other = make_terrain_model(points)
        models.append(other)
        nodes.append(make_terrain_node("other_ground", 1, other))
        return nodes, models

    def test_mid_edge_other_node_when_point_or_edge_end_moves(self) -> None:
        for requests, final_height, changed in (
            ({"14,30": 36.0}, 16.0, 1),
            ({"10,30": 28.0}, 0.0, 1),
            ({"18,30": 28.0}, 0.0, 1),
        ):
            with self.subTest(requests=requests):
                nodes, models = self.seam_scene([(14, 20, 30)])
                result = apply_terrain_edits(nodes, models, requests)
                self.assertEqual(result.changed_vertices, changed)
                self.assertEqual(len(models[0]["vertices"]), 5)
                self.assertEqual(len(models[0]["polygons"]), 3)
                self.assertEqual(models[0]["vertices"][4], {"x": 4, "y": final_height, "z": 0})
                self.assertEqual(nodes[1]["node_bbox"]["b"]["y"], max(8, final_height))
                self.assertEqual(nodes[1]["model_bbox"]["b"]["y"], max(8, final_height))
                cell = nodes[0]["data"]["World"]["partitions"][0][0]
                self.assertGreaterEqual(cell["max"]["y"], 20 + max(8, final_height))
                for vertex in models[0]["vertices"]:
                    center = models[0]["bbox_mid"]
                    self.assertLessEqual(math.dist(tuple(vertex.values()), tuple(center.values())),
                                         models[0]["bbox_diag"])
                for polygon in models[0]["polygons"]:
                    if 4 not in polygon["vertex_indices"]:
                        continue
                    offset = polygon["vertex_indices"].index(4)
                    self.assertEqual(polygon["materials"][0]["uv_coords"][offset],
                                     {"u": 0.125, "v": 0.25})
                    self.assertEqual(polygon["vertex_colors"][offset], {"r": 10, "g": 5, "b": 2.5})
                    self.assertEqual(polygon["normal_indices"][offset], 10)

    def test_two_seam_points_are_ordered_deduplicated_and_existing_vertex_reused(self) -> None:
        nodes, models = self.seam_scene([(12.1, 20, 30), (16, 20, 30), (12.1, 20, 30)])
        models[0]["vertices"].append({"x": 2.1, "y": 0, "z": 0})
        result = apply_terrain_edits(nodes, models, {"12.1,30": 25, "16,30": 26})
        self.assertEqual(result.changed_vertices, 4)
        self.assertEqual(len(models[0]["vertices"]), 6)
        self.assertEqual(len(models[0]["polygons"]), 4)
        self.assertEqual(models[0]["vertices"][4], {"x": 2.1, "y": 5, "z": 0})
        self.assertEqual(models[0]["vertices"][5], {"x": 6, "y": 6, "z": 0})
        edges = []
        for polygon in models[0]["polygons"]:
            indices = polygon["vertex_indices"]
            self.assertEqual(len(set(indices)), 3)
            edges.extend((indices[offset], indices[(offset + 1) % 3]) for offset in range(3))
        for edge in ((0, 4), (4, 5), (5, 1)):
            self.assertIn(edge, edges)
        self.assertNotIn((0, 1), edges)

    def test_unmoved_points_on_an_edge_are_kept_when_another_point_on_it_moves(self) -> None:
        nodes, models = self.seam_scene([(12, 20, 30), (14, 20, 30), (16, 20, 30)])
        apply_terrain_edits(nodes, models, {"14,30": 36.0})
        added = [(vertex["x"], vertex["y"]) for vertex in models[0]["vertices"][4:]]
        self.assertEqual(added, [(2.0, 0.0), (4.0, 16.0), (6.0, 0.0)])

    def test_copies_of_a_seam_point_that_differ_by_rounding_add_one_corner(self) -> None:
        nodes, models = self.seam_scene([(14, 20, 30), (14.00001, 20, 30)])
        apply_terrain_edits(nodes, models, {"14,30": 36.0})
        self.assertEqual(len(models[0]["vertices"]), 5)
        self.assertEqual(len(models[0]["polygons"]), 3)

    def test_point_on_an_edge_close_to_its_end_becomes_a_corner(self) -> None:
        nodes, models = self.seam_scene([(10.15, 20, 30)])
        apply_terrain_edits(nodes, models, {"10.15,30": 36})
        self.assertEqual(len(models[0]["vertices"]), 5)
        self.assertEqual(models[0]["vertices"][4]["y"], 16)

    def test_moved_point_wins_over_an_unmoved_point_beside_it(self) -> None:
        nodes, models = self.seam_scene([(14, 20, 30), (14.09, 20, 30)])
        result = apply_terrain_edits(nodes, models, {"14.18,30": 36})
        self.assertEqual(result.changed_vertices, 1)
        self.assertEqual([vertex["y"] for vertex in models[0]["vertices"][4:]], [16])

    def test_narrow_polygon_does_not_take_its_own_corner_as_a_seam_point(self) -> None:
        # The last corner lies 0.25 m beside the long edge, but is already a corner.
        positions = [(0, 0, 0), (8, 0, 0), (8, 0, -8), (4, 0, -0.25)]
        nodes, models = self.scene(positions)
        original = copy.deepcopy(models[0]["polygons"][0])
        apply_terrain_edits(nodes, models, {"8,0": 5.0})
        self.assertEqual(len(models[0]["vertices"]), 4)
        self.assertEqual(len(models[0]["polygons"]), 2)
        self.assert_triangles(models[0], original, 17.0)

    def test_shared_model_seam_refusal_has_request_keys_and_preserves_documents(self) -> None:
        cases = (
            ({"14,30": 36}, 14, r"node 1.*ground.*shared"),
            ({"10,30": 28, "110,30": 28}, 14, r"node 1.*ground.*shared"),
            ({"10,30": 28, "110,30": 28}, 114, r"node 3.*other_use.*shared"),
        )
        for requests, point_x, expected_refusal in cases:
            with self.subTest(requests=requests, point_x=point_x):
                nodes, models = self.seam_scene([(point_x, 20, 30)])
                shared = copy.deepcopy(nodes[1])
                shared["name"] = "other_use"
                transform = shared["data"]["Object3d"]["transform"]["RotateTranslateScale"]
                transform["translate"]["x"] = 110
                nodes.append(shared)
                before_nodes, before_models = copy.deepcopy(nodes), copy.deepcopy(models)
                with self.assertRaisesRegex(SceneryError, expected_refusal) as raised:
                    apply_terrain_edits(nodes, models, requests)
                self.assertEqual(set(raised.exception.request_keys), set(requests))
                self.assertEqual(nodes, before_nodes)
                self.assertEqual(models, before_models)

    def test_vertical_seam_and_missing_optional_fields_are_supported(self) -> None:
        nodes, models = self.scene([(0, 0, 0), (0, 8, 0), (0, 8, -8), (0, 0, -8)])
        models[0]["polygons"] = [{"vertex_indices": [0, 1, 2, 3]}]
        point_model = make_terrain_model([(0, 4, 0)])
        models.append(point_model)
        nodes.append(make_terrain_node("wall_seam", 1, point_model))
        result = apply_terrain_edits(nodes, models, {"0,0": 12})
        self.assertEqual(result.changed_vertices, 3)
        self.assertEqual(len(models[0]["polygons"]), 3)
        self.assertEqual(len(models[0]["vertices"]), 5)
        self.assertEqual(models[0]["vertices"][4], {"x": 0, "y": 12, "z": 0})
        for polygon in models[0]["polygons"]:
            self.assertEqual(len(polygon["vertex_indices"]), 3)
            self.assertEqual(set(polygon), {"vertex_indices"})

    def test_invalid_ears_refuse_before_applying_other_height_changes(self) -> None:
        nodes, models = self.scene([(0, 0, 0), (4, 0, -4), (4, 0, 0), (0, 0, -4)])
        models.append(make_terrain_model([(50, 0, 50)]))
        nodes.append(make_terrain_node("valid_ground", 1, models[1]))
        before_nodes, before_models = copy.deepcopy(nodes), copy.deepcopy(models)
        with self.assertRaisesRegex(SceneryError, "too narrow here to split") as raised:
            apply_terrain_edits(nodes, models, {"50,50": 10, "0,0": 5})
        self.assertIn("0,0", raised.exception.request_keys)
        self.assertEqual(nodes, before_nodes)
        self.assertEqual(models, before_models)

    def test_original_corners_keep_their_stored_values_and_types(self) -> None:
        nodes, models = self.scene([(0, 0, 0), (8, 0, 0), (8, 0, -8), (0, 0, -8)])
        apply_terrain_edits(nodes, models, {"8,0": 5})
        for triangle in models[0]["polygons"]:
            for colour in triangle["vertex_colors"]:
                self.assertEqual({type(channel) for channel in colour.values()}, {int})

    def test_polygon_with_missing_corner_values_is_refused_unchanged(self) -> None:
        nodes, models = self.scene([(0, 0, 0), (8, 0, 0), (8, 0, -8), (0, 0, -8)])
        models[0]["polygons"][0]["vertex_colors"].pop()
        before = copy.deepcopy((nodes, models))
        with self.assertRaisesRegex(SceneryError, "don't match its corners") as raised:
            apply_terrain_edits(nodes, models, {"8,0": 5})
        self.assertEqual(raised.exception.request_keys, ("8,0",))
        self.assertEqual((nodes, models), before)

    def test_near_edge_point_uses_original_distance_and_widens_horizontal_bounds(self) -> None:
        nodes, models = self.seam_scene([(14, 20, 30.3), (16, 20, 30.301)])
        result = apply_terrain_edits(nodes, models, {"14,30.3": 36, "16,30.301": 35})
        self.assertEqual(result.changed_vertices, 2)
        self.assertEqual(len(models[0]["vertices"]), 5)
        self.assertEqual(len(models[0]["polygons"]), 3)
        vertex = models[0]["vertices"][4]
        self.assertAlmostEqual(vertex["z"], 0.3)
        self.assertEqual(vertex["y"], 16)
        self.assertGreaterEqual(nodes[1]["node_bbox"]["b"]["z"], vertex["z"])
        self.assertGreaterEqual(nodes[1]["model_bbox"]["b"]["z"], vertex["z"])

    def test_point_beside_an_end_corner_is_not_a_seam_point(self) -> None:
        # 0.05 m along the edge and 0.25 m above its end: a corner here would stand on the other.
        nodes, models = self.seam_scene([(10.05, 20.25, 30)])
        apply_terrain_edits(nodes, models, {"10.15,30": 36})
        self.assertEqual(len(models[0]["vertices"]), 4)
        self.assertEqual(len(models[0]["polygons"]), 1)

    def test_point_near_two_edges_of_a_narrow_polygon_becomes_one_corner(self) -> None:
        nodes, models = self.seam_scene([(14, 20, 30)])
        models[0]["vertices"][2].update(x=8.0, y=0.0, z=-0.4)
        models[0]["polygons"] = [self.polygon([0, 1, 2])]
        # The point is on the first edge and 0.2 m from the third.
        apply_terrain_edits(nodes, models, {"14,30": 36})
        self.assertEqual(len(models[0]["vertices"]), 5)
        corners = [set(polygon["vertex_indices"]) for polygon in models[0]["polygons"]]
        self.assertCountEqual(corners, [{0, 2, 4}, {1, 2, 4}])


class MapPackDefaultsAndWaynetTests(unittest.TestCase):
    def test_drop_config_defaults_to_empty_dict(self) -> None:
        default_project = MapPackProject(pack_id="sample", pack_title="Sample")
        self.assertEqual(default_project.drop_config, {})

        missing = MapPackProject.from_dict({"pack_id": "sample", "pack_title": "Sample"})
        self.assertEqual(missing.drop_config, {})

        null_config = MapPackProject.from_dict(
            {"pack_id": "sample", "pack_title": "Sample", "drop_config": None}
        )
        self.assertEqual(null_config.drop_config, {})

        explicit = MapPackProject.from_dict(
            {
                "pack_id": "sample",
                "pack_title": "Sample",
                "drop_config": {"player_mech": "mech_thor"},
            }
        )
        self.assertEqual(explicit.drop_config, {"player_mech": "mech_thor"})

    def test_nav_point_matching_requires_nav_asset_type(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cache = root / "cache"
            (cache / "c1_gamez").mkdir(parents=True)
            (cache / "c1_reader").mkdir(parents=True)
            (cache / "c1_gamez" / "nodes.json").write_text("[]", encoding="utf-8")
            (cache / "c1_gamez" / "models.json").write_text("[]", encoding="utf-8")
            original_waynet = [
                [
                    "node_00",
                    ["start", [0.0, 0.0, 0.0]],
                    "node_01",
                    ["able", [1.0, 2.0, 3.0]],
                    "node_02",
                    ["baker", [4.0, 5.0, 6.0]],
                ]
            ]
            (cache / "c1_reader" / "waynet_1.zrd.json").write_text(
                json.dumps(original_waynet), encoding="utf-8"
            )

            captured_waynet = {}

            def fake_pack_gamez(src: Path, dest: Path) -> None:
                dest.write_bytes(b"gamez")

            def fake_pack_reader(src: Path, dest: Path) -> None:
                captured_waynet["data"] = json.loads(
                    (src / "waynet_1.zrd.json").read_text(encoding="utf-8")
                )
                dest.write_bytes(b"reader")

            # Non-nav assets with "Alpha" / "Beta" in their names must not overwrite nav nodes.
            project = MapPackProject(
                pack_id="nav_prec_test",
                pack_title="Nav Precedence Test",
                base_operation="c1",
                assets=[
                    MapAsset("t1", "turret_srm", "Perimeter SRM Alpha", 100.0, 10.0, 200.0),
                    MapAsset("t2", "turret_srm", "Perimeter SRM Beta", 300.0, 20.0, 400.0),
                    MapAsset("n1", "nav", "Nav Point Alpha", 11.0, 12.0, 13.0),
                ],
            )
            with (
                mock.patch.object(map_pack, "cache_directory", return_value=cache),
                mock.patch.object(map_pack, "pack_gamez_zbd", side_effect=fake_pack_gamez),
                mock.patch.object(map_pack, "pack_reader_zbd", side_effect=fake_pack_reader),
            ):
                builder = MapPackBuilder(packs_root=root / "packs", game_root=root / "game")
                builder.build(project)

            entries = captured_waynet["data"][0]
            by_key = {entries[i]: entries[i + 1] for i in range(0, len(entries), 2)}
            self.assertEqual(by_key["node_01"][1], [11.0, 12.0, 13.0])
            # No nav asset named baker/beta exists, so node_02 stays at its original coords.
            self.assertEqual(by_key["node_02"][1], [4.0, 5.0, 6.0])


def _stock_node_world_y_range(node: dict) -> tuple[float, float]:
    """Compute a stock node's world y range from its active local box and transform."""
    active_key = {
        "Node": "node_bbox",
        "Model": "model_bbox",
        "Child": "child_bbox",
    }.get(node.get("active_bbox"), "node_bbox")

    box = None
    for candidate_key in (active_key, "node_bbox", "model_bbox", "child_bbox"):
        candidate = node.get(candidate_key)
        if map_scenery._box_is_used(candidate):
            box = candidate
            break

    transform = node.get("data", {}).get("Object3d", {}).get("transform")
    ty = 0.0
    rx, ry, rz = 0.0, 0.0, 0.0
    sx, sy, sz = 1.0, 1.0, 1.0
    if isinstance(transform, dict) and isinstance(transform.get("RotateTranslateScale"), dict):
        rts = transform["RotateTranslateScale"]
        t = rts.get("translate", {})
        r = rts.get("rotate", {})
        s = rts.get("scale", {})
        ty = float(t.get("y", 0.0))
        rx, ry, rz = float(r.get("x", 0.0)), float(r.get("y", 0.0)), float(r.get("z", 0.0))
        sx, sy, sz = float(s.get("x", 1.0)), float(s.get("y", 1.0)), float(s.get("z", 1.0))

    if box is None:
        return ty, ty

    corner_a = box["a"]
    corner_b = box["b"]
    xs = (float(corner_a["x"]) * sx, float(corner_b["x"]) * sx)
    ys = (float(corner_a["y"]) * sy, float(corner_b["y"]) * sy)
    zs = (float(corner_a["z"]) * sz, float(corner_b["z"]) * sz)
    if abs(rx) <= 1e-6 and abs(rz) <= 1e-6:
        return ty + min(ys), ty + max(ys)

    cos_x, sin_x = math.cos(rx), math.sin(rx)
    cos_y, sin_y = math.cos(ry), math.sin(ry)
    cos_z, sin_z = math.cos(rz), math.sin(rz)
    world_ys = []
    for px in xs:
        for py in ys:
            for pz in zs:
                y1 = py * cos_x - pz * sin_x
                z1 = py * sin_x + pz * cos_x
                x2 = px * cos_y + z1 * sin_y
                y2 = y1
                y3 = x2 * sin_z + y2 * cos_z
                world_ys.append(ty + y3)
    return min(world_ys), max(world_ys)


@unittest.skipUnless(
    os.environ.get("MW3_MAP_PACK_INSTALL") and os.environ.get("MW3_MAP_PACK_MECH3AX"),
    "Set MW3_MAP_PACK_INSTALL and MW3_MAP_PACK_MECH3AX for local stock verification.",
)
class StockMapScenery(unittest.TestCase):
    def test_c1_slots_local_boxes_cell_y_unions_and_roundtrip_moves(self) -> None:
        install = Path(os.environ["MW3_MAP_PACK_INSTALL"])
        converters = Path(os.environ["MW3_MAP_PACK_MECH3AX"])
        with tempfile.TemporaryDirectory() as temporary:
            prepared = map_cache.prepare_map_caches(
                "c1", game_root=install, mech3ax_dir=converters, cache_dir=Path(temporary)
            )
            gamez_dir = prepared["c1_gamez"]
            nodes = json.loads((gamez_dir / "nodes.json").read_text(encoding="utf-8"))
            models = json.loads((gamez_dir / "models.json").read_text(encoding="utf-8"))

        grid = map_scenery._WorldGrid(nodes, "object")

        # 1. Every c1 slot passes slot validation.
        for asset_type, slots in OBJECT_SLOTS["c1"].items():
            for node_index, expected_name in slots:
                with self.subTest(asset_type=asset_type, node_index=node_index):
                    map_scenery._validate_slot_node(
                        nodes, grid, node_index, expected_name, expected_name
                    )

        # 2. Boxes are in local frame: every unedited c1 terrain node's model_bbox
        # equals its model's vertex box within 0.05 m.
        terrain_checked = 0
        for node in nodes:
            if not node.get("flags", {}).get("terrain"):
                continue
            model_index = node.get("model_index", -1)
            if model_index < 0:
                continue
            vertices = models[model_index].get("vertices", [])
            if not vertices:
                continue
            terrain_checked += 1
            bbox = node["model_bbox"]
            for axis in ("x", "y", "z"):
                v_min = min(float(v[axis]) for v in vertices)
                v_max = max(float(v[axis]) for v in vertices)
                self.assertAlmostEqual(float(bbox["a"][axis]), v_min, delta=0.05)
                self.assertAlmostEqual(float(bbox["b"][axis]), v_max, delta=0.05)
        self.assertGreater(terrain_checked, 0)

        # 3. Each non-empty cell's y range equals the union of its listed nodes.
        for row in grid.partitions:
            for cell in row:
                listed = cell["node_indices"]
                if not listed:
                    continue
                node_ranges = [_stock_node_world_y_range(nodes[idx]) for idx in listed]
                expected_min_y = min(low for low, _ in node_ranges)
                expected_max_y = max(high for _, high in node_ranges)
                self.assertAlmostEqual(float(cell["min"]["y"]), expected_min_y, delta=0.05)
                self.assertAlmostEqual(float(cell["max"]["y"]), expected_max_y, delta=0.05)

        # 4. Every verified c1 slot can be moved one cell over and back.
        moved_assets = []
        return_assets = []
        expected_targets = {}
        expected_origins = {}
        for asset_type, slots in OBJECT_SLOTS["c1"].items():
            for slot_pos, (node_index, expected_name) in enumerate(slots):
                node = nodes[node_index]
                rts = node["data"]["Object3d"]["transform"]["RotateTranslateScale"]
                tx = float(rts["translate"]["x"])
                ty = float(rts["translate"]["y"])
                tz = float(rts["translate"]["z"])
                orig_col = node["area_partition"]["x"]
                orig_row = node["area_partition"]["z"]

                target_col = orig_col + 1 if orig_col + 1 < grid.columns else orig_col - 1
                dest_cell = grid.partitions[orig_row][target_col]
                target_x = 0.5 * (float(dest_cell["min"]["x"]) + float(dest_cell["max"]["x"]))
                target_z = 0.5 * (float(dest_cell["min"]["z"]) + float(dest_cell["max"]["z"]))

                asset_id = f"{asset_type}_{slot_pos}"
                moved_assets.append(
                    MapAsset(
                        asset_id, asset_type, expected_name, target_x, ty, target_z, yaw_deg=45.0
                    )
                )
                return_assets.append(
                    MapAsset(asset_id, asset_type, expected_name, tx, ty, tz, yaw_deg=0.0)
                )
                expected_targets[node_index] = {"x": target_col, "z": orig_row}
                expected_origins[node_index] = {"x": orig_col, "z": orig_row}

        moved_records = place_objects(nodes, moved_assets, "c1")
        self.assertEqual(len(moved_records), len(moved_assets))
        for record in moved_records:
            node_index = record["node_index"]
            target_cell = expected_targets[node_index]
            self.assertEqual(record["cell"], target_cell)
            self.assertEqual(nodes[node_index]["area_partition"], target_cell)
            cell = grid.partitions[target_cell["z"]][target_cell["x"]]
            self.assertEqual(cell["node_indices"].count(node_index), 1)

        returned_records = place_objects(nodes, return_assets, "c1")
        self.assertEqual(len(returned_records), len(return_assets))
        for record in returned_records:
            node_index = record["node_index"]
            origin_cell = expected_origins[node_index]
            self.assertEqual(record["cell"], origin_cell)
            self.assertEqual(nodes[node_index]["area_partition"], origin_cell)
            cell = grid.partitions[origin_cell["z"]][origin_cell["x"]]
            self.assertEqual(cell["node_indices"].count(node_index), 1)


if __name__ == "__main__":
    unittest.main()
