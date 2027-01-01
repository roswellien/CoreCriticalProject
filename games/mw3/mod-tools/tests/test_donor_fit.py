"""Numerical donor-fit regressions, using only authored surfaces and skeletons."""

import copy
import hashlib
import json
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import numpy as np

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path.insert(0,str(TOOLS))
sys.path.insert(0,str(ROOT/'tools/packs'))
from donor_fit import (FitError,NATIVE_TO_DONOR,_array,basis_from_sides,_fit_controller,_knee_kind,_preflight,_quaternion,_seam_motion,
                       _controller_geometry,controller_standing,map_joints,pose_source,
                       rigid_triangles,run_donor_fit,seed_rigid_attachments,select_joints,source_basis)
from donor_file_import import _build_glb_bytes,import_donor_file
from mech_model_converter.core import convert,validate_project
from mech_model_converter.cockpit import torso_transform
from mech_model_converter.data import ConversionError,point
from mw3_donor import _schema


def corner(position,weights):
    return dict(position=position,normal=[0,0,1],uv=[0,0],weights=weights)


def save_json(path,value):
    path.write_text(json.dumps(value),encoding='utf-8')
    return dict(path=path.name,sha256=hashlib.sha256(path.read_bytes()).hexdigest(),bytes=path.stat().st_size)


def authored_rig_glb(path,*,missing_arms=False,surface=None):
    """One visible triangle plus authored rest joints, all in donor +Z-up space.

    surface replaces the triangle: corners with a position, normal, uv and the one bone that
    moves them, three to a face.
    """
    surface=surface or [dict(position=position,normal=[1,0,0],uv=uv,bone='Pelvis')
                        for position,uv in zip(([0,0,0],[0,1,0],[0,0,4]),([0,0],[1,0],[0,1]))]
    positions=[corner['position'] for corner in surface]
    raw=_build_glb_bytes([dict(name='shell',primitives=[dict(positions=positions,
        normals=[corner['normal'] for corner in surface],uvs=[corner['uv'] for corner in surface],
        indices=list(range(len(surface))),material='white')])],[dict(name='white',base_color=[.2,.4,.8])])
    json_size=struct.unpack_from('<I',raw,12)[0]
    doc=json.loads(raw[20:20+json_size]);binary=bytearray(raw[28+json_size:])
    doc['materials'][0]['extras']={'slotName':'white','note':'Authored import provenance.'}
    canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
    locations={'Pelvis':[0,0,2],'Torso_Twist':[0,0,3],'Torso_Pitch':[0,0,3.2]}
    for side,sign in [('Left',1),('Right',-1)]:
        locations.update({f'Upperarm_{side}':[0,sign,3],f'Forearm_{side}':[0,sign*2,3],
                          f'Hand_{side}':[0,sign*2.5,3],f'Thigh_{side}':[0,sign*.5,2],
                          f'Calf_{side}':[-.4,sign*.5,1],f'Foot0_{side}':[0,sign*.5,0],
                          f'Toe_{side}':[.3,sign*.5,0]})
    rows=[row for row in canonical['bones'] if not (missing_arms and row['name'].startswith(('Forearm','Hand')))]
    indices={row['name']:index+1 for index,row in enumerate(rows)}
    for row in rows:
        name,parent=row['name'],row['parent'];location=np.asarray(locations[name])
        if parent is not None: location=location-np.asarray(locations[parent])
        node=dict(name=name,translation=location.tolist())
        children=[indices[child['name']] for child in rows if child['parent']==name]
        if children: node['children']=children
        doc['nodes'].append(node)
    doc['scenes'][0]['nodes'].append(indices['Pelvis'])
    def accessor(values,kind,fmt,width,component):
        while len(binary)%4: binary.append(0)
        offset=len(binary)
        for row in values: binary.extend(struct.pack('<'+fmt*width,*row))
        view=len(doc['bufferViews']);doc['bufferViews'].append(dict(buffer=0,byteOffset=offset,byteLength=len(binary)-offset))
        index=len(doc['accessors']);doc['accessors'].append(dict(bufferView=view,componentType=component,count=len(values),type=kind))
        return index
    binds=[]
    for row in rows:
        bind=np.eye(4);bind[:3,3]=-np.asarray(locations[row['name']]);binds.append(bind.T.reshape(-1).tolist())
    bind_accessor=accessor(binds,'MAT4','f',16,5126)
    joint_accessor=accessor([[indices[corner['bone']]-1,0,0,0] for corner in surface],'VEC4','H',4,5123)
    weight_accessor=accessor([[1,0,0,0]]*len(surface),'VEC4','f',4,5126)
    doc['skins']=[dict(joints=list(indices.values()),inverseBindMatrices=bind_accessor,skeleton=indices['Pelvis'])]
    doc['nodes'][0]['skin']=0
    doc['meshes'][0]['primitives'][0]['attributes'].update(JOINTS_0=joint_accessor,WEIGHTS_0=weight_accessor)
    doc['buffers']=[dict(byteLength=len(binary))]
    encoded=json.dumps(doc).encode();encoded+=b' '*(-len(encoded)%4)
    binary+=b'\0'*(-len(binary)%4)
    path.write_bytes(struct.pack('<4sII',b'glTF',2,28+len(encoded)+len(binary))+
                     struct.pack('<II',len(encoded),0x4E4F534A)+encoded+
                     struct.pack('<II',len(binary),0x004E4942)+binary)
    return positions


