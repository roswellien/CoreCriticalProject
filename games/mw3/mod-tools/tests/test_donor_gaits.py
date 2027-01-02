"""Authored numerical contracts, shared with the actual native solver test."""
import copy
import json
import math
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT/'tools/packs'))
import donor_gaits as g
from donor_gait_check import (check_visual, integrate_velocity, nearby_lift, retarget,
                              stock_sole_vertices)

FIXTURE = ROOT/'tests/fixtures/donor-gaits/parity-v1.json'


def authored_frames(factor=1.):
    parents = dict(hip=None, torso='hip', lthigh='hip', rthigh='hip', lcalf='lthigh',
                   rcalf='rthigh', lfoot='hip', rfoot='hip')
    points = dict(hip=[0, 5, 0], torso=[0, 1, 0], lthigh=[-1, 0, 0], rthigh=[1, 0, 0],
                  lcalf=[0, -3, 2], rcalf=[0, -3, 2], lfoot=[-1, -5, 0], rfoot=[1, -5, 0])
    local, world = {}, {}
    for name, point in points.items():
        matrix = np.eye(4)
        matrix[:3, 3] = np.array(point)*factor
        local[name] = matrix
        parent = parents[name]
        world[name] = world[parent]@matrix if parent else matrix.copy()
    return dict(local=local, world=world, parents=parents)


def authored_references(factor):
    donor, target = authored_frames(), authored_frames(factor)
    return dict(donor=[donor, donor], target=[target, target],
                donor_legs=[{s:g.leg_geometry(donor,s) for s in 'lr'}]*2,
                target_legs=[{s:g.leg_geometry(target,s) for s in 'lr'}]*2,
                height=10, epsilon=1e-4)


def authored_controller(factor=1.):
    frames = authored_frames(factor)
    names = list(frames['local'])
    nodes = []
    for name, matrix in frames['local'].items():
        parent = frames['parents'][name]
        nodes.append(dict(name=name, parent_indices=[names.index(parent)] if parent else [],
                          child_indices=[i for i,n in enumerate(names) if frames['parents'][n] == name],
                          data={'Object3d':{'transform':{'Matrix':{f'r{col}{row}':float(matrix[row,col])
                                                                 for row in range(3) for col in range(4)}}}}))
    return dict(nodes=nodes, basis=dict(forward='-Z',up='+Y',units=1))


