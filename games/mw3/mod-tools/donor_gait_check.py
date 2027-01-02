"""Measure the fixed-length visual pose, ground contact and native-speed slip.

This is the offline counterpart of donor_retarget.hpp's unhinged fitted rig.
The shared authored parity fixture tests both implementations. Render inputs are
saved here, from these same measured poses, rather than from a preview script.
"""

from __future__ import annotations

import math
from pathlib import Path

import numpy as np

from donor_gaits import (AXIS, F, MAX_START_SHIFT, MOVING, controller_frames, decode_motion,
                         foot_path_errors, initialize, leg_geometry, native_validation_times,
                         pose, quat_matrix, require, sample, solve_leg)


def rotation(matrix):
    result = matrix.copy()
    result[:3, 3] = 0
    result[:3, :3] /= np.linalg.norm(result[:3, :3], axis=0)
    return result


def swing(first, second):
    first, second = first/np.linalg.norm(first), second/np.linalg.norm(second)
    cosine = max(-1., min(1., float(first@second)))
    axis = np.cross(first, second)
    result = np.eye(4)
    if cosine < -.999999:
        axis = np.cross(first, [1, 0, 0] if abs(first[0]) < .8 else [0, 1, 0])
        axis /= np.linalg.norm(axis)
        result[:3, :3] = 2*np.outer(axis, axis)-np.eye(3)
    else:
        x, y, z = axis
        cross = np.array([[0, -z, y], [z, 0, -x], [-y, x, 0]])
        result[:3, :3] += cross+cross@cross/(1+cosine)
    return result