def authored_project(root,*,missing_arms=False,chicken=True,surface=None):
    """Exercise the actual file importer and both real authored controller trees."""
    source=root/'source.glb';authored_rig_glb(source,missing_arms=missing_arms,surface=surface)
    donor=root/'donor';import_donor_file(source,donor)
    imported=json.loads((donor/'donor-import.json').read_text())
    imported['basis']=dict(forward='+X',up='+Z',storage='row-major',vectors='column',units=1)
    save_json(donor/'donor-import.json',imported)
    skeleton=json.loads((donor/'skeleton.json').read_text());skeleton['basis']=imported['basis']
    skeleton_record=save_json(donor/'skeleton.json',skeleton)
    imported['skeleton']=skeleton_record;save_json(donor/'donor-import.json',imported)
    stock=root/'stock';stock.mkdir()
    controls=['hip','torso','head','larm','rarm','lhand','rhand','lthigh','rthigh','lcalf','rcalf','lfoot','rfoot']
    controllers=[]
    for lod,name in enumerate(('mech_bastion.flt.json','mech_bastion_1.flt.json')):
        controller=json.loads((ROOT/'tests/fixtures/complete-mech/payload/mod/zbd/mechlib'/name).read_text())
        controller.update(version=1,lod=lod,basis=dict(forward='-Z',up='+Y',storage='row-major',vectors='column',units=1),
                          controls=controls,emitters=['firepoint01','firepoint02'],references={})
        controllers.append(save_json(stock/f'controller-{lod}.json',controller))
    motion=dict(parts=[],loop_time=1)
    motion_record=save_json(stock/'stand.json',motion)
    definition=save_json(stock/'definition.json',[['chicken',['true' if chicken else 'false']]])
    dummy=dict(path='authored.bin',sha256='a'*64,bytes=1)
    summary=dict(version=1,run='authored_read',motion_donor='bastion',stock_build='authored',runtime=dummy,
                 stock_inputs={},containers={},members={},definition=definition,controllers=controllers,
                 motions={key:motion_record for key in ('stand','step','walk','trot','run','limp')})
    save_json(stock/'stock-summary.json',summary)
    controller=json.loads((stock/'controller-0.json').read_text())
    _,worlds=controller_standing(controller,motion)
    height=float(np.ptp(_controller_geometry(controller,worlds)[:,2]))
    lod_scene=dict(version=1,objects=[dict(name='part_0_Pelvis',material='white',vertices=[
        dict(position=[coordinate*height/4 for coordinate in position],normal=[1,0,0],uv=uv,weights=[['Pelvis',1.]])
        for position,uv in zip(([0,0,0],[0,1,0],[0,0,4]),([0,0],[1,0],[0,1]))])])
    authored_lod=save_json(root/'authored-lod1.json',lod_scene)
    settings=dict(version=1,model='authored',motion_donor='bastion',target_height=height,donor_import=None,
                  stock_summary=None,loadout_sha256=None,accepted=None,authored_lod1={key:authored_lod[key] for key in ('path','sha256')})
    save_json(root/'fit.json',settings)
    request=dict(version=1,**{'import':str(donor/'donor-import.json')},summary=str(stock/'stock-summary.json'),
                 settings=str(root/'fit.json'),output=str(root/'fit'/'run-002'))
    save_json(root/'request.json',request)
    return root/'request.json',settings


