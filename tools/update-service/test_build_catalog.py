"""Synthetic signed catalog round-trip tests with ephemeral RSA keys."""
import base64
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

SERVICE_DIR = Path(__file__).resolve().parent
if str(SERVICE_DIR) not in sys.path:
    sys.path.insert(0, str(SERVICE_DIR))

import build_catalog

SIGNER = SERVICE_DIR.parent / 'mw3-remaster-launcher' / 'sign_runtime_update.ps1'
BASE_URL = 'https://updates.example.test'


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def _generate_keypair(directory):
    priv = directory / 'ephemeral.key.pem'
    pub = directory / 'ephemeral.pub.pem'
    script = directory / 'keygen.ps1'
    script.write_text('''param([string]$Priv,[string]$Pub)
$ErrorActionPreference='Stop'
$rsa=[Security.Cryptography.RSA]::Create(3072)
try {
 [IO.File]::WriteAllText($Priv,$rsa.ExportPkcs8PrivateKeyPem())
 [IO.File]::WriteAllText($Pub,$rsa.ExportSubjectPublicKeyInfoPem())
} finally {$rsa.Dispose()}
''', encoding='utf-8')
    subprocess.run(['pwsh', '-NoProfile', '-File', str(script), '-Priv', str(priv), '-Pub', str(pub)], check=True)
    return priv, pub


def _verify_envelope(trust_file, envelope_file, directory):
    script = directory / 'verify-envelope.ps1'
    script.write_text('''param([string]$Trust,[string]$Envelope)
$ErrorActionPreference='Stop'
$keys=(Get-Content -LiteralPath $Trust -Raw | ConvertFrom-Json).public_keys
$e=Get-Content -LiteralPath $Envelope -Raw | ConvertFrom-Json
$pem=$keys.PSObject.Properties[$e.key_id].Value
if(!$pem){throw 'Untrusted key'}
$rsa=[Security.Cryptography.RSA]::Create()
try {
 $rsa.ImportFromPem($pem)
 if($rsa.KeySize -lt 3072 -or !$rsa.VerifyData([Convert]::FromBase64String($e.payload),[Convert]::FromBase64String($e.signature),[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.RSASignaturePadding]::Pss)){throw 'Invalid signature'}
} finally {$rsa.Dispose()}
''', encoding='utf-8')
    subprocess.run(['pwsh', '-NoProfile', '-File', str(script), '-Trust', str(trust_file), '-Envelope', str(envelope_file)], check=True)


def _sign_manifest(manifest, output_file, priv_key, key_id, work_dir):
    manifest_path = work_dir / (output_file.stem + '.manifest.json')
    manifest_path.write_text(json.dumps(manifest), encoding='utf-8')
    subprocess.run(
        ['pwsh', '-NoProfile', '-File', str(SIGNER), '-Manifest', str(manifest_path),
         '-SigningKey', str(priv_key), '-KeyId', key_id, '-OutputFile', str(output_file)],
        check=True,
    )


def _make_launcher(directory, version, sequence, priv_key, key_id):
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / f'{version}.zip'
    with zipfile.ZipFile(archive, 'w') as target:
        target.writestr('setup.exe', b'authored-launcher-fixture')
    pkg = build_catalog.pin(archive)
    manifest = dict(
        schema_version=1,
        product_id='corecritical',
        update_type='launcher-inno-v1',
        version=version,
        sequence=sequence,
        minimum_launcher_version='1.0.27',
        package_bytes=pkg['bytes'],
        package_sha256=pkg['sha256'],
        installer=dict(bytes=25, sha256='a' * 64),
    )
    meta = directory / f'{version}.ccupdate'
    _sign_manifest(manifest, meta, priv_key, key_id, directory)
    return meta


def _make_runtime(
    directory,
    version,
    sequence,
    priv_key,
    key_id,
    contract='mw3-re-runtime-v1',
    min_launcher='1.0.73',
    marker_version=None,
    descriptor_schema=2,
):
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / f'{version}.zip'
    entries = {
        'InstallPrecompiledRuntime.exe': b'authored-preparer-fixture',
        'Runtime/runtime.json': json.dumps(
            dict(schema_version=descriptor_schema, engine='mw3-re')
            if contract == 'mw3-re-runtime-v1'
            else dict(schema_version=1, precompiled_runtime_version=1)
        ).encode('utf-8'),
    }
    if contract == 'mw3-re-runtime-v1':
        entries['Runtime/metadata/runtime-version.txt'] = (marker_version or version).encode('ascii')
    files = {}
    with zipfile.ZipFile(archive, 'w') as target:
        for name, data in entries.items():
            target.writestr(name, data)
            files[name] = dict(bytes=len(data), sha256=_sha256(data))
    pkg = build_catalog.pin(archive)
    manifest = dict(
        schema_version=1,
        game_id='mw3',
        version=version,
        sequence=sequence,
        minimum_launcher_version=min_launcher,
        preparation_contract=contract,
        package_url='',
        package_bytes=pkg['bytes'],
        package_sha256=pkg['sha256'],
        preparer='InstallPrecompiledRuntime.exe',
        files=files,
        original_inputs={'MECH3.EXE': dict(bytes=16, sha256='b' * 64)},
    )
    meta = directory / f'{version}.mw3update'
    _sign_manifest(manifest, meta, priv_key, key_id, directory)
    return meta


class BuildCatalogTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.root = Path(cls._tmp.name)
        cls.priv_key, pub_key = _generate_keypair(cls.root)
        cls.key_id = 'ephemeral-test-key'
        cls.trust_file = cls.root / 'update-trust.json'
        cls.trust_file.write_text(
            json.dumps(dict(feed_url='', public_keys={cls.key_id: pub_key.read_text(encoding='utf-8')})),
            encoding='utf-8',
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def test_legacy_catalog_round_trip(self):
        case_dir = self.root / 'legacy'
        launcher = _make_launcher(case_dir / 'launcher', '1.0.73', 50, self.priv_key, self.key_id)
        runtime = _make_runtime(
            case_dir / 'runtime', '1.0.37', 10, self.priv_key, self.key_id,
            contract='mw3-local-runtime-v1', min_launcher='1.0.27',
        )
        out = case_dir / 'out'
        pub = build_catalog.build_catalog(
            launcher, runtime, BASE_URL, 10, out, self.priv_key, self.key_id, self.trust_file
        )
        _verify_envelope(self.trust_file, out / 'catalog.json', case_dir)
        self.assertEqual(pub['catalog']['public_path'], '/channels/playtest/catalog.json')
        self.assertEqual(pub['catalog']['key'], 'online-updates/catalogs/playtest/catalog.json')
        self.assertEqual(pub['catalog']['archive_key'], 'online-updates/catalogs/playtest/10.json')
        doc = json.loads(base64.b64decode(json.loads((out / 'catalog.json').read_text(encoding='utf-8'))['payload']))
        self.assertEqual(doc['channel'], 'playtest')
        self.assertEqual(doc['sequence'], 10)
        self.assertEqual({r['product_id']: r['contract'] for r in doc['releases']},
                         {'corecritical': 'launcher-inno-v1', 'mw3': 'mw3-local-runtime-v1'})

    def test_mw3_re_catalog_round_trip(self):
        case_dir = self.root / 'mw3re'
        launcher = _make_launcher(case_dir / 'launcher', '1.0.73', 51, self.priv_key, self.key_id)
        runtime = _make_runtime(case_dir / 'runtime', '2.0.1', 1, self.priv_key, self.key_id)
        out = case_dir / 'out'
        pub = build_catalog.build_catalog(
            launcher, runtime, BASE_URL, 11, out, self.priv_key, self.key_id, self.trust_file
        )
        _verify_envelope(self.trust_file, out / 'catalog.json', case_dir)
        self.assertEqual(pub['catalog']['public_path'], '/channels/playtest/mw3-re/catalog.json')
        self.assertEqual(pub['catalog']['key'], 'online-updates/catalogs/playtest/mw3-re/catalog.json')
        self.assertEqual(pub['catalog']['archive_key'], 'online-updates/catalogs/playtest/mw3-re/11.json')
        self.assertIn('/mw3/2.0.1/2.0.1.mw3update', [o['public_path'] for o in pub['objects']])
        doc = json.loads(base64.b64decode(json.loads((out / 'catalog.json').read_text(encoding='utf-8'))['payload']))
        self.assertEqual(doc['channel'], 'playtest')
        self.assertEqual(doc['sequence'], 11)
        mw3 = [r for r in doc['releases'] if r['product_id'] == 'mw3'][0]
        self.assertEqual(mw3['contract'], 'mw3-re-runtime-v1')
        self.assertEqual(mw3['minimum_launcher_version'], '1.0.73')

    def test_mw3_re_rejects_incompatible_launcher_and_metadata(self):
        case_dir = self.root / 'rejects'
        old_launcher = _make_launcher(case_dir / 'l72', '1.0.72', 49, self.priv_key, self.key_id)
        new_launcher = _make_launcher(case_dir / 'l73', '1.0.73', 50, self.priv_key, self.key_id)
        re_runtime = _make_runtime(case_dir / 'r1', '2.0.2', 2, self.priv_key, self.key_id)
        with self.assertRaises(ValueError):
            build_catalog.build_catalog(
                old_launcher, re_runtime, BASE_URL, 12, case_dir / 'out-old',
                self.priv_key, self.key_id, self.trust_file,
            )
        low_min = _make_runtime(case_dir / 'r-lowmin', '2.0.3', 3, self.priv_key, self.key_id, min_launcher='1.0.72')
        with self.assertRaises(ValueError):
            build_catalog.build_catalog(
                new_launcher, low_min, BASE_URL, 13, case_dir / 'out-lowmin',
                self.priv_key, self.key_id, self.trust_file,
            )
        high_min = _make_runtime(case_dir / 'r-highmin', '2.0.4', 4, self.priv_key, self.key_id, min_launcher='1.0.74')
        with self.assertRaises(ValueError):
            build_catalog.build_catalog(
                new_launcher, high_min, BASE_URL, 14, case_dir / 'out-highmin',
                self.priv_key, self.key_id, self.trust_file,
            )
        bad_marker = _make_runtime(case_dir / 'r-marker', '2.0.5', 5, self.priv_key, self.key_id, marker_version='2.0.9')
        with self.assertRaises(ValueError):
            build_catalog.build_catalog(
                new_launcher, bad_marker, BASE_URL, 15, case_dir / 'out-marker',
                self.priv_key, self.key_id, self.trust_file,
            )
        bad_contract = _make_runtime(case_dir / 'r-contract', '2.0.6', 6, self.priv_key, self.key_id, contract='mw3-source-runtime-v2')
        with self.assertRaises(ValueError):
            build_catalog.build_catalog(
                new_launcher, bad_contract, BASE_URL, 16, case_dir / 'out-contract',
                self.priv_key, self.key_id, self.trust_file,
            )
        for index, bad_ver in enumerate(('1.0.073', '2147483648.0.1')):
            with self.subTest(strict_version=bad_ver):
                bad_rt_ver = _make_runtime(case_dir / f'r-badver-{index}', bad_ver, 20 + index, self.priv_key, self.key_id)
                with self.assertRaisesRegex(ValueError, 'MW3-RE runtime version'):
                    build_catalog.build_catalog(
                        new_launcher, bad_rt_ver, BASE_URL, 20 + index, case_dir / f'out-badver-{index}',
                        self.priv_key, self.key_id, self.trust_file,
                    )
                bad_min_rt = _make_runtime(case_dir / f'r-badmin-{index}', f'2.1.{index}', 30 + index, self.priv_key, self.key_id, min_launcher=bad_ver)
                with self.assertRaisesRegex(ValueError, 'minimum launcher version'):
                    build_catalog.build_catalog(
                        new_launcher, bad_min_rt, BASE_URL, 30 + index, case_dir / f'out-badmin-{index}',
                        self.priv_key, self.key_id, self.trust_file,
                    )
                bad_launcher = _make_launcher(case_dir / f'l-badver-{index}', bad_ver, 60 + index, self.priv_key, self.key_id)
                with self.assertRaisesRegex(ValueError, 'paired launcher version'):
                    build_catalog.build_catalog(
                        bad_launcher, re_runtime, BASE_URL, 40 + index, case_dir / f'out-badlauncher-{index}',
                        self.priv_key, self.key_id, self.trust_file,
                    )

    def test_rejects_input_drift_before_signing(self):
        case_dir = self.root / 'drift'
        launcher = _make_launcher(case_dir / 'launcher', '1.0.73', 52, self.priv_key, self.key_id)
        runtime = _make_runtime(case_dir / 'runtime', '2.0.7', 7, self.priv_key, self.key_id)
        out = case_dir / 'out'
        real_run = subprocess.run

        def tamper_on_verify(cmd, *args, **kwargs):
            result = real_run(cmd, *args, **kwargs)
            if any(str(part).endswith('verify-inputs.ps1') for part in cmd):
                with runtime.with_suffix('.zip').open('ab') as handle:
                    handle.write(b'drift')
            return result

        with mock.patch.object(build_catalog.subprocess, 'run', side_effect=tamper_on_verify):
            with self.assertRaisesRegex(ValueError, 'drifted'):
                build_catalog.build_catalog(
                    launcher, runtime, BASE_URL, 17, out, self.priv_key, self.key_id, self.trust_file
                )
        self.assertFalse((out / 'catalog.json').exists())


if __name__ == '__main__':
    unittest.main()
