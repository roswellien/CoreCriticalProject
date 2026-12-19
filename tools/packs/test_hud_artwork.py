"""Typed HUD validation, including limits too large for the shared fixture packs."""

from __future__ import annotations

import copy
import json
import shutil
import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import check_pack
import fill_file_table

EXAMPLES = Path(__file__).resolve().parents[2] / "tests/fixtures/packs"


def image_bytes(width=2, height=2, uvs=(0.0, 0.0, 1.0, 1.0)) -> bytes:
    return struct.pack("<4sII4f", b"MW3H", width, height, *uvs) + bytes(width * height * 4)


class HudArtwork(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="hud-pack-test-")
        self.addCleanup(self.temporary.cleanup)
        self.folder = Path(self.temporary.name) / "pack"
        shutil.copytree(EXAMPLES / "valid/hud-named-artwork", self.folder)
        self.manifest = json.loads((self.folder / "pack.json").read_text(encoding="utf-8"))
        self.registry = json.loads((self.folder / "ui/hud.json").read_text(encoding="utf-8"))

    def save(self, raw_registry: bytes | None = None) -> None:
        if raw_registry is None:
            raw_registry = json.dumps(self.registry).encode("utf-8")
        (self.folder / "ui/hud.json").write_bytes(raw_registry)
        self.manifest["files"] = fill_file_table.build_file_table(
            self.folder, self.manifest["files"]
        )
        (self.folder / "pack.json").write_text(json.dumps(self.manifest), encoding="utf-8")

    def problems(self) -> list[check_pack.Problem]:
        return check_pack.check_pack(self.folder)

    def codes(self) -> list[str]:
        return [problem.code for problem in self.problems()]

    def test_legacy_and_typed_bindings_remain_valid(self) -> None:
        self.assertEqual(self.codes(), [])

    def test_legacy_hash_registry_is_not_interpreted_as_named_artwork(self) -> None:
        self.assertEqual(check_pack.check_pack(EXAMPLES / "valid/hud-legacy"), [])
        self.manifest["visuals"][1].pop("options")
        self.save(b"not a named artwork registry")
        self.assertEqual(self.codes(), [])

    def test_profile_support_precedes_binding_schema(self) -> None:
        binding = self.manifest["visuals"][1]
        binding.update(lod=99, name=None, target=3, extra="bad")
        binding["files"] = {}
        for profile in ("future-hud", None, False, 1, [], {}):
            with self.subTest(profile=profile):
                binding["options"] = {"hud_profile": profile, "extra": True}
                self.save()
                self.assertEqual(self.codes(), ["hud-profile-unsupported"])

    def test_closed_binding_schema(self) -> None:
        original = copy.deepcopy(self.manifest["visuals"][1])
        for fault in ({"lod": 0}, {"name": "named"}, {"target": "world:c1"},
                      {"options": {"hud_profile": "modular-hud-v1", "extra": True}},
                      {"files": {}}, {"extra": True}):
            with self.subTest(fault=fault):
                self.manifest["visuals"][1] = original | fault
                self.save()
                self.assertEqual(self.codes(), ["hud-binding-invalid"])

    def test_profile_option_on_another_kind_is_not_a_legacy_binding(self) -> None:
        # The option alone selects the typed check, whatever the binding's kind.
        self.manifest["visuals"][1]["kind"] = "music"
        self.save()
        self.assertEqual(self.codes(), ["hud-binding-invalid"])

    def test_missing_binding_field_is_a_typed_binding_fault(self) -> None:
        original = copy.deepcopy(self.manifest["visuals"][1])
        for missing_field in ("target", "kind", "files"):
            with self.subTest(missing_field=missing_field):
                binding = copy.deepcopy(original)
                del binding[missing_field]
                self.manifest["visuals"][1] = binding
                self.save()
                self.assertEqual(self.codes(), ["hud-binding-invalid"])
                binding["options"] = {"hud_profile": "future-hud"}
                self.save()
                self.assertEqual(self.codes(), ["hud-profile-unsupported"])

    def test_needs_gameplay_keeps_its_existing_meaning(self) -> None:
        self.manifest["visuals"][1]["needs_gameplay"] = True
        self.save()
        self.assertEqual(self.codes(), ["visual-needs-gameplay"])
        self.manifest["visuals"][1]["needs_gameplay"] = "yes"
        self.save()
        self.assertEqual(self.codes(), ["hud-binding-invalid"])

    def test_registry_that_is_not_an_object_or_lacks_its_version_is_invalid(self) -> None:
        for raw_registry in (b"[]", b"null", b'"text"', b"123", b"{}",
                             b'{"profile": "modular-hud-v1", "artwork": []}',
                             b'{"schema_version": 1, "artwork": []}'):
            with self.subTest(raw_registry=raw_registry):
                self.save(raw_registry)
                self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_registry_reached_through_a_link_is_refused(self) -> None:
        # Patched so the case also runs on Windows without symlink privileges.
        linked = self.folder / "ui/hud.json"
        with patch.object(Path, "is_symlink", lambda path: path == linked):
            self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_manifest_nested_too_deeply_is_reported_not_raised(self) -> None:
        depth = 100_000
        (self.folder / "pack.json").write_text("[" * depth + "]" * depth, encoding="utf-8")
        self.assertEqual(self.codes(), ["manifest-invalid"])

    def test_manifest_too_deep_for_the_schema_walk_is_reported_not_raised(self) -> None:
        # Stands in for a manifest that parses but exhausts the stack in the schema walk.
        with patch.object(check_pack, "_schema_problems", side_effect=RecursionError("too deep")):
            self.assertEqual(self.codes(), ["manifest-invalid"])

    def test_registry_too_deep_for_the_schema_walk_is_reported_not_raised(self) -> None:
        # Stands in for a registry that parses but exhausts the stack in the schema walk.
        walk = check_pack.json_schema_subset.find_violations

        def deep_registry_walk(value, schema):
            if schema.get("$id") == "hud-artwork-v1.schema.json":
                raise RecursionError("too deep")
            return walk(value, schema)

        with patch.object(check_pack.json_schema_subset, "find_violations", deep_registry_walk):
            self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_unreadable_manifest_is_reported_not_raised(self) -> None:
        with patch.object(Path, "read_text", side_effect=PermissionError("denied")):
            self.assertEqual(self.codes(), ["manifest-invalid"])

    def test_registry_whose_folder_cannot_be_examined_is_invalid(self) -> None:
        with patch.object(Path, "is_symlink", side_effect=PermissionError("denied")):
            self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_one_unsupported_registry_field_alone_is_unsupported(self) -> None:
        for raw_registry in (b'{"schema_version": 2, "artwork": []}',
                             b'{"profile": "future-hud", "artwork": []}'):
            with self.subTest(raw_registry=raw_registry):
                self.save(raw_registry)
                self.assertEqual(self.codes(), ["hud-registry-unsupported"])

    def test_unknown_field_named_like_a_typed_binding_path_is_reported(self) -> None:
        for field_name in ("visuals/1", "visuals/1/extra"):
            with self.subTest(field_name=field_name):
                self.manifest[field_name] = True
                self.save()
                self.assertEqual(self.codes(), ["manifest-unknown-field"])
                del self.manifest[field_name]

    def test_image_in_a_folder_with_a_dot_in_its_name_is_valid(self) -> None:
        (self.folder / "ui/v1.2").mkdir()
        shutil.copy(self.folder / "ui/heat-meter.rgba", self.folder / "ui/v1.2/heat.rgba")
        self.registry["artwork"][1]["image"] = "ui/v1.2/heat.rgba"
        self.manifest["files"]["ui/v1.2/heat.rgba"] = {"format": "MW3H-v1"}
        self.save()
        self.assertEqual(self.codes(), [])

    def test_duplicate_profile_with_the_same_registry_path(self) -> None:
        self.manifest["visuals"].append(copy.deepcopy(self.manifest["visuals"][1]))
        self.save()
        self.assertEqual(self.codes(), ["visual-duplicate-binding"])

    def test_duplicate_profile_ignores_registry_path(self) -> None:
        duplicate = copy.deepcopy(self.manifest["visuals"][1])
        duplicate["files"]["registry"] = "ui/other.json"
        (self.folder / "ui/other.json").write_text(json.dumps(self.registry), encoding="utf-8")
        self.manifest["visuals"].append(duplicate)
        self.save()
        self.assertEqual(self.codes(), ["visual-duplicate-binding"])

    def test_registry_support_precedes_shape_and_names(self) -> None:
        for field, value in (("schema_version", 2), ("schema_version", True),
                             ("profile", "future-hud")):
            with self.subTest(field=field, value=value):
                self.registry = {"schema_version": 1, "profile": "modular-hud-v1",
                                 "artwork": "bad", "pieces": []}
                self.registry[field] = value
                self.save()
                self.assertEqual(self.codes(), ["hud-registry-unsupported"])

    def test_registry_json_faults(self) -> None:
        valid = json.dumps(self.registry)
        faults = (
            b"\xff", b"{", valid.replace('"schema_version": 1',
                '"schema_version": 1, "schema_version": 1').encode(),
            valid.replace('"compass/frame"', '"compass/frame", "name": "heat/bar"').encode(),
            *(valid.replace('"artwork":', f'"bad": {number}, "artwork":').encode()
              for number in ("NaN", "Infinity", "-Infinity")),
        )
        for raw in faults:
            with self.subTest(raw=raw):
                self.save(raw)
                self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_registry_shape_faults_exclude_all_records(self) -> None:
        original = copy.deepcopy(self.registry)
        for fault in ({"pieces": []}, {"elements": []}, {"artwork": []},
                      {"artwork": original["artwork"] * 50},
                      {"artwork": [{"name": 3, "image": "ui/no.rgba"}]},
                      {"artwork": [{"name": "heat/bar", "image": 3}]},
                      {"artwork": [{"name": "unknown", "image": "ui/no.rgba", "extra": 1}]}):
            with self.subTest(fault=fault):
                self.registry = original | fault
                self.save()
                self.assertEqual(self.codes(), ["hud-registry-invalid"])

    def test_duplicate_name_excludes_registry_before_resources(self) -> None:
        self.registry["artwork"] = [{"name": "unknown", "image": "ui/no.rgba"}] * 2
        self.save()
        self.assertEqual(self.codes(), ["hud-artwork-duplicate"])

    def test_record_errors_continue_and_name_order_is_stable(self) -> None:
        self.registry["artwork"] = [
            {"name": "unknown", "image": "ui/no.rgba"},
            {"name": "heat/bar", "image": "ui/no.rgba"},
            {"name": "compass/frame", "image": "ui/compass-frame.rgba"},
        ]
        self.save()
        problems = self.problems()
        self.assertEqual([item.code for item in problems],
                         ["hud-resource-invalid", "hud-name-unknown"])
        self.assertIn("visual 1, ui/hud.json", problems[0].message)
        self.assertIn("heat/bar", problems[0].message)
        self.assertIn("ui/no.rgba", problems[0].message)

    def test_image_path_rules_and_file_declaration(self) -> None:
        for image in ("../outside.rgba", "ui/CON.rgba", "ui/.rgba", "ui/a.RGBA",
                      "ui/a\x7f.rgba", "ui/no.rgba", "ui/a.rgba\n", "a" * 241 + ".rgba"):
            with self.subTest(image=image):
                self.registry["artwork"][0]["image"] = image
                self.save()
                self.assertEqual(self.codes(), ["hud-resource-invalid"])

    def test_format_is_required(self) -> None:
        for format_value in (None, "RGBA8"):
            with self.subTest(format=format_value):
                entry = self.manifest["files"]["ui/compass-frame.rgba"]
                entry.pop("format", None)
                if format_value is not None:
                    entry["format"] = format_value
                self.save()
                self.assertEqual(self.codes(), ["hud-resource-invalid"])

    def test_declared_missing_image_and_registry_do_not_add_hud_errors(self) -> None:
        for relative, expected in (("ui/compass-frame.rgba", ["file-missing"]),
                                   ("ui/hud.json", ["file-missing"])):
            with self.subTest(path=relative):
                path = self.folder / relative
                content = path.read_bytes()
                path.unlink()
                self.assertEqual(self.codes(), expected)
                path.write_bytes(content)

    def test_undeclared_registry_only_uses_existing_code(self) -> None:
        self.manifest["visuals"][1]["files"]["registry"] = "ui/missing.json"
        self.save()
        self.assertEqual(self.codes(), ["visual-file-undeclared"])

    def test_missing_image_without_format_only_uses_file_missing(self) -> None:
        (self.folder / "ui/compass-frame.rgba").unlink()
        self.manifest["files"]["ui/compass-frame.rgba"].pop("format")
        (self.folder / "pack.json").write_text(json.dumps(self.manifest), encoding="utf-8")
        self.assertEqual(self.codes(), ["file-missing"])

    def test_each_header_fault(self) -> None:
        valid = image_bytes()
        faults = {
            "short header": valid[:27], "magic": b"RGBA" + valid[4:],
            "zero width": struct.pack("<4sII4f", b"MW3H", 0, 2, 0, 0, 1, 1),
            "zero height": struct.pack("<4sII4f", b"MW3H", 2, 0, 0, 0, 1, 1),
            "wide": struct.pack("<4sII4f", b"MW3H", 8193, 2, 0, 0, 1, 1),
            "tall": struct.pack("<4sII4f", b"MW3H", 2, 8193, 0, 0, 1, 1),
            "short pixels": valid[:-1], "trailing pixels": valid + b"x",
            "big endian": struct.pack(">4sII4f", b"MW3H", 2, 2, 0, 0, 1, 1) + bytes(16),
        }
        for component in range(4):
            for number in (float("nan"), float("inf"), -float("inf")):
                uvs = [0.0, 0.0, 1.0, 1.0]
                uvs[component] = number
                faults[f"UV {component} {number}"] = image_bytes(uvs=uvs)
        for uvs in ((-.1, 0, 1, 1), (0, -.1, 1, 1), (0, 0, 1.1, 1),
                    (0, 0, 1, 1.1), (.5, 0, .5, 1), (0, .5, 1, .5),
                    (.7, 0, .3, 1), (0, .7, 1, .3)):
            faults[str(uvs)] = image_bytes(uvs=uvs)
        for fault, content in faults.items():
            with self.subTest(fault=fault):
                (self.folder / "ui/compass-frame.rgba").write_bytes(content)
                self.save()
                self.assertEqual(self.codes(), ["hud-resource-invalid"])

    def test_valid_uv_crop_and_one_pixel_image(self) -> None:
        (self.folder / "ui/compass-frame.rgba").write_bytes(
            image_bytes(1, 1, (.25, .25, .75, .75))
        )
        self.save()
        self.assertEqual(self.codes(), [])

    def test_registry_limit_does_not_parse_oversized_json(self) -> None:
        self.save(b"invalid JSON" * 10)
        with patch.object(check_pack, "MAX_HUD_REGISTRY_BYTES", 100):
            self.assertEqual(self.codes(), ["hud-limit-exceeded"])

    def test_registry_limit_is_inclusive(self) -> None:
        self.save()
        size = (self.folder / "ui/hud.json").stat().st_size
        with patch.object(check_pack, "MAX_HUD_REGISTRY_BYTES", size):
            self.assertEqual(self.codes(), [])

    def test_decoded_limit_sorts_records_counts_paths_once_and_continues(self) -> None:
        # In name order: charge 4, reject 16, charge 4, reuse the first 4.
        # A rejected image is never charged and later small records can still fit.
        (self.folder / "ui/small.rgba").write_bytes(image_bytes(1, 1))
        (self.folder / "ui/other.rgba").write_bytes(image_bytes(1, 1))
        for image in ("ui/small.rgba", "ui/other.rgba"):
            self.manifest["files"][image] = {"format": "MW3H-v1"}
        self.registry["artwork"] = [
            {"name": "heat/meter", "image": "ui/small.rgba"},
            {"name": "heat/bar", "image": "ui/other.rgba"},
            {"name": "coolant/frame", "image": "ui/compass-frame.rgba"},
            {"name": "compass/frame", "image": "ui/small.rgba"},
        ]
        self.save()
        with patch.object(check_pack, "MAX_HUD_DECODED_BYTES", 8):
            problems = self.problems()
        self.assertEqual([item.code for item in problems], ["hud-limit-exceeded"])
        self.assertIn("coolant/frame", problems[0].message)

    def test_image_validation_reads_only_the_header(self) -> None:
        original_open = Path.open
        reads = []

        class HeaderReader:
            def __enter__(reader):
                return reader

            def __exit__(reader, *args):
                reader.stream.close()

            def read(reader, size=-1):
                reads.append(size)
                self.assertEqual(size, 28)
                return reader.stream.read(size)

        def open_header(path, *args, **kwargs):
            reader = HeaderReader()
            reader.stream = original_open(path, *args, **kwargs)
            return reader

        with patch.object(Path, "open", open_header):
            self.assertEqual(check_pack._hud_image_bytes(self.folder, "ui/compass-frame.rgba"), 16)
        self.assertEqual(reads, [28])

    def test_image_links_are_refused(self) -> None:
        image = self.folder / "ui/compass-frame.rgba"
        image.unlink()
        try:
            image.symlink_to(self.folder / "ui/heat-meter.rgba")
        except (OSError, NotImplementedError) as error:
            self.skipTest(f"cannot create a symbolic link: {error}")
        self.save()
        self.assertEqual(self.codes(), ["hud-resource-invalid"])

    def test_image_and_parent_links_are_checked_without_reading_header(self) -> None:
        # This covers link refusal even on Windows without symlink privileges.
        for linked in (self.folder / "ui/compass-frame.rgba", self.folder / "ui"):
            with self.subTest(linked=linked):
                with patch.object(Path, "is_symlink", lambda path: path == linked):
                    with self.assertRaisesRegex(ValueError, "image link"):
                        check_pack._hud_image_bytes(self.folder, "ui/compass-frame.rgba")

    def test_nonregular_image_is_refused(self) -> None:
        image = self.folder / "ui/compass-frame.rgba"
        image.unlink()
        image.mkdir()
        self.assertEqual(self.codes(), ["file-missing", "hud-resource-invalid"])


if __name__ == "__main__":
    unittest.main()
