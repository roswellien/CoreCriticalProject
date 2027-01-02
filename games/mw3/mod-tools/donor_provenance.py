"""Write build-only provenance without assigning a licence to imported art."""

from __future__ import annotations

import copy
import hashlib
from pathlib import Path

from donor_closure import inventory, record, write_json
from donor_definition import require
from mw3_donor import _schema


def output_records(source):
    result = {}
    for number, (path, item) in enumerate(inventory(source).items()):
        if item["directory"] or path == "donor-provenance.json":
            continue
        require(not path.startswith("payload/") or not Path(path).name.endswith("-report.json"),
                "Build-only report is forbidden in payload.")
        result[f"output_{number:04}"] = dict(path=path, role=role(path),
                                             bytes=item["bytes"], sha256=item["sha256"])
    return result


def role(path):
    if path == "mech-source.json":
        return "recipe"
    if path == "donor-provenance.json":
        return "provenance"
    require(path.startswith("payload/"), f"Unexpected prepared metadata {path}.")
    name = Path(path).name
    require(name not in {"cockpit-visual.json", "cockpit-report.json", "stock-inventory.json"},
            f"Build-only metadata cannot enter payload: {name}.")
    if name == "pack.json":
        return "manifest"
    if name == "LICENSE.txt":
        return "licence"
    if path.startswith("payload/visuals/"):
        extension = Path(path).suffix
        require(extension in {".bwmesh", ".bwtex", ".bwnrm", ".json"}, "Unknown visual role.")
        return {".bwmesh": "hd-mesh", ".bwtex": "hd-textures", ".bwnrm": "hd-normals", ".json": "hd-marks"}[extension]
    if path.endswith("/materials.json"):
        return "native-materials"
    if "/mechlib/" in path and name.endswith(".flt.json"):
        return "native-base"
    if "/motion/" in path:
        return "native-motion"
    if "/reader/dfn_" in path or "/zbd/dfn_" in path:
        return "definition"
    if name == "mod.txt":
        return "roster"
    if name == "mech-stock-shares.json":
        return "stock-shares"
    if "/anim/" in path:
        return "own-effect"
    if name == "named-overlays.json" or "/images/" in path or "/sounds/" in path:
        return "own-media"
    raise ValueError(f"Unknown prepared destination role: {path}.")


def write_provenance(source, imported, summary, inputs, tools, settings_hash, omissions,
                     transformations=None):
    _schema(imported, "donor-import")
    _schema(summary, "stock-summary")
    outputs = output_records(source)
    containers = copy.deepcopy(imported.get("containers", {}))
    indices = copy.deepcopy(imported.get("indices", {}))
    members = copy.deepcopy(imported.get("members", {}))
    # MW5's one archive is over 100 GB. The importer hashes its index and every file it
    # reads from it, which identifies the source without reading the whole archive.
    unhashed = set()
    for identity, member in members.items():
        require(member.get("index") is None or member["index"] in indices,
                f"Provenance is missing source index for {identity}.")
        if member["container"] not in containers:
            require(member.get("index") is not None,
                    f"Provenance can't identify source file {member['container']} for {identity}. Import the mech again.")
            unhashed.add(member["container"])
    # Prefix MW3 identities so they cannot collide with the imported game's banks.
    require(not any(name.startswith("mw3_") for name in containers),
            "An imported source file has a name that is reserved for MW3's own files.")
    containers.update({"mw3_" + key: copy.deepcopy(value) for key, value in summary["containers"].items()})
    for identity, item in summary["members"].items():
        member = copy.deepcopy(item)
        member["container"] = "mw3_" + member["container"]
        member["index"] = None
        members["mw3_" + identity] = member
    omission_records = {}
    for identity, item in imported.get('omissions', {}).items():
        key = 'import_' + identity
        if len(key) > 128:
            key = 'import_' + hashlib.sha256(identity.encode()).hexdigest()
        omission_records[key] = copy.deepcopy(item)
    for container in sorted(unhashed):
        omission_records['container_hash_' + container] = dict(
            reason='The whole archive was not hashed. Its index and every file read from it were.',
            context='prepare-export')
    omission_records.update({key: dict(reason=value, context='prepare-export') for key, value in omissions.items()})
    transformations = list(transformations or [])
    transformations.append(dict(operation='prepare-export',
        inputs=[item['sha256'] for item in inputs.values()],
        outputs=[item['sha256'] for item in outputs.values()], settings_sha256=settings_hash))
    result = dict(version=1, identity=copy.deepcopy(imported["identity"]), inputs=inputs,
                  containers=containers, indices=indices, members=members, outputs=outputs,
                  tools=list(imported['tools']) + tools, transformations=transformations,
                  licences={"resource_rights": dict(name="Source content retains its original rights",
                    text="payload/LICENSE.txt", scope=list(outputs))},
                  omissions=omission_records)
    _schema(result, "donor-provenance")
    path = Path(source) / "donor-provenance.json"
    write_json(path, result)
    return path
