"""Draw-only terrain carving: cliff walls gain depth without opening gaps.

Uses a small authored mesa in the extracted-GameZ JSON shape and a made-up
height field, so no game data is needed.
"""

import math
import struct
import sys
import unittest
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
    values = [math.sin(column * 0.8) * math.cos(row * 0.6) for row in range(size) for column in range(size)]
    return terrain_detail.HeightField(size, size, values)


# Per model name, the polygon flags, height image indices and corners of the
# last sidecar read, and the height images by texture name.
carved_flags = {}
polygon_images = {}
model_details = {}
height_images = {}


def read_sidecar(data):
    """{name: (positions, triangles)} with each triangle as three position indices."""
    assert data[:8] == terrain_detail.SIDECAR_MAGIC
    offset = 8
    height_images.clear()
    (image_count,) = struct.unpack_from("<I", data, offset)
    offset += 4
    for _ in range(image_count):
        name = data[offset : offset + 32].rstrip(b"\0").decode("ascii")
        width, height = struct.unpack_from("<II", data, offset + 32)
        offset += 40
        height_images[name] = (width, height, data[offset : offset + width * height])
        offset += width * height
    (model_count,) = struct.unpack_from("<I", data, offset)
    offset += 4
    models = {}
    carved_flags.clear()
    polygon_images.clear()
    model_details.clear()
    for _ in range(model_count):
        name = data[offset : offset + 32].rstrip(b"\0").decode("ascii")
        offset += 32
        source_vertices, source_polygons = struct.unpack_from("<II", data, offset)
        offset += 8 + 12 * source_vertices
        (position_count,) = struct.unpack_from("<I", data, offset)
        offset += 4
        positions = [
            struct.unpack_from("<3f", data, offset + 12 * index) for index in range(position_count)
        ]
        offset += 12 * position_count
        (normal_count,) = struct.unpack_from("<I", data, offset)
        offset += 4
        normals = [
            struct.unpack_from("<3f", data, offset + 12 * index) for index in range(normal_count)
        ]
        offset += 12 * normal_count
        triangles = []
        flags = []
        images = []
        corners_by_polygon = []
        for _ in range(source_polygons):
            triangle_count, polygon_flags, image = struct.unpack_from("<IIi", data, offset)
            flags.append(polygon_flags)
            images.append(image)
            offset += 12
            polygon_corners = []
            for _ in range(triangle_count):
                corners = [struct.unpack_from("<II5f", data, offset + 28 * k) for k in range(3)]
                triangles.append([corner[0] for corner in corners])
                polygon_corners.append(corners)
                offset += 84
            corners_by_polygon.append(polygon_corners)
        models[name] = (positions, triangles)
        carved_flags[name] = flags
        polygon_images[name] = images
        model_details[name] = (positions, normals, corners_by_polygon)
    assert offset == len(data)
    return models


def build(out_depth=0.4, in_depth=0.8, target_edge=2.0, fields=None):
    nodes, models = mesa()
    if fields is None:
        fields = {WALL_TEXTURE: ridged_field()}
    data, statistics, written, too_large = terrain_detail.build_sidecar(
        nodes, models, MATERIALS, TEXTURES, fields, out_depth, in_depth, target_edge
    )
    return read_sidecar(data), statistics, written, too_large


class TerrainCarvingTests(unittest.TestCase):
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

    def test_rejects_bad_settings(self):
        with self.assertRaises(ValueError):
            build(in_depth=-1)
        with self.assertRaises(ValueError):
            build(target_edge=0.1)

    def test_without_ground_fields_the_sidecar_has_no_height_images(self):
        build()
        self.assertEqual(height_images, {})
        self.assertTrue(
            all(image == terrain_detail.NO_HEIGHT_IMAGE for image in polygon_images["g1"])
        )

    def test_height_field_wraps_like_a_repeating_texture(self):
        field = ridged_field()
        self.assertAlmostEqual(field.sample(0.3, 0.7), field.sample(1.3, -0.3), places=9)


def ground_quad(x0, z0, size, uv_offset=(0.0, 0.0)):
    """A flat square of ground at y = 0, mapped one texture repeat per 32 m."""
    corners = [(x0, 0, z0), (x0 + size, 0, z0), (x0 + size, 0, z0 + size), (x0, 0, z0 + size)]
    model = quad_model(corners, 1)
    model["polygons"][0]["materials"][0]["uv_coords"] = [
        {"u": x / 32.0 + uv_offset[0], "v": z / 32.0 + uv_offset[1]} for x, _, z in corners
    ]
    return model


def ground_scene(second_offset=(0.0, 0.0)):
    """Two 64 m squares of ground in two models, sharing the edge x = 64."""
    models = [ground_quad(0, 0, 64), ground_quad(64, 0, 64, second_offset)]
    nodes = [terrain_node("g4", 0), terrain_node("g5", 1)]
    return nodes, models


