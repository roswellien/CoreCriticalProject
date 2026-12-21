"""Pack lighting selection, validation, relocation and native wire inputs."""
import ast
import copy
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

from mission_lighting import FIELDS, MISSIONS, encode, validate, apply_training
from prepared_environment_packs import select, prepare, sha, REGISTRY
import test_prepared_environment_packs as fixtures

AUTHORED = json.loads(Path(__file__).with_name('mission-lighting.json').read_text())['missions']


def attach(root, operation, ambient=None):
    data = dict(schema_version=1, missions={key: copy.deepcopy(AUTHORED[key]) for key in MISSIONS[operation]}, maps={})
    if ambient is not None: data['missions']['c1m1']['ambient_strength'] = ambient
    if operation == 'training':
        data['maps'] = {'BIG LAKE': dict(default='community', presets={'community': dict(
            azimuth=123, elevation=25, strength=.8, ambient=.2, sun_color=[1, .9, .7], ambient_color=[.8, .9, 1])})}
    path=root/'environment/lighting.json';path.write_text(json.dumps(data))
    manifest=json.loads((root/'pack.json').read_text()); registry=json.loads((root/REGISTRY).read_text())
    registry['lighting']='environment/lighting.json';(root/REGISTRY).write_text(json.dumps(registry))
    for name, fmt in ((REGISTRY,None),('environment/lighting.json','MW34-lighting-v1')):
        manifest['files'][name]=dict(bytes=(root/name).stat().st_size,sha256=sha(root/name))
        if fmt:manifest['files'][name]['format']=fmt
    manifest['native_payload']['required_formats'].append('MW34-lighting-v1')
    (root/'pack.json').write_text(json.dumps(manifest))
    return data


