"""Publish inputs for the signed online catalog; never include private signing material.

Run after the ordinary launcher/runtime builders. This packages discovery only;
individual update metadata/payloads remain unchanged and independently signed.
"""
import argparse
import base64
from datetime import datetime, timedelta, timezone
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
from urllib.parse import urlsplit
import zipfile

LEGACY_RUNTIME_CONTRACT = 'mw3-local-runtime-v1'
MW3_RE_RUNTIME_CONTRACT = 'mw3-re-runtime-v1'
MIN_MW3_RE_LAUNCHER_VERSION = (1, 0, 73)
_STRICT_VERSION = re.compile(r'(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)')


def pin(path):
    with path.open('rb') as stream:
        return dict(bytes=path.stat().st_size, sha256=hashlib.file_digest(stream, 'sha256').hexdigest())


def _pin_bytes(data):
    return dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest())


def _parse_strict_version(value, label):
    if (
        not isinstance(value, str)
        or not value.isascii()
        or len(value) > 32
        or not _STRICT_VERSION.fullmatch(value)
    ):
        raise ValueError(f'Invalid {label}: expected strict numeric X.Y.Z')
    parts = tuple(int(part) for part in value.split('.'))
    if any(part > 0x7FFFFFFF for part in parts):
        raise ValueError(f'Invalid {label}: expected strict numeric X.Y.Z')
    return parts


def _verify_mw3_re_runtime(manifest, package, version):
    _parse_strict_version(version, 'MW3-RE runtime version')
    min_launcher = _parse_strict_version(manifest.get('minimum_launcher_version'), 'minimum launcher version')
    if min_launcher < MIN_MW3_RE_LAUNCHER_VERSION:
        raise ValueError('MW3-RE updates require minimum_launcher_version 1.0.73 or newer')
    if manifest.get('schema_version') != 1 or manifest.get('game_id') != 'mw3':
        raise ValueError('MW3-RE runtime update must target schema 1 mw3')
    if manifest.get('preparer') != 'InstallPrecompiledRuntime.exe':
        raise ValueError('MW3-RE runtime update requires InstallPrecompiledRuntime.exe')
    files = manifest.get('files')
    required_files = {'InstallPrecompiledRuntime.exe', 'Runtime/runtime.json', 'Runtime/metadata/runtime-version.txt'}
    if not isinstance(files, dict) or not required_files.issubset(files):
        raise ValueError('MW3-RE runtime update is missing required signed runtime files')
    originals = manifest.get('original_inputs')
    if not isinstance(originals, dict) or len(originals) != 1 or next(iter(originals)).lower() != 'mech3.exe':
        raise ValueError('MW3-RE runtime update must require exactly MECH3.EXE in original_inputs')
    with zipfile.ZipFile(package, 'r') as archive:
        infos = archive.infolist()
        if len(infos) != len(files) or {info.filename for info in infos} != set(files):
            raise ValueError('MW3-RE package entries do not match signed metadata')
        for info in infos:
            expected = files[info.filename]
            if info.file_size != expected['bytes']:
                raise ValueError('MW3-RE package size mismatch: ' + info.filename)
            with archive.open(info, 'r') as entry:
                content = entry.read()
            if len(content) != expected['bytes'] or hashlib.sha256(content).hexdigest() != expected['sha256'].lower():
                raise ValueError('MW3-RE package digest mismatch: ' + info.filename)
            if info.filename == 'Runtime/runtime.json':
                descriptor = json.loads(content.decode('utf-8-sig'))
                if descriptor.get('schema_version') != 2 or descriptor.get('engine') != 'mw3-re':
                    raise ValueError('MW3-RE package runtime.json must declare schema 2 mw3-re')
            elif info.filename == 'Runtime/metadata/runtime-version.txt' and content != version.encode('ascii'):
                raise ValueError('MW3-RE package version marker does not match update version')
    return min_launcher


