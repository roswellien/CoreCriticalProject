"""Provenance is build-only and cannot disguise unknown payload metadata."""

import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS.parents[2]/"tools/packs")]
from donor_provenance import output_records, role, write_provenance


class ProvenanceTests(unittest.TestCase):
    def test_reports_and_unknown_destinations_refuse(self):
        for name in ('payload/cockpit-visual.json', 'payload/cockpit-report.json',
                     'payload/stock-inventory.json', 'payload/surprise.txt', 'build/report.json'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                role(name)

    def test_outputs_bind_every_byte_without_self_digest(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root/'payload').mkdir()
            (root/'payload/LICENSE.txt').write_text('Imported art retains its original rights.')
            (root/'mech-source.json').write_text('{}')
            (root/'donor-provenance.json').write_text('{}')
            before = output_records(root)
            self.assertEqual({r['role'] for r in before.values()}, {'recipe', 'licence'})
            (root/'payload/LICENSE.txt').write_text('Changed rights record')
            self.assertNotEqual(before, output_records(root))

    def test_an_archive_without_its_own_hash_needs_a_hashed_index(self):
        file = dict(path='a.pak', sha256='0'*64, bytes=1)
        member = dict(path='mech.uasset', sha256='1'*64, bytes=1, container='pak_000', index='index')
        imported = dict(identity=dict(game='mw5', build='test', edition=None), tools=[],
                        indices=dict(index=file), members=dict(mech=member))
        summary = dict(containers={}, members={})
        with tempfile.TemporaryDirectory() as temporary, \
                patch('donor_provenance._schema'), patch('donor_provenance.output_records', return_value={}):
            path = write_provenance(Path(temporary), imported, summary, {}, [], '2'*64, {})
            self.assertIn('container_hash_pak_000', json.loads(path.read_text())['omissions'])
            member['index'] = None
            with self.assertRaisesRegex(ValueError, "can't identify source file pak_000"):
                write_provenance(Path(temporary), imported, summary, {}, [], '2'*64, {})


if __name__ == '__main__':
    unittest.main()
