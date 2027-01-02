"""Preparation transactions with authored geometry and injected native/component tools.

The native seam cannot establish real admission. It checks the exact edited input
and records order; integration evidence must separately use the native executable.
"""

import copy
import hashlib
import json
import shutil
import sys
import tempfile
import threading
import types
import unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path[:0] = [str(TOOLS), str(TOOLS/'tests'), str(ROOT/'tools/packs')]
import donor_prepare_export as prepare
from donor_closure import SOILS, digest, inventory, record, write_json
from donor_definition import get, put
from test_donor_fit import authored_project, run_donor_fit, save_json
from mech_model_converter.core import convert


def fixture(root):
    request, settings = authored_project(root)
    definition = json.loads((ROOT/'tests/fixtures/donor-export/definition.json').read_text())
    definition[0][1] = ['true']
    # Every real mech has an armed loadout and names its cockpit.
    put(get(get(definition[0], 'configurations'), 'primary'), 'weapons', [['MGUN', 'firepoint02']])
    put(definition[0], 'hud', ['cage', ['mech_donor_hud', 0.0, 0.0, 0.0]])
    definition_record = save_json(root/'stock/definition.json', definition)
    summary = json.loads((root/'stock/stock-summary.json').read_text())
    summary['definition'] = definition_record
    summary_record = save_json(root/'stock/stock-summary.json', summary)
    imported_path = root/'donor/donor-import.json'
    settings['stock_summary'] = dict(path='stock/stock-summary.json', sha256=summary_record['sha256'])
    settings['donor_import'] = dict(path='donor/donor-import.json', sha256=digest(imported_path)['sha256'])
    save_json(root/'fit.json', settings)
    run_donor_fit(request)
    run = root/'fit/run-002'
    candidate = json.loads((run/'project.candidate.json').read_text())
    project = copy.deepcopy(candidate)
    for row in project['lods']:
        row['source'] = 'fit/run-002/'+row['source']
    save_json(root/'project.json', project)
    report = json.loads((run/'fit-report.json').read_text())
    combined = '\n'.join(report['inputs'][key]['sha256'] for key in ('import', 'summary', 'settings'))
    settings['accepted'] = dict(run='fit/run-002', candidate_sha256=report['candidate']['sha256'],
        report_sha256=digest(run/'fit-report.json')['sha256'],
        inputs_sha256=hashlib.sha256(combined.encode()).hexdigest(), preset_sha256=report['preset']['sha256'])
    save_json(root/'fit.json', settings)
    save_json(root/'loadout.json', dict(version=1, definition_sha256=None,
        configurations={}, equipment={}, canned_effects={}, omissions=[]))
    converted = root/'build/convert-20270101T0000000000000Z'
    convert(root/'project.json', converted)
    save_json(root/'studio.json', dict(version=1, type='mech', state='active',
        runs={'20270101T0000000000000Z': dict(timestamp='20270101T0000000000000Z', model=project['model'], directory='build/convert-20270101T0000000000000Z', project_hash=digest(root/'project.json')['sha256'])}))
    runtime, stock = root.parent/'mw3.exe', root.parent/'install'
    runtime.write_bytes(b'authored native executable identity')
    stock.mkdir()
    (stock/'zbd').mkdir()
    (stock/'Mech3.exe').write_bytes(b'authored stock executable')
    request = dict(version=1, project=str(root/'project.json'), source=None,
        summary=str(root/'stock/stock-summary.json'), definition=str(root/'stock/definition.json'),
        loadout=str(root/'loadout.json'), settings=str(root/'fit.json'), conversion=str(converted/'report.json'),
        normal_recipe=None, markers=None, engine_mode='development', output=str(root/'build/prepare-001'))
    save_json(root/'prepare.json', request)
    return root/'prepare.json', runtime, stock


def joints(*rows):
    """Build a small model tree from (name, parent name) rows."""
    nodes, index = [], {}
    for name, parent in rows:
        index[name] = len(nodes)
        parents = [] if parent is None else [index[parent]]
        for owner in parents:
            nodes[owner]['child_indices'].append(len(nodes))
        nodes.append(dict(name=name, parent_indices=parents, child_indices=[], model_index=7))
    return dict(nodes=nodes)


def parent_name(model, name):
    node = next(node for node in model['nodes'] if node['name'] == name)
    return model['nodes'][node['parent_indices'][0]]['name']


