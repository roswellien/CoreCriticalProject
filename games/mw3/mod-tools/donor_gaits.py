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
from pathlib import Path

import numpy as np

F = np.float32
GAITS = ("stand", "step", "walk", "trot", "run", "limp")
MOVING = GAITS[2:]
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


def transfer(document, refs, scale, gait):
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
        for q in quaternions:
            rotation = np.eye(4)
            rotation[:3, :3] = change @ (quat_matrix(q)[:3, :3] @ rd0.T) @ change.T @ rt0
            result = matrix_quat(rotation)
            if rotations and np.dot(rotations[-1], result) < 0:
                result = -result
            rotations.append(result)
        output[name] = (np.repeat(target["local"][name][None, :3, 3], len(positions), axis=0).astype(F),
                        np.asarray(rotations, F))
    output["hip"][0][:] = ht0[:3, 3]+scale*(source["hip"][0]-hd0[:3, 3])
    output["hip"][0][:, 2] = scale*(source["hip"][0][:, 2]-hd0[2, 3])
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
            wt[:3] += scale*(wd[:3]-gd0[:3])
            output[name][0][i] = (np.linalg.inv(pt) @ wt)[:3]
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


def validate(document, donor_document, refs, scale, gait, chicken):
    tracks, duration = decode_motion(document, gait)
    donor_tracks, _ = decode_motion(donor_document, gait)
    stride = abs(float(F(tracks["hip"][0][-1, 2]-tracks["hip"][0][0, 2])))
    donor_stride = abs(float(F(donor_tracks["hip"][0][-1, 2]-donor_tracks["hip"][0][0, 2])))
    require(gait not in MOVING or stride >= 1., "Serialized stride is below 1.", gait, stride=stride)
    require(abs(stride-scale*donor_stride) <= 1e-5*max(1., scale*donor_stride),
            "Stride does not match the common trajectory scale.", gait, stride=stride)
    native = initialize(document, gait)
    require(math.isfinite(native["best"]) and (gait == "stand" or native["best"] < .2),
            "Native footfall crossing is missing.", gait, best=native["best"])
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
            error = abs(clearance_t-scale*clearance_d)
            require(error <= refs["epsilon"], "Transformed ankle height differs.", gait,
                    side=side, frame=time*30, error=float(error))
            require(clearance_d >= -.2 and clearance_t >= -scale*.2-refs["epsilon"],
                    "Foot has negative swing clearance.", gait, side=side, frame=time*30,
                    clearance=float(clearance_t))
            boundary = min(abs(abs(clearance_d)-.2)*scale, abs(abs(clearance_t)-scale*.2))
            donor_contact, target_contact = abs(clearance_d) <= .2, abs(clearance_t) <= scale*.2
            require(boundary <= refs["epsilon"] or donor_contact == target_contact,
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
    return dict(stride=stride, scale=scale, footfall_best=native["best"], events=native["events"],
                mult=native["mult"], native_reach_clamps=0, samples=len(samples),
                max_reconstruction_error=max(errors), contacts=contacts)


def prepare_gaits(project, donors, targets, motions, chicken, scenes, output, *, gaits=GAITS, definition=None):
    """Prepare a proposal in a new directory; a failure never replaces accepted files.

    A staged subset supports incremental fitting diagnostics. Export callers must
    request the default six and require accepted=True, then confirm any reduction.
    """
    from donor_gait_check import (check_visual, reach_inputs, stock_sole_vertices,
                                 visual_reaches, write_strip_poses)
    output = Path(output)
    require(not output.exists(), "Choose a new gait output directory.")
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
        for gait in gaits:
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
    failures, accepted = [], None
    for reduction in range(11):
        scale = refs["s0"]*(1-.05*reduction)
        generated, reports = {}, {}
        try:
            for gait in gaits:
                document = transfer(motions[gait], refs, scale, gait)
                reports[gait] = validate(document, motions[gait], refs, scale, gait, chicken)
                generated[gait] = document
            # Drop is a visual walking pelvis correction, never a stretched leg.
            # Find the smallest constant value to numerical tolerance before
            # considering the next bounded trajectory reduction.
            hip_height = abs(project["rig"]["bones"][0]["rest"][11])
            maximum = .1*hip_height
            def visual(drop):
                return {g: check_visual(project, generated[g], motions[g], refs, scenes,
                                        scale, drop, g) for g in gaits}
            drop = 0.
            inputs = [current for g in gaits for current in reach_inputs(generated[g], refs, g)]
            if not visual_reaches(project['rig'], inputs, 0.):
                if visual_reaches(project['rig'], inputs, maximum):
                    low, high = 0., maximum
                    for _ in range(18):
                        middle = (low+high)/2
                        if visual_reaches(project['rig'], inputs, middle):
                            high = middle
                        else:
                            low = middle
                    drop = high
                else:
                    upper_reports = visual(maximum)
                    failed = next((g, row) for g, row in upper_reports.items() if not row["accepted"])
                    raise GaitError(failed[0], "Visual gait check failed.", failures=failed[1]["failures"])
            visual_reports = visual(drop)
            if any(not row['accepted'] for row in visual_reports.values()):
                failed = next((g, row) for g, row in visual_reports.items() if not row['accepted'])
                raise GaitError(failed[0], "Visual gait check failed.", failures=failed[1]['failures'])
            for gait in gaits:
                reports[gait]["visual"] = visual_reports[gait]
                reports[gait]["hip_drop"] = drop
                reports[gait]["reduction"] = .05*reduction
            accepted = dict(version=1, accepted=True, s0=refs["s0"], scale=scale, hip_drop=drop,
                            reduction=.05*reduction, confirmation_required=bool(reduction or drop),
                            movements=reports, attempts=failures, complete=tuple(gaits) == GAITS)
            accepted["transitions"] = transitions
            accepted['toe_lods'] = refs['toe_lods']
            accepted['toe_omissions'] = {name:[lod for lod in (0,1) if lod not in refs['toe_lods'][name]]
                                       for document in motions.values() for name in (part['name'].lower() for part in document['parts'])
                                       if 'toe' in name and refs['toe_lods'][name] != [0,1]}
            break
        except GaitError as error:
            failures.append(dict(scale=scale, reduction=.05*reduction, **error.record))
    output.mkdir(parents=True)
    if accepted is None:
        accepted = dict(version=1, accepted=False, s0=refs["s0"], movements={}, attempts=failures,
                        message="Refit standing pivots/grounding, choose another motion donor, or supply qualified own gaits.")
    if accepted.get("clips_accepted", accepted["accepted"]):
        for gait, document in generated.items():
            (output/f"{project['model']}_{gait}.json").write_text(json.dumps(document, allow_nan=False), encoding="utf-8")
            write_strip_poses(output, project, generated[gait], refs, scenes, accepted["hip_drop"], gait)
    (output/"gait-report.json").write_text(json.dumps(accepted, allow_nan=False), encoding="utf-8")
    return accepted
