"""Asset-free donor contract instances and structural assertions used by release tests.

The repository has no JSON Schema validator dependency. This checks the vocabulary
used by these contracts; it is deliberately a test helper, not an admission validator.
"""

import copy
import json
import math
import re


def require_instance(value, contract, root=None, path="$"):
    """Check a contract instance, failing closed on unsupported schema keywords."""
    root = root or contract
    supported = {
        "$schema", "$id", "$defs", "$ref", "title", "description", "type", "const", "enum",
        "anyOf", "oneOf", "allOf", "not", "required", "properties", "additionalProperties",
        "propertyNames", "minProperties", "maxProperties", "items", "minItems", "maxItems",
        "uniqueItems", "minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum",
        "minLength", "maxLength", "pattern",
    }
    assert not (set(contract) - supported), (path, "unsupported keywords", set(contract) - supported)
    if "$ref" in contract:
        reference = contract["$ref"]
        assert reference.startswith("#/$defs/"), reference
        require_instance(value, root["$defs"][reference.removeprefix("#/$defs/")], root, path)

    def accepts(branch):
        try:
            require_instance(value, branch, root, path)
            return True
        except AssertionError:
            return False

    if "anyOf" in contract:
        assert any(accepts(branch) for branch in contract["anyOf"]), (path, "anyOf", value)
    if "oneOf" in contract:
        assert sum(accepts(branch) for branch in contract["oneOf"]) == 1, (path, "oneOf", value)
    if "allOf" in contract:
        assert all(accepts(branch) for branch in contract["allOf"]), (path, "allOf", value)
    if "not" in contract:
        assert not accepts(contract["not"]), (path, "not", value)
    if "const" in contract:
        expected = contract["const"]
        assert (type(value) is bool) == (type(expected) is bool) and value == expected, (path, "const", value)
    if "enum" in contract:
        assert value in contract["enum"], (path, "enum", value)
    kind = contract.get("type")
    if kind is not None:
        matches = {
            "object": isinstance(value, dict), "array": isinstance(value, list),
            "string": isinstance(value, str), "null": value is None, "boolean": type(value) is bool,
            "integer": type(value) in (int, float) and math.isfinite(value) and int(value) == value,
            "number": type(value) in (int, float) and math.isfinite(value),
        }
        assert matches[kind], (path, "type", kind, value)
    if isinstance(value, dict):
        assert set(contract.get("required", ())) <= set(value), (path, "required", value)
        assert contract.get("minProperties", 0) <= len(value) <= contract.get("maxProperties", math.inf), path
        properties = contract.get("properties", {})
        for key, item in value.items():
            if "propertyNames" in contract:
                require_instance(key, contract["propertyNames"], root, path + ".<key>")
            if key in properties:
                require_instance(item, properties[key], root, path + "." + key)
            else:
                additional = contract.get("additionalProperties", True)
                assert additional is not False, (path, "additionalProperties", key)
                if isinstance(additional, dict):
                    require_instance(item, additional, root, path + "." + key)
    elif isinstance(value, list):
        assert contract.get("minItems", 0) <= len(value) <= contract.get("maxItems", math.inf), (path, "items", len(value))
        if contract.get("uniqueItems"):
            encoded = [json.dumps(item, sort_keys=True) for item in value]
            assert len(set(encoded)) == len(encoded), (path, "uniqueItems")
        if "items" in contract:
            for index, item in enumerate(value):
                require_instance(item, contract["items"], root, f"{path}[{index}]")
    elif isinstance(value, str):
        assert contract.get("minLength", 0) <= len(value) <= contract.get("maxLength", math.inf), (path, "length")
        if "pattern" in contract:
            assert re.search(contract["pattern"], value), (path, "pattern", value)
    elif type(value) in (int, float):
        assert math.isfinite(value), (path, "finite")
        assert contract.get("minimum", -math.inf) <= value <= contract.get("maximum", math.inf), (path, "bounds", value)
        assert contract.get("exclusiveMinimum", -math.inf) < value < contract.get("exclusiveMaximum", math.inf), path


