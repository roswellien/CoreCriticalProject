"""Build native Y-up gait tracks about a fitted standing reference.

The exporter owns only generated files. Controllers, geometry and donor clips are
immutable inputs. Refusals name the movement, sample and leg; no ankle is clamped.
The public entry point, prepare_gaits, is also used by the fit report.
"""

from __future__ import annotations

import copy
import json
import math
import struct
from dataclasses import dataclass, replace
from pathlib import Path

import numpy as np

F = np.float32
GAITS = ("stand", "step", "walk", "trot", "run", "limp")
MOVING = GAITS[2:]
# The game only reads the footfalls of these two: it turns the step until they match, and
# starts walking when a foot comes down (mech_data.cpp, mech_move.cpp).
FOOTFALL_GAITS = ("step", "walk")
MAX_FOOTFALL_SHIFT = 0.05
REQUIRED = {"hip", "torso", "lfoot", "rfoot"}
IK_CHANNELS = {side+part for side in "lr" for part in ("thigh", "calf")}
ROTATION_ONLY = {"torso", "larm", "rarm", "lhand", "rhand"} | {
    f"{side}toe{toe:02}" for side in "lr" for toe in range(1, 5)
}
AXIS = np.array([[0, 0, -1, 0], [-1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 0, 1]], float)


class GaitError(ValueError):
    def __init__(self, gait, message, *, side="both", frame=0, **values):
        self.context = gait
        self.detail = f"{side}, frame {frame:g}: {message}"
        self.ids = ["Pelvis", "Foot0_Left", "Foot0_Right"]
        self.record = dict(gait=gait, side=side, frame=float(frame), message=message, **values)
        super().__init__(f"{gait}: {self.detail}")


def require(condition, message, gait="reference", **values):
    if not condition:
        raise GaitError(gait, message, **values)


