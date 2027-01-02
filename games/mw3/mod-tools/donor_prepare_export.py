"""Prepare a complete donor source in a fresh run, before any archive operation.

Executable paths belong to machine settings. Project inputs are immutable while
preparation runs; failure removes only this call's private temporary directory.
"""

from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
import math
import os
import re
import shutil
import sys
import tempfile
from pathlib import Path

from donor_closure import (digest, file_table, inventory, native, record, recipe_from_inventory,
                           relative, shares, stock_candidates, write_json)
from donor_definition import (GAITS, display_name, get, identities, pairs, prepare_definition, put, remove,
                              required_firepoints, require, roster_text, scalar)
from donor_engine_gates import GATES_PATH, development_minimum, release_minimum
from donor_provenance import output_records, role, write_provenance
from mw3_donor import _schema, decode, local_path

TOOLS = Path(__file__).resolve().parent


def dependency(name):
    """Load only shipped siblings; never search a project's import path."""
    path = TOOLS / (name + ".py")
    require(path.is_file(), f"Missing {name}.py. Install or merge that donor preparation component.")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


class Inputs:
    def __init__(self, root):
        self.root = root
        self.files = {}
        self.trees = {}
        self.patterns = {}
        self.stock = None
        self.stock_paths = set()

    def add(self, path):
        path = local_path(Path(path))
        item = digest(path)
        require(str(path) not in self.files or self.files[str(path)] == item,
                f"Input changed while collecting {path.name}.")
        self.files[str(path)] = item
        return path

    def tree(self, root):
        entries = inventory(root)
        require(root not in self.trees or self.trees[root] == entries, 'Preparation input tree changed.')
        self.trees[root] = entries
        for name, item in entries.items():
            if not item["directory"]:
                self.add(relative(root, name))

    def pattern(self, root, pattern):
        paths = set(root.rglob(pattern))
        self.patterns[root, pattern] = paths
        for path in sorted(paths):
            self.add(path)

    def watch_stock(self, root):
        self.stock = root
        self.stock_paths = stock_candidates(root)
        for path in sorted(self.stock_paths):
            self.add(path)

    def read(self, path, limit=64*1024*1024):
        return decode(self.read_bytes(path, limit), limit)

    def read_bytes(self, path, limit=64*1024*1024):
        """Read a file and compare these very bytes with the hash taken when it was checked."""
        path = self.add(path)
        require(path.stat().st_size <= limit, f"Input exceeds its size limit: {path.name}.")
        with path.open('rb') as stream:
            data = stream.read(limit + 1)
        require(len(data) <= limit, f'Input exceeds its size limit: {path.name}.')
        require(hashlib.sha256(data).hexdigest() == self.files[str(path)]["sha256"],
                f"Input changed: {path.name}.")
        return data

    def copy(self, path, destination):
        """Copy a file into the prepared source, if it still has the hash taken when it was checked."""
        path = self.add(path)
        copy_role(path, destination)
        require(digest(destination) == self.files[str(path)], f"Input changed: {path.name}.")

    def verified(self, root, entry):
        require(isinstance(entry, dict), "Missing recorded preparation input.")
        path = self.add(relative(root, entry["path"]))
        actual = self.files[str(path)]
        require(actual['sha256'] == entry['sha256']
                and ("bytes" not in entry or actual['bytes'] == entry['bytes']),
                f"Stale input {entry['path']}. Regenerate and confirm it.")
        return path

    def current(self):
        for root, expected in self.trees.items():
            require(inventory(root) == expected, 'Preparation input tree changed: '+root.name)
        for (root, pattern), paths in self.patterns.items():
            require(set(root.rglob(pattern)) == paths, 'Preparation tool inventory changed.')
        if self.stock is not None:
            require(stock_candidates(self.stock) == self.stock_paths, 'Stock input inventory changed.')
        for path, expected in self.files.items():
            path = Path(path)
            # Several folders hold files of the same name, so say which one it is.
            shown = path.relative_to(self.root).as_posix() if path.is_relative_to(self.root) else path.name
            require(path.is_file(), f"Preparation input is missing: {shown}.")
            require(digest(path) == expected, f"Preparation input changed: {shown}.")


def _project_file(root, name):
    path = local_path(Path(name))
    require(path.is_relative_to(root), f"Preparation input is outside the project: {path.name}.")
    return path