class DonorFitTests(unittest.TestCase):
    def setUp(self):
        self.skeleton=json.loads((ROOT/'tests/fixtures/donor-fit/asymmetric.json').read_text())
        self.table=json.loads((TOOLS/'donor_data/joints/mw5-v1.json').read_text())
        self.original={key:_array(row['rest']) for key,row in self.skeleton['joints'].items()}
        self.direct,self.mapping,self.names=map_joints(self.skeleton,self.table['aliases'],{})

    def surface(self,weights):
        return {'version':1,'objects':[{'name':'shell','material':'white','vertices':[
            corner([0,2,5],weights),corner([1,2,5],weights),corner([0,3,5],weights)]}]}

    def test_structural_joint_table_has_no_chassis_names(self):
        self.assertEqual(self.mapping['aux'],'Upperarm_Left')
        self.assertNotIn('Weapon_Weld',self.table['aliases'])
        self.assertNotIn('bushwacker',json.dumps(self.table).lower())

    def test_pose_before_owner_split_uses_every_original_weight(self):
        posed={key:value.copy() for key,value in self.original.items()}
        posed['left'][0,3]+=2
        scene,faces,_=rigid_triangles(self.surface([['Upperarm_Left',.75],['Torso_Twist',.25]]),
            self.skeleton,self.original,posed,self.mapping,self.names,{})
        first=scene['objects'][0]['vertices'][0]
        self.assertAlmostEqual(first['position'][0],1.5)
        self.assertEqual(first['weights'],[['Upperarm_Left',1.0]])
        self.assertEqual(faces,{'face_0_0':{'part':'part_0_Upperarm_Left','owner':'Upperarm_Left'}})
        self.assertEqual(len(scene['objects'][0]['vertices']),3)

    def test_alias_weights_sum_before_triangle_owner(self):
        scene,_,_=rigid_triangles(self.surface([['Weapon_Weld',.3],['Upperarm_Left',.3],['Torso_Twist',.4]]),
            self.skeleton,self.original,self.original,self.mapping,self.names,{})
        self.assertEqual(scene['objects'][0]['vertices'][0]['weights'],[['Upperarm_Left',1.0]])

    def test_ties_refuse_with_stable_face_and_bone_ids(self):
        with self.assertRaises(FitError) as result:
            rigid_triangles(self.surface([['Upperarm_Left',.5],['Torso_Twist',.5]]),
                self.skeleton,self.original,self.original,self.mapping,self.names,{})
        self.assertEqual(result.exception.context,'face_0_0')
        self.assertIn('Torso_Twist',result.exception.ids)

    def test_zero_unmapped_and_nonfinite_weights_refuse(self):
        for weights in ([],[['unknown',1]],[['Upperarm_Left',math.nan]],[['Upperarm_Left',0]]):
            with self.subTest(weights=weights),self.assertRaises(FitError):
                rigid_triangles(self.surface(weights),self.skeleton,self.original,self.original,self.mapping,self.names,{})

    def test_nonidentity_bind_rotation_preserves_rest_surface(self):
        scene,_,_=rigid_triangles(self.surface([['Torso_Twist',1]]),
            self.skeleton,self.original,self.original,self.mapping,self.names,{})
        self.assertEqual(scene['objects'][0]['vertices'][1]['position'],[1,2,5])
        np.testing.assert_allclose(scene['objects'][0]['vertices'][1]['normal'],[0,0,1])

    def test_unskinned_nested_attachment_follows_its_actual_posed_joint(self):
        from types import SimpleNamespace
        reader=SimpleNamespace(doc={
            'nodes':[{'name':'Upperarm_Left','children':[1]},
                     {'name':'offset','children':[2]},
                     {'name':'third_person_cockpit','mesh':0},
                     {'name':'unparented','mesh':1}],
            'skins':[{'joints':[0]}]})
        # Positions/normals are already in source world, including both nested
        # mesh transforms, exactly as Glb.scene supplies unskinned geometry.
        scene={'version':1,'objects':[dict(name='third_person_cockpit',material='white',vertices=[
            corner([1,2,5],[]),corner([2,2,5],[]),corner([1,3,5],[])]),
            dict(name='unparented',material='white',vertices=[
                corner([8,0,0],[]),corner([9,0,0],[]),corner([8,1,0],[])])]}
        assignments=seed_rigid_attachments(scene,reader,self.skeleton)
        self.assertEqual(assignments['face_0_0']['joint'],'left')
        self.assertNotIn('face_1_0',assignments)
        self.assertEqual(scene['objects'][1]['vertices'][0]['weights'],[])
        scene['objects'].pop()
        posed={key:value.copy() for key,value in self.original.items()}
        rotation=_quaternion([0,math.sin(math.pi/4),0,math.cos(math.pi/4)],'left')
        posed['left']=self.original['left']@rotation
        fitted,faces,_=rigid_triangles(scene,self.skeleton,self.original,posed,self.mapping,self.names,{})
        vertex=fitted['objects'][0]['vertices'][0]
        np.testing.assert_allclose(vertex['position'],[0,2,4],atol=1e-7)
        np.testing.assert_allclose(vertex['normal'],[1,0,0],atol=1e-7)
        self.assertEqual(faces['face_0_0']['owner'],'Upperarm_Left')
        self.assertEqual(len(fitted['objects'][0]['vertices']),3)

    def test_one_part_cannot_be_drawn_by_two_bones(self):
        scene=self.surface([['Torso_Twist',1]])
        scene['objects'].append(copy.deepcopy(scene['objects'][0]))
        moved={'part_assignments':{'part_0_Torso_Twist':{'joint':'Upperarm_Left','faces':['face_1_0']}}}
        with self.assertRaisesRegex(FitError,'already belongs to Torso_Twist'):
            rigid_triangles(scene,self.skeleton,self.original,self.original,self.mapping,self.names,moved)
        moved={'part_assignments':{'new_part':moved['part_assignments']['part_0_Torso_Twist']}}
        fitted,_,_=rigid_triangles(scene,self.skeleton,self.original,self.original,self.mapping,self.names,moved)
        self.assertEqual([row['name'] for row in fitted['objects']],['part_0_Torso_Twist','new_part'])

    def test_seam_between_three_parts_reports_every_pair(self):
        weights=['Torso_Twist','Upperarm_Left','Pelvis']
        scene={'version':1,'objects':[self.surface([[name,1]])['objects'][0] for name in weights]}
        _,_,seams=rigid_triangles(scene,self.skeleton,self.original,self.original,self.mapping,self.names,{})
        first=[row[0] for row in seams if row[1]==seams[0][1]]
        self.assertEqual(len(first),3)
        self.assertEqual(len({name for pair in first for name in pair}),3)

    def test_joint_match_never_moves_a_turning_point_silently(self):
        canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text());aliases=self.table['aliases']
        def choose(**settings):
            direct,_,_=map_joints(self.skeleton,aliases,settings['joint_mappings'])
            return select_joints(self.skeleton,aliases,direct,canonical,settings)['Upperarm_Left']
        # 'left' carries the arm's own name; 'aux' is a weapon joint below it.
        self.assertEqual(choose(joint_mappings={}),'left')
        # Listed in either order, the named joint stays the turning point.
        self.assertEqual(choose(joint_mappings={'aux':'Upperarm_Left','left':'Upperarm_Left'}),'left')
        joints=self.skeleton['joints'];self.skeleton['joints']=dict(reversed(joints.items()))
        self.assertEqual(choose(joint_mappings={'aux':'Upperarm_Left'}),'left')
        self.skeleton['joints']=joints
        # Two toes of one foot share a bone. The table's first name wins in either file order.
        toes={'joints':{key:dict(name=key,parent=None) for key in ('ToePinky0_Left','ToeMiddle0_Left')}}
        toe_aliases={'ToeMiddle0_Left':'Toe_Left','ToePinky0_Left':'Toe_Left'}
        owners=dict.fromkeys(toes['joints'],'Toe_Left')
        for order in (owners,dict(reversed(owners.items()))):
            self.assertEqual(select_joints(toes,toe_aliases,order,canonical,{})['Toe_Left'],'ToeMiddle0_Left')
        # Giving the named joint to another bone is how a person picks a different one.
        self.assertEqual(choose(joint_mappings={'aux':'Upperarm_Left','left':'Torso_Twist'}),'aux')
        unnamed={'aux':'Upperarm_Left','right':'Upperarm_Left','left':'Torso_Twist'}
        with self.assertRaisesRegex(FitError,'give the bone a pivot') as refusal:
            choose(joint_mappings=unnamed)
        self.assertEqual(sorted(refusal.exception.ids),['aux','right'])
        choose(joint_mappings=unnamed,pivots={'Upperarm_Left':[0,2,5]})

    def test_parts_that_touched_at_rest_report_the_gap_they_open(self):
        scene={'version':1,'objects':[self.surface([[name,1]])['objects'][0] for name in ('Torso_Twist','Upperarm_Left')]}
        posed={key:value.copy() for key,value in self.original.items()}
        posed['left'][0,3]+=.2
        _,_,seams=rigid_triangles(scene,self.skeleton,self.original,posed,self.mapping,self.names,{})
        self.assertEqual(len(seams),3)
        for _,first,second,_ in seams:
            self.assertAlmostEqual(float(np.linalg.norm(np.subtract(first,second))),.2)

    def test_ankle_stays_closed_when_the_calf_turns(self):
        canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
        places={bone['name']:np.eye(4) for bone in canonical['bones']}
        for name,height in (('Thigh_Left',4),('Calf_Left',2),('Foot0_Left',0)): places[name][2,3]=height
        motion=_seam_motion(canonical,places,{'Calf_Left':25})
        ankle=[0,0,0,1]
        np.testing.assert_allclose(motion['Foot0_Left']@ankle,motion['Calf_Left']@ankle,atol=1e-9)
        np.testing.assert_allclose(motion['Foot0_Left'][:3,:3],np.eye(3),atol=1e-9)
        self.assertGreater(np.linalg.norm((motion['Calf_Left']@ankle)[:3]),.5)

    def test_losing_an_arm_cannot_hide_the_torso(self):
        # Real MW3 mechs draw the torso and pelvis from a child node listed after the limbs.
        name='tests/fixtures/complete-mech/payload/mod/zbd/mechlib/mech_bastion.flt.json'
        controller=json.loads((ROOT/name).read_text());nodes=controller['nodes']
        controller['emitters']=['firepoint01','firepoint02']
        index={node['name']:i for i,node in enumerate(nodes)}
        for control in ('hip','torso'):
            own=dict(copy.deepcopy(nodes[index['ltoe01']]),name=control+'_polys',parent_indices=[index[control]],
                     child_indices=[],model_index=nodes[index[control]]['model_index'])
            nodes[index[control]]['model_index']=None
            nodes[index[control]]['child_indices'].append(len(nodes));nodes.append(own)
        canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
        every_node,worlds=controller_standing(controller,dict(parts=[]))
        standing={control:every_node[control] for control in canonical['references']}
        _,_,_,visibility=_fit_controller(controller,worlds,standing,0)
        self.assertEqual((visibility['hip'],visibility['torso'],visibility['larm']),('hip_polys','torso_polys','larm'))
        nodes[index['torso']]['child_indices'].pop()
        with self.assertRaisesRegex(FitError,'no drawable of its own'):
            _fit_controller(controller,worlds,standing,0)

    def test_joint_below_an_unnamed_node_still_lands_on_its_fitted_place(self):
        name='tests/fixtures/complete-mech/payload/mod/zbd/mechlib/mech_bastion.flt.json'
        controller=json.loads((ROOT/name).read_text());nodes=controller['nodes'];controller['emitters']=[]
        index={node['name']:i for i,node in enumerate(nodes)};torso,head=index['torso'],index['head']
        neck=len(nodes);nodes.append(dict(copy.deepcopy(nodes[index['ltoe01']]),name='neck',
                                          parent_indices=[torso],child_indices=[head],model_index=None))
        nodes[torso]['child_indices'][nodes[torso]['child_indices'].index(head)]=neck
        nodes[head]['parent_indices']=[neck]
        every_node,worlds=controller_standing(controller,dict(parts=[]))
        canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
        wanted={control:every_node[control].copy() for control in canonical['references']}
        for control in ('torso','head'): wanted[control][:3,3]+=[.5,.25,1]
        fitted,*_=_fit_controller(controller,worlds,wanted,0)
        placed,_=controller_standing(fitted,dict(parts=[]))
        for control in wanted:
            np.testing.assert_allclose(placed[control][:3,3],wanted[control][:3,3],atol=1e-6,err_msg=control)

    def test_skeletonless_requires_each_face_assignment(self):
        scene=json.loads((ROOT/'tests/fixtures/donor-fit/skeletonless.json').read_text())
        with self.assertRaisesRegex(FitError,'explicit part'):
            rigid_triangles(scene,{'joints':{}},{},{},{},{},{})
        fitted,faces,_=rigid_triangles(scene,{'joints':{}},{},{},{},{},{
            'part_assignments':{'shell':{'joint':'Pelvis','faces':['face_0_0']}}})
        self.assertEqual(faces['face_0_0']['owner'],'Pelvis')
        self.assertEqual(fitted['objects'][0]['vertices'][1]['position'],[1,0,0])

    def test_asymmetric_joint_positions_are_not_mirrored(self):
        self.assertEqual(self.original['left'][1,3],2)
        self.assertEqual(self.original['right'][1,3],-3)

    def test_source_basis_preserves_forward_and_has_proper_handedness(self):
        basis=source_basis({'forward':'+X','up':'+Y'})
        np.testing.assert_allclose((basis@np.array([1,0,0,0]))[:3],[1,0,0])
        np.testing.assert_allclose((basis@np.array([0,1,0,0]))[:3],[0,0,1])
        self.assertAlmostEqual(np.linalg.det(basis),1)
        np.testing.assert_allclose((NATIVE_TO_DONOR@np.array([1,2,3,1]))[:3],[-3,-1,2])

    def test_knee_direction_detects_reverse_and_forward(self):
        selected={};worlds={}
        for side in ('Left','Right'):
            for part,position in [('Thigh',[0,1,4]),('Calf',[-1,1,2]),('Foot0',[0,1,0])]:
                key=f'{part}_{side}';selected[key]=key
                worlds[key]=np.eye(4);worlds[key][:3,3]=position
        self.assertTrue(_knee_kind(selected,worlds,np.eye(4)))
        for side in ('Left','Right'): worlds['Calf_'+side][0,3]=1
        self.assertFalse(_knee_kind(selected,worlds,np.eye(4)))

    def test_budget_includes_source_and_prepared_without_material_decoding(self):
        scene={'objects':[{'material':'used','vertices':range(420000)}]}
        with self.assertRaisesRegex(ConversionError,'allocation budget'):
            _preflight(scene,{'used':{'color':[1,1,1]},'unused':{'image':'missing.png'}},ROOT)
        scene['objects'][0]['vertices']=range(3)
        budget=_preflight(scene,{'used':{'color':[1,1,1]},'unused':{'image':'missing.png'}},ROOT)
        self.assertEqual(budget['reserved_bytes'],3*1280+72)

    def test_motion_quaternion_scalar_first_is_identity(self):
        controller={'nodes':[{'name':'hip','parent_indices':[],'child_indices':[], 'data':{}}]}
        motion={'parts':[{'name':'hip','frames':[{'translation':dict(x=1,y=2,z=3),'rotation':dict(x=1,y=0,z=0,w=0)}]}]}
        refs,worlds=controller_standing(controller,motion)
        np.testing.assert_allclose(worlds[0][:3,:3],np.eye(3))
        np.testing.assert_allclose(refs['hip'][:3,3],[-3,-1,2])

    def test_source_pose_preserves_every_joint_segment_length(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            skeleton=json.loads((root/'donor/skeleton.json').read_text())
            controller=json.loads((root/'stock/controller-0.json').read_text())
            references,_=controller_standing(controller,{'parts':[]})
            canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
            table=json.loads((TOOLS/'donor_data/joints/file-v1.json').read_text())
            direct,_,_=map_joints(skeleton,table['aliases'],{})
            original,posed=pose_source(skeleton,select_joints(skeleton,table['aliases'],direct,canonical,{}),canonical,references,np.eye(4),{
                'pose_rotations':{'Torso_Twist':[0,0,math.sin(.15),math.cos(.15)]}})
            moved=False
            for key,joint in skeleton['joints'].items():
                parent=joint['parent']
                if parent is not None:
                    before=np.linalg.norm(original[key][:3,3]-original[parent][:3,3])
                    after=np.linalg.norm(posed[key][:3,3]-posed[parent][:3,3])
                    self.assertAlmostEqual(before,after,places=7)
                moved=moved or np.linalg.norm(posed[key][:3,3]-original[key][:3,3])>1e-4
            self.assertTrue(moved,'Fixture must actually articulate before checking preservation.')

    def test_full_authored_fit_converts_and_preserves_accepted_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            accepted=b'{"accepted":"leave exactly these bytes"}\r\n'
            (root/'project.json').write_bytes(accepted)
            prior=root/'fit/run-001';prior.mkdir(parents=True)
            (prior/'original.json').write_bytes(b'immutable previous generation')
            result=run_donor_fit(request_path)
            self.assertTrue(result['ok'])
            candidate=Path(result['candidate'])
            project=json.loads(candidate.read_text());validate_project(project)
            report=json.loads(Path(result['report']).read_text());_schema(report,'donor-fit-report')
            self.assertEqual(report['counts']['source_triangles'],1)
            # The converter must judge the height by the same limit as the fit did.
            tolerance=json.loads((candidate.parent/'preset.json').read_text())['height_tolerance']
            self.assertEqual([row['height_tolerance'] for row in project['lods']],[tolerance]*2)
            self.assertEqual(set(report['faces']),{'face_0_0'})
            scene=json.loads(Path(result['lods'][0]).read_text())
            self.assertEqual(len(scene['objects'][0]['vertices']),3)
            self.assertGreater(scene['objects'][0]['vertices'][2]['position'][2],0)
            converted=convert(candidate,root/'converted')
            self.assertEqual([row['triangles'] for row in converted['lods']],[1,1])
            self.assertEqual((root/'project.json').read_bytes(),accepted)
            self.assertEqual((prior/'original.json').read_bytes(),b'immutable previous generation')
            with self.assertRaisesRegex(FitError,'new fit run'):
                run_donor_fit(request_path)

    def test_the_hip_stands_over_the_origin_whatever_the_files_origin_is(self):
        for how in ('joints','pivot'):
            with self.subTest(how=how),tempfile.TemporaryDirectory() as temporary:
                root=Path(temporary);request_path,settings=authored_project(root)
                # The hand-made distance model stands at the old origin, so this fit makes its own.
                settings['authored_lod1']=None
                if how=='pivot':
                    settings['pivots']={'Pelvis':[.5,-.25,2.0]}
                save_json(root/'fit.json',settings)
                if how=='joints':
                    imported=json.loads((root/'donor/donor-import.json').read_text())
                    skeleton=json.loads((root/'donor/skeleton.json').read_text())
                    for joint in skeleton['joints'].values():
                        rest=_array(joint['rest']);rest[:2,3]+=[.5,-.25]
                        joint['rest']=rest.ravel().tolist()
                        joint['inverse_bind']=np.linalg.inv(rest).ravel().tolist()
                    imported['skeleton']=save_json(root/'donor/skeleton.json',skeleton)
                    save_json(root/'donor/donor-import.json',imported)
                result=run_donor_fit(request_path)
                controller=json.loads((Path(result['candidate']).parent/'controller-0.json').read_text())
                hip=_array(controller['references']['hip'])
                np.testing.assert_allclose(hip[:2,3],[0,0],atol=1e-9)
                self.assertGreater(hip[2,3],0)

    def test_references_use_the_form_the_game_compares_live_frames_with(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            result=run_donor_fit(request_path)
            project=json.loads(Path(result['candidate']).read_text())
            saved={row['name']:np.array(row['rest']).reshape(4,4) for row in project['rig']['references']}
            axis=np.array(NATIVE_TO_DONOR);inverse_axis=np.linalg.inv(axis)
            for lod in (0,1):
                controller=json.loads((Path(result['candidate']).parent/f'controller-{lod}.json').read_text())
                _,worlds=controller_standing(controller,dict(parts=[]))
                live={node['name'].lower():worlds[index] for index,node in enumerate(controller['nodes'])}
                for control,reference in saved.items():
                    with self.subTest(lod=lod,control=control):
                        # donor_pose() in prepared_models.cpp builds the live frame exactly like this.
                        np.testing.assert_allclose(axis@live[control]@inverse_axis,reference,atol=1e-6)
                        np.testing.assert_allclose(
                            np.array(controller['references'][control]).reshape(4,4),reference,atol=1e-12)
            for bone in project['rig']['bones']:
                # The solver turns a part by live * inverse(reference); standing must not turn it at all.
                rest=np.array(bone['rest']).reshape(4,4)
                turned=(axis@live[bone['control']]@inverse_axis@np.linalg.inv(saved[bone['control']]))[:3,:3]@rest[:3,:3]
                np.testing.assert_allclose(turned,rest[:3,:3],atol=1e-6)
            np.testing.assert_allclose(saved['hip'][:3,:3],np.eye(3),atol=1e-6)
            # A cockpit point one unit ahead of and two above the torso joint, in native axes (-Z forward, +Y up).
            torso=saved['torso'][:3,3]
            np.testing.assert_allclose(point(torso_transform(project),(torso+[1,0,2]).tolist()),[0,2,-1],atol=1e-6)

    def test_retargeted_calves_do_not_tilt_planted_source_feet(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);authored_project(root)
            skeleton=json.loads((root/'donor/skeleton.json').read_text())
            # Source feet follow their calves; only the fitted MW3 hierarchy
            # places them directly under the hip.
            by_name={row['name']:key for key,row in skeleton['joints'].items()}
            for side in ('Left','Right'):
                skeleton['joints'][by_name[f'Foot0_{side}']]['parent']=by_name[f'Calf_{side}']
            canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
            table=json.loads((TOOLS/'donor_data/joints/file-v1.json').read_text())
            controller=json.loads((root/'stock/controller-0.json').read_text())
            references,_=controller_standing(controller,dict(parts=[]))
            direct,_,_=map_joints(skeleton,table['aliases'],{})
            selected=select_joints(skeleton,table['aliases'],direct,canonical,{})
            original,posed=pose_source(skeleton,selected,canonical,references,np.eye(4),{})
            changed=False
            for side in ('Left','Right'):
                foot=selected[f'Foot0_{side}'];calf=selected[f'Calf_{side}']
                np.testing.assert_allclose(posed[foot][:3,:3],original[foot][:3,:3],atol=1e-8)
                changed=changed or np.linalg.norm(posed[calf][:3,:3]-original[calf][:3,:3])>.01
                parent=skeleton['joints'][foot]['parent']
                self.assertAlmostEqual(np.linalg.norm(posed[foot][:3,3]-posed[parent][:3,3]),
                                       np.linalg.norm(original[foot][:3,3]-original[parent][:3,3]),places=7)
            self.assertTrue(changed,'The fixture must actually retarget calves before testing planted feet.')

    def test_arm_stance_uses_elbows_and_native_hand_forward_with_or_without_hands(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);authored_project(root)
            source=json.loads((root/'donor/skeleton.json').read_text())
            canonical=json.loads((TOOLS/'donor_data/joints/canonical-v1.json').read_text())
            table=json.loads((TOOLS/'donor_data/joints/file-v1.json').read_text())
            references,_=controller_standing(json.loads((root/'stock/controller-0.json').read_text()),dict(parts=[]))
            for missing_hands in (False,True):
                skeleton=copy.deepcopy(source)
                if missing_hands:
                    skeleton['joints']={key:row for key,row in skeleton['joints'].items() if not row['name'].startswith('Hand_')}
                direct,_,_=map_joints(skeleton,table['aliases'],{})
                selected=select_joints(skeleton,table['aliases'],direct,canonical,{})
                _,posed=pose_source(skeleton,selected,canonical,references,np.eye(4),{})
                for side,control,upper_control in [('Left','lhand','larm'),('Right','rhand','rarm')]:
                    elbow=posed[selected[f'Forearm_{side}']];shoulder=posed[selected[f'Upperarm_{side}']]
                    upper=elbow[:3,3]-shoulder[:3,3]
                    expected=references[control][:3,3]-references[upper_control][:3,3]
                    np.testing.assert_allclose(upper/np.linalg.norm(upper),expected/np.linalg.norm(expected),atol=1e-7)
                    direction=elbow[:3,0] if missing_hands else posed[selected[f'Hand_{side}']][:3,3]-elbow[:3,3]
                    expected=-references[control][:3,2]
                    np.testing.assert_allclose(direction/np.linalg.norm(direction),expected/np.linalg.norm(expected),atol=1e-7)
                    self.assertEqual(canonical['references'][control],f'Forearm_{side}')

    def test_missing_lower_arms_and_hands_get_usable_nearest_joint_rests(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root,missing_arms=True)
            result=run_donor_fit(request_path)
            project=json.loads(Path(result['candidate']).read_text())
            validate_project(project)
            report=json.loads(Path(result['report']).read_text())
            bones={row['name']:np.asarray(row['rest']).reshape(4,4) for row in project['rig']['bones']}
            notes=[note for note in report['notes'] if note.startswith('The model has no joint for: ')]
            self.assertEqual(len(notes),1)
            # The authored definition has no engine, so its movements can't be checked.
            self.assertEqual(len(report['warnings']),1)
            self.assertIn("its movements don't work",report['warnings'][0])
            for side in ('Left','Right'):
                for part in ('Forearm','Hand'):
                    np.testing.assert_allclose(bones[f'{part}_{side}'][:3,3],bones[f'Upperarm_{side}'][:3,3])
                    self.assertIn(f'{side} {part}'.lower(),notes[0])
            converted=convert(Path(result['candidate']),root/'converted')
            self.assertEqual([row['triangles'] for row in converted['lods']],[1,1])

    def test_reduction_height_drift_refuses_before_publishing_a_candidate(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,settings=authored_project(root)
            settings.pop('authored_lod1')
            settings['lod0_target_triangles']=1
            save_json(root/'fit.json',settings)
            def changed_extrema(scene,*args,**kwargs):
                changed=copy.deepcopy(scene)
                for obj in changed['objects']:
                    for corner in obj['vertices']:corner['position'][2]*=.8
                return changed,dict(source_triangles=1,target_triangles=1,triangles=1,partitions=1,blender=None)
            with mock.patch('donor_fit.reduce_scene',side_effect=changed_extrema),self.assertRaisesRegex(FitError,'Standing height') as error:
                run_donor_fit(request_path)
            self.assertEqual(error.exception.ids,['lod_0'])
            self.assertFalse((root/'fit/run-002').exists())

    def test_unverified_forward_axis_comes_from_the_left_and_right_joints(self):
        def skeleton(left):
            def rest(side):
                matrix=np.eye(4);matrix[:3,3]=np.asarray(left,float)*side+[.3,4,.2]
                return matrix.reshape(-1).tolist()
            return dict(joints=dict(l=dict(rest=rest(1)),r=dict(rest=rest(-1))))
        direct=dict(l='Thigh_Left',r='Thigh_Right')
        unknown=dict(forward='unverified',up='+Y',units=1)
        for left,forward in (([0,0,-1],'+X'),([-1,0,0],'-Z'),([0,0,1],None),([1,0,-1],None),([0,1,0],None),([0,0,0],None)):
            with self.subTest(left=left):
                known=basis_from_sides(unknown,skeleton(left),direct)
                self.assertEqual(known and known['forward'],forward)
        self.assertIsNone(basis_from_sides(unknown,skeleton([0,0,-1]),dict(l='Thigh_Left')))
        with self.assertRaisesRegex(FitError,'Choose the direction'): source_basis(unknown)

    def test_joints_that_contradict_each_other_do_not_decide_the_direction(self):
        unknown=dict(forward='unverified',up='+Y',units=1)
        legs=('Thigh','Calf','Foot0')
        def decide(pairs):
            joints,direct={},{}
            for part,left_minus_right in pairs.items():
                for side,sign in (('Left',.5),('Right',-.5)):
                    rest=np.eye(4);rest[:3,3]=np.asarray(left_minus_right,float)*sign
                    joints[part+side]=dict(rest=rest.reshape(-1).tolist());direct[part+side]=f'{part}_{side}'
            known=basis_from_sides(unknown,dict(joints=joints),direct)
            return known and known['forward']
        narrow_legs={part:[-.2,0,0] for part in legs}
        self.assertEqual(decide({**narrow_legs,'Upperarm':[-2,0,0]}),'-Z')
        # One leg a little ahead of the other is a stance, not a contradiction.
        self.assertEqual(decide({**narrow_legs,'Foot0':[-.2,0,.1]}),'-Z')
        # The arms are ten times as far apart as the legs, and point along another axis.
        self.assertIsNone(decide({**narrow_legs,'Upperarm':[0,0,-2]}))
        self.assertIsNone(decide({**narrow_legs,'Upperarm':[2,0,0]}))

    def test_report_names_an_automatic_distance_target_and_stays_silent_for_a_typed_one(self):
        for typed,chosen,expected in ((None,25000,'25,000 triangles in the far-away model. That is the fewest'),(None,19937,'19,937 triangles in the far-away model. That is the usual'),(1,1,None)):
            with self.subTest(typed=typed,chosen=chosen),tempfile.TemporaryDirectory() as temporary:
                root=Path(temporary);request_path,settings=authored_project(root)
                settings.pop('authored_lod1')
                if typed: settings['lod1_target_triangles']=typed
                save_json(root/'fit.json',settings)
                asked=[]
                def reduced(scene,target,height,*,automatic=False,**kwargs):
                    asked.append((target,automatic))
                    return scene,dict(source_triangles=30000,target_triangles=chosen,triangles=chosen,partitions=1,blender=None)
                with mock.patch('donor_fit.reduce_scene',side_effect=reduced):
                    report=json.loads(Path(run_donor_fit(request_path)['report']).read_text())
                self.assertEqual(asked,[(typed or 19937,typed is None)])
                lines=[line for line in report['notes'] if line.startswith('Studio aimed for')]
                self.assertEqual(len(lines),1 if expected else 0)
                if expected: self.assertIn(expected,lines[0])

    def test_both_lod_reductions_receive_the_owned_fit_staging_directory(self):
        from donor_lod import reduce_scene
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,settings=authored_project(root)
            settings.pop('authored_lod1');settings['lod0_target_triangles']=1
            save_json(root/'fit.json',settings)
            calls=[]
            def checked(scene,target,height,*,blender=None,temporary_root=None,automatic=False):
                self.assertIsNotNone(temporary_root)
                self.assertTrue(temporary_root.is_relative_to(root/'fit'))
                self.assertTrue(temporary_root.is_dir())
                calls.append(temporary_root)
                # Only the distance model's target was left to the fitter.
                self.assertEqual(automatic,len(calls)==2)
                return reduce_scene(scene,target,height,blender=blender,temporary_root=temporary_root)
            with mock.patch('donor_fit.reduce_scene',side_effect=checked):
                result=run_donor_fit(request_path)
            self.assertTrue(result['ok'])
            self.assertEqual(len(calls),2)
            self.assertEqual(calls[0],calls[1])
            self.assertFalse(calls[0].exists())

    def test_view_local_cockpit_eye_is_reported_at_its_fitted_attachment(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            imported=json.loads((root/'donor/donor-import.json').read_text())
            skeleton=json.loads((root/'donor/skeleton.json').read_text())
            parent=next(key for key,row in skeleton['joints'].items() if row['name']=='Torso_Pitch')
            anchor=np.eye(4);anchor[:3,3]=[.6,.2,3.4]
            skeleton['joints']['cockpit_attachment']=dict(name='Cockpit',parent=parent,
                rest=anchor.reshape(-1).tolist(),inverse_bind=np.linalg.inv(anchor).reshape(-1).tolist())
            imported['skeleton']=save_json(root/'donor/skeleton.json',skeleton)
            raw=_build_glb_bytes([dict(name='interior',primitives=[dict(positions=[[0,0,0],[0,1,0],[0,0,1]],
                normals=[[1,0,0]]*3,uvs=[[0,0],[1,0],[0,1]],indices=[0,1,2],material='white')])],
                [dict(name='white',base_color=[.2,.4,.8])])
            size=struct.unpack_from('<I',raw,12)[0]
            document=json.loads(raw[20:20+size]);binary=raw[28+size:]
            index=len(document['nodes'])
            camera_rotation=[math.cos(math.pi/4)*math.sin(.15),math.sin(math.pi/4)*math.sin(.15),
                             math.sin(math.pi/4)*math.cos(.15),math.cos(math.pi/4)*math.cos(.15)]
            document['nodes'].append(dict(name='cockpit_eye',translation=[.1,.9,.2],rotation=camera_rotation))
            document['scenes'][0]['nodes'].append(index)
            mount=len(document['nodes'])
            document['nodes'].append(dict(name='display_mount',translation=[.4,.2,-.3],
                rotation=[0,0,math.sin(math.pi/4),math.cos(math.pi/4)],children=[mount+1,mount+2]))
            document['nodes'].append(dict(name='HUD',translation=[.2,0,0],extras=dict(donorSocketKind='other')))
            document['nodes'].append(dict(name='TargetInfo',translation=[0,.1,0],extras=dict(donorSocketKind='other')))
            document['scenes'][0]['nodes'].append(mount)
            encoded=json.dumps(document).encode();encoded+=b' '*(-len(encoded)%4)
            cockpit=root/'donor/cockpit.glb'
            cockpit.write_bytes(struct.pack('<4sII',b'glTF',2,28+len(encoded)+len(binary))+
                struct.pack('<II',len(encoded),0x4E4F534A)+encoded+
                struct.pack('<II',len(binary),0x004E4942)+binary)
            imported['cockpit']=dict(path=cockpit.name,sha256=hashlib.sha256(cockpit.read_bytes()).hexdigest(),bytes=cockpit.stat().st_size)
            save_json(root/'donor/donor-import.json',imported)
            result=run_donor_fit(request_path)
            report=json.loads(Path(result['report']).read_text())
            eye=json.loads(Path(result['cockpit']).read_text())['markers']['cockpit_eye']
            socket=report['sockets']['cockpit_scene_eye']
            self.assertEqual(socket['kind'],'cockpit-eye')
            self.assertEqual(socket['owner'],'Torso_Pitch')
            np.testing.assert_allclose(socket['position'],eye,atol=1e-8)
            np.testing.assert_allclose(np.asarray(socket['transform']).reshape(4,4)[:3,3],eye,atol=1e-8)
            self.assertGreater(eye[2],.8*report['height'])
            scale=report['height']/4
            inverse_view=_quaternion(camera_rotation,'authored camera')[:3,:3].T
            for key,source_position in [('cockpit_HUD',[.4,.4,-.3]),('cockpit_TargetInfo',[.3,.2,-.3])]:
                attachment=report['sockets'][key]
                self.assertEqual(attachment['owner'],'Torso_Pitch')
                self.assertEqual(attachment['kind'],'other')
                np.testing.assert_allclose(attachment['position'],np.asarray(eye)+inverse_view@(np.asarray(source_position)-[.1,.9,.2])*scale,atol=1e-7)
            self.assertNotIn('cockpit_cockpit_eye',report['sockets'])
            # Sockets are places and directions, so the fit's scale must not be left in them.
            np.testing.assert_allclose(np.asarray(socket['transform']).reshape(4,4)[:3,:3],np.eye(3),atol=1e-7)
            np.testing.assert_allclose(np.asarray(report['cockpit_to_fit']).reshape(4,4)[:3,:3],inverse_view*scale,atol=1e-7)
            fitted_cockpit=json.loads(Path(result['cockpit']).read_text())
            corners=fitted_cockpit['objects'][0]['vertices']
            for corner,position in zip(corners,[[0,0,0],[0,1,0],[0,0,1]]):
                np.testing.assert_allclose(corner['position'],np.asarray(eye)+inverse_view@(np.asarray(position)-[.1,.9,.2])*scale,atol=1e-7)
                np.testing.assert_allclose(corner['normal'],inverse_view@np.array([1,0,0]),atol=1e-7)

    def test_colour_fit_preserves_source_material_metadata_and_surface_colour(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            exterior=root/'donor/exterior.glb'
            before=exterior.read_bytes()
            result=run_donor_fit(request_path)
            candidate=json.loads(Path(result['candidate']).read_text())
            # The file's colour is linear light. These are its sRGB values, worked out by hand.
            np.testing.assert_allclose(candidate['materials']['white']['color'],[.48453,.66519,.90633],atol=1e-4)
            convert(Path(result['candidate']),root/'converted')
            # (124,170,231) as the game's 16-bit red-green-blue pixel.
            pixel=struct.pack('<H',(124>>3)<<11|(170>>2)<<5|231>>3)
            self.assertTrue(next((root/'converted').glob('*-lod0.bwtex')).read_bytes().endswith(pixel))
            self.assertEqual(exterior.read_bytes(),before)

    def test_mismatched_knees_name_compatible_motion_donors(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,settings=authored_project(root,chicken=False)
            settings['compatible_donors']=[dict(name='reverse_match',chicken=True),dict(name='forward_match',chicken=False)]
            save_json(root/'fit.json',settings)
            with self.assertRaises(FitError) as error:
                run_donor_fit(request_path)
            self.assertEqual(error.exception.ids,['Calf_Left','Calf_Right'])
            self.assertIn('reverse_match',error.exception.detail)
            self.assertNotIn('forward_match',error.exception.detail)
            self.assertFalse((root/'fit/run-002').exists())

    def test_changed_import_digest_refuses_without_overwriting_accepted_project(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);request_path,_=authored_project(root)
            (root/'project.json').write_bytes(b'accepted')
            imported=json.loads((root/'donor/donor-import.json').read_text())
            imported['exterior']['sha256']='0'*64
            save_json(root/'donor/donor-import.json',imported)
            with self.assertRaisesRegex(FitError,'Input changed'):
                run_donor_fit(request_path)
            self.assertEqual((root/'project.json').read_bytes(),b'accepted')
            self.assertFalse((root/'fit/run-002').exists())

    def test_unused_material_image_is_never_decoded_by_actual_conversion(self):
        from test_mech_model_converter import fixture
        from PIL import Image
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);project,scene=fixture()
            project['materials']['unused']={'image':'must-not-be-opened.png'}
            save_json(root/'scene.json',scene);save_json(root/'project.json',project)
            with mock.patch.object(Image,'open',side_effect=AssertionError('Unused image was decoded')):
                report=convert(root/'project.json',root/'converted')
            self.assertEqual([row['triangles'] for row in report['lods']],[1,1])


if __name__=='__main__':
    unittest.main()