class DonorGaitTests(unittest.TestCase):
    def setUp(self):
        self.data = json.loads(FIXTURE.read_text())

    def test_refusing_reach_and_native_angles_from_hand_calculation(self):
        for row in self.data['legs']:
            with self.subTest(row['name']):
                geometry = {key: np.float32(row[key]) for key in ('a', 'b', 'hip_x')}
                geometry.update(t=np.array(row['t'], np.float32), reach=np.float32(row['a']+row['b']))
                if not row['admitted']:
                    with self.assertRaises(g.GaitError):
                        g.solve_leg(geometry, row['p'], row['chicken'])
                else:
                    actual = g.solve_leg(geometry, row['p'], row['chicken'])
                    for name in ('cosine', 'knee', 'thigh', 'roll'):
                        self.assertAlmostEqual(actual[name], row[name], delta=1e-6)

    def test_native_duration_footfall_order_rate_and_velocity(self):
        actual = g.initialize(self.data['motion'], 'walk')
        expected = self.data['native']
        for name in ('duration', 'stride', 'mult', 'best'):
            self.assertAlmostEqual(actual[name], expected[name], delta=1e-6)
        np.testing.assert_allclose(actual['events'], expected['events'], atol=1e-6)
        for side, foot in enumerate(('lfoot','rfoot')):
            sampled = g.sample(actual['tracks'][foot],actual['events'][0],actual['duration'],actual['mult'])[0]
            np.testing.assert_allclose(sampled,expected['event_feet'][side],atol=1e-6)
        np.testing.assert_allclose(actual['velocities'][:, 2], expected['velocity'], atol=1e-4)
        # N keys give N velocity intervals, although serialized stride is N-1.
        self.assertAlmostEqual(integrate_velocity(actual['velocities'], 0, float(actual['duration']), actual['duration']), -4, delta=1e-5)

    def test_wrapped_translation_uses_appended_first_key(self):
        tracks, duration = g.decode_motion(self.data['motion'], 'walk')
        row = self.data['wrapped']
        time = float(duration)*row['time_fraction']
        self.assertAlmostEqual(g.sample(tracks['hip'], time, duration)[0][2], row['hip_z'])
        self.assertAlmostEqual(g.sample(tracks['lfoot'], time, duration)[0][2], row['left_z'])

    def test_bad_timing_counts_and_quaternions_refuse(self):
        for field, value in (('loop_time', 0), ('loop_time', float('nan')), ('frame_count', 1)):
            document = copy.deepcopy(self.data['motion'])
            document[field] = value
            with self.assertRaises(g.GaitError):
                g.decode_motion(document, 'walk')
        document = copy.deepcopy(self.data['motion'])
        document['parts'][0]['frames'].pop()
        with self.assertRaises(g.GaitError):
            g.decode_motion(document, 'walk')

    def test_scalar_first_and_native_shortest_path(self):
        np.testing.assert_array_equal(g.quat_matrix([1, 0, 0, 0]), np.eye(4))
        np.testing.assert_allclose(g.slerp([1, 0, 0, 0], [-1, 0, 0, 0], .3), [1, 0, 0, 0], atol=1e-7)
        q = [math.cos(.4), math.sin(.4), 0, 0]
        np.testing.assert_allclose(g.matrix_quat(g.quat_matrix(q)), q, atol=1e-7)
        turn = self.data['rotation']
        np.testing.assert_allclose(g.slerp(turn['first'],turn['second'],turn['fraction']), turn['expected'], atol=1e-6)

    def test_visual_solver_hand_calculation_and_clamp_counterexample(self):
        visual = self.data['visual']
        bones, references, current = [], [], {}
        for row in visual['bones']:
            matrix = np.eye(4)
            matrix[:3, 3] = row['point']
            bones.append(dict(name=row['name'], control=row['control'], parent=row['parent'], rest=matrix.reshape(-1).tolist()))
            references.append(dict(name=row['control'], rest=matrix.reshape(-1).tolist()))
            current[row['control']] = matrix
        rig = dict(bones=bones, references=references, walk_x=[0, 0], walk_z=[1, 1], hip_drop=0, ground_reference=True)
        current['lfoot'][0, 3] += 1
        world, _, clamps = retarget(rig, current)
        self.assertEqual(clamps, 0)
        np.testing.assert_allclose(world[7, :3, 3], visual['left_knee'], atol=1e-7)
        for first, second in visual['segments']:
            expected = np.linalg.norm(np.array(visual['bones'][first]['point'])-visual['bones'][second]['point'])
            self.assertAlmostEqual(np.linalg.norm(world[first, :3, 3]-world[second, :3, 3]), expected)
        current['lfoot'][0, 3] = 20
        self.assertGreater(retarget(rig, current)[2], 0)

    def test_transfer_shorter_longer_and_unequal_height_anchors(self):
        for factor in (.7, 1.4):
            refs = authored_references(factor)
            document = g.transfer(self.data['motion'], refs, factor, 'walk')
            tracks, _ = g.decode_motion(document, 'walk')
            self.assertAlmostEqual(tracks['hip'][0][0, 1], 5*factor, delta=1e-6)
            self.assertAlmostEqual(tracks['lfoot'][0][0, 1], -5*factor, delta=1e-6)
            self.assertAlmostEqual(tracks['lfoot'][0][0, 2], -factor, delta=1e-6)
            self.assertAlmostEqual(document['loop_time'], 4/30, delta=1e-7)
            self.assertAlmostEqual(g.validate(document, self.data['motion'], refs, factor, 'walk', False)['stride'], 3*factor, delta=1e-6)

    def test_a_lower_body_and_shorter_stride_leave_the_lift_of_the_foot_alone(self):
        refs = authored_references(1.)
        document = g.transfer(self.data['motion'], refs, 1., 'walk', stride_share=.9, hip_drop=.2)
        donor, _ = g.decode_motion(self.data['motion'], 'walk')
        tracks, _ = g.decode_motion(document, 'walk')
        np.testing.assert_allclose(tracks['hip'][0][:, 1], donor['hip'][0][:, 1]-.2, atol=1e-6)
        np.testing.assert_allclose(tracks['hip'][0][:, 2], donor['hip'][0][:, 2]*.9, atol=1e-6)
        np.testing.assert_allclose(tracks['lfoot'][0][:, 1], donor['lfoot'][0][:, 1]+.2, atol=1e-6)
        np.testing.assert_allclose(tracks['lfoot'][0][:, 2], donor['lfoot'][0][:, 2]*.9, atol=1e-6)
        g.validate(document, self.data['motion'], refs, 1., 'walk', False, stride_share=.9, hip_drop=.2)
        with self.assertRaisesRegex(g.GaitError, "body isn't where"):
            g.validate(document, self.data['motion'], refs, 1., 'walk', False, stride_share=.9)

    def test_the_loop_keeps_the_mw3_start_by_moving_the_foot_a_hair_or_refuses(self):
        donor_foot = np.zeros((4, 3), np.float32)
        donor_foot[:, 2] = [0, -1, -.99, 0]
        for shift, accepted in ((.004, True), (.006, False)):
            foot = donor_foot.copy()
            foot[2, 2] = -1-shift
            if accepted:
                g.keep_loop_start(donor_foot, foot, 'limp')
                self.assertEqual(int(np.argmin(foot[:, 2])), 1)
                self.assertAlmostEqual(float(foot[1, 2]), -1-shift, delta=2e-4)
            else:
                with self.assertRaisesRegex(g.GaitError, 'another moment'):
                    g.keep_loop_start(donor_foot, foot, 'limp')
        # The game takes the first of two equal keys, so an equal key before the right one counts.
        tied = donor_foot.copy()
        tied[0, 2] = -1
        g.keep_loop_start(donor_foot, tied, 'limp')
        self.assertEqual(int(np.argmin(tied[:, 2])), 1)
        # The whole move counts, with the last hair that puts the key in front.
        almost = donor_foot.copy()
        almost[2, 2] = -1.00495
        with self.assertRaisesRegex(g.GaitError, 'another moment'):
            g.keep_loop_start(donor_foot, almost, 'limp')

    def test_a_clip_that_differs_from_the_mw3_movement_is_refused(self):
        refs = authored_references(1.)
        motion = self.data['motion']
        good = g.transfer(motion, refs, 1., 'step')
        g.validate(good, motion, refs, 1., 'step', False)

        def frames_of(document, name):
            return next(part['frames'] for part in document['parts'] if part['name'] == name)

        def swivel_a_planted_foot(document):
            half = math.sqrt(.5)
            frames_of(document, 'lfoot')[1]['rotation'] = dict(x=half, y=0., z=half, w=0.)

        def lower_the_body_over_still_feet(document):
            for name, change in (('hip', -.1), ('lfoot', .1), ('rfoot', .1)):
                for frame in frames_of(document, name):
                    frame['translation']['y'] += change

        def hold_a_foot_at_the_wrong_place(document):
            for frame in frames_of(document, 'lfoot'):
                frame['translation']['z'] = 3.

        def move_a_foot_sideways(document):
            frames_of(document, 'rfoot')[2]['translation']['x'] += .01

        for spoil, message in ((swivel_a_planted_foot, "isn't turned"),
                               (lower_the_body_over_still_feet, "body isn't where"),
                               (hold_a_foot_at_the_wrong_place, "foot isn't where"),
                               (move_a_foot_sideways, "foot isn't where")):
            with self.subTest(spoil.__name__):
                document = copy.deepcopy(good)
                spoil(document)
                with self.assertRaisesRegex(g.GaitError, message):
                    g.validate(document, motion, refs, 1., 'step', False)

    def test_the_body_is_lowered_before_the_stride_is_shortened(self):
        tried = []
        def transfer(motion, refs, scale, gait, *, stride_share, hip_drop, adjustment):
            tried.append((round(1-stride_share, 2), round(hip_drop, 2)))
            if stride_share > .97 or hip_drop < .03:
                raise g.GaitError(gait, 'Ankle is unreachable.', distance=2.)
            return 'clip'
        accept = lambda document, scale, stride_share: dict(accepted=True, failures=[])
        with unittest.mock.patch.multiple(g, transfer=transfer, validate=lambda *a, **k: {}):
            failures = []
            document, report = g.fit_movement(None, dict(s0=1.), 'run', True, 1., failures, accept)
            self.assertIsNone(g.fit_movement(None, dict(s0=1.), 'stand', True, 1., [], accept))
        self.assertEqual((document, round(report['reduction'], 2), report['hip_drop']), ('clip', .05, .03))
        self.assertEqual(tried[:15], [(0., n/100) for n in range(11)]+[(.05, n/100) for n in range(4)])
        self.assertEqual(len(failures), 14)

    def twisting_movement(self):
        """The authored movement with hips that nod, twist and tilt from key to key."""
        motion = copy.deepcopy(self.data['motion'])
        hips = next(part['frames'] for part in motion['parts'] if part['name'] == 'hip')
        for key, frame in enumerate(hips):
            share = (key % 2)*2-1
            half = np.array([.05, .12, .04])*share
            length = float(np.linalg.norm(half))
            turn = [math.cos(length), *(half/length*math.sin(length))]
            frame['rotation'] = dict(zip('xyzw', map(float, turn)))  # MW3 stores the scalar first
        return motion

    def wide_references(self):
        """An import of the same height whose hips are twice as wide."""
        refs = authored_references(1.)
        wide = authored_frames()
        for name in ('lthigh', 'rthigh', 'lfoot', 'rfoot'):
            wide['local'][name][0, 3] *= 2
        for name, parent in wide['parents'].items():
            wide['world'][name] = wide['world'][parent]@wide['local'][name] if parent else wide['local'][name].copy()
        refs.update(target=[wide, wide], s0=1.)
        refs['target_legs'] = [{s: g.leg_geometry(wide, s) for s in 'lr'}]*2
        return refs

    def test_wide_hips_twist_less_while_the_feet_stay_as_they_are(self):
        refs, motion = self.wide_references(), self.twisting_movement()
        self.assertAlmostEqual(g.wide_hip_turn(refs), .5)
        self.assertEqual(g.wide_hip_turn(dict(authored_references(1.), s0=1.)), 1.)
        adjustment = g.Adjustment(hip_turn=.5)
        clips = {name: g.decode_motion(g.transfer(motion, refs, 1., 'step', adjustment=chosen), 'step')[0]
                 for name, chosen in (('full', g.NO_ADJUSTMENT), ('less', adjustment))}
        for key in range(len(clips['full']['hip'][0])):
            hips = {name: g.pose(clip['hip'][0][key], clip['hip'][1][key]) for name, clip in clips.items()}
            for foot in ('lfoot', 'rfoot'):
                place, other = (hips[name]@g.pose(clips[name][foot][0][key], clips[name][foot][1][key])
                                for name in ('full', 'less'))
                np.testing.assert_allclose(other, place, atol=1e-5)
            swing = {name: abs(float((hip[:3, :3]@[2, 0, 0])[2])) for name, hip in hips.items()}
            self.assertLess(swing['less'], .55*swing['full'])

        document = g.transfer(motion, refs, 1., 'step', adjustment=adjustment)
        tracks, _ = g.decode_motion(document, 'step')
        donor_tracks, _ = g.decode_motion(motion, 'step')
        g.check_follows_donor(tracks, donor_tracks, refs, 1., 1., 0., 'step', adjustment)
        with self.assertRaisesRegex(g.GaitError, "hip isn't turned"):
            g.check_follows_donor(tracks, donor_tracks, refs, 1., 1., 0., 'step')
        # A foot that swivels is refused with less hip turn too.
        tracks['lfoot'][1][1] = g.matrix_quat(g.quat_matrix(tracks['lfoot'][1][1])
                                              @ g.quat_matrix([math.cos(.01), 0, math.sin(.01), 0]))
        with self.assertRaisesRegex(g.GaitError, "lfoot isn't turned"):
            g.check_follows_donor(tracks, donor_tracks, refs, 1., 1., 0., 'step', adjustment)

    def test_only_the_twist_and_side_tilt_of_the_hips_get_smaller(self):
        def turn(angles):
            length = float(np.linalg.norm(angles))
            return g.quat_matrix([math.cos(length/2), *(np.array(angles)/length*math.sin(length/2))])[:3, :3]
        np.testing.assert_allclose(g.narrow_hip_turn(turn([.3, .2, -.1]), .5), turn([.3, .1, -.05]), atol=1e-12)
        np.testing.assert_allclose(g.narrow_hip_turn(turn([0, .2, 0]), .5), turn([0, .1, 0]), atol=1e-12)
        np.testing.assert_allclose(g.narrow_hip_turn(np.eye(3), .5), np.eye(3))

    def test_a_shorter_foot_is_lowered_only_where_the_mw3_sole_is_near_the_ground(self):
        places = np.arange(8)/8
        mw3 = np.array([-.3, 0., 0., .5, 1., .5, .1, -.1])
        own = np.array([.25, 0., .1, .6, 1.2, .6, .3, .2])
        digging = np.array([-.1, -.1, 0., 0., 0., 0., 0., -.4])
        heights = g.sole_heights_to_match(
            dict(first=0, places=places, stock=np.stack([mw3, mw3], 1), fitted=np.stack([own, digging], 1)),
            8, None, 10.)
        # Down to the ground or to MW3's own sole, but never into the ground; high up
        # only the gentle start of a lowering is left.
        np.testing.assert_allclose(heights['l'][[0, 1, 2, 4, 6, 7]], [-.25, 0., -.1, -.0125, -.2, -.2125], atol=1e-9)
        self.assertTrue(-.1 < heights['l'][3] < 0)
        # A sole that digs in deeper than MW3's comes up to it. One that doesn't is left alone.
        np.testing.assert_allclose(heights['r'], [0, .1, 0, 0, 0, 0, 0, .3], atol=1e-9)
        # A second look adds to what the first one changed.
        same = dict(first=0, places=places, stock=np.stack([mw3, mw3], 1), fitted=np.stack([mw3, mw3], 1))
        again = g.sole_heights_to_match(same, 8, heights, 10.)
        for side in 'lr':
            np.testing.assert_allclose(again[side], heights[side], atol=1e-9)

    def test_lowering_a_foot_ends_gently_where_the_mw3_sole_digs_in(self):
        places = np.arange(8)/8
        mw3 = np.array([1., 1., .1, -.4, -.4, 0., 0., 1.])
        own = np.array([1., 1., .5, 0., 0., 0., 0., 1.])
        soles = dict(first=0, places=places, stock=np.stack([mw3, mw3], 1), fitted=np.stack([own, own], 1))
        heights = g.sole_heights_to_match(soles, 8, None, 10.)['l']
        # The keys beside the lowered one share the change. Key 3 may dig in, because MW3's own sole
        # is deeper there. The keys where the MW3 mech just stands stay on the ground.
        np.testing.assert_allclose(heights, [0, -.1, -.4, -.1, 0, 0, 0, 0], atol=1e-9)

    def test_sole_heights_follow_the_keys_when_the_loop_starts_elsewhere(self):
        places = np.arange(4)/4
        mw3, own = np.zeros((4, 2)), np.zeros((4, 2))
        own[1] = .2  # a quarter of the loop after its start, which is at key 3
        heights = g.sole_heights_to_match(dict(first=3, places=places, stock=mw3, fitted=own), 4, None, 10.)
        np.testing.assert_allclose(heights['l'], [-.2, 0, 0, 0], atol=1e-9)

    def test_a_moved_foot_is_accepted_only_by_exactly_what_was_asked(self):
        refs, motion = authored_references(1.), self.data['motion']
        keys = motion['frame_count']
        lowered = np.zeros(keys)
        lowered[1] = -.05
        adjustment = g.Adjustment(foot_heights=dict(l=lowered, r=np.zeros(keys)))
        document = g.transfer(motion, refs, 1., 'step', adjustment=adjustment)
        plain, _ = g.decode_motion(g.transfer(motion, refs, 1., 'step'), 'step')
        tracks, _ = g.decode_motion(document, 'step')
        np.testing.assert_allclose(tracks['lfoot'][0][:, 1]-plain['lfoot'][0][:, 1], lowered, atol=1e-6)
        g.validate(document, motion, refs, 1., 'step', False, adjustment=adjustment)
        for other in (g.NO_ADJUSTMENT, g.Adjustment(foot_heights=dict(l=lowered*1.1, r=np.zeros(keys)))):
            with self.assertRaisesRegex(g.GaitError, "foot isn't where"):
                g.validate(document, motion, refs, 1., 'step', False, adjustment=other)

    def test_a_foot_is_moved_over_the_ground_only_as_far_as_asked_and_allowed(self):
        refs, motion = dict(authored_references(1.), height=10.), self.data['motion']
        keys = motion['frame_count']
        places = dict(l=np.zeros((keys, 2)), r=np.zeros((keys, 2)))
        places['r'][1] = [.0005, -.001]
        adjustment = g.Adjustment(foot_places=places)
        document = g.transfer(motion, refs, 1., 'step', adjustment=adjustment)
        g.validate(document, motion, refs, 1., 'step', False, adjustment=adjustment)
        with self.assertRaisesRegex(g.GaitError, "foot isn't where"):
            g.validate(document, motion, refs, 1., 'step', False)
        places['r'][1] = [.0015, .0015]  # together 0.0021; the limit is 0.0002 of the height
        document = g.transfer(motion, refs, 1., 'step', adjustment=adjustment)
        with self.assertRaisesRegex(g.GaitError, 'too far to stop sliding'):
            g.validate(document, motion, refs, 1., 'step', False, adjustment=adjustment)

    def test_a_person_confirms_every_movement_that_differs_from_the_mw3_mechs(self):
        same = dict(hip_drop=0., reduction=0., hip_turn=1., foot_height_changes={}, foot_place_change=0.)
        self.assertFalse(g.differs_from_the_mw3_movement(same))
        for change in (dict(hip_drop=.1), dict(reduction=.05), dict(hip_turn=.6), dict(foot_place_change=.001),
                       dict(foot_height_changes=dict(l=dict(raised=.1, lowered=0.)))):
            with self.subTest(change):
                self.assertTrue(g.differs_from_the_mw3_movement(dict(same, **change)))

    def test_a_raised_foot_must_not_float_while_the_mw3_foot_stands(self):
        soles = dict(first=0, places=np.arange(4)/4, stock=np.array([[.001, 0], [0, 0], [.5, 0], [0, 0.]]),
                     highest=np.array([[.1, .1], [.01, 0], [.6, 0], [0, 0.]]))
        raised = dict(l=np.array([.1, .1, .1, 0]), r=np.zeros(4))
        # The right foot wasn't raised, a hair is allowed, and the MW3 mech lifts its foot at key 2.
        floating = g.raised_feet_that_float(soles, raised, 10.)
        self.assertEqual([(row['side'], row['frame']) for row in floating], [(0, 0.)])

    def test_a_floating_raised_foot_is_found_when_the_loop_starts_elsewhere(self):
        # Key 3 starts the loop here, so its height belongs to the first place.
        soles = dict(first=3, places=np.arange(4)/4, stock=np.zeros((4, 2)), highest=np.full((4, 2), .1))
        raised = dict(l=np.array([0, 0, 0, .1]), r=np.array([.1, 0, 0, 0]))
        floating = g.raised_feet_that_float(soles, raised, 10.)
        self.assertEqual([(row['side'], row['frame']) for row in floating], [(0, 0.), (1, 15.)])

    def test_a_movement_with_a_floating_raised_foot_is_refused(self):
        def check(clip, scale, stride_share):
            soles = dict(first=0, places=np.arange(4)/4, stock=np.zeros((4, 2)),
                         fitted=np.zeros((4, 2)), highest=np.full((4, 2), .1))
            failures = [] if clip.foot_heights else [dict(check='sole_penetration')]
            return dict(accepted=not failures, failures=failures, soles=soles, ground_speed=0., lods=[])

        raised = dict(l=np.full(4, .1), r=np.zeros(4))
        failures = []
        with unittest.mock.patch.multiple(
                g, transfer=lambda *a, adjustment, **k: adjustment, validate=lambda *a, **k: {},
                wide_hip_turn=lambda refs: 1., sole_heights_to_match=lambda *a: raised):
            fitted = g.fit_movement(dict(frame_count=4), dict(s0=1., height=10.), 'limp', False, 1., failures, check)
        self.assertIsNone(fitted)
        self.assertIn('raised_foot_floats', {row['check'] for failure in failures for row in failure.get('failures', ())})

    def test_a_movement_that_is_not_the_mw3_mechs_is_refused_before_it_is_looked_at(self):
        def validate(*arguments, **options):
            raise g.GaitError('step', "The body isn't where the MW3 mech carries it.")

        def check(clip, scale, stride_share):
            self.fail('The visual check saw a movement that had already been refused.')

        with unittest.mock.patch.multiple(g, transfer=lambda *a, **k: {}, validate=validate, wide_hip_turn=lambda refs: 1.):
            fitted = g.fit_movement(dict(frame_count=4), dict(s0=1., height=10.), 'step', False, 1., [], check)
        self.assertIsNone(fitted)

    def test_sliding_feet_are_moved_once_the_legs_are_long_enough(self):
        tried = []

        def transfer(motion, refs, scale, gait, *, stride_share, hip_drop, adjustment):
            tried.append((round(hip_drop, 2), bool(adjustment.foot_places)))
            return adjustment, hip_drop

        def check(clip, scale, stride_share):
            adjustment, hip_drop = clip
            failures = [] if adjustment.foot_places else [dict(check='stance_slip')]
            if adjustment.foot_places and hip_drop < .02:
                failures = [dict(check='reach_clamps'), dict(check='stance_slip')]
            return dict(accepted=not failures, failures=failures, soles={}, ground_speed=0.,
                        lods=[dict(stance_slip=[])])

        places = dict(l=np.full((4, 2), .001), r=np.zeros((4, 2)))
        with unittest.mock.patch.multiple(
                g, transfer=transfer, validate=lambda *a, **k: {}, initialize=lambda *a, **k: None,
                decode_motion=lambda *a: (None, None), foot_places_without_slides=lambda *a: places):
            _, report = g.fit_movement(dict(frame_count=4), dict(s0=1., height=10.), 'limp', False, 1., [], check)
        self.assertEqual(tried, [(0., False), (0., True), (.01, True), (.02, True)])
        self.assertEqual((report['reduction'], round(report['foot_place_change'], 6)), (0, .001414))

    def test_feet_are_moved_before_the_stride_is_shortened_and_the_hips_come_last(self):
        tried = []
        soles = dict(first=0, places=np.arange(4)/4, stock=np.zeros((4, 2)), fitted=np.full((4, 2), .1),
                     highest=np.full((4, 2), .1))

        def transfer(motion, refs, scale, gait, *, stride_share, hip_drop, adjustment):
            tried.append((adjustment.hip_turn, round(1-stride_share, 2), bool(adjustment.foot_heights)))
            return adjustment

        def accept_moved_feet_with_less_turn(adjustment, scale, stride_share):
            good = bool(adjustment.foot_heights) and adjustment.hip_turn < 1
            failures = [] if good else [dict(check='ground_support')]
            return dict(accepted=good, failures=failures, soles=dict(soles))

        refs = dict(self.wide_references(), height=10.)
        with unittest.mock.patch.multiple(g, transfer=transfer, validate=lambda *a, **k: {}):
            _, report = g.fit_movement(dict(frame_count=4), refs, 'trot', False, 1., [],
                                       accept_moved_feet_with_less_turn)
        self.assertEqual(tried[:5], [(1., 0., False), (1., 0., True), (1., 0., True), (1., 0., True), (1., .05, False)])
        self.assertEqual(tried[-2:], [(.5, 0., False), (.5, 0., True)])
        self.assertEqual(report['foot_height_changes']['l'], dict(raised=0., lowered=.1))
        self.assertEqual(report['hip_turn'], .5)

    def test_lift_off_is_compared_with_mw3_just_before_and_after(self):
        places = np.array([0., .02, .5, .98])
        soles = np.array([-.1, .3, -.2, .1])
        self.assertEqual([nearby_lift(places, soles, i) for i in range(4)], [.3, .3, 0., .1])

    def test_stride_exactly_one_and_below_one(self):
        refs = authored_references(1.)
        for stride in (1., .99999):
            donor = copy.deepcopy(self.data['motion'])
            for i, frame in enumerate(donor['parts'][0]['frames']):
                frame['translation']['z'] = -i*stride/3
            document = g.transfer(donor, refs, 1., 'walk')
            if stride < 1:
                with self.assertRaisesRegex(g.GaitError, 'stride'):
                    g.validate(document, donor, refs, 1., 'walk', False)
            else:
                self.assertEqual(g.validate(document, donor, refs, 1., 'walk', False)['stride'], 1.)
                self.assertEqual(g.initialize(document, 'walk')['mult'], 1.)

    def test_rotation_delta_keeps_target_rest_and_ignored_translation(self):
        refs = authored_references(1.)
        target = refs['target'][0]
        target['local']['torso'] = g.quat_matrix([math.cos(.2), 0, math.sin(.2), 0])
        target['local']['torso'][:3, 3] = [0, 2, 0]
        target['world']['torso'] = target['world']['hip']@target['local']['torso']
        document = g.transfer(self.data['motion'], refs, 1., 'walk')
        track = g.decode_motion(document, 'walk')[0]['torso']
        np.testing.assert_allclose(track[0], np.tile([0, 2, 0], (4, 1)), atol=1e-6)
        np.testing.assert_allclose(g.quat_matrix(track[1][0]), g.quat_matrix([math.cos(.2), 0, math.sin(.2), 0]), atol=1e-6)

    def test_lod_standing_landmarks_rotations_basis_and_knee_sign_refuse(self):
        donor, target = authored_controller(), authored_controller(1.4)
        refs = g.references([donor, donor], [target, target], {'parts':[]}, 10.)
        self.assertAlmostEqual(refs['s0'], 1.4, delta=1e-6)
        g.validate_knee_stance(refs['target'][0], True, 1e-4)
        with self.assertRaisesRegex(g.GaitError, 'knee direction'):
            g.validate_knee_stance(refs['target'][0], False, 1e-4)
        distant = copy.deepcopy(target)
        distant['nodes'][-1]['data']['Object3d']['transform']['Matrix']['r31'] += .01
        with self.assertRaisesRegex(g.GaitError, 'landmark'):
            g.references([donor, donor], [target, distant], {'parts':[]}, 10.)
        tilted = copy.deepcopy(target)
        tilted['basis']['up'] = '+Z'
        with self.assertRaisesRegex(g.GaitError, 'basis'):
            g.references([donor, donor], [target, tilted], {'parts':[]}, 10.)

    def test_source_ik_tracks_are_validated_but_not_exported(self):
        source = copy.deepcopy(self.data['motion'])
        ignored = copy.deepcopy(source['parts'][1])
        ignored['name'] = 'lthigh'
        source['parts'].append(ignored)
        output = g.transfer(source, authored_references(1.), 1., 'walk')
        self.assertNotIn('lthigh', [part['name'] for part in output['parts']])
        ignored['frames'].pop()
        with self.assertRaisesRegex(g.GaitError, 'key count'):
            g.decode_motion(source, 'walk')

    def test_definition_ground_speed_follows_native_engine_formula(self):
        definition = [['max_mass',[50.], 'configurations',['primary',['engine',['rating',[250]]]]]]
        self.assertAlmostEqual(g.definition_speed(definition), 22.5018, delta=1e-5)

    def test_segment_measurement_uses_yz_and_inverse_rest_frames(self):
        frames = authored_frames()
        frames['local']['lcalf'][0,3] = 12.
        geometry = g.leg_geometry(frames, 'l')
        self.assertAlmostEqual(geometry['a'], math.sqrt(13), delta=1e-6)
        self.assertAlmostEqual(geometry['b'], math.sqrt(8), delta=1e-6)
        # The large X component is intentionally absent from these lengths.
        frames['local']['lcalf'] = g.quat_matrix([math.sqrt(.5), math.sqrt(.5), 0, 0])
        frames['local']['lcalf'][:3,3] = [12,-3,2]
        self.assertAlmostEqual(g.leg_geometry(frames,'l')['b'], math.sqrt(8), delta=1e-6)

    def test_product_check_writes_measured_strips_and_reports_actual_slip(self):
        controller = authored_controller()
        nodes = controller['nodes']
        controller['models'] = []
        for node in nodes:
            if node['name'] in ('lfoot','rfoot'):
                node['model_index'] = len(controller['models'])
                controller['models'].append(dict(vertices=[dict(x=0,y=0,z=0),dict(x=.2,y=0,z=0),dict(x=0,y=0,z=.2)]))
        for control, parent, point in (('larm','torso',[-2,0,0]),('rarm','torso',[2,0,0]),
                                       ('lhand','larm',[-1,0,0]),('rhand','rarm',[1,0,0])):
            names = [n['name'] for n in nodes]
            parent_index = names.index(parent)
            matrix = np.eye(4)
            matrix[:3,3] = point
            nodes[parent_index]['child_indices'].append(len(nodes))
            nodes.append(dict(name=control,parent_indices=[parent_index],child_indices=[],
                              data={'Object3d':{'transform':{'Matrix':{f'r{col}{row}':float(matrix[row,col])
                                  for row in range(3) for col in range(4)}}}}))
        frames = g.controller_frames(controller)
        rows = self.data['visual']['bones']
        bones, references = [], []
        for row in rows:
            matrix = g.AXIS@frames['world'][row['control']]@g.AXIS.T
            bones.append(dict(name=row['name'],control=row['control'],parent=row['parent'],rest=matrix.reshape(-1).tolist()))
            references.append(dict(name=row['control'],rest=matrix.reshape(-1).tolist()))
        rig = dict(bones=bones,references=references,walk_x=[0,0],walk_z=[0,0],hip_drop=0,ground_reference=True)
        project = dict(model='authored',rig=rig,target_height=6.,lods=[dict(height_tolerance=.02)]*2)
        objects = []
        for name, points in (('Foot0_Left',[[0,1,0],[.2,1,0],[0,1.2,0]]),
                             ('Foot0_Right',[[0,-1,0],[.2,-1,0],[0,-1.2,0]]),
                             ('Pelvis',[[0,0,4],[0,1,4],[0,0,6]])):
            objects.append(dict(vertices=[dict(position=p,weights=[[name,1.]]) for p in points]))
        scene = dict(objects=objects)
        # Every MW3 mech stands in one single frame.
        stand = copy.deepcopy(self.data['motion'])
        stand.update(frame_count=1,loop_time=1/30)
        for part in stand['parts']:
            part['frames'] = part['frames'][:1]
            part['frames'][0]['translation']['z'] = 0
        motions = dict(stand=stand,step=self.data['motion'],walk=self.data['motion'])
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)/'gaits'
            result = g.prepare_gaits(project,[controller]*2,[controller]*2,motions,True,[scene]*2,
                                     output,gaits=('stand','step','walk'))
            self.assertTrue(result['accepted'], result)
            self.assertEqual(result['movements']['walk']['hip_drop'],0)
            written = json.loads((output/'authored_stand.json').read_text())
            self.assertEqual(written['frame_count'],2)
            for part in written['parts']:
                self.assertEqual(part['frames'][0],part['frames'][1])
            self.assertEqual(result['movements']['walk']['visual']['cadence_factor'],1)
            for gait in motions:
                with np.load(output/f'authored_{gait}-strip.npz',allow_pickle=False) as data:
                    self.assertEqual(data['v'].shape[0],8)
                    self.assertGreaterEqual(float(data['v'][:,:,2].min()),-1e-5)
            slips = result['movements']['walk']['visual']['lods'][0]['stance_slip']
            self.assertTrue(slips)
            self.assertTrue(all(row['slip'] <= row['allowed'] for row in slips))
            self.assertTrue(result['movements']['step']['visual']['lods'][0]['stance_slip'])
            fitted = json.loads((output/'authored_step.json').read_text())
            references = g.references([controller]*2,[controller]*2,motions['stand'],project['target_height'])
            references['stock_soles'] = [stock_sole_vertices(controller, motions['stand'])]*2
            def wider(translation, index):
                translation['z'] *= 1.02
            def swaying(translation, index):
                translation['x'] += .02*(index % 2)
            for skid, direction in ((None,None),(wider,'along'),(swaying,'sideways')):
                with self.subTest(direction):
                    skidding = copy.deepcopy(fitted)
                    for part in skidding['parts']:
                        if skid and part['name'] in ('lfoot','rfoot'):
                            for i, frame in enumerate(part['frames']):
                                skid(frame['translation'],i)
                    report = check_visual(project,skidding,motions['step'],references,[scene]*2,1.,0.,'step')
                    self.assertEqual(report['accepted'],skid is None)
                    if skid:
                        rows = [row for failure in report['failures'] if failure['check'] == 'stance_slip'
                                for row in failure['frames']]
                        self.assertEqual({row['direction'] for row in rows},{direction})
            def moved_sideways(distance):
                moved = copy.deepcopy(fitted)
                for part in moved['parts']:
                    if part['name'] in ('lfoot','rfoot'):
                        for i, frame in enumerate(part['frames']):
                            frame['translation']['x'] += distance*(i % 2)
                return moved
            def judge(document):
                return check_visual(project,document,motions['step'],references,[scene]*2,1.,0.,'step')
            # A hair too much slide goes away when the keys of the planted feet are moved a hair.
            sway = 40*references['epsilon']
            sliding = moved_sideways(sway)
            report = judge(sliding)
            self.assertEqual({failure['check'] for failure in report['failures']},{'stance_slip'})
            tracks, _ = g.decode_motion(sliding,'step')
            places = g.foot_places_without_slides(g.initialize(sliding,'step',speed=0.),tracks,
                                                  report['lods'][0]['stance_slip'],None)
            def placed(moves):
                corrected = copy.deepcopy(sliding)
                for part in corrected['parts']:
                    if part['name'] in ('lfoot','rfoot'):
                        for frame, (x, z) in zip(part['frames'],moves[part['name'][0]]):
                            frame['translation']['x'] += float(x)
                            frame['translation']['z'] += float(z)
                return corrected
            self.assertEqual(judge(placed(places))['failures'],[])
            # A second look at a half corrected movement finishes the first one's work.
            half = {side: moves/2 for side, moves in places.items()}
            halfway = placed(half)
            slides = judge(halfway)['lods'][0]['stance_slip']
            self.assertFalse(all(row['slip'] <= row['allowed'] for row in slides))
            finished = g.foot_places_without_slides(g.initialize(halfway,'step',speed=0.),
                                                    g.decode_motion(halfway,'step')[0],slides,half)
            self.assertEqual(judge(placed(finished))['failures'],[])
            self.assertLessEqual(max(np.abs(side).max() for side in places.values()),sway)
            # Without a moved start of the loop, nothing is added to the limit of any slide.
            for row in result['movements']['walk']['visual']['lods'][0]['stance_slip']:
                self.assertLessEqual(row['allowed'],row['stock']*references['s0']+references['epsilon']+1e-9)
            # Where a sole is too low or high is measured on both models.
            lower = copy.deepcopy(scene)
            for foot in lower['objects'][:2]:
                for point in foot['vertices']:
                    point['position'][2] -= .004
            soles = check_visual(project,fitted,motions['step'],references,[scene,lower],1.,0.,'step')['soles']
            close = check_visual(project,fitted,motions['step'],references,[scene,scene],1.,0.,'step')['soles']
            np.testing.assert_allclose(soles['fitted'],close['fitted']-.004,atol=1e-6)
            # A foot that hangs on one of the two models isn't hidden by the other model's deeper sole.
            higher = copy.deepcopy(scene)
            for point in higher['objects'][0]['vertices']:
                point['position'][2] += .0004
            uneven = check_visual(project,fitted,motions['step'],references,[scene,higher],1.,0.,'step')
            np.testing.assert_allclose(uneven['soles']['highest'][:,0],close['highest'][:,0]+.0004,atol=1e-6)
            self.assertAlmostEqual(uneven['hanging_feet']['l']-judge(fitted)['hanging_feet']['l'],.0004,delta=1e-6)
            # Keeping the start of the loop is no excuse for a slide.
            walk = json.loads((output/'authored_walk.json').read_text())
            left = next(part for part in walk['parts'] if part['name'] == 'lfoot')['frames']
            start = min(range(len(left)),key=lambda i: left[i]['translation']['z'])
            left[start]['translation']['z'] -= .004
            report = check_visual(project,walk,motions['walk'],references,[scene]*2,1.,0.,'walk')
            self.assertIn('stance_slip',{failure['check'] for failure in report['failures']})
            # A foot that hangs while the other one carries the mech is reported.
            one_up = copy.deepcopy(fitted)
            next(part for part in one_up['parts'] if part['name'] == 'rfoot')['frames'][0]['translation']['y'] += .1
            self.assertEqual(judge(fitted)['hanging_feet']['l'],judge(one_up)['hanging_feet']['l'])
            self.assertAlmostEqual(judge(one_up)['hanging_feet']['r'],.1,delta=.02)
            def with_feet_moved(height, feet):
                moved = copy.deepcopy(scene)
                for foot in moved['objects'][:feet]:
                    for point in foot['vertices']:
                        point['position'][2] += height
                return moved
            # A sole may stand a little deep, as MW3's own do, but hardly above the ground.
            for lift, accepted in ((.001,True),(.003,False),(-.003,True),(-.006,False)):
                result = g.prepare_gaits(project,[controller]*2,[controller]*2,motions,True,
                                         [with_feet_moved(lift,1),scene],
                                         Path(directory)/f'lift{lift}',gaits=('stand',))
                self.assertEqual(result['accepted'],accepted,lift)
            def found_by(step, close, distant, references):
                report = check_visual(project,step,motions['step'],references,[close,distant],1.,0.,'step')
                return {(failure['lod'],failure['check']) for failure in report['failures']}
            # MW3's sole and the import's both stand .004 deep here. That excuses .004, not .008.
            deep = copy.deepcopy(references)
            deep['stock_soles'] = [{name:(side,points-[0,.004,0,0]) for name,(side,points) in soles.items()}
                                   for soles in references['stock_soles']]
            sunken = with_feet_moved(-.004,2)
            self.assertEqual(found_by(fitted,sunken,sunken,deep),set())
            sinking = copy.deepcopy(fitted)
            for part in sinking['parts']:
                if part['name'] in ('lfoot','rfoot'):
                    for frame in part['frames']:
                        frame['translation']['y'] -= .006
            self.assertIn((0,'sole_penetration'),found_by(sinking,sunken,sunken,deep))
            # The far-away model may not sink when the game changes to it, however deep MW3's is.
            # A tipped foot dips at the ends of a longer sole.
            deeper = copy.deepcopy(references)
            deeper['stock_soles'] = [{name:(side,points-[0,.02,0,0]) for name,(side,points) in soles.items()}
                                     for soles in references['stock_soles']]
            tipped = copy.deepcopy(fitted)
            for frame in next(part['frames'] for part in tipped['parts'] if part['name'] == 'lfoot'):
                frame['rotation'] = dict(x=math.cos(.005),y=math.sin(.005),z=0.,w=0.)
            long_soled = copy.deepcopy(scene)
            for along in (-1.,1.):
                long_soled['objects'][0]['vertices'].append(
                    dict(position=[along,1.,0.],weights=[['Foot0_Left',1.]]))
            self.assertEqual(found_by(tipped,scene,scene,deeper),set())
            self.assertEqual(found_by(tipped,scene,long_soled,deeper),{(1,'deeper_than_close_up')})
            # A step on the spot keeps a foot on the ground.
            hopping = copy.deepcopy(fitted)
            for part in hopping['parts']:
                if part['name'] in ('lfoot','rfoot'):
                    for frame in part['frames']:
                        frame['translation']['y'] += .01
            self.assertIn((0,'ground_support'),found_by(hopping,scene,scene,references))

    def test_asymmetric_stand_has_no_required_foot_crossing(self):
        motion = copy.deepcopy(self.data['motion'])
        for part in motion['parts']:
            if part['name'] in ('lfoot','rfoot'):
                for frame in part['frames']:
                    frame['translation']['z'] = .5 if part['name'] == 'lfoot' else 1.5
        refs = authored_references(1.)
        for frames in refs['donor']+refs['target']:
            for side, z in (('l',.5),('r',1.5)):
                frames['local'][side+'foot'][2,3] = z
                frames['world'][side+'foot'][2,3] = z
        for key, source in (('donor_legs','donor'),('target_legs','target')):
            refs[key] = [{s:g.leg_geometry(f,s) for s in 'lr'} for f in refs[source]]
        self.assertAlmostEqual(g.validate(motion,motion,refs,1.,'stand',True)['footfall_best'],1.)
        # MW3's own clips do the same, so only a difference from them counts.
        self.assertEqual(g.validate(motion,motion,refs,1.,'step',True)['footfall_shift'],0)

    def test_a_step_or_walk_with_the_footfall_elsewhere_is_refused(self):
        refs = authored_references(1.)
        document = g.transfer(self.data['motion'],refs,1.,'walk')
        real = g.initialize
        def moved(source, gait, speed=None):
            clip = real(source,gait,speed)
            if source is document:
                clip['events'][0] += .1*float(clip['duration'])/clip['mult']
            return clip
        with unittest.mock.patch.object(g,'initialize',moved):
            for gait in ('step','walk'):
                with self.assertRaisesRegex(g.GaitError,'another moment'):
                    g.validate(document,self.data['motion'],refs,1.,gait,False)
            report = g.validate(document,self.data['motion'],refs,1.,'trot',False)
        self.assertAlmostEqual(report['footfall_shift'],.1,places=6)

    def test_the_footfall_place_ignores_how_fast_the_loop_plays(self):
        slow = dict(events=[.2],mult=1.,duration=2.)
        fast = dict(events=[.05],mult=4.,duration=2.)
        late = dict(events=[1.9],mult=1.,duration=2.)
        self.assertAlmostEqual(g.footfall_difference(slow,fast),0)
        self.assertAlmostEqual(g.footfall_difference(slow,late),.15)

    def test_parent_rest_conjugation_maps_donor_x_to_target_minus_y(self):
        refs = authored_references(1.)
        target = refs['target'][0]
        quarter = math.sqrt(.5)
        for name in ('hip','torso'):
            translation = target['local'][name][:3,3].copy()
            target['local'][name] = g.quat_matrix([quarter,0,0,quarter])
            target['local'][name][:3,3] = translation
        target['world']['hip'] = target['local']['hip']
        target['world']['torso'] = target['world']['hip']@target['local']['torso']
        source = copy.deepcopy(self.data['motion'])
        for frame in source['parts'][1]['frames']:
            frame['rotation'] = dict(x=quarter,y=quarter,z=0,w=0)
        result = g.transfer(source,refs,1.,'walk')
        quaternion = g.decode_motion(result,'walk')[0]['torso'][1][0]
        # R_y(-90) R_z(90), by hand; parent and local delta orders matter.
        expected = [[0,0,-1],[1,0,0],[0,-1,0]]
        np.testing.assert_allclose(g.quat_matrix(quaternion)[:3,:3],expected,atol=1e-6)

    def test_toe_lod_exception_requires_the_same_stock_omission(self):
        close, distant = authored_controller(), authored_controller()
        foot = next(i for i,n in enumerate(close['nodes']) if n['name']=='lfoot')
        close['nodes'][foot]['child_indices'].append(len(close['nodes']))
        close['nodes'].append(dict(name='ltoe01',parent_indices=[foot],child_indices=[],
                                  data={'Object3d':{'transform':'Initial'}}))
        refs = g.references([close,distant],[close,distant],{'parts':[]},10.)
        self.assertEqual(refs['toe_lods']['ltoe01'],[0])
        source = copy.deepcopy(self.data['motion'])
        for name in ('ltoe01','rankle'):
            source['parts'].append(dict(copy.deepcopy(source['parts'][1]),name=name))
        shown, left_out = g.shown_movement(source,refs)
        self.assertEqual(left_out,{'ltoe01':'the imported feet are one piece',
                                   'rankle':"MW3 doesn't show it on this mech either"})
        self.assertEqual(shown['parts'],self.data['motion']['parts'])
        # Only toes may go: an arm that one model lacks is a broken fit, not a detail.
        refs['donor'][0]['world']['larm'] = np.eye(4)
        source['parts'].append(dict(copy.deepcopy(source['parts'][1]),name='larm'))
        self.assertIn('larm',[part['name'] for part in g.shown_movement(source,refs)[0]['parts']])
        with self.assertRaisesRegex(g.GaitError,'toe mapping'):
            g.references([close,distant],[close,close],{'parts':[]},10.)


if __name__ == '__main__':
    unittest.main()