def read_inputs(request_path, runtime, stock):
    request_path = local_path(Path(request_path))
    request = decode(request_path.read_bytes(), 128*1024)
    _schema(request, 'prepare-export-request')
    project_path = local_path(Path(request['project']))
    root = project_path.parent
    require(project_path.name == 'project.json', 'Use the saved active project.json.')
    for field in ('summary', 'definition', 'loadout', 'settings', 'conversion', 'source', 'normal_recipe', 'markers'):
        if request[field] is not None:
            _project_file(root, request[field])
    require(Path(request['settings']) == root/'fit.json' and Path(request['loadout']) == root/'loadout.json',
            'Use project-root fit.json and loadout.json.')
    output = _project_file(root, request['output'])
    require(output.parent == root/'build' and not output.exists(),
            'Choose a new preparation run directly under the project build directory.')
    runtime, stock = local_path(Path(runtime)), local_path(Path(stock))
    require(not root.is_relative_to(stock) and not stock.is_relative_to(root),
            'Project and stock installation overlap.')
    inputs = Inputs(root)
    inputs.add(runtime)
    inputs.add(GATES_PATH)
    inputs.add(TOOLS.parents[2]/'LICENSE')
    executables = [path for path in stock.iterdir() if path.name.lower() in {'mech3.exe', 'mech3nocd.exe'}]
    require(len(executables) == 1, 'Select stock with one unambiguous original Mech3 executable.')
    inputs.add(executables[0])
    inputs.watch_stock(stock)
    # Pin the shipped implementation as well as its data contracts. Changes to a
    # helper after preparation invalidate desktop intake just like model edits.
    for folder, pattern in ((TOOLS, '*.py'), (TOOLS/'donor_data', '*.json'),
                            (TOOLS.parents[2]/'docs/packs/schemas', '*.json'),
                            (TOOLS.parents[2]/'tools/packs', '*.py')):
        inputs.pattern(folder, pattern)
    normal_helper = TOOLS.parents[2]/'tools/remaster-launcher/normal_materials.py'
    if normal_helper.is_file():
        inputs.add(normal_helper)
    project = inputs.read(project_path)
    settings = inputs.read(Path(request['settings']))
    _schema(settings, 'donor-fit')
    accepted = settings['accepted']
    require(isinstance(accepted, dict), 'Confirm the fitted project before preparing export.')
    studio = inputs.read(root/'studio.json')
    require(studio.get('state') == 'active', 'Save and confirm the active donor project.')
    run = relative(root, accepted['run'])
    candidate_path = inputs.verified(run, dict(path='project.candidate.json', sha256=accepted['candidate_sha256']))
    report_path = inputs.verified(run, dict(path='fit-report.json', sha256=accepted['report_sha256']))
    candidate, report = inputs.read(candidate_path), inputs.read(report_path)
    _schema(report, 'donor-fit-report')
    require(not report['refusals'], 'The accepted fit report contains refusals. Correct the fit.')
    inputs.verified(run, report['preset'])
    require(report['preset']['sha256'] == accepted['preset_sha256'], 'Accepted preset changed.')
    combined = '\n'.join(report['inputs'][key]['sha256'] for key in ('import', 'summary', 'settings'))
    require(hashlib.sha256(combined.encode('ascii')).hexdigest() == accepted['inputs_sha256'],
            'Accepted fit input identity changed.')
    for key in ('model', 'motion_donor', 'rig', 'target_height'):
        require(project.get(key) == candidate.get(key), f'Accepted project {key} changed. Reconfirm the fit.')
    require(settings['model'] == project['model'] and settings['motion_donor'] == project['motion_donor'],
            'Selected model or motion donor changed. Reconfirm the fit.')
    require(settings['target_height'] is None or settings['target_height'] == project['target_height'],
            'Selected height changed. Reconfirm the fit.')
    summary_path = inputs.verified(root, settings['stock_summary'])
    require(summary_path == Path(request['summary']), 'Request summary differs from the accepted fit.')
    summary = inputs.read(summary_path)
    _schema(summary, 'stock-summary')
    require(summary['motion_donor'] == project['motion_donor'], 'Motion donor snapshot changed.')
    definition_path = inputs.verified(summary_path.parent, summary['definition'])
    require(definition_path == Path(request['definition']), 'Request definition differs from the stock snapshot.')
    imported_path = inputs.verified(root, settings['donor_import'])
    imported = inputs.read(imported_path)
    _schema(imported, 'donor-import')
    for key, selected in (('import', imported_path), ('summary', summary_path)):
        require(inputs.verified(root, report['inputs'][key]) == selected, 'Fit input reference changed.')
    for folder in (run, imported_path.parent, summary_path.parent):
        inputs.tree(folder)
    for item in summary['stock_inputs'].values():
        inputs.verified(stock, item)
    for item in summary['controllers'] + list(summary['motions'].values()):
        inputs.verified(summary_path.parent, item)
    for item in report['lods']:
        inputs.verified(run, item)
    loadout = inputs.read(Path(request['loadout']))
    _schema(loadout, 'donor-loadout')
    expected_loadout = settings['loadout_sha256']
    # An empty pending loadout has no digest yet. Any saved edit needs binding.
    edits = any(loadout[key] for key in ('configurations', 'equipment', 'canned_effects', 'omissions'))
    require(expected_loadout == inputs.files[str(Path(request['loadout']))]['sha256']
            or expected_loadout is None and not edits, 'Saved loadout changed. Review the fit and save it again.')
    conversion_path = Path(request['conversion'])
    conversion = inputs.read(conversion_path)
    require(conversion['model'] == project['model'] and conversion.get('target_height') == project['target_height'],
            'HD conversion belongs to another fitted model or height.')
    registered = [entry for entry in studio.get('runs', {}).values()
                  if relative(root, entry['directory']) == conversion_path.parent]
    require(len(registered) == 1 and registered[0]['project_hash'] == digest(project_path)['sha256'],
            'HD conversion is not registered for the current saved project.')
    require(len(conversion['lods']) == 2 and [row['lod'] for row in conversion['lods']] == [0, 1],
            'Both converted HD LODs are required.')
    for row in conversion['lods']:
        for key in ('bwmesh', 'bwtex'):
            inputs.verified(conversion_path.parent, row[key])
    for row in project['materials'].values():
        if row.get('image'):
            inputs.add(relative(root, row['image']))
    if request['normal_recipe'] is not None:
        recipe = inputs.read(Path(request['normal_recipe']))
        for entry in recipe.values():
            if isinstance(entry, dict) and 'file' in entry:
                inputs.add(relative(root, entry['file']))
    if request['markers'] is not None:
        inputs.read(Path(request['markers']))
    for name in ('normal-maps.json', 'markers.json'):
        if (root/name).is_file():
            require(request['normal_recipe' if name == 'normal-maps.json' else 'markers'] == str(root/name),
                    f'Use the current project-root {name}.')
    if request['source'] is not None:
        require(Path(request['source']) == root/'source', 'Only the optional authored source/ is allowed.')
        inputs.tree(root/'source')
    return request, inputs, project, settings, run, summary, imported, loadout, conversion


