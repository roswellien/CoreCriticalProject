"""Propose a rigid donor fit in a new immutable run, without accepting a project.

Skinning is evaluated in the source skeleton before triangles acquire a single
runtime owner. Model proportions are preserved; only rotations and uniform scale
are allowed. All saved geometry and UI coordinates use +X forward and +Z up.
"""

from __future__ import annotations

import copy
import hashlib
import json
import math
import os
import re
import shutil
import tempfile
from collections import defaultdict
from itertools import combinations
from pathlib import Path

import numpy as np

from donor_body_height import body_height, controller_triangles, scene_triangles
from donor_lod import reduce_scene, validate_authored_scene
from mech_model_converter.data import (
    Budget, MAX_ALLOCATION_BYTES, fields, identity, matrix, normal, point, read_json, require,
)
from mech_model_converter.glb import Glb, MAX_DEPTH
from mw3_donor import _schema, decode, local_path

DATA = Path(__file__).with_name("donor_data")
# Native row-vector fields are transposed on read, then this basis is applied
# once. The reverse conversion is used only when writing native controllers.
NATIVE_TO_DONOR = np.array([[0, 0, -1, 0], [-1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 0, 1]], float)
DONOR_BASIS = dict(forward="+X", up="+Z", storage="row-major", vectors="column", units=1)

# Studio mentions thin parts above the body when they add more than this share of the height.
THIN_PARTS_WORTH_A_NOTE = 0.02


class FitError(ValueError):
    def __init__(self, context, message, ids=None):
        super().__init__(f"{context}: {message}")
        self.context, self.detail, self.ids = context, message, list(ids or [context])


def _check(condition, context, message, ids=None):
    if not condition:
        raise FitError(context, message, ids)


