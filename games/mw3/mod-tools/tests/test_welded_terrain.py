"""Welded terrain export: every terrain polygon must become triangles.

Uses small authored models in the extracted-GameZ JSON shape, so no game data is needed.
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core.extract_assets_3d import extract_welded_terrain  # noqa: E402


def terrain_node(model_index, translate=None):
    """A terrain node in the shape `nodes.json` uses, optionally moved by `translate`."""
    node = {"flags": {"terrain": True}, "model_index": model_index, "data": {}}
    if translate is not None:
        node["data"] = {
            "Object3d": {"transform": {"RotateTranslateScale": {"translate": translate}}}
        }
    return node


def polygon(vertex_indices, tri_strip=False):
    return {"flags": {"tri_strip": tri_strip}, "vertex_indices": vertex_indices}


def flat_vertices(count):
    """`count` distinct vertices on a flat line, so welding never merges two of them."""
    return [{"x": float(index), "y": 0.0, "z": 0.0} for index in range(count)]


class WeldedTerrainTriangulation(unittest.TestCase):
    def test_every_polygon_size_is_triangulated(self):
        # MW3 terrain models contain polygons with up to seven corners (C1 has 5-, 6- and
        # 7-sided ones). Each n-sided polygon must produce n - 2 triangles.
        model = {
            "vertices": flat_vertices(7),
            "polygons": [
                polygon([0, 1, 2]),
                polygon([0, 1, 2, 3]),
                polygon([0, 1, 2, 3, 4]),
                polygon([0, 1, 2, 3, 4, 5]),
                polygon([0, 1, 2, 3, 4, 5, 6]),
            ],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        expected_triangles = 1 + 2 + 3 + 4 + 5
        self.assertEqual(len(terrain["faces"]), expected_triangles)

    def test_ordinary_polygon_is_a_fan_from_its_first_corner(self):
        model = {"vertices": flat_vertices(5), "polygons": [polygon([0, 1, 2, 3, 4])]}

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [[0, 1, 2], [0, 2, 3], [0, 3, 4]])

    def test_strip_polygon_uses_the_games_strip_order(self):
        # The game's ground query (sub_0054C5F0) reads triangle k of a strip as corners
        # k-2, (k-1)|1 and k&~1, which alternates the winding every triangle.
        model = {
            "vertices": flat_vertices(6),
            "polygons": [polygon([0, 1, 2, 3, 4, 5], tri_strip=True)],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [[0, 1, 2], [1, 3, 2], [2, 3, 4], [3, 5, 4]])

    def test_shared_corners_of_neighbouring_nodes_are_welded(self):
        # Two cells whose edge vertices land on the same world position share one vertex.
        model = {"vertices": flat_vertices(3), "polygons": [polygon([0, 1, 2])]}
        nodes = [
            terrain_node(0),
            terrain_node(0, translate={"x": 2.0, "y": 0.0, "z": 0.0}),
        ]

        terrain = extract_welded_terrain(nodes, [model])

        self.assertEqual(len(terrain["vertices"]), 5)
        self.assertEqual(terrain["faces"], [[0, 1, 2], [2, 3, 4]])

    def test_degenerate_polygons_are_ignored(self):
        model = {
            "vertices": flat_vertices(3),
            "polygons": [polygon([]), polygon([0]), polygon([0, 1])],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [])


if __name__ == "__main__":
    unittest.main()
