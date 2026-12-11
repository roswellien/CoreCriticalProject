"""Reproduce the MIT, project-authored Bastion source; reads no game data.

Geometry is thirteen independently dimensioned cuboids with an angular cockpit.
All rest transforms, gait keys, colors, pixels and PCM samples are formulas here.
The seven one-shots and 33 effects are explicit runtime stock shares, never bytes.
Run from the repository root. Generated fixture data is source, not a game export.
"""

import json
import math
import struct
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2] / "tests/fixtures/complete-mech"
PAYLOAD = ROOT / "payload"
MOD = PAYLOAD / "mod"


def put(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(value, (dict, list)):
        value = json.dumps(value, indent=2) + "\n"
    if isinstance(value, str):
        path.write_text(value, encoding="utf-8", newline="\n")
    else:
        path.write_bytes(value)


def xyz(x=0, y=0, z=0):
    return {"x": x, "y": y, "z": z}


def rgb(r=255, g=255, b=255):
    return {"r": r, "g": g, "b": b}


def native_rotation(w=1, x=0, y=0, z=0):
    # Motion JSON rotation keys are a format contract, not component names: the
    # native reader looks up "x", "y", "z", "w" by name and stores them, in that
    # order, in the slots the sampler reads as w, x, y, z. So a native WXYZ
    # quaternion goes into the keys x, y, z, w in that order; identity is x=1, w=0.
    return {"x": w, "y": x, "z": y, "w": z}


# name, parent, translation, dimensions. Feet face -z, the native forward axis.
PARTS = [
    ("hip", None, (0, 5, 0), (2.0, 1.0, 1.3)),
    ("torso", "hip", (0, 1.3, 0), (3.1, 2.2, 1.8)),
    ("head", "torso", (0, 1.6, -0.4), (1.1, 0.9, 1.0)),
    ("larm", "torso", (-2.1, 0.3, 0), (0.9, 1.6, 0.9)),
    ("rarm", "torso", (2.1, 0.3, 0), (0.9, 1.6, 0.9)),
    ("lhand", "larm", (0, -1.2, -0.2), (0.9, 0.8, 1.3)),
    ("rhand", "rarm", (0, -1.2, -0.2), (0.9, 0.8, 1.3)),
    ("lthigh", "hip", (-1, -0.6, 0), (0.9, 1.8, 1.0)),
    ("rthigh", "hip", (1, -0.6, 0), (0.9, 1.8, 1.0)),
    ("lcalf", "lthigh", (0, -1.9, 0.2), (0.7, 1.8, 0.8)),
    ("rcalf", "rthigh", (0, -1.9, 0.2), (0.7, 1.8, 0.8)),
    ("lfoot", "hip", (-1, -4.5, -0.2), (1.1, 0.7, 1.9)),
    ("rfoot", "hip", (1, -4.5, -0.2), (1.1, 0.7, 1.9)),
]


def box_geometry(size):
    x, y, z = (v / 2 for v in size)
    vertices = [
        xyz(a * x, b * y, c * z)
        for a, b, c in [
            (-1, -1, -1),
            (1, -1, -1),
            (1, 1, -1),
            (-1, 1, -1),
            (-1, -1, 1),
            (1, -1, 1),
            (1, 1, 1),
            (-1, 1, 1),
        ]
    ]
    faces = [(0, 3, 2, 1), (4, 5, 6, 7), (0, 4, 7, 3), (1, 2, 6, 5), (0, 1, 5, 4), (3, 7, 6, 2)]
    return vertices, faces


def native_model(size, distant=False):
    vertices, faces = box_geometry(size)
    polygons = []
    for face in faces:
        polygons.append(
            {
                "flags": {},
                "priority": 0,
                "zone_set": [],
                "vertex_indices": list(face),
                "normal_indices": None,
                "vertex_colors": [rgb() for _ in face],
                "materials": [{"material_index": 0, "uv_coords": None}],
                "vertex_indices_ptr": 1,
                "normal_indices_ptr": 0,
                "uvs_ptr": 0,
                "vertex_colors_ptr": 1,
                "matl_refs_ptr": 0,
                "materials_ptr": 0,
            }
        )
    return {
        "model_type": "Default",
        "facade_mode": "CylindricalY",
        "flags": {"lighting": True},
        "parent_count": 1,
        "vertices": vertices,
        "normals": [],
        "morphs": [],
        "lights": [],
        "polygons": polygons,
        "texture_scroll": {"u": 0, "v": 0},
        "bbox_mid": xyz(),
        "bbox_diag": math.sqrt(sum(v * v for v in size)) / 2,
        "polygons_ptr": 1,
        "vertices_ptr": 1,
        "normals_ptr": 0,
        "lights_ptr": 0,
        "morphs_ptr": 0,
        "material_refs_ptr": 0,
    }


def native_tree(lod):
    root_name = "mech_bastion" + ("_1" if lod else "") + ".flt"
    wrapper = "bastion_body"
    specs = [(root_name, None, (0, 0, 0), None), (wrapper, root_name, (0, 0, 0), None)] + PARTS
    for side in ("l", "r"):
        specs += [(side + f"toe{k:02}", side + "foot", (0, 0, -0.5), None) for k in range(1, 5)]
    specs += [
        ("firepoint01", "lhand", (0, 0, -0.8), None),
        ("firepoint02", "rhand", (0, 0, -0.8), None),
    ]
    names = [p[0] for p in specs]
    nodes, models = [], []
    for i, (name, parent, position, size) in enumerate(specs):
        if i and parent is None:
            parent = wrapper
        children = [j for j, p in enumerate(specs) if j and (p[1] or wrapper) == name]
        mi = len(models) if size else None
        if size:
            models.append(native_model(size, bool(lod)))
        box = {"a": xyz(-5, -5, -5), "b": xyz(5, 5, 5)}
        nodes.append(
            {
                "name": name,
                "flags": {"active": True, "bbox_node": True, "tree_valid": True},
                "update_flags": 1,
                "zone_id": -1,
                "model_index": mi,
                "area_partition": None,
                "virtual_partition": None,
                "parent_indices": [names.index(parent)] if parent else [],
                "child_indices": children,
                "active_bbox": "Node",
                "node_bbox": box,
                "model_bbox": box,
                "child_bbox": box,
                "field192": 0,
                "field196": 160,
                "field200": 0,
                "field204": 0,
                "data": {
                    "Object3d": {
                        "opacity": None,
                        "color": None,
                        "unk": 0.0,
                        "signs": 0,
                        "transform": {
                            "RotateTranslateScale": {
                                "rotate": xyz(),
                                "translate": xyz(*position),
                                "scale": xyz(1, 1, 1),
                            }
                        },
                    }
                },
                "data_ptr": 1,
                "parent_array_ptr": 0,
                "child_array_ptr": 0,
                "index": 1 if size else 0,
            }
        )
    return {"nodes": nodes, "models": models}


def name32(value):
    return value.encode().ljust(32, b"\0")


def matrix(position):
    return [
        1.0,
        0.0,
        0.0,
        position[0],
        0.0,
        1.0,
        0.0,
        position[1],
        0.0,
        0.0,
        1.0,
        position[2],
        0.0,
        0.0,
        0.0,
        1.0,
    ]


def prepared(lod):
    world = {}
    for name, parent, pos, size in PARTS:
        previous = world.get(parent, (0, 0, 0))
        world[name] = tuple(a + b for a, b in zip(previous, pos))
    out = bytearray(b"BWMESH4\0")
    out += struct.pack("<IIII5d", len(PARTS), len(PARTS), len(PARTS), 0, 0, 0, 0, 0, 0)

    # BWMESH uses the display frame (native z and x negated by the axis map).
    def display(pos):
        return (-pos[2], -pos[0], pos[1])

    bone_names = {
        "hip": "Pelvis",
        "torso": "Torso_Twist",
        "head": "Torso_Head",
        "larm": "Upperarm_Left",
        "rarm": "Upperarm_Right",
        "lhand": "Forearm_Left",
        "rhand": "Forearm_Right",
        "lthigh": "Thigh_Left",
        "rthigh": "Thigh_Right",
        "lcalf": "Calf_Left",
        "rcalf": "Calf_Right",
        "lfoot": "Foot0_Left",
        "rfoot": "Foot0_Right",
    }
    for name, parent, pos, size in PARTS:
        out += name32(bone_names[name]) + name32(name)
        out += struct.pack(
            "<i16d",
            next((i for i, p in enumerate(PARTS) if p[0] == parent), -1),
            *matrix(display(world[name])),
        )
    for name, parent, pos, size in PARTS:
        out += name32(name) + struct.pack("<16d", *matrix(display(world[name])))
    for i, (name, parent, pos, size) in enumerate(PARTS):
        vertices, faces = box_geometry(size)
        expanded = []
        for face in faces:
            for triangle in [(face[0], face[1], face[2]), (face[0], face[2], face[3])]:
                a, b, c = [[vertices[k][axis] for axis in "xyz"] for k in triangle]
                ab = [b[k] - a[k] for k in range(3)]
                ac = [c[k] - a[k] for k in range(3)]
                normal = [
                    ab[1] * ac[2] - ab[2] * ac[1],
                    ab[2] * ac[0] - ab[0] * ac[2],
                    ab[0] * ac[1] - ab[1] * ac[0],
                ]
                length = math.sqrt(sum(v * v for v in normal))
                normal = [v / length for v in normal]
                for k, uv in zip(triangle, [(0, 0), (1, 0), (1, 1)]):
                    p = [vertices[k][axis] + world[name][n] for n, axis in enumerate("xyz")]
                    expanded.append((*display(p), *display(normal), *uv))
        out += name32(name) + name32(name) + struct.pack("<III", i, len(expanded), 0xFF69B8DF)
        for v in expanded:
            out += struct.pack("<8f", *v)
    return out


def main():
    put(
        MOD / "mod.txt",
        "name=Bastion authored complete mech\nfor=mw3 1.2\nmech=bastion tech=sphere mass=50 class=medium model=bastion title=Bastion\n",
    )
    put(
        MOD / "zbd/mechlib/materials.json",
        [{"Colored": {"color": rgb(75, 150, 200), "alpha": 255}}],
    )
    for lod in (0, 1):
        put(
            MOD / ("zbd/mechlib/mech_bastion" + ("_1" if lod else "") + ".flt.json"),
            native_tree(lod),
        )
        put(PAYLOAD / ("visuals/distant.bwmesh" if lod else "visuals/close.bwmesh"), prepared(lod))
    cockpit = native_tree(0)
    cockpit["nodes"] = cockpit["nodes"][:1]
    cockpit["nodes"][0].update(name="bastion_cage", child_indices=[], model_index=0, index=1)
    cockpit["models"] = [native_model((0.15, 0.1, 0.15))]
    put(MOD / "zbd/mechlib/mech_bastion_hud.flt.json", cockpit)
    put(
        PAYLOAD / "visuals/colour.bwtex",
        b"BWTEX1\0\0"
        + struct.pack("<II", 13, 1)
        + bytes(52)
        + name32("bastion_blue")
        + struct.pack("<IIQ4H", 2, 2, 0, 0x5D3F, 0x5D3F, 0x3BB7, 0x5D3F),
    )
    put(
        MOD / "zbd/dfn_bastion.zrd",
        """"version" (2)
"chicken" (false)
"max_turn_rate" (2.4)
"accel_rate" (0.6) "decel_rate" (1.4) "turn_accel_factor" (1.5)
"lod_range" (35.0 30.0)
"torso_limits" (-20.0 20.0 90.0)
"hud" ("cage" ("bastion_cage"))
"camera" ("attach" ("desired_pos" (0.0 0.02 0.0)))
"skins" ("Bastion Blue" ())
"animations" ("canned" (
 "eject" ("bastion_eject" "node" ("bastion_print.flt") "ofs" (0.0 6.0 0.0))
 "narc" ("bastion_narc" "node" ("bastion_print.flt") "ofs" (0.0 1.0 0.0))))
"firepoints" (
 "firepoint01" ("part" ("lhand") "radius" (0.0) "share" (0.1))
 "firepoint02" ("part" ("rhand") "radius" (0.0) "share" (0.1)))
"configurations" ("Primary" (
 "engine" ("rating" (200) "xl" (false))
 "armor" ("ferro-fibrous" (false) "mass" (6.0) "head" (8)
  "torso" (16 4) "torsolr" (12 3) "arms" (8) "legs" (11))
 "equipment" (("sink" "torso") ("sink" "torso"))
 "weapons" (("MGUN" "firepoint01" "group" (1) "ammo" (200 "part" ("ltorso")))
            ("MGUN" "firepoint02" "group" (2)))))
""",
    )
    for gait in ["stand", "step", "walk", "trot", "run", "limp"]:
        parts = []
        for part, x, y in [("hip", 0, 5), ("torso", 0, 6.3), ("lfoot", -1, 0.5), ("rfoot", 1, 0.5)]:
            frames = []
            for f in range(24):
                phase = 2 * math.pi * f / 24
                travel = 0 if gait in ("stand", "step") else -3 * f / 23
                side = 1 if part == "lfoot" else -1
                z = travel + (
                    side * 0.8 * math.sin(phase) if part.endswith("foot") and gait != "stand" else 0
                )
                lift = (
                    max(0, side * math.cos(phase)) * 0.3
                    if part.endswith("foot") and gait != "stand"
                    else 0
                )
                frames.append(
                    {
                        "translation": xyz(x, y + lift, z),
                        "rotation": native_rotation(1, 0, 0, 0),
                    }
                )
            parts.append({"name": part, "frames": frames})
        put(
            MOD / f"zbd/motion/bastion_{gait}.json",
            {"loop_time": 1.0, "frame_count": 24, "parts": parts},
        )
    actions = ["fallf", "fallb", "landf", "landb", "getupf", "getupb", "collapser"]
    effects = [
        "disable",
        "destroy",
        "fwd_disable",
        "back_disable",
        "mdisable",
        "mdestroy",
        "fwd_mdisable",
        "back_mdisable",
        "landing_effects",
    ] + [
        p + "_" + k
        for p in ["lthigh", "rthigh", "larm", "rarm"]
        for k in ["destroy", "detach", "stub", "mdestroy", "mdetach", "mstub"]
    ]
    put(
        MOD / "zbd/mech-stock-shares.json",
        {
            "version": 1,
            "shares": [
                {"mech": "bastion", "kind": kind, "slot": s, "stock": "thor_" + s}
                for kind, slots in [("motion", actions), ("effect", effects)]
                for s in slots
            ],
        },
    )
    overlays = {
        "version": 1,
        "sounds": [
            {"name": "mech_bastion", "set": "mech", "file": "audio/voice.wav", "voice": True},
            {"name": "bastiondefault", "set": "mech", "file": "audio/step.wav"},
        ],
        "images": [],
    }
    (MOD / "audio").mkdir(parents=True, exist_ok=True)
    with wave.open(str(MOD / "audio/voice.wav"), "wb") as sound:
        sound.setparams((1, 2, 8000, 0, "NONE", "not compressed"))
        sound.writeframes(
            b"".join(
                struct.pack(
                    "<h",
                    round(
                        2500 * math.sin(2 * math.pi * 440 * i / 8000) * math.sin(math.pi * i / 1600)
                    ),
                )
                for i in range(1600)
            )
        )
    with wave.open(str(MOD / "audio/step.wav"), "wb") as sound:
        sound.setparams((1, 2, 8000, 0, "NONE", "not compressed"))
        sound.writeframes(
            b"".join(
                struct.pack(
                    "<h", round(1800 * math.sin(2 * math.pi * 110 * i / 8000) * (1 - i / 480))
                )
                for i in range(480)
            )
        )
    for colour, pixel in [("red", 0xF800), ("green", 0x07E0), ("yellow", 0xFFE0), ("grey", 0x8410)]:
        pixels = []
        alpha = []
        for y in range(50):
            for x in range(41):
                inside = (
                    (12 < x < 29 and 5 < y < 29)
                    or (5 < x < 35 and 12 < y < 24)
                    or (12 < x < 19 and 28 <= y < 46)
                    or (23 < x < 30 and 28 <= y < 46)
                )
                pixels.append(pixel if inside else 0)
                alpha.append(255 if inside else 0)
        put(
            MOD / f"icons/{colour}.zimg",
            struct.pack("<IHHIHH", 9, 41, 50, 0, 0, 0)
            + struct.pack("<" + "H" * 2050, *pixels)
            + bytes(alpha),
        )
        overlays["images"].append(
            {"name": f"icon_bastion_{colour}", "file": f"icons/{colour}.zimg"}
        )
    put(MOD / "zbd/named-overlays.json", overlays)
    # Own footprint outcomes avoid world-dependent stock footprint omissions.
    # A real colored plate node, activated by an OnCall native animation.
    footprint = native_tree(0)
    footprint["nodes"] = footprint["nodes"][:1]
    footprint["nodes"][0].update(name="bastion_print.flt", child_indices=[], model_index=0, index=1)
    footprint["nodes"][0]["flags"]["active"] = False
    footprint["models"] = [native_model((0.8, 0.02, 1.2))]
    footprint["materials"] = [{"Colored": {"color": rgb(90, 80, 65), "alpha": 180}}]
    put(MOD / "zbd/anim/bastion_print.flt.json", footprint)
    for slot in [
        "default",
        "water",
        "grass",
        "dirt",
        "mud",
        "concrete",
        "snow",
        "mech",
        "lava",
        "silt",
        "noslip",
    ]:
        effect = {
            "name": "bastion_print.flt",
            "anim_name": "bastion" + slot.capitalize(),
            "anim_root_name": "bastion_print.flt",
            "has_callbacks": False,
            "auto_reset_node_states": False,
            "local_nodes_only": False,
            "proximity_damage": False,
            "active": True,
            "low_priority": False,
            "activation": "OnCall",
            "execution": "None",
            "network_log": None,
            "save_log": None,
            "reset_time": None,
            "health": 0.0,
            "activ_prereq_min_to_satisfy": 0,
            "objects": None,
            "nodes": [{"name": "bastion_print.flt", "ptr": 1}],
            "lights": None,
            "puffers": None,
            "dynamic_sounds": None,
            "static_sounds": None,
            "effects": None,
            "activ_prereqs": None,
            "anim_refs": None,
            "reset_state": None,
            "ptrs": None,
            "sequences": [
                {
                    "name": "print",
                    "seq_state": "Initial",
                    "reset_state": "Initial",
                    "pointer": 1,
                    "events": [
                        {
                            "start": None,
                            "data": {
                                "ObjectActiveState": {"node": "bastion_print.flt", "state": True}
                            },
                        }
                    ],
                }
            ],
        }
        put(MOD / f"zbd/anim/bastion_{slot}.json", effect)
    put(MOD / "zbd/anim/bastion_eject.json", dict(effect, anim_name="bastion_eject"))
    put(MOD / "zbd/anim/bastion_narc.json", dict(effect, anim_name="bastion_narc"))
    sounds = [
        "mech_engine",
        "mech_engine_water",
        "mech_limp",
        "mech_jumpjet",
        "mech_servo",
        "mech_heat_warning",
        "mech_heat_warning1",
        "mech_engine_up",
        "mech_engine_down",
        "mech_lockon_warning",
        "mech_eject",
        "mech_crouch",
        "mech_landing",
        "mech_collide",
        "mech_jumpjet_start",
        "mech_jumpjet_stop",
        "radar_up",
        "radar_down",
        "mech_falling",
        "mech_fall",
        "mech_shutdown_warning",
        "mech_shutdown",
        "mech_shutdown_off",
        "mech_zoom",
    ]
    services = [
        {
            "kind": "sound",
            "name": s,
            "source": "absent"
            if s in {"mech_eject", "mech_jumpjet_start", "mech_jumpjet_stop"}
            else "stock",
        }
        for s in sounds
    ] + [
        {"kind": "effect", "name": s, "source": "stock"}
        for s in ["mech_splash", "nuke_splash", "cpit_effects_explosion"]
    ]
    services += [
        {"kind": "node", "name": s, "source": "stock"}
        for s in ["lleg_stub01.flt", "rleg_stub01.flt", "larm_stub01.flt", "rarm_stub01.flt"]
    ]
    services += [{"kind": "weapon", "name": "mgun", "source": "stock"}]
    services += [
        {"kind": "effect", "name": s, "source": "stock"}
        for s in ["mac_muz.flt", "ric_yellow.flt", "splash1.flt"]
    ]
    services += [{"kind": "node", "name": "mac_trc.flt", "source": "stock"}]
    services += [
        {
            "kind": "sound",
            "name": s,
            "source": "absent"
            if s in {"wep_autocannon_name", "mech_part_damage", "mech_part_destroy"}
            else "stock",
        }
        for s in [
            "wep_ricochet",
            "wep_mgun_fire",
            "wep_autocannon_name",
            "mech_part_damage",
            "mech_part_destroy",
        ]
    ]
    soils = []
    for kind in ("sound", "effect"):
        for slot in [
            "default",
            "water",
            "grass",
            "dirt",
            "mud",
            "concrete",
            "snow",
            "mech",
            "lava",
            "silt",
            "noslip",
        ]:
            available = slot in (
                ["default", "water", "grass", "dirt", "mud", "concrete", "snow"]
                if kind == "sound"
                else ["grass", "dirt", "mud", "concrete", "snow"]
            )
            soils.append(
                {
                    "kind": kind,
                    "slot": slot,
                    "source": "own"
                    if kind == "effect" or slot == "default"
                    else "stock"
                    if available
                    else "absent",
                }
            )
    put(
        ROOT / "mech-source.json",
        {
            "version": 1,
            "roster": "bastion",
            "model": "bastion",
            "stock_services": services,
            "soils": soils,
        },
    )
    put(
        PAYLOAD / "pack.json",
        {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "bastion-fixture",
            "name": "Bastion authored fixture",
            "version": "0.1.0",
            "gameplay": {"root": "mod"},
            "visuals": [
                {
                    "target": "mech-model:bastion",
                    "kind": "model",
                    "lod": lod,
                    "needs_gameplay": True,
                    "files": {
                        "mesh": "visuals/close.bwmesh" if lod == 0 else "visuals/distant.bwmesh",
                        "textures": "visuals/colour.bwtex",
                    },
                }
                for lod in (0, 1)
            ],
        },
    )


if __name__ == "__main__":
    main()
