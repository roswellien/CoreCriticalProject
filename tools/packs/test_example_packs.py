"""The example packs agree with the pack contracts.

Run from the repository root:
    python -m unittest discover -s tools/packs -p "test_*.py"

tools/check.py runs this as the pack-contracts check.
"""

from __future__ import annotations

import json
import shutil
import struct
import tempfile
import time
import unittest
from pathlib import Path
from typing import Any
from unittest.mock import patch

import check_pack
import fill_file_table
import json_schema_subset

REPO_ROOT = Path(__file__).resolve().parents[2]
EXAMPLES = REPO_ROOT / "tests/fixtures/packs"
SCHEMAS = REPO_ROOT / "docs/packs/schemas"


def read_json(path: Path):
    return json.loads(path.read_text(encoding="utf-8"))


class ExamplePacks(unittest.TestCase):
    def setUp(self) -> None:
        self.expected = read_json(EXAMPLES / "expected.json")

    def test_every_example_folder_is_listed(self) -> None:
        # A pack nobody listed would be an example nothing checks.
        valid_folders = sorted(path.name for path in (EXAMPLES / "valid").iterdir())
        broken_folders = sorted(path.name for path in (EXAMPLES / "broken").iterdir())
        self.assertEqual(valid_folders, sorted(self.expected["valid"]))
        self.assertEqual(broken_folders, sorted(self.expected["broken"]))

    def test_valid_packs_have_no_problems(self) -> None:
        manifest_schema = read_json(SCHEMAS / "pack-manifest-v3.schema.json")
        hud_binding_schema = {
            "$ref": "#/$defs/hud_visual",
            "$defs": manifest_schema["$defs"],
        }
        hud_registry_schema = read_json(SCHEMAS / "hud-artwork-v1.schema.json")
        for name in self.expected["valid"]:
            with self.subTest(pack=name):
                folder = EXAMPLES / "valid" / name
                problems = check_pack.check_pack(folder)
                self.assertEqual([problem.line() for problem in problems], [])
                # Keep the shared schemas and valid examples checked directly as
                # well as through the checker's typed HUD profile dispatch.
                manifest = read_json(folder / "pack.json")
                for binding in manifest.get("visuals", []):
                    if "hud_profile" not in binding.get("options", {}):
                        continue
                    self.assertEqual(
                        json_schema_subset.find_violations(binding, hud_binding_schema), []
                    )
                    registry = read_json(folder / binding["files"]["registry"])
                    self.assertEqual(
                        json_schema_subset.find_violations(registry, hud_registry_schema), []
                    )

    def test_pending_layout_example_matches_the_registry_version_2_schema(self) -> None:
        # The pack checker reads registry version 1 only until HUD plan task 3 adds
        # version 2, so this example sits in pending/ and is checked against the
        # schemas directly. Task 3 moves it into valid/.
        manifest_schema = read_json(SCHEMAS / "pack-manifest-v3.schema.json")
        hud_binding_schema = {"$ref": "#/$defs/hud_visual", "$defs": manifest_schema["$defs"]}
        registry_schema = read_json(SCHEMAS / "hud-registry-v2.schema.json")
        folder = EXAMPLES / "pending" / "hud-named-layout"
        manifest = read_json(folder / "pack.json")
        self.assertEqual(json_schema_subset.find_violations(manifest, manifest_schema), [])
        self.assertEqual(fill_file_table.build_file_table(folder, manifest["files"]),
                         manifest["files"])
        (binding,) = manifest["visuals"]
        self.assertEqual(json_schema_subset.find_violations(binding, hud_binding_schema), [])
        registry = read_json(folder / binding["files"]["registry"])
        self.assertEqual(json_schema_subset.find_violations(registry, registry_schema), [])

        self.assertTrue(registry["pieces"])
        self.assertNotIn("artwork", registry)

        base = EXAMPLES / "valid" / "hud-named-artwork"
        artwork_entries = read_json(base / "ui/hud.json")["artwork"]
        selected = [entry for entry in artwork_entries if entry["name"] == "heat/meter"]
        self.assertEqual(len(selected), 1)

        combined = dict(registry, artwork=selected)
        self.assertEqual(json_schema_subset.find_violations(combined, registry_schema), [])

        table = read_json(base / "pack.json")["files"]
        image = selected[0]["image"]
        self.assertEqual(table[image]["format"], "MW3H-v1")
        self.assertEqual(fill_file_table.build_file_table(base, table)[image], table[image])

    def test_registry_version_2_schema_rejects_what_it_can_express(self) -> None:
        registry_schema = read_json(SCHEMAS / "hud-registry-v2.schema.json")

        def violations(pieces: list[Any], **extra: Any) -> list[str]:
            registry = {"schema_version": 2, "profile": "modular-hud-v1", "pieces": pieces}
            registry.update(extra)
            found = json_schema_subset.find_violations(registry, registry_schema)
            return sorted({violation.keyword for violation in found})

        self.assertEqual(violations([{"name": "heat", "offset": [640, -640]}]), [])
        self.assertEqual(violations([{"name": "heat", "scale": 0.5}]), [])
        self.assertEqual(violations([{"name": "heat", "scale": 2}]), [])
        cases = [
            ([{"name": "radar", "hide": True}], "enum"),  # reserved for a later version
            ([{"name": "reticle", "scale": 1.5}], "enum"),
            ([{"name": "heat", "hide": False}], "const"),
            ([{"name": "heat", "offset": [641, 0]}], "maximum"),
            ([{"name": "heat", "offset": [0, -641]}], "minimum"),
            ([{"name": "heat", "offset": [1.5, 0]}], "type"),
            ([{"name": "heat", "offset": [1]}], "minItems"),
            ([{"name": "heat", "scale": 2.0625}], "maximum"),
            ([{"name": "heat", "scale": 0.4375}], "minimum"),
            ([{"name": "heat", "anchor_y": "center"}], "enum"),
            ([{"name": "heat", "tint": "#C0FFD0"}], "pattern"),
            ([{"name": "heat", "tint": "#c0ffd0\n"}], "pattern"),
            ([{"name": "heat", "rotate": 90}], "additionalProperties"),
            ([{"name": "heat", "hide": True}] * 9, "maxItems"),
        ]
        for pieces, keyword in cases:
            with self.subTest(pieces=pieces[0], keyword=keyword):
                self.assertIn(keyword, violations(pieces))
        with self.subTest(field="elements"):
            self.assertIn("additionalProperties",
                          violations([{"name": "heat", "hide": True}], elements=[]))
        with self.subTest(field="schema_version"):
            self.assertIn("const",
                          violations([{"name": "heat", "hide": True}], schema_version=1))

    def test_each_broken_pack_breaks_only_its_own_rule(self) -> None:
        for name, entry in self.expected["broken"].items():
            with self.subTest(pack=name):
                problems = check_pack.check_pack(EXAMPLES / "broken" / name)
                found_codes = [problem.code for problem in problems]
                # A runtime-only fault must look valid here; otherwise the example
                # would be testing a pack rule under the runtime rule's name.
                found_by_pack_check = entry["found_by"] == "pack-check"
                expected_codes = [entry["code"]] if found_by_pack_check else []
                self.assertEqual(found_codes, expected_codes)

    def test_example_content_report_matches_its_schema(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report.json")
        self.assertEqual(json_schema_subset.find_violations(report, schema), [])

    def test_example_hud_content_report_matches_its_schema(self) -> None:
        # The version 1.3 example is a separate file so readers written against the
        # version 1.0 example, such as the launcher's tests, keep their fixed input.
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report-hud.json")
        self.assertEqual(report["report_version"], "1.3")
        self.assertEqual(json_schema_subset.find_violations(report, schema), [])

    def test_content_report_schema_rejects_an_unknown_severity(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report.json")
        report["sources"][1]["problems"][0]["severity"] = "fatal"
        keywords = [v.keyword for v in json_schema_subset.find_violations(report, schema)]
        self.assertEqual(keywords, ["enum"])

    def test_piece_winner_states(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        item = dict(schema["$defs"]["hud"]["properties"]["pieces"]["items"])
        item["$defs"] = schema["$defs"]
        winner = {"pack_id": "abc", "binding": "game:mw3/ui/1"}
        candidate = dict(winner, valid=True, selected=True, reason="available")
        for state in ("inventory", "original", "native", "selected", "unsupported"):
            with self.subTest(state=state):
                row = {"key": "heat", "name": "hud/piece/heat", "state": state,
                       "candidates": [candidate]}
                self.assertEqual(json_schema_subset.find_violations(row, item), [])
                violations = json_schema_subset.find_violations(dict(row, winner=winner), item)
                expected = [] if state in ("selected", "unsupported") else ["enum"]
                self.assertEqual([v.keyword for v in violations], expected)
        with self.subTest(case="winner without candidates"):
            row = {"key": "heat", "name": "hud/piece/heat", "state": "selected",
                   "candidates": [], "winner": winner}
            violations = json_schema_subset.find_violations(row, item)
            self.assertEqual([v.keyword for v in violations], ["minItems"])

    def test_example_skin_lod_report_matches_its_schema_and_bindings(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report-skin-lod.json")
        self.assertEqual(report["report_version"], "1.4")
        self.assertEqual(json_schema_subset.find_violations(report, schema), [])
        self.assertEqual(len(report["sources"]), 2)
        for source, folder in zip(report["sources"], ["gameplay-and-visuals", "visuals-only"]):
            with self.subTest(pack=folder):
                manifest = read_json(EXAMPLES / "valid" / folder / "pack.json")
                self.assertEqual(source["id"], manifest["id"])
                expected_items = []
                for skin in manifest["visuals"]:
                    if skin["kind"] != "skin":
                        continue
                    lods = [skin["lod"]] if "lod" in skin else [0, 1]
                    for lod in lods:
                        expected_items.append({
                            "name": skin["name"],
                            "lod": lod,
                            "target": skin["target"],
                            "kind": "skin",
                            "used": True,
                        })
                self.assertEqual(source["adds"]["skins"], expected_items)

    def test_example_capabilities_report_matches_its_schema(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report-capabilities.json")
        self.assertEqual(report["report_version"], "1.9")
        self.assertEqual(report["capabilities"], {"campaign-card-keys": [1]})
        self.assertEqual(json_schema_subset.find_violations(report, schema), [])

    def test_capabilities_report_rejects_an_unknown_name(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        report = read_json(EXAMPLES / "example-content-report-capabilities.json")
        report["capabilities"]["no-such-capability"] = [1]
        violations = json_schema_subset.find_violations(report, schema)
        self.assertEqual([v.keyword for v in violations], ["additionalProperties"])

    def test_skin_lod_report_rejects_invalid_lods(self) -> None:
        schema = read_json(SCHEMAS / "content-report-v1.schema.json")
        for lod in [-1, 2, True, "0", None, 0.0]:
            with self.subTest(lod=lod):
                report = read_json(EXAMPLES / "example-content-report-skin-lod.json")
                report["sources"][0]["adds"]["skins"][0]["lod"] = lod
                violations = json_schema_subset.find_violations(report, schema)
                self.assertEqual([v.keyword for v in violations],
                                 ["enum" if type(lod) is int else "type"])

        for kind in ["mechs", "weapons", "maps", "missions", "campaigns", "visuals"]:
            with self.subTest(kind=kind):
                report = read_json(EXAMPLES / "example-content-report-skin-lod.json")
                report["sources"][0]["adds"][kind] = [{"name": "fixture", "lod": 0}]
                violations = json_schema_subset.find_violations(report, schema)
                self.assertEqual([v.keyword for v in violations], ["additionalProperties"])


def base_manifest(visuals: list[dict]) -> dict:
    """A minimal valid manifest holding the given visuals; the test fills in files."""
    return {
        "schema_version": 3,
        "game_id": "mw3",
        "id": "test-pack",
        "name": "Test pack",
        "version": "1.0.0",
        "visuals": visuals,
    }


# Sentinel for "leave the lod field out of the visual"; None itself is one of
# the invalid lod values the schema rejects.
ABSENT = object()


class VisualKindRules(unittest.TestCase):
    """Each contract 4 kind rule fires on a pack built in a temporary folder.

    The example packs cover one instance of each new rule; these build the other
    instances (a skin without a name, both duplicate keys) and the allowed shapes,
    so no rule can pass by accident.
    """

    def build_pack(self, manifest: dict, payloads: dict[str, bytes]) -> Path:
        folder = Path(tempfile.mkdtemp(prefix="pack-test-"))
        self.addCleanup(shutil.rmtree, folder, ignore_errors=True)
        for relative, content in payloads.items():
            destination = folder / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(content)
        manifest = dict(manifest)
        # Fill the files table the way fill_file_table.py fills an example pack, so
        # the pack is valid apart from the rule under test.
        manifest["files"] = fill_file_table.build_file_table(folder, {})
        (folder / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return folder

    def codes_for(self, manifest: dict, payloads: dict[str, bytes]) -> list[str]:
        problems = check_pack.check_pack(self.build_pack(manifest, payloads))
        return [problem.code for problem in problems]

    def skin(self, name: str = "Example Stripe", lod: Any = ABSENT,
             target: str = "mech-model:thor") -> dict:
        """A skin visual; lod ABSENT leaves the field out, any other value is written."""
        visual = {
            "target": target,
            "kind": "skin",
            "name": name,
            "files": {"textures": "visuals/stripe.bwtex"},
        }
        if lod is not ABSENT:
            visual["lod"] = lod
        return visual

    def test_kind_not_allowed_for_its_target(self) -> None:
        visuals = [
            {
                "target": "world:c1",
                "kind": "skin",
                "name": "Example Stripe",
                "files": {"textures": "visuals/stripe.bwtex"},
            }
        ]
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-kind-target-mismatch"])

    def test_required_role_absent(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "model",
                "lod": 0,
                "files": {"textures": "visuals/thor.bwtex"},
            }
        ]
        payloads = {"visuals/thor.bwtex": b"placeholder textures"}
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-role-missing"])

    def test_role_the_kind_does_not_list(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "skin",
                "name": "Example Stripe",
                "files": {
                    "textures": "visuals/stripe.bwtex",
                    "mesh": "visuals/mesh.bwmesh",
                },
            }
        ]
        payloads = {
            "visuals/stripe.bwtex": b"placeholder textures",
            "visuals/mesh.bwmesh": b"placeholder mesh",
        }
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-role-unknown"])

    def test_model_without_lod(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "model",
                "files": {
                    "mesh": "visuals/close.bwmesh",
                    "textures": "visuals/thor.bwtex",
                },
            }
        ]
        payloads = {
            "visuals/close.bwmesh": b"placeholder mesh",
            "visuals/thor.bwtex": b"placeholder textures",
        }
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-field-missing"])

    def test_skin_without_name(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "skin",
                "files": {"textures": "visuals/stripe.bwtex"},
            }
        ]
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-field-missing"])

    def test_two_models_with_the_same_lod(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "model",
                "lod": 0,
                "files": {
                    "mesh": "visuals/close_a.bwmesh",
                    "textures": "visuals/thor.bwtex",
                },
            },
            {
                "target": "mech-model:thor",
                "kind": "model",
                "lod": 0,
                "files": {
                    "mesh": "visuals/close_b.bwmesh",
                    "textures": "visuals/thor.bwtex",
                },
            },
        ]
        payloads = {
            "visuals/close_a.bwmesh": b"placeholder mesh a",
            "visuals/close_b.bwmesh": b"placeholder mesh b",
            "visuals/thor.bwtex": b"placeholder textures",
        }
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-duplicate-binding"])

    def test_two_skins_with_the_same_name(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "skin",
                "name": "Example Stripe",
                "files": {"textures": "visuals/stripe_a.bwtex"},
            },
            {
                "target": "mech-model:thor",
                "kind": "skin",
                "name": "Example Stripe",
                "files": {"textures": "visuals/stripe_b.bwtex"},
            },
        ]
        payloads = {
            "visuals/stripe_a.bwtex": b"placeholder textures a",
            "visuals/stripe_b.bwtex": b"placeholder textures b",
        }
        codes = self.codes_for(base_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-duplicate-binding"])

    def test_skin_lod_shapes_are_valid(self) -> None:
        # Absent lod means both LODs; explicit 0 and 1, in either order, are one
        # binding per LOD and never overlap each other.
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        for lods in [(ABSENT,), (0,), (1,), (0, 1), (1, 0)]:
            with self.subTest(lods=lods):
                visuals = [self.skin(lod=lod) for lod in lods]
                self.assertEqual(self.codes_for(base_manifest(visuals), payloads), [])

    def test_skin_lod_overlaps_are_duplicates(self) -> None:
        # Each pair repeats one occupied LOD of the same target and name; a
        # no-lod binding overlaps both, in either array order.
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        overlaps = [
            (ABSENT, ABSENT),
            (0, 0),
            (1, 1),
            (ABSENT, 0),
            (0, ABSENT),
            (ABSENT, 1),
            (1, ABSENT),
        ]
        for lods in overlaps:
            with self.subTest(lods=lods):
                visuals = [self.skin(lod=lod) for lod in lods]
                codes = self.codes_for(base_manifest(visuals), payloads)
                self.assertEqual(codes, ["visual-duplicate-binding"])

    def test_skin_lod_distinct_names_and_targets_are_independent(self) -> None:
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        visuals = [
            self.skin(name="Alpha", lod=0),
            self.skin(name="Beta", lod=0),
            self.skin(name="Alpha", lod=0, target="mech-model:atlas"),
            self.skin(name="Alpha", lod=1),
        ]
        self.assertEqual(self.codes_for(base_manifest(visuals), payloads), [])

    def test_skin_lod_must_be_a_proper_zero_or_one(self) -> None:
        # The schema's lod enum is type-strict, so every non-integer or
        # out-of-range value is manifest-invalid before the key checks run.
        payloads = {"visuals/stripe.bwtex": b"placeholder textures"}
        for lod in (-1, 2, True, "0", None, 0.0):
            with self.subTest(lod=lod):
                visuals = [self.skin(lod=lod)]
                codes = self.codes_for(base_manifest(visuals), payloads)
                self.assertEqual(codes, ["manifest-invalid"])

    def test_two_models_with_different_lods_are_valid(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "model",
                "lod": lod,
                "files": {
                    "mesh": f"visuals/close_{lod}.bwmesh",
                    "textures": "visuals/thor.bwtex",
                },
            }
            for lod in (0, 1)
        ]
        payloads = {
            "visuals/close_0.bwmesh": b"placeholder close mesh",
            "visuals/close_1.bwmesh": b"placeholder distant mesh",
            "visuals/thor.bwtex": b"placeholder textures",
        }
        self.assertEqual(self.codes_for(base_manifest(visuals), payloads), [])

    def test_environment_on_a_world_is_valid(self) -> None:
        visuals = [
            {
                "target": "world:c1",
                "kind": "environment",
                "files": {"registry": "visuals/c1.reg"},
            }
        ]
        payloads = {"visuals/c1.reg": b"placeholder registry"}
        self.assertEqual(self.codes_for(base_manifest(visuals), payloads), [])

    def test_manifest_with_a_non_json_constant_is_invalid(self) -> None:
        visuals = [
            {
                "target": "mech-model:thor",
                "kind": "model",
                "lod": 0,
                "files": {
                    "mesh": "visuals/close.bwmesh",
                    "textures": "visuals/thor.bwtex",
                },
                # The schema does not look inside options, so a constant placed here
                # is rejected only by the JSON reader, which is the rule under test.
                # In a field the schema checks, the schema would reject it anyway.
                "options": {"value": 0},
            }
        ]
        payloads = {
            "visuals/close.bwmesh": b"placeholder mesh",
            "visuals/thor.bwtex": b"placeholder textures",
        }
        for constant in ("NaN", "Infinity", "-Infinity"):
            with self.subTest(constant=constant):
                folder = self.build_pack(base_manifest(visuals), payloads)
                manifest_path = folder / "pack.json"
                text = manifest_path.read_text(encoding="utf-8")
                self.assertIn('"value": 0', text)
                manifest_path.write_text(
                    text.replace('"value": 0', f'"value": {constant}'), encoding="utf-8"
                )
                problems = check_pack.check_pack(folder)
                self.assertEqual([problem.code for problem in problems], ["manifest-invalid"])

    def cockpit(self, target: str = "mech-model:thor", marks: str = "visuals/marks.json") -> dict:
        return {
            "target": target,
            "kind": "cockpit",
            "files": {
                "mesh": "visuals/cockpit.bwmesh",
                "textures": "visuals/cockpit.bwtex",
                "marks": marks,
            },
        }

    def cockpit_payloads(self, marks: Any) -> dict[str, bytes]:
        """Placeholder cockpit files; marks is written as JSON unless it is already bytes."""
        marks_bytes = marks if isinstance(marks, bytes) else json.dumps(marks).encode("utf-8")
        return {
            "visuals/cockpit.bwmesh": b"placeholder cockpit mesh",
            "visuals/cockpit.bwtex": b"placeholder cockpit textures",
            "visuals/marks.json": marks_bytes,
        }

    VALID_MARKS = {
        "version": 1,
        "glass": ["canopy_glass"],
        "screens": [{"slot": 0, "material": "screen_left"}, {"slot": 3, "material": "radar"}],
    }

    def cockpit_manifest(self, visuals: list[dict]) -> dict:
        manifest = base_manifest(visuals)
        manifest["min_engine_version"] = "1.0.0"
        return manifest

    DAMAGE_MARKS = {
        "version": 1,
        "glass": ["canopy_glass"],
        "damage": [
            {"material": "crack_a", "piece": "crack01"},
            {"material": "crack_b", "piece": "crack01"},
            {"material": "ding_a", "piece": "ding03"},
            {"material": "pane_a", "piece": "hcrack02"},
        ],
    }

    def test_cockpit_shapes_are_valid(self) -> None:
        # Screens and damage are optional; glass alone is a complete marks file.
        # Several damage materials may follow one piece.
        for marks in (
            self.VALID_MARKS,
            {"version": 1, "glass": ["canopy_glass"]},
            self.DAMAGE_MARKS,
        ):
            with self.subTest(marks=marks):
                manifest = self.cockpit_manifest([self.cockpit()])
                self.assertEqual(self.codes_for(manifest, self.cockpit_payloads(marks)), [])

    def test_cockpit_field_rules(self) -> None:
        payloads = self.cockpit_payloads(self.VALID_MARKS)
        for field, value in (("lod", 0), ("name", "Cockpit")):
            with self.subTest(field=field):
                visual = self.cockpit()
                visual[field] = value
                codes = self.codes_for(self.cockpit_manifest([visual]), payloads)
                self.assertEqual(codes, ["visual-field-forbidden"])
        visual = self.cockpit()
        del visual["files"]["marks"]
        codes = self.codes_for(self.cockpit_manifest([visual]), payloads)
        self.assertEqual(codes, ["visual-role-missing"])
        visual = self.cockpit(target="world:c1")
        codes = self.codes_for(self.cockpit_manifest([visual]), payloads)
        self.assertEqual(codes, ["visual-kind-target-mismatch"])

    def test_two_cockpits_on_one_target(self) -> None:
        payloads = self.cockpit_payloads(self.VALID_MARKS)
        visuals = [self.cockpit(), self.cockpit()]
        codes = self.codes_for(self.cockpit_manifest(visuals), payloads)
        self.assertEqual(codes, ["visual-duplicate-binding"])
        visuals = [self.cockpit(), self.cockpit(target="mech-model:atlas")]
        self.assertEqual(self.codes_for(self.cockpit_manifest(visuals), payloads), [])

    def test_cockpit_needs_min_engine_version(self) -> None:
        payloads = self.cockpit_payloads(self.VALID_MARKS)
        codes = self.codes_for(base_manifest([self.cockpit()]), payloads)
        self.assertEqual(codes, ["cockpit-min-engine-missing"])

    def test_cockpit_marks_rules_without_a_file(self) -> None:
        # The mech cockpit converter checks its own marks through this helper.
        self.assertEqual(check_pack.cockpit_marks_violations(self.VALID_MARKS), [])
        repeated = {
            "version": 1,
            "glass": ["canopy_glass"],
            "screens": [{"slot": 1, "material": "a"}, {"slot": 1, "material": "b"}],
        }
        self.assertEqual(
            check_pack.cockpit_marks_violations(repeated),
            ["screen slot 1 appears more than once"],
        )

    def test_bad_cockpit_marks(self) -> None:
        bad_marks = {
            "not JSON": b"{not json",
            "repeated key": b'{"version": 1, "version": 1, "glass": ["a"]}',
            "no glass": {"version": 1, "glass": []},
            "other version": {"version": 2, "glass": ["a"]},
            "unknown field": {"version": 1, "glass": ["a"], "lights": []},
            "slot out of range": {
                "version": 1,
                "glass": ["a"],
                "screens": [{"slot": 16, "material": "s"}],
            },
            "repeated slot": {
                "version": 1,
                "glass": ["a"],
                "screens": [{"slot": 2, "material": "s"}, {"slot": 2, "material": "t"}],
            },
            "unknown damage piece": {
                "version": 1,
                "glass": ["a"],
                "damage": [{"material": "d", "piece": "crack04"}],
            },
            "damage entry without a piece": {
                "version": 1,
                "glass": ["a"],
                "damage": [{"material": "d"}],
            },
            "repeated damage material": {
                "version": 1,
                "glass": ["a"],
                "damage": [
                    {"material": "d", "piece": "crack01"},
                    {"material": "d", "piece": "ding01"},
                ],
            },
            "damage material also glass": {
                "version": 1,
                "glass": ["a"],
                "damage": [{"material": "a", "piece": "crack01"}],
            },
            "damage material also a screen": {
                "version": 1,
                "glass": ["a"],
                "screens": [{"slot": 0, "material": "s"}],
                "damage": [{"material": "s", "piece": "ding02"}],
            },
        }
        for label, marks in bad_marks.items():
            with self.subTest(marks=label):
                manifest = self.cockpit_manifest([self.cockpit()])
                codes = self.codes_for(manifest, self.cockpit_payloads(marks))
                self.assertEqual(codes, ["cockpit-marks-invalid"])

    def test_cockpit_marks_size_cap(self) -> None:
        # Valid marks padded with trailing spaces: only the size can refuse them.
        marks = json.dumps({"version": 1, "glass": ["a"]}).encode("utf-8")
        cap = check_pack.MAX_COCKPIT_MARKS_BYTES
        self.assertEqual(cap, 64 * 1024)
        manifest = self.cockpit_manifest([self.cockpit()])
        at_cap = marks + b" " * (cap - len(marks))
        self.assertEqual(self.codes_for(manifest, self.cockpit_payloads(at_cap)), [])
        over_cap = at_cap + b" "
        codes = self.codes_for(manifest, self.cockpit_payloads(over_cap))
        self.assertEqual(codes, ["cockpit-marks-invalid"])

    def test_cockpit_marks_reached_through_a_link_is_refused(self) -> None:
        manifest = self.cockpit_manifest([self.cockpit()])
        folder = self.build_pack(manifest, self.cockpit_payloads(self.VALID_MARKS))
        # Patched so the case also runs on Windows without symlink privileges,
        # as the HUD registry link tests do; a linked folder is refused too.
        for linked in (folder / "visuals/marks.json", folder / "visuals"):
            with self.subTest(linked=linked.name):
                with patch.object(Path, "is_symlink", lambda path: path == linked):
                    codes = [problem.code for problem in check_pack.check_pack(folder)]
                self.assertEqual(codes, ["cockpit-marks-invalid"])

    def test_cockpit_marks_too_deep_for_the_schema_walk_is_reported_not_raised(self) -> None:
        # Stands in for marks that parse but exhaust the stack in the schema walk.
        manifest = self.cockpit_manifest([self.cockpit()])
        payloads = self.cockpit_payloads(self.VALID_MARKS)
        walk = json_schema_subset.find_violations

        def deep_marks_walk(value: Any, schema: dict[str, Any]) -> list:
            if schema.get("$id") == "cockpit-marks-v1.schema.json":
                raise RecursionError("too deep")
            return walk(value, schema)

        with patch.object(json_schema_subset, "find_violations", deep_marks_walk):
            codes = self.codes_for(manifest, payloads)
        self.assertEqual(codes, ["cockpit-marks-invalid"])

    def test_schema_kind_enum_matches_the_checker_table(self) -> None:
        # VISUAL_KINDS and the schema's kind enum must name the same kinds, or a
        # kind the schema accepts could crash the checker instead of being judged.
        schema = read_json(SCHEMAS / "pack-manifest-v3.schema.json")
        enum = schema["$defs"]["visual"]["properties"]["kind"]["enum"]
        self.assertEqual(sorted(enum), sorted(check_pack.VISUAL_KINDS))


class SchemaSubset(unittest.TestCase):
    def test_an_unsupported_keyword_is_refused_not_skipped(self) -> None:
        schema = {"type": "string", "format": "uri"}
        with self.assertRaises(json_schema_subset.UnsupportedSchemaError):
            json_schema_subset.find_violations("x", schema)

    def test_true_is_not_the_integer_one(self) -> None:
        violations = json_schema_subset.find_violations(True, {"const": 1})
        self.assertEqual([violation.keyword for violation in violations], ["const"])

    def test_unsafe_paths_are_refused(self) -> None:
        unsafe_paths = ["../a", "a/../b", "/a", "a\\b", "C:/a", "a/NUL.txt", "a/b.", ""]
        for path in unsafe_paths:
            with self.subTest(path=path):
                self.assertFalse(check_pack.path_is_safe(path))
        self.assertTrue(check_pack.path_is_safe("mod/zbd/dfn_example.zrd"))


class UniqueItems(unittest.TestCase):
    """The uniqueItems keyword: which items count as equal, and the cost on a long array.

    Two items are equal exactly when _same_json_value says so, which is what the
    check has always used: the top-level comparison is type-strict (true is not 1,
    1 is not 1.0), while inside a container Python's == applies (so [1] equals
    [1.0]). The tests pin those rules so the faster lookup cannot change them.
    """

    def violations_for(self, items: list) -> list[str]:
        schema = {"type": "array", "uniqueItems": True}
        violations = json_schema_subset.find_violations(items, schema)
        return [violation.message for violation in violations]

    def test_which_items_repeat_an_earlier_one(self) -> None:
        # Each row: the array, and the indexes reported as repeating an earlier item.
        cases = [
            (["a", "b", "a"], [2]),
            ([1, 2, 1, 2], [2, 3]),
            ([1.5, 1.5], [1]),
            ([None, None], [1]),
            ([[1, 2], [1, 2]], [1]),
            # Object member order does not matter, and neither does nesting depth.
            ([{"a": 1, "b": 2}, {"b": 2, "a": 1}], [1]),
            ([{"a": [1, {"b": 2}]}, {"a": [1, {"b": 2}]}], [1]),
            # Inside a container, 1 == 1.0 and true == 1, as Python's == says.
            ([[1], [1.0]], [1]),
            ([{"a": 1}, {"a": 1.0}], [1]),
            ([[True], [1]], [1]),
            # At the top level the comparison is type-strict, so these are not repeats.
            ([1, 1.0, True], []),
            (["1", 1], []),
            ([[1], [2]], []),
            ([{"a": 1}, {"a": 2}], []),
        ]
        for items, expected_indexes in cases:
            with self.subTest(items=items):
                expected = [f"item {index} repeats an earlier item" for index in expected_indexes]
                self.assertEqual(self.violations_for(items), expected)

    def test_a_long_array_of_distinct_strings_validates_quickly(self) -> None:
        # A content report's ticked_for list can hold 50,000 entries; comparing
        # every pair at that size takes minutes, one pass a fraction of a second.
        items = [f"entry-{number}" for number in range(50_000)]
        items.append("entry-0")  # one repeat at the very end, found in the same pass
        started = time.monotonic()
        messages = self.violations_for(items)
        elapsed = time.monotonic() - started
        self.assertEqual(messages, ["item 50000 repeats an earlier item"])
        # The bound is generous so a slow machine cannot fail the test, but the
        # pairwise code needs minutes here, so it still catches a quadratic check.
        self.assertLess(elapsed, 5.0)

    def test_a_value_that_cannot_be_hashed_still_gets_the_pairwise_check(self) -> None:
        # find_violations can be handed values json never produces; an unhashable
        # one falls back to comparing every pair instead of raising.
        self.assertEqual(self.violations_for([{1}, {1}]), ["item 1 repeats an earlier item"])

    def test_deeply_nested_items_still_get_the_pairwise_check(self) -> None:
        # Building a key for a value nested hundreds deep runs out of stack. The
        # check must fall back, not raise: the pairwise comparison handles this depth.
        for opening, closing in (("[", "]"), ('{"a":', "}")):
            with self.subTest(opening=opening):
                text = opening * 500 + "0" + closing * 500
                items = [json.loads(text), json.loads(text)]
                self.assertEqual(self.violations_for(items), ["item 1 repeats an earlier item"])

    def test_negative_zero_repeats_zero(self) -> None:
        # -0.0 and 0.0 are equal numbers of one type, so the second is a repeat. A key
        # that told them apart would lose this.
        self.assertEqual(self.violations_for([0.0, -0.0]), ["item 1 repeats an earlier item"])
        self.assertEqual(self.violations_for([[0.0], [-0.0]]), ["item 1 repeats an earlier item"])


class CampaignPictureRules(unittest.TestCase):
    """Contract 1 campaign-picture-invalid checks in tools/packs/check_pack.py."""

    def mw3h(
        self,
        width: int = 2,
        height: int = 2,
        uvs: tuple[float, float, float, float] = (0.0, 0.0, 1.0, 1.0),
        magic: bytes = b"MW3H",
        body_delta: int = 0,
    ) -> bytes:
        header = struct.pack("<4sII4f", magic, width, height, *uvs)
        pixel_count = max(0, width * height * 4 + body_delta)
        return header + bytes(pixel_count)

    def build_pack(
        self,
        payloads: dict[str, bytes],
        formats: dict[str, str] | None = None,
        extra_files: dict[str, dict[str, Any]] | None = None,
    ) -> Path:
        folder = Path(tempfile.mkdtemp(prefix="campaign-pic-test-"))
        self.addCleanup(shutil.rmtree, folder, ignore_errors=True)
        for relative, content in payloads.items():
            target = folder / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
        previous = {path: {"format": fmt} for path, fmt in (formats or {}).items()}
        file_table = fill_file_table.build_file_table(folder, previous)
        if extra_files:
            file_table.update(extra_files)
        manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "test-campaign-pack",
            "name": "Test campaign pack",
            "version": "1.0.0",
            "gameplay": {"root": "mod"},
            "files": file_table,
        }
        (folder / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return folder

    def codes_for(
        self,
        payloads: dict[str, bytes],
        formats: dict[str, str] | None = None,
        extra_files: dict[str, dict[str, Any]] | None = None,
    ) -> list[str]:
        problems = check_pack.check_pack(self.build_pack(payloads, formats, extra_files))
        return [problem.code for problem in problems]

    def test_valid_campaign_picture_and_bom(self) -> None:
        payloads = {
            "mod/mod.txt": b"\xef\xbb\xbfname=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"\xef\xbb\xbfname=Long Night\npicture=art/card.rgba\nmission=c1 1\n",
            "mod/art/card.rgba": self.mw3h(4, 4),
        }
        self.assertEqual(self.codes_for(payloads, {"mod/art/card.rgba": "MW3H-v1"}), [])

    def test_other_spellings_of_a_campaign_file_do_not_hide_its_picture(self) -> None:
        for spelling in (b"./camps/camp.txt", b"camps\\camp.txt", b"Camps//CAMP.txt"):
            payloads = {
                "mod/mod.txt": b"name=Camp\ncampaign=" + spelling + b"\n",
                "mod/camps/camp.txt": b"name=Camp\npicture=art/missing.rgba\nmission=c1 1\n",
            }
            with self.subTest(spelling=spelling):
                self.assertEqual(self.codes_for(payloads), ["campaign-picture-invalid"])

    def test_campaign_without_picture_is_valid(self) -> None:
        payloads = {
            "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"name=Plain\nmission=c1 1\n",
        }
        self.assertEqual(self.codes_for(payloads), [])

    def test_missing_or_wrong_format_is_refused(self) -> None:
        payloads = {
            "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"name=Long Night\npicture=art/card.rgba\nmission=c1 1\n",
            "mod/art/card.rgba": self.mw3h(2, 2),
        }
        self.assertEqual(self.codes_for(payloads), ["campaign-picture-invalid"])
        self.assertEqual(
            self.codes_for(payloads, {"mod/art/card.rgba": "PNG"}), ["campaign-picture-invalid"]
        )

    def test_undeclared_picture_is_refused(self) -> None:
        payloads = {
            "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"name=Long Night\npicture=art/missing.rgba\nmission=c1 1\n",
        }
        self.assertEqual(self.codes_for(payloads), ["campaign-picture-invalid"])

    def test_declared_missing_picture_stays_file_missing_only(self) -> None:
        payloads = {
            "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"name=Long Night\npicture=art/missing.rgba\nmission=c1 1\n",
        }
        extra = {
            "mod/art/missing.rgba": {
                "sha256": "0" * 64,
                "bytes": 44,
                "format": "MW3H-v1",
            }
        }
        self.assertEqual(self.codes_for(payloads, extra_files=extra), ["file-missing"])

    def test_bad_mw3h_and_1024_limit(self) -> None:
        bad_images = {
            "bad magic": self.mw3h(2, 2, magic=b"NOPE"),
            "truncated": self.mw3h(2, 2, body_delta=-4),
            "bad uvs": self.mw3h(2, 2, uvs=(0.8, 0.0, 0.2, 1.0)),
            "width over 1024": self.mw3h(1025, 1),
            "height over 1024": self.mw3h(1, 1025),
        }
        for label, image in bad_images.items():
            with self.subTest(case=label):
                payloads = {
                    "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
                    "mod/camp.txt": b"name=Long Night\npicture=art/card.rgba\nmission=c1 1\n",
                    "mod/art/card.rgba": image,
                }
                codes = self.codes_for(payloads, {"mod/art/card.rgba": "MW3H-v1"})
                self.assertEqual(codes, ["campaign-picture-invalid"])

    def test_bad_picture_lines_and_duplicates(self) -> None:
        bad_campaigns = {
            "empty": b"name=X\npicture=\nmission=c1 1\n",
            "duplicate": b"name=X\npicture=art/card.rgba\npicture=art/card.rgba\nmission=c1 1\n",
            "escape": b"name=X\npicture=../card.rgba\nmission=c1 1\n",
            "uppercase ext": b"name=X\npicture=art/card.RGBA\nmission=c1 1\n",
            "non-rgba": b"name=X\npicture=art/card.png\nmission=c1 1\n",
            "no stem": b"name=X\npicture=art/.rgba\nmission=c1 1\n",
        }
        for label, text in bad_campaigns.items():
            with self.subTest(case=label):
                payloads = {
                    "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
                    "mod/camp.txt": text,
                    "mod/art/card.rgba": self.mw3h(2, 2),
                }
                codes = self.codes_for(payloads, {"mod/art/card.rgba": "MW3H-v1"})
                self.assertEqual(codes, ["campaign-picture-invalid"])

    def test_links_and_text_size_cap_are_refused(self) -> None:
        payloads = {
            "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
            "mod/camp.txt": b"name=Long Night\npicture=art/card.rgba\nmission=c1 1\n",
            "mod/art/card.rgba": self.mw3h(2, 2),
        }
        folder = self.build_pack(payloads, {"mod/art/card.rgba": "MW3H-v1"})
        for linked in (
            folder / "mod/mod.txt",
            folder / "mod/camp.txt",
            folder / "mod/art",
            folder / "mod/art/card.rgba",
        ):
            with self.subTest(linked=linked.name):
                with patch.object(Path, "is_symlink", lambda path, target=linked: path == target):
                    codes = [problem.code for problem in check_pack.check_pack(folder)]
                self.assertEqual(codes, ["campaign-picture-invalid"])

        oversize = b"name=Long Night\npicture=art/card.rgba\nmission=c1 1\n" + (
            b"#" * (check_pack.MAX_CAMPAIGN_TEXT_BYTES + 1)
        )
        codes = self.codes_for(
            {
                "mod/mod.txt": b"name=Camp\ncampaign=camp.txt\n",
                "mod/camp.txt": oversize,
                "mod/art/card.rgba": self.mw3h(2, 2),
            },
            {"mod/art/card.rgba": "MW3H-v1"},
        )
        self.assertEqual(codes, ["campaign-picture-invalid"])


if __name__ == "__main__":
    unittest.main()