def contract_instances(root):
    """Explicit minimum records plus a real authored Bastion native controller."""
    digest = "a" * 64
    file = {"path": "input.bin", "sha256": digest, "bytes": 12}
    basis = {"forward": "+X", "up": "+Z", "storage": "row-major", "vectors": "column", "units": 1}
    native_basis = dict(basis, forward="-Z", up="+Y")
    controller = json.loads((root / "tests/fixtures/complete-mech/payload/mod/zbd/mechlib/mech_bastion.flt.json").read_text())
    controller.update(version=1, lod=0, basis=native_basis, controls=[], emitters=[], references={})
    instances = {
        "donor-import": dict(version=1, run="import-001", source_kind="file", basis=basis,
                             exterior=file, cockpit=None, skeleton=None, textures={}, sockets={},
                             inputs={"mesh": file}, tools=[], omissions={}),
        "donor-skeleton": dict(version=1, run="import-001", basis=basis, joints={}, sockets={}),
        "donor-fit": dict(version=1, model="bastion", motion_donor=None, target_height=None,
                          donor_import=None, stock_summary=None, loadout_sha256=None, accepted=None),
        "donor-fit-report": dict(version=1, run="fit-001", basis=native_basis, inputs={}, preset=file,
                                 tools=[], candidate=file, lods=[file, file], cockpit=None,
                                 counts=dict(source_triangles=12, lod0_triangles=12, lod1_triangles=12,
                                             source_corners=36, prepared_corners=36, reserved_bytes=46080),
                                 seams={}, warnings=[], refusals=[], height=12, height_error=0,
                                 boundary_position_tolerance=1e-6, boundary_uv_tolerance=1e-6,
                                 boundary_normal_tolerance=1e-4),
        "mw3-controller": controller,
        "donor-provenance": dict(version=1, identity=dict(game="file", build="authored", edition=None),
                                 inputs={"mesh": file}, containers={}, indices={}, members={}, outputs={},
                                 tools=[], transformations=[], licences={}, omissions={}),
        "donor-loadout": dict(version=1, definition_sha256=None, configurations={}, equipment={},
                              canned_effects={}, omissions=[]),
        "stock-summary": dict(version=1, run="read-001", motion_donor="orion", stock_build="1.2",
                              runtime=file, stock_inputs={}, containers={}, members={}, definition=file,
                              controllers=[file, file], motions={key: file for key in ("stand", "step", "walk", "trot", "run", "limp")}),
        "stock-inventory-input": dict(version=1, roster="bastion", model="bastion", omissions=[]),
        "stock-inventory": dict(version=1, roster="bastion", model="bastion", omissions=[], definition=file,
                                mod=file, own_resources={}, runtime=file, stock_inputs={}, worlds=["world0"],
                                stock_services={}, soils=[dict(kind=kind, slot=slot, source="stock", name="soil")
                                for kind in ("sound", "effect") for slot in ("default", "water", "grass", "dirt", "mud", "concrete", "snow", "mech", "lava", "silt", "noslip")], failures=[]),
        "prepare-export-report": dict(version=1, run="prepare-001", engine_mode="development", prepared_source="source",
                                      inventory=file, provenance=file, inputs={}, runtime=file,
                                      stock_inputs={}, outputs={}, tools=[], warnings=[]),
        "donor-import-request": dict(version=1, source_kind="file", input="D:/Art/mech.glb", output="D:/A/donor/1"),
        "mw3-read-controller-request": dict(version=1, motion_donor="orion", output="D:/A/mw3/1"),
        "donor-fit-request": dict(version=1, **{"import": "D:/A/donor/1/donor-import.json"}, summary="D:/A/mw3/1/stock-summary.json",
                                  settings="D:/A/fit.json", output="D:/A/fit/1"),
        "prepare-export-request": dict(version=1, project="D:/A/project.json", source=None, summary="D:/A/mw3/1/stock-summary.json",
                                       definition="D:/A/mw3/1/definition.json", loadout="D:/A/loadout.json", settings="D:/A/fit.json",
                                       conversion="D:/A/build/convert-001/report.json", normal_recipe=None, markers=None,
                                       engine_mode="development", output="D:/A/build/prepare-001"),
        "donor-import-engine-gates": dict(
            version=1,
            first_release=dict(stock_shares_v1=None, cockpit_visual_v1=None),
            evidence=dict(
                stock_shares_v1=dict(commit=None, notes="Unassigned until the release maintainer assigns the first stock-sharing release."),
                cockpit_visual_v1=dict(commit=None, notes="Unassigned until the release maintainer assigns the first cockpit-visual release."),
            ),
        ),
    }
    return copy.deepcopy(instances)