def build_catalog(
    launcher,
    runtime,
    base_url,
    sequence,
    output,
    signing_key,
    key_id,
    trust_file,
    launcher_notes_file=None,
    runtime_notes_file=None,
):
    launcher, runtime, output, signing_key, trust_file = map(
        Path, (launcher, runtime, output, signing_key, trust_file)
    )
    launcher_notes = Path(launcher_notes_file).read_text(encoding='utf-8') if launcher_notes_file else None
    runtime_notes = Path(runtime_notes_file).read_text(encoding='utf-8') if runtime_notes_file else None
    if any(notes is not None and (len(notes) > 16384 or '\0' in notes) for notes in (launcher_notes, runtime_notes)):
        raise ValueError('Release notes must be bounded plain text')
    address = urlsplit(base_url)
    if address.scheme != 'https' or not address.hostname or address.username or address.query or address.fragment or address.path not in ('', '/'):
        raise ValueError('Use the approved HTTPS update origin')
    if sequence < 1 or output.exists() or signing_key.resolve().is_relative_to(output.resolve()):
        raise ValueError('Use a fresh output, positive catalog sequence and an external signing key')

    objects, releases, verified_inputs = [], [], []
    launcher_version = None
    runtime_contract = None
    mw3_re_min_launcher = None
    for source, target in ((launcher, 'launcher'), (runtime, 'mw3')):
        raw_metadata = source.read_bytes()
        metadata_pin = _pin_bytes(raw_metadata)
        manifest = json.loads(base64.b64decode(json.loads(raw_metadata.decode('utf-8-sig'))['payload']))
        version = manifest['version']
        if not re.fullmatch(r'\d+\.\d+\.\d+', version):
            raise ValueError('Online schema v1 requires an explicit numeric public release version')
        extension = 'ccupdate' if target == 'launcher' else 'mw3update'
        if source.name != version + '.' + extension:
            raise ValueError('Update metadata must retain the public release filename')
        package = source.with_suffix('.zip')
        package_pin = pin(package)
        if package_pin != dict(bytes=manifest['package_bytes'], sha256=manifest['package_sha256'].lower()):
            raise ValueError('Package does not match its signed metadata')
        if target == 'launcher':
            if manifest['product_id'] != 'corecritical' or manifest['update_type'] != 'launcher-inno-v1':
                raise ValueError('Unsupported launcher update')
            launcher_version = version
        else:
            runtime_contract = manifest.get('preparation_contract')
            if runtime_contract == LEGACY_RUNTIME_CONTRACT:
                if manifest.get('game_id', 'mw3') != 'mw3' or 'Runtime/runtime.json' not in manifest['files']:
                    raise ValueError('Online runtime delivery requires the precompiled MW3 package')
            elif runtime_contract == MW3_RE_RUNTIME_CONTRACT:
                mw3_re_min_launcher = _verify_mw3_re_runtime(manifest, package, version)
            else:
                raise ValueError('Unsupported online runtime contract')
        verified_inputs.append((target, source, raw_metadata, metadata_pin, package, package_pin))
        references = []
        for file, identity in ((source, metadata_pin), (package, package_pin)):
            public_path = '/' + target + '/' + version + '/' + file.name
            objects.append(dict(source=str(file.resolve()), key='online-updates' + public_path, public_path=public_path, **identity))
            references.append(dict(url=base_url.rstrip('/') + public_path, filename=file.name, **identity))
        default_runtime_notes = (
            'Cumulative MW3-RE native runtime update.'
            if runtime_contract == MW3_RE_RUNTIME_CONTRACT
            else 'Cumulative precompiled native runtime with automatic additional chassis and skin support and the corrected Mech Lab preview camera. Existing audio, controller and performance repairs are retained.'
        )
        releases.append(dict(product_id='corecritical' if target == 'launcher' else 'mw3',
            game_id=None if target == 'launcher' else 'mw3', version=version,
            display_version=version + '-preview' if target == 'launcher' else version,
            numeric_version=version, sequence=manifest['sequence'], status='promoted', os='windows', architecture='x64',
            minimum_launcher_version=manifest['minimum_launcher_version'],
            contract=manifest.get('update_type', manifest.get('preparation_contract')),
            metadata=references[0], payload=references[1],
            release_notes=((launcher_notes or 'Updates inside Core Critical: signed online discovery, verified downloads with progress and resume, launcher restart, and separate runtime updates.')
                if target == 'launcher' else (runtime_notes or default_runtime_notes)),
            notes_url=None, dependencies=[]))

    is_mw3_re = runtime_contract == MW3_RE_RUNTIME_CONTRACT
    if is_mw3_re:
        launcher_version_tuple = _parse_strict_version(launcher_version, 'paired launcher version')
        if launcher_version_tuple < MIN_MW3_RE_LAUNCHER_VERSION or launcher_version_tuple < mw3_re_min_launcher:
            raise ValueError('MW3-RE catalog requires a paired launcher version 1.0.73+ meeting the runtime minimum')

    output.mkdir(parents=True)
    # Verify exact snapshot bytes using installed trusted public keys before signing discovery.
    verify = output / 'verify-inputs.ps1'
    verify.write_text('''param([string]$Trust,[string]$Launcher,[string]$Runtime)
$ErrorActionPreference='Stop'
$keys=(Get-Content -LiteralPath $Trust -Raw | ConvertFrom-Json).public_keys
foreach($file in @($Launcher,$Runtime)) {
 $e=Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
 $pem=$keys.PSObject.Properties[$e.key_id].Value
 if(!$pem){throw 'Untrusted update key'}
 $rsa=[Security.Cryptography.RSA]::Create()
 try {
  $rsa.ImportFromPem($pem)
  if($rsa.KeySize -lt 3072 -or !$rsa.VerifyData([Convert]::FromBase64String($e.payload),[Convert]::FromBase64String($e.signature),[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.RSASignaturePadding]::Pss)){throw 'Invalid update signature'}
 } finally {$rsa.Dispose()}
}
''', encoding='utf-8')
    with tempfile.TemporaryDirectory() as snapshot_dir:
        snapshots = {}
        for target, _, raw_metadata, _, _, _ in verified_inputs:
            snap = Path(snapshot_dir) / (target + '.envelope')
            snap.write_bytes(raw_metadata)
            snapshots[target] = snap
        subprocess.run(['pwsh', '-NoProfile', '-File', str(verify), '-Trust', str(trust_file),
            '-Launcher', str(snapshots['launcher']), '-Runtime', str(snapshots['mw3'])], check=True)
    # Reject any input drift between verification and catalog signing.
    for _, source, _, metadata_pin, package, package_pin in verified_inputs:
        if pin(source) != metadata_pin or pin(package) != package_pin:
            raise ValueError('Update input drifted before catalog signing')

    now = datetime.now(timezone.utc).replace(microsecond=0)
    document = dict(schema_version=1, type='corecritical-release-catalog-v1', channel='playtest', sequence=sequence,
        issued_utc=now.isoformat(), expires_utc=(now + timedelta(days=30)).isoformat(), releases=releases)
    manifest_file = output / 'catalog.manifest.json'
    manifest_file.write_text(json.dumps(document, indent=2) + '\n', encoding='utf-8')
    envelope = output / 'catalog.json'
    signer = Path(__file__).resolve().parents[1] / 'mw3-remaster-launcher/sign_runtime_update.ps1'
    subprocess.run(['pwsh', '-NoProfile', '-File', str(signer), '-Manifest', str(manifest_file), '-SigningKey', str(signing_key), '-KeyId', key_id, '-OutputFile', str(envelope)], check=True)
    catalog_rel = 'playtest/mw3-re' if is_mw3_re else 'playtest'
    publication = dict(objects=objects,
        catalog=dict(source=str(envelope.resolve()), key=f'online-updates/catalogs/{catalog_rel}/catalog.json',
            archive_key=f'online-updates/catalogs/{catalog_rel}/{sequence}.json',
            public_path=f'/channels/{catalog_rel}/catalog.json', **pin(envelope)))
    (output / 'publication.json').write_text(json.dumps(publication, indent=2) + '\n', encoding='utf-8')
    print('Verified both signed package inputs and built signed catalog/publication inputs. No remote writes performed.')
    return publication


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--launcher', type=Path, required=True)
    p.add_argument('--runtime', type=Path, required=True)
    p.add_argument('--base-url', required=True)
    p.add_argument('--sequence', type=int, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--signing-key', type=Path, required=True)
    p.add_argument('--key-id', required=True)
    p.add_argument('--trust-file', type=Path, required=True)
    p.add_argument('--launcher-notes-file', type=Path)
    p.add_argument('--runtime-notes-file', type=Path)
    build_catalog(**vars(p.parse_args()))


if __name__ == '__main__':
    main()