class RealMw3DataTests(unittest.TestCase):
    """Shapes found in MW3's own Bushwacker, which the made-up fixtures didn't have."""

    def test_head_muzzles_move_from_the_torso_to_the_head(self):
        model = joints(('hip', None), ('torso', 'hip'), ('head', 'torso'), ('rarm', 'torso'),
                       ('rhand', 'rarm'), ('firepoint01', 'rhand'), ('firepoint05', 'torso'),
                       ('firepoint10', 'torso'))
        prepare.hang_firepoints(model, dict(firepoint01='rarm', firepoint05='rtorso', firepoint10='head'))
        self.assertEqual(parent_name(model, 'firepoint10'), 'head')
        self.assertEqual(parent_name(model, 'firepoint05'), 'torso')
        self.assertEqual(parent_name(model, 'firepoint01'), 'rhand')
        for number, node in enumerate(model['nodes']):
            for child in node['child_indices']:
                self.assertEqual(model['nodes'][child]['parent_indices'], [number], node['name'])
            for parent in node['parent_indices']:
                self.assertEqual(model['nodes'][parent]['child_indices'].count(number), 1, node['name'])
        with self.assertRaisesRegex(ValueError, 'firepoint09'):
            prepare.hang_firepoints(model, dict(firepoint09='torso'))

    def test_far_model_gets_the_missing_toes_without_any_shape(self):
        close = joints(('hip', None), ('lfoot', 'hip'), ('rfoot', 'hip'), ('ltoe01', 'lfoot'), ('rtoe02', 'rfoot'))
        distant = joints(('hip', None), ('rfoot', 'hip'), ('lfoot', 'hip'), ('rtoe02', 'rfoot'))
        prepare.add_empty_toes(close, distant)
        self.assertEqual(len(distant['nodes']), 5)
        self.assertEqual(parent_name(distant, 'ltoe01'), 'lfoot')
        self.assertEqual(distant['nodes'][-1]['model_index'], -1)
        self.assertEqual(distant['nodes'][3]['model_index'], 7, 'an existing toe was changed')
        self.assertEqual(close['nodes'][3]['model_index'], 7, 'the close model was changed')

    def test_only_loadouts_without_weapons_are_left_out(self):
        armed, unarmed = ['weapons', [['MGUN', 'firepoint01']]], ['engine', ['rating', [275]]]
        definition = [['configurations', ['PRIMARY', armed, 'training1', unarmed, 'training2', armed]]]
        self.assertEqual(prepare.leave_out_unarmed_loadouts(definition), ['training1'])
        self.assertEqual(definition, [['configurations', ['PRIMARY', armed, 'training2', armed]]])
        with self.assertRaisesRegex(ValueError, 'None of the loadouts'):
            prepare.leave_out_unarmed_loadouts([['configurations', ['training1', unarmed]]])

    def test_borrowed_cage_gets_the_library_name_once(self):
        registry = dict(shares=[dict(kind='cockpit', stock='mech_old_hud')])
        definition = [['hud', ['cage', ['mech_old_hud', 0.0, 0.0, 0.0]]]]
        for _ in range(2):
            prepare.name_borrowed_cage(definition, registry)
            self.assertEqual(definition, [['hud', ['cage', ['mech_old_hud.flt', 0.0, 0.0, 0.0]]]])


