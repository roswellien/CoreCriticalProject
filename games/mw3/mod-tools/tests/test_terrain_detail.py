"""Draw-only terrain carving: cliff walls gain depth without opening gaps.

Uses a small authored mesa in the extracted-GameZ JSON shape and a made-up
height field, so no game data is needed.
"""

import math
import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import terrain_detail  # noqa: E402

WALL_TEXTURE = "rock.tif"
GROUND_TEXTURE = "sand.tif"
MATERIALS = [{"Textured": {"texture_index": 0}}, {"Textured": {"texture_index": 1}}]
TEXTURES = [{"name": WALL_TEXTURE}, {"name": GROUND_TEXTURE}]


def terrain_node(name, model_index):
    return {
        "name": name,
        "flags": {"terrain": True, "altitude_surface": True},
        "model_index": model_index,
        "data": {"Object3d": {"transform": "Initial"}},
    }


def quad_model(corners, material_index):
    """One four-corner polygon with texture coordinates spread over the texture."""
    uvs = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
    return {
        "vertices": [{"x": x, "y": y, "z": z} for x, y, z in corners],
        "polygons": [
            {
                "flags": {},
                "priority": 0,
                "vertex_indices": [0, 1, 2, 3],
                "materials": [
                    {
                        "material_index": material_index,
                        "uv_coords": [{"u": u, "v": v} for u, v in uvs],
                    }
                ],
            }
        ],
    }


def mesa():
    """Two 10 m cliff walls meeting at a corner, in different models, under a flat top."""
    south_wall = quad_model([(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0)], 0)
    east_wall = quad_model([(10, 0, 0), (10, 0, 10), (10, 10, 10), (10, 10, 0)], 0)
    top = quad_model([(0, 10, 0), (10, 10, 0), (10, 10, 10), (0, 10, 10)], 1)
    models = [south_wall, east_wall, top]
    nodes = [terrain_node("g1", 0), terrain_node("g2", 1), terrain_node("g3", 2)]
    return nodes, models


def ridged_field():
    """Height that varies across the texture, so carving visibly moves points."""
    size = 16
    values = [
        math.sin(column * 0.8) * math.cos(row * 0.6)
        for row in range(size)
        for column in range(size)
    ]
    return terrain_detail.HeightField(size, size, values)


# Per model name, the polygon flags of the last sidecar read.
carved_flags = {}


def read_sidecar(data):
    """{name: (positions, triangles)} with each triangle as three position indices."""
    assert data[:8] == terrain_detail.SIDECAR_MAGIC
    offset = 8
    (model_count,) = struct.unpack_from("<I", data, offset)
    offset += 4
    models = {}
    carved_flags.clear()
    for _ in range(model_count):
        name = data[offset : offset + 32].rstrip(b"\0").decode("ascii")
        offset += 32
        source_vertices, source_polygons = struct.unpack_from("<II", data, offset)
        offset += 8 + 12 * source_vertices
        packed_size, mesh_size = struct.unpack_from("<II", data, offset)
        offset += 8
        mesh = zlib.decompress(data[offset : offset + packed_size])
        offset += packed_size
        assert len(mesh) == mesh_size
        models[name], carved_flags[name] = read_mesh(mesh, source_polygons)
    assert offset == len(data)
    return models


def read_mesh(mesh, source_polygons):
    """(positions, triangles) and the polygon flags of one inflated mesh."""
    at = 0
    (position_count,) = struct.unpack_from("<I", mesh, at)
    at += 4
    positions = [struct.unpack_from("<3f", mesh, at + 12 * index) for index in range(position_count)]
    at += 12 * position_count
    (normal_count,) = struct.unpack_from("<I", mesh, at)
    at += 4 + 12 * normal_count
    triangles = []
    flags = []
    for _ in range(source_polygons):
        triangle_count, polygon_flags = struct.unpack_from("<II", mesh, at)
        flags.append(polygon_flags)
        at += 8
        for _ in range(triangle_count):
            corners = [struct.unpack_from("<II5f", mesh, at + 28 * k) for k in range(3)]
            triangles.append([corner[0] for corner in corners])
            at += 84
    assert at == len(mesh)
    return (positions, triangles), flags


def build(out_depth=0.4, in_depth=0.8, target_edge=2.0, fields=None):
    nodes, models = mesa()
    if fields is None:
        fields = {WALL_TEXTURE: ridged_field()}
    data, statistics, written, too_large = terrain_detail.build_sidecar(
        nodes, models, MATERIALS, TEXTURES, fields, out_depth, in_depth, target_edge
    )
    return read_sidecar(data), statistics, written, too_large


