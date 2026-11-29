"""Tests of tools/package/known_files.py: the table kept beside it is what build makes from the cache, every line is
one the kit's reader takes (sha256sum's "<64 hex>  <name>", a relative '/' name), and a release zip is read by its own
version and its folder's files.

    python3 -I tools/package/test_known_files.py
"""
import hashlib
import re
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import known_files  # noqa: E402

CACHE, TABLE = HERE / 'known-files-cache.txt', HERE / 'known-files.txt'


class KnownFiles(unittest.TestCase):
    def test_the_table_is_built_from_the_cache(self):
        self.assertEqual(TABLE.read_text(encoding='utf-8'), known_files.build(CACHE.read_text(encoding='utf-8')))

    def test_every_line_is_a_sum_and_a_relative_name(self):
        pairs = 0
        for n, line in enumerate(TABLE.read_text(encoding='utf-8').splitlines(), 1):
            if line.startswith('#'):
                continue
            m = re.fullmatch(r'([0-9a-f]{64})  (\S.*)', line)
            self.assertTrue(m, f'line {n}: {line}')
            name = m.group(2)
            self.assertFalse(name.startswith('/') or '\\' in name or ':' in name or '..' in name.split('/'), f'line {n}')
            pairs += 1
        self.assertGreater(pairs, 0)

    def test_the_cache_says_how_it_was_fetched(self):
        head = CACHE.read_text(encoding='utf-8').splitlines()[0]
        self.assertRegex(head, r'^# known_files\.py fetch --repo .+ --stem .+ --before \S+$')

    def test_a_zip_by_its_own_version_and_its_folders_files(self):
        self.assertEqual(known_files.asset_version('mw3pm-pm-v1.1.0-win64.zip', ['mw3pm-pm']), (1, 1, 0))
        self.assertEqual(known_files.asset_version('MW3-alone-v1.8.0-win64.zip', ['MW3-alone', 'mw3']), (1, 8, 0))
        self.assertEqual(known_files.asset_version('mw3-v1.0-win64.zip', ['mw3']), (1, 0, 0))
        with tempfile.TemporaryDirectory() as d:
            z = Path(d) / 'Game-v1.0-win64.zip'
            with zipfile.ZipFile(z, 'w') as f:
                f.writestr('Game-v1.0-win64/game.exe', b'program')
                f.writestr('Game-v1.0-win64/assets/a.png', b'art')
            self.assertEqual(sorted(known_files.zip_entries(z)), [
                ('assets/a.png', hashlib.sha256(b'art').hexdigest()), ('game.exe', hashlib.sha256(b'program').hexdigest())])
            with zipfile.ZipFile(z, 'w') as f:
                f.writestr('loose.exe', b'x')
            with self.assertRaisesRegex(RuntimeError, 'not one folder at the top'):
                known_files.zip_entries(z)


if __name__ == '__main__':
    unittest.main()