def retarget(rig, current, drop=None):
    """Return world matrices, locomotion blend and every reach clamp."""
    require(not any(rig.get(flag, False) for flag in ("hinge_axes", "source_joint_pose")),
            "This fitted gait check needs an explicit profile for the selected rig policy.")
    bones = rig["bones"]
    rest = {b["name"]: np.asarray(b["rest"], float).reshape(4, 4) for b in bones}
    reference = {r["name"]: np.asarray(r["rest"], float).reshape(4, 4) for r in rig["references"]}
    h, h0 = current["hip"][:3, 3], reference["hip"][:3, 3]
    change = 0.
    for name in ("lfoot", "rfoot", "lthigh", "rthigh"):
        if name in current:
            change = max(change, float(np.linalg.norm(current[name][:3, 3]-h-reference[name][:3, 3]+h0)),
                         float(np.max(np.abs(current[name][:3, :3]-reference[name][:3, :3]))))
    blend = max(0., min(1., (change-.005)/.075))
    blend = blend*blend*(3-2*blend)
    travel = (h-h0).copy()
    travel[2] = 0
    current = {name: matrix.copy() for name, matrix in current.items()}
    for matrix in current.values():
        matrix[:3, 3] -= travel
    root_delta = current["hip"][:3, 3]-reference["hip"][:3, 3]
    root_delta[2] -= blend*(rig["hip_drop"] if drop is None else drop)
    def rotated(bone, control, origin):
        result = rotation(current[control]) @ np.linalg.inv(rotation(reference[control])) @ rest[bone]
        result[:3, 3] = origin
        return result
    def point(matrix, position):
        return (matrix @ np.append(position, 1))[:3]
    want = {"Pelvis": rotated("Pelvis", "hip", rest["Pelvis"][:3, 3]+root_delta)}
    body = want["Pelvis"] @ np.linalg.inv(rest["Pelvis"])
    want["Torso_Twist"] = rotated("Torso_Twist", "torso", point(body, rest["Torso_Twist"][:3, 3]))
    torso = want["Torso_Twist"] @ np.linalg.inv(rest["Torso_Twist"])
    for side, prefix in (("Left", "l"), ("Right", "r")):
        upper, lower = "Upperarm_"+side, "Forearm_"+side
        want[upper] = rotated(upper, prefix+"arm", point(torso, rest[upper][:3, 3]))
        arm = want[upper] @ np.linalg.inv(rest[upper])
        want[lower] = (rotated(lower, prefix+"hand", point(arm, rest[lower][:3, 3]))
                       if prefix+"hand" in current else arm @ rest[lower])
    if "Torso_Head" in rest and "head" in current:
        want["Torso_Head"] = rotated("Torso_Head", "head", point(torso, rest["Torso_Head"][:3, 3]))
    clamps = 0
    for index, side in enumerate(("Left", "Right")):
        prefix = "l" if index == 0 else "r"
        thigh, calf, foot = (part+"_"+side for part in ("Thigh", "Calf", "Foot0"))
        h0, k0, a0 = (rest[name][:3, 3] for name in (thigh, calf, foot))
        reference_foot = reference[prefix+"foot"][:3, 3].copy()
        reference_foot[0] += (rig["walk_x"][index]-reference_foot[0])*blend
        if rig["ground_reference"]:
            reference_foot[2] += (rig["walk_z"][index]-reference_foot[2])*blend
        goal = a0+current[prefix+"foot"][:3, 3]-reference_foot
        ankle = point(np.linalg.inv(body), goal)
        upper, lower = np.linalg.norm(k0-h0), np.linalg.norm(a0-k0)
        ky = k0[1]
        r1 = math.sqrt(max(1e-10, upper*upper-(ky-h0[1])**2))
        dy = ankle[1]-ky
        if abs(dy) >= lower:
            dy = math.copysign(lower*.999, dy)
            ankle[1] = ky+dy
            clamps += 1
        r2 = math.sqrt(max(1e-10, lower*lower-dy*dy))
        dx, dz = ankle[0]-h0[0], ankle[2]-h0[2]
        distance = math.hypot(dx, dz)
        if distance < 1e-8:
            dx, dz, distance = 1e-8, 0., 1e-8
        target = max(abs(r1-r2)+1e-6, min(r1+r2-1e-6, distance))
        if target != distance:
            dx, dz = dx*target/distance, dz*target/distance
            distance = target
            ankle[0], ankle[2] = h0[0]+dx, h0[2]+dz
            clamps += 1
        goal = point(body, ankle)
        ux, uz = dx/distance, dz/distance
        along = (r1*r1-r2*r2+distance*distance)/(2*distance)
        height = math.sqrt(max(0., r1*r1-along*along))
        old = a0-h0
        sign = 1 if (k0[0]-h0[0])*(-old[2])+(k0[2]-h0[2])*old[0] >= 0 else -1
        knee = np.array([h0[0]+ux*along-sign*uz*height, ky,
                         h0[2]+uz*along+sign*ux*height])
        kw = point(body, knee)
        old_upper, new_upper = (k0-h0).copy(), (knee-h0).copy()
        old_upper[1] = new_upper[1] = 0
        want[thigh] = rotation(body) @ swing(old_upper, new_upper) @ rest[thigh]
        want[thigh][:3, 3] = point(body, h0)
        want[calf] = swing(a0-k0, goal-kw) @ rest[calf]
        want[calf][:3, 3] = kw
        if "Knee_"+side in rest:
            want["Knee_"+side] = want[calf] @ np.linalg.inv(rest[calf]) @ rest["Knee_"+side]
        want[foot] = rotated(foot, prefix+"foot", goal)
        foot_delta = want[foot] @ np.linalg.inv(rest[foot])
        for bone in bones:
            if bone["control"].startswith(prefix+"toe") and bone["control"] in current:
                want[bone["name"]] = rotated(bone["name"], bone["control"], point(foot_delta, rest[bone["name"]][:3, 3]))
    world = []
    for bone in bones:
        name, parent = bone["name"], bone["parent"]
        matrix = want.get(name)
        if matrix is None:
            matrix = (world[parent] @ np.linalg.inv(rest[bones[parent]["name"]]) @ rest[name]
                      if parent >= 0 else rest[name].copy())
        world.append(matrix)
    for matrix in world:
        matrix[:3, 3] += travel
    return np.asarray(world), blend, clamps


