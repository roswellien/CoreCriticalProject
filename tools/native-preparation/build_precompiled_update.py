"""Build owner-authorized private precompiled MW3 updates for existing launchers.

Uses the existing native-preparer contract. The launcher verifies originals,
signature, ZIP and files, runs the signed copy tool, validates the complete
runtime and atomically selects it. No compiler or original image is packaged.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
import zipfile

MAX_METADATA_BYTES = 2 * 1024 * 1024
MAX_SIGNED_MANIFEST_BYTES = 1024 * 1024
MAX_PACKAGE_BYTES = 512 * 1024 * 1024
MAX_EXPANDED_UPDATE_BYTES = 2 * 1024**3
MAX_RUNTIME_BYTES = 4 * 1024**3
MAX_FILES = 20000
LEGACY_DEFAULT_MIN_LAUNCHER = '1.0.24'
MIN_MW3_RE_LAUNCHER_VERSION = (1, 0, 73)
RUNTIME_VERSION_PATH = 'metadata/runtime-version.txt'

_ID = re.compile(r'[a-z0-9][a-z0-9._-]{0,127}')
_NUMERIC_VERSION = re.compile(r'[0-9]+\.[0-9]+\.[0-9]+')
_STRICT_VERSION = re.compile(r'(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)')
_LEGACY_VERSION = re.compile(r'[0-9]+\.[0-9]+\.[0-9]+(?:-[a-zA-Z0-9]+(?:[.-][a-zA-Z0-9]+)*)?')
_SHA256 = re.compile(r'[0-9a-fA-F]{64}')
_COMMIT = re.compile(r'[0-9a-f]{40}')
_FIDELITYFX_FILES = frozenset((
    'resources/fidelityfx/amd_fidelityfx_loader_vk.dll',
    'resources/fidelityfx/amd_fidelityfx_upscaler_vk.dll',
    # AMD's licence allows the DLLs only together with its notice.
    'licenses/fidelityfx/license.md',
))
_EXPLOSION_RESOURCES = frozenset((
    'resources/blast-sheets/dust_burst.mw3h',
    'resources/blast-sheets/fireball_dome.mw3h',
    'resources/blast-sheets/fireball_radial.mw3h',
    'resources/blast-sheets/flames_burning.mw3h',
    'resources/blast-sheets/reactor_mushroom.mw3h',
    'resources/blast-sheets/smoke_billow.mw3h',
    'resources/blast-sheets/smoke_wisp.mw3h',
    'resources/stock-effect-lights.bin',
))


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _unlinked(path):
    path = Path(os.path.abspath(path))
    for ancestor in (path, *path.parents):
        try:
            attributes = ancestor.lstat()
        except FileNotFoundError:
            attributes = None
        if attributes is not None and (
            stat.S_ISLNK(attributes.st_mode)
            or getattr(attributes, 'st_file_attributes', 0) & 0x400
        ):
            raise ValueError('Linked package inputs or outputs are unsupported')
    return path


def _physical_path(path):
    """Resolve the deepest existing ancestor so overlap checks work when output is absent."""
    path = _unlinked(path)
    ancestor = path
    suffix = []
    while not ancestor.exists():
        if ancestor == ancestor.parent:
            break
        suffix.append(ancestor.name)
        ancestor = ancestor.parent
    _unlinked(ancestor)
    return ancestor.resolve().joinpath(*reversed(suffix))


def _paths_overlap(first, second):
    first_path = _physical_path(first)
    second_path = _physical_path(second)
    return first_path.is_relative_to(second_path) or second_path.is_relative_to(first_path)


def _regular(path):
    path = _unlinked(path)
    if not stat.S_ISREG(path.stat().st_mode):
        raise ValueError('Expected a regular file: ' + str(path))
    return path


def _directory(path):
    path = _unlinked(path)
    if not path.is_dir():
        raise ValueError('Expected an existing directory: ' + str(path))
    return path


def _safe_relative(value):
    if not isinstance(value, str) or not value or len(value) > 240 or '\\' in value:
        raise ValueError('Invalid runtime member')
    for part in value.split('/'):
        if (
            not part
            or part in ('.', '..')
            or part.endswith(('.', ' '))
            or any(ord(ch) < 32 or ch in '<>:"|?*' for ch in part)
            or re.fullmatch(
                r'CON(?:IN\$|OUT\$)?|PRN|AUX|NUL|COM[0-9¹²³]|LPT[0-9¹²³]',
                part.split('.')[0],
                re.IGNORECASE,
            )
        ):
            raise ValueError('Invalid runtime member')
    return value


def _load_strict_json(path, limit=MAX_METADATA_BYTES):
    def unique_pairs(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError('Duplicate JSON property in runtime manifest')
            result[key] = value
        return result

    with _regular(path).open('rb') as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError('Runtime metadata exceeds size limit')
    try:
        parsed = json.loads(data.decode('utf-8-sig', errors='strict'), object_pairs_hook=unique_pairs)
    except (json.JSONDecodeError, UnicodeError, RecursionError):
        raise ValueError('Invalid runtime manifest JSON') from None
    pending = [(parsed, 0)]
    while pending:
        value, depth = pending.pop()
        if depth > 64:
            raise ValueError('Runtime metadata exceeds nesting depth limit')
        if isinstance(value, dict):
            pending.extend((item, depth + 1) for item in value.values())
        elif isinstance(value, list):
            pending.extend((item, depth + 1) for item in value)
    if not isinstance(parsed, dict):
        raise ValueError('Runtime manifest must be a JSON object')
    return parsed


def _walk_regular_files(root):
    observed = set()
    for directory, folders, files in os.walk(root, followlinks=False):
        _directory(directory)
        for name in folders:
            _directory(Path(directory) / name)
        for name in files:
            path = _regular(Path(directory) / name)
            observed.add(path.relative_to(root).as_posix())
    return observed


def _parse_version_tuple(value, label):
    if not isinstance(value, str) or not value.isascii() or not _NUMERIC_VERSION.fullmatch(value):
        raise ValueError('Invalid ' + label)
    return tuple(int(part) for part in value.split('.'))


def _parse_strict_version(value, message):
    if (
        not isinstance(value, str)
        or not value.isascii()
        or len(value) > 32
        or not _STRICT_VERSION.fullmatch(value)
    ):
        raise ValueError(message)
    parts = tuple(int(part) for part in value.split('.'))
    if any(part > 0x7FFFFFFF for part in parts):
        raise ValueError(message)
    return parts


def _validate_schema2_manifest(manifest, runtime, version, minimum_launcher_version):
    expected_top = {'schema_version', 'engine', 'roles', 'dependencies', 'files', 'provenance', 'capabilities'}
    if set(manifest) != expected_top:
        raise ValueError('Schema 2 runtime manifest has missing or unknown fields')
    if manifest['engine'] != 'mw3-re':
        raise ValueError('Schema 2 updates require engine mw3-re')
    _parse_strict_version(
        version,
        'Schema 2 MW3-RE updates require a numeric game version, for example 1.2.3',
    )
    if minimum_launcher_version is None:
        raise ValueError('Schema 2 MW3-RE updates require an explicit compatible minimum launcher version')
    min_tuple = _parse_strict_version(minimum_launcher_version, 'Invalid minimum launcher version')
    if min_tuple < MIN_MW3_RE_LAUNCHER_VERSION:
        raise ValueError('Minimum launcher version is too old for schema 2 MW3-RE updates')

    roles = manifest['roles']
    if not isinstance(roles, dict):
        raise ValueError('Invalid schema 2 roles table')
    role_keys = set(roles)
    if not {'executable', 'profile'}.issubset(role_keys) or not role_keys.issubset(
        {'executable', 'profile', 'coordinator', 'python'}
    ):
        raise ValueError('Schema 2 roles table has missing or unknown fields')
    if ('coordinator' in role_keys) != ('python' in role_keys):
        raise ValueError('Coordinator and Python roles must occur together')
    closure_folded = set()
    for role_path in roles.values():
        _safe_relative(role_path)
        if role_path.casefold() == 'runtime.json' or role_path.casefold() in closure_folded:
            raise ValueError('Duplicate or self-referencing schema 2 role path')
        closure_folded.add(role_path.casefold())

    dependencies = manifest['dependencies']
    if not isinstance(dependencies, list) or len(dependencies) > MAX_FILES:
        raise ValueError('Invalid schema 2 dependencies table')
    for dep in dependencies:
        _safe_relative(dep)
        if dep.casefold() == 'runtime.json' or dep.casefold() in closure_folded:
            raise ValueError('Duplicate or role-overlapping schema 2 dependency')
        closure_folded.add(dep.casefold())

    manifest_files = manifest['files']
    if not isinstance(manifest_files, dict) or not 1 <= len(manifest_files) <= MAX_FILES:
        raise ValueError('Invalid schema 2 files table')
    aliases = set()
    runtime_total = 0
    for name, entry in manifest_files.items():
        _safe_relative(name)
        folded = name.casefold()
        if folded == 'runtime.json' or folded in aliases:
            raise ValueError('Schema 2 files table contains a self-pin or alias')
        aliases.add(folded)
        if not isinstance(entry, dict) or set(entry) != {'bytes', 'sha256'}:
            raise ValueError('Invalid schema 2 file pin: ' + name)
        size, digest = entry['bytes'], entry['sha256']
        if not _is_int(size) or not 0 < size <= MAX_RUNTIME_BYTES:
            raise ValueError('Invalid schema 2 file size: ' + name)
        if not isinstance(digest, str) or not _SHA256.fullmatch(digest):
            raise ValueError('Invalid schema 2 file hash: ' + name)
        runtime_total += size
        if runtime_total > MAX_RUNTIME_BYTES:
            raise ValueError('Schema 2 runtime exceeds 4 GiB limit')

    exact_closure = set(roles.values()) | set(dependencies)
    if exact_closure != set(manifest_files):
        raise ValueError('Schema 2 files table does not equal its declared roles and dependencies')

    provenance = manifest['provenance']
    if not isinstance(provenance, dict) or set(provenance) != {'source_commit', 'build_id', 'builder'}:
        raise ValueError('Invalid schema 2 provenance')
    if (
        not isinstance(provenance['source_commit'], str)
        or not _COMMIT.fullmatch(provenance['source_commit'])
        or not isinstance(provenance['build_id'], str)
        or not _ID.fullmatch(provenance['build_id'])
        or not isinstance(provenance['builder'], str)
        or not _ID.fullmatch(provenance['builder'])
    ):
        raise ValueError('Invalid schema 2 provenance values')

    capabilities = manifest['capabilities']
    if not isinstance(capabilities, dict) or len(capabilities) > 64:
        raise ValueError('Invalid schema 2 capabilities table')
    for cap_name, versions in capabilities.items():
        if not isinstance(cap_name, str) or not _ID.fullmatch(cap_name):
            raise ValueError('Invalid schema 2 capability name')
        if not isinstance(versions, list) or not 1 <= len(versions) <= 16:
            raise ValueError('Invalid schema 2 capability versions')
        seen_versions = set()
        for item in versions:
            if not _is_int(item) or not 0 < item <= 0x7FFFFFFF or item in seen_versions:
                raise ValueError('Invalid or repeated schema 2 capability version')
            seen_versions.add(item)

    if 'enhanced-explosions' in capabilities and not _EXPLOSION_RESOURCES.issubset(manifest_files):
        raise ValueError('Schema 2 enhanced-explosions runtime is missing declared explosion resources')
    if 'fsr-upscaling' in capabilities and not _FIDELITYFX_FILES.issubset(manifest_files):
        raise ValueError("Schema 2 fsr-upscaling runtime is missing AMD's FidelityFX files")

    if RUNTIME_VERSION_PATH not in manifest_files:
        raise ValueError('Schema 2 MW3-RE runtime is missing pinned metadata/runtime-version.txt')
    version_path = _regular(runtime / RUNTIME_VERSION_PATH)
    with version_path.open('rb') as stream:
        pinned_bytes = stream.read(128)
    if pinned_bytes != version.encode('ascii'):
        raise ValueError('Pinned metadata/runtime-version.txt does not match the update version')


def _verify_native_preview(stage_plan_tool, runtime):
    if stage_plan_tool is None:
        raise ValueError('Schema 2 MW3-RE updates require --stage-plan-tool for --verify-native-preview')
    tool = _regular(stage_plan_tool)
    result = subprocess.run(
        [str(tool), '--verify-native-preview', str(runtime)],
        capture_output=True,
        text=True,
        check=False,
        timeout=120,
    )
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or '').strip()[:400]
        raise ValueError('LauncherChecks --verify-native-preview failed' + (': ' + detail if detail else ''))


def _verify_archive_pins(archive, expected_files):
    with zipfile.ZipFile(archive, 'r') as target:
        infos = target.infolist()
        names = [info.filename for info in infos]
        if len(names) != len(expected_files) or set(names) != set(expected_files):
            raise ValueError('Archived update entries do not match pinned files')
        for info in infos:
            expected = expected_files[info.filename]
            if info.file_size != expected['bytes']:
                raise ValueError('Archived file size mismatch: ' + info.filename)
            hasher = hashlib.sha256()
            total = 0
            with target.open(info, 'r') as stream:
                while chunk := stream.read(65536):
                    total += len(chunk)
                    if total > expected['bytes']:
                        raise ValueError('Archived file exceeded pinned size: ' + info.filename)
                    hasher.update(chunk)
            if total != expected['bytes'] or hasher.hexdigest() != expected['sha256']:
                raise ValueError('Archived bytes do not match pin: ' + info.filename)


def pin(path):
    path = _regular(path)
    with path.open('rb') as stream:
        return dict(bytes=path.stat().st_size,
                    sha256=hashlib.file_digest(stream, 'sha256').hexdigest())


def package(runtime, preparer, game, output, version, sequence, signing_key, key_id,
            package_url='', minimum_launcher_version=None, stage_plan_tool=None):
    runtime, preparer, game, output = map(Path, (runtime, preparer, game, output))
    signing_key = Path(signing_key)
    stage_plan_tool = Path(stage_plan_tool) if stage_plan_tool is not None else None

    if not _is_int(sequence) or sequence < 1 or sequence > (1 << 63) - 1:
        raise ValueError('Sequence must be a positive signed 64-bit integer')
    _unlinked(output)
    if output.exists():
        raise ValueError('Use a fresh output directory and positive sequence')
    runtime = _directory(runtime)
    preparer = _regular(preparer)
    game = _directory(game)
    _unlinked(signing_key)
    if stage_plan_tool is not None:
        stage_plan_tool = _regular(stage_plan_tool)

    protected = [runtime, game, preparer, signing_key]
    if stage_plan_tool is not None:
        protected.append(stage_plan_tool)
    for source in protected:
        if _paths_overlap(output, source):
            if source == signing_key:
                raise ValueError('The private signing key must stay outside the update output')
            raise ValueError('Update output must not overlap its inputs')

    manifest = _load_strict_json(runtime / 'runtime.json')
    is_schema2 = _is_int(manifest.get('schema_version')) and manifest.get('schema_version') == 2
    if is_schema2:
        _validate_schema2_manifest(manifest, runtime, version, minimum_launcher_version)
        if stage_plan_tool is None:
            raise ValueError('Schema 2 MW3-RE updates require --stage-plan-tool for --verify-native-preview')
    else:
        if minimum_launcher_version is None:
            minimum_launcher_version = LEGACY_DEFAULT_MIN_LAUNCHER
        _parse_version_tuple(minimum_launcher_version, 'minimum launcher version')
        if not isinstance(version, str) or not version.isascii() or not _LEGACY_VERSION.fullmatch(version):
            raise ValueError('Use the public release version for update filenames, for example 1.0.34.mw3update')
        if manifest.get('precompiled_runtime_version') != 1:
            raise ValueError('An explicitly precompiled runtime is required')

    observed = _walk_regular_files(runtime)
    manifest_files = manifest.get('files')
    if not isinstance(manifest_files, dict) or observed != set(manifest_files) | {'runtime.json'}:
        raise ValueError('Runtime has missing or unregistered files')
    if len(observed) + 1 > MAX_FILES:
        raise ValueError('Update file count exceeds launcher limit')

    signing_key = _regular(signing_key)
    if _paths_overlap(runtime, signing_key) or signing_key.samefile(preparer):
        raise ValueError('Private signing key overlaps an archive input')
    for name in observed:
        if signing_key.samefile(runtime / name):
            raise ValueError('Private signing key overlaps an archive input')

    files = {'InstallPrecompiledRuntime.exe': pin(preparer)}
    sources = {'InstallPrecompiledRuntime.exe': preparer}
    runtime_bytes = 0
    for name in sorted(observed):
        relative_name = _safe_relative(name)
        if len(('Runtime/' + relative_name).encode('utf-16-le')) // 2 > 240:
            raise ValueError('Update member too long')
        source = _regular(runtime / name)
        actual = pin(source)
        if name != 'runtime.json':
            expected = manifest_files[name]
            if actual['bytes'] != expected['bytes'] or actual['sha256'].lower() != expected['sha256'].lower():
                raise ValueError('Runtime identity changed: ' + name)
            runtime_bytes += actual['bytes']
            if runtime_bytes > MAX_RUNTIME_BYTES:
                raise ValueError('Runtime exceeds 4 GiB limit')
        files['Runtime/' + name] = actual
        sources['Runtime/' + name] = source

    originals = {'MECH3.EXE': pin(game / 'MECH3.EXE')}
    if originals['MECH3.EXE']['sha256'] in {p['sha256'] for p in files.values()}:
        raise ValueError('Original executable must not be packaged')
    if sum(p['bytes'] for p in files.values()) > MAX_EXPANDED_UPDATE_BYTES:
        raise ValueError('Expanded update exceeds launcher limit')
    if is_schema2:
        _verify_native_preview(stage_plan_tool, runtime)

    output.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix='.staging-update-', dir=output.parent))
    try:
        archive = staging / (version + '.zip')
        with zipfile.ZipFile(archive, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as target:
            for name, source in sources.items():
                target.write(source, name)
        if any(pin(source) != files[name] for name, source in sources.items()):
            raise ValueError('Update inputs changed during packaging')
        _verify_archive_pins(archive, files)
        archive_pin = pin(archive)
        if archive_pin['bytes'] > MAX_PACKAGE_BYTES:
            raise ValueError('Compressed update exceeds launcher limit')
        update = dict(schema_version=1, game_id='mw3', version=version, sequence=sequence,
                      minimum_launcher_version=minimum_launcher_version,
                      preparation_contract='mw3-re-runtime-v1' if is_schema2 else 'mw3-local-runtime-v1',
                      package_url=package_url, package_bytes=archive_pin['bytes'],
                      package_sha256=archive_pin['sha256'], preparer='InstallPrecompiledRuntime.exe',
                      files=files, original_inputs=originals)
        manifest_bytes = (json.dumps(update, separators=(',', ':')) + '\n').encode('utf-8')
        if len(manifest_bytes) > MAX_SIGNED_MANIFEST_BYTES:
            raise ValueError('Update manifest exceeds signing limit')
        unsigned = staging / 'manifest.json'
        unsigned.write_bytes(manifest_bytes)
        signer = Path(__file__).resolve().parents[1] / 'mw3-remaster-launcher/sign_runtime_update.ps1'
        subprocess.run(['pwsh', '-NoProfile', '-File', str(signer), '-Manifest', str(unsigned),
                        '-SigningKey', str(signing_key), '-KeyId', key_id, '-OutputFile',
                        str(staging / (version + '.mw3update'))], check=True)
        receipt = dict(kind='private-precompiled-runtime-update', version=version,
                       sequence=sequence, files=len(files), package=archive_pin,
                       original_images_included=0, generation_required=False)
        (staging / 'package.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
        os.rename(staging, output)
        return receipt
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('runtime', 'preparer', 'game', 'output', 'signing-key'):
        parser.add_argument('--' + key, required=True, type=Path)
    for key in ('version', 'key-id'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--sequence', required=True, type=int)
    parser.add_argument('--package-url', default='')
    parser.add_argument('--minimum-launcher-version', default=None)
    parser.add_argument('--stage-plan-tool', default=None, type=Path)
    print(json.dumps(package(**vars(parser.parse_args())), indent=2))
