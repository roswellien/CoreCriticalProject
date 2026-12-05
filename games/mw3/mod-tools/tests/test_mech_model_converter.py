"""MIT, synthetic fixtures only. No Blender, game installation or donor media.

Set MW3_CONVERTER_READER to mw3prepared_checks for the native-reader round trip.
The same generated files are exercised by the Python and native assertions.
"""

import copy
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from mech_model_converter import ConversionError, convert, core
from mech_model_converter.data import identity, inverse, normal, normalization, point
from mech_model_converter.glb import Glb


def fixture():
    controls = [
        "hip",
        "torso",
        "larm",
        "rarm",
        "lhand",
        "rhand",
        "lthigh",
        "rthigh",
        "lcalf",
        "rcalf",
        "lfoot",
        "rfoot",
    ]
    bones = []
    for index, (label, control) in enumerate(zip(core.REQUIRED_BONES, controls)):
        rest = identity()
        rest[11] = 1.8 if "Torso" in label else 1.2
        if label.startswith("Thigh"):
            rest[11] = 1
        if label.startswith("Calf"):
            rest[11] = 0.5
        if label.startswith("Foot"):
            rest[11] = 0
        rest[7] = 0.25 if "Left" in label else -0.25
        bones.append(
            {"name": label, "control": control, "parent": -1 if index == 0 else 0, "rest": rest}
        )
    vertices = [
        {"position": p, "normal": [1, 0, 0], "uv": uv, "weights": [["artist_hip", 1]]}
        for p, uv in zip(([0, 0, 0], [1, 0, 2], [0, 1, 0]), ([0, 0], [1, 0], [0, 1]))
    ]
    scene = {
        "version": 1,
        "objects": [{"name": "armor", "material": "paint", "vertices": vertices}],
    }
    part = {"groups": {"artist_hip": "Pelvis"}, "visibility": {"hip": "hip"}}
    lod = {
        "source": "scene.json",
        "parts": {"armor": part},
        "controls": controls,
        "emitters": list(controls),
    }
    project = {
        "version": 1,
        "model": "walker",
        "motion_donor": "orion",
        "target_height": 2,
        "donor_height": 2,
        "normalization": {"axes": ["+X", "+Y", "+Z"], "units": 1, "offset": [0, 0, 0]},
        "rig": {
            "bones": bones,
            "references": [{"name": c, "rest": identity()} for c in controls],
            "hip_drop": 0.5,
            "walk_x": [0, 0],
            "walk_z": [0, 0],
            "ground_reference": True,
        },
        "lods": [copy.deepcopy(lod), copy.deepcopy(lod)],
        "materials": {"paint": {"color": [0.2, 0.5, 1]}},
    }
    return project, scene


def glb_bytes(document, binary):
    document = copy.deepcopy(document)
    document["buffers"] = [{"byteLength": len(binary)}]
    text = json.dumps(document).encode()
    text += b" " * (-len(text) % 4)
    binary += b"\0" * (-len(binary) % 4)
    return (
        struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(binary))
        + struct.pack("<II", len(text), 0x4E4F534A)
        + text
        + struct.pack("<II", len(binary), 0x004E4942)
        + binary
    )


def glb_fixture():
    binary = bytearray()
    views, accessors = [], []

    def attribute(rows, kind, width, component=5126):
        fmt = "f" if component == 5126 else "B"
        start = len(binary)
        for row in rows:
            binary.extend(struct.pack("<" + fmt * width, *row))
        views.append({"buffer": 0, "byteOffset": start, "byteLength": len(binary) - start})
        accessors.append(
            {
                "bufferView": len(views) - 1,
                "componentType": component,
                "count": len(rows),
                "type": kind,
            }
        )
        return len(accessors) - 1

    positions = attribute([[0, 0, 0], [1, 0, 2], [0, 1, 0]], "VEC3", 3)
    normals = attribute([[1, 0, 0]] * 3, "VEC3", 3)
    uv = attribute([[0, 0], [1, 0], [0, 1]], "VEC2", 2)
    joints = attribute([[0, 0, 0, 0]] * 3, "VEC4", 4, 5121)
    weights = attribute([[1, 0, 0, 0]] * 3, "VEC4", 4)
    document = {
        "asset": {"version": "2.0"},
        "scenes": [{"nodes": [0, 1]}],
        "nodes": [{"name": "armor", "mesh": 0, "skin": 0}, {"name": "artist_hip"}],
        "skins": [{"joints": [1]}],
        "materials": [{"name": "paint"}],
        "meshes": [
            {
                "primitives": [
                    {
                        "attributes": {
                            "POSITION": positions,
                            "NORMAL": normals,
                            "TEXCOORD_0": uv,
                            "JOINTS_0": joints,
                            "WEIGHTS_0": weights,
                        },
                        "material": 0,
                    }
                ]
            }
        ],
        "bufferViews": views,
        "accessors": accessors,
    }
    return document, bytes(binary)


class ConverterTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project, self.scene = fixture()

    def write(self):
        (self.root / "project.json").write_text(json.dumps(self.project))
        (self.root / "scene.json").write_text(json.dumps(self.scene))

    def run_conversion(self, output="output"):
        self.write()
        return convert(self.root / "project.json", self.root / output)

    def test_coordinate_transform_and_rigid_binding(self):
        config = {"axes": ["-Z", "-X", "+Y"], "units": 2, "offset": [1, 2, 3]}
        transform = normalization(config)
        self.assertEqual(point(transform, [4, 5, 6]), [-11, -6, 13])
        self.assertEqual(normal(transform, [0, 1, 0], "test"), [0, 0, 1])
        self.assertEqual(point(inverse(transform), point(transform, [4, 5, 6])), [4, 5, 6])
        self.run_conversion()
        raw = (self.root / "output/walker-lod0.bwmesh").read_bytes()
        start = (
            64
            + len(self.project["rig"]["bones"]) * 196
            + len(self.project["rig"]["references"]) * 160
        )
        self.assertEqual(struct.unpack_from("<III", raw, start + 64), (0xFFFFFFFF, 3, 0xFFFFFFFF))
        vertex = struct.unpack_from("<8f", raw, start + 76)
        self.assertAlmostEqual(vertex[2], -1.2, places=6)
        self.assertEqual(struct.unpack_from("<3I", raw, start + 76 + 96), (0, 0, 0))

    def test_lods_determinism_and_atomic_failure(self):
        first = self.run_conversion("first")
        second = self.run_conversion("second")
        self.assertEqual(first, second)
        for file in (self.root / "first").iterdir():
            self.assertEqual(file.read_bytes(), (self.root / "second" / file.name).read_bytes())
        self.project["lods"][1]["source"] = "missing.json"
        with self.assertRaisesRegex(ConversionError, "LOD 1"):
            self.run_conversion("broken")
        self.assertFalse((self.root / "broken").exists())
        self.assertEqual(len(first["lods"]), 2)

    def test_glb_skin_and_column_major_matrix(self):
        document, binary = glb_fixture()
        transform = identity()
        transform[3] = 3
        document["nodes"][0]["matrix"] = [transform[c * 4 + r] for r in range(4) for c in range(4)]
        path = self.root / "scene.glb"
        path.write_bytes(glb_bytes(document, binary))
        scene = Glb(path).scene()
        self.assertEqual(scene["objects"][0]["vertices"][0]["position"], [3, 0, 0])
        self.assertEqual(scene["objects"][0]["vertices"][0]["weights"], [["artist_hip", 1]])
        self.assertEqual(scene["objects"][0]["vertices"][0]["uv"], [0, 1])
        document["nodes"][0].pop("matrix")
        path.write_bytes(glb_bytes(document, binary))
        self.project["lods"][0]["source"] = "scene.glb"
        self.project["lods"][1]["source"] = "scene.glb"
        self.assertEqual(self.run_conversion()["lods"][0]["triangles"], 1)

    def test_project_and_geometry_refusals(self):
        # One table shares the setup while each row names a distinct refusal.
        cases = [
            (
                "group type",
                lambda p, s: p["lods"][0]["parts"]["armor"].update(groups=[]),
                "groups must be an object",
            ),
            ("huge number", lambda p, s: p["rig"].update(hip_drop=10**400), "finite number"),
            (
                "Blender selectors",
                lambda p, s: p["lods"][0].update(collection="armor"),
                "require a Blender source",
            ),
            (
                "intermediate selection",
                lambda p, s: p["lods"][0].update(objects=["other"]),
                "object selection differs",
            ),
            ("version", lambda p, s: p.update(version=2), "version"),
            ("bool version", lambda p, s: p.update(version=True), "version"),
            ("unknown field", lambda p, s: p.update(surprise=1), "unknown"),
            ("identity", lambda p, s: p.update(model="../escape"), "identifier"),
            ("missing lod", lambda p, s: p["lods"].pop(), "LOD 0"),
            ("height", lambda p, s: p.update(target_height=20), "donor"),
            ("actual scale", lambda p, s: p.update(target_height=3), "wrong scale"),
            ("axes", lambda p, s: p["normalization"].update(axes=["+X", "+X", "+Z"]), "axis"),
            ("units", lambda p, s: p["normalization"].update(units=0), "positive"),
            ("required bone", lambda p, s: p["rig"]["bones"].pop(), "required"),
            ("required reference", lambda p, s: p["rig"]["references"].pop(), "required"),
            (
                "duplicate bone",
                lambda p, s: p["rig"]["bones"][1].update(name="Pelvis"),
                "duplicate",
            ),
            (
                "duplicate ref",
                lambda p, s: p["rig"]["references"].append(p["rig"]["references"][0]),
                "duplicate",
            ),
            ("bone parent", lambda p, s: p["rig"]["bones"][0].update(parent=0), "parent"),
            ("affine", lambda p, s: p["rig"]["bones"][0]["rest"].__setitem__(15, 0), "affine"),
            ("singular", lambda p, s: p["rig"]["bones"][0]["rest"].__setitem__(0, 0), "singular"),
            ("rest axes", lambda p, s: p["rig"]["bones"][8]["rest"].__setitem__(11, 2), "axes"),
            (
                "control",
                lambda p, s: p["rig"]["bones"][0].update(control="unknown"),
                "unknown control reference",
            ),
            ("drop", lambda p, s: p["rig"].update(hip_drop=-1), "hip_drop"),
            ("ground", lambda p, s: p["rig"].update(ground_reference=1), "Boolean"),
            ("walk ref", lambda p, s: p["rig"].update(walk_x=[0]), "numbers"),
            (
                "unmapped part",
                lambda p, s: s["objects"][0].update(name="unmapped"),
                "unmapped part",
            ),
            (
                "missing part",
                lambda p, s: p["lods"][0]["parts"].update(
                    extra=copy.deepcopy(p["lods"][0]["parts"]["armor"])
                ),
                "missing",
            ),
            (
                "mapping",
                lambda p, s: p["lods"][0]["parts"]["armor"]["groups"].update(artist_hip="bad"),
                "unmapped canonical",
            ),
            (
                "both bindings",
                lambda p, s: p["lods"][0]["parts"]["armor"].update(bone="Pelvis"),
                "exclusively",
            ),
            (
                "visibility",
                lambda p, s: p["lods"][0]["parts"]["armor"]["visibility"].update(hip="absent"),
                "visibility",
            ),
            (
                "missing visibility",
                lambda p, s: p["lods"][0]["parts"]["armor"].update(visibility={}),
                "visibility",
            ),
            (
                "ambiguous controls",
                lambda p, s: p["lods"][0]["controls"].append("hip"),
                "ambiguous",
            ),
            (
                "missing reference control",
                lambda p, s: p["lods"][0]["controls"].remove("hip"),
                "reference",
            ),
            ("unknown emitter", lambda p, s: p["lods"][0]["emitters"].append("absent"), "emitter"),
            (
                "ambiguous objects",
                lambda p, s: p["lods"][0].update(objects=["armor", "armor"]),
                "ambiguous",
            ),
            (
                "unmapped material",
                lambda p, s: s["objects"][0].update(material="missing"),
                "material",
            ),
            ("material input", lambda p, s: p["materials"]["paint"].update(roughness=1), "unknown"),
            (
                "material choice",
                lambda p, s: p["materials"]["paint"].update(image="paint.png"),
                "choose",
            ),
            ("color range", lambda p, s: p["materials"]["paint"].update(color=[2, 0, 0]), "0–1"),
            ("empty lod", lambda p, s: s.update(objects=[]), "missing LOD"),
            ("corners", lambda p, s: s["objects"][0]["vertices"].pop(), "triangle corners"),
            (
                "zero normal",
                lambda p, s: s["objects"][0]["vertices"][0].update(normal=[0, 0, 0]),
                "normal",
            ),
            (
                "nonfinite",
                lambda p, s: s["objects"][0]["vertices"][0].update(position=[float("nan"), 0, 0]),
                "finite",
            ),
            (
                "float overflow",
                lambda p, s: s["objects"][0]["vertices"][0].update(uv=[1e100, 0]),
                "float32",
            ),
            (
                "missing binding",
                lambda p, s: s["objects"][0]["vertices"][0].update(weights=[]),
                "missing rigid",
            ),
            (
                "group missing",
                lambda p, s: s["objects"][0]["vertices"][0].update(weights=[["unknown", 1]]),
                "unmapped group",
            ),
            (
                "multi weight",
                lambda p, s: s["objects"][0]["vertices"][0].update(
                    weights=[["artist_hip", 0.5], ["other", 0.5]]
                ),
                "multi-weight",
            ),
            (
                "partial weight",
                lambda p, s: s["objects"][0]["vertices"][0].update(weights=[["artist_hip", 0.9]]),
                "must be one",
            ),
            (
                "negative weight",
                lambda p, s: s["objects"][0]["vertices"][0].update(weights=[["artist_hip", -1]]),
                "weight",
            ),
            (
                "blend without blender",
                lambda p, s: p["lods"][0].update(source="model.blend"),
                "blender",
            ),
            (
                "unsupported extension",
                lambda p, s: p["lods"][0].update(source="model.fbx"),
                "unsupported input",
            ),
            (
                "source shader",
                lambda p, s: p["materials"].update(paint={"source_base_color": True}),
                "requires a GLB",
            ),
            (
                "height tolerance",
                lambda p, s: p["lods"][0].update(height_tolerance=0.5),
                "height_tolerance",
            ),
            (
                "bad output name",
                lambda p, s: p["materials"]["paint"].update(output_name="../paint"),
                "safe ASCII",
            ),
            (
                "duplicate output name",
                lambda p, s: p["materials"].update(
                    other={"color": [0, 0, 0], "output_name": "paint"}
                ),
                "duplicate output",
            ),
            (
                "armature matrix",
                lambda p, s: p["lods"][0].update(armature_world=identity()),
                "requires armature",
            ),
            ("triangle policy", lambda p, s: p.update(triangle_owner="largest"), "triangle_owner"),
            (
                "safe bone name",
                lambda p, s: p["rig"]["bones"][0].update(name="a/../b"),
                "safe ASCII",
            ),
        ]
        for label, change, message in cases:
            with self.subTest(label=label):
                self.project, self.scene = fixture()
                change(self.project, self.scene)
                with self.assertRaisesRegex(ConversionError, message):
                    self.run_conversion()
                self.assertFalse((self.root / "output").exists())

    def test_glb_refusals(self):
        cases = [
            (
                "extension",
                lambda d: d.update(extensionsRequired=["KHR_draco_mesh_compression"]),
                "extensions",
            ),
            ("cycle", lambda d: d["nodes"][0].update(children=[0]), "cycle"),
            ("shared node", lambda d: d["scenes"][0]["nodes"].append(0), "shared"),
            (
                "duplicate object",
                lambda d: (
                    d["nodes"].append({"name": "armor", "mesh": 0, "skin": 0}),
                    d["scenes"][0]["nodes"].append(2),
                ),
                "ambiguous",
            ),
            ("sparse", lambda d: d["accessors"][0].update(sparse={"count": 1}), "sparse"),
            ("truncated accessor", lambda d: d["accessors"][0].update(count=100), "bounds"),
            (
                "negative offset",
                lambda d: d["bufferViews"][0].update(byteOffset=-1),
                "bufferView: out of bounds",
            ),
            (
                "extra weights",
                lambda d: d["meshes"][0]["primitives"][0]["attributes"].update(WEIGHTS_1=4),
                "extra skin",
            ),
            ("morph", lambda d: d["meshes"][0]["primitives"][0].update(targets=[{}]), "triangles"),
            ("mode", lambda d: d["meshes"][0]["primitives"][0].update(mode=1), "triangles"),
            (
                "no normal",
                lambda d: d["meshes"][0]["primitives"][0]["attributes"].pop("NORMAL"),
                "normal",
            ),
            (
                "posed skin",
                lambda d: (
                    d["skins"][0].update(inverseBindMatrices=5),
                    d["nodes"][1].update(translation=[1, 0, 0]),
                ),
                "posed/inconsistent",
            ),
            ("negative mesh", lambda d: d["nodes"][0].update(mesh=-1), "index"),
            (
                "matrix TRS",
                lambda d: d["nodes"][0].update(matrix=identity(), translation=[1, 0, 0]),
                "conflict",
            ),
            (
                "bad quaternion",
                lambda d: d["nodes"][0].update(rotation=[0, 0, 0, 2]),
                "unit length",
            ),
            ("external buffer", lambda d: d.update(buffers=[{"uri": "other.bin"}]), "embedded"),
            ("bad component", lambda d: d["accessors"][0].update(componentType=5120), "component"),
            ("normalized float", lambda d: d["accessors"][0].update(normalized=True), "normalized"),
            (
                "node extension",
                lambda d: d["nodes"][0].update(extensions={"something": {}}),
                "node inputs",
            ),
            ("mesh morph", lambda d: d["meshes"][0].update(weights=[1]), "morph"),
        ]
        for label, change, message in cases:
            with self.subTest(label=label):
                document, binary = glb_fixture()
                change(document)
                if label == "posed skin":
                    document["bufferViews"].append(
                        {"buffer": 0, "byteOffset": len(binary), "byteLength": 64}
                    )
                    document["accessors"].append(
                        {"bufferView": 5, "componentType": 5126, "count": 1, "type": "MAT4"}
                    )
                    binary += struct.pack("<16f", *identity())
                path = self.root / "scene.glb"
                encoded = glb_bytes(document, binary)
                if label == "external buffer":
                    document["buffers"] = [{"byteLength": len(binary), "uri": "other.bin"}]
                    text = json.dumps(document).encode()
                    text += b" " * (-len(text) % 4)
                    encoded = (
                        struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(binary))
                        + struct.pack("<II", len(text), 0x4E4F534A)
                        + text
                        + struct.pack("<II", len(binary), 0x004E4942)
                        + binary
                    )
                path.write_bytes(encoded)
                with self.assertRaisesRegex((ConversionError, ValueError), message):
                    Glb(path).scene()
        path.write_bytes(b"glTF")
        with self.assertRaisesRegex(ConversionError, "truncated"):
            Glb(path)

    def test_materials_and_texture_pixels(self):
        from PIL import Image

        image = Image.new("RGB", (2, 2), (255, 128, 0))
        image.putpixel((0, 0), (0, 0, 255))
        image.save(self.root / "color.png")
        self.project["materials"]["paint"] = {"image": "color.png"}
        self.run_conversion()
        raw = (self.root / "output/walker-lod0.bwtex").read_bytes()
        self.assertEqual(struct.unpack_from("<II", raw, 52), (2, 2))
        self.assertEqual(struct.unpack_from("<4H", raw, 68), (0xFC00, 0xFC00, 0x001F, 0xFC00))
        Image.new("RGBA", (1, 1), (1, 2, 3, 20)).save(self.root / "alpha.png")
        self.project["materials"]["paint"] = {"image": "alpha.png"}
        with self.assertRaisesRegex(ConversionError, "alpha"):
            self.run_conversion("alpha")
        Image.new("RGB", (4097, 1)).save(self.root / "wide.png")
        self.project["materials"]["paint"] = {"image": "wide.png"}
        with self.assertRaisesRegex(ConversionError, "dimensions"):
            self.run_conversion("wide")
        document, binary = glb_fixture()
        document["materials"][0]["alphaMode"] = "BLEND"
        path = self.root / "color.glb"
        path.write_bytes(glb_bytes(document, binary))
        with self.assertRaisesRegex(ConversionError, "alpha"):
            Glb(path).base_color("paint")
        document["materials"][0] = {"name": "paint", "normalTexture": {"index": 0}}
        path.write_bytes(glb_bytes(document, binary))
        with self.assertRaisesRegex(ConversionError, "unknown"):
            Glb(path).base_color("paint")
        document, binary = glb_fixture()
        document["materials"][0]["pbrMetallicRoughness"] = {"baseColorFactor": [0.5, 0.5, 0.5, 1]}
        (self.root / "linear.glb").write_bytes(glb_bytes(document, binary))
        self.project["materials"]["paint"] = {"source_base_color": True}
        for config in self.project["lods"]:
            config["source"] = "linear.glb"
        self.run_conversion("linear-factor")
        encoded = (self.root / "linear-factor/walker-lod0.bwtex").read_bytes()
        self.assertEqual(struct.unpack_from("<H", encoded, 68)[0], 0xBDF7)
        from io import BytesIO

        pixels = BytesIO()
        Image.new("RGB", (1, 1), (255, 128, 0)).save(pixels, format="PNG")
        png = pixels.getvalue()
        document["bufferViews"].append(
            {"buffer": 0, "byteOffset": len(binary), "byteLength": len(png)}
        )
        document["images"] = [{"bufferView": 5, "mimeType": "image/png"}]
        document["textures"] = [{"source": 0}]
        document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        (self.root / "linear.glb").write_bytes(glb_bytes(document, binary + png))
        self.run_conversion("linear-texture")
        encoded = (self.root / "linear-texture/walker-lod0.bwtex").read_bytes()
        self.assertEqual(struct.unpack_from("<H", encoded, 68)[0], 0xBAE0)
        cases = [
            ("material alpha", {"alphaMode": "MASK"}, "alpha unsupported"),
            ("procedural input", {"emissiveFactor": [1, 1, 1]}, "unknown field"),
            (
                "PBR input",
                {"pbrMetallicRoughness": {"metallicRoughnessTexture": {"index": 0}}},
                "unknown field",
            ),
            (
                "factor alpha",
                {"pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 0.5]}},
                "color/alpha",
            ),
            (
                "UV set",
                {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0, "texCoord": 1}}},
                "UV0",
            ),
            (
                "texture transform",
                {
                    "pbrMetallicRoughness": {
                        "baseColorTexture": {
                            "index": 0,
                            "extensions": {"KHR_texture_transform": {}},
                        }
                    }
                },
                "unknown field",
            ),
            (
                "texture extension",
                {"texture": {"extensions": {"unsupported": {}}}},
                "texture extensions",
            ),
            ("clamp sampler", {"sampler": {"wrapS": 33071}}, "repeating"),
            ("external image", {"image": {"uri": "image.png"}}, "embedded PNG/JPEG"),
            ("image type", {"image": {"mimeType": "image/webp"}}, "embedded PNG/JPEG"),
        ]
        for label, change, message in cases:
            with self.subTest(label=label):
                document, binary = glb_fixture()
                document["textures"] = [{"source": 0, "sampler": 0}]
                document["samplers"] = [{}]
                document["images"] = [{"bufferView": 0, "mimeType": "image/png"}]
                material = {
                    "name": "paint",
                    "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}},
                }
                for key, value in change.items():
                    if key in ("image", "texture", "sampler"):
                        document[
                            {"image": "images", "texture": "textures", "sampler": "samplers"}[key]
                        ][0].update(value)
                    else:
                        material[key] = value
                document["materials"][0] = material
                path.write_bytes(glb_bytes(document, binary))
                with self.assertRaisesRegex(ConversionError, message):
                    Glb(path).base_color("paint")

    def test_batch_splitting_and_limits(self):
        self.scene["objects"][0]["vertices"] *= 20001
        report = self.run_conversion()
        self.assertEqual([b["corners"] for b in report["lods"][0]["bindings"]], [60000, 3])
        self.assertEqual(report["lods"][0]["triangles"], 20001)
        original = core.MAX_BATCHES
        try:
            core.MAX_BATCHES = 1
            with self.assertRaisesRegex(ConversionError, "batch limit"):
                self.run_conversion("limit")
        finally:
            core.MAX_BATCHES = original

    def test_ownership_and_reflected_winding(self):
        self.project["lods"][0]["parts"]["armor"]["groups"]["other"] = "Torso_Twist"
        self.scene["objects"][0]["vertices"][0]["weights"] = [["other", 1]]
        with self.assertRaisesRegex(ConversionError, "ambiguous part ownership"):
            self.run_conversion()
        self.project["triangle_owner"] = "majority"
        self.project["lods"][1] = copy.deepcopy(self.project["lods"][0])
        self.assertTrue(self.run_conversion()["lods"][0]["warnings"])
        self.project, self.scene = fixture()
        self.project["normalization"]["axes"][0] = "-X"
        self.run_conversion("reflected")
        raw = (self.root / "reflected/walker-lod0.bwmesh").read_bytes()
        start = 64 + 12 * 196 + 12 * 160 + 76
        self.assertEqual(struct.unpack_from("<2f", raw, start + 32)[0:2], (0, 1.25))

    def test_duplicate_keys_and_existing_output(self):
        self.run_conversion()
        with self.assertRaisesRegex(ConversionError, "already exists"):
            self.run_conversion()
        (self.root / "project.json").write_text('{"version":1,"version":1}')
        with self.assertRaisesRegex(ConversionError, "duplicate JSON"):
            convert(self.root / "project.json", self.root / "dup")

    @unittest.skipUnless(
        os.environ.get("MW3_CONVERTER_BLENDER"), "set MW3_CONVERTER_BLENDER for Blender extraction"
    )
    def test_blender_extraction_and_refusals(self):
        blender = os.environ["MW3_CONVERTER_BLENDER"]
        script = self.root / "scene.py"
        script.write_text("""import bpy
from pathlib import Path
bpy.ops.wm.read_factory_settings(use_empty=True)
mesh=bpy.data.meshes.new('armor');mesh.from_pydata([(0,0,0),(1,0,2),(0,1,0)],[],[(0,1,2)])
obj=bpy.data.objects.new('armor',mesh);bpy.context.collection.objects.link(obj)
mesh.uv_layers.new();mesh.materials.append(bpy.data.materials.new('paint'))
bpy.ops.wm.save_as_mainfile(filepath=str(Path(__file__).with_name('valid.blend')))
obj.modifiers.new('unapplied','SUBSURF')
bpy.ops.wm.save_as_mainfile(filepath=str(Path(__file__).with_name('modifier.blend')))
obj.modifiers.clear();obj.shape_key_add(name='Basis');obj.shape_key_add(name='Morph')
bpy.ops.wm.save_as_mainfile(filepath=str(Path(__file__).with_name('shape.blend')))
obj.shape_key_clear();mesh.uv_layers.remove(mesh.uv_layers.active)
bpy.ops.wm.save_as_mainfile(filepath=str(Path(__file__).with_name('uv.blend')))
mesh.uv_layers.new();mesh.materials.clear()
bpy.ops.wm.save_as_mainfile(filepath=str(Path(__file__).with_name('material.blend')))
""")
        result = subprocess.run(
            [
                blender,
                "--background",
                "--factory-startup",
                "--disable-autoexec",
                "--python-exit-code",
                "1",
                "--python",
                str(script),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for config in self.project["lods"]:
            config.update(
                source="valid.blend",
                parts={"armor": {"bone": "Pelvis", "visibility": {"hip": "hip"}}},
            )
        self.write()
        report = convert(self.root / "project.json", self.root / "valid", blender=blender)
        self.assertEqual(report["lods"][0]["triangles"], 1)
        for filename, message in [
            ("modifier.blend", "modifiers"),
            ("shape.blend", "shape keys"),
            ("uv.blend", "UV"),
            ("material.blend", "material"),
        ]:
            with self.subTest(filename=filename):
                self.project["lods"][0]["source"] = filename
                self.write()
                with self.assertRaisesRegex(ConversionError, message):
                    convert(
                        self.root / "project.json",
                        self.root / filename.removesuffix(".blend"),
                        blender=blender,
                    )
        self.project["lods"][0].update(source="valid.blend", collection="missing")
        self.write()
        with self.assertRaisesRegex(ConversionError, "missing collection"):
            convert(self.root / "project.json", self.root / "collection", blender=blender)
        self.project["lods"][0].pop("collection")
        self.project["lods"][0]["objects"] = ["absent"]
        self.write()
        with self.assertRaisesRegex(ConversionError, "missing objects"):
            convert(self.root / "project.json", self.root / "objects", blender=blender)

    @unittest.skipUnless(
        os.environ.get("MW3_CONVERTER_READER"), "set MW3_CONVERTER_READER for native round trip"
    )
    def test_native_reader_round_trip(self):
        self.run_conversion()
        for lod in (0, 1):
            mesh = self.root / f"output/walker-lod{lod}.bwmesh"
            texture = self.root / f"output/walker-lod{lod}.bwtex"
            result = subprocess.run(
                [os.environ["MW3_CONVERTER_READER"], "--check", str(mesh), str(texture)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("BWMESH4: 1 batches; BWTEX1: 1 images", result.stdout)
            data = mesh.read_bytes()
            mesh.write_bytes(data[:-1])
            broken = subprocess.run(
                [os.environ["MW3_CONVERTER_READER"], "--check", str(mesh), str(texture)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(broken.returncode, 0)


if __name__ == "__main__":
    unittest.main()