def require_confirmed_movements(fit_report, run, prepared):
    """Export only the movements that the person saw in the report of the fit they accepted."""
    changes = ('scale', 'hip_drop', 'reduction')
    shown = decode(relative(run, fit_report['gaits']['path']).read_bytes())
    require(digest(relative(run, fit_report['gaits']['path']))['sha256'] == fit_report['gaits']['sha256'],
            'The movement report of the accepted fit changed.')
    for gait, movement in prepared['movements'].items():
        before = shown['movements'].get(gait)
        require(before is not None and all(before[key] == movement[key] for key in changes),
                f'The {gait} movement differs from the accepted fit. Fit and accept the mech again.')


def cap_movement_ranges(definition, ranges):
    """Lower speed ranges the game's pack check refuses; the fit report lists each of them."""
    motion = get(get(definition[0], 'animations'), 'motion')
    for gait in ranges['capped']:
        put(get(motion, gait), 'trans', list(ranges['saved'][gait]))


def verify_marks(markers, required, fit_hash, loadout_hash, mesh_hashes):
    if not required:
        return [{}, {}]
    require(isinstance(markers, dict), 'Missing confirmed firepoints. Confirm every required mark in both LODs.')
    require(set(markers) == {'version', 'fit_sha256', 'loadout_sha256', 'lods'} and markers['version'] == 1,
            'Unsupported project marker state.')
    require(markers['fit_sha256'] == fit_hash and markers['loadout_sha256'] == loadout_hash,
            'Firepoint confirmations are stale. Confirm them for the current fit and loadout.')
    require(isinstance(markers['lods'], list) and len(markers['lods']) == 2, 'Firepoints need both LODs.')
    result = []
    for lod, row in enumerate(markers['lods']):
        require(set(row) == {'lod', 'mesh_sha256', 'marks'} and row['lod'] == lod
                and row['mesh_sha256'] == mesh_hashes[lod], f'LOD {lod} marker mesh changed.')
        require(isinstance(row['marks'], dict) and set(row['marks']) == set(required),
                f'LOD {lod} requires every firepoint by stable identity.')
        positions = {}
        for identity, owner in required.items():
            mark = row['marks'][identity]
            require(set(mark) == {'confirmed', 'mount', 'position', 'socket'} and mark['confirmed'] is True,
                    f'LOD {lod} {identity} is unconfirmed. Confirm the mark before export.')
            require(mark['mount'] == owner, f'LOD {lod} {identity} has the wrong mount.')
            point = mark['position']
            require(isinstance(point, list) and len(point) == 3
                    and all(type(value) in (int, float) and math.isfinite(value) for value in point),
                    f'LOD {lod} {identity} has an invalid position.')
            require(mark['socket'] is None or isinstance(mark['socket'], str), 'Invalid socket identity.')
            positions[identity] = point
        result.append(positions)
    return result


def copy_role(source, destination):
    before = digest(source)
    local_path(destination)
    require(not destination.exists(), f'Duplicate prepared destination: {destination.name}.')
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)
    require(digest(source) == before == digest(destination), 'Artifact changed during copying.')


def authored_eject(source, model):
    # These are authored primitives, not decoded stock effects or replacement jets.
    for template, filename in (('eject.json', f'{model}_eject.json'),
                               ('eject.flt.json', f'{model}_eject.flt.json')):
        path = TOOLS/'donor_data/effects'/template
        value = decode(path.read_bytes())
        def rename(item):
            if isinstance(item, str):
                return item.replace('bastion_print', model+'_eject').replace('bastion_eject', model+'_eject')
            if isinstance(item, list):
                return [rename(child) for child in item]
            if isinstance(item, dict):
                return {key: rename(child) for key, child in item.items()}
            return item
        write_json(source/'payload/mod/zbd/anim'/filename, rename(value))