def control_pose(frames, tracks, time, duration, gait='visual-input'):
    local = {name: matrix.copy() for name, matrix in frames["local"].items()}
    for name, track in tracks.items():
        if 'toe' in name and name not in local:
            continue
        position, q = sample(track, time, duration)
        matrix = pose(position, q, zero_travel=name == "hip")
        if name not in ("hip", "lfoot", "rfoot"):
            matrix[:3, 3] = local[name][:3, 3]
        local[name] = matrix
    if "chicken" in frames:
        if "legs" not in frames:
            frames["legs"] = {s: leg_geometry(frames, s) for s in "lr"}
        geometry = frames["legs"]
        for side in "lr":
            result = solve_leg(geometry[side], local[side+"foot"][:3, 3], frames["chicken"],
                               gait, side, float(time)*30)
            pitch, roll = result["thigh"], result["roll"]
            thigh_rotation = (quat_matrix([math.cos(roll/2), 0, 0, math.sin(roll/2)]) @
                              quat_matrix([math.cos(pitch/2), math.sin(pitch/2), 0, 0]))
            knee = result["knee"]
            calf_rotation = quat_matrix([math.cos(knee/2), math.sin(knee/2), 0, 0])
            for name, matrix in ((side+"thigh", thigh_rotation), (side+"calf", calf_rotation)):
                matrix[:3, 3] = local[name][:3, 3]
                local[name] = matrix
    world = {}
    def visit(name):
        if name not in world:
            parent = frames["parents"][name]
            world[name] = (visit(parent) if parent else np.eye(4)) @ local[name]
        return world[name]
    for name in local:
        visit(name)
    return {name: AXIS @ matrix @ AXIS.T for name, matrix in world.items()}


def scene_vertices(scene):
    vertices = {}
    for obj in scene["objects"]:
        for corner in obj["vertices"]:
            owner = corner["weights"][0][0]
            require(len(corner["weights"]) == 1 and corner["weights"][0][1] == 1,
                    "Gait check requires rigid ownership.")
            vertices.setdefault(owner, []).append(corner["position"]+[1])
    return {name: np.asarray(points) for name, points in vertices.items()}


def stock_sole_vertices(controller, standing):
    frames = controller_frames(controller, standing)
    vertices = {}
    for node in controller["nodes"]:
        name, model = node["name"].lower(), node.get("model_index")
        ancestor = name
        while ancestor and ancestor not in ("lfoot", "rfoot"):
            ancestor = frames["parents"][ancestor]
        if ancestor and model is not None and model >= 0:
            points = controller["models"][model]["vertices"]
            if points:
                vertices[name] = (ancestor[0], np.array([[p[a] for a in "xyz"]+[1] for p in points]))
    require({side for side, _ in vertices.values()} == {'l','r'},
            "Stock foot geometry is missing; its ground penetration cannot be measured.")
    return vertices


def integrate_velocity(velocities, start, end, duration):
    """Exact integral of the native 60-key linear velocity track in phase time.

    Actual velocity is rate*v and dt=dphase/rate, so the rate cancels here.
    This includes the velocity closing key, not the serialized hip discontinuity.
    """
    total = 0.
    n = len(velocities)
    cuts = [start]+[float(duration)*i/n for i in range(1, n) if start < float(duration)*i/n < end]+[end]
    def value(time):
        first, second, fraction = __import__("donor_gaits").phase(time, duration, n)
        return float((velocities[second, 2]-velocities[first, 2])*fraction+velocities[first, 2])
    for first, last in zip(cuts, cuts[1:]):
        total += .5*(value(first)+value(last))*(last-first)
    return total


# How deep a sole may be in the ground, as a share of the mech's height: six millimetres
# for a mech of this size. MW3's own Bushwacker stands that much too deep.
CONTACT_TOLERANCE = 0.0007
# How far a standing sole may be above the ground. The two feet of a real mech are not exactly
# equal: the MW5 Bushwacker's differ by 1.6 millimetres, which is just inside this share.
HOVER_TOLERANCE = 0.0002
# In a trot or run MW3's mechs leave the ground for a moment. A foot of another shape leaves
# it slightly sooner or later: by up to this share of the loop, and two centimetres in height.
LIFT_OFF_WINDOW = 0.025
LIFT_OFF_TOLERANCE = 0.0025

