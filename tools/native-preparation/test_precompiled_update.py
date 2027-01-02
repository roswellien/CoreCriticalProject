"""Verify package closure and original separation using authored file fixtures."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import build_precompiled_update
from build_precompiled_update import package, pin


class PrecompiledUpdateTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='mw34-precompiled-package-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / 'private.pem').write_bytes(b'authored signing fixture')
        self.runtime = self.root / 'runtime'; self.runtime.mkdir()
        host = self.runtime / 'host.exe'; host.write_bytes(b'authored host; never executed')
        (self.runtime / 'runtime.json').write_text(json.dumps(dict(
            precompiled_runtime_version=1, files={'host.exe': pin(host)})))
        self.game = self.root / 'game'; self.game.mkdir()
        (self.game / 'MECH3.EXE').write_bytes(b'authored original; never executed')
        self.preparer = self.root / 'copy.exe'; self.preparer.write_bytes(b'authored copy tool fixture')
        self.verifier = self.root / 'LauncherChecks.exe'
        self.verifier.write_bytes(b'authored verifier fixture; never executed')

    def _make_schema2_runtime(self, name='mw3-re-runtime', *, version='1.2.3',
                              version_bytes=None, engine='mw3-re',
                              include_explosions=True, include_version_file=True,
                              capabilities=None):
        root = self.root / name
        root.mkdir()
        payloads = {
            'bin/mw3.exe': b'authored mw3-re fixture; never executed',
            'profile.json': b'{"schema_version":1,"engine":"mw3-re"}\n',
            'resources/stock-headlights.bin': b'MWHDLT1\0fixture',
        }
        if include_version_file:
            payloads['metadata/runtime-version.txt'] = (
                version.encode('ascii') if version_bytes is None else version_bytes
            )
        if include_explosions:
            for relative in sorted(build_precompiled_update._EXPLOSION_RESOURCES):
                payloads[relative] = ('authored-' + relative).encode('ascii')
        pins = {}
        for relative, data in payloads.items():
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            pins[relative] = pin(path)
        roles = dict(executable='bin/mw3.exe', profile='profile.json')
        caps = (
            {'controller-profile': [1], 'enhanced-explosions': [1]}
            if capabilities is None
            else capabilities
        )
        descriptor = dict(
            schema_version=2,
            engine=engine,
            roles=roles,
            dependencies=sorted(set(pins) - set(roles.values())),
            files=pins,
            provenance=dict(source_commit='a' * 40, build_id='mw3-re-fixture', builder='mw3-re-recipe-v1'),
            capabilities=caps,
        )
        (root / 'runtime.json').write_text(json.dumps(descriptor), encoding='utf-8')
        return root, descriptor

    def _mock_subprocess_ok(self, command, **kwargs):
        return subprocess.CompletedProcess(command, 0, stdout='ok\n', stderr='')

    def build(self, output=None):
        return package(self.runtime, self.preparer, self.game, output or self.root / 'update',
                       '1.2.3', 1, self.root / 'private.pem', 'fixture')

    def test_signing_key_cannot_be_packaged(self):
        alias = self.root / 'alias.pem'
        alias.hardlink_to(self.runtime / 'host.exe')
        with patch('build_precompiled_update.subprocess.run') as sign:
            for key in (self.runtime / 'host.exe', self.preparer, alias):
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'Private signing key overlaps an archive input'):
                    package(self.runtime, self.preparer, self.game, self.root / 'update', '1.2.3', 1, key, 'fixture')
            sign.assert_not_called()
        self.assertFalse((self.root / 'update').exists())

    def test_excessive_sequence(self):
        with patch('build_precompiled_update.subprocess.run') as sign:
            with self.assertRaisesRegex(ValueError, 'Sequence must be a positive signed 64-bit integer'):
                package(self.runtime, self.preparer, self.game, self.root / 'update', '1.2.3', 1 << 63, self.root / 'private.pem', 'fixture')
            sign.assert_not_called()

    def test_complete_precompiled_archive_uses_existing_protocol(self):
        with patch('build_precompiled_update.subprocess.run') as sign:
            receipt = self.build()
        self.assertFalse(receipt['generation_required'])
        self.assertEqual(receipt['original_images_included'], 0)
        manifest = json.loads((self.root / 'update/manifest.json').read_text())
        self.assertEqual(manifest['preparation_contract'], 'mw3-local-runtime-v1')
        self.assertEqual(manifest['minimum_launcher_version'], '1.0.24')
        self.assertEqual(manifest['original_inputs']['MECH3.EXE'], pin(self.game / 'MECH3.EXE'))
        with zipfile.ZipFile(self.root / 'update/1.2.3.zip') as archive:
            self.assertEqual(set(archive.namelist()), set(manifest['files']))
            self.assertEqual(archive.read('Runtime/host.exe'), (self.runtime / 'host.exe').read_bytes())
        sign.assert_called_once()
        self.assertTrue(str(sign.call_args.args[0][-1]).endswith('1.2.3.mw3update'))

    def test_descriptive_build_id_cannot_replace_release_version(self):
        with self.assertRaisesRegex(ValueError, 'public release version'):
            package(self.runtime, self.preparer, self.game, self.root / 'bad-update',
                    'mw3-feature-20261024-r1', 1, self.root / 'private.pem', 'fixture')
        self.assertFalse((self.root / 'bad-update').exists())

    def test_modified_missing_and_extra_runtime_members_rejected(self):
        host = self.runtime / 'host.exe'
        host.write_bytes(b'changed')
        with self.assertRaises(ValueError): self.build()
        host.unlink()
        with self.assertRaises(ValueError): self.build()
        host.write_bytes(b'authored host; never executed')
        (self.runtime / 'unregistered').write_bytes(b'extra')
        with self.assertRaises(ValueError): self.build()

    def test_input_overlap_rejected_before_writing(self):
        with self.assertRaises(ValueError): self.build(self.runtime / 'update')
        self.assertFalse((self.runtime / 'update').exists())

    def test_schema2_mw3_re_update_verifies_preview_and_packages_exact_names(self):
        runtime, descriptor = self._make_schema2_runtime('re-ok', version='2.4.0')
        output = self.root / 're-update'
        with patch('build_precompiled_update.subprocess.run', side_effect=self._mock_subprocess_ok) as run:
            receipt = package(runtime, self.preparer, self.game, output, '2.4.0', 2,
                              self.root / 'private.pem', 'fixture',
                              minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertEqual(receipt['version'], '2.4.0')
        self.assertEqual(run.call_count, 2)
        self.assertEqual(run.call_args_list[0].args[0],
                         [str(self.verifier), '--verify-native-preview', str(runtime)])
        self.assertTrue(str(run.call_args_list[1].args[0][-1]).endswith('2.4.0.mw3update'))
        manifest = json.loads((output / 'manifest.json').read_text(encoding='utf-8'))
        self.assertEqual(manifest['minimum_launcher_version'], '1.0.73')
        self.assertEqual(manifest['preparation_contract'], 'mw3-re-runtime-v1')
        self.assertIn('Runtime/metadata/runtime-version.txt', manifest['files'])
        for relative in build_precompiled_update._EXPLOSION_RESOURCES:
            self.assertIn('Runtime/' + relative, manifest['files'])
        with zipfile.ZipFile(output / '2.4.0.zip') as archive:
            self.assertEqual(set(archive.namelist()), set(manifest['files']))
            self.assertEqual(archive.read('Runtime/metadata/runtime-version.txt'), b'2.4.0')
            self.assertEqual(json.loads(archive.read('Runtime/runtime.json')), descriptor)

    def test_schema2_requires_explicit_compatible_minimum_launcher_and_verifier(self):
        runtime, _ = self._make_schema2_runtime('re-min-launcher')
        for min_ver, reason in ((None, 'explicit compatible minimum launcher'),
                                ('1.0.24', 'too old'),
                                ('1.0.72', 'too old'),
                                ('1.0.073', 'Invalid minimum launcher version'),
                                ('2147483648.0.1', 'Invalid minimum launcher version')):
            with self.subTest(min_ver=min_ver), self.assertRaisesRegex(ValueError, reason):
                package(runtime, self.preparer, self.game, self.root / 'out-min', '1.2.3', 1,
                        self.root / 'private.pem', 'fixture',
                        minimum_launcher_version=min_ver, stage_plan_tool=self.verifier)
            self.assertFalse((self.root / 'out-min').exists())

        with self.assertRaisesRegex(ValueError, '--stage-plan-tool'):
            package(runtime, self.preparer, self.game, self.root / 'out-no-tool', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture', minimum_launcher_version='1.0.73')
        self.assertFalse((self.root / 'out-no-tool').exists())

        failed = subprocess.CompletedProcess([], 1, stdout='', stderr='bad preview')
        with patch('build_precompiled_update.subprocess.run', return_value=failed), \
             self.assertRaisesRegex(ValueError, 'verify-native-preview failed'):
            package(runtime, self.preparer, self.game, self.root / 'out-bad-preview', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-bad-preview').exists())

    def test_schema2_rejects_bad_version_engine_json_roles_and_resources(self):
        bad_ver_rt, _ = self._make_schema2_runtime('re-bad-ver', version='1.2.3')
        for bad_ver in ('1.2.3-preview', '1.0.073', '2147483648.0.1'):
            with self.subTest(bad_ver=bad_ver), self.assertRaisesRegex(ValueError, 'numeric game version'):
                package(bad_ver_rt, self.preparer, self.game, self.root / 'out-ver', bad_ver, 1,
                        self.root / 'private.pem', 'fixture',
                        minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        newline_rt, _ = self._make_schema2_runtime('re-newline', version='1.2.3', version_bytes=b'1.2.3\n')
        with self.assertRaisesRegex(ValueError, 'does not match'):
            package(newline_rt, self.preparer, self.game, self.root / 'out-nl', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        missing_ver_rt, _ = self._make_schema2_runtime('re-no-ver', include_version_file=False)
        with self.assertRaisesRegex(ValueError, 'runtime-version.txt'):
            package(missing_ver_rt, self.preparer, self.game, self.root / 'out-nover', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        bad_engine_rt, _ = self._make_schema2_runtime('re-engine', engine='other')
        with self.assertRaisesRegex(ValueError, 'engine mw3-re'):
            package(bad_engine_rt, self.preparer, self.game, self.root / 'out-eng', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        missing_exp_rt, _ = self._make_schema2_runtime('re-no-exp', include_explosions=False)
        with self.assertRaisesRegex(ValueError, 'explosion resources'):
            package(missing_exp_rt, self.preparer, self.game, self.root / 'out-noexp', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        missing_fsr_rt, _ = self._make_schema2_runtime(
            're-no-fsr', capabilities={'fsr-upscaling': [1]})
        with self.assertRaisesRegex(ValueError, 'FidelityFX files'):
            package(missing_fsr_rt, self.preparer, self.game, self.root / 'out-nofsr', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

        dup_json_rt, _ = self._make_schema2_runtime('re-dup-json')
        (dup_json_rt / 'runtime.json').write_text('{"schema_version":2,"schema_version":2}', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'Duplicate JSON'):
            package(dup_json_rt, self.preparer, self.game, self.root / 'out-dup', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)

    def test_changed_input_corrupt_archive_and_size_limits_leave_no_partial_output(self):
        runtime, _ = self._make_schema2_runtime('re-drift')
        exe = runtime / 'bin/mw3.exe'
        original_write = zipfile.ZipFile.write
        def mutate_during_zip(zip_self, filename, arcname=None, *args, **kwargs):
            original_write(zip_self, filename, arcname, *args, **kwargs)
            if arcname == 'Runtime/bin/mw3.exe':
                exe.write_bytes(b'mutated during packaging')
        with patch('build_precompiled_update.subprocess.run', side_effect=self._mock_subprocess_ok), \
             patch.object(zipfile.ZipFile, 'write', new=mutate_during_zip), \
             self.assertRaisesRegex(ValueError, 'changed during packaging'):
            package(runtime, self.preparer, self.game, self.root / 'out-drift', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-drift').exists())

        runtime2, _ = self._make_schema2_runtime('re-limits')
        with patch.object(build_precompiled_update, 'MAX_PACKAGE_BYTES', 1), \
             patch('build_precompiled_update.subprocess.run', side_effect=self._mock_subprocess_ok), \
             self.assertRaisesRegex(ValueError, 'Compressed update exceeds'):
            package(runtime2, self.preparer, self.game, self.root / 'out-zip-limit', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-zip-limit').exists())

        with patch.object(build_precompiled_update, 'MAX_EXPANDED_UPDATE_BYTES', 1), \
             self.assertRaisesRegex(ValueError, 'Expanded update exceeds'):
            package(runtime2, self.preparer, self.game, self.root / 'out-exp-limit', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-exp-limit').exists())

        with patch.object(build_precompiled_update, 'MAX_RUNTIME_BYTES', 1), \
             self.assertRaisesRegex(ValueError, 'Invalid schema 2 file size'):
            package(runtime2, self.preparer, self.game, self.root / 'out-rt-limit', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-rt-limit').exists())

        # Signing failure cleans up staging and publishes nothing.
        def fail_on_sign(command, **kwargs):
            if '--verify-native-preview' in command:
                return subprocess.CompletedProcess(command, 0, stdout='ok\n', stderr='')
            raise subprocess.CalledProcessError(1, command)
        with patch('build_precompiled_update.subprocess.run', side_effect=fail_on_sign), \
             self.assertRaises(subprocess.CalledProcessError):
            package(runtime2, self.preparer, self.game, self.root / 'out-sign-fail', '1.2.3', 1,
                    self.root / 'private.pem', 'fixture',
                    minimum_launcher_version='1.0.73', stage_plan_tool=self.verifier)
        self.assertFalse((self.root / 'out-sign-fail').exists())


if __name__ == '__main__':
    unittest.main()
