"""Headless bridge guard, stable refusals and pending-project preservation."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

TOOLS=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(TOOLS))
sys.path.insert(0,str(TOOLS.parents[2]/'tools/packs'))
from donor_fit import FitError, _fit_controller
from donor_fit import controller_standing
import numpy as np
import studio_bridge_donor


class DonorFitBridgeTests(unittest.TestCase):
    def test_invalid_context_ids_use_a_schema_valid_operation_id(self):
        with tempfile.TemporaryDirectory() as temporary:
            request=Path(temporary)/'request.json';request.write_text('{}')
            fitter=SimpleNamespace(run_donor_fit=mock.Mock(side_effect=FitError('LOD 0','Set an explicit triangle target.')))
            with mock.patch.object(studio_bridge_donor,'ENABLED',True),\
                    mock.patch.object(studio_bridge_donor,'_load_fixed_sibling',return_value=fitter):
                payload=studio_bridge_donor.dispatch(SimpleNamespace(command='donor-fit',request=request,blender=None))
            self.assertEqual(payload['ids'],['donor-fit'])
            self.assertEqual(payload['context'],'LOD 0')

    def test_refusals_keep_specific_ids_or_a_stable_fallback(self):
        with tempfile.TemporaryDirectory() as temporary:
            request=Path(temporary)/'request.json';request.write_text('{}')
            for context,ids,expected in [('partition_0_4',None,['partition_0_4']),
                                         ('lod target',None,['donor-fit']),
                                         ('knees',['Calf_Left','Calf_Right'],['Calf_Left','Calf_Right'])]:
                error=ValueError('Refuse this target without changing any files.')
                error.context=context
                if ids is not None:error.ids=ids
                fitter=SimpleNamespace(run_donor_fit=mock.Mock(side_effect=error))
                with self.subTest(context=context),mock.patch.object(studio_bridge_donor,'ENABLED',True),\
                        mock.patch.object(studio_bridge_donor,'_load_fixed_sibling',return_value=fitter):
                    payload=studio_bridge_donor.dispatch(SimpleNamespace(command='donor-fit',request=request,blender=None))
                self.assertFalse(payload['ok'])
                self.assertEqual(payload['ids'],expected)
                self.assertEqual(payload['context'],context)
                self.assertIn('Refuse this target',payload['message'])

    def test_default_off_does_not_read_request_or_create_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary)
            env=dict(os.environ);env.pop('CORE_CRITICAL_STUDIO_DONOR_IMPORT',None)
            result=subprocess.run([sys.executable,'-I','-B',str(TOOLS/'studio_bridge.py'),'donor-fit',
                                   '--request',str(root/'missing.json')],cwd=root,env=env,capture_output=True,text=True,timeout=15)
            payload=json.loads(result.stdout)
            self.assertEqual(result.returncode,1)
            self.assertIn('disabled',payload['message'])
            self.assertEqual(list(root.iterdir()),[])

    def controller(self,lod):
        nodes=[]
        for name,parent in [('root',None),('body',0),('hip',1),(f'hip_draw_{lod}',2),('firepoint01',2)]:
            index=len(nodes)
            nodes.append(dict(name=name,parent_indices=[] if parent is None else [parent],child_indices=[],
                              model_index=0 if index==3 else None,data={}))
            if parent is not None: nodes[parent]['child_indices'].append(index)
        return dict(nodes=nodes,models=[{}],controls=['hip'],emitters=['firepoint01'])

    def test_constructor_roots_derive_independent_lod_drawables(self):
        outputs=[]
        for lod in (0,1):
            controller=self.controller(lod)
            fitted,controls,emitters,visibility=_fit_controller(controller,{i:np.eye(4) for i in range(5)}, {'hip':np.eye(4)},lod)
            self.assertEqual(visibility['hip'],f'hip_draw_{lod}')
            self.assertIn('firepoint01',controls)
            self.assertNotIn('firepoint01',emitters)
            self.assertEqual(controller['nodes'][2]['data'],{})
            outputs.append(visibility)
        self.assertNotEqual(outputs[0],outputs[1])

    def test_reference_outside_surviving_subtree_refuses(self):
        controller=self.controller(1)
        controller['nodes'][1]['name']='hip'
        controller['nodes'][2]['name']='survivor'
        with self.assertRaisesRegex(ValueError,'outside the surviving'):
            _fit_controller(controller,{i:np.eye(4) for i in range(5)},{'hip':np.eye(4)},1)

    def test_missing_constructor_control_refuses_with_its_lod_context(self):
        for lod in (0,1):
            controller=self.controller(lod)
            controller['nodes'][2]['name']='unmapped_hip'
            with self.subTest(lod=lod),self.assertRaisesRegex(ValueError,f'LOD {lod}.*reference'):
                _fit_controller(controller,{i:np.eye(4) for i in range(5)},{'hip':np.eye(4)},lod)

    def test_duplicated_native_control_cannot_produce_standing_references(self):
        controller=self.controller(0)
        controller['nodes'][3]['name']='HIP'
        with self.assertRaisesRegex(ValueError,'Duplicate native node names'):
            controller_standing(controller,{'parts':[]})


if __name__=='__main__': unittest.main()
