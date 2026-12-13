"""Add authored lighting to verified local environment packs without regenerating textures."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import copy
import hashlib
import json
from pathlib import Path
import re
import shutil
import tempfile
import zipfile

from mission_lighting import MISSIONS, validate
from prepared_environment_packs import select, sha, REGISTRY


MAX_VERSION_COMPONENT = 2_147_483_647
LIGHTING_PATH = 'environment/lighting.json'


def parse_version(version, *, canonical=False):
    component_pattern = r'(?:0|[1-9][0-9]*)' if canonical else r'[0-9]+'
    version_pattern = rf'{component_pattern}\.{component_pattern}\.{component_pattern}'
    if not isinstance(version, str) or not re.fullmatch(version_pattern, version):
        raise ValueError('Version must be MAJOR.MINOR.PATCH (digits only)')
    components = tuple(int(part) for part in version.split('.'))
    # The launcher uses System.Version, whose components must fit an Int32.
    if any(component > MAX_VERSION_COMPONENT for component in components):
        raise ValueError(f'Version components must be in 0..{MAX_VERSION_COMPONENT}')
    return components


def store_container_available():
    """The store container needs compression.zstd, which exists from Python 3.14."""
    try:
        from compression import zstd
    except ImportError:
        return False
    return zstd is not None


def write_zip_pack(partial, manifest_bytes, manifest, generated, source_paths):
    """Write the pack as a classic zip container and verify it by reading it back."""
    with zipfile.ZipFile(partial,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=1,allowZip64=True) as archive:
        archive.writestr('pack.json',manifest_bytes)
        for name,pin in manifest['files'].items():
            if name in generated:archive.writestr(name,generated[name]);continue
            source_path=Path(source_paths[name]);before=source_path.stat();digest=hashlib.sha256()
            with source_path.open('rb') as stream,archive.open(name,'w',force_zip64=True) as dest:
                while chunk:=stream.read(1048576):digest.update(chunk);dest.write(chunk)
            after=source_path.stat()
            if digest.hexdigest()!=pin['sha256'] or (before.st_size,before.st_mtime_ns)!=(after.st_size,after.st_mtime_ns):
                raise ValueError('Source changed while packaging: '+name)
    with zipfile.ZipFile(partial) as archive:
        if len(archive.namelist())!=len(set(archive.namelist())) or set(archive.namelist())!={'pack.json',*manifest['files']}:
            raise ValueError('Archive member closure mismatch')
        for name,pin in manifest['files'].items():
            with archive.open(name) as stream:
                if archive.getinfo(name).file_size!=pin['bytes'] or hashlib.file_digest(stream,'sha256').hexdigest()!=pin['sha256']:
                    raise ValueError('Archive verification failed: '+name)


def write_store_pack(partial, manifest_bytes, manifest, generated, source_paths):
    """Write the pack as a store container and verify it by rebuilding every file.

    write_store takes source files on disk, so the registry and lighting file,
    which exist only in memory, are first written into a temporary folder next
    to the pack; the stat comparison catches a source rewritten, even with the
    same content, while the store is being written.
    """
    # Imported here so zip runs need no zstd module.
    import pack_store
    # write_store takes source files on disk, and the registry and lighting
    # file exist only in memory.
    generated_folder = Path(tempfile.mkdtemp(dir=partial.parent))
    try:
        sources = {}
        for name in manifest['files']:
            if name in generated:
                generated_path = generated_folder / name
                generated_path.parent.mkdir(parents=True, exist_ok=True)
                generated_path.write_bytes(generated[name])
                sources[name] = generated_path
            else:
                sources[name] = Path(source_paths[name])
        # write_store itself fails when content no longer matches its pack.json
        # hash; the stat comparison also catches a file rewritten with the same
        # content during packaging.
        before = {name: source.stat() for name, source in sources.items()}
        pack_store.write_store(partial, manifest_bytes, sources)
        for name, source in sources.items():
            after = source.stat()
            if before[name].st_size != after.st_size or before[name].st_mtime_ns != after.st_mtime_ns:
                raise ValueError('Source changed while packaging: ' + name)
        # read_store rebuilds every file and checks its size and SHA-256
        # against pack.json.
        stored_manifest, _blob_count = pack_store.read_store(partial)
        if stored_manifest != manifest:
            raise ValueError('Archive verification failed: pack.json')
    finally:
        shutil.rmtree(generated_folder, ignore_errors=True)


# The keys are the allowed --container names.
PACK_WRITERS = {'zip': write_zip_pack, 'store': write_store_pack}


def prepare_catalogs(selected, missions, training, host):
    catalogs = {}
    for operation in selected:
        if operation == 'training':
            # The native reader rejects Training mission keys; built-in profiles supply them.
            pack_missions = {}
            map_name = host['sun_preset']['map']
            if map_name not in training['maps']:
                raise ValueError(f'Training sun preset map missing from catalog: {map_name}')
            # Preserve the catalog default even when the host uses a preview preset.
            maps = {map_name: copy.deepcopy(training['maps'][map_name])}
        else:
            pack_missions = {key: missions[key] for key in sorted(MISSIONS[operation])}
            maps = {}
        data = dict(schema_version=1, missions=pack_missions, maps=maps)
        validate(data, operation)
        catalogs[operation] = data
    return catalogs


def prepare_manifests(selected, version, new_version):
    manifests = {}
    # Check every included pack before creating any output, including parallel archives.
    for operation, pack in selected.items():
        manifest = json.loads((Path(pack['root']) / 'pack.json').read_bytes())
        source_version = manifest.get('version')
        try:
            parsed_source_version = parse_version(source_version)
        except ValueError as error:
            raise ValueError(f'{operation}: unreadable source version {source_version!r}') from error
        if new_version <= parsed_source_version:
            raise ValueError(f'{operation}: version {version} must be newer than {source_version}')
        previous_lighting = pack['registry'].get('lighting')
        if previous_lighting and previous_lighting != LIGHTING_PATH:
            if previous_lighting not in manifest['files']:
                raise ValueError(
                    f'{operation}: old lighting path {previous_lighting!r} is missing from file table')
        manifests[operation] = manifest
    return manifests


def build(roots, profile_path, output, version, operations=None, container='zip'):
    new_version = parse_version(version, canonical=True)
    if container not in PACK_WRITERS:
        raise ValueError('Unknown pack container: ' + repr(container))
    if container == 'store' and not store_container_available():
        raise ValueError('The store container needs Python 3.14 or newer')
    profile_path=Path(profile_path);profile_bytes=profile_path.read_bytes()
    profile=json.loads(profile_bytes);host=profile['native'];output=Path(output)
    if output.exists():raise ValueError('Choose a fresh output directory')
    if 1 not in host.get('mission_environment_versions',[]) or sha(host['executable'])!=host['executable_sha256']:
        raise ValueError('A verified mission lighting host is required')
    selected=select([str(p) for p in roots],host)
    if operations is not None:
        requested_operations = set(operations)
        unknown_operations = requested_operations - selected.keys()
        if unknown_operations:
            raise ValueError('Operations not among selected roots: ' + ', '.join(sorted(unknown_operations)))
        selected = {operation: pack for operation, pack in selected.items() if operation in requested_operations}
    if not selected:
        raise ValueError('At least one pack must be selected')
    manifests = prepare_manifests(selected, version, new_version)
    source=Path(__file__).with_name('mission-lighting.json');source_bytes=source.read_bytes()
    missions=json.loads(source_bytes)['missions']
    catalog_source=Path(host['sun_preset']['source'])
    if not catalog_source.is_absolute():catalog_source=Path(__file__).resolve().parents[2]/catalog_source
    catalog_bytes=catalog_source.read_bytes();training=json.loads(catalog_bytes)
    catalogs = prepare_catalogs(selected, missions, training, host)
    output.mkdir(parents=True)

    def package(item):
        operation,pack=item
        data = catalogs[operation]
        registry = copy.deepcopy(pack['registry'])
        previous_lighting = registry.get('lighting')
        registry['lighting'] = LIGHTING_PATH
        generated={REGISTRY:(json.dumps(registry,indent=2)+'\n').encode(),
                   LIGHTING_PATH:(json.dumps(data,indent=2)+'\n').encode()}
        manifest = manifests[operation]
        manifest['version'] = version
        if previous_lighting and previous_lighting != LIGHTING_PATH:
            manifest['files'].pop(previous_lighting)
        manifest['native_payload']['reference_host_sha256']=host['executable_sha256']
        manifest['native_payload']['required_formats']=sorted(set(manifest['native_payload']['required_formats'])|{'MW34-lighting-v1'})
        for name,raw in generated.items():
            manifest['files'][name]=dict(bytes=len(raw),sha256=hashlib.sha256(raw).hexdigest())
        manifest['files'][LIGHTING_PATH]['format']='MW34-lighting-v1'
        path=output/(operation+'-textures-'+manifest['version']+'.mw3pack');partial=path.with_suffix('.partial')
        manifest_bytes = json.dumps(manifest, indent=2).encode()
        PACK_WRITERS[container](partial, manifest_bytes, manifest, generated, pack['paths'])
        partial.rename(path);print('Verified',path.name,flush=True)
        return dict(operation=operation,id=manifest['id'],path=str(path.resolve()),bytes=path.stat().st_size,sha256=sha(path),files=len(manifest['files']),container=container)
    with ThreadPoolExecutor(max_workers=2) as pool:results=list(pool.map(package,selected.items()))
    if profile_path.read_bytes()!=profile_bytes or source.read_bytes()!=source_bytes or catalog_source.read_bytes()!=catalog_bytes:
        raise ValueError('Authoring inputs changed during packaging')
    (output/'packs.json').write_text(json.dumps(dict(verified=True,host_sha256=host['executable_sha256'],packs=results),indent=2)+'\n')
    return results


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--roots',nargs='+',type=Path,required=True)
    parser.add_argument('--profile',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--version',required=True)
    parser.add_argument('--operations',nargs='+',choices=sorted(MISSIONS))
    parser.add_argument(
        '--container',
        choices=tuple(PACK_WRITERS),
        default='zip',
        help='archive layout: zip (default, installs on every launcher) or store '
        '(each texture stored once; needs a launcher that supports it)',
    )
    args = parser.parse_args()
    print(json.dumps(build(args.roots,args.profile,args.output,args.version,args.operations,container=args.container),indent=2))