def build_ground(second_offset=(0.0, 0.0), patch_edge=16.0, extra=None):
    nodes, models = ground_scene(second_offset)
    if extra is not None:
        extra_nodes, extra_models = extra
        for node in extra_nodes:
            node["model_index"] += len(models)
        nodes += extra_nodes
        models += extra_models
    ground_fields = {GROUND_TEXTURE: ridged_field()}
    data, statistics, written, _ = terrain_detail.build_sidecar(
        nodes, models, MATERIALS, TEXTURES, {}, 0.5, 0.5, 2.0, ground_fields, patch_edge
    )
    return read_sidecar(data), statistics, written


def corner_records(name):
    """(position, normal length) of every corner the model's patches use."""
    positions, normals, corners_by_polygon = model_details[name]
    records = set()
    for polygon in corners_by_polygon:
        for triangle in polygon:
            for corner in triangle:
                normal = normals[corner[1]]
                length = math.sqrt(sum(value * value for value in normal))
                records.add((positions[corner[0]], round(length, 3)))
    return records


class GroundPatchTests(unittest.TestCase):
    def test_ground_is_cut_into_flagged_flat_patches(self):
        written_models, statistics, written = build_ground()
        self.assertEqual(written, 2)
        self.assertEqual(set(height_images), {GROUND_TEXTURE})
        width, height, pixels = height_images[GROUND_TEXTURE]
        self.assertEqual((width, height, len(pixels)), (16, 16, 256))
        self.assertEqual(carved_flags["g4"], [terrain_detail.POLYGON_GROUND_PATCHES])
        self.assertEqual(polygon_images["g4"], [0])
        positions, triangles = written_models["g4"]
        # Each square's two triangles are cut until no edge exceeds 16 m, and
        # nothing leaves the ground plane: the GPU does the displacing.
        self.assertGreater(len(triangles), 16)
        self.assertEqual(statistics.ground.triangles_in, 4)
        for triangle in triangles:
            for k in range(3):
                start, end = positions[triangle[k]], positions[triangle[(k + 1) % 3]]
                self.assertLessEqual(math.dist(start, end), 16.0 + 1e-4)
        self.assertTrue(all(position[1] == 0.0 for position in positions))

    def test_shared_edge_points_are_identical_in_both_models(self):
        build_ground()
        on_edge_g4 = {record for record in corner_records("g4") if record[0][0] == 64.0}
        on_edge_g5 = {record for record in corner_records("g5") if record[0][0] == 64.0}
        # Same points, same "may move" bit: the GPU gets identical inputs on both sides.
        self.assertEqual(on_edge_g4, on_edge_g5)
        self.assertEqual(len(on_edge_g4), 5)
        inner = {record for record in on_edge_g4 if 0.0 < record[0][2] < 64.0}
        self.assertEqual({length for _, length in inner}, {terrain_detail.MOVABLE_NORMAL_LENGTH})

    def test_open_borders_and_their_corners_stay(self):
        build_ground()
        for position, length in corner_records("g4"):
            on_border = position[0] == 0.0 or position[2] in (0.0, 64.0)
            if on_border:
                self.assertEqual(length, 1.0, position)
            elif 0.0 < position[0] < 64.0:
                self.assertEqual(length, terrain_detail.MOVABLE_NORMAL_LENGTH, position)

    def test_texture_seams_stay_even_whole_repeats(self):
        build_ground(second_offset=(0.25, 0.0))
        seam = {record for record in corner_records("g4") if record[0][0] == 64.0}
        self.assertEqual({length for _, length in seam}, {1.0})

        # A whole number of repeats apart samples the same texels in exact
        # arithmetic, but not bit for bit on the GPU, so it stays too.
        build_ground(second_offset=(1.0, -2.0))
        repeat = {record for record in corner_records("g4") if record[0][0] == 64.0}
        self.assertEqual({length for _, length in repeat}, {1.0})

    def test_edges_shared_with_other_terrain_stay(self):
        # A rock face rising from the ground's x = 128 edge, left original
        # (no wall height field), so that edge must not move.
        rock = quad_model([(128, 0, 0), (128, 0, 64), (128, 10, 64), (128, 10, 0)], 0)
        build_ground(extra=([terrain_node("g6", 0)], [rock]))
        far_edge = {record for record in corner_records("g5") if record[0][0] == 128.0}
        self.assertTrue(far_edge)
        self.assertEqual({length for _, length in far_edge}, {1.0})

    def test_rejects_tiny_patches(self):
        with self.assertRaises(ValueError):
            build_ground(patch_edge=0.5)


if __name__ == "__main__":
    unittest.main()