class TerrainCarvingTests(unittest.TestCase):
    def test_nonfinite_coordinates(self):
        for axis in "xyz":
            nodes, models = mesa()
            models[0]["vertices"][0][axis] = float("nan")
            with self.assertRaisesRegex(ValueError, "coordinate"):
                terrain_detail.build_sidecar(nodes, models, MATERIALS, TEXTURES, {}, 0.5, 0.5, 1.75)
            models[0]["vertices"][0][axis] = float("inf")
            with self.assertRaisesRegex(ValueError, "coordinate"):
                terrain_detail.build_sidecar(nodes, models, MATERIALS, TEXTURES, {}, 0.5, 0.5, 1.75)
            models[0]["vertices"][0][axis] = float("-inf")
            with self.assertRaisesRegex(ValueError, "coordinate"):
                terrain_detail.build_sidecar(nodes, models, MATERIALS, TEXTURES, {}, 0.5, 0.5, 1.75)

    def test_invalid_relief_values(self):
        for value in [0, -1, 1, 513]:
            with self.assertRaises(ValueError):
                terrain_detail.HeightField.from_image("missing.png", value)
            with self.assertRaises(ValueError):
                terrain_detail.load_height_fields(None, [], value)
        for value in [2, 24, 512]:
            self.assertEqual(terrain_detail.load_height_fields(None, [], value), {})

    def test_only_walls_with_a_height_master_are_written(self):
        written_models, statistics, written, too_large = build()
        self.assertEqual(set(written_models), {"g1", "g2"})
        self.assertEqual((written, too_large), (2, 0))
        self.assertGreater(statistics.wall_triangles_out, statistics.wall_triangles_in)

        nothing_carved, _, written, _ = build(fields={})
        self.assertEqual((nothing_carved, written), ({}, 0))

    def test_rock_stands_out_and_recesses_within_separate_limits(self):
        written_models, _, _, _ = build(out_depth=0.4, in_depth=0.8)
        positions, _ = written_models["g1"]
        # The south wall lies in the plane z = 0; carving pushes it along z.
        # Its outward side is the side its drawn triangles face.
        nodes, models = mesa()
        south_wall = models[0]
        first_triangle = terrain_detail.polygon_triangles(south_wall, south_wall["polygons"][0])[0]
        outward_sign = math.copysign(1.0, terrain_detail.outward_normal(*first_triangle)[2])
        outward_offsets = [position[2] * outward_sign for position in positions]
        self.assertLessEqual(max(outward_offsets), 0.4 + 1e-5)
        self.assertGreaterEqual(min(outward_offsets), -0.8 - 1e-5)
        # Recesses go deeper than the outward limit allows, so the two limits differ.
        self.assertLess(min(outward_offsets), -0.4)
        self.assertGreater(max(outward_offsets), 0.05)
        # Carving is horizontal: heights stay on the original wall.
        self.assertTrue(all(-1e-5 <= position[1] <= 10 + 1e-5 for position in positions))

    def test_rim_and_open_borders_stay_on_the_original_edges(self):
        written_models, _, _, _ = build()
        for positions, _ in written_models.values():
            for position in positions:
                on_rim = abs(position[1] - 10) < 1e-5
                on_ground = abs(position[1]) < 1e-5
                if on_rim or on_ground:
                    # On the original edge line: no push away from the wall plane.
                    self.assertTrue(
                        abs(position[2]) < 1e-5 or abs(position[0] - 10) < 1e-5, position
                    )

    def test_walls_in_different_models_meet_without_a_gap(self):
        written_models, _, _, _ = build()

        def open_edge_points_near_shared_corner(name):
            """Points on the refined mesh's open edges near the walls' shared edge x=10, z=0."""
            positions, triangles = written_models[name]
            uses = {}
            for triangle in triangles:
                for k in range(3):
                    edge = tuple(sorted((triangle[k], triangle[(k + 1) % 3])))
                    uses[edge] = uses.get(edge, 0) + 1
            points = set()
            for (first, second), count in uses.items():
                ends = [positions[first], positions[second]]
                near = all(abs(end[0] - 10) < 1.0 and abs(end[2]) < 1.0 for end in ends)
                if count == 1 and near:
                    points.update(ends)
            return points

        south = open_edge_points_near_shared_corner("g1")
        east = open_edge_points_near_shared_corner("g2")
        self.assertGreater(len(south), 2)
        # Bit-identical points on both sides: the two models share every vertex
        # along the edge, so no crack can open between them.
        self.assertEqual(south, east)

    def test_carved_polygons_are_flagged_even_without_new_triangles(self):
        # With a target edge longer than the walls, nothing is cut, but the
        # walls still move: the runtime must still know they are carved.
        written_models, statistics, _, _ = build(target_edge=50.0)
        self.assertEqual(statistics.wall_triangles_out, statistics.wall_triangles_in)
        self.assertEqual(carved_flags["g1"], [terrain_detail.POLYGON_CARVED])
        self.assertEqual(carved_flags["g2"], [terrain_detail.POLYGON_CARVED])

    def test_smaller_target_edge_makes_more_triangles(self):
        _, coarse, _, _ = build(target_edge=4.0)
        _, fine, _, _ = build(target_edge=1.0)
        self.assertGreater(fine.wall_triangles_out, coarse.wall_triangles_out)

    def test_build_with_non_finite_values(self):
        for param in ["out_depth", "in_depth", "target_edge"]:
            with self.subTest(param=param):
                kwargs = {"out_depth": 0.4, "in_depth": 0.8, "target_edge": 2.0, "fields": None}
                kwargs[param] = float("nan")
                with self.assertRaises(ValueError):
                    build(**kwargs)

            with self.subTest(param=param):
                kwargs = {"out_depth": 0.4, "in_depth": 0.8, "target_edge": 2.0, "fields": None}
                kwargs[param] = float("inf")
                with self.assertRaises(ValueError):
                    build(**kwargs)

            with self.subTest(param=param):
                kwargs = {"out_depth": 0.4, "in_depth": 0.8, "target_edge": 2.0, "fields": None}
                kwargs[param] = float("-inf")
                with self.assertRaises(ValueError):
                    build(**kwargs)

    def test_rejects_bad_settings(self):
        with self.assertRaises(ValueError):
            build(in_depth=-1)
        with self.assertRaises(ValueError):
            build(target_edge=0.1)

    def test_height_field_wraps_like_a_repeating_texture(self):
        field = ridged_field()
        self.assertAlmostEqual(field.sample(0.3, 0.7), field.sample(1.3, -0.3), places=9)