# The game moves a foot evenly from one animation key to the next. Hips that turn less than the
# MW3 mech's take another path between the same two keys, so a planted foot is a hair ahead of or
# behind MW3's in some slices of a few milliseconds and makes it up in others. Such a movement may
# slide this much further in one slice, as a share of the mech's height...
LESS_HIP_TURN_SLICE_SLIDE = 0.00005
# ...but over the whole loop each foot may hardly slide further than the MW3 mech's.
LESS_HIP_TURN_LOOP_SLIDE = 1.001


def loop_slides(rows):
    """Each planted foot's slide over the whole loop beside the MW3 mech's at the same size."""
    totals = {}
    for row in rows:
        total = totals.setdefault((row["side"], row["direction"]), dict(
            side=row["side"], direction=row["direction"], slide=0., mw3_slide=0., worst_slice_excess=0.))
        total["slide"] += row["slip"]
        total["mw3_slide"] += row["mw3_at_this_size"]
        total["worst_slice_excess"] = max(total["worst_slice_excess"], row["slip"]-row["allowed_without_hips"])
    for total in totals.values():
        total["allowed"] = total["mw3_slide"]*LESS_HIP_TURN_LOOP_SLIDE
    return list(totals.values())


def nearby_lift(places, lowest_soles, index):
    """How far the MW3 mech's feet are off the ground around this place in the loop, or 0."""
    distance = np.abs(places-places[index])
    nearby = np.minimum(distance, 1-distance) <= LIFT_OFF_WINDOW
    return max(0., float(lowest_soles[nearby].max()))


def start_shift_allowance(shift, key_count, first_place, last_place):
    """How much of keep_loop_start()'s move of one left-foot key shows between two places.

    The moved key is where the game starts the loop, at place 0. The foot moves evenly from key
    to key, so the move fades out over one key on each side, and one of the game's 60 more.
    """
    reach = 1/key_count+1/60
    near_start = first_place <= reach or last_place >= 1-reach
    return shift*key_count*(last_place-first_place) if near_start else 0.