def _hash(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _short_list(names, most=5):
    """Name the first few things, so that one message never fills the window."""
    shown = ", ".join(names[:most])
    return shown if len(names) <= most else f"{shown} and {len(names)-most} more"


def _file(path, root):
    return {"path": Path(path).relative_to(root).as_posix(), "sha256": _hash(path), "bytes": Path(path).stat().st_size}


def _write(path, document):
    with Path(path).open("w", encoding="utf-8", newline="\n") as stream:
        for chunk in json.JSONEncoder(allow_nan=False, separators=(",", ":")).iterencode(document):
            stream.write(chunk)


def _verified(root, record):
    relative = record["path"]
    _check(isinstance(relative, str) and not Path(relative).is_absolute() and "\\" not in relative
           and ":" not in relative and all(p not in ("", ".", "..") for p in relative.split("/")),
           "path", "Unsafe relative input path.")
    path = local_path(root / relative)
    _check(path.is_file(), relative, "Input file is missing.")
    _check(("bytes" not in record or path.stat().st_size == record["bytes"]) and _hash(path) == record["sha256"],
           relative, "Input changed; import or read the donor again.")
    return path


def _array(value):
    return np.array(matrix(value, "matrix"), dtype=float).reshape(4, 4)


def _position(transform):
    return transform[:3, 3].tolist()


def _translation(position):
    value = np.eye(4)
    value[:3, 3] = position
    return value


def _quaternion(values, context):
    values = np.asarray(values, dtype=float)
    _check(values.shape == (4,) and np.isfinite(values).all() and abs(float(values @ values)-1) < 1e-4,
           context, "Expected a normalized [x,y,z,w] quaternion.")
    x, y, z, w = values
    result = np.eye(4)
    result[:3, :3] = [[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                       [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                       [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]]
    return result


def _align(first, second):
    first, second = np.asarray(first, float), np.asarray(second, float)
    _check(np.linalg.norm(first) > 1e-8 and np.linalg.norm(second) > 1e-8,
           "segment", "A joint segment has zero length.")
    first, second = first/np.linalg.norm(first), second/np.linalg.norm(second)
    cosine = float(first @ second)
    if cosine > 1-1e-12:
        return np.eye(4)
    axis = np.cross(first, second)
    if cosine < -1+1e-10:
        axis = np.cross(first, [1, 0, 0] if abs(first[0]) < .9 else [0, 1, 0])
    axis /= np.linalg.norm(axis)
    angle = math.acos(max(-1.0, min(1.0, cosine)))
    return _quaternion([*(axis*math.sin(angle/2)), math.cos(angle/2)], "alignment")


def source_basis(basis):
    """Return a proper rotation, keeping source bind/pose math in source space."""
    forward, up = basis["forward"], basis["up"]
    if (forward, up) == ("+X", "+Z"):
        return np.eye(4)
    if (forward, up) == ("+X", "+Y"):
        return np.array([[1,0,0,0],[0,0,-1,0],[0,1,0,0],[0,0,0,1]], float)
    if (forward, up) == ("-Z", "+Y"):
        return NATIVE_TO_DONOR.copy()
    raise FitError("basis", "The file does not say which way the model faces. Choose the direction it faces, then fit again.")


def basis_from_sides(basis, skeleton, direct):
    """Work out which way a model faces from where its named left and right joints are.

    Some MW5 exports leave the forward axis open. With the up axis known, the side
    that the left joints are on settles it. Returns None when it does not, or when one
    pair of joints contradicts the others: then a person has to say it.
    """
    places = {owner: np.asarray(_array(skeleton["joints"][key]["rest"]))[:3,3] for key, owner in direct.items()}
    directions = []
    for part in ("Thigh", "Calf", "Foot0", "Upperarm"):
        left, right = places.get(f"{part}_Left"), places.get(f"{part}_Right")
        if left is None or right is None:
            continue
        across = left-right
        length = np.linalg.norm(across)
        if length > 1e-8:
            # Every pair counts the same. Wide arms would otherwise outvote the legs.
            directions.append(across/length)
    if not directions or basis["up"] != "+Y":
        return None
    average = np.mean(directions, axis=0)
    average_length = np.linalg.norm(average)
    if average_length <= 1e-8:
        return None
    for forward in ("+X", "-Z"):
        known = dict(basis, forward=forward)
        # In donor space the left side is +Y.
        to_left = source_basis(known)[1,:3]
        # 0.95 allows a stance that is not quite even. 0.8 is about 37 degrees: one leg may
        # stand ahead of the other, but no pair may point along another axis.
        if average @ to_left/average_length >= .95 and min(one @ to_left for one in directions) >= .8:
            return known
    return None


def _native_local(node):
    transform = node.get("data", {}).get("Object3d", {}).get("transform")
    if transform is None or transform == "Initial":
        return np.eye(4)
    if "Matrix" in transform:
        data = transform["Matrix"]
    elif "RotateTranslateScale" in transform:
        data = transform["RotateTranslateScale"]
        if data.get("original") is not None:
            data = data["original"]
        else:
            from editor.core.extract_assets_3d import make_transform_matrix
            return np.asarray(make_transform_matrix(data["translate"], data["rotate"], data["scale"]), float)
    else:
        raise FitError(node["name"], "Unsupported native controller transform.")
    result = np.eye(4)
    for row in range(3):
        for col in range(4):
            result[row, col] = data[f"r{col}{row}"]
    return result


def controller_standing(controller, motion):
    """Native motion quaternions store scalar first, despite x/y/z/w labels."""
    nodes = controller["nodes"]
    names = [node["name"].lower() for node in nodes]
    _check(len(names) == len(set(names)), "controller", "Duplicate native node names.")
    locals_ = [_native_local(node) for node in nodes]
    for part in motion.get("parts", []):
        name = part["name"].lower()
        if name not in names:
            continue
        _check(bool(part.get("frames")), name, "Standing motion has no frame.")
        frame = part["frames"][0]
        q = frame["rotation"]
        value = _quaternion([q["y"], q["z"], q["w"], q["x"]], name)
        value[:3, 3] = [frame["translation"][axis] for axis in "xyz"]
        locals_[names.index(name)] = value
    worlds, active = {}, set()
    def visit(index):
        _check(index not in active, "controller", "Cycle in native controller.")
        if index in worlds:
            return worlds[index]
        active.add(index)
        parents = nodes[index]["parent_indices"]
        _check(len(parents) <= 1, nodes[index]["name"], "Ambiguous native parent.")
        if parents:
            parent = parents[0]
            _check(type(parent) is int and 0 <= parent < len(nodes) and
                   nodes[parent]["child_indices"].count(index) == 1,
                   nodes[index]["name"], "Inconsistent native parent links.")
            world = visit(parent) @ locals_[index]
        else:
            world = locals_[index]
        worlds[index] = world
        active.remove(index)
        return world
    for index in range(len(nodes)):
        visit(index)
    return {name: NATIVE_TO_DONOR @ worlds[index] for index, name in enumerate(names)}, worlds


def _game_reference(standing):
    """Return a standing control frame in the form the game's visual solver compares with.

    The solver expresses every live native frame N in donor axes on both sides,
    axis @ N @ inverse(axis), and turns a part by the change from its reference.
    controller_standing() returns axis @ N, which is right for positions and
    aiming directions, but as a reference it would turn every part by the axis
    change itself. An upright MW3 control has an upright reference in this form.
    """
    return standing @ np.linalg.inv(NATIVE_TO_DONOR)


def _srgb_colour(linear):
    """Encode a linear glTF colour for a project; alpha has no encoding."""
    encoded = [12.92*value if value <= 0.0031308 else 1.055*value**(1/2.4)-0.055 for value in linear[:3]]
    return encoded + list(linear[3:])


def _has_direction(frame):
    return bool(np.all(np.linalg.norm(frame[:3,:3], axis=0) > 1e-10))


def _without_scale(frame, context):
    """Keep a fitted frame's place and direction, and drop the fit's scale."""
    result = frame.copy()
    for column in range(3):
        length = np.linalg.norm(result[:3,column])
        _check(length > 1e-10, context, "Singular fitted rotation.")
        result[:3,column] /= length
    return result


def _seam_motion(canonical_data, positions, degrees):
    """World motion of every bone when the preset's joints turn, parents first."""
    motion = {}
    planted = canonical_data.get("planted_bones", [])
    above_foot = {child: parent for parent, child in canonical_data["segments"] if child in planted}
    for bone in canonical_data["bones"]:
        name, pivot = bone["name"], positions[bone["name"]][:3,3]
        angle = math.radians(degrees.get(name, 0))
        axis = np.array([0,0,1] if name == "Torso_Twist" else [0,1,0])
        turn = _quaternion([*(axis*math.sin(angle/2)), math.cos(angle/2)], name)
        own = _translation(pivot) @ turn @ _translation(-pivot)
        motion[name] = motion.get(bone["parent"], np.eye(4)) @ own
        if name in above_foot:
            # MW3 hangs feet from the hip, but the game keeps each ankle on its
            # calf and the sole level. So the foot follows the ankle, unturned.
            ankle = np.append(pivot, 1)
            motion[name] = _translation((motion[above_foot[name]] @ ankle - ankle)[:3])
    return motion


def _definition_value(definition, key):
    if isinstance(definition, list):
        if key in definition:
            index = definition.index(key)
            if index+1 < len(definition):
                values = definition[index+1]
                if isinstance(values, list) and values:
                    return values[0]
        for item in definition:
            result = _definition_value(item, key)
            if result is not None:
                return result
    return None


def _controller_geometry(controller, worlds):
    positions = []
    for index, node in enumerate(controller["nodes"]):
        model = node.get("model_index")
        if model is not None:
            _check(type(model) is int and 0 <= model < len(controller["models"]), node["name"], "Invalid native model index.")
            for vertex in controller["models"][model]["vertices"]:
                positions.append((NATIVE_TO_DONOR @ worlds[index] @ np.array([vertex[a] for a in "xyz"]+[1]))[:3])
    _check(bool(positions), "controller", "Stock standing model has no geometry.")
    return np.asarray(positions)


def map_joints(skeleton, aliases, corrections):
    """Structural matches win; auxiliary and weapon bones inherit an ancestor."""
    joints = skeleton["joints"]
    canonical, inherited = {}, {}
    names = {}
    for key, joint in joints.items():
        _check(joint["name"] not in names, key, "Ambiguous source joint name.")
        names[joint["name"]] = key
        matched = corrections.get(key, aliases.get(joint["name"]))
        if matched is not None:
            canonical[key] = matched
    for key in joints:
        current, seen = key, set()
        while current is not None and current not in canonical:
            _check(current in joints and current not in seen, key, "Missing parent or cycle in source skeleton.")
            seen.add(current)
            current = joints[current]["parent"]
        if current is not None:
            inherited[key] = canonical[current]
    _check(all(key in joints for key in corrections), "joint_mappings", "A corrected joint ID no longer exists.")
    return canonical, inherited, names


def seed_rigid_attachments(scene, reader, skeleton):
    """Bind unskinned meshes only when the source graph proves joint ownership.

    Glb.scene has already applied an unskinned mesh's full source-world placement.
    Its ancestor joint's posed-world * inverse-bind delta therefore moves that
    complete attachment before cutting, just like an explicitly rigid skin.
    """
    nodes = reader.doc.get("nodes", [])
    joint_names = {joint["name"]:key for key,joint in skeleton["joints"].items()}
    joint_nodes = {}
    for skin in reader.doc.get("skins", []):
        for index in skin["joints"]:
            name = nodes[index].get("name")
            if name in joint_names:
                joint_nodes[index] = joint_names[name]
    parents = {}
    for index,node in enumerate(nodes):
        for child in node.get("children", []):
            _check(child not in parents, "source graph", "Ambiguous attachment parent.")
            parents[child] = index
    mesh_nodes = {node.get("name",f"node_{index}"):index for index,node in enumerate(nodes)
                  if "mesh" in node and "skin" not in node}
    assignments = {}
    for object_index,obj in enumerate(scene["objects"]):
        node_index = mesh_nodes.get(obj["name"])
        if node_index is None or any(corner["weights"] for corner in obj["vertices"]):
            continue
        ancestor, seen = node_index, set()
        while ancestor not in joint_nodes and ancestor in parents:
            _check(ancestor not in seen,obj["name"],"Cycle in attachment ancestry.")
            seen.add(ancestor)
            ancestor = parents[ancestor]
        if ancestor not in joint_nodes:
            # Unparented faces retain empty weights and require explicit user
            # assignments. A nearby joint is not evidence of rigid ownership.
            continue
        joint_id = joint_nodes[ancestor]
        source_name = skeleton["joints"][joint_id]["name"]
        for corner in obj["vertices"]:
            corner["weights"] = [[source_name,1.0]]
        for offset in range(0,len(obj["vertices"]),3):
            assignments[f"face_{object_index}_{offset//3}"] = {
                "joint":joint_id,"reason":"unskinned mesh inherits its actual source joint ancestor"}
    return assignments


def select_joints(skeleton, aliases, direct, canonical_data, settings):
    """Pick the source joint each canonical bone turns around.

    A joint match says which bone owns a joint's faces. Several joints may share a
    bone, but only one of them can be its turning point: the joint that carries
    the bone's own name. To turn around another joint, match that named joint to a
    different bone or set a pivot. MW5 feet have several toe joints with the same
    owner; the name listed first in the joint table wins, whatever the file's order.
    """
    selected = {}
    preference = {alias: place for place, alias in enumerate(aliases)}
    for bone in canonical_data["bones"]:
        name = bone["name"]
        matches = [key for key, owner in direct.items() if owner == name]
        named = [key for key in matches if aliases.get(skeleton["joints"][key]["name"]) == name]
        named.sort(key=lambda key: preference[skeleton["joints"][key]["name"]])
        # Guessing between unnamed joints could quietly move a hip to the ground.
        _check(bool(named) or len(matches) <= 1 or name in settings.get("pivots", {}), name,
               f"Joints {', '.join(matches)} all belong to this bone. Keep one, or give the bone a pivot.", matches)
        if matches:
            selected[name] = (named or matches)[0]
    return selected


def pose_source(skeleton, selected, canonical_data, references, basis, settings):
    """Rotate complete source subtrees, retaining original local segment lengths."""
    joints = skeleton["joints"]
    original = {key: _array(joint["rest"]) for key, joint in joints.items()}
    worlds = {key: value.copy() for key, value in original.items()}
    def descendants(root):
        result = [root]
        for key, joint in joints.items():
            current, seen = joint["parent"], set()
            while current is not None:
                _check(current in joints and current not in seen, key, "Invalid source joint hierarchy.")
                seen.add(current)
                if current == root:
                    result.append(key)
                    break
                current = joints[current]["parent"]
        return result
    controls = {row["name"]: row["control"] for row in canonical_data["bones"]}
    # Aim articulated chains toward the selected donor's standing segments.
    # The source vectors keep their own length; no joint translation is solved.
    for parent, child in canonical_data["segments"]:
        if parent not in selected or child not in selected:
            continue
        first, second = selected[parent], selected[child]
        source_direction = worlds[second][:3,3] - worlds[first][:3,3]
        if np.linalg.norm(source_direction) <= 1e-8:
            continue
        parent_control, child_control = controls[parent], controls[child]
        if parent_control in references and child_control in references and parent_control != child_control:
            target = (np.linalg.inv(basis) @ np.append(references[child_control][:3,3]-references[parent_control][:3,3], 0))[:3]
        elif parent.startswith("Upperarm"):
            target = (np.linalg.inv(basis) @ np.array([0,0,-1,0]))[:3]
        else:
            continue
        rotation = _align(source_direction, target)
        pivot = _translation(worlds[first][:3,3])
        delta = pivot @ rotation @ np.linalg.inv(pivot)
        for key in descendants(first):
            worlds[key] = delta @ worlds[key]
    # Native hands are the elbow controls. Aim the lower arm along that control's
    # standing forward axis, rather than aiming it along shoulder-to-elbow.
    # A missing hand can still use the format's authored local forward axis.
    for aim in canonical_data.get("orientation_aims", []):
        if aim["bone"] not in selected or aim["control"] not in references:
            continue
        key = selected[aim["bone"]]
        child = selected.get(aim["child"])
        direction = worlds[child][:3,3]-worlds[key][:3,3] if child else np.zeros(3)
        if np.linalg.norm(direction) <= 1e-8:
            direction = worlds[key][:3,:3] @ np.asarray(aim["source_axis"],float)
        target = (np.linalg.inv(basis) @ references[aim["control"]] @ np.array(aim["target_axis"]+[0]))[:3]
        pivot = _translation(worlds[key][:3,3])
        delta = pivot @ _align(direction,target) @ np.linalg.inv(pivot)
        for descendant in descendants(key):
            worlds[descendant] = delta @ worlds[descendant]
    # MW3 feet are controlled independently under the hip. Retargeting a calf
    # must not roll a source's planted soles onto their heels. Restore the source
    # foot orientation around its new ankle, before applying user corrections.
    for name in canonical_data.get("planted_bones", []):
        if name not in selected:
            continue
        key = selected[name]
        rotation = np.eye(4)
        rotation[:3,:3] = original[key][:3,:3] @ np.linalg.inv(worlds[key][:3,:3])
        pivot = _translation(worlds[key][:3,3])
        delta = pivot @ rotation @ np.linalg.inv(pivot)
        for child in descendants(key):
            worlds[child] = delta @ worlds[child]
    for key, quaternion in settings.get("pose_rotations", {}).items():
        _check(key in joints, key, "Corrected pose joint no longer exists.")
        pivot = worlds[key]
        delta = pivot @ _quaternion(quaternion, key) @ np.linalg.inv(pivot)
        for child in descendants(key):
            worlds[child] = delta @ worlds[child]
    for key, joint in joints.items():
        parent = joint["parent"]
        if parent is not None:
            before = np.linalg.norm(original[key][:3,3]-original[parent][:3,3])
            after = np.linalg.norm(worlds[key][:3,3]-worlds[parent][:3,3])
            _check(abs(before-after) <= max(1e-7, before*1e-6), key, "Pose stretched a source segment.")
    return original, worlds


def rigid_triangles(scene, skeleton, original, posed, mapping, names, settings):
    """Evaluate all original influences, then sum mapped weights per whole face."""
    transforms = {}
    for key, joint in skeleton["joints"].items():
        bind = _array(joint["inverse_bind"])
        _check(np.max(np.abs(original[key] @ bind - np.eye(4))) < 1e-3, key, "Source rest and inverse bind disagree.")
        transforms[key] = posed[key] @ bind
    objects, faces, rest_points = {}, {}, defaultdict(list)
    overrides = {}
    for part_id, assignment in settings.get("part_assignments", {}).items():
        for face_id in assignment["faces"]:
            _check(face_id not in overrides, face_id, "Face assigned to multiple parts.")
            overrides[face_id] = (part_id, assignment["joint"])
    seen_faces = set()
    for object_index, obj in enumerate(scene["objects"]):
        for offset in range(0, len(obj["vertices"]), 3):
            face_id = f"face_{object_index}_{offset//3}"
            seen_faces.add(face_id)
            totals, evaluated = defaultdict(float), []
            for corner_index, corner in enumerate(obj["vertices"][offset:offset+3]):
                position, direction = np.zeros(3), np.zeros(3)
                weights = corner["weights"]
                _check(bool(weights) or not skeleton["joints"], face_id, "Corner has zero skin weights.")
                total = sum(float(weight) for _, weight in weights)
                _check(not weights or abs(total-1) <= 1e-5, face_id, "Normalize source corner weights before fitting.")
                for name, weight in weights:
                    _check(math.isfinite(weight) and 0 <= weight <= 1, face_id, "Invalid source influence.")
                    if weight == 0:
                        continue
                    key = names.get(name, name)
                    _check(key in mapping and key in transforms, face_id, f"Unmapped influence {key}; assign a joint match.", [face_id,key])
                    totals[mapping[key]] += weight
                    transform = transforms[key]
                    position += weight * (transform @ np.array(corner["position"]+[1]))[:3]
                    direction += weight * np.asarray(normal(transform.reshape(-1).tolist(), corner["normal"], face_id))
                if not weights:
                    position, direction = np.asarray(corner["position"]), np.asarray(corner["normal"])
                length = np.linalg.norm(direction)
                _check(length > 1e-10, face_id, "Degenerate posed normal.")
                evaluated.append(dict(position=position.tolist(), normal=(direction/length).tolist(),
                                      uv=list(corner["uv"]), weights=[]))
            if face_id in overrides:
                part_id, owner = overrides[face_id]
            else:
                _check(bool(totals), face_id, "Assign this skeleton-less face to an explicit part and pivot.")
                ranked = sorted(totals.items(), key=lambda item: (-item[1], item[0]))
                _check(len(ranked) == 1 or ranked[0][1]-ranked[1][1] > 1e-8, face_id,
                       "Resolve tied bone ownership.", [face_id]+[row[0] for row in ranked[:2]])
                owner = ranked[0][0]
                part_id = f"part_{object_index}_{owner}"
            for source_corner, corner in zip(obj["vertices"][offset:offset+3], evaluated):
                corner["weights"] = [[owner, 1.0]]
                # Parts that touch in the imported model may part when posed, so
                # shared points are found where the model was authored.
                point_id = tuple(round(value, 7) for value in source_corner["position"])
                rest_points[point_id].append((part_id, corner["position"], corner["normal"]))
            obj_key = part_id, obj["material"]
            output = objects.setdefault(obj_key, {"name": part_id, "material": obj["material"], "vertices": []})
            output["vertices"].extend(evaluated)
            faces[face_id] = {"part": part_id, "owner": owner}
    part_owners = {}
    for face_id, face in faces.items():
        first_owner = part_owners.setdefault(face["part"], face["owner"])
        # One part is drawn by one bone, so a second owner would be lost silently.
        _check(first_owner == face["owner"], face["part"],
               f"This part already belongs to {first_owner}; give the faces moved to {face['owner']} a new part name.",
               [face["part"], face_id])
    _check(set(overrides) <= seen_faces, "part_assignments", "A corrected face ID no longer exists.", sorted(set(overrides)-seen_faces))
    seams = []
    for entries in rest_points.values():
        posed_points = {}
        for part_id, position, direction in entries:
            posed_points.setdefault(part_id, (position, direction))
        for first, second in combinations(sorted(posed_points), 2):
            seams.append(((first, second), posed_points[first][0], posed_points[second][0], posed_points[first][1]))
    return {"version":1, "objects":list(objects.values())}, faces, seams


def _transform_scene(scene, transform):
    flat = transform.reshape(-1).tolist()
    for obj in scene["objects"]:
        for corner in obj["vertices"]:
            corner["position"] = point(flat, corner["position"])
            corner["normal"] = normal(flat, corner["normal"], obj["name"])


def _knee_kind(selected, worlds, basis):
    kinds = []
    for side in ("Left", "Right"):
        keys = [selected.get(f"{part}_{side}") for part in ("Thigh", "Calf", "Foot0")]
        _check(all(keys), side, "Map thigh, calf and foot joints before fitting.")
        thigh, calf, foot = [(basis @ worlds[key])[:3,3] for key in keys]
        _check(thigh[2] > calf[2] > foot[2], side, "Source leg joints must descend toward the foot.")
        fraction = (calf[2]-thigh[2])/(foot[2]-thigh[2])
        projected = thigh[0] + fraction*(foot[0]-thigh[0])
        bend = calf[0]-projected
        _check(abs(bend) > 1e-5, f"Calf_{side}", "Knee direction is ambiguous; correct its source pose.")
        kinds.append(bend < 0)
    _check(kinds[0] == kinds[1], "knees", "Both knees must use the same forward or reverse bend.")
    return kinds[0]


def _fit_controller(controller, stock_worlds, references, lod):
    result = copy.deepcopy(controller)
    nodes = result["nodes"]
    names = [node["name"].lower() for node in nodes]
    roots = [index for index,node in enumerate(nodes) if not node["parent_indices"]]
    _check(len(roots) == 1, f"LOD {lod}", "Controller must have exactly one root.")
    start = roots[0]
    for _ in range(lod+1):
        children = nodes[start]["child_indices"]
        _check(bool(children), f"LOD {lod}", "Missing surviving constructor subtree.")
        start = children[0]
    surviving, active = set(), set()
    def collect(index):
        _check(index not in active and index not in surviving, f"LOD {lod}", "Duplicate/cyclic controller child.")
        surviving.add(index); active.add(index)
        for child in nodes[index]["child_indices"]:
            _check(type(child) is int and 0 <= child < len(nodes), f"LOD {lod}", "Invalid controller child.")
            collect(child)
        active.remove(index)
    collect(start)
    _check(all(name in names and names.index(name) in surviving for name in references), f"LOD {lod}",
           "A required reference is outside the surviving constructor subtree.")
    desired = {}
    def place(index, parent):
        """Put each control at its fitted joint; any other node rides along with its parent."""
        stock = stock_worlds[index]
        name = names[index]
        if name in references:
            desired[index] = stock.copy()
            desired[index][:3,3] = (np.linalg.inv(NATIVE_TO_DONOR) @ references[name])[:3,3]
        elif parent is None:
            desired[index] = stock.copy()
        else:
            desired[index] = desired[parent] @ np.linalg.inv(stock_worlds[parent]) @ stock
        for child in nodes[index]["child_indices"]:
            place(child, index)
    place(roots[0], None)
    for index, node in enumerate(nodes):
        parents = node["parent_indices"]
        if node["name"].lower() in references:
            local = np.linalg.inv(desired[parents[0]]) @ desired[index] if parents else desired[index]
            node.setdefault("data", {}).setdefault("Object3d", {})["transform"] = {
                "Matrix": {f"r{col}{row}":float(local[row,col]) for row in range(3) for col in range(4)}}
    controls = sorted({node["name"] for i,node in enumerate(nodes) if i in surviving and node["name"].lower() in references})
    attachments = set(controller["emitters"])
    emitters = set()
    visibility = {}
    for control in controls:
        owner = names.index(control.lower())
        # The game draws a part only while its visibility node draws. Another
        # control below this one (an arm below the torso) is a different part
        # that can be shot off, so its drawables must never stand in for ours.
        own_drawables = []
        def collect_own(index):
            if nodes[index].get("model_index") is not None:
                own_drawables.append(index)
            for child in nodes[index]["child_indices"]:
                if nodes[child]["name"].lower() not in references:
                    collect_own(child)
        collect_own(owner)
        _check(bool(own_drawables), f"LOD {lod} {control}",
               "This MW3 part has no drawable of its own; choose another motion donor.")
        chosen = nodes[own_drawables[0]]["name"]
        visibility[control] = chosen
        emitters.add(chosen)
    # Drawables are registered controls, independently for each constructor.
    controls = sorted(set(controls) | emitters | attachments)
    _check(all(name.lower() in names and names.index(name.lower()) in surviving for name in controls),
           f"LOD {lod}", "An emitter is outside the surviving constructor subtree.")
    result.update(controls=controls, emitters=sorted(emitters),
                  references={name: _game_reference(value).reshape(-1).tolist()
                              for name,value in references.items()})
    return result, controls, sorted(emitters), visibility


def _preflight(scene, materials, base):
    """Use the converter's actual reservations before allowing a candidate run."""
    from PIL import Image
    budget = Budget()
    count = sum(len(obj["vertices"]) for obj in scene["objects"])
    budget.corners(count, "LOD source")
    budget.corners(count, "LOD prepared", "prepared")
    used = {obj["material"] for obj in scene["objects"]}
    for label in sorted(used):
        assignment = materials[label]
        if "image" in assignment:
            with Image.open(base / assignment["image"]) as image:
                _check(0 < image.width <= 4096 and 0 < image.height <= 4096, label, "Texture exceeds converter dimensions.")
                budget.image(image.width*image.height, label)
        else:
            budget.image(1, label)
    return {"source_corners":count, "prepared_corners":count, "reserved_bytes":budget.allocated,
            "decoded_image_bytes":budget.decoded, "limit_bytes":MAX_ALLOCATION_BYTES}


def _check_output_height(scene, target, tolerance, lod):
    # A closed part's extrema may be interior vertices. Boundary preservation
    # alone therefore cannot prove that a reduced standing model kept its height.
    heights = [corner["position"][2] for obj in scene["objects"] for corner in obj["vertices"]]
    actual = max(heights) - min(heights)
    error = abs(actual-target)/target
    _check(error <= tolerance, f"lod_{lod}",
           f"Standing height {actual:g} differs from target {target:g} by {error:.2%}; "
           f"the allowed height error is {tolerance:.2%}. Choose a higher triangle target or an authored LOD.")
    return error


def cockpit_sockets(reader, transform, owner, occupied):
    """Keep normalized cockpit attachments, including HUD and target displays."""
    nodes = reader.doc.get("nodes", [])
    result, visited = {}, set()
    def visit(index, parent, depth):
        key = f"cockpit_socket_{index}"
        _check(type(index) is int and 0 <= index < len(nodes) and depth < MAX_DEPTH,
               key,"Invalid cockpit attachment hierarchy.")
        _check(index not in visited,key,"Shared or cyclic cockpit attachment parent.")
        visited.add(index)
        node = nodes[index]
        world = parent @ _array(reader.local(node))
        extras = node.get("extras", {})
        kind = extras.get("donorSocketKind") if isinstance(extras,dict) else None
        primary = node.get("name") == "cockpit_eye"
        if kind is not None or primary:
            if kind is None:
                kind = "cockpit-eye"
            _check(kind in ("weapon","cockpit-eye","other"),key,"Unsupported cockpit socket kind.")
            if primary:
                _check(kind == "cockpit-eye",key,"The primary camera must be marked cockpit-eye.")
                # Retain the camera's full source frame, not only its position.
                key = "cockpit_scene_eye"
            else:
                preferred = "cockpit_" + node.get("name",str(index))
                if re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}",preferred) and preferred not in occupied and preferred not in result:
                    key = preferred
            _check((primary or key not in occupied) and key not in result,key,"Cockpit socket ID collision; rename the source marker.")
            fitted = _without_scale(transform @ world, key)
            result[key] = dict(owner=owner,kind=kind,position=_position(fitted),transform=fitted.reshape(-1).tolist())
        for child in node.get("children", []):
            visit(child,world,depth+1)
    scene = reader.doc["scenes"][reader.doc.get("scene",0)]
    for root in scene["nodes"]:
        visit(root,np.eye(4),0)
    return result


def run_donor_fit(request_path, *, blender=None):
    request_path = local_path(Path(request_path))
    request = decode(request_path.read_bytes(), 128*1024)
    _schema(request, "donor-fit-request")
    paths = {key:local_path(Path(request[key])) for key in ("import", "summary", "settings", "output")}
    project_root = paths["settings"].parent
    output = paths["output"]
    _check(project_root in output.parents and not output.exists(), "output", "Choose a new fit run inside this project.")
    imports = decode(paths["import"].read_bytes())
    summary = decode(paths["summary"].read_bytes())
    settings = decode(paths["settings"].read_bytes())
    for document, name in ((imports,"donor-import"),(summary,"stock-summary"),(settings,"donor-fit")):
        _schema(document, name)
    _check(settings["motion_donor"] in (None,summary["motion_donor"]), "motion_donor", "Selected motion donor differs from the decoded snapshot.")
    snapshot = {key:_hash(paths[key]) for key in ("import","summary","settings")}
    import_root, stock_root = paths["import"].parent, paths["summary"].parent
    exterior = _verified(import_root, imports["exterior"])
    skeleton_path = _verified(import_root, imports["skeleton"]) if imports["skeleton"] else None
    skeleton = decode(skeleton_path.read_bytes()) if skeleton_path else dict(joints={},sockets={})
    if skeleton_path:
        _schema(skeleton,"donor-skeleton")
    controller_paths = [_verified(stock_root, record) for record in summary["controllers"]]
    controllers = [decode(path.read_bytes()) for path in controller_paths]
    for lod, controller in enumerate(controllers):
        _schema(controller, "mw3-controller")
        _check(controller["lod"] == lod, "controller", "Controller LOD identity differs from snapshot.")
    motion_paths = {key:_verified(stock_root, record) for key,record in summary["motions"].items()}
    stand = decode(motion_paths["stand"].read_bytes())
    definition_path = _verified(stock_root, summary["definition"])
    definition = decode(definition_path.read_bytes())
    canonical_path = DATA/"joints/canonical-v1.json"
    table_path = DATA/"joints"/("mw5-v1.json" if imports["source_kind"] == "mw5" else "file-v1.json")
    preset_path = DATA/"presets"/("mw5-v1.json" if imports["source_kind"] == "mw5" else "default-v1.json")
    if settings.get("preset"):
        preset_path = _verified(project_root, settings["preset"])
    canonical, table, preset = [read_json(path) for path in (canonical_path,table_path,preset_path)]
    references, native_worlds = controller_standing(controllers[0], stand)
    stock_positions = _controller_geometry(controllers[0], native_worlds)
    stock_height = float(np.ptp(stock_positions[:,2]))
    _check(stock_height > 0, "height", "The MW3 mech has no height.")
    # Antennas would make the body too small or too large, so the bodies are matched. The
    # converter and the game compare full heights, which the candidate therefore keeps.
    stock_body = body_height(controller_triangles(controllers[0], native_worlds, NATIVE_TO_DONOR))
    target_body = settings["target_height"] or stock_body
    _check(.5 <= target_body/stock_body <= 2, "target_height",
           f"The body must be between {stock_body/2:.2f} and {stock_body*2:.2f} units tall: "
           f"half to twice the body of the MW3 mech, which is {stock_body:.2f}.")
    direct, mapping, names = map_joints(skeleton, table["aliases"], settings.get("joint_mappings",{}))
    # Warnings ask a person to look at or change something. Notes only explain what was done.
    warnings, notes = [], []
    labels = {row["name"]: row["label"] for row in canonical["bones"]}
    orientation = settings.get("source_basis",imports["basis"])
    if orientation["forward"] == "unverified":
        known = basis_from_sides(orientation,skeleton,direct)
        if known:
            orientation = known
            notes.append(f"The file does not say which way the model faces. Its left and right joints show "
                         f"that it faces {known['forward']}, so that was used.")
    basis = source_basis(orientation)
    if skeleton["joints"]:
        selected = select_joints(skeleton,table["aliases"],direct,canonical,settings)
        for key, owner in settings.get("joint_mappings",{}).items():
            if owner in selected and selected[owner] != key:
                notes.append(f"{key} moves with the {labels[owner]}, as you chose. The {labels[owner]} still "
                             f"turns around {selected[owner]}.")
        originals, posed = pose_source(skeleton,selected,canonical,references,basis,settings)
        chicken = _knee_kind(selected, originals, basis)
        wanted = str(_definition_value(definition,"chicken")).lower() in ("true","1")
        if chicken != wanted:
            matches = [row["name"] for row in settings.get("compatible_donors",[]) if row["chicken"] == chicken]
            suggestion = "Choose " + ", ".join(matches) + "." if matches else "Choose a motion donor with " + ("reverse-bending (chicken)" if chicken else "forward-bending") + " knees."
            raise FitError("knees", "Knee direction does not match the motion donor. " + suggestion,
                           ["Calf_Left","Calf_Right"])
    else:
        originals, posed, selected, names = {},{}, {},{}
        _check(bool(settings.get("pivots")) and bool(settings.get("part_assignments")), "skeleton", "Assign explicit joint pivots and parts for a skeleton-less model.")
    source_reader = Glb(exterior, Budget(), lazy_accessors=True)
    scene = source_reader.scene()
    source_assignments = seed_rigid_attachments(scene,source_reader,skeleton)
    scene, face_ids, source_seams = rigid_triangles(scene,skeleton,originals,posed,mapping,names,settings)
    _transform_scene(scene,basis)
    positions = np.array([corner["position"] for obj in scene["objects"] for corner in obj["vertices"]])
    height = float(np.ptp(positions[:,2]))
    _check(height > 1e-8, "height", "Standing surface has zero height.")
    source_body = body_height(scene_triangles(scene))
    scale = target_body/source_body
    target_height = height*scale
    _check(.5 <= target_height/stock_height <= 2, "target_height",
           f"With everything that sticks up, such as antennas, the model would be {target_height:.2f} units "
           f"tall. The game accepts {stock_height/2:.2f} to {stock_height*2:.2f}. Type another height, or "
           "shorten those parts in your 3D program and import the model again.")
    if target_height-target_body > THIN_PARTS_WORTH_A_NOTE*target_height:
        notes.append(f"Thin parts such as antennas stand {target_height-target_body:.2f} units above the body. "
                     "They don't count when the sizes are matched.")
    fit_transform = np.diag([scale,scale,scale,1.0])
    fit_transform[2,3] = -float(positions[:,2].min())*scale
    # MW3 moves the hip along the ground itself and expects it to stand at the origin. A
    # model file may have its own origin elsewhere, which would push the feet off their marks.
    if "Pelvis" in settings.get("pivots",{}):
        pelvis = np.array([*settings["pivots"]["Pelvis"],1.0],dtype=float)
    else:
        pelvis = posed[selected["Pelvis"]][:,3] if "Pelvis" in selected else None
    if pelvis is not None:
        fit_transform[:2,3] = -(basis @ pelvis)[:2]*scale
    _transform_scene(scene,fit_transform)
    source_to_fit = fit_transform @ basis
    bones, canonical_positions = [], {}
    bone_index = {}
    without_joint = []
    for row in canonical["bones"]:
        name = row["name"]
        if name in settings.get("pivots",{}):
            rest = _translation(settings["pivots"][name])
        elif name in selected:
            rest = posed[selected[name]].copy()
        elif row["fallback"] in canonical_positions:
            # Missing arms/hands still have valid canonical rest matrices.
            rest = np.linalg.inv(source_to_fit) @ canonical_positions[row["fallback"]]
            without_joint.append(row["label"])
        else:
            raise FitError(name, "Map this required canonical joint or assign its source-space pivot.")
        rest = source_to_fit @ rest
        # Uniform scale belongs to translations and geometry, never to
        # segment-local deformation matrices.
        rest = _without_scale(rest,name)
        canonical_positions[name] = rest
        control = row["control"]
        if control not in references:
            parent = next((bone for bone in bones if bone["name"] == row["parent"]), None)
            control = parent["control"] if parent else "hip"
        bone_index[name] = len(bones)
        bones.append(dict(name=name,control=control,parent=bone_index.get(row["parent"],-1),rest=rest.reshape(-1).tolist()))
    if without_joint:
        notes.append(f"The model has no joint for: {', '.join(without_joint)}. They move with the part they "
                     "hang from, which is fine if the model has no such separate parts.")
    fitted_references = {}
    for name,bone in canonical["references"].items():
        if name in references:
            rest = references[name].copy()
            rest[:3,3] = canonical_positions[bone][:3,3]
            fitted_references[name] = rest
    materials = {}
    used = sorted({obj["material"] for obj in scene["objects"]})
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".donor-fit-",dir=output.parent) as temporary:
        stage = Path(temporary)/"run"
        stage.mkdir()
        texture_dir = stage/"textures"
        copied = {}
        for index,label in enumerate(used):
            material = next(row for row in source_reader.doc["materials"] if row["name"] == label)
            # Normal and roughness records remain in the immutable import for
            # normal preparation. The colour candidate reads only base colour.
            original_material = dict(material)
            # Import provenance in extras is metadata, not a colour shader input.
            for channel in ("normalTexture","occlusionTexture","emissiveTexture","emissiveFactor","extras"):
                material.pop(channel,None)
            stream, factor = source_reader.base_color(label)
            material.clear(); material.update(original_material)
            # MW5 neutral shaders can retain normal/other texture slots. They do
            # not enter a colour candidate and are never decoded here.
            if stream is None:
                # glTF factors are linear light; a project's plain colour is sRGB.
                materials[label] = {"color":_srgb_colour(factor),"output_name":f"material_{index}"}
            else:
                blob = stream.getvalue()
                digest = hashlib.sha256(blob).hexdigest()
                if digest not in copied:
                    texture_dir.mkdir(exist_ok=True)
                    relative = f"textures/{digest}.png"
                    (stage/relative).write_bytes(blob)
                    copied[digest] = relative
                _check(all(abs(value-1)<1e-6 for value in factor), label,
                       "Bake the base-colour factor into its texture before fitting.")
                materials[label] = {"image":copied[digest],"output_name":f"material_{index}"}
        source_count = sum(len(obj["vertices"])//3 for obj in scene["objects"])
        if settings.get("lod0_target_triangles") is not None:
            scene, reduction0 = reduce_scene(scene,settings["lod0_target_triangles"],target_height,blender=blender,temporary_root=stage)
        else:
            reduction0 = None
        height_error0 = _check_output_height(scene,target_height,preset["height_tolerance"],0)
        try:
            budget0 = _preflight(scene,materials,stage)
        except ValueError as error:
            raise FitError("LOD 0", f"{source_count} triangles exceed the {MAX_ALLOCATION_BYTES} byte converter budget. Set an explicit lod0_target_triangles and regenerate; no faces were dropped. {error}") from error
        typed_target = settings.get("lod1_target_triangles")
        target1 = typed_target or preset["lod1_target_triangles"]
        if settings.get("authored_lod1"):
            authored_path = _verified(project_root,settings["authored_lod1"])
            lod1 = read_json(authored_path,512*1024*1024)
            validate_authored_scene(scene,lod1,target_height)
            reduction1 = dict(authored=True,target_triangles=target1)
        else:
            lod1,reduction1 = reduce_scene(scene,target1,target_height,blender=blender,temporary_root=stage,
                                           automatic=typed_target is None)
            if typed_target is None and reduction1["triangles"] < reduction1["source_triangles"]:
                used = reduction1["target_triangles"]
                reason = (f"That is the fewest it can have without losing its shape; the usual number is {target1:,}."
                          if used > target1 else "That is the usual number.")
                notes.append(f"Studio aimed for {used:,} triangles in the far-away model. {reason}")
            elif typed_target is None and reduction1["source_triangles"] > target1:
                warnings.append(f"The far-away model could not be simplified, so it keeps all {reduction1['triangles']:,} "
                                "triangles and takes as much work to draw as the close-up one. To change that, make "
                                "a simpler model in your 3D program and import it again.")
        height_error1 = _check_output_height(lod1,target_height,preset["height_tolerance"],1)
        budget1 = _preflight(lod1,materials,stage)
        for level,reduction in (("close-up",reduction0),("far-away",reduction1)):
            junction_faces = reduction.get("protected_junction_faces",0) if reduction else 0
            if junction_faces:
                notes.append(f"In the {level} model, {junction_faces:,} triangles share an edge with several others. They were "
                             "left exactly as they are, so nothing is missing.")
        cockpit_record = None
        if imports["cockpit"]:
            cockpit_path = _verified(import_root,imports["cockpit"])
            cockpit_reader = Glb(cockpit_path,Budget(),lazy_accessors=True)
            cockpit_scene = cockpit_reader.scene()
            eyes = cockpit_reader.markers("cockpit_eye")
            _check(len(eyes)==1,"cockpit_eye","Source cockpit needs exactly one camera marker.")
            cockpit_eye = np.asarray(eyes[0],float)
            # MW5 interiors are view-local components. Anchor their own camera
            # at the exterior cockpit joint rather than placing them at feet.
            anchors = [key for key,joint in skeleton["joints"].items() if joint["name"]=="Cockpit"]
            if anchors:
                anchor = (source_to_fit @ posed[anchors[0]])[:3,3]
                source_camera = _array(cockpit_sockets(cockpit_reader,np.eye(4),"Torso_Pitch",set())["cockpit_scene_eye"]["transform"])
                rotation = source_camera[:3,:3].copy()
                lengths = np.linalg.norm(rotation,axis=0)
                _check(bool(np.all(lengths>1e-10)),"cockpit_scene_eye","The source camera has a singular frame.")
                rotation /= lengths
                _check(np.max(np.abs(rotation.T @ rotation-np.eye(3)))<1e-4 and np.linalg.det(rotation)>.999,
                       "cockpit_scene_eye","The source camera frame has shear or reflection; provide a proper camera rotation.")
                # A first-person actor has its own forward/up frame. Align that
                # view frame, not the arbitrary axes of the exterior joint.
                # This rotates every interior point without changing its size.
                pose_delta = posed[anchors[0]] @ np.linalg.inv(originals[anchors[0]])
                alignment = np.eye(4)
                alignment[:3,:3] = pose_delta[:3,:3] @ rotation.T
                cockpit_transform = source_to_fit @ alignment
                cockpit_transform[:3,3] += anchor-(cockpit_transform @ np.append(cockpit_eye,1))[:3]
            else:
                cockpit_transform = source_to_fit.copy()
                warnings.append("The model has no joint named Cockpit, so the inside of the cockpit stays where the "
                                "file puts it. Add a joint named Cockpit where the pilot sits and import the model again.")
            _transform_scene(cockpit_scene,cockpit_transform)
            eye = (cockpit_transform @ np.append(cockpit_eye,1))[:3].tolist()
            cockpit_scene["markers"]={"cockpit_eye":eye}
            _write(stage/"cockpit.json",cockpit_scene)
            cockpit_record = _file(stage/"cockpit.json",stage)
        configs, previews = [], []
        for lod,lod_scene in enumerate((scene,lod1)):
            _, worlds = controller_standing(controllers[lod],stand)
            fitted, controls, emitters, visibility = _fit_controller(controllers[lod],worlds,fitted_references,lod)
            _write(stage/f"controller-{lod}.json",fitted)
            parts, preview_parts = {}, {}
            for obj in lod_scene["objects"]:
                owner = obj["vertices"][0]["weights"][0][0]
                _check(owner in bone_index, obj["name"], "Part owner is not a canonical bone.")
                control = bones[bone_index[owner]]["control"]
                _check(control in visibility, obj["name"], "Part owner has no surviving drawable.")
                parts[obj["name"]] = {"bone":owner,"visibility":{control:visibility[control]}}
                preview_parts[obj["name"]] = {"owner":owner,"visibility":visibility[control],
                                               "triangles":len(obj["vertices"])//3}
            _write(stage/f"lod{lod}.json",lod_scene)
            configs.append(dict(source=f"lod{lod}.json",parts=parts,controls=controls,emitters=emitters,
                                height_tolerance=preset["height_tolerance"]))
            previews.append(dict(lod=lod,joints={name:{"position":_position(rest)} for name,rest in canonical_positions.items()},parts=preview_parts))
        project = dict(version=1,model=settings["model"],motion_donor=summary["motion_donor"],
                       target_height=target_height,donor_height=stock_height,
                       normalization=dict(axes=["+X","+Y","+Z"],units=1,offset=[0,0,0]),
                       rig=dict(bones=bones,references=[dict(name=name,rest=_game_reference(value).reshape(-1).tolist())
                                                     for name,value in fitted_references.items()],
                                hip_drop=0,walk_x=[float(canonical_positions[f"Foot0_{side}"][0,3]) for side in ("Left","Right")],
                                walk_z=[float(canonical_positions[f"Foot0_{side}"][2,3]) for side in ("Left","Right")],ground_reference=True),
                       lods=configs,materials=materials,triangle_owner="strict")
        from mech_model_converter.core import validate_project
        validate_project(project)
        _write(stage/"project.candidate.json",project)
        sockets = {}
        unmatched_sockets, flat_sockets = [], []
        for key,socket in imports["sockets"].items():
            transform = _array(socket["transform"])
            joint = socket["joint"]
            if joint not in mapping:
                unmatched_sockets.append(key)
            if joint in posed:
                transform = posed[joint] @ np.linalg.inv(originals[joint]) @ transform
            transform = source_to_fit @ transform
            if not _has_direction(transform):
                flat_sockets.append(key)
                continue
            transform = _without_scale(transform, key)
            sockets[key] = dict(owner=mapping.get(joint,"Torso_Twist"),kind=socket["kind"],position=_position(transform),transform=transform.reshape(-1).tolist())
        if unmatched_sockets:
            warnings.append(f"Nothing in the file says which part carries these attachment points: {_short_list(unmatched_sockets)}. "
                            "They move with the torso. If one belongs to an arm or a leg, attach it to a joint of that "
                            "part in your 3D program and import the model again.")
        if flat_sockets:
            warnings.append(f"These attachment points were left out, because their size in the file is zero: {_short_list(flat_sockets)}. "
                            "If you need them, give them a size in your 3D program and import the model again.")
        if cockpit_record:
            # A separate interior's view-local eye is not an exterior socket.
            # Publish the same anchored eye used by the saved cockpit scene.
            key = "cockpit_scene_eye"
            _check(key not in sockets,key,"Source socket collides with the fitted cockpit eye ID.")
            transform = _without_scale(cockpit_transform @ _translation(cockpit_eye), key)
            sockets[key] = dict(owner=mapping.get(anchors[0],"Torso_Pitch") if anchors else "Torso_Pitch",
                                kind="cockpit-eye",position=_position(transform),transform=transform.reshape(-1).tolist())
            sockets.update(cockpit_sockets(cockpit_reader,cockpit_transform,sockets[key]["owner"],set(sockets)))
        seams = {}
        face_owners = {face["part"]:face["owner"] for face in face_ids.values()}
        motion = _seam_motion(canonical,canonical_positions,preset["articulation_degrees"])
        opened_seams, widest_seam = 0, 0.0
        flat_to_fit = source_to_fit.reshape(-1).tolist()
        for index,(parts,first_source,second_source,source_normal) in enumerate(source_seams):
            standing = [point(flat_to_fit,position) for position in (first_source,second_source)]
            first, second = [(motion[face_owners[part]] @ np.append(position,1))[:3] for part,position in zip(parts,standing)]
            separation = second-first
            direction = np.asarray(normal(flat_to_fit,source_normal,"seam"))
            drift = float(np.linalg.norm(np.subtract(*standing)))
            if drift > preset["standing_drift_tolerance"]*target_height:
                opened_seams += 1
                widest_seam = max(widest_seam,drift)
            seams[f"seam_{index}"] = dict(parts=list(parts),standing_drift=drift,
                                           opening=float(np.linalg.norm(separation)),
                                           overlap=max(0.0,-float(separation@direction)),position=standing[0],
                                           authored_gap=False,sample="articulated-owner-hierarchy-normal-projection")
        if opened_seams:
            # Separate armour pieces may part without harm, so a person decides.
            warnings.append(f"Parts that touched in the imported model are apart at {opened_seams:,} places when the mech "
                            f"stands, by up to {widest_seam:.2f} units. Look for gaps between the coloured parts. If "
                            "one bothers you, try an MW3 mech that stands more like your model.")
        # Keep report paths project relative; the UI can resolve immutable inputs
        # without leaking machine-specific executable or install paths.
        inputs = {key:{"path":os.path.relpath(paths[key],project_root).replace("\\","/"),"sha256":snapshot[key],"bytes":paths[key].stat().st_size} for key in snapshot}
        for key,record in inputs.items():
            _check(not record["path"].startswith("../"),key,"Input must be copied inside the project before fitting.")
        preset_copy = stage/"preset.json"
        shutil.copyfile(preset_path,preset_copy)
        report = dict(version=1,run=output.name,basis=DONOR_BASIS,inputs=inputs,preset=_file(preset_copy,stage),
                      tools=[dict(name=path.stem,version="1",sha256=_hash(path)) for path in (Path(__file__),Path(__file__).with_name("donor_lod.py"),
                             Path(__file__).with_name("donor_body_height.py"),table_path,canonical_path)],
                      candidate=_file(stage/"project.candidate.json",stage),lods=[_file(stage/f"lod{lod}.json",stage) for lod in (0,1)],cockpit=cockpit_record,
                      counts=dict(source_triangles=source_count,lod0_triangles=budget0["source_corners"]//3,lod1_triangles=budget1["source_corners"]//3,
                                  source_corners=budget0["source_corners"],prepared_corners=budget0["prepared_corners"],reserved_bytes=budget0["reserved_bytes"]),
                      seams=seams,warnings=warnings,notes=notes,refusals=[],height=target_height,
                      body_height=target_body,donor_body_height=stock_body,height_error=max(height_error0,height_error1),
                      boundary_position_tolerance=1e-6*target_height,boundary_uv_tolerance=1e-6,boundary_normal_tolerance=1e-4,
                      preview=previews,sockets=sockets,faces=face_ids,budgets=[budget0,budget1],reductions=[reduction0,reduction1],
                      source_to_fit=source_to_fit.reshape(-1).tolist(),segment_lengths_preserved=True,
                      source_assignments=source_assignments)
        if cockpit_record:
            report["cockpit_to_fit"] = cockpit_transform.reshape(-1).tolist()
        # A successful geometry fit is not proof that the differently sized
        # legs can play the donor's motions. Keep the diagnosis with every fit;
        # preparation must require an accepted six-movement proposal.
        from donor_gaits import GaitError, prepare_gaits
        from donor_movement_messages import movement_messages
        gait_folder = stage/"gaits"
        try:
            gait_report = prepare_gaits(
                project, controllers,
                [decode((stage/f"controller-{lod}.json").read_bytes()) for lod in (0, 1)],
                {key:decode(path.read_bytes()) for key,path in motion_paths.items()},
                str(_definition_value(definition,"chicken")).lower() in ("true","1"),
                [scene,lod1], gait_folder, definition=definition)
        except GaitError as error:
            gait_folder.mkdir(exist_ok=True)
            gait_report = dict(version=1,accepted=False,movements={},attempts=[error.record])
            _write(gait_folder/"gait-report.json",gait_report)
        report["gaits"] = _file(gait_folder/"gait-report.json",stage)
        movement_warnings, movement_notes = movement_messages(gait_report)
        warnings.extend(movement_warnings)
        notes.extend(movement_notes)
        report["tools"].extend(dict(name=name,version="1",sha256=_hash(Path(__file__).with_name(name+".py")))
                               for name in ("donor_gaits","donor_gait_check"))
        _schema(report,"donor-fit-report")
        _write(stage/"fit-report.json",report)
        for key,digest in snapshot.items():
            _check(_hash(paths[key])==digest,key,"Input changed during fitting; regenerate.")
        local_path(output)
        _check(not output.exists(),"output","Output appeared during fitting.")
        stage.rename(output)
    return dict(ok=True,candidate=str(output/"project.candidate.json"),report=str(output/"fit-report.json"),
                lods=[str(output/f"lod{lod}.json") for lod in (0,1)],
                cockpit=str(output/"cockpit.json") if cockpit_record else None)
