"""Tests of tools/package/old_names.py --check: every line checked on each platform the folder holds, a program with
no file here skipped and said.

    python3 -I tools/package/test_old_names.py
"""
import contextlib
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import old_names  # noqa: E402


def release(folder, names):
    """`names` as files, their old-name copies made and SHA256SUMS written (as a release run does)."""
    for n in names:
        (folder / n).write_bytes(n.encode())
    with contextlib.redirect_stdout(io.StringIO()):
        sys.argv = ['old_names.py', str(folder)]
        old_names.main()
    lines = [f'{old_names.digest(p)}  {p.name}' for p in sorted(folder.iterdir()) if p.name != 'SHA256SUMS']
    (folder / 'SHA256SUMS').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def check(folder):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        ok = old_names.check(folder)
    return ok, out.getvalue()


WINDOWS = ['Mech3-v1.9.0-win64.zip', 'Mech3-Setup-v1.9.0.exe', 'Mech3-PM-v1.5.0-win64.zip',
           'Mech3-PM-Setup-v1.5.0.exe']


class OldNamesCheck(unittest.TestCase):
    def test_a_whole_windows_folder_passes_and_says_the_program_it_skipped(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, WINDOWS)
            ok, said = check(folder)
            self.assertTrue(ok, said)
            self.assertIn('skipped Mech1-Remake-v MW1-Remake-mw1-v -win64.zip: no Mech1-Remake file here', said)
            self.assertIn('skipped Mech1-Remake-Setup-v MW1-Remake-Setup-mw1-v .exe: no Mech1-Remake file here', said)
            self.assertIn('skipped Mech3-PM-v PM-Rebuild-pm-v -x86_64.AppImage: no linux file here', said)
            self.assertNotIn('skipped Mech3-PM-Setup-v', said)

    def test_a_present_programs_missing_kind_is_caught(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, [n for n in WINDOWS if n != 'Mech3-PM-Setup-v1.5.0.exe'])  # PM's zip, not its Setup
            ok, said = check(folder)
            self.assertFalse(ok)
            self.assertIn('no file named Mech3-PM-Setup-v*.exe', said)
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, [n for n in WINDOWS if n != 'Mech3-Setup-v1.9.0.exe'])  # MW3's zip, not its Setup
            ok, said = check(folder)
            self.assertFalse(ok)
            self.assertIn('no file named Mech3-Setup-v*.exe', said)
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, ['Mech3-v1.9.0-win64.zip', 'Mech3-PM-v1.5.0-win64.zip'])  # no Setup at all
            ok, said = check(folder)
            self.assertFalse(ok)
            self.assertIn('no file named Mech3-PM-Setup-v*.exe', said)

    def test_a_remake_alone_folder_skips_mw3_and_pm(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, ['Mech1-Remake-v1.3.0-win64.zip', 'Mech1-Remake-Setup-v1.3.0.exe'])
            ok, said = check(folder)
            self.assertTrue(ok, said)
            self.assertIn('skipped Mech3-Setup-v MW3-alone-Setup-v .exe: no Mech3 file here', said)
            self.assertIn('no Mech3-PM file here', said)

    def test_each_kind_of_mech3_file_takes_its_own_line(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            names = ['Mech3-v1.9.0-win64.zip', 'Mech3-Setup-v1.9.0.exe', 'Mech3-v1.9.0-x86_64.AppImage',
                     'Mech3-PM-v1.5.0-win64.zip', 'Mech3-PM-Setup-v1.5.0.exe']
            release(folder, names)
            made = sorted(p.name for p in folder.iterdir() if p.name not in names and p.name != 'SHA256SUMS')
            self.assertEqual(made, ['MW3-alone-Setup-v1.9.0.exe', 'MW3-alone-v1.9.0-win64.zip',
                                    'MW3-alone-v1.9.0-x86_64.AppImage', 'PM-Rebuild-Setup-pm-v1.5.0.exe',
                                    'mw3pm-pm-v1.5.0-win64.zip'])

    def test_the_command_line_check(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            release(folder, WINDOWS[:2])
            r = subprocess.run([sys.executable, '-I', str(HERE / 'old_names.py'), '--check', d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)
            (folder / 'MW3-alone-Setup-v1.9.0.exe').unlink()
            r = subprocess.run([sys.executable, '-I', str(HERE / 'old_names.py'), '--check', d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1, r.stdout)
            self.assertIn('MW3-alone-Setup-v1.9.0.exe is missing', r.stdout)


if __name__ == '__main__':
    unittest.main()
