"""Studio emission requests bind each LOD to the supplied mesh and color pixels."""

import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import unittest
import zipfile


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/remaster-launcher"))
from editor.core.mech_emission import read_emission_request
from test_owned_chassis_visuals import geometry


def name(value):
    return value.encode("ascii").ljust(32, b"\0")


def mesh(scale):
    return geometry()[:-96] + struct.pack(
        "<24f", 0, 0, 0, 0, 0, 1, 0, 0, scale, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 0, 0, 1, 0, 1
    )


def framed(*parts):
    return b"".join(struct.pack("<I", len(part)) + part for part in parts)


class EmissionStudioTests(unittest.TestCase):
    def test_handle_emission_recursion_and_value_errors(self):
        from unittest.mock import Mock, patch
        from run_studio import StudioRequestHandler

        headers = {
            "Content-Type": "application/octet-stream",
            "Content-Length": "1",
        }
        handler = Mock(headers=headers, path="/api/emission/export", close_connection=False)
        handler.connection.gettimeout.return_value = 7

        with patch("run_studio.read_emission_request") as mock_read:
            for error in [RecursionError("invalid recipe"), ValueError("invalid recipe")]:
                mock_read.side_effect = error
                StudioRequestHandler.handle_emission(handler)
                handler.send_json_response.assert_called_once_with(400, {"message": "invalid recipe"})
                self.assertTrue(handler.close_connection)
                handler.send_json_response.reset_mock()
                handler.close_connection = False
                handler.connection.settimeout.assert_called_with(7)

    def setUp(self):
        self.color = b"BWTEX1\0\0" + struct.pack("<3I", 1, 1, 0)
        self.color += name("glass") + struct.pack("<4IH", 1, 1, 0, 0, 0xF800)
        self.recipe = json.dumps([
            {"batch": 0, "id": "eyes", "strength": 0.5, "regions": [[0, 0, 1, 1]],
             "anchors": [{"id": "left", "position": [0, 0, 0], "color": [1, 0, 0],
                          "radius": 1, "intensity": 0.25}]}
        ]).encode("utf-8")

    def call(self, payload, importing=False):
        return read_emission_request(io.BytesIO(payload), len(payload), importing)

    def test_export_both_lods_and_import_bound_records(self):
        result = self.call(framed(mesh(1), self.color, self.recipe, mesh(2), self.color, self.recipe))
        with zipfile.ZipFile(io.BytesIO(result)) as archive:
            fragment = json.loads(archive.read("pack-emission-fragment.json"))
            for lod, path in enumerate(("visuals/close.emission", "visuals/distance.emission")):
                sidecar = archive.read(path)
                self.assertEqual(fragment["visuals"][lod], {"lod": lod, "files": {"emission": path}})
                self.assertEqual(fragment["files"][path], {
                    "bytes": len(sidecar), "sha256": hashlib.sha256(sidecar).hexdigest()
                })
                [record] = self.call(framed(mesh(lod + 1), self.color, sidecar), True)
                self.assertEqual(record["anchors"][0]["position"], (0, 0, 0))
                with self.assertRaisesRegex(ValueError, "identity"):
                    self.call(framed(mesh(3), self.color, sidecar), True)
                with self.assertRaisesRegex(ValueError, "identity"):
                    self.call(framed(mesh(lod + 1), self.color[:-1] + b"\0", sidecar), True)

    def test_request_rejects_missing_lod_and_trailing_data(self):
        first = framed(mesh(1), self.color, self.recipe)
        for malformed in (first, first + first[:-1], first + first + b"!"):
            with self.subTest(size=len(malformed)), self.assertRaises(ValueError):
                self.call(malformed)

    def test_request_rejects_out_of_range_recipe(self):
        broken = self.recipe.replace(b"0.5", b"3.0")
        with self.assertRaisesRegex(ValueError, "floating point"):
            self.call(framed(mesh(1), self.color, broken, mesh(2), self.color, self.recipe))


if __name__ == "__main__":
    unittest.main()
