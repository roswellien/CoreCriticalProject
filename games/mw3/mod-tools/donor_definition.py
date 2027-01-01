"""Apply saved edits to a copy of the native typed-reader definition."""

from __future__ import annotations

import copy
import hashlib
import re

from mw3_donor import _schema, decode

GAITS = ("stand", "step", "walk", "trot", "run", "limp")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def identities(model):
    require(isinstance(model, str) and re.fullmatch(r"[a-z][a-z0-9_]{0,14}", model),
            "Model must match ^[a-z][a-z0-9_]{0,14}$.")
    require(model not in {"soil", "icon"}, f"Reserved model: {model}.")
    # Source models often have the same name as an installed MW3 chassis. Owned
    # resources need a different namespace; never replace that stock chassis.
    suffix = model if len(model) <= 12 else model[:7] + hashlib.sha256(model.encode()).hexdigest()[:5]
    owned = "cc_" + suffix
    return owned, owned


def pairs(node):
    require(isinstance(node, list) and len(node) % 2 == 0,
            "Malformed typed-reader property list.")
    result = {}
    for index in range(0, len(node), 2):
        key, value = node[index:index + 2]
        require(isinstance(key, str) and key not in result,
                "Duplicate or invalid typed-reader property.")
        result[key] = value
    return result


def get(node, key, default=None):
    return pairs(node).get(key, default)


def put(node, key, value):
    properties = pairs(node)
    if key in properties:
        node[node.index(key) + 1] = value
    else:
        node.extend([key, value])


def remove(node, key):
    if key in pairs(node):
        index = node.index(key)
        del node[index:index + 2]


def scalar(node, key):
    values = get(node, key)
    require(isinstance(values, list) and len(values) == 1, f"Missing scalar {key}.")
    return values[0]


def prepare_definition(raw, loadout, model):
    """Preserve unedited gameplay and motion transitions; clear copied images."""
    _schema(loadout, "donor-loadout")
    edits = any(loadout[key] for key in ("configurations", "equipment", "canned_effects", "omissions"))
    expected = loadout["definition_sha256"]
    require(expected == hashlib.sha256(raw).hexdigest() or expected is None and not edits,
            "Saved loadout definition digest changed. Review and save the loadout again.")
    document = copy.deepcopy(decode(raw))
    require(isinstance(document, list) and len(document) == 1,
            "Expected exactly one decoded definition root.")
    root = document[0]
    pairs(root)
    configurations = get(root, "configurations")
    configuration_map = pairs(configurations)
    for identity, edit in loadout["configurations"].items():
        require(identity in configuration_map, f"Unknown configuration {identity}.")
        configuration = configuration_map[identity]
        if "label" in edit:
            # Native configuration labels are their keys, not a second field.
            require(edit["label"] == identity,
                    f"Configuration {identity}: label renaming is not supported; keep its stable ID.")
        require("mass" not in edit, f"Configuration {identity}: mass has no native configuration field.")
        for location, count in edit.get("armor", {}).items():
            armor = get(configuration, "armor")
            old = get(armor, location)
            require(isinstance(old, list) and len(old) == 1,
                    f"Configuration {identity}: armor {location} needs an unambiguous single value.")
            put(armor, location, [count])
        require("equipment" not in edit,
                f"Configuration {identity}: use explicit equipment edits with location and count.")
    for identity, edit in loadout["equipment"].items():
        configuration = configuration_map.get(edit["configuration"])
        require(configuration is not None, f"Unknown equipment configuration {identity}.")
        equipment = get(configuration, "equipment") or []
        require(all(isinstance(item, list) and len(item) == 2 for item in equipment),
                f"Unsupported equipment shape in {identity}.")
        equipment = [item for item in equipment if item != [edit["kind"], edit["location"]]]
        if not edit["remove"]:
            require(edit["count"] <= 256, f"Equipment {identity} exceeds the native item limit.")
            equipment.extend([[edit["kind"], edit["location"]] for _ in range(edit["count"])])
        put(configuration, "equipment", equipment or None)
    animations = get(root, "animations")
    canned = get(animations, "canned")
    for identity, edit in loadout["canned_effects"].items():
        require(edit["configuration"] in configuration_map, f"Unknown canned-effect configuration {identity}.")
        require(edit["remove"], f"Canned effect {identity}: supply a qualified own resource before adding it.")
        # Canned effects are definition-wide. A per-configuration removal would
        # silently change other configurations, so require an explicit omission.
        require(edit["effect"] == "narc" and "narc_visual" in loadout["omissions"],
                f"Canned effect {identity}: only the explicit narc_visual omission can remove this visual.")
    if "narc_visual" in loadout["omissions"]:
        remove(canned, "narc")
    else:
        require(get(canned, "narc") is None,
                "NARC visual needs an own resource or the saved narc_visual omission.")
    put(canned, "eject", [f"{model}_eject", "node", [f"{model}_eject.flt"], "ofs", [0, 0, 0]])
    motion = get(animations, "motion")
    for gait in GAITS:
        entry = get(motion, gait)
        if entry is None:
            entry = []
            put(motion, gait, entry)
        put(entry, "anim", [f"{model}_{gait}"])
    put(root, "skins", ["Imported", []])
    remove(root, "damage")
    return document


def required_firepoints(document):
    result = {}
    for name, attributes in pairs(get(document[0], "firepoints", [])).items():
        require(re.fullmatch(r"firepoint(?:0[1-9]|[1-9][0-9])", name),
                f"Unsupported firepoint identity {name}.")
        result[name] = scalar(attributes, "part")
    return result


def display_name(model, donor_import):
    """The name players see: the project's model name, and the variant of a game import.

    The project name is what the author called this mech, so it tells two imports apart. The
    variant keeps an imported Bushwacker apart from MW3's own. Only its last part is used ("X1" of "BSW-X1"),
    because the lists of the Instant Action screen have room for about 13 letters.
    """
    words = [word.capitalize() for word in model.split("_") if word]
    identity = donor_import["identity"]
    # An MW5 import records "engine version | chassis/variant | digest". A model file has no variant.
    build_parts = (identity["build"] or "").split(" | ")
    if identity["game"] == "mw5" and len(build_parts) == 3:
        variant = build_parts[1].rpartition("/")[2].rpartition("-")[2]
        # The name becomes part of a line in mod.txt, so only letters and digits may pass.
        variant = re.sub(r"[^A-Za-z0-9]", "", variant)
        if variant and variant.lower() not in model.split("_"):
            words.append(variant)
    return " ".join(words)


def roster_text(document, roster, model, name):
    require(re.fullmatch(r"[a-z0-9_-]{1,19}", roster), "Roster exceeds its 19-byte identity limit.")
    root = document[0]
    tech = "clan" if str(scalar(root, "clan")).lower() in {"true", "1"} else "sphere"
    mass = scalar(root, "max_mass")
    weight = scalar(root, "weight_class")
    require(weight in {"light", "medium", "heavy", "assault"}, "Invalid MW3 weight class.")
    require(type(mass) in (int, float) and 0 < mass <= 1000, "Invalid MW3 maximum mass.")
    return (f"name={name}\nfor=mw3 1.2\n"
            f"mech={roster} tech={tech} mass={mass:g} class={weight} model={model} title={name}\n")
