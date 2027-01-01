"""Provenance is build-only and cannot disguise unknown payload metadata."""

import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS.parents[2]/"tools/packs")]
from donor_provenance import output_records, role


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


if __name__ == '__main__':
    unittest.main()
