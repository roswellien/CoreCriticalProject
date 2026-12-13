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
        # sub_0054C5F0: the game's polygon test, which splits strips in this order (likely;
        # evidence: games/mw3/docs/functions/terrain.md#sub_0054c5f0).
        model = {
            "vertices": flat_vertices(6),
            "polygons": [polygon([0, 1, 2, 3, 4, 5], tri_strip=True)],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [[0, 1, 2], [1, 3, 2], [2, 3, 4], [3, 5, 4]])

    def test_ordinary_triangle_and_quad_keep_their_old_split(self):
        model = {
            "vertices": flat_vertices(4),
            "polygons": [polygon([0, 1, 2]), polygon([0, 1, 2, 3])],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [[0, 1, 2], [0, 1, 2], [0, 2, 3]])

    def test_short_and_odd_length_strips(self):
        # Each case is (corner count, expected faces). A strip quad differs from an ordinary
        # quad on purpose: its second triangle is [1, 3, 2], not [0, 2, 3].
        cases = [
            (0, []),
            (1, []),
            (2, []),
            (3, [[0, 1, 2]]),
            (4, [[0, 1, 2], [1, 3, 2]]),
            (5, [[0, 1, 2], [1, 3, 2], [2, 3, 4]]),
        ]
        for corner_count, expected_faces in cases:
            with self.subTest(corners=corner_count):
                model = {
                    "vertices": flat_vertices(max(corner_count, 1)),
                    "polygons": [polygon(list(range(corner_count)), tri_strip=True)],
                }

                terrain = extract_welded_terrain([terrain_node(0)], [model])

                self.assertEqual(terrain["faces"], expected_faces)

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

    def test_corners_are_looked_up_and_welded_for_ngons_and_strips(self):
        # Out-of-order corner indices, and a second node whose vertices weld onto the first
        # node's, so a wrong corner lookup or a missing remap would change the faces.
        model = {
            "vertices": flat_vertices(6),
            "polygons": [
                polygon([5, 3, 1, 0, 2]),
                polygon([4, 2, 0, 1], tri_strip=True),
            ],
        }
        nodes = [
            terrain_node(0),
            terrain_node(0, translate={"x": 3.0, "y": 0.0, "z": 0.0}),
        ]

        terrain = extract_welded_terrain(nodes, [model])

        # The second node's local vertex i sits at x = i + 3, which is the first node's
        # vertex i + 3 for i < 3, and new vertices 6, 7 and 8 for i = 3, 4 and 5.
        second_node = {0: 3, 1: 4, 2: 5, 3: 6, 4: 7, 5: 8}
        first_faces = [[5, 3, 1], [5, 1, 0], [5, 0, 2], [4, 2, 0], [2, 1, 0]]
        second_faces = [[second_node[corner] for corner in face] for face in first_faces]
        self.assertEqual(len(terrain["vertices"]), 9)
        self.assertEqual(terrain["faces"], first_faces + second_faces)

    def test_polygon_without_flags_is_an_ordinary_polygon(self):
        for flags in ("missing", None):
            with self.subTest(flags=flags):
                quad = {"vertex_indices": [0, 1, 2, 3]}
                if flags is None:
                    quad["flags"] = None
                model = {"vertices": flat_vertices(4), "polygons": [quad]}

                terrain = extract_welded_terrain([terrain_node(0)], [model])

                self.assertEqual(terrain["faces"], [[0, 1, 2], [0, 2, 3]])

    def test_degenerate_polygons_are_ignored(self):
        model = {
            "vertices": flat_vertices(3),
            "polygons": [polygon([]), polygon([0]), polygon([0, 1])],
        }

        terrain = extract_welded_terrain([terrain_node(0)], [model])

        self.assertEqual(terrain["faces"], [])


if __name__ == "__main__":
    unittest.main()