class MissionLightingTests(unittest.TestCase):
    def test_approved_outdoor_defaults_match_pack(self):
        # Independent owner-approved values from the 2026-12-04 tuning session.
        expected = {
            'c1m1': (3.20, .40), 'c1m2': (.90, .16), 'c1m3': (.50, .45),
            'c1m4': (2.15, .42), 'c2m1': (2.50, .39), 'c2m3': (1.26, .65),
            'c3m1': (1.80, .32), 'c3m2': (1.78, .42), 'c3m3': (2.41, .43),
            'c3m4': (.99, .27), 'c3m5': (.90, .25), 'c3m6': (.90, .25),
            'c4m1': (.30, .31),
            'c4m2': (.60, .38), 'c4m3': (.75, .35), 'c4m4': (2.40, .34),
            'c4m5': (2.89, .35), 'c4m6': (2.64, .39), 't1m1': (2.40, .40),
            't1m2': (2.30, .42), 't1m3': (.65, .60), 't1m4': (2.65, .40),
        }
        self.assertEqual(set(expected), {
            ident for ident, settings in AUTHORED.items() if not settings['is_interior']
        })
        for ident, (sun, fill) in expected.items():
            with self.subTest(mission=ident):
                self.assertEqual(AUTHORED[ident]['sun_strength'], sun)
                self.assertEqual(AUTHORED[ident]['ambient_strength'], fill)

    def test_all_mission_fields_match_builtin_database(self):
        header = (Path(__file__).resolve().parents[2] /
                  'runtime/mw3-re/src/frontend/core_critical/renderer/campaign_lighting.hpp')
        source = header.read_text(encoding='utf-8')
        database = source.split('static const std::vector<MissionEnvironment> db = {', 1)[1]
        database = database.split('};', 1)[0]
        # The authored initializer contains only strings, numbers, flags and nested lists.
        database = re.sub(r'//[^\n]*', '', database)
        database = re.sub(r'(?<=\d)f\b', '', database)
        database = re.sub(r'\b(true|false)\b', lambda match: match[0].title(), database)
        rows = ast.literal_eval('[' + database.replace('{', '[').replace('}', ']') + ']')
        self.assertCountEqual([row[0] for row in rows], AUTHORED.keys())
        shared_fields = [name for name, *_ in FIELDS] + ['env_lights']
        for ident, *row in rows:
            # Skip operation, mission number and the three descriptive strings.
            # The optional trailing disc width has no pack field.
            values = row[5:]
            with self.subTest(mission=ident):
                self.assertIn(len(values), (len(shared_fields), len(shared_fields) + 1))
                self.assertEqual(dict(zip(shared_fields, values)), AUTHORED[ident])

    def test_current_authored_values_and_wire(self):
        for operation in ('operation1','operation2','operation3','operation4'):
            validate(dict(schema_version=1,missions={key:AUTHORED[key] for key in MISSIONS[operation]},maps={}),operation)
        self.assertEqual(AUTHORED['c2m4']['ambient_strength'], .4)
        self.assertTrue(AUTHORED['c2m4']['is_interior'])
        self.assertTrue(AUTHORED['c1m3']['has_lightning'])
        raw=encode(AUTHORED)
        self.assertEqual(raw[:12], b'MW34ENV1'+struct.pack('<I',24))
        self.assertEqual([AUTHORED[f't1m{mission}']['elevation'] for mission in range(1, 5)], [6, 18, 58, 8])
        self.assertGreater(AUTHORED['t1m3']['rain_intensity'], .5)
        self.assertEqual([AUTHORED[f't1m{mission}']['rain_intensity'] for mission in (1, 2, 4)], [0, 0, 0])
        self.assertFalse(AUTHORED['c3m5']['is_interior'])
        self.assertEqual((AUTHORED['c3m5']['azimuth'], AUTHORED['c3m5']['elevation']), (140.0, 38.0))
        self.assertEqual(AUTHORED['c3m5']['rain_intensity'], 0.0)
        self.assertEqual(AUTHORED['c3m5']['wet_reflection'], 0.0)
        self.assertEqual(len(AUTHORED['c3m5']['env_lights']), 4)
        self.assertFalse(AUTHORED['c3m6']['is_interior'])
        self.assertEqual((AUTHORED['c3m6']['azimuth'], AUTHORED['c3m6']['elevation']), (140.0, 77.0))
        self.assertEqual(AUTHORED['c3m6']['rain_intensity'], 0.55)
        self.assertEqual(AUTHORED['c3m6']['wet_reflection'], 0.0)

    def test_conflict_relocation_disable_and_capability(self):
        fixture=fixtures.EnvironmentPackTests()
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary); first=fixture.fixture(root/'first','operation1');second=fixture.fixture(root/'second','operation1')
            attach(first,'operation1',.31);attach(second,'operation1',.61)
            moved=root/'relocated pack';first.rename(moved)
            host=fixture.host();host['mission_environment_versions']=[1]
            with self.assertRaisesRegex(ValueError, 'Conflicting environment region ownership'):
                select([str(moved),str(second)],host)
            chosen=select([str(moved)],host)
            self.assertEqual(chosen['operation1']['lighting']['missions']['c1m1']['ambient_strength'],.31)
            bindings=prepare(chosen,host,root/'output')
            self.assertEqual(Path(bindings['MW34_MISSION_ENVIRONMENTS']).read_bytes(),encode(chosen['operation1']['lighting']['missions']))
            host['runtime_environment']['MW34_MISSION_ENVIRONMENTS']='stale'
            self.assertNotIn('MW34_MISSION_ENVIRONMENTS',prepare({},host,root/'disabled'))
            with self.assertRaisesRegex(ValueError,'update the native runtime'):select([str(moved)],fixture.host())
            (moved/'environment/lighting.json').write_text('{}')
            with self.assertRaises(ValueError):select([str(moved)],host)

    def test_invalid_missions_and_numbers_fail(self):
        good=dict(schema_version=1,missions={key:copy.deepcopy(AUTHORED[key]) for key in MISSIONS['operation1']},maps={})
        for change in (lambda d:d['missions'].pop('c1m2'),
                       lambda d:d['missions']['c1m1'].update(ambient_strength=float('nan')),
                       lambda d:d['missions']['c1m1'].update(shadows=1),
                       lambda d:d['missions']['c1m1'].update(command='run.exe'),
                       lambda d:d['missions']['c1m1'].update(sun_color=[1,2]),
                       lambda d:d['missions']['c1m1'].update(horizon_low=.8,horizon_high=.2)):
            bad=copy.deepcopy(good);change(bad)
            with self.assertRaises(ValueError):validate(bad,'operation1')

    def repackage_fixture(self, root, versions):
        fixture = fixtures.EnvironmentPackTests()
        executable = root / 'host.exe'
        executable.write_bytes(b'authored host identity fixture')
        host = fixture.host()
        host.update(executable=str(executable), executable_sha256=sha(executable),
                    mission_environment_versions=[1])
        packs = []
        for operation, version in versions.items():
            pack = fixture.fixture(root / operation, operation)
            manifest = json.loads((pack / 'pack.json').read_text())
            manifest['version'] = version
            manifest['native_payload']['reference_host_sha256'] = host['executable_sha256']
            (pack / 'pack.json').write_text(json.dumps(manifest))
            packs.append(pack)
        maps = {'BIG LAKE': dict(default='community', presets={'community': dict(
            azimuth=123, elevation=25, strength=.8, ambient=.2,
            sun_color=[1, .9, .7], ambient_color=[.8, .9, 1])})}
        catalog = root / 'sun.json'
        catalog.write_text(json.dumps(dict(maps=maps)))
        host['sun_preset'] = dict(source=str(catalog), map='BIG LAKE')
        profile = root / 'profile.json'
        profile.write_text(json.dumps(dict(native=host)))
        return packs, profile, host, maps

    def test_repackaged_archive_installs_and_selects(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, host, _ = self.repackage_fixture(root, {'operation1': '1.2.1'})
            result = build(packs, profile, root / 'output', '1.10.0')
            self.assertEqual(result[0]['container'], 'zip')
            catalog = json.loads((root/'output/packs.json').read_text())
            self.assertEqual(catalog['packs'][0]['container'], 'zip')
            installed=root/'installed'
            self.assertEqual(Path(result[0]['path']).name, 'operation1-textures-1.10.0.mw3pack')
            with zipfile.ZipFile(result[0]['path']) as archive:
                self.assertEqual(json.loads(archive.read('pack.json'))['version'], '1.10.0')
                archive.extractall(installed)
            chosen=select([str(installed)],host)
            self.assertEqual(chosen['operation1']['lighting']['missions']['c1m1'],AUTHORED['c1m1'])
            self.assertTrue(json.loads((root/'output/packs.json').read_text())['verified'])

    def test_repackage_rejects_versions_before_writing(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(
                root, {'training': '1.1.4', 'operation1': '1.2.1'})
            invalid_versions = [
                ('1.2.0', 'must be newer'),
                ('1.2.1', 'must be newer'),
                ('1.1.4', 'must be newer'),
            ]
            malformed_versions = ('1.2', 'v1.3.0', '1.3.0-beta', '1.3.0.0', '1.3.-1',
                                  '01.3.0', '1.03.0', '1.3.00', '１.3.0', '1.3.0\n')
            invalid_versions.extend((version, 'Version must be MAJOR.MINOR.PATCH (digits only)')
                                    for version in malformed_versions)
            invalid_versions.extend((version, 'Version components must be in 0..2147483647')
                                    for version in ('2147483648.0.0', '1.2147483648.0',
                                                    '1.3.2147483648'))
            for version, message in invalid_versions:
                with self.subTest(version=version):
                    with self.assertRaises(ValueError) as caught:
                        build(packs, profile, root / 'output', version)
                    self.assertIn(message, str(caught.exception))
                    self.assertFalse((root / 'output').exists())

    def test_repackage_rejects_missing_sun_map_before_writing(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, host, _ = self.repackage_fixture(
                root, {'training': '1.1.4', 'operation1': '1.2.1'})
            host['sun_preset']['map'] = 'MISSING MAP'
            profile.write_text(json.dumps(dict(native=host)))
            with self.assertRaisesRegex(ValueError, 'MISSING MAP'):
                build(packs, profile, root / 'output', '1.3.0')
            self.assertFalse((root / 'output').exists())

    def test_repackage_unreadable_source_version_names_pack(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(root, {'operation1': '1.2.1'})
            manifest_path = packs[0] / 'pack.json'
            manifest = json.loads(manifest_path.read_text())
            for source_version in (None, 'bad-version', '1.2', '1.2.2147483648'):
                with self.subTest(source_version=source_version):
                    if source_version is None:
                        manifest.pop('version', None)
                    else:
                        manifest['version'] = source_version
                    manifest_path.write_text(json.dumps(manifest))
                    with self.assertRaises(ValueError) as caught:
                        build(packs, profile, root / 'output', '1.3.0')
                    self.assertEqual(str(caught.exception),
                                     f'operation1: unreadable source version {source_version!r}')
                    self.assertFalse((root / 'output').exists())

    def test_repackaged_training_uses_map_and_builtin_missions(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, host, maps = self.repackage_fixture(root, {'training': '1.1.4'})
            result = build(packs, profile, root / 'output', '1.2.0')
            self.assertEqual(Path(result[0]['path']).name, 'training-textures-1.2.0.mw3pack')
            installed = root / 'installed'
            with zipfile.ZipFile(result[0]['path']) as archive:
                lighting = json.loads(archive.read('environment/lighting.json'))
                self.assertEqual(json.loads(archive.read('pack.json'))['version'], '1.2.0')
                archive.extractall(installed)
            self.assertEqual(lighting['missions'], {})
            self.assertEqual(lighting['maps'], maps)
            validate(lighting, 'training')
            self.assertEqual(select([str(installed)], host)['training']['lighting'], lighting)

    def test_repackage_operations_limits_archives_and_catalog(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(
                root, {'training': '1.1.4', 'operation1': '1.2.1', 'operation2': '9.0.0'})
            result = build(packs, profile, root / 'output', '1.3.0',
                           operations=(operation for operation in ('training', 'operation1')))
            self.assertEqual({pack['operation'] for pack in result}, {'training', 'operation1'})
            self.assertEqual({path.name for path in (root / 'output').iterdir()}, {
                'training-textures-1.3.0.mw3pack', 'operation1-textures-1.3.0.mw3pack',
                'packs.json'})
            catalog = json.loads((root / 'output/packs.json').read_text())
            self.assertEqual(catalog['packs'], result)
            for operation in ('operation3', 'unknown'):
                with self.subTest(operation=operation):
                    with self.assertRaisesRegex(ValueError, 'not among selected roots'):
                        build(packs, profile, root / 'invalid-output', '10.0.0',
                              operations=[operation])
                    self.assertFalse((root / 'invalid-output').exists())

    def test_repackage_rejects_empty_operations_before_writing(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(root, {'operation1': '1.2.1'})
            with self.assertRaisesRegex(ValueError, 'At least one pack must be selected'):
                build(packs, profile, root / 'output', '1.3.0', operations=[])
            self.assertFalse((root / 'output').exists())

    def test_repackage_rejects_undeclared_old_lighting_before_writing(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(root, {'operation1': '1.2.1'})
            registry_path = packs[0] / REGISTRY
            registry = json.loads(registry_path.read_text())
            registry['lighting'] = 'environment/old-lighting.json'
            registry_path.write_text(json.dumps(registry))
            manifest_path = packs[0] / 'pack.json'
            manifest = json.loads(manifest_path.read_text())
            manifest['files'][REGISTRY].update(bytes=registry_path.stat().st_size,
                                               sha256=sha(registry_path))
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, 'Undeclared or mislabeled lighting catalog'):
                build(packs, profile, root / 'output', '1.3.0')
            self.assertFalse((root / 'output').exists())

    def test_repackage_accepts_leading_zeros_in_source_version(self):
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(root, {'operation1': '01.02.01'})
            result = build(packs, profile, root / 'output', '1.3.0')
            self.assertEqual(len(result), 1)

    def use_valid_texture_bank(self, pack):
        import hashlib
        import os
        import test_pack_store
        # The store writer splits real texture banks and refuses the fixture's
        # 24-byte placeholder.
        bank = test_pack_store.make_bank([
            ('Alpha', os.urandom(test_pack_store.ENTRY_SIZE)),
            ('Bravo', os.urandom(test_pack_store.ENTRY_SIZE)),
        ])
        bank_path = pack / 'environment/bank.bin'
        bank_path.write_bytes(bank)
        manifest_path = pack / 'pack.json'
        manifest = json.loads(manifest_path.read_text())
        manifest['files']['environment/bank.bin']['bytes'] = len(bank)
        manifest['files']['environment/bank.bin']['sha256'] = hashlib.sha256(bank).hexdigest()
        manifest_path.write_text(json.dumps(manifest))

    def test_repackaged_store_pack_matches_zip_pack(self):
        import pack_store
        import repackage_environment_lighting
        from repackage_environment_lighting import build
        if not repackage_environment_lighting.store_container_available():
            self.skipTest('The store container needs compression.zstd (Python 3.14)')
        for operation, source_version in (('operation1', '1.2.1'), ('training', '1.1.4')):
            with self.subTest(operation=operation):
                with tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    packs, profile, _, _ = self.repackage_fixture(root, {operation: source_version})
                    self.use_valid_texture_bank(packs[0])
                    zip_result = build(packs, profile, root / 'zip-output', '1.10.0')
                    store_result = build(packs, profile, root / 'store-output', '1.10.0',
                                         container='store')
                    zip_path = Path(zip_result[0]['path'])
                    store_path = Path(store_result[0]['path'])
                    self.assertTrue(pack_store.is_store(store_path))
                    self.assertFalse(pack_store.is_store(zip_path))
                    pack_store.read_store(store_path)
                    with zipfile.ZipFile(zip_path) as zip_archive:
                        with zipfile.ZipFile(store_path) as store_archive:
                            zip_manifest_bytes = zip_archive.read('pack.json')
                            self.assertEqual(store_archive.read('pack.json'), zip_manifest_bytes)
                            manifest = json.loads(zip_manifest_bytes)
                            for packed_path in manifest['files']:
                                stored_bytes = pack_store.read_file(store_archive, packed_path)
                                zipped_bytes = zip_archive.read(packed_path)
                                self.assertEqual(stored_bytes, zipped_bytes)
                    self.assertEqual(store_result[0]['container'], 'store')
                    store_catalog = json.loads((root / 'store-output/packs.json').read_text())['packs']
                    self.assertEqual(store_catalog, store_result)
                    self.assertEqual({path.name for path in (root / 'store-output').iterdir()},
                                     {operation + '-textures-1.10.0.mw3pack', 'packs.json'})

    def test_repackage_rejects_unusable_container_before_writing(self):
        import repackage_environment_lighting
        from repackage_environment_lighting import build
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            packs, profile, _, _ = self.repackage_fixture(root, {'operation1': '1.2.1'})
            with self.subTest(case='unknown container'):
                with self.assertRaises(ValueError) as caught:
                    build(packs, profile, root / 'output', '1.3.0', container='tar')
                self.assertIn('Unknown pack container', str(caught.exception))
                self.assertFalse((root / 'output').exists())
            with self.subTest(case='store without zstd'):
                with mock.patch.object(repackage_environment_lighting, 'store_container_available',
                                       return_value=False):
                    with self.assertRaises(ValueError) as caught:
                        build(packs, profile, root / 'output', '1.3.0', container='store')
                self.assertIn('needs Python 3.14', str(caught.exception))
                self.assertFalse((root / 'output').exists())
            with self.subTest(case='availability check without the zstd module'):
                # A None entry in sys.modules makes `from compression import zstd` raise
                # ImportError, as on a Python older than 3.14.
                with mock.patch.dict(sys.modules, {'compression': None}):
                    self.assertFalse(repackage_environment_lighting.store_container_available())

    @unittest.skipUnless(sys.platform=='win32','Uses the actual installed PowerShell resolver')
    def test_training_catalog_reaches_shared_resolver(self):
        fixture=fixtures.EnvironmentPackTests()
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary);pack=fixture.fixture(root/'training');attach(pack,'training')
            host=fixture.host();host['mission_environment_versions']=[1]
            native={'sun_preset':dict(source='missing-developer-file',map='BIG LAKE',default='night')}
            apply_training(select([str(pack)],host),native)
            self.assertEqual(native['sun_preset']['default'],'community')
            profile=root/'profile.json';profile.write_text(json.dumps(dict(native=native)))
            result=subprocess.run(['powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',str(Path(__file__).with_name('resolve_sun_preset.ps1')),
                '-Profile',str(profile),'-CatalogPath',native['sun_preset']['source'],'-MapName','BIG LAKE','-Preset','community'],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(json.loads(result.stdout)['environment']['MW34_SUN_AZIMUTH'],'123')


if __name__=='__main__':unittest.main()
