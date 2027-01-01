"""Protected partition checks are independent of Blender's modifier claims."""

import copy
import json
import math
import os
import sys
import tempfile
import unittest
from unittest import mock
from types import SimpleNamespace
from pathlib import Path

import numpy as np

TOOLS=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(TOOLS))
sys.path.insert(0,str(TOOLS.parents[2]/'tools/packs'))
from donor_lod import covers_source,lift_to_ground,minimum_triangles,partitions,reduce_scene,validate_authored_scene,validate_partition
from mech_model_converter.data import ConversionError

# These tests never start Blender, but it must be a plain file: on Linux, python itself is a link.
STAND_IN_BLENDER=Path(__file__).resolve()


def vertex(position,uv=None):
    return dict(position=position,normal=[0,0,1],uv=uv or [position[0],position[1]],weights=[['Pelvis',1.0]])


class DonorLodTests(unittest.TestCase):
    def test_reduction_work_files_stay_in_the_supplied_project_directory(self):
        positions=[[1,0,0],[0,1,0],[-1,0,0],[0,-1,0],[0,0,1],[0,0,-1]]
        faces=[[4,0,1],[4,1,2],[4,2,3],[4,3,0],[5,1,0],[5,2,1],[5,3,2],[5,0,3]]
        scene={'version':1,'objects':[dict(name='closed',material='white',vertices=[
            vertex(positions[index]) for face in faces for index in face])]}
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary)
            seen=[]
            def stop(command,**kwargs):
                source,target=map(Path,command[-2:])
                self.assertTrue(source.is_relative_to(root))
                self.assertTrue(target.is_relative_to(root))
                self.assertTrue(source.is_file())
                seen.append(source)
                raise RuntimeError('owned test stop')
            with mock.patch('donor_lod.subprocess.run',side_effect=stop),self.assertRaisesRegex(RuntimeError,'owned test stop'):
                reduce_scene(scene,7,2,blender=STAND_IN_BLENDER,temporary_root=root)
            self.assertEqual(len(seen),1)
            self.assertEqual(list(root.iterdir()),[])

    def reduce_octahedron(self,move,target=7,automatic=False):
        """Reduce a closed octahedron whose proposal has one of its corners moved."""
        # The proposal drops the first corner. It hardly stands out, so its loss is allowed.
        positions=[[.005,0,0],[0,1,0],[-1,0,0],[0,-1,0],[0,0,1],[0,0,-1]]
        faces=[[4,0,1],[4,1,2],[4,2,3],[4,3,0],[5,1,0],[5,2,1],[5,3,2],[5,0,3]]
        scene={'version':1,'objects':[dict(name='foot',material='white',vertices=[
            vertex(positions[index]) for face in faces for index in face])]}
        def propose(command,**kwargs):
            source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
            for part in document['partitions']:
                part['faces']=[[0,2,3],[0,3,4],[0,4,2],[5,3,2],[5,4,3],[5,2,4]]
                move(part['vertices'])
            document['blender']='authored-proposal'
            target.write_text(json.dumps(document))
            return SimpleNamespace(returncode=0,stderr=b'')
        with mock.patch('donor_lod.subprocess.run',side_effect=propose):
            return reduce_scene(scene,target,2,blender=STAND_IN_BLENDER,automatic=automatic)

    def test_simplified_feet_never_go_below_the_source_ground(self):
        def push_down(vertices):
            lowest=min(vertices,key=lambda item:item['position'][2])
            lowest['position'][2]-=.015
        # The second target is out of reach, so the lowest reachable count is searched instead.
        for target,automatic in ((7,False),(4,True)):
            with self.subTest(target=target):
                output,report=self.reduce_octahedron(push_down,target,automatic)
                heights=[corner['position'][2] for corner in output['objects'][0]['vertices']]
                self.assertEqual(min(heights),-1)
                self.assertEqual((report['triangles'],report['pieces_kept_whole']),(6,0))

    def test_lifting_never_flips_or_flattens_a_face(self):
        corners=[vertex([0,0,-.020]),vertex([1,0,-.005]),vertex([2,0,.005])]
        self.assertIsNone(lift_to_ground(dict(vertices=corners,faces=[[0,1,2]]),0))
        below=[vertex([0,0,-.02]),vertex([1,0,-.02]),vertex([0,0,-.01])]
        self.assertIsNone(lift_to_ground(dict(vertices=below,faces=[[0,1,2]]),0))
        fine=dict(vertices=[vertex([0,0,-.02]),vertex([1,0,0]),vertex([0,1,1])],faces=[[0,1,2]])
        self.assertEqual(lift_to_ground(fine,0)['vertices'][0]['position'],[0,0,0])
        self.assertEqual(fine['vertices'][0]['position'],[0,0,-.02])

    def test_discrete_partition_proposals_fit_the_global_cap(self):
        # A closed octahedron can collapse to a six-face bipyramid. A legal
        # discrete proposal can round an odd local target upward by one face.
        # The dropped first corner hardly stands out, so its loss is allowed.
        positions=[[.005,0,0],[0,1,0],[-1,0,0],[0,-1,0],[0,0,1],[0,0,-1]]
        faces=[[4,0,1],[4,1,2],[4,2,3],[4,3,0],[5,1,0],[5,2,1],[5,3,2],[5,0,3]]
        scene={'version':1,'objects':[dict(name=f'closed_{i}',material='white',vertices=[
            vertex(positions[index]) for face in faces for index in face]) for i in range(2)]}
        def propose(command,**kwargs):
            import json
            source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
            for part in document['partitions']:
                if part['target']<7:
                    # Keep the source positions: only an interior edge and its
                    # two incident triangles disappear, with no new boundary.
                    part['faces']=[[0,2,3],[0,3,4],[0,4,2],[5,3,2],[5,4,3],[5,2,4]]
            document['blender']='authored-discrete-proposal'
            target.write_text(json.dumps(document))
            return SimpleNamespace(returncode=0,stderr=b'')
        with mock.patch('donor_lod.subprocess.run',side_effect=propose):
            output,report=reduce_scene(scene,15,2,blender=STAND_IN_BLENDER)
        self.assertLessEqual(sum(len(obj['vertices'])//3 for obj in output['objects']),15)
        self.assertEqual({obj['name'] for obj in output['objects']},{'closed_0','closed_1'})
        self.assertEqual(report['source_triangles'],16)

    def scene(self):
        return {'version':1,'objects':[{'name':'part','material':'white','vertices':[
            vertex([0,0,0]),vertex([1,0,0]),vertex([1,1,0]),
            vertex([0,0,0]),vertex([1,1,0]),vertex([0,1,0])]}]}

    def test_connected_quad_has_four_protected_edges(self):
        parts=partitions(self.scene())
        self.assertEqual(len(parts),1)
        self.assertEqual(len(parts[0]['boundary']),4)
        validate_partition(parts[0],copy.deepcopy(parts[0]),1)

    def test_boundary_only_quad_cannot_lose_a_face(self):
        part=partitions(self.scene())[0]
        self.assertEqual(minimum_triangles(part),2)
        after=copy.deepcopy(part)
        after['faces'].pop()
        after['boundary']=[[0,1],[1,2],[0,2]]
        with self.assertRaises(ConversionError):
            validate_partition(part,after,1)

    def test_ambiguous_coincident_edge_keeps_every_face_in_protected_islands(self):
        from collections import Counter
        scene={'version':1,'objects':[{'name':'sheets','material':'white','vertices':[
            vertex([0,0,0]),vertex([1,0,0]),vertex([0,1,0]),
            vertex([1,0,0]),vertex([0,0,0]),vertex([0,-1,0]),
            vertex([0,0,0]),vertex([1,0,0]),vertex([0,.5,0])]}]}
        parts=partitions(scene)
        self.assertEqual(len(parts),3)
        self.assertTrue(all(len(part['faces'])==1 and len(part['boundary'])==3 for part in parts))
        before=Counter(tuple(corner['position']) for corner in scene['objects'][0]['vertices'])
        after=Counter(tuple(part['vertices'][index]['position']) for part in parts for face in part['faces'] for index in face)
        self.assertEqual(before,after)
        self.assertEqual(sum(part['protected_junction_faces'] for part in parts),3)

    def test_uv_hard_normal_and_owner_boundaries_cannot_weld(self):
        for attribute,replacement in [('uv',[.2,.3]),('normal',[0,1,0])]:
            scene=self.scene()
            for corner in scene['objects'][0]['vertices'][3:]: corner[attribute]=replacement
            self.assertEqual(len(partitions(scene)),2)
        scene=self.scene();scene['objects'].append(copy.deepcopy(scene['objects'][0]))
        scene['objects'][1]['name']='other_owner'
        self.assertEqual(len(partitions(scene)),2)

    def test_every_protected_delta_refuses(self):
        before=partitions(self.scene())[0]
        for field,value in [('position',[.01,0,0]),('uv',[.01,0]),('normal',[0,1,0]),('weights',[['Torso_Twist',1.]])]:
            after=copy.deepcopy(before);after['vertices'][0][field]=value
            with self.subTest(field=field),self.assertRaises(ConversionError):
                validate_partition(before,after,1)

    def test_boundary_loss_new_boundary_and_identity_changes_refuse(self):
        before=partitions(self.scene())[0]
        for mutation in ('loss','new','owner','material','name'):
            after=copy.deepcopy(before)
            if mutation=='loss': after['boundary'].pop()
            elif mutation=='new': after['boundary'].append([0,2])
            else: after[mutation]='changed'
            with self.subTest(mutation=mutation),self.assertRaises(ConversionError):
                validate_partition(before,after,1)

    def pyramid(self,left=0):
        """A square with a raised middle: four faces, four border edges, one free vertex."""
        border=[[left,0,0],[left+1,0,0],[left+1,1,0],[left,1,0]];middle=[left+.5,.5,.1]
        return [vertex(point) for i in range(4) for point in (border[i],border[(i+1)%4],middle)]

    def test_surface_damage_hidden_from_the_boundary_list_refuses(self):
        before=partitions({'version':1,'objects':[dict(name='part',material='white',vertices=self.pyramid())]})[0]
        validate_partition(before,copy.deepcopy(before),1)
        free=next(i for i,row in enumerate(before['vertices']) if row['position'][2]>0)
        for damage,message in (('removed','hole'),('reversed','inside out'),('moved','outside its source part')):
            after=copy.deepcopy(before)
            if damage=='removed': after['faces'].pop()
            elif damage=='reversed': after['faces'][0].reverse()
            else: after['vertices'][free]['position'][2]=5
            with self.subTest(damage=damage),self.assertRaisesRegex(ConversionError,message):
                validate_partition(before,after,1)

    def test_closed_surface_turned_inside_out_refuses(self):
        points=[[0,0,0],[1,0,0],[0,1,0],[0,0,1]];faces=[[0,2,1],[0,1,3],[1,2,3],[0,3,2]]
        before=partitions({'version':1,'objects':[dict(name='closed',material='white',vertices=[
            vertex(points[i]) for face in faces for i in face])]})[0]
        self.assertEqual(before['boundary'],[])
        after=copy.deepcopy(before)
        for face in after['faces']: face.reverse()
        with self.assertRaisesRegex(ConversionError,'inside out'):
            validate_partition(before,after,1)

    def test_authored_lod_may_reduce_an_earlier_piece(self):
        def scene(first): return {'version':1,'objects':[dict(name='part',material='white',vertices=first+self.pyramid(3))]}
        flat=[vertex(point) for point in ([0,0,0],[1,0,0],[1,1,0],[0,0,0],[1,1,0],[0,1,0])]
        validate_authored_scene(scene(self.pyramid()),scene(flat),1)
        moved=copy.deepcopy(flat)
        for row in moved: row['position'][0]+=.01
        with self.assertRaises(ConversionError):
            validate_authored_scene(scene(self.pyramid()),scene(moved),1)

    def test_piece_that_overshoots_keeps_its_source_faces(self):
        import json
        faces=self.pyramid()
        scene={'version':1,'objects':[dict(name=name,material='white',vertices=copy.deepcopy(faces)) for name in ('good','spike')]}
        def propose(command,**kwargs):
            source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
            for part in document['partitions']:
                middle=next(i for i,row in enumerate(part['vertices']) if row['position'][2]>0)
                if part['name']=='spike':
                    part['vertices'][middle]['position'][2]=5
                else:
                    # Drop the middle: the two faces left span the same four border edges.
                    border=[i for face in part['faces'] for i in face if i!=middle]
                    a,b,c,d=border[0],border[1],border[3],border[5]
                    part['faces']=[[a,b,c],[a,c,d]]
            document['blender']='authored';target.write_text(json.dumps(document))
            return SimpleNamespace(returncode=0,stderr=b'')
        with mock.patch('donor_lod.subprocess.run',side_effect=propose):
            # On a mech this tall the good piece's own middle is too low to count as its top.
            output,report=reduce_scene(scene,7,10,blender=STAND_IN_BLENDER)
        self.assertEqual((report['pieces_kept_whole'],report['triangles']),(1,6))
        self.assertLess(max(row['position'][2] for obj in output['objects'] for row in obj['vertices']),1)

    def raised_middles(self,names):
        return {'version':1,'objects':[dict(name=name,material='white',vertices=self.pyramid(index*3))
                                       for index,name in enumerate(names)]}

    def propose_flat(self,damage=None):
        """Stands in for Blender: drops each raised middle, and can spoil the piece called 'spoiled'."""
        import json
        def run(command,**kwargs):
            source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
            for part in document['partitions']:
                middle=next(i for i,row in enumerate(part['vertices']) if row['position'][2]>0)
                if part['target']>=len(part['faces']): continue
                border=[i for face in part['faces'] for i in face if i!=middle]
                part['faces']=[[border[0],border[1],border[3]],[border[0],border[3],border[5]]]
                if damage and part['name']=='spoiled': damage(part)
            document['blender']='authored';target.write_text(json.dumps(document))
            return SimpleNamespace(returncode=0,stderr=b'')
        return mock.patch('donor_lod.subprocess.run',side_effect=run)

    def test_automatic_target_rises_to_the_lowest_reachable_count_and_a_typed_one_refuses(self):
        scene=self.raised_middles(('a','b','c'))
        # Blender turns one piece over, so only the other two can lose their faces.
        def spoil(part): part['faces']=[list(reversed(face)) for face in part['faces']]
        with self.propose_flat(spoil):
            scene['objects'][2]['name']='spoiled'
            output,report=reduce_scene(scene,5,10,blender=STAND_IN_BLENDER,automatic=True)
            self.assertEqual((report['target_triangles'],report['triangles'],report['pieces_kept_whole']),(8,8,1))
            spoiled=next(obj for obj in output['objects'] if obj['name']=='spoiled')
            self.assertEqual(len(spoiled['vertices'])//3,4)
            for target in (5,7):
                with self.subTest(target=target),self.assertRaisesRegex(ConversionError,'Set the target to 8 or more'):
                    reduce_scene(scene,target,10,blender=STAND_IN_BLENDER)
            # The number in the refusal has to work when a person types it.
            _,typed=reduce_scene(scene,8,10,blender=STAND_IN_BLENDER)
            self.assertEqual((typed['target_triangles'],typed['triangles']),(8,8))

    def test_automatic_target_never_exceeds_the_full_model_or_replaces_a_reachable_one(self):
        scene=self.raised_middles(('spoiled',))
        with self.propose_flat(lambda part: part.update(refused='authored failure')):
            _,report=reduce_scene(scene,1,10,blender=STAND_IN_BLENDER,automatic=True)
        self.assertEqual((report['target_triangles'],report['triangles']),(4,4))
        scene=self.raised_middles(('a','b'))
        with self.propose_flat():
            _,report=reduce_scene(scene,7,10,blender=STAND_IN_BLENDER,automatic=True)
        self.assertEqual(report['target_triangles'],7)
        self.assertLessEqual(report['triangles'],7)

    def test_lowest_reachable_count_keeps_the_standing_height(self):
        scene=self.raised_middles(('a','b'))
        # The first middle is too low to miss; the second is the top of the mech.
        for obj,top in zip(scene['objects'],(.004,1)):
            for row in obj['vertices']:
                if row['position'][2]>0: row['position'][2]=top
        with self.propose_flat():
            output,report=reduce_scene(scene,1,1,blender=STAND_IN_BLENDER,automatic=True)
        self.assertEqual(report['triangles'],6)
        self.assertEqual(max(row['position'][2] for obj in output['objects'] for row in obj['vertices']),1)

    def test_reachable_target_keeps_the_standing_height(self):
        scene=self.raised_middles(('a','b'))
        # The first middle is too low to miss; the second is the top of the mech.
        for obj,top in zip(scene['objects'],(.004,1)):
            for row in obj['vertices']:
                if row['position'][2]>0: row['position'][2]=top
        for automatic in (True,False):
            with self.subTest(automatic=automatic),self.propose_flat():
                output,report=reduce_scene(scene,7,1,blender=STAND_IN_BLENDER,automatic=automatic)
                self.assertEqual((report['target_triangles'],report['triangles'],report['pieces_kept_whole']),(7,6,1))
                self.assertEqual(max(row['position'][2] for obj in output['objects'] for row in obj['vertices']),1)

    def tube(self,sides=12,aside=0):
        """A thin wall around a tube one unit wide: three rings, the outer two are its borders."""
        ring=lambda height:[[.5*math.cos(2*math.pi*i/sides),.5*math.sin(2*math.pi*i/sides),height] for i in range(sides)]
        # Lying down diagonally, so that only its own axes tell how thick it is.
        turned=lambda p:[(p[0]-p[2])*math.sqrt(.5),p[1]+aside,(p[0]+p[2])*math.sqrt(.5)+3]
        rings=[[turned(point) for point in ring(height)] for height in (-2,0,2)]
        corners=[]
        for low,high in zip(rings,rings[1:]):
            for i in range(sides):
                j=(i+1)%sides
                corners+=[low[i],low[j],high[j],low[i],high[j],high[i]]
        return dict(name='tube',material='white',vertices=[vertex(point) for point in corners])

    def simplified_tube(self,part,pinched,sides=12):
        """Drop the middle ring, or pull it together into one point as Blender did to knee guards."""
        part=copy.deepcopy(part)
        protected={index for edge in part['boundary'] for index in edge}
        inner=[index for index in range(len(part['vertices'])) if index not in protected]
        self.assertEqual(len(inner),sides)
        place=lambda index:np.array(part['vertices'][index]['position'])
        if pinched:
            middle=inner[0]
            part['vertices'][middle]['position']=np.mean([place(index) for index in inner],axis=0).tolist()
            part['faces']=[[middle if index in inner else index for index in face] for face in part['faces']]
            part['faces']=[face for face in part['faces'] if len(set(face))==3]
            return part
        # The far border continues where the near one points, so each inner corner slides along.
        faces=[face for face in part['faces'] if not set(face)<=set(inner)]
        end=max(protected,key=lambda index:np.dot(place(index),[-1,0,1]))
        far={index for index in protected if np.dot(place(index)-place(end),[-1,0,1])>-.5}
        slide={index:min(far,key=lambda other:np.linalg.norm(np.cross(place(other)-place(index),[-1,0,1]))) for index in inner}
        faces=[[slide.get(index,index) for index in face] for face in faces]
        part['faces']=[face for face in faces if len(set(face))==3]
        return part

    def test_a_tube_that_loses_its_middle_is_refused_and_a_plain_one_is_accepted(self):
        before=partitions({'version':1,'objects':[self.tube()]})[0]
        pinched,plain=self.simplified_tube(before,True),self.simplified_tube(before,False)
        # Both are intact surfaces with the same borders: only the old surface tells them apart.
        for after in (pinched,plain):
            self.assertEqual(len(after['faces']),24)
            validate_partition(before,after,100)
        # On a mech 60 units high the pinched wall is .5 units away, which is less than 1%.
        for height in (10,60):
            with self.subTest(height=height):
                self.assertFalse(covers_source(before,pinched,height))
                self.assertTrue(covers_source(before,plain,height))
        # On a mech 200 units high the same loss is too small to see.
        self.assertTrue(covers_source(before,pinched,200))

    def test_a_big_face_that_moved_between_its_corners_is_refused(self):
        places=[[0,0,0],[1,0,1],[1,1,0],[0,1,1]]
        def sheet(faces): return partitions({'version':1,'objects':[dict(name='sheet',material='white',
            vertices=[vertex(places[index]) for face in faces for index in face])]})[0]
        ridge,valley=sheet([[0,1,2],[0,2,3]]),sheet([[0,1,3],[1,2,3]])
        validate_partition(ridge,valley,10)
        self.assertTrue(covers_source(ridge,ridge,10))
        self.assertFalse(covers_source(ridge,valley,10))

    def test_a_pinched_tube_keeps_a_fuller_size_and_a_flat_piece_still_shrinks(self):
        # The flat piece's corners lie at the height of its border, so nothing of it is lost.
        flat=dict(name='flat',material='white',vertices=self.pyramid(4))
        for row in flat['vertices']: row['position'][2]=3
        scene={'version':1,'objects':[self.tube(),flat]}
        for fuller_works,triangles,whole in ((True,26,0),(False,50,1)):
            def propose(command,**kwargs):
                source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
                for part in document['partitions']:
                    smallest=part['target']<=minimum_triangles(part)
                    if part['name']=='tube':
                        part.update(self.simplified_tube(part,pinched=smallest or not fuller_works))
                    elif smallest:
                        protected={index for edge in part['boundary'] for index in edge}
                        border=[index for face in part['faces'] for index in face if index in protected]
                        part['faces']=[[border[0],border[1],border[3]],[border[0],border[3],border[5]]]
                document['blender']='authored';target.write_text(json.dumps(document))
                return SimpleNamespace(returncode=0,stderr=b'')
            with self.subTest(fuller_works=fuller_works),mock.patch('donor_lod.subprocess.run',side_effect=propose):
                output,report=reduce_scene(scene,1,10,blender=STAND_IN_BLENDER,automatic=True)
                self.assertEqual((report['triangles'],report['pieces_kept_whole'],report['pieces_kept_fuller']),(triangles,whole,1))
                flat_after=next(obj for obj in output['objects'] if obj['name']=='flat')
                self.assertEqual(len(flat_after['vertices'])//3,2)

    def test_a_target_within_reach_does_not_excuse_a_pinched_tube(self):
        plain=dict(self.tube(aside=4),name='plain')
        scene={'version':1,'objects':[self.tube(),plain]}
        def propose(command,**kwargs):
            source,target=map(Path,command[-2:]);document=json.loads(source.read_text())
            document['partitions']=[self.simplified_tube(part,pinched=part['name']=='tube') for part in document['partitions']]
            document['blender']='authored';target.write_text(json.dumps(document))
            return SimpleNamespace(returncode=0,stderr=b'')
        with mock.patch('donor_lod.subprocess.run',side_effect=propose) as blender:
            _,report=reduce_scene(scene,95,10,blender=STAND_IN_BLENDER)
        self.assertEqual(blender.call_count,1)
        self.assertEqual((report['triangles'],report['pieces_kept_whole'],report['pieces_kept_fuller']),(72,1,1))

    def test_closed_pieces_are_only_compared_with_pieces_in_the_same_place(self):
        points=[[0,0,0],[1,0,0],[0,1,0],[0,0,1]];faces=[[0,2,1],[0,1,3],[1,2,3],[0,3,2]];count=40
        scene={'version':1,'objects':[dict(name='bolts',material='white',vertices=[
            vertex([points[i][0]+place*3,points[i][1],points[i][2]]) for place in range(count) for face in faces for i in face])]}
        changed=copy.deepcopy(scene)
        for row in changed['objects'][0]['vertices'][-12:]: row['position'][0]+=50
        with mock.patch('donor_lod.validate_partition',wraps=validate_partition) as check:
            validate_authored_scene(scene,scene,1)
            self.assertEqual(check.call_count,count)
            check.reset_mock()
            with self.assertRaisesRegex(ConversionError,'no matching piece'):
                validate_authored_scene(scene,changed,1)
            self.assertEqual(check.call_count,count-1)

    def test_no_blender_needed_for_already_small_lod(self):
        scene=self.scene();result,report=reduce_scene(scene,2,1)
        self.assertIs(result,scene)
        self.assertEqual(report['triangles'],2)

    def test_reduction_requires_machine_blender(self):
        with self.assertRaisesRegex(ConversionError,'Set Blender'):
            reduce_scene(self.scene(),1,1)

    @unittest.skipUnless(os.environ.get('DONOR_TEST_BLENDER'),'Set DONOR_TEST_BLENDER for CPU background modifier qualification.')
    def test_blender_collapse_qualifies_protected_planar_grid(self):
        vertices=[]
        size=10
        for y in range(size):
            for x in range(size):
                a,b,c,d=([x,y,0],[x+1,y,0],[x+1,y+1,0],[x,y+1,0])
                vertices.extend(vertex(position) for position in (a,b,c,a,c,d))
        scene={'version':1,'objects':[{'name':'grid','material':'white','vertices':vertices}]}
        output,report=reduce_scene(scene,120,1,blender=Path(os.environ['DONOR_TEST_BLENDER']))
        self.assertLessEqual(sum(len(obj['vertices'])//3 for obj in output['objects']),120)
        self.assertEqual(report['blender'].split()[0],'5.2.2')

    @unittest.skipUnless(os.environ.get('DONOR_TEST_BLENDER'),'Set DONOR_TEST_BLENDER for the automatic target.')
    def test_blender_automatic_target_is_the_number_a_person_can_type(self):
        vertices=[]
        for y in range(10):
            for x in range(10):
                for a,b in ((x,y),(x+1,y),(x+1,y+1),(x,y),(x+1,y+1),(x,y+1)):
                    vertices.append(dict(position=[a,b,0],uv=[a/10,b/10],normal=[0,0,1],weights=[['Pelvis',1.0]]))
        scene={'version':1,'objects':[{'name':'flat','material':'white','vertices':vertices}]}
        blender=Path(os.environ['DONOR_TEST_BLENDER'])
        _,automatic=reduce_scene(scene,5,10,blender=blender,automatic=True)
        lowest=automatic['target_triangles']
        # Forty protected border corners need at least 38 triangles.
        self.assertTrue(38<=lowest<200,lowest)
        with self.assertRaisesRegex(ConversionError,f'Set the target to {lowest} or more'):
            reduce_scene(scene,lowest-1,10,blender=blender)
        _,typed=reduce_scene(scene,lowest,10,blender=blender)
        self.assertLessEqual(typed['triangles'],lowest)

    @unittest.skipUnless(os.environ.get('DONOR_TEST_BLENDER'),'Set DONOR_TEST_BLENDER for curved normal qualification.')
    def test_blender_curved_grid_preserves_supplied_boundary_normals(self):
        vertices=[]
        for y in range(10):
            for x in range(10):
                for a,b in ((x,y),(x+1,y),(x+1,y+1),(x,y),(x+1,y+1),(x,y+1)):
                    normal=[-.04*a,-.04*b,1.0]
                    length=math.sqrt(sum(value*value for value in normal))
                    vertices.append(dict(position=[a,b,.02*(a*a+b*b)],
                                         uv=[a/10,b/10],normal=[value/length for value in normal],
                                         weights=[['Pelvis',1.0]]))
        scene={'version':1,'objects':[{'name':'curved','material':'white','vertices':vertices}]}
        output,report=reduce_scene(scene,120,10,blender=Path(os.environ['DONOR_TEST_BLENDER']))
        self.assertLessEqual(sum(len(obj['vertices'])//3 for obj in output['objects']),120)
        self.assertEqual(report['blender'].split()[0],'5.2.2')


if __name__=='__main__': unittest.main()
