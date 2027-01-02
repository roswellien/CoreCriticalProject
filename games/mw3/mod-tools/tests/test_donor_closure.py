"""Native inventory outcomes must be complete before they become a recipe."""

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS.parents[2] / "tools/packs")]
from donor_closure import EFFECTS, inventory, recipe_from_inventory, relative, shares
from donor_definition import display_name, identities, prepare_definition, get, roster_text


class ClosureTests(unittest.TestCase):
    def test_authored_eject_preserves_geometry_and_consumer_names(self):
        from donor_prepare_export import authored_eject
        fixture = TOOLS.parents[2]/'tests/fixtures/donor-export'
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            authored_eject(root, 'new')
            node = json.loads((root/'payload/mod/zbd/anim/new_eject.flt.json').read_text())
            expected = json.loads((fixture/'eject.flt.json').read_text())
            self.assertEqual(node['models'], expected['models'])
            self.assertEqual(node['nodes'][0]['name'], 'new_eject.flt')
            effect = json.loads((root/'payload/mod/zbd/anim/new_eject.json').read_text())
            self.assertEqual(effect['anim_name'], 'new_eject')
            self.assertEqual(effect['nodes'][0]['name'], node['nodes'][0]['name'])
            event = effect['sequences'][0]['events'][0]['data']['ObjectActiveState']
            self.assertEqual(event['node'], node['nodes'][0]['name'])
            self.assertTrue(event['state'])

    def test_inventory_requires_complete_soils_and_worlds(self):
        from donor_closure import SOILS
        file = dict(path='input.json', bytes=1, sha256='a'*64)
        report = dict(version=1, roster='new', model='new', omissions=[], definition=file,
                      mod=file, own_resources={}, runtime=file, stock_inputs={},
                      worlds=['world1', 'world2'], failures=[],
                      stock_services={'service': dict(kind='effect', name='effect', source='stock',
                                                     worlds=['world1', 'world2'], evidence=[])},
                      soils=[dict(kind=kind, slot=slot, source='absent', name='soil'+slot.title())
                             for kind in ('sound', 'effect') for slot in SOILS])
        recipe = recipe_from_inventory(report, 'new', 'new', [])
        self.assertEqual(len(recipe['soils']), 22)
        self.assertEqual(recipe['stock_services'], [dict(kind='effect', name='effect', source='stock')])
        # The mech's own effects and its stock shares are listed too, but don't belong in the recipe.
        own = dict(own=dict(kind='effect', name='new_eject', source='own', worlds=[], evidence=[]))
        shared = dict(shared=dict(kind='effect', name='old_destroy', source='stock',
                                  worlds=['world1', 'world2'], evidence=[]),
                      voice=dict(kind='sound', name='mech_old', source='stock', worlds=[], evidence=[]))
        registry = dict(shares=[dict(kind='effect', stock='Old_destroy'), dict(kind='voice', stock='mech_old')])
        for name, extra, shares in (('own', own, None), ('shared', shared, registry)):
            extended = copy.deepcopy(report)
            extended['stock_services'].update(extra)
            with self.subTest(extra=name):
                self.assertEqual(recipe_from_inventory(extended, 'new', 'new', [], shares), recipe)
        for fault in ('soil', 'world', 'failure', 'identity'):
            changed = copy.deepcopy(report)
            if fault == 'soil':
                changed['soils'][-1] = changed['soils'][0]
            elif fault == 'world':
                changed['stock_services']['service']['worlds'].pop()
            elif fault == 'failure':
                changed['failures'] = [dict(reason='missing node', context='effect')]
            else:
                changed['roster'] = 'wrong'
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                recipe_from_inventory(changed, 'new', 'new', [])

    def test_model_names_cannot_enter_reserved_namespaces(self):
        for value in ("soil", "icon", "Bad", "has-dash", "a" * 16):
            with self.subTest(value=value), self.assertRaises(ValueError):
                identities(value)
        for value in ("bushwacker", "a" * 15):
            roster, model = identities(value)
            self.assertLessEqual(len(model), 15)
            self.assertLessEqual(len(roster), 19)
            self.assertNotEqual(model, value)

    def test_stock_shares_are_exact_and_gaits_are_owned(self):
        expected = json.loads((TOOLS.parents[2]/'tests/fixtures/donor-export/expectations-v1.json').read_text())
        rows = shares("new", "new", "thor", [], [])['shares']
        self.assertEqual(len(EFFECTS), expected['effect_shares'])
        self.assertEqual(len(rows), 46)
        self.assertEqual({r['slot'] for r in rows if r['kind'] == 'motion'},
                         set(expected['shared_actions']))
        self.assertEqual(len([r for r in rows if r['kind'] == 'effect']), 33)
        self.assertFalse(any(r['kind'] == 'voice' for r in shares('new', 'new', 'thor', ['chassis_voice'], [])['shares']))

    def test_paths_and_case_collisions(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name in ('../a', '/a', 'a//b', 'a\\b', 'x:y', './a'):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    relative(root, name)
            (root/'file').write_bytes(b'one')
            before = inventory(root)
            (root/'file').write_bytes(b'two')
            self.assertNotEqual(before, inventory(root))

    def test_definition_edits_preserve_gameplay_and_remove_images(self):
        from donor_definition import put
        document = [["clan", ["false"], "max_mass", [50], "weight_class", ["medium"],
                     "skins", ["Stock", ["stock_image"]], "damage", ["stock_damage"],
                     "animations", ["canned", ["narc", ["narc_shroud"]],
                                    "motion", ["walk", ["trans", [.1, .9]]]],
                     "configurations", ["primary", ["equipment", [["sink", "head"]],
                                                     "armor", ["head", [5]]]]]]
        raw = json.dumps(document).encode()
        import hashlib
        loadout = dict(version=1, definition_sha256=hashlib.sha256(raw).hexdigest(),
                       configurations={"primary": {"armor": {"head": 8}}},
                       equipment={"item": dict(configuration="primary", kind="sink", location="head", count=2, remove=False)},
                       canned_effects={}, omissions=["narc_visual"])
        prepared = prepare_definition(raw, loadout, "new")
        self.assertEqual(get(prepared[0], 'skins'), ['Imported', []])
        self.assertIsNone(get(prepared[0], 'damage'))
        animations = get(prepared[0], 'animations')
        self.assertEqual(get(get(get(animations, 'motion'), 'walk'), 'trans'), [.1, .9])
        self.assertEqual(get(get(get(animations, 'motion'), 'walk'), 'anim'), ['new_walk'])
        self.assertIsNone(get(get(animations, 'canned'), 'narc'))
        configuration = get(get(prepared[0], 'configurations'), 'primary')
        self.assertEqual(get(configuration, 'equipment'), [['sink', 'head'], ['sink', 'head']])
        self.assertEqual(get(get(configuration, 'armor'), 'head'), [8])
        roster = roster_text(prepared, 'new', 'new', 'New X1')
        self.assertIn('mech=new', roster)
        self.assertEqual(roster.splitlines()[0], 'name=New X1')
        self.assertTrue(roster.endswith(' title=New X1\n'))
        self.assertEqual(json.loads(raw), document)
        loadout['definition_sha256'] = '0'*64
        with self.assertRaisesRegex(ValueError, 'digest'):
            prepare_definition(raw, loadout, 'new')

    def test_name_in_the_game_comes_from_the_project_and_the_variant(self):
        def imported(variant):
            return dict(identity=dict(game='mw5', edition=None, build=f'4.26.2 | {variant} | 59d0'))
        model_file = dict(identity=dict(game='file', edition=None, build='glb'))
        self.assertEqual(display_name('bushwacker', imported('Bushwacker/BSW-X1')), 'Bushwacker X1')
        self.assertEqual(display_name('nova', imported('Nova/NVA-PRIME')), 'Nova PRIME')
        # A name that already holds the variant does not repeat it.
        self.assertEqual(display_name('bushwacker_x1', imported('Bushwacker/BSW-X1')), 'Bushwacker X1')
        self.assertEqual(display_name('my_mech', model_file), 'My Mech')
        self.assertEqual(display_name('my_mech', dict(identity=dict(game='file', edition=None, build=None))), 'My Mech')
        # The name is written into a line of mod.txt, so a recorded variant cannot add a line to it.
        self.assertEqual(display_name('nova', imported('Nova/NVA-A\nmech=x')), 'Nova Amechx')

    def test_two_imports_of_one_variant_have_different_names(self):
        bushwacker = dict(identity=dict(game='mw5', edition=None, build='4.26.2 | Bushwacker/BSW-X1 | 59d0'))
        names = {display_name(model, bushwacker) for model in ('bushwacker', 'red_bushwacker')}
        self.assertEqual(names, {'Bushwacker X1', 'Red Bushwacker X1'})


if __name__ == '__main__':
    unittest.main()
