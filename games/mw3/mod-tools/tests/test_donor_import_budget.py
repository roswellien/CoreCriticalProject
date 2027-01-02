"""Import views avoid eager attribute arrays without weakening converter budgets."""

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(TOOLS))
from mech_model_converter.data import Budget,ConversionError,MAX_ALLOCATION_BYTES
from mech_model_converter.glb import AccessorRows,Glb
from donor_file_import import _build_glb_bytes,import_donor_file


class DonorImportBudgetTests(unittest.TestCase):
    def glb(self,root,count=1000):
        binary=struct.pack('<3f',1,2,3)*count
        doc={'asset':{'version':'2.0'},'buffers':[{'byteLength':len(binary)}],
             'bufferViews':[{'buffer':0,'byteOffset':0,'byteLength':len(binary)}],
             'accessors':[{'bufferView':0,'componentType':5126,'count':count,'type':'VEC3'}]}
        encoded=json.dumps(doc).encode();encoded+=b' '*((-len(encoded))%4)
        path=root/'attributes.glb'
        path.write_bytes(struct.pack('<4sII',b'glTF',2,28+len(encoded)+len(binary))+
                         struct.pack('<II',len(encoded),0x4E4F534A)+encoded+
                         struct.pack('<II',len(binary),0x004E4942)+binary)
        return path

    def test_import_reads_binary_view_when_eager_row_array_would_exceed_budget(self):
        with tempfile.TemporaryDirectory() as temporary:
            path=self.glb(Path(temporary))
            budget=Budget();budget.allocate(MAX_ALLOCATION_BYTES-100000,'other retained source')
            reader=Glb(path,budget,lazy_accessors=True)
            rows=reader.accessor(0,'VEC3')
            self.assertIsInstance(rows,AccessorRows)
            self.assertEqual(rows[0],[1,2,3]);self.assertEqual(rows[-1],[1,2,3])
            self.assertLess(budget.allocated,MAX_ALLOCATION_BYTES)
            eager=Budget();eager.allocate(MAX_ALLOCATION_BYTES-100000,'other retained source')
            with self.assertRaisesRegex(ConversionError,'allocation budget'):
                Glb(path,eager).accessor(0,'VEC3')

    def test_lazy_view_rejects_nonfinite_values_and_invalid_indices(self):
        rows=AccessorRows(memoryview(struct.pack('<f',float('nan'))),0,4,1,'<f',None)
        with self.assertRaisesRegex(ConversionError,'nonfinite'): rows[0]
        with self.assertRaises(IndexError): rows[1]

    def test_unchanged_converter_limit_still_refuses_large_corner_payload(self):
        budget=Budget()
        budget.corners(420000,'source')
        with self.assertRaisesRegex(ConversionError,'allocation budget'):
            budget.corners(420000,'prepared','prepared')

    def test_full_import_preserves_surface_at_the_same_cap_that_refuses_eager_arrays(self):
        class RetainedSourceBudget(Budget):
            def __init__(self):
                super().__init__()
                # Model other retained source allocations in the same import.
                # Both paths receive exactly the same remaining byte allowance.
                self.allocate(MAX_ALLOCATION_BYTES-250000,'retained source')
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);path=root/'source.glb'
            positions=[[0,0,0],[0,1,0],[0,0,4]]+[[0,0,0]]*997
            path.write_bytes(_build_glb_bytes([dict(name='surface',primitives=[dict(
                positions=positions,normals=[[1,0,0]]*1000,uvs=[[0,0]]*1000,
                indices=[0,1,2],material='white')])],[dict(name='white',base_color=[1,1,1])]))
            with self.assertRaisesRegex(ConversionError,'allocation budget'):
                Glb(path,RetainedSourceBudget()).scene()
            with mock.patch('donor_file_import.Budget',RetainedSourceBudget):
                result=import_donor_file(path,root/'import-001')
            self.assertTrue(result['ok'])
            document=json.loads(Path(result['import']).read_text())
            preview=json.loads((root/'import-001'/document['preview']['path']).read_text())
            corners=[corner for obj in preview['objects'] for corner in obj['vertices']]
            self.assertEqual(len(corners),3)
            self.assertEqual([corner['position'] for corner in corners],positions[:3])
            # The saved neutral source still has all attributes and every source
            # face, rather than replacing it with a smaller, fabricated preview.
            source=Glb(Path(result['exterior']),lazy_accessors=True)
            self.assertEqual(source.doc['accessors'][0]['count'],1000)
            self.assertEqual(len(source.scene()['objects'][0]['vertices']),3)


if __name__=='__main__': unittest.main()