class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        root = Path(self.temporary.name)/'project'
        root.mkdir()
        self.use_project(root)

    def use_project(self, root):
        """Write an authored project here. The Studio's own export checks start from one too."""
        self.root = root
        self.request, self.runtime, self.stock = fixture(self.root)
        self.order = []
        self.ranges = dict(saved=dict(run=[.8, 1.]), capped=dict(run=1.45))
        self.movements = {gait: dict(scale=1., hip_drop=.1, reduction=.05) for gait in prepare.GAITS}
        self.accept_movements(self.movements)

    def accept_movements(self, movements):
        """Record these movements as the ones shown in the accepted fit."""
        run = self.root/'fit/run-002'
        report = json.loads((run/'fit-report.json').read_text())
        item = save_json(run/report['gaits']['path'], dict(movements=movements))
        report['gaits'].update({key: item[key] for key in ('sha256', 'bytes') if key in report['gaits']})
        save_json(run/'fit-report.json', report)
        settings = json.loads((self.root/'fit.json').read_text())
        settings['accepted']['report_sha256'] = digest(run/'fit-report.json')['sha256']
        save_json(self.root/'fit.json', settings)

    def components(self, name):
        if name == 'donor_bases':
            def bases(request):
                self.order.append('bases')
                output = Path(request['output'])
                output.mkdir()
                fixture_root = ROOT/'tests/fixtures/complete-mech/payload/mod/zbd/mechlib'
                for source, dest in (('mech_bastion.flt.json', 'close.json'),
                                     ('mech_bastion_1.flt.json', 'distance.json'), ('materials.json', 'materials.json')):
                    shutil.copyfile(fixture_root/source, output/dest)
                return dict(ok=True, bases=[str(output/'close.json'), str(output/'distance.json')], materials=str(output/'materials.json'))
            return types.SimpleNamespace(build_native_bases=bases, __file__=__file__)
        if name == 'donor_gaits':
            def gaits(project, donors, targets, motions, chicken, scenes, output, *, definition):
                self.order.append('gaits')
                self.assertEqual(get(definition[0], 'max_mass'), [50])
                output.mkdir()
                for gait in prepare.GAITS:
                    source = ROOT/f'tests/fixtures/complete-mech/payload/mod/zbd/motion/bastion_{gait}.json'
                    shutil.copyfile(source, output/f'{project["model"]}_{gait}.json')
                return dict(accepted=True, complete=True, confirmation_required=True,
                            transitions=self.ranges, movements=copy.deepcopy(self.movements))
            return types.SimpleNamespace(prepare_gaits=gaits, __file__=__file__)
        raise AssertionError('Unexpected component '+name)

    def native(self, runtime, mode, source, stock, cancellation):
        self.assertEqual((runtime, stock), (self.runtime, self.stock))
        self.order.append(mode)
        if mode == '--inventory-mech-source':
            settings = json.loads((source/'inventory-input.json').read_text())
            model, roster = settings['model'], settings['roster']
            definition_path = f'payload/mod/zbd/reader/dfn_{roster}.zrd.json'
            definition = json.loads((source/definition_path).read_text())
            self.assertEqual(get(definition[0], 'skins'), ['Imported', []])
            self.assertEqual(get(get(get(get(definition[0], 'animations'), 'motion'), 'walk'), 'anim'), [model+'_walk'])
            return json.dumps(dict(version=1, model=model, roster=roster, omissions=[],
                definition=record(source/definition_path, definition_path), mod=record(source/'payload/mod/mod.txt', 'payload/mod/mod.txt'),
                own_resources={}, runtime=record(runtime, runtime.name), stock_inputs={}, worlds=['authored'],
                stock_services={}, soils=[dict(kind=kind, slot=slot, source='absent', name='soil'+slot.title())
                                          for kind in ('sound', 'effect') for slot in SOILS], failures=[])).encode()
        if mode == '--check-stock-shares':
            return b'stock-shares-v1: valid\n'
        return b'mech-source-v1: valid\n'

    def run_prepare(self):
        with patch.object(prepare, 'dependency', side_effect=self.components), patch.object(prepare, 'native', side_effect=self.native):
            return prepare.run_prepare_export(self.request, self.runtime, self.stock)

    def test_no_source_complete_transaction_and_provenance(self):
        before = inventory(self.root)
        result = self.run_prepare()
        self.assertTrue(result['ok'])
        self.assertEqual(self.order, ['bases', 'gaits', '--inventory-mech-source', '--check-stock-shares', '--check-mech-source'])
        source = Path(result['prepared_source'])
        self.assertEqual(Path(result['provenance']), source/'donor-provenance.json')
        provenance = json.loads(Path(result['provenance']).read_text())
        self.assertEqual(provenance['identity']['game'], 'file')
        self.assertEqual(set(provenance['omissions']), {'normal_maps', 'own_cockpit'})
        self.assertFalse((source/'payload/donor-provenance.json').exists())
        # Players see the project's own name, both in the game's mech list and in the pack list.
        name = ' '.join(word.capitalize() for word in json.loads((self.root/'project.json').read_text())['model'].split('_'))
        self.assertIn(f' title={name}\n', (source/'payload/mod/mod.txt').read_text())
        self.assertEqual(json.loads((source/'payload/pack.json').read_text())['name'], f'{name} (imported)')
        development = json.loads((source.parent/'development-preparation.json').read_text())
        self.assertEqual(development['source_files'], inventory(source))
        self.assertIn(str(self.runtime), development['input_files'])
        self.assertIn(str(self.stock/'Mech3.exe'), development['input_files'])
        self.assertFalse((self.root/'source').exists())
        for name, expected in before.items():
            if not expected['directory']:
                self.assertEqual(digest(self.root/name), expected, name)

    def test_too_high_speed_ranges_are_lowered_in_the_definition_only_where_needed(self):
        source = Path(self.run_prepare()['prepared_source'])
        definition = json.loads(next((source/'payload/mod/zbd/reader').glob('dfn_*.json')).read_text())
        motion = get(get(definition[0], 'animations'), 'motion')
        self.assertEqual(get(get(motion, 'run'), 'trans'), [.8, 1.])
        original = json.loads((self.root/'stock/definition.json').read_text())
        before = get(get(original[0], 'animations'), 'motion')
        self.assertEqual(get(get(motion, 'walk'), 'trans'), get(get(before, 'walk'), 'trans'))

    def test_movements_other_than_the_accepted_ones_are_refused(self):
        self.movements['trot']['hip_drop'] = .2
        with self.assertRaisesRegex(ValueError, 'trot movement differs'):
            self.run_prepare()

    def test_failure_does_not_publish_or_change_authored_inputs(self):
        before = inventory(self.root)
        with patch.object(prepare, 'dependency', side_effect=self.components), patch.object(prepare, 'native', side_effect=ValueError('inventory rejected')):
            with self.assertRaisesRegex(ValueError, 'inventory rejected'):
                prepare.run_prepare_export(self.request, self.runtime, self.stock)
        self.assertFalse((self.root/'build/prepare-001').exists())
        self.assertFalse(list((self.root/'build').glob('.prepare-*')))
        self.assertEqual(inventory(self.root), before)

    def test_an_input_that_changes_for_a_moment_is_not_used(self):
        definition = self.root/'stock/definition.json'
        original = definition.read_bytes()

        def change_then_fit(name):
            component = self.components(name)
            if name != 'donor_gaits':
                return component

            def prepare_gaits(*arguments, **named):
                report = component.prepare_gaits(*arguments, **named)
                definition.write_bytes(original.replace(b'50', b'55', 1))
                return report
            return types.SimpleNamespace(prepare_gaits=prepare_gaits, __file__=__file__)

        cap_ranges = prepare.cap_movement_ranges

        def put_back_then_cap(*arguments):
            definition.write_bytes(original)
            return cap_ranges(*arguments)

        self.assertIn(b'50', original)
        with patch.object(prepare, 'dependency', side_effect=change_then_fit), \
                patch.object(prepare, 'native', side_effect=self.native), \
                patch.object(prepare, 'cap_movement_ranges', side_effect=put_back_then_cap):
            with self.assertRaisesRegex(ValueError, 'definition.json'):
                prepare.run_prepare_export(self.request, self.runtime, self.stock)
        self.assertFalse((self.root/'build/prepare-001').exists())

    def test_only_the_checked_bytes_are_copied_and_a_change_names_its_folder(self):
        inputs = prepare.Inputs(self.root)
        mesh = self.root/'build/part.bwmesh'
        mesh.write_bytes(b'checked')
        inputs.add(mesh)
        inputs.copy(mesh, self.root/'build/copy.bwmesh')
        self.assertEqual((self.root/'build/copy.bwmesh').read_bytes(), b'checked')
        mesh.write_bytes(b'changed')
        with self.assertRaises(ValueError):
            inputs.copy(mesh, self.root/'build/other.bwmesh')
        with self.assertRaisesRegex(ValueError, 'changed: build/part.bwmesh'):
            inputs.current()
        mesh.unlink()
        with self.assertRaisesRegex(ValueError, 'missing: build/part.bwmesh'):
            inputs.current()

    def test_cancelling_after_the_last_check_publishes_nothing(self):
        cancellation = threading.Event()

        def cancel_at_the_end(runtime, mode, source, stock, token):
            result = self.native(runtime, mode, source, stock, token)
            if mode == '--check-mech-source':
                cancellation.set()
            return result
        with patch.object(prepare, 'dependency', side_effect=self.components), \
                patch.object(prepare, 'native', side_effect=cancel_at_the_end):
            with self.assertRaisesRegex(ValueError, 'cancelled'):
                prepare.run_prepare_export(self.request, self.runtime, self.stock, cancellation=cancellation)
        self.assertFalse((self.root/'build/prepare-001').exists())

    def test_optional_authored_source_remains_byte_identical(self):
        first = self.run_prepare()
        shutil.copytree(Path(first['prepared_source']), self.root/'source')
        before = inventory(self.root/'source')
        request = json.loads(self.request.read_text())
        request['source'] = str(self.root/'source')
        request['output'] = str(self.root/'build/prepare-002')
        save_json(self.request, request)
        second = self.run_prepare()
        self.assertTrue(second['ok'])
        self.assertEqual(inventory(self.root/'source'), before)

    def test_changed_conversion_refuses_before_components(self):
        report = json.loads((self.root/'build/convert-20270101T0000000000000Z/report.json').read_text())
        path = self.root/'build/convert-20270101T0000000000000Z'/report['lods'][0]['bwmesh']['path']
        path.write_bytes(path.read_bytes()+b'changed')
        with patch.object(prepare, 'dependency') as component, self.assertRaisesRegex(ValueError, 'Stale input'):
            prepare.run_prepare_export(self.request, self.runtime, self.stock)
        component.assert_not_called()

    def test_release_requires_assigned_engine_gate(self):
        request = json.loads(self.request.read_text())
        request['engine_mode'] = 'release'
        save_json(self.request, request)
        with patch.object(prepare, 'dependency') as component, self.assertRaisesRegex(ValueError, 'no assigned first release'):
            prepare.run_prepare_export(self.request, self.runtime, self.stock)
        component.assert_not_called()
        self.assertFalse(Path(request['output']).exists())

    def test_missing_real_component_refuses_by_name(self):
        missing = self.root/'absent-components'
        missing.mkdir()
        with patch.object(prepare, 'TOOLS', missing), self.assertRaisesRegex(ValueError, 'Missing donor_bases.py'):
            prepare.dependency('donor_bases')

    def test_editing_inventory_inputs_invalidates_collection(self):
        for resource in ('weapons', 'jumpjets'):
            def changed(runtime, mode, source, stock, cancellation):
                result = self.native(runtime, mode, source, stock, cancellation)
                if mode == '--inventory-mech-source':
                    definition = next((source/'payload/mod/zbd/reader').glob('dfn_*.json'))
                    document = json.loads(definition.read_text())
                    configuration = get(get(document[0], 'configurations'), 'primary')
                    put(configuration, 'weapons' if resource == 'weapons' else 'equipment',
                        [['MGUN', 'firepoint01']] if resource == 'weapons' else [['jjets', 'torso']])
                    save_json(definition, document)
                return result
            with self.subTest(resource=resource), patch.object(prepare, 'dependency', side_effect=self.components), patch.object(prepare, 'native', side_effect=changed):
                with self.assertRaisesRegex(ValueError, 'changed during native collection'):
                    prepare.run_prepare_export(self.request, self.runtime, self.stock)
            self.assertFalse((self.root/'build/prepare-001').exists())

    def test_mark_confirmation_binds_identity_lod_mesh_and_mount(self):
        marks = dict(version=1, fit_sha256='fit', loadout_sha256='loadout', lods=[
            dict(lod=lod, mesh_sha256='mesh'+str(lod), marks={'firepoint01':
                dict(confirmed=True, mount='lhand', position=[1, 2, 3], socket='left_muzzle')}) for lod in (0, 1)])
        args = ({'firepoint01': 'lhand'}, 'fit', 'loadout', ['mesh0', 'mesh1'])
        self.assertEqual(prepare.verify_marks(marks, *args), [{'firepoint01': [1, 2, 3]}]*2)
        for field, value in (('confirmed', False), ('mount', 'rhand'), ('position', [float('nan'), 0, 0])):
            changed = copy.deepcopy(marks)
            changed['lods'][1]['marks']['firepoint01'][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                prepare.verify_marks(changed, *args)
        marks['lods'][1]['mesh_sha256'] = 'changed'
        with self.assertRaisesRegex(ValueError, 'mesh changed'):
            prepare.verify_marks(marks, *args)


if __name__ == '__main__':
    unittest.main()