def merge_cockpit(stage, source, project_root, project, model, run, bases, conversion, definition, registry):
    """Append an explicitly selected own cockpit; absent selection keeps stock HUD."""
    if project.get('cockpit') is None:
        return None
    module = dependency('donor_cockpit')
    section = stage/'cockpit-section.json'
    write_json(section, project['cockpit'])
    request = dict(version=1, run=str(run), bases=bases['output'], conversion=str(conversion),
                   output=str(stage/'cockpit'), section=str(section), project=str(project_root))
    overlays = source/'payload/mod/zbd/named-overlays.json'
    if overlays.exists():
        request['overlays'] = str(overlays)
    result = module.prepare_cockpit(request)
    require(result.get('ok') is True and result.get('mode') == 'own', 'Own cockpit preparation refused.')
    report = decode(Path(result['report']).read_bytes())
    require(report['model'] == project['model'] and report['eye']['box']['eye_inside'] is True,
            'Own cockpit eye or model identity is invalid.')
    old_model = project['model']
    def rename(value):
        if isinstance(value, str):
            value = value.replace(f'mech-model:{old_model}', f'mech-model:{model}')
            value = value.replace(f'mech_{old_model}_', f'mech_{model}_')
            if value.startswith(old_model+'_') or value.startswith(old_model+'-'):
                value = model+value[len(old_model):]
            return value.replace('/'+old_model+'_', '/'+model+'_').replace('/'+old_model+'-', '/'+model+'-')
        if isinstance(value, list):
            return [rename(item) for item in value]
        if isinstance(value, dict):
            return {key: rename(item) for key, item in value.items()}
        return value
    files = result['files']
    material_path = source/'payload/mod/zbd/mechlib/materials.json'
    previous_materials = decode(material_path.read_bytes())
    appended = decode((stage/'cockpit/materials.json').read_bytes())
    require(appended[:len(previous_materials)] == previous_materials, 'Cockpit changed exterior material indices.')
    for name, item in files.items():
        if not item['payload']:
            continue
        original = relative(stage/'cockpit', name)
        require(record(original, name) == dict(path=name, bytes=item['bytes'], sha256=item['sha256']),
                'Cockpit output digest changed.')
        if name in {'materials.json', f'mech_{old_model}_hud.flt.json'}:
            destination = source/'payload/mod/zbd/mechlib'/rename(name)
        elif name == 'named-overlays.json':
            destination = overlays
        elif name.startswith('images/'):
            destination = source/'payload/mod'/rename(name)
        else:
            destination = source/'payload/visuals'/rename(name)
        local_path(destination)
        if destination.exists():
            require(destination in {material_path, overlays}, 'Duplicate cockpit destination.')
            destination.unlink()
        if original.suffix == '.json':
            write_json(destination, rename(decode(original.read_bytes())))
        else:
            copy_role(original, destination)
    visual = rename(decode((stage/'cockpit/cockpit-visual.json').read_bytes()))
    require(visual.get('kind') == 'cockpit' and visual.get('needs_gameplay') is True,
            'Own cockpit visual binding is invalid.')
    eye = report['eye']
    # Parse only the two emitted native property lines. These are data, never
    # instructions, and neither a default eye nor nonfinite coordinates qualifies.
    match = re.fullmatch(r'\s*"camera"\s*\(\s*"attach"\s*\(\s*"desired_pos"\s*\(([^()]*)\)\s*\)\s*\)\s*', eye['definition_line'])
    require(match is not None, 'Cockpit report has an invalid eye.definition_line.')
    position = [float(value) for value in match.group(1).split()]
    require(len(position) == 3 and all(math.isfinite(value) for value in position) and position != [0, 2, 0],
            'Cockpit eye is invalid.')
    cage = re.fullmatch(r'\s*"hud"\s*\(\s*"cage"\s*\(\s*"([a-zA-Z0-9_]+)"\s*\)\s*\)\s*', eye['cage_line'])
    require(cage is not None, 'Cockpit report has an invalid eye.cage_line.')
    put(get(get(definition[0], 'camera'), 'attach'), 'desired_pos', position)
    put(get(definition[0], 'hud'), 'cage', [rename(cage.group(1))])
    registry['shares'] = [entry for entry in registry['shares'] if entry['kind'] != 'cockpit']
    return visual


