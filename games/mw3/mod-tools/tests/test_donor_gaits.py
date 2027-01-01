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
from donor_gait_check import check_visual, nearby_lift, stock_sole_vertices, integrate_velocity, retarget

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

    def test_the_body_is_lowered_before_the_stride_is_shortened(self):
        tried = []
        def transfer(motion, refs, scale, gait, *, stride_share, hip_drop):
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
            for lift, accepted in ((.003,True),(.006,False)):
                lifted = copy.deepcopy(scene)
                for point in lifted['objects'][0]['vertices']:
                    point['position'][2] += lift
                result = g.prepare_gaits(project,[controller]*2,[controller]*2,motions,True,[lifted,scene],
                                         Path(directory)/f'lift-{accepted}',gaits=('stand',))
                self.assertEqual(result['accepted'],accepted,lift)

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