def check_visual(project, document, donor_document, refs, scenes, scale, drop, gait, stride_share=1., hip_turn=1.):
    """Judge one fitted movement on both models. `scale` is the size of the stride; a stride
    shortened by `stride_share` leaves the sideways movement at the mech's full size.
    `hip_turn` is the share of the MW3 hips' twist and side tilt that the movement keeps."""
    speed = (13. if gait == 'limp' else refs.get('ground_speed', 10.)) if gait in MOVING else 0.
    target = initialize(document, gait, speed=speed)
    stock = initialize(donor_document, gait, speed=speed)
    velocity_peak = 0.
    if gait in MOVING:
        velocity_peak = float(np.max(np.abs(target['velocities'][:,2])))*target['mult']
        stock_peak = float(np.max(np.abs(stock['velocities'][:,2])))*stock['mult']
        require(max(velocity_peak,stock_peak) <= 1000.,
                "Native ground velocity reaches its 1000-unit cutoff; this slip integral cannot admit it.", gait)
    duration = target["duration"]
    # Include each key of the actual native 60-frame playback and midpoints.
    times = native_validation_times(target,refs['target_legs'])
    places = np.asarray(times, float)/float(duration)
    tracks, _ = decode_motion(document, gait)
    donor_tracks, _ = decode_motion(donor_document, gait)
    key_count, start_shift = len(tracks["hip"][0]), 0.
    if gait in MOVING:
        start = int(np.argmin(donor_tracks["lfoot"][0][:, 2]))
        errors = foot_path_errors(tracks, donor_tracks, refs, scale/stride_share, stride_share)
        start_shift = min(MAX_START_SHIFT, abs(float(errors["l"][start, 2])))
    failures, lod_reports = [], []
    close_up_low = lowest_soles = None
    for lod, scene in enumerate(scenes):
        rig = project["rig"]
        names = [b["name"] for b in rig["bones"]]
        index = {name: i for i, name in enumerate(names)}
        rest = np.array([np.array(b["rest"]).reshape(4, 4) for b in rig["bones"]])
        inverses = np.linalg.inv(rest)
        vertices = scene_vertices(scene)
        soles = {s: [name for name in vertices if name in ("Foot0_"+s, "Toe_"+s)] for s in ("Left", "Right")}
        require(all(soles.values()), "Both fitted feet need sole geometry.")
        standing_low = [min(float(vertices[name][:, 2].min()) for name in soles[s]) for s in ("Left", "Right")]
        contact = CONTACT_TOLERANCE*project["target_height"]
        hover = HOVER_TOLERANCE*project["target_height"]
        require(min(standing_low) >= -contact and max(standing_low) <= hover, "Standing sole is not on the ground.",
                gait, lod=lod, soles=standing_low)
        full_height = max(points[:, 2].max() for points in vertices.values())-min(points[:, 2].min() for points in vertices.values())
        # The converter judges the height by this same limit.
        height_tolerance = project["lods"][lod]["height_tolerance"]*project["target_height"]
        require(abs(full_height-project["target_height"]) <= height_tolerance, "Standing height changed.", gait, lod=lod)
        poses, deltas, clamp_frames, gaps, length_change, bends, low, ankle = [], [], [], {}, 0., [], [], []
        for i, time in enumerate(times):
            frame_number = 60*time/float(duration)
            current = control_pose(refs["target"][lod], target["tracks"], time, duration,gait)
            world, blend, clamps = retarget(rig, current, drop)
            delta = world @ inverses
            poses.append(world)
            deltas.append(delta)
            if clamps:
                clamp_frames.append(dict(frame=frame_number, phase=time/float(duration), clamps=clamps))
            for joint, first, last in (("hip", "Pelvis", "Thigh"), ("knee", "Thigh", "Calf"),
                                       ("ankle", "Calf", "Foot0"), ("shoulder", "Torso_Twist", "Upperarm"),
                                       ("elbow", "Upperarm", "Forearm")):
                for side in ("Left", "Right"):
                    a = first if first in index else first+"_"+side
                    b = last+"_"+side
                    pivot = np.append(rest[index[b]][:3, 3], 1)
                    gap = float(np.linalg.norm((delta[index[a]]@pivot-delta[index[b]]@pivot)[:3]))
                    gaps[joint+"_"+side] = max(gaps.get(joint+"_"+side, 0), gap)
            frame_low, frame_ankle = [], []
            for side in ("Left", "Right"):
                h, k, a = (index[part+"_"+side] for part in ("Thigh", "Calf", "Foot0"))
                for first, second in ((h, k), (k, a), (index["Upperarm_"+side], index["Forearm_"+side])):
                    length = np.linalg.norm(world[second, :3, 3]-world[first, :3, 3])
                    original = np.linalg.norm(rest[second, :3, 3]-rest[first, :3, 3])
                    length_change = max(length_change, abs(float(length/original)-1))
                body = world[index["Pelvis"]] @ inverses[index["Pelvis"]]
                local_knee = (np.linalg.inv(body) @ np.append(world[k, :3, 3], 1))[:3]
                local_ankle = (np.linalg.inv(body) @ np.append(world[a, :3, 3], 1))[:3]
                old_chain = rest[a, :3, 3]-rest[h, :3, 3]
                old_upper = rest[k, :3, 3]-rest[h, :3, 3]
                chain, upper = local_ankle-rest[h, :3, 3], local_knee-rest[h, :3, 3]
                original_sign = old_upper[0]*(-old_chain[2])+old_upper[2]*old_chain[0]
                new_sign = upper[0]*(-chain[2])+upper[2]*chain[0]
                if original_sign*new_sign < -refs["epsilon"]**2:
                    bends.append(dict(frame=frame_number, side=side, signed_bend=float(new_sign)))
                frame_low.append(min(float((vertices[name]@delta[index[name]].T)[:, 2].min()) for name in soles[side]))
                # Donor X is native -Z, donor Y is sideways.
                frame_ankle.append([float(-world[a, 0, 3]), float(world[a, 1, 3])])
            low.append(frame_low)
            ankle.append(frame_ankle)
        low, ankle = np.asarray(low), np.asarray(ankle)
        if clamp_frames:
            failures.append(dict(lod=lod, check="reach_clamps", frames=clamp_frames))
        if max(gaps.values()) > refs["epsilon"] or length_change > 1e-5:
            failures.append(dict(lod=lod, check="joints_or_lengths", gaps=gaps, length_change=length_change))
        if bends:
            failures.append(dict(lod=lod, check="knee_direction", frames=bends))
        # Stock sole penetration is a measured baseline, not an invented plane.
        # Its geometry is provided separately so fitted drawables cannot hide it.
        require('stock_soles' in refs, "Stock sole measurements are missing.")
        # Both models follow the same movement, so both are compared with MW3's close-up
        # model. MW3's simpler far-away feet don't reach as deep.
        stock_soles = refs['stock_soles'][0]
        stock_low = []
        for time in times:
            current = control_pose(refs["donor"][0], stock["tracks"], time, duration,gait)
            minima = []
            for side in "lr":
                points = [float((vertices_ @ (AXIS.T@current[name]@AXIS).T)[:, 1].min())
                          for name, (owner, vertices_) in stock_soles.items() if owner == side]
                require(bool(points), "Stock sole measurements are missing.")
                minima.append(min(points))
            stock_low.append(minima)
        stock_low = np.asarray(stock_low)
        stock_support = stock_low.min(axis=1)
        if close_up_low is None:
            close_up_low = lowest_soles = low
        lowest_soles = np.minimum(lowest_soles, low)
        for i in range(len(times)):
            frame_number = 60*times[i]/float(duration)
            for side in range(2):
                # A sole that already stands a little deep isn't the movement's fault. Only the
                # deeper of the two counts, or one fault would excuse the other.
                deepest_allowed = min(0., stock_low[i, side], standing_low[side])-contact
                if low[i, side] < deepest_allowed:
                    failures.append(dict(lod=lod, check="sole_penetration", frame=frame_number,
                                         side=side, measured=float(low[i, side]), stock=float(stock_low[i, side])))
                # The far-away model must not sink when the game changes to it.
                if low[i, side] < min(0., close_up_low[i, side])-contact:
                    failures.append(dict(lod=lod, check="deeper_than_close_up", frame=frame_number, side=side,
                                         measured=float(low[i, side]), close_up=float(close_up_low[i, side])))
            if gait in MOVING:
                highest_allowed = (nearby_lift(places, stock_support, i)
                                   + LIFT_OFF_TOLERANCE*project["target_height"])
            else:
                # Standing and stepping on the spot keep a foot down all the time.
                highest_allowed = max(0., stock_support[i])+contact
            if min(low[i]) > highest_allowed:
                failures.append(dict(lod=lod, check="ground_support", frame=frame_number, error=float(min(low[i]))))
        slip, slip_failures = [], []
        # A step on the spot has no ground speed, but its planted foot mustn't slide either.
        if gait != "stand":
            previous_wd = None
            for i, time in enumerate(times):
                current_d = control_pose(refs["donor"][lod], stock["tracks"], time, duration,gait)
                wd = np.array([[-current_d[s+"foot"][0, 3], current_d[s+"foot"][1, 3]] for s in "lr"])
                if i:
                    travel_t = travel_d = 0.
                    if gait in MOVING:
                        travel_t = integrate_velocity(target["velocities"], times[i-1], time, duration)
                        travel_d = integrate_velocity(stock["velocities"], times[i-1], time, duration)
                    for side, prefix in enumerate("lr"):
                        # Native contact is ankle height relative to its standing reference.
                        def planted(at):
                            frame = control_pose(refs["donor"][lod], stock["tracks"], at, duration,gait)
                            return abs(frame[prefix+"foot"][2, 3]-refs["donor"][lod]["world"][prefix+"foot"][1, 3]) <= .2
                        if planted(times[i-1]) and planted(time):
                            ankle_change = ankle[i, side]-ankle[i-1, side]
                            stock_change = wd[side]-previous_wd[side]
                            for direction, hip_t, hip_d, column, size in (
                                    ("along", travel_t, travel_d, 0, scale),
                                    ("sideways", 0., 0., 1, scale/stride_share)):
                                fitted_slip = abs(hip_t+ankle_change[column])
                                stock_slip = abs(hip_d+stock_change[column])
                                allowed = size*stock_slip+refs["epsilon"]
                                if prefix == "l" and direction == "along":
                                    allowed += start_shift_allowance(start_shift, key_count,
                                                                     places[i-1], places[i])
                                allowed_without_hips = allowed
                                if hip_turn < 1:
                                    allowed += LESS_HIP_TURN_SLICE_SLIDE*project["target_height"]
                                row = dict(frame=60*time/float(duration), side=prefix, direction=direction,
                                           slip=float(fitted_slip), stock=float(stock_slip), allowed=float(allowed),
                                           allowed_without_hips=float(allowed_without_hips),
                                           mw3_at_this_size=float(size*stock_slip),
                                           hip_travel=float(hip_t), ankle_change=float(ankle_change[column]),
                                           elapsed_seconds=(time-times[i-1])/target["mult"])
                                slip.append(row)
                                if fitted_slip > allowed:
                                    slip_failures.append(row)
                previous_wd = wd
            if slip_failures:
                failures.append(dict(lod=lod, check="stance_slip", frames=slip_failures))
        slides = loop_slides(slip) if hip_turn < 1 else []
        too_far = [row for row in slides if row["slide"] > row["allowed"]]
        if too_far:
            failures.append(dict(lod=lod, check="loop_slide", frames=too_far))
        lod_reports.append(dict(lod=lod, reach_clamps=sum(row["clamps"] for row in clamp_frames),
                                clamp_frames=clamp_frames, gaps=gaps, length_change=length_change,
                                minimum_sole=low.min(axis=0).tolist(), maximum_support=float(np.min(low, axis=1).max()),
                                standing_height=float(full_height), knee_errors=bends, stance_slip=slip,
                                slice_slide_allowance=(LESS_HIP_TURN_SLICE_SLIDE*project["target_height"]
                                                       if hip_turn < 1 else 0.),
                                loop_slides=slides))
    return dict(accepted=not failures, hip_drop=drop, scale=scale, cadence_factor=target['mult']/stock['mult'],
                ground_speed=speed, maximum_ground_velocity=velocity_peak,
                loop_seconds=float(duration)/target['mult'],
                stock_loop_seconds=float(stock['duration'])/stock['mult'],
                stock_mult=stock['mult'], mult=target["mult"], lods=lod_reports, failures=failures,
                soles=dict(first=target["first"], places=places, stock=stock_low, fitted=lowest_soles))