def hang_firepoints(base, required):
    """Hang every muzzle under the part that its definition names.

    MW3's own mechs hang the head's muzzles on the torso. The source check wants them under
    the head, and only accepts the torso for the side torsos, which have no part of their own.
    The marked position is written afterwards, so moving a node here doesn't move the muzzle.
    """
    nodes = base['nodes']
    index = {node['name'].lower(): number for number, node in enumerate(nodes)}
    for name, part in required.items():
        part = 'torso' if part in ('ltorso', 'rtorso') else part
        require(name in index and part in index, f'{name} or its part {part} is missing from the base model.')
        muzzle, owner = index[name], index[part]
        ancestor = muzzle
        while ancestor != owner and nodes[ancestor]['parent_indices']:
            ancestor = nodes[ancestor]['parent_indices'][0]
        if ancestor == owner:
            continue
        for parent in nodes[muzzle]['parent_indices']:
            nodes[parent]['child_indices'].remove(muzzle)
        nodes[muzzle]['parent_indices'] = [owner]
        nodes[owner]['child_indices'].append(muzzle)


def leave_out_unarmed_loadouts(definition):
    """Remove loadouts without a weapon and return their names.

    MW3's Bushwacker has one for the Training missions. An imported mech isn't used there,
    and the source check refuses a loadout that can't fight.
    """
    configurations = get(definition[0], 'configurations')
    unarmed = [name for name, loadout in pairs(configurations).items() if not get(loadout, 'weapons')]
    require(len(unarmed) < len(pairs(configurations)), 'None of the loadouts has a weapon.')
    for name in unarmed:
        remove(configurations, name)
    return unarmed


def add_empty_toes(close, distant):
    """Give the far model the close model's toe joints, with nothing attached.

    The falling and getting-up movements are borrowed from MW3 and name the toes. MW3's far
    models have none, but the source check wants a joint for every part that a movement names.
    An empty joint draws nothing, so the far model looks the same.
    """
    names = {node['name'].lower() for node in distant['nodes']}
    for toe in close['nodes']:
        if not re.fullmatch(r'[lr]toe[0-9]{2}', toe['name'].lower()) or toe['name'].lower() in names:
            continue
        foot = close['nodes'][toe['parent_indices'][0]]['name'].lower()
        owner = next((number for number, node in enumerate(distant['nodes'])
                      if node['name'].lower() == foot), None)
        require(owner is not None, f"The far model has no {foot} for {toe['name']}.")
        joint = dict(copy.deepcopy(toe), model_index=-1, parent_indices=[owner], child_indices=[])
        distant['nodes'][owner]['child_indices'].append(len(distant['nodes']))
        distant['nodes'].append(joint)


def name_borrowed_cage(definition, registry):
    """Name the cage of a borrowed cockpit as MW3's model library does, with ".flt".

    MW3's own definitions leave the ending out. The game only needs the "hud" block and
    never looks the name up, but the source check compares it with the cockpit's real parts.
    """
    borrowed = [entry['stock'] for entry in registry['shares'] if entry['kind'] == 'cockpit']
    require(len(borrowed) == 1, 'A borrowed cockpit needs exactly one stock cockpit share.')
    cage = get(get(definition[0], 'hud'), 'cage')
    require(isinstance(cage, list) and cage and isinstance(cage[0], str), 'The definition has no HUD cage.')
    if cage[0].lower() == borrowed[0].lower():
        cage[0] = borrowed[0] + '.flt'