def quat_matrix(q):
    w, x, y, z = np.asarray(q, float)
    result = np.eye(4)
    result[:3, :3] = [[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                        [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                        [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]]
    return result


def matrix_quat(matrix):
    # Largest diagonal avoids loss of precision at a half turn.
    r = matrix[:3, :3]
    candidates = np.array([1+np.trace(r), 1+2*r[0, 0]-np.trace(r),
                           1+2*r[1, 1]-np.trace(r), 1+2*r[2, 2]-np.trace(r)])
    index = int(np.argmax(candidates))
    q = np.zeros(4)
    q[index] = math.sqrt(max(0., candidates[index])) / 2
    divisor = 4*q[index]
    require(divisor > 1e-10, "Singular rest rotation; correct the controller.")
    if index == 0:
        q[1:] = [r[2, 1]-r[1, 2], r[0, 2]-r[2, 0], r[1, 0]-r[0, 1]]
        q[1:] /= divisor
    else:
        a = index-1
        b, c = (a+1) % 3, (a+2) % 3
        q[0] = (r[c, b]-r[b, c])/divisor
        q[b+1] = (r[b, a]+r[a, b])/divisor
        q[c+1] = (r[c, a]+r[a, c])/divisor
    return q/np.linalg.norm(q)


def slerp(a, b, fraction):
    a, b = np.asarray(a, F), np.asarray(b, F)
    fraction = F(fraction)
    if fraction == 0:
        return a.copy()
    if fraction == 1:
        return b.copy()
    part = F(F(F(a[1]*b[1])+F(a[2]*b[2]))+F(a[3]*b[3]))
    dot = F(F(b[0]*a[0])+part)
    if dot < 0:
        b, dot = -b, -dot
    if float(dot) > .95:
        return np.asarray(a*F(F(1)-fraction)+b*fraction, F)
    value = F(F(1)-F(dot*dot))
    bits = struct.unpack('<i', struct.pack('<f', value))[0]
    sine = struct.unpack('<f', struct.pack('<I', (bits >> 1)+0x1fc00000))[0]
    angle = math.atan2(sine, float(dot))
    sa = math.sin(float(F(float(F(F(1)-fraction))*angle)))
    sb = math.sin(float(F(angle*float(fraction))))
    return np.asarray((np.asarray(a.astype(float)*sa, F)+np.asarray(b.astype(float)*sb, F))*F(1/sine), F)


def decode_motion(document, gait):
    n = document.get("frame_count")
    duration = document.get("loop_time")
    require(type(n) is int and 2 <= n <= 100000 and isinstance(duration, (int, float))
            and math.isfinite(duration) and duration > 0, "Corrupt timing or frame count.", gait)
    tracks = {}
    seen = set()
    for part in document.get("parts", []):
        name = part["name"].lower()
        require(name not in seen and name in REQUIRED | ROTATION_ONLY | IK_CHANNELS,
                f"Unsupported or duplicate animated channel {name}.", gait)
        seen.add(name)
        require(len(part.get("frames", [])) == n, f"Inconsistent {name} key count.", gait)
        translations, rotations = [], []
        for frame in part["frames"]:
            translations.append([frame["translation"][axis] for axis in "xyz"])
            # The reader's field names carry WXYZ, not XYZW.
            rotations.append([frame["rotation"][axis] for axis in "xyzw"])
        p, q = np.asarray(translations, F), np.asarray(rotations, F)
        require(np.isfinite(p).all() and np.isfinite(q).all()
                and np.max(np.abs(np.sum(q*q, axis=1)-1)) <= 1e-5,
                f"Nonfinite translation or nonunit {name} rotation.", gait)
        # pose_gait replaces these rotations with Leg::reach. They are source
        # data to validate, never an alternate IK track in generated motions.
        if name not in IK_CHANNELS:
            tracks[name] = (p, q)
    require(REQUIRED <= tracks.keys(), "Missing hip, torso or ankle channel.", gait)
    return tracks, F(F(n)/F(30))


def hold_still_pose(stand):
    """Show a one-frame standing pose twice; the mech stands exactly as before.

    Every MW3 mech stands in a single frame, but the game's check of added mechs
    (mech_source.cpp, "empty/one-key motion") wants at least two.
    """
    if stand.get("frame_count") != 1:
        return stand
    parts = [dict(part, frames=part["frames"] * 2) for part in stand["parts"]]
    return dict(stand, frame_count=2, loop_time=2 / 30, parts=parts)


def phase(time, duration, n, rate=1.):
    p = F(F(time)*F(rate))
    if p == 0:
        return 0, 1, F(0)
    value = F(p/F(duration))
    value = F(F(n)*F(value-F(math.floor(float(value)))))
    first, second = math.floor(float(value)), math.ceil(float(value))
    return first % n, second % n, F(value-F(first))


def sample(track, time, duration, rate=1.):
    p, q = track
    first, second, fraction = phase(time, duration, len(p), rate)
    return (np.asarray((p[second]-p[first])*fraction+p[first], F),
            slerp(q[first], q[second], fraction))


def pose(position, quaternion, *, zero_travel=False):
    result = quat_matrix(quaternion)
    result[:3, 3] = position
    if zero_travel:
        result[2, 3] = 0
    return result


def controller_frames(controller, standing=None):
    # Fixed sibling import: the packaged bridge establishes this directory.
    from donor_fit import _native_local
    nodes = controller["nodes"]
    names = [node["name"].lower() for node in nodes]
    require(len(names) == len(set(names)), "Duplicate controller names.")
    local = {name: _native_local(node) for name, node in zip(names, nodes)}
    if standing:
        for part in standing.get("parts", []):
            name = part["name"].lower()
            if name in local:
                frame = part["frames"][0]
                local[name] = pose([frame["translation"][a] for a in "xyz"],
                                   [frame["rotation"][a] for a in "xyzw"])
    parents = {}
    for name, node in zip(names, nodes):
        ancestors = node["parent_indices"]
        require(len(ancestors) <= 1, f"Ambiguous parent of {name}.")
        parents[name] = names[ancestors[0]] if ancestors else None
    world, active = {}, set()
    def visit(name):
        if name in world:
            return world[name]
        require(name not in active, "Controller cycle.")
        active.add(name)
        parent = parents[name]
        world[name] = (visit(parent) if parent else np.eye(4)) @ local[name]
        active.remove(name)
        return world[name]
    for name in names:
        visit(name)
    return dict(local=local, world=world, parents=parents)


def leg_geometry(frames, side):
    local, world = frames["local"], frames["world"]
    foot = local[side+"foot"][:3, 3].astype(F)
    thigh, calf = local[side+"thigh"], local[side+"calf"]
    ankle = (np.linalg.inv(calf) @ np.linalg.inv(thigh) @ np.append(foot, 1)).astype(F)
    k = calf[:3, 3].astype(F)
    a = F(np.sqrt(F(F(k[1]*k[1])+F(k[2]*k[2]))))
    b = F(np.sqrt(F(F(ankle[1]*ankle[1])+F(ankle[2]*ankle[2]))))
    require(np.isfinite([a, b]).all() and min(a, b) > .001, "Degenerate YZ leg segment.", side=side)
    return dict(a=a, b=b, t=thigh[:3, 3].astype(F), hip_x=foot[0],
                reach=F(a+b), foot=foot, world=world[side+"foot"])


def solve_leg(geometry, position, chicken, gait="reach", side="both", frame=0):
    """Leg::solve's float32 arithmetic before its unconditional clamp/true."""
    a, b, t = geometry["a"], geometry["b"], geometry["t"]
    p = np.asarray(position, F)
    y, z = F(-F(p[1]-t[1])), F(-F(p[2]-t[2]))
    d2 = F(F(y*y)+F(z*z))
    ik_k = F(-F(F(a*a)+F(b*b)))
    tc = F(b*a)
    ik_m = F(F(1)/F(tc+tc))
    c = F(ik_m*F(ik_k+d2))
    values = dict(distance=float(np.sqrt(d2)), allowed=[float(abs(a-b)), float(a+b)], cosine=float(c))
    require(np.isfinite([y, z, d2, ik_k, tc, ik_m, c]).all()
            and d2 > 1e-12*float(geometry["reach"])**2 and -1 <= c <= 1,
            "Ankle is unreachable or singular; refit pivots or choose another donor.",
            gait, side=side, frame=frame, **values)
    u = F(np.sqrt(F(F(1)-F(c*c))))
    if not chicken:
        u = -u
    knee = F(math.atan2(float(u), float(c)))
    thigh = F(math.atan2(float(z), float(y))
              - math.atan2(float(F(b*u)), float(F(F(b*c)+a))))
    roll = F(math.atan2(float(F(p[0]-geometry["hip_x"])), float(y)))
    reconstructed = np.array([float(a)*math.cos(thigh)+float(b)*math.cos(thigh+knee),
                              float(a)*math.sin(thigh)+float(b)*math.sin(thigh+knee)])
    error = float(np.linalg.norm(reconstructed-[y, z]))
    require(np.isfinite([knee, thigh, roll]).all() and error <= 1e-5*max(1., float(a+b)),
            "Native YZ reconstruction failed.", gait, side=side, frame=frame, error=error)
    return dict(knee=float(knee), thigh=float(thigh), roll=float(roll), cosine=float(c), error=error)


def references(donors, targets, standing, height):
    epsilon = 1e-5*max(1., height)
    for controller in donors+targets:
        basis = controller.get("basis", {})
        require(basis.get("forward") == "-Z" and basis.get("up") == "+Y"
                and basis.get("units") == 1,
                "Reflected or tilted gait basis; align forward -Z and up +Y before fitting.")
    d = [controller_frames(controller, standing) for controller in donors]
    t = [controller_frames(controller) for controller in targets]
    required = REQUIRED | {s+part for s in "lr" for part in ("thigh", "calf")}
    require(all(required <= frames["world"].keys() for frames in d+t), "Missing standing control.")
    toe_policy = {}
    for name in sorted(n for n in ROTATION_ONLY if 'toe' in n):
        supported = []
        for lod in (0,1):
            donor_has = name in d[lod]['world']
            target_has = name in t[lod]['world']
            require(donor_has == target_has,
                    f"LOD {lod} toe mapping differs from its stock movement donor: {name}.")
            if target_has:
                supported.append(lod)
        toe_policy[name] = supported
    names = set(t[0]["world"]) & (required | ROTATION_ONLY)
    pairs = set()
    # Constructor/drawable names can differ between LODs. Follow each named
    # control's ancestry in parallel; compare the actual frames, not filenames.
    for name in sorted(names):
        if 'toe' in name and toe_policy.get(name) == [0]:
            # Stock itself has no distant toe surface/control. The coordinator
            # permits this exact LOD omission; it remains visible in the report.
            continue
        require(name in t[1]["world"], f"LOD 1 lacks {name}.")
        first, second = name, name
        while first is not None or second is not None:
            require(first is not None and second is not None,
                    f"LOD ancestry differs for {name}.")
            pairs.add((first,second))
            first, second = t[0]['parents'][first], t[1]['parents'][second]
    for first_name, second_name in sorted(pairs):
        names.update((first_name,second_name))
        for space in ("local", "world"):
            first, second = t[0][space][first_name], t[1][space][second_name]
            require(np.linalg.norm(first[:3, 3]-second[:3, 3]) <= epsilon,
                    f"LOD standing landmark differs: {first_name}.")
            require(rotation_error(first, second) <= 1e-4, f"LOD rest rotation differs: {first_name}.")
    for frames in d+t:
        for name in names & frames["world"].keys():
            for space in ("local", "world"):
                r = frames[space][name][:3, :3]
                require(np.isfinite(r).all() and np.linalg.det(r) > .9999
                        and np.max(np.abs(r.T@r-np.eye(3))) < 1e-4,
                        f"Reflected, scaled or tilted rest frame: {name}.")
    require(abs(t[0]["world"]["hip"][2, 3]) <= epsilon, "Standing hip Z must be zero.")
    donor_legs = [{s: leg_geometry(frames, s) for s in "lr"} for frames in d]
    target_legs = [{s: leg_geometry(frames, s) for s in "lr"} for frames in t]
    s0 = min(float(target_legs[l][s]["reach"] / donor_legs[l][s]["reach"])
             for l in (0, 1) for s in "lr")
    require(math.isfinite(s0) and s0 > 0, "Invalid reach ratio.")
    return dict(donor=d, target=t, donor_legs=donor_legs, target_legs=target_legs,
                s0=s0, height=height, epsilon=epsilon, toe_lods=toe_policy)


def definition_speed(definition):
    """MechData::config_speed for the first saved definition configuration."""
    from donor_fit import _definition_value
    mass = _definition_value(definition, "max_mass")
    rating = _definition_value(definition, "rating")
    require(isinstance(mass, (int, float)) and isinstance(rating, (int, float))
            and math.isfinite(mass) and math.isfinite(rating) and mass > 0 and rating > 0,
            "Definition lacks a finite engine rating and maximum mass for the ground-speed check.")
    speed = F(F(F(F(F(rating)/F(mass))*F(1.5))*F(10.8))*F(.2778))
    return float(speed)


def rotation_error(first, second):
    # Native float matrices are slightly nonorthogonal even when identical.
    # Compare their unit rotations; orthogonality itself is checked separately.
    first_q, second_q = matrix_quat(first), matrix_quat(second)
    return 2*math.acos(min(1.,abs(float(first_q@second_q))))


def validate_knee_stance(frames, chicken, epsilon):
    """The standing YZ bend must agree with the definition's native sign."""
    for side in "lr":
        hip_inverse = np.linalg.inv(frames["world"]["hip"])
        h, k, a = [(hip_inverse @ frames["world"][side+part])[:3, 3]
                   for part in ("thigh", "calf", "foot")]
        upper, lower = k-h, a-k
        bend = upper[1]*lower[2]-upper[2]*lower[1]
        # Pitch about +X has positive YZ cross product. A straight stance
        # has no sign; it is admitted only if the reach precheck is nonsingular.
        expected = 1 if chicken else -1
        require(expected*bend >= -epsilon, "Standing knee direction disagrees with chicken; correct pivots or donor.",
                side=side, signed_bend=float(bend))


def shown_movement(document, refs):
    """Leave out parts that the game can't move on both detail models of this mech.

    The game refuses a clip that moves a part one of the models lacks. MW3's far-away models
    have no toes, and an import's toes are rigid with its feet, so toe movement is left out.
    Some clips also move parts, such as ankles, that not even the MW3 mech itself has.
    Returns the clip and why each part was left out. Any other missing part stays in and is
    refused later.
    """
    left_out, kept = {}, []
    for part in document["parts"]:
        name = part["name"].lower()
        on_mw3_mech = any(name in frames["world"] for frames in refs["donor"])
        on_both_models = all(name in frames["world"] for frames in refs["target"])
        if not on_mw3_mech:
            left_out[name] = "MW3 doesn't show it on this mech either"
        elif "toe" in name and not on_both_models:
            left_out[name] = "the imported feet are one piece"
        else:
            kept.append(part)
    return dict(document, parts=kept), left_out


# The furthest the left foot may be moved to keep the loop's start: under half a centimetre.
MAX_START_SHIFT = .005


def keep_loop_start(donor_foot, foot, gait):
    """Make the game start this loop at the same key as the MW3 mech's loop.

    The game starts a loop where the left foot is furthest back (initialize). Two keys can be
    almost equal there, and the import's other leg shape may then pick the other one, which
    would put the movement out of step with the others while the game blends them.
    """
    key = int(np.argmin(donor_foot[:, 2]))
    # argmin takes the first of several equal keys, as the game does. So an equal key that comes
    # earlier counts as another start too.
    if int(np.argmin(foot[:, 2])) == key:
        return
    furthest_back = foot[:, 2].min()-F(1e-4)
    shift = float(foot[key, 2]-furthest_back)
    require(shift <= MAX_START_SHIFT, "The movement would start at another moment than on the MW3 mech.",
            gait, shift=shift)
    foot[key, 2] = furthest_back


@dataclass(frozen=True)
class Adjustment:
    """What a movement needs on top of MW3's own, because the import is built differently.

    `hip_turn` is the share of the hips' twist and sideways tilt that is kept. `foot_heights` gives,
    for "l" and "r", how much higher (or, below zero, lower) each key puts the foot than MW3's
    movement would. `foot_places` gives the same for its place on the ground: sideways and along.
    """
    hip_turn: float = 1.
    foot_heights: dict | None = None
    foot_places: dict | None = None


NO_ADJUSTMENT = Adjustment()


def wide_hip_turn(refs):
    """The share of the hip turn that swings wider hips as far as the MW3 mech's own, at most 1.

    The game looks for a foot's furthest and highest moment in the turning hips' own frame. There
    the turn of wide hips can outweigh the foot's own movement, and the game picks another moment.
    """
    half_width = [abs(float(frames["local"]["lfoot"][0, 3]-frames["local"]["rfoot"][0, 3]))/2
                  for frames in (refs["donor"][0], refs["target"][0])]
    require(min(half_width) > 0, "The standing feet are in one line.")
    return min(1., half_width[0]*refs["s0"]/half_width[1])


def narrow_hip_turn(turn, share):
    """The same 3x3 hip turn, with only `share` of its twist and its tilt to the side.

    Those two swing the hip joints, the wider the further. The nod about the sideways X axis
    doesn't, so it stays.
    """
    matrix = np.eye(4)
    matrix[:3, :3] = turn
    quaternion = matrix_quat(matrix)
    if quaternion[0] < 0:  # the same turn, the short way round
        quaternion = -quaternion
    length = float(np.linalg.norm(quaternion[1:]))
    if length < 1e-12:
        return np.eye(3)
    angles = quaternion[1:]/length*2*math.atan2(length, float(quaternion[0]))
    angles = angles*np.array([1, share, share])
    angle = float(np.linalg.norm(angles))
    if angle < 1e-12:
        return np.eye(3)
    return quat_matrix([math.cos(angle/2), *(angles/angle*math.sin(angle/2))])[:3, :3]


def height_change_at(heights, time, duration):
    """The foot's height change between two keys, where the game moves it evenly."""
    first, second, fraction = phase(time, duration, len(heights))
    return float(heights[first]+(heights[second]-heights[first])*float(fraction))


# A foot takes over the height of the MW3 mech's sole while that sole is this close to the ground,
# as shares of the mech's height. Further up the change fades out, so the swing stays as it is.
SOLE_NEAR_GROUND = .02
SOLE_OFF_GROUND = .06
# How far a standing sole may be above the ground. The two feet of a real mech are not exactly
# equal: the MW5 Bushwacker's differ by 1.6 millimetres, which is just inside this share.
HOVER_TOLERANCE = 0.0002
# A foot that this code raised may be this far above the ground while the MW3 mech's stands.
# That is stricter than for a foot that hangs by itself because of its shape: as long as the other
# foot carries the mech, that one is only reported (see `hanging_feet`).
RAISED_FOOT_LIMIT = .0025


def sole_heights_to_match(soles, key_count, earlier, height):
    """Heights for both feet that bring their soles to where the MW3 mech has its own.

    Feet of another length leave the ground earlier, or dig in deeper, when they are turned like
    the MW3 mech's. `soles` holds the lowest point of each sole, sampled over the loop.
    """
    key_places = ((np.arange(key_count)-soles["first"]) % key_count)/key_count
    heights = {}
    for side, name in enumerate("lr"):
        mw3, own = (np.interp(key_places, soles["places"], np.asarray(soles[mech])[:, side], period=1.)
                    for mech in ("stock", "fitted"))
        near_ground = np.clip((SOLE_OFF_GROUND*height-mw3)/((SOLE_OFF_GROUND-SOLE_NEAR_GROUND)*height), 0, 1)
        too_high = near_ground*np.maximum(0, own-np.maximum(mw3, 0))
        too_deep = np.maximum(0, np.minimum(mw3, 0)-own)
        before = earlier[name] if earlier else np.zeros(key_count)
        # Begin and end a lowering gently, or the foot changes its speed with a jerk. It may only
        # go deeper where that keeps the sole above the ground or above the MW3 mech's own sole.
        gentle = -(np.roll(too_high, 1)+2*too_high+np.roll(too_high, -1))/4
        deepest = np.minimum(0, np.minimum(mw3, 0)-own)
        heights[name] = before+np.minimum(-too_high, np.maximum(gentle, deepest))+too_deep
    return heights


# Keys of a planted foot may be moved over the ground by this share of the mech's height: about two
# millimetres for a mech of nine metres.
FOOT_PLACE_LIMIT = .0002


def _key_shares(time, duration, first, key_count):
    """How much each key of the clip counts in the pose that the game plays at `time`.

    The game first turns every clip into 60 keys that begin at key `first`, and plays those.
    """
    shares = np.zeros(key_count)
    before, after, fraction = phase(time, duration, 60)
    for played_key, played_share in ((before, 1-float(fraction)), (after, float(fraction))):
        one, two, between = phase(float(duration)/60*played_key, duration, key_count)
        shares[(one+first) % key_count] += played_share*(1-float(between))
        shares[(two+first) % key_count] += played_share*float(between)
    return shares


def foot_places_without_slides(native, tracks, slides, earlier):
    """Move the keys of planted feet a hair, so that no foot slides further than the MW3 mech's.

    The game moves a foot in a straight line between two keys while the hips turn. Hips that turn
    less than the MW3 mech's therefore bend the foot's path a little differently, although each key
    is at the right place. A slide depends linearly on the places of the keys around it, so
    the slide that is furthest over its limit is brought back by the smallest possible moves, until
    none is left. `slides` holds the measured slides of the unfinished movement. Returns the new
    places, or None if there is no answer.
    """
    duration, key_count = native["duration"], len(tracks["hip"][0])
    hip_turns = [quat_matrix(turn)[:3, :3] for turn in tracks["hip"][1]]
    places = {}
    for side in "lr":
        weights, distances, limits = [], [], []
        start = earlier[side].ravel() if earlier else np.zeros(2*key_count)
        for row in slides:
            if row["side"] != side:
                continue
            weight = np.zeros((key_count, 2))
            # A slide is the difference between the foot's place at its end and at its begin.
            for frame, sign in ((row["frame"], 1), (row["previous_frame"], -1)):
                time = frame*float(duration)/60
                hips = pose(*sample(native["tracks"]["hip"], time, duration), zero_travel=True)[:3, :3]
                for key, share in enumerate(_key_shares(time, duration, native["first"], key_count)):
                    if share:
                        over_ground = hips @ hip_turns[key].T
                        # The checks measure forwards along +Z and sideways along -X.
                        direction = over_ground[2] if row["direction"] == "along" else -over_ground[0]
                        weight[key] += sign*share*direction[[0, 2]]
            if side == "l":
                # The loop starts at this key. The checks allow a slide there when the start moves,
                # so a foot may not earn that allowance by being moved here.
                weight[native["first"], 1] = 0.
            weight = weight.ravel()
            if weight @ weight < 1e-12:
                continue
            weights.append(weight)
            distances.append(row["hip_travel"]+row["ankle_change"]-weight @ start)
            # Stay a little under the limit, because the keys are stored with limited precision.
            limits.append(max(0., row["allowed"]-3e-6))
        moved = start.copy()
        if weights:
            weights, distances, limits = np.array(weights), np.array(distances), np.array(limits)
            lengths = np.sqrt((weights*weights).sum(axis=1))
            for _ in range(5000):
                slide = weights @ moved+distances
                excess = (np.abs(slide)-limits)/lengths
                worst = int(np.argmax(excess))
                if excess[worst] <= 1e-7:
                    break
                moved -= weights[worst]/lengths[worst]*np.sign(slide[worst])*excess[worst]
            else:
                return None
        places[side] = moved.reshape(key_count, 2)
    return places


def raised_feet_that_float(soles, heights, height):
    """The moments where a foot that was raised hangs in the air while the MW3 mech's stands."""
    floating = []
    key_count = len(heights["l"])
    for side, name in enumerate("lr"):
        raised = np.interp(soles["places"], ((np.arange(key_count)-soles["first"]) % key_count)/key_count,
                           heights[name], period=1.)
        off_ground = np.asarray(soles["fitted"])[:, side]
        mw3_stands = np.asarray(soles["stock"])[:, side] <= HOVER_TOLERANCE*height
        floats = (raised > 0) & mw3_stands & (off_ground > RAISED_FOOT_LIMIT*height)
        floating.extend(dict(check="raised_foot_floats", side=side, frame=60*float(soles["places"][i]),
                             error=float(off_ground[i])) for i in np.flatnonzero(floats))
    return floating


def foot_path_errors(tracks, donor_tracks, refs, scale, stride_share, adjustment=NO_ADJUSTMENT):
    """How far each foot is from where the MW3 mech's own foot belongs, at every key.

    A foot's place is its movement away from where it stands, with the hips as the origin along
    the ground. Returns x, y and z for each key, for "l" and "r".
    """
    size = np.array([scale, scale, scale*stride_share])

    def movement(frames, moving, name):
        standing_hip = frames["local"]["hip"].copy()
        standing_hip[2, 3] = 0
        standing_foot = standing_hip @ np.append(frames["local"][name][:3, 3], 1)
        hips, feet = moving["hip"], moving[name][0]
        return np.array([(pose(hip, turn, zero_travel=True) @ np.append(foot, 1)-standing_foot)[:3]
                         for hip, turn, foot in zip(*hips, feet)])

    errors = {}
    for side in "lr":
        name = side+"foot"
        expected = size*movement(refs["donor"][0], donor_tracks, name)
        if adjustment.foot_heights:
            expected[:, 1] += adjustment.foot_heights[side]
        if adjustment.foot_places:
            expected[:, [0, 2]] += adjustment.foot_places[side]
        errors[side] = movement(refs["target"][0], tracks, name)-expected
    return errors


def turn_from_rest(frames, name, quaternion):
    """A part's turn away from its rest pose, along the mech's axes while its parent rests."""
    parent = frames["parents"][name]
    parent_axes = frames["world"][parent][:3, :3] if parent else np.eye(3)
    rest = frames["local"][name][:3, :3]
    return parent_axes @ quat_matrix(quaternion)[:3, :3] @ rest.T @ parent_axes.T


def foot_turn_over_ground(frames, tracks, name, key):
    """A foot's turn away from standing, as it is seen from outside."""
    hips, foot = (quat_matrix(tracks[part][1][key])[:3, :3] for part in ("hip", name))
    return hips @ foot @ frames["world"][name][:3, :3].T


def check_follows_donor(tracks, donor_tracks, refs, scale, stride_share, hip_drop, gait,
                        adjustment=NO_ADJUSTMENT):
    """Refuse a clip that isn't the MW3 mech's movement at the import's size, key by key.

    The ground checks look at heights and sliding. They can't see a planted foot that swivels,
    a body that stands too low, or a foot that is held still at the wrong place.
    """
    without_toes = {name for name in donor_tracks if "toe" not in name}
    require(without_toes <= tracks.keys() <= donor_tracks.keys(),
            "The movement moves other parts than on the MW3 mech.", gait)
    if adjustment.foot_places:
        furthest = max(float(np.abs(places).max()) for places in adjustment.foot_places.values())
        require(furthest <= FOOT_PLACE_LIMIT*refs["height"],
                "The feet would have to move too far to stop sliding.", gait, distance_moved=furthest)
    donor_hips, hips = donor_tracks["hip"][0], tracks["hip"][0]
    require(len(hips) == len(donor_hips), "The movement has another number of keys.", gait)

    donor, target = refs["donor"][0], refs["target"][0]
    donor_standing = donor["local"]["hip"][:3, 3]
    standing = target["local"]["hip"][:3, 3].copy()
    standing[1] -= hip_drop
    standing[2] = 0
    size = np.array([scale, scale, scale*stride_share])
    hip_error = np.abs(hips-(standing+size*(donor_hips-donor_standing))).max(axis=1)
    worst = int(np.argmax(hip_error))
    require(hip_error[worst] <= refs["epsilon"], "The body isn't where the MW3 mech carries it.",
            gait, frame=worst, error=float(hip_error[worst]))

    start = int(np.argmin(donor_tracks["lfoot"][0][:, 2]))
    if gait in MOVING:
        require(int(np.argmin(tracks["lfoot"][0][:, 2])) == start,
                "The movement would start at another moment than on the MW3 mech.", gait)
        # The slide check allows more where keep_loop_start() moved this key, and can't tell why.
        require(not adjustment.foot_places or adjustment.foot_places["l"][start, 1] == 0,
                "The key that starts the loop may not be moved to stop a slide.", gait, frame=start)
    for side, errors in foot_path_errors(tracks, donor_tracks, refs, scale, stride_share,
                                         adjustment).items():
        allowed = np.full(errors.shape, refs["epsilon"])
        if side == "l" and gait in MOVING:
            # keep_loop_start() may have moved this one key. The hips can tilt the foot's axes a
            # little, so the move shows in every direction.
            allowed[start] += MAX_START_SHIFT
        excess = (np.abs(errors)-allowed).max(axis=1)
        worst = int(np.argmax(excess))
        require(excess[worst] <= 0, "The foot isn't where the MW3 mech puts it.", gait, side=side,
                frame=worst, error=errors[worst].tolist())

    for name, (_, turns) in tracks.items():
        for key, (turn, donor_turn) in enumerate(zip(turns, donor_tracks[name][1])):
            fitted, wanted = turn_from_rest(target, name, turn), turn_from_rest(donor, name, donor_turn)
            if adjustment.hip_turn < 1 and name == "hip":
                wanted = narrow_hip_turn(wanted, adjustment.hip_turn)
            elif adjustment.hip_turn < 1 and name in ("lfoot", "rfoot"):
                fitted = foot_turn_over_ground(target, tracks, name, key)
                wanted = foot_turn_over_ground(donor, donor_tracks, name, key)
            difference = np.abs(fitted-wanted).max()
            require(difference <= 1e-4, f"{name} isn't turned as on the MW3 mech.", gait,
                    frame=key, error=float(difference))


def transfer(document, refs, scale, gait, *, stride_share=1., hip_drop=0., adjustment=NO_ADJUSTMENT):
    """Give the target the donor's movement, `scale` times as large.

    `hip_drop` carries the whole body that much lower while the feet stay where they are, and
    `stride_share` shortens the movement along the ground. Neither changes how high a foot
    is lifted: a lower lift with the same foot rotation would push the toes into the ground.
    With less hip turn (see Adjustment) the feet keep their place and direction over the ground.
    """
    stride_scale = scale*stride_share
    source, duration = decode_motion(document, gait)
    donor, target = refs["donor"][0], refs["target"][0]
    hd0, ht0 = donor["local"]["hip"], target["local"]["hip"]
    require(abs(ht0[2, 3]) <= refs["epsilon"], "Standing hip has root travel.", gait)
    output = {}
    for name, (positions, quaternions) in source.items():
        if 'toe' in name and not refs.get('toe_lods',{}).get(name,[0,1]):
            continue
        if 'toe' not in name:
            require(all(name in frames["world"] for frames in refs["target"]),
                    f"Animated channel {name} is not supported in both LODs.", gait)
        parent_d, parent_t = donor["parents"][name], target["parents"][name]
        cd = donor["world"][parent_d] if parent_d else np.eye(4)
        ct = target["world"][parent_t] if parent_t else np.eye(4)
        change = ct[:3, :3].T @ cd[:3, :3]
        rd0, rt0 = donor["local"][name][:3, :3], target["local"][name][:3, :3]
        rotations = []
        for key, q in enumerate(quaternions):
            rotation = np.eye(4)
            turn = change @ (quat_matrix(q)[:3, :3] @ rd0.T) @ change.T
            if adjustment.hip_turn < 1 and name == "hip":
                turn = narrow_hip_turn(turn, adjustment.hip_turn)
            rotation[:3, :3] = turn @ rt0
            if adjustment.hip_turn < 1 and name in ("lfoot", "rfoot"):
                mw3_hips = quat_matrix(source["hip"][1][key])[:3, :3] @ hd0[:3, :3].T @ ht0[:3, :3]
                own_hips = narrow_hip_turn(mw3_hips @ ht0[:3, :3].T, adjustment.hip_turn) @ ht0[:3, :3]
                rotation[:3, :3] = own_hips.T @ mw3_hips @ rotation[:3, :3]
            result = matrix_quat(rotation)
            if rotations and np.dot(rotations[-1], result) < 0:
                result = -result
            rotations.append(result)
        output[name] = (np.repeat(target["local"][name][None, :3, 3], len(positions), axis=0).astype(F),
                        np.asarray(rotations, F))
    output["hip"][0][:] = ht0[:3, 3]+scale*(source["hip"][0]-hd0[:3, 3])
    output["hip"][0][:, 1] -= hip_drop
    output["hip"][0][:, 2] = stride_scale*(source["hip"][0][:, 2]-hd0[2, 3])
    pd0, pt0 = hd0.copy(), ht0.copy()
    pd0[2, 3] = pt0[2, 3] = 0
    for side in "lr":
        name = side+"foot"
        gd0 = pd0 @ np.append(donor["local"][name][:3, 3], 1)
        gt0 = pt0 @ np.append(target["local"][name][:3, 3], 1)
        for i in range(len(source[name][0])):
            pd = pose(source["hip"][0][i], source["hip"][1][i], zero_travel=True)
            pt = pose(output["hip"][0][i], output["hip"][1][i], zero_travel=True)
            wd = pd @ np.append(source[name][0][i], 1)
            wt = gt0.copy()
            wt[:3] += np.array([scale, scale, stride_scale])*(wd[:3]-gd0[:3])
            if adjustment.foot_heights:
                wt[1] += adjustment.foot_heights[side][i]
            if adjustment.foot_places:
                wt[[0, 2]] += adjustment.foot_places[side][i]
            output[name][0][i] = (np.linalg.inv(pt) @ wt)[:3]
    if gait in MOVING:
        keep_loop_start(source["lfoot"][0], output["lfoot"][0], gait)
    result = copy.deepcopy(document)
    result["loop_time"] = float(duration)
    result['parts'] = [part for part in result['parts'] if part['name'].lower() in output]
    for part in result["parts"]:
        p, q = output[part["name"].lower()]
        part["frames"] = [dict(translation=dict(zip("xyz", map(float, pp))),
                               rotation=dict(zip("xyzw", map(float, qq)))) for pp, qq in zip(p, q)]
    return result


def initialize(document, gait, speed=None):
    tracks, duration = decode_motion(document, gait)
    n = document["frame_count"]
    stride = abs(F(tracks["hip"][0][-1, 2]-tracks["hip"][0][0, 2]))
    stride = F(0) if stride < 1 else stride
    speed = (10. if gait in MOVING else 0.) if speed is None else speed
    mult = F(F(F(speed)*duration)/stride) if speed > 0 and stride > 1 else F(1)
    velocities = None
    if speed > 0:
        positions = tracks["hip"][0]
        per = F(F(n)/duration)
        velocities = np.asarray((positions-np.vstack((np.zeros((1, 3), F), positions[:-1])))*per, F)
        velocities[0] = (velocities[1]-velocities[-1])*F(.5)+velocities[-1]
    first = int(np.argmin(tracks["lfoot"][0][:, 2]))
    rotated = {name: (np.roll(p, -first, axis=0), np.roll(q, -first, axis=0))
               for name, (p, q) in tracks.items()}
    if velocities is not None:
        velocities = np.roll(velocities, -first, axis=0)
    times, time = [], F(0)
    for _ in range(60):
        times.append(time)
        time = F(time+F(duration/F(60)))
    resampled = {}
    for name, track in rotated.items():
        samples = [sample(track, time, duration) for time in times]
        resampled[name] = (np.array([p for p, _ in samples], F), np.array([q for _, q in samples], F))
    if velocities is not None:
        identity = np.tile([1, 0, 0, 0], (n, 1))
        velocities = np.array([sample((velocities, identity), time, duration)[0] for time in times], F)
    best, top, event = F(10), F(-10), F(0)
    time = F(0)
    while time <= duration:
        left = sample(resampled["lfoot"], time, duration, mult)[0]
        right = sample(resampled["rfoot"], time, duration, mult)[0]
        distance = F(abs(F(abs(left[2])-abs(right[2]))))
        if (distance < best or distance < F(.2)) and right[1] > top:
            best, top, event = distance, right[1], time
        time = F(time+F(.01))
    half = F(duration*F(.5))
    other = F(event-half) if F(event+half) > duration else F(event+half)
    quarter = F(F(half*F(.5))+min(event, other))
    return dict(tracks=resampled, duration=duration, stride=float(stride), mult=float(mult),
                first=first, best=float(best), events=[float(event), float(other), float(quarter)],
                velocities=velocities)


def validation_times(tracks, duration, legs):
    n = len(tracks["hip"][0])
    times = {float(F(F(i)*duration/F(2*n))) for i in range(2*n)}
    time = F(0)
    for _ in range(60):
        times.add(float(time))
        time = F(time+F(duration/F(60)))
    time = F(0)
    while time <= duration:
        times.add(float(time))
        time = F(time+F(.01))
    # The minimum of the quadratic YZ distance can be inside a linear interval.
    for side in "lr":
        positions = tracks[side+"foot"][0]
        for i, first in enumerate(positions):
            last = positions[(i+1) % n]
            for geometry in (row[side] for row in legs):
                start = first[1:]-geometry["t"][1:]
                delta = last[1:]-first[1:]
                denominator = float(delta@delta)
                if denominator:
                    fraction = max(0., min(1., -float(start@delta)/denominator))
                    times.add(float(F((i+fraction)*float(duration)/n)))
    times.add(float(F(duration*F(1-1e-6))))
    return sorted(times)


def native_validation_times(native, legs):
    times = set(validation_times(native['tracks'],native['duration'],legs))
    time = F(0)
    duration = native['duration']
    while time <= duration:
        # footfalls samples real time after set_speed(1), so phase advances
        # at mult, not at one. Include those exact rate-dependent poses too.
        phase_time = F(F(time)*F(native['mult']))
        phase_time = F(phase_time-F(math.floor(float(phase_time/duration)))*duration)
        times.add(float(phase_time))
        time = F(time+F(.01))
    return sorted(times)


def footfall_difference(first, second):
    """How far apart two clips' left footfalls are, as a share of the loop (0 to 0.5).

    The game looks for the footfall at playing speed, so its time has to be turned into the
    place in the loop before two clips with different strides can be compared.
    """
    places = [clip["events"][0]*clip["mult"]/float(clip["duration"]) % 1 for clip in (first, second)]
    difference = abs(places[0]-places[1])
    return min(difference, 1-difference)


def validate(document, donor_document, refs, scale, gait, chicken, *, stride_share=1., hip_drop=0.,
             adjustment=NO_ADJUSTMENT):
    stride_scale = scale*stride_share
    tracks, duration = decode_motion(document, gait)
    donor_tracks, _ = decode_motion(donor_document, gait)
    stride = abs(float(F(tracks["hip"][0][-1, 2]-tracks["hip"][0][0, 2])))
    donor_stride = abs(float(F(donor_tracks["hip"][0][-1, 2]-donor_tracks["hip"][0][0, 2])))
    require(gait not in MOVING or stride >= 1., "Serialized stride is below 1.", gait, stride=stride)
    require(abs(stride-stride_scale*donor_stride) <= 1e-5*max(1., stride_scale*donor_stride),
            "Stride does not match the common trajectory scale.", gait, stride=stride)
    check_follows_donor(tracks, donor_tracks, refs, scale, stride_share, hip_drop, gait, adjustment)
    native = initialize(document, gait)
    # The game's search starts at 10 and keeps that if no moment is better.
    require(native["best"] < 10, "The game finds no footfall.", gait)
    footfall_shift = footfall_difference(initialize(donor_document, gait), native)
    if gait in FOOTFALL_GAITS:
        require(footfall_shift <= MAX_FOOTFALL_SHIFT,
                "The foot comes down at another moment than on the MW3 mech.", gait,
                share_of_loop=footfall_shift)
    errors, contacts = [], {s: [] for s in "lr"}
    samples = validation_times(tracks, duration, refs["target_legs"])
    for time in samples:
        pd = pose(*sample(donor_tracks["hip"], time, duration), zero_travel=True)
        pt = pose(*sample(tracks["hip"], time, duration), zero_travel=True)
        for side in "lr":
            name = side+"foot"
            foot = sample(tracks[name], time, duration)[0]
            wd = pd @ np.append(sample(donor_tracks[name], time, duration)[0], 1)
            wt = pt @ np.append(foot, 1)
            gd = refs["donor"][0]["world"][name][1, 3]
            gt = refs["target"][0]["world"][name][1, 3]
            clearance_d, clearance_t = wd[1]-gd, wt[1]-gt
            if adjustment.foot_heights:
                # Compare with MW3's movement as if the foot hadn't been moved up or down.
                clearance_t -= height_change_at(adjustment.foot_heights[side], time, duration)
            error = abs(clearance_t-scale*clearance_d)
            # Between two keys the hip turns while the foot moves straight, so the two mechs
            # can't agree to the last digit there.
            require(error <= 10*refs["epsilon"], "Transformed ankle height differs.", gait,
                    side=side, frame=time*30, error=float(error))
            require(clearance_d >= -.2 and clearance_t >= -scale*.2-refs["epsilon"],
                    "Foot has negative swing clearance.", gait, side=side, frame=time*30,
                    clearance=float(clearance_t))
            boundary = min(abs(abs(clearance_d)-.2)*scale, abs(abs(clearance_t)-scale*.2))
            donor_contact, target_contact = abs(clearance_d) <= .2, abs(clearance_t) <= scale*.2
            require(boundary <= 10*refs["epsilon"] or donor_contact == target_contact,
                    "Contact order changed.", gait, side=side, frame=time*30)
            contacts[side].append([float(time), bool(target_contact)])
            for lod in (0, 1):
                result = solve_leg(refs["target_legs"][lod][side], foot, chicken,
                                   gait, side, time*30)
                errors.append(result["error"])
    # Native resampling changes interpolation intervals; inspect these as well.
    for time in native_validation_times(native, refs['target_legs']):
        for side in "lr":
            foot = sample(native["tracks"][side+"foot"], time, duration)[0]
            for lod in (0, 1):
                solve_leg(refs["target_legs"][lod][side], foot, chicken, gait, side, float(time)*30)
    for name, track in tracks.items():
        p0, q0 = sample(track, 0, duration)
        pn, qn = sample(track, duration*F(1-1e-6), duration)
        if name == "hip":
            p0[2] = pn[2] = 0
        cosine = abs(float(np.dot(qn, q0)))/float(np.linalg.norm(qn)*np.linalg.norm(q0))
        require(np.linalg.norm(pn-p0) <= refs["epsilon"] and
                2*math.acos(min(1., cosine)) <= 1e-4,
                f"Closing pose differs for {name}.", gait)
    return dict(stride=stride, scale=scale, footfall_best=native["best"], footfall_shift=footfall_shift, events=native["events"],
                mult=native["mult"], native_reach_clamps=0, samples=len(samples),
                max_reconstruction_error=max(errors), contacts=contacts)


def fit_movement(motion, refs, gait, chicken, hip_height, failures, check_visual):
    """Find the smallest change that lets the legs follow this movement, or return None.

    The legs are never stretched. If they are too short, the body is carried a little lower,
    by at most a tenth of the hip height. If a sole then leaves the ground or digs in where the
    MW3 mech's doesn't, that foot alone is moved up or down. If a planted foot slides further than
    the MW3 mech's, its keys are moved a hair. If that isn't enough, the stride gets shorter. Wide
    hips turn less only if the movement can't be fitted with the MW3 mech's full turn.
    """
    for narrower in (False, True):
        # A standing mech's hips don't turn.
        if narrower and gait == "stand":
            break
        hip_turn = wide_hip_turn(refs) if narrower else 1.
        if narrower and hip_turn == 1:
            break
        for reduction in range(11):
            stride_share = 1-.05*reduction
            adjustment = Adjustment(hip_turn)
            refinements = dict(heights=0, places=0)
            while True:
                fitted, refused = _lower_body_until_legs_reach(
                    motion, refs, gait, chicken, hip_height, failures, check_visual,
                    stride_share, adjustment)
                if fitted is not None:
                    return fitted
                if refused is None or gait == "stand":
                    break
                document, visual = refused
                checks = {row["check"] for row in visual["failures"]}
                if checks & SOLE_CHECKS and refinements["heights"] < FOOT_REFINEMENTS:
                    refinements["heights"] += 1
                    heights = sole_heights_to_match(visual["soles"], motion["frame_count"],
                                                    adjustment.foot_heights, refs["height"])
                    adjustment = replace(adjustment, foot_heights=heights)
                elif checks == {"stance_slip"} and refinements["places"] < FOOT_REFINEMENTS:
                    refinements["places"] += 1
                    # Both models have the same pivots, so their feet slide the same.
                    places = foot_places_without_slides(
                        initialize(document, gait, speed=visual["ground_speed"]),
                        decode_motion(document, gait)[0], visual["lods"][0]["stance_slip"],
                        adjustment.foot_places)
                    if places is None:
                        break
                    adjustment = replace(adjustment, foot_places=places)
                else:
                    break
    return None


def differs_from_the_mw3_movement(report):
    """Whether a person should look at this movement before the mech is exported."""
    return bool(report["hip_drop"] or report["reduction"] or report["hip_turn"] < 1
                or report["foot_height_changes"] or report["foot_place_change"])


# A moved foot is somewhere else between the keys too, so the result is measured again.
FOOT_REFINEMENTS = 3
SOLE_CHECKS = {"ground_support", "sole_penetration"}


def _lower_body_until_legs_reach(motion, refs, gait, chicken, hip_height, failures, check_visual,
                                 stride_share, adjustment):
    """Returns (fitted movement, None), or (None, (clip, its visual check)) if that check refused it."""
    scale = refs["s0"]
    for percent in range(11):
        # A standing mech must keep its height, or it would sink when it stops.
        if gait == "stand" and percent:
            break
        hip_drop = percent/100*hip_height
        attempt = dict(scale=scale, hip_drop=hip_drop, reduction=1-stride_share,
                       hip_turn=adjustment.hip_turn, feet_raised_or_lowered=bool(adjustment.foot_heights),
                       feet_moved_over_ground=bool(adjustment.foot_places))
        refused = None
        try:
            document = transfer(motion, refs, scale, gait, stride_share=stride_share,
                                hip_drop=hip_drop, adjustment=adjustment)
            report = validate(document, motion, refs, scale, gait, chicken, stride_share=stride_share,
                              hip_drop=hip_drop, adjustment=adjustment)
            visual = check_visual(document, scale*stride_share, stride_share)
            if adjustment.foot_heights:
                visual["failures"].extend(raised_feet_that_float(visual["soles"], adjustment.foot_heights, refs["height"]))
            if not visual["failures"]:
                visual.pop("soles", None)
                moved = {side: dict(raised=max(0., float(heights.max())), lowered=max(0., -float(heights.min())))
                         for side, heights in (adjustment.foot_heights or {}).items()}
                largest_move = max((float(np.abs(places).max()) for places in (adjustment.foot_places or {}).values()),
                                   default=0.)
                return (document, dict(report, **attempt, foot_height_changes=moved,
                                       foot_place_change=largest_move, visual=visual)), None
            error = GaitError(gait, "Visual gait check failed.", failures=visual["failures"])
            refused = document, visual
        except GaitError as refusal:
            error = refusal
        failures.append({**attempt, **error.record})
        checks = {row["check"] for row in error.record.get("failures", ())}
        # A leg that can't reach also drags its planted foot, and a moved foot needs a little more
        # reach. So look at the slides of an adjusted movement only once its legs are long enough.
        adjusted = adjustment != NO_ADJUSTMENT
        only_out_of_reach = checks == {"reach_clamps"} or (adjusted and checks == {"reach_clamps", "stance_slip"})
        if "distance" in error.record or only_out_of_reach:
            continue
        return None, refused
    return None, None


def step_rate(movements, transitions):
    """How many times as fast as the MW3 mech the import steps, at the same ground speed."""
    from donor_movement_ranges import run_share_at_top_speed
    visual = {gait: movements[gait]["visual"] for gait in ("walk", "trot", "run")}
    run_share = run_share_at_top_speed(transitions)
    # The game mixes the loop times of two movements in the same proportion as their poses.
    stock_top_loop = (run_share*visual["run"]["stock_loop_seconds"]
                      + (1-run_share)*visual["trot"]["stock_loop_seconds"])
    return dict(walk=visual["walk"]["stock_loop_seconds"]/visual["walk"]["loop_seconds"],
                top_speed=stock_top_loop/visual["run"]["loop_seconds"],
                stock_run_share=run_share)


def prepare_gaits(project, donors, targets, motions, chicken, scenes, output, *, gaits=GAITS, definition=None):
    """Prepare a proposal in a new directory; a failure never replaces accepted files.

    A staged subset supports incremental fitting diagnostics. Export callers must
    request the default six and require accepted=True, then confirm any reduction.
    """
    from donor_gait_check import check_visual, stock_sole_vertices, write_strip_poses
    output = Path(output)
    require(not output.exists(), "Choose a new gait output directory.")
    motions = dict(motions, stand=hold_still_pose(motions["stand"]))
    transitions = None
    try:
        require(tuple(gaits) != GAITS or definition is not None,
                "Six-movement export needs the decoded definition for transitions and ground speed.")
        if definition is not None:
            from donor_movement_ranges import movement_ranges, MovementRangesError
            try:
                transitions = movement_ranges(definition)
            except MovementRangesError as error:
                raise GaitError(error.movement,str(error)) from error
        refs = references(donors, targets, motions["stand"], project["target_height"])
        refs["ground_speed"] = definition_speed(definition) if definition is not None else 10.
        for frames in refs["target"]:
            validate_knee_stance(frames, chicken, refs["epsilon"])
        left_out = {}
        for gait in gaits:
            motions[gait], left_out[gait] = shown_movement(motions[gait], refs)
            decode_motion(motions[gait],gait)
    except GaitError as error:
        output.mkdir(parents=True)
        report = dict(version=1, accepted=False, movements={}, attempts=[error.record],
                      affected_movements=list(gaits),transitions=transitions,
                      message="Correct the fitted controllers or choose another motion donor; no motion files were written.")
        (output/"gait-report.json").write_text(json.dumps(report, allow_nan=False), encoding="utf-8")
        return report
    for frames in refs["target"]+refs["donor"]:
        frames["chicken"] = chicken
    refs["stock_soles"] = [stock_sole_vertices(c, motions["stand"]) for c in donors]
    failures, generated, reports = [], {}, {}
    hip_height = abs(project["rig"]["bones"][0]["rest"][11])
    for gait in gaits:
        fitted = fit_movement(motions[gait], refs, gait, chicken, hip_height, failures,
                              lambda document, scale, stride_share: check_visual(
                                  project, document, motions[gait], refs, scenes, scale, 0., gait,
                                  stride_share))
        if fitted is None:
            break
        generated[gait], reports[gait] = fitted
    accepted = None
    if len(generated) == len(gaits):
        changed = any(differs_from_the_mw3_movement(row) for row in reports.values())
        accepted = dict(version=1, accepted=True, s0=refs["s0"], confirmation_required=changed,
                        movements=reports, attempts=failures, complete=tuple(gaits) == GAITS,
                        transitions=transitions, left_out=left_out)
        if accepted["complete"]:
            accepted["step_rate"] = step_rate(reports, transitions)
    output.mkdir(parents=True)
    if accepted is None:
        accepted = dict(version=1, accepted=False, s0=refs["s0"], movements={}, attempts=failures,
                        message="Refit standing pivots/grounding, choose another motion donor, or supply qualified own gaits.")
    if accepted["accepted"]:
        for gait, document in generated.items():
            (output/f"{project['model']}_{gait}.json").write_text(json.dumps(document, allow_nan=False), encoding="utf-8")
            write_strip_poses(output, project, generated[gait], refs, scenes, 0., gait)
    (output/"gait-report.json").write_text(json.dumps(accepted, allow_nan=False), encoding="utf-8")
    return accepted