def write_strip_poses(output, project, document, refs, scenes, drop, gait):
    native = initialize(document, gait)
    rig = project["rig"]
    vertices, owners = [], []
    names = [b["name"] for b in rig["bones"]]
    for obj in scenes[0]["objects"]:
        for corner in obj["vertices"]:
            vertices.append(corner["position"]+[1])
            owners.append(names.index(corner["weights"][0][0]))
    vertices, owners = np.asarray(vertices), np.asarray(owners)
    inverse_rest = np.linalg.inv(np.array([np.array(b["rest"]).reshape(4, 4) for b in rig["bones"]]))
    frames = []
    for i in range(8):
        time = float(native["duration"])*i/8
        current = control_pose(refs["target"][0], native["tracks"], time, native["duration"],gait)
        world, _, clamps = retarget(rig, current, drop)
        require(clamps == 0, "Strip pose clamps; regenerate the gait proposal.", gait, frame=i)
        delta = world @ inverse_rest
        posed = np.einsum("nij,nj->ni", delta[owners], vertices)[:, :3]
        frames.append(posed)
    np.savez_compressed(Path(output)/f"{project['model']}_{gait}-strip.npz", v=np.asarray(frames, F),
                        owner=owners[::3], names=np.asarray(names), height=project["target_height"])