class OperationTextureTests(unittest.TestCase):
    """Each operation world carves its own natural rock and nothing built."""

    def write_masters(self, directory, stems):
        from PIL import Image

        for stem in stems:
            Image.new("L", (8, 8), 128).save(Path(directory) / f"{stem}-height-master.png")

    def test_each_operation_world_has_a_rock_list(self):
        self.assertEqual(
            sorted(terrain_detail.OPERATION_TEXTURES), ["c1", "c2", "c3", "c4", "c4b"]
        )
        self.assertIn("txtrim01", terrain_detail.carved_texture_patterns("c1"))
        self.assertIn("txwall*", terrain_detail.carved_texture_patterns("c1"))
        self.assertIn("wallface01", terrain_detail.carved_texture_patterns("c3"))

    def test_explicit_textures_replace_the_operation_list(self):
        self.assertEqual(terrain_detail.carved_texture_patterns("c2", ["gwall*"]), ("gwall*",))

    def test_unknown_operation_is_refused(self):
        with self.assertRaises(ValueError):
            terrain_detail.carved_texture_patterns("c9")

    def test_only_the_operation_rock_gets_a_height_field(self):
        import tempfile

        with tempfile.TemporaryDirectory() as directory:
            # c1's trims and cliffs carve; a concrete wall with a master stays flat.
            self.write_masters(directory, ["txtrim02", "txwall03", "c1conc01"])
            fields = terrain_detail.load_height_fields(
                directory,
                ["txtrim02.tif", "txwall03.tif", "c1conc01.tif", "cave01.tif"],
                patterns=terrain_detail.carved_texture_patterns("c1"),
            )
            self.assertEqual(sorted(fields), ["txtrim02.tif", "txwall03.tif"])

    def test_operation_option_selects_the_list(self):
        import tempfile

        with tempfile.TemporaryDirectory() as directory:
            self.write_masters(directory, ["cave01", "txwall01"])
            fields = terrain_detail.load_height_fields(
                directory,
                ["cave01.tif", "txwall01.tif"],
                patterns=terrain_detail.carved_texture_patterns("c2"),
            )
            self.assertEqual(sorted(fields), ["cave01.tif"])


if __name__ == "__main__":
    unittest.main()