def run_prepare_export(request_path, runtime, stock, *, blender=None, cancellation=None):
    require(cancellation is None or not cancellation.is_set(), 'Preparation cancelled.')
    request, inputs, project, settings, run, summary, imported, loadout, conversion = read_inputs(request_path, runtime, stock)
    root = inputs.root
    runtime, stock = Path(runtime), Path(stock)
    roster, model = identities(project['model'])
    if request['source'] is not None:
        authored_recipe = inputs.read(Path(request['source'])/'mech-source.json')
        _schema(authored_recipe, 'mech-source')
        roster, model = authored_recipe['roster'], authored_recipe['model']
        identities(model)
    require(re.fullmatch(r'[a-z0-9_-]{1,19}', roster), 'Roster exceeds its 19-byte identity limit.')
    gates = ['stock_shares_v1'] + (['cockpit_visual_v1'] if project.get('cockpit') else [])
    minimum = development_minimum() if request['engine_mode'] == 'development' else release_minimum(gates)
    # Resolve real required components before creating output. Test fixtures can
    # inject these calls, but product code never fabricates controller or gait data.
    bases_module = dependency('donor_bases')
    gaits_module = dependency('donor_gaits')
    normal_module = dependency('donor_surfaces') if request['normal_recipe'] is not None else None
    output = Path(request['output'])
    output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix='.prepare-', dir=output.parent))
    try:
        source = stage/'source'
        if request['source'] is None:
            source.mkdir()
        else:
            shutil.copytree(Path(request['source']), source)
            require(inventory(source) == inventory(Path(request['source'])), 'Authored source changed while copying.')
            # Existing closure identities must already match; replacing arbitrary
            # old payloads would silently retain untraversed stock resources.
            old = decode((source/'mech-source.json').read_bytes())
            require(old['model'] == model and old['roster'] == roster,
                    'Authored source identities differ from this donor export.')
            # Replace only generated roles in our private copy; user-authored
            # effects/media remain, and native admission must traverse them.
            for name, entry in inventory(source).items():
                if entry['directory']:
                    continue
                if role(name) in {'recipe', 'provenance', 'manifest', 'licence', 'roster',
                                  'definition', 'stock-shares', 'native-base', 'native-motion',
                                  'native-materials', 'hd-mesh', 'hd-textures', 'hd-normals', 'hd-marks'}:
                    (source/name).unlink()
        inputs.current()
        bases = bases_module.build_native_bases(dict(version=1, run=str(run),
            conversion=str(Path(request['conversion']).parent), output=str(stage/'bases'),
            expect={'project.candidate.json': settings['accepted']['candidate_sha256'],
                    'fit-report.json': settings['accepted']['report_sha256']}))
        require(bases.get('ok') is True, 'donor_bases.py refused the accepted fit.')
        inputs.current()
        donors = [inputs.read(relative(Path(request['summary']).parent, item['path'])) for item in summary['controllers']]
        targets = [inputs.read(run/f'controller-{lod}.json') for lod in (0, 1)]
        motions = {gait: inputs.read(relative(Path(request['summary']).parent, summary['motions'][gait]['path'])) for gait in GAITS}
        scenes = [inputs.read(relative(root, row['source'])) for row in project['lods']]
        original_definition = inputs.read(Path(request['definition']))
        chicken = str(scalar(original_definition[0], 'chicken')).lower() in {'true', '1'}
        gait_report = gaits_module.prepare_gaits(project, donors, targets, motions, chicken, scenes,
                                                stage/'gaits', definition=original_definition)
        require(gait_report.get('accepted') is True and gait_report.get('complete') is True
                and set(gait_report['movements']) == set(GAITS), 'donor_gaits.py did not qualify all six movements.')
        require_confirmed_movements(inputs.read(run/'fit-report.json'), run, gait_report)
        definition = prepare_definition(inputs.read_bytes(Path(request['definition'])), loadout, model)
        cap_movement_ranges(definition, gait_report['transitions'])
        unarmed = leave_out_unarmed_loadouts(definition)
        omissions = list(loadout['omissions'])
        required = required_firepoints(definition)
        markers = inputs.read(Path(request['markers'])) if request['markers'] else None
        positions = verify_marks(markers, required, settings['accepted']['report_sha256'],
            digest(root/'loadout.json')['sha256'], [row['bwmesh']['sha256'] for row in conversion['lods']])
        base_models = [decode(Path(path).read_bytes()) for path in bases['bases']]
        add_empty_toes(*base_models)
        for lod in (0, 1):
            base = base_models[lod]
            if required:
                firepoint = dependency('build_firepoint_pack') if (TOOLS/'build_firepoint_pack.py').is_file() else None
                if firepoint is None:
                    marker_path = TOOLS/'muzzle-marker-studio/build_firepoint_pack.py'
                    require(marker_path.is_file(), 'Missing packaged firepoint translation helper.')
                    spec = importlib.util.spec_from_file_location('donor_firepoint_writer', marker_path)
                    firepoint = importlib.util.module_from_spec(spec)
                    spec.loader.exec_module(firepoint)
                fitted_mesh = relative(Path(request['conversion']).parent, conversion['lods'][lod]['bwmesh']['path'])
                refs = firepoint.reference_frames(inputs.read_bytes(fitted_mesh, 512*1024*1024))
                hang_firepoints(base, required)
                base, mounts = firepoint.update_positions(base, positions[lod], refs)
                if lod == 0:
                    close_mounts = mounts
                else:
                    require(mounts == close_mounts, 'Close and distant firepoints have different mounts.')
            for node in base['nodes']:
                for suffix in ('', '_1'):
                    if node['name'].lower() == f"mech_{project['model']}{suffix}.flt":
                        node['name'] = f'mech_{model}{suffix}.flt'
            suffix = '_1' if lod else ''
            write_json(source/f'payload/mod/zbd/mechlib/mech_{model}{suffix}.flt.json', base)
        copy_role(Path(bases['materials']), source/'payload/mod/zbd/mechlib/materials.json')
        for gait in GAITS:
            copy_role(stage/'gaits'/f"{project['model']}_{gait}.json", source/f'payload/mod/zbd/motion/{model}_{gait}.json')
        for name in (f'{model}_eject.json', f'{model}_eject.flt.json'):
            path = source/'payload/mod/zbd/anim'/name
            if path.exists():
                local_path(path)
                path.unlink()
        authored_eject(source, model)
        registry = shares(roster, model, project['motion_donor'], omissions, definition)
        effect_overlays = source/'payload/mod/zbd/named-overlays.json'
        effect_overlay_data = decode(effect_overlays.read_bytes()) if effect_overlays.is_file() else None
        cockpit_visual = merge_cockpit(stage, source, root, project, model, run, bases,
            Path(request['conversion']).parent, definition, registry)
        if cockpit_visual is None:
            name_borrowed_cage(definition, registry)
        write_json(source/'payload/mod/zbd/mech-stock-shares.json', registry)
        definition_relative = f'payload/mod/zbd/reader/dfn_{roster}.zrd.json'
        write_json(source/definition_relative, definition)
        name_in_game = display_name(project['model'], imported)
        (source/'payload/mod/mod.txt').write_text(roster_text(definition, roster, model, name_in_game), encoding='utf-8', newline='\n')
        visuals = [cockpit_visual] if cockpit_visual else []
        normals = None
        if normal_module is not None:
            normals = normal_module.prepare_surfaces(dict(version=1,
                conversion=str(Path(request['conversion']).parent), recipe=request['normal_recipe'], output=str(stage/'normals')))
            require(normals.get('ok') is True, 'donor_surfaces.py refused the normal recipe.')
        for lod, row in enumerate(conversion['lods']):
            files = {}
            for kind, extension, key in (('mesh', 'bwmesh', 'bwmesh'), ('textures', 'bwtex', 'bwtex')):
                destination = f'visuals/{model}-lod{lod}.{extension}'
                inputs.copy(relative(Path(request['conversion']).parent, row[key]['path']), source/'payload'/destination)
                files[kind] = destination
            if normals is not None:
                require(len(normals['normals']) == 2, 'Normal preparation requires both LOD results.')
                normal_path = local_path(Path(normals['normals'][lod]))
                require(normal_path.parent == stage/'normals', 'Normal output escapes its preparation run.')
                normal_report = decode(Path(normals['report']).read_bytes())
                require(normal_report['model'] == project['model'], 'Normal material identities changed.')
                destination = f'visuals/{model}-lod{lod}.bwnrm'
                copy_role(normal_path, source/'payload'/destination)
                files['normals'] = destination
            visuals.append(dict(target=f'mech-model:{model}', kind='model', lod=lod, needs_gameplay=True, files=files))
        inputs.current()
        inventory_source = stage/'inventory-input'
        inventory_source.mkdir()
        write_json(inventory_source/'inventory-input.json', dict(version=1, roster=roster, model=model, omissions=omissions))
        for name, item in inventory(source).items():
            if not item['directory'] and (name == definition_relative or name == 'payload/mod/mod.txt'
                    or '/anim/' in name or name.endswith('mech-stock-shares.json')):
                copy_role(source/name, inventory_source/name)
        # Inventory traverses effect resources, not cockpit resources. Keep the
        # effect overlay table captured before the cockpit appends its images.
        if effect_overlay_data is not None:
            write_json(inventory_source/'payload/mod/zbd/named-overlays.json', effect_overlay_data)
            for field in ('images', 'sounds'):
                for entry in effect_overlay_data.get(field, []):
                    media = 'payload/mod/' + entry['file']
                    copy_role(relative(source, media), relative(inventory_source, media))
        before_inventory = inventory(inventory_source)
        native_result = native(runtime, '--inventory-mech-source', inventory_source, stock, cancellation)
        stock_report = decode(native_result, 16*1024*1024)
        recipe = recipe_from_inventory(stock_report, roster, model, omissions, registry)
        require(inventory(inventory_source) == before_inventory, 'Inventory input changed during native collection.')
        require(stock_report['definition'] == record(inventory_source/definition_relative, definition_relative)
                and stock_report['mod'] == record(inventory_source/'payload/mod/mod.txt', 'payload/mod/mod.txt'),
                'Native inventory is stale for this definition or roster.')
        require({item['path'] for item in stock_report['stock_inputs'].values()}
                == {path.relative_to(stock).as_posix() for path in inputs.stock_paths},
                'Native inventory does not cover the independently selected stock inputs.')
        for item in stock_report['own_resources'].values():
            require(record(relative(inventory_source, item['path']), item['path']) == item,
                    'Native inventory own-resource digest changed.')
        for item in stock_report['stock_inputs'].values():
            # Single-stock preparation: the collector uses game-relative paths.
            inputs.verified(stock, item)
        require(stock_report['runtime'] == record(runtime, runtime.name), 'Inventory runtime identity differs.')
        write_json(stage/'stock-inventory.json', stock_report)
        write_json(source/'mech-source.json', recipe)
        manifest = dict(schema_version=3, game_id='mw3', id=f'donor-{model}', name=f'{name_in_game} (imported)',
                        version='0.1.0', gameplay=dict(root='mod'), min_engine_version=minimum, visuals=visuals)
        licence = ('Imported model, textures and derived geometry retain their source rights.\n'
                   f"Source: {imported['identity']['game']}; build: {imported['identity']['build']}\n"
                   'MW3-derived definitions, controllers and motions retain their original rights.\n'
                   'Stock-shared resources are references to the installed game; their bytes are not included.\n'
                   'Project-authored interoperability tooling and eject primitives are MIT licensed.\n'
                   'The tooling licence does not relicense imported or game-derived content.\n')
        licence += '\nProject-authored interoperability tooling and eject primitives:\n'
        licence += inputs.read_bytes(TOOLS.parents[2]/'LICENSE').decode('utf-8')
        if request['source'] is not None:
            authored_notice = Path(request['source'])/'payload/LICENSE.txt'
            licence += '\nAuthor-supplied notice from the existing source:\n' + inputs.read_bytes(authored_notice, 512*1024).decode('utf-8')
        (source/'payload/LICENSE.txt').write_text(licence, encoding='utf-8', newline='\n')
        file_table(source/'payload', manifest)
        write_json(source/'payload/pack.json', manifest)
        tools = [dict(name=path.stem.replace('.', '_'), version='1', sha256=digest(path)['sha256'])
                 for path in (Path(__file__), TOOLS/'donor_definition.py', TOOLS/'donor_closure.py',
                              TOOLS/'donor_provenance.py', Path(bases_module.__file__), Path(gaits_module.__file__))]
        fit_report = inputs.read(run/'fit-report.json')
        tools = list(fit_report['tools']) + tools
        provenance_inputs = {f'input_{index:04}': record(Path(path), Path(path).relative_to(root).as_posix())
                             for index, path in enumerate(inputs.files) if Path(path).is_relative_to(root)}
        omitted = {name: 'Explicit saved visual/voice omission.' for name in omissions}
        if normals is None:
            omitted['normal_maps'] = 'No supplied normal recipe.'
        if cockpit_visual is None:
            omitted['own_cockpit'] = 'Use the explicit stock cockpit.hud share.'
        settings_hash = digest(Path(request['settings']))['sha256']
        transformations = [
            dict(operation='adopt-import-snapshot', inputs=[item['sha256'] for item in imported['inputs'].values()],
                 outputs=[imported['exterior']['sha256'], imported['skeleton']['sha256']], settings_sha256=settings_hash),
            dict(operation='adopt-accepted-fit', inputs=[item['sha256'] for item in fit_report['inputs'].values()],
                 outputs=[fit_report['candidate']['sha256']] + [item['sha256'] for item in fit_report['lods']], settings_sha256=settings_hash),
            dict(operation='native-base-build', inputs=[settings['accepted']['candidate_sha256']] +
                    [row['bwmesh']['sha256'] for row in conversion['lods']],
                 outputs=[digest(path)['sha256'] for path in (source/'payload/mod/zbd/mechlib').glob('*.json')], settings_sha256=settings_hash),
            dict(operation='gait-transfer', inputs=[item['sha256'] for item in summary['motions'].values()],
                 outputs=[digest(source/f'payload/mod/zbd/motion/{model}_{gait}.json')['sha256'] for gait in GAITS], settings_sha256=settings_hash),
            dict(operation='saved-definition-edits', inputs=[summary['definition']['sha256'], digest(root/'loadout.json')['sha256']],
                 outputs=[digest(source/definition_relative)['sha256']], settings_sha256=settings_hash)]
        write_provenance(source, imported, summary, provenance_inputs, tools,
                         settings_hash, omitted, transformations)
        candidate_before = inventory(source)
        stock_result = native(runtime, '--check-stock-shares', source/'payload/mod', stock, cancellation)
        require('stock-shares-v1: valid' in stock_result.decode('utf-8').splitlines(),
                'Native stock-share admission did not report valid.')
        complete_result = native(runtime, '--check-mech-source', source, stock, cancellation)
        require('mech-source-v1: valid' in complete_result.decode('utf-8').splitlines(),
                'Native complete-source admission did not report valid.')
        require(inventory(source) == candidate_before, 'Prepared source changed during native admission.')
        inputs.current()
        outputs = output_records(source)
        outputs['provenance'] = dict(record(source/'donor-provenance.json', 'donor-provenance.json'), role='provenance')
        for item in outputs.values():
            item['path'] = 'source/' + item['path']
        report = dict(version=1, run=output.name, engine_mode=request['engine_mode'], prepared_source='source',
            inventory=record(stage/'stock-inventory.json', 'stock-inventory.json'),
            provenance=record(source/'donor-provenance.json', 'source/donor-provenance.json'),
            inputs={f'input_{index:04}': value for index, value in enumerate(provenance_inputs.values())},
            runtime=record(runtime, runtime.name), stock_inputs=stock_report['stock_inputs'], outputs=outputs,
            tools=tools, warnings=[f'Left out the loadout {name}: it has no weapons.' for name in unarmed])
        _schema(report, 'prepare-export-report')
        write_json(stage/'prepare-export-report.json', report)
        if request['engine_mode'] == 'development':
            write_json(stage/'development-preparation.json', dict(version=1, engine_mode='development',
                project_root=str(root), runtime_path=str(runtime), stock_root=str(stock),
                source_files=inventory(source), input_files=inputs.files))
        require(cancellation is None or not cancellation.is_set(), 'Preparation was cancelled.')
        local_path(output)
        require(not output.exists(), 'Preparation output appeared while preparing.')
        stage.rename(output)
        return dict(ok=True, prepared_source=str(output/'source'), report=str(output/'prepare-export-report.json'),
                    inventory=str(output/'stock-inventory.json'), provenance=str(output/'source/donor-provenance.json'))
    finally:
        if stage.exists():
            shutil.rmtree(stage)
