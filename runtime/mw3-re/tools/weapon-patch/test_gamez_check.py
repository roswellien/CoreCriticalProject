#!/usr/bin/env python3
"""check_gamez.py and web/gamez-check.js on the same made-up worlds: each must give the expected problems, and both
the very same output. The page's zip reader must give check_gamez.py's read_files' texts (stored and deflated). The
table's whole-number keys are held to the game's JSON readers. Then each `rule:` line is switched off, in either
file, and the cases must catch it.

    python3 tools/weapon-patch/test_gamez_check.py [--no-breaks]

Needs Python 3 and Node 18 or later. No game files: every world here is made up.
"""
import copy
import importlib.util
import io
import json
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parent.parent / 'src'
sys.dont_write_bytecode = True  # the breaks load several copies of one file
PY, JS = HERE / 'check_gamez.py', HERE / 'web' / 'gamez-check.js'
FILES = ('metadata.json', 'textures.json', 'materials.json', 'models.json', 'nodes.json')


# ---- the made-up world ----

def node(name, cls, parents, children, model=-1, data=None):
    return {'name': name, 'model_index': model, 'parent_indices': parents, 'child_indices': children,
            'data': cls if data is None else {cls: data}}


def world():
    """Nine nodes: the world (its child 5 listed, 6 in a partition), window, camera, display, light, a tower with a
    gun (8) under it, a rock, one free slot (7) whose next is the list's end."""
    tri = {'vertices': [{'x': 0.0, 'y': 0.0, 'z': 0.0}, {'x': 1.0, 'y': 0.0, 'z': 0.0}, {'x': 0.0, 'y': 1.0, 'z': 0.0}],
           'normals': [{'x': 0.0, 'y': 0.0, 'z': 1.0}],
           'polygons': [{'vertex_indices': [0, 1, 2], 'normal_indices': [0, 0, 0],
                         'vertex_colors': [{'r': 255.0, 'g': 255.0, 'b': 255.0}] * 3,
                         'materials': [{'material_index': 0, 'uv_coords': None}]}]}
    return {
        'metadata.json': {'material_array_size': 10, 'model_array_size': 10, 'node_array_size': 20,
                          'node_last_free': 7},
        'textures.json': [{'name': 'rock.tif'}, {'name': 'sky.tif', 'mip_index': -1}],
        'materials.json': [{'Textured': {'texture_index': 0, 'soil': 'Default', 'cycle': None}},
                           {'Colored': {'color': {'r': 1.0, 'g': 1.0, 'b': 1.0}, 'alpha': 255}},
                           {'Textured': {'texture_index': 1, 'cycle': {'texture_indices': [0, 1], 'speed': 1.0}}}],
        'models.json': [tri, copy.deepcopy(tri)],
        'nodes.json': [
            node('world1', 'World', [], [5], data={'light_indices': [4], 'sound_indices': [],
                                                   'partitions': [[{'x': 0, 'z': 0, 'node_indices': [6]}]]}),
            node('window1', 'Window', [], [], data={'origin_x': 0}),
            node('camera1', 'Camera', [], [], data={'world_index': 0, 'window_index': 1, 'focus_node_xy': -1,
                                                    'focus_node_xz': -1}),
            node('display', 'Display', [], [], data={'origin_x': 0}),
            node('sunlight', 'Light', [], [], data={'parent_indices': [0]}),
            node('tower', 'Object3d', [0], [8], model=0, data={'unk': 0.0}),
            node('rock', 'Object3d', [0], [], model=1, data={'unk': 0.0}),
            node('free1', 'Empty', [9], []),
            node('gun', 'Object3d', [5], [], model=-1, data={'unk': 0.0}),
        ],
    }


def anim_def(node_, anim, root, **lists):
    d = {'name': node_, 'anim_name': anim, 'anim_root_name': root, 'activation': 'OnCall'}
    for k in ('objects', 'nodes', 'lights', 'puffers', 'dynamic_sounds', 'static_sounds', 'activ_prereqs'):
        d[k] = lists.get(k)
    d['reset_state'] = {'events': lists.get('reset', []), 'pointer': 0}
    d['sequences'] = [{'name': 'seq1', 'events': lists.get('events', [])}]
    return d


def refs(*names):
    return [{'name': n, 'ptr': 0} for n in names]


def event(kind, **fields):
    return {'start': None, 'data': {kind: fields}}


def full():
    """The made-up world with its anim files and weapons.json: the tower fires (its light, found again by name in
    its own nodes, and a connector drawing the gun's flash), the gun's flash waits on the tower and the gun under it,
    the rock falls under the world; one script; one weapon using the flash and the rock."""
    w = world()
    w['anim/metadata.json'] = {'mission': 'Test', 'gravity': -9.8,
                               'anim_def_names': ['tower-tower_fire', 'gun-gun_flash', 'rock-rock_fall'],
                               'script_names': ['si-script-000.zan'], 'anim_list': []}
    w['anim/tower-tower_fire.json'] = anim_def(
        'tower', 'tower_fire', 'tower', objects=refs('tower'), nodes=refs('tower_light'), lights=refs('tower_light'),
        events=[event('CallObjectConnector', name='gun_flash', from_node={'name': 'tower', 'pos': True})])
    w['anim/gun-gun_flash.json'] = anim_def(
        'gun', 'gun_flash', 'gun', nodes=refs('tower_light'),
        activ_prereqs=[{'Parent': {'name': 'tower', 'required': True, 'active': True, 'ptr': 0}},
                       {'Parent': {'name': 'gun', 'required': True, 'active': True, 'ptr': 0}},
                       {'Animation': {'name': 'tower_fire', 'required': True}}])
    w['anim/rock-rock_fall.json'] = anim_def('rock', 'rock_fall', 'world1', objects=refs('rock', 'world1'))
    w['anim/si-script-000.zan.json'] = {'name': 'si-script-000.zan', 'frames': []}
    w['weapons.json'] = [['VERSION', [2], 'BALLISTICS', [
        'Gun1', ['FIRE', ['ANIMATION', ['gun_flash', 1], 'MODEL', ['rock']],
                 'IMPACT', ['default', ['DAMAGE_ANIM_ON_HEALTH', [[0.5, 'rock_fall']]]]],
        'Gun2', ['FLYOUT', ['MODEL_ANIMATION', ['tower_fire']]]]]]
    return w


def texts(w):
    """As unzbd writes them: two-space indents, letters outside ASCII as they are."""
    return {name: json.dumps(v, indent=2, ensure_ascii=False) + '\n' for name, v in w.items()}


def line_of(text, needle, nth=1):
    at = -1
    for _ in range(nth):
        at = text.index(needle, at + 1)
    return text.count('\n', 0, at) + 1


def line_of_after(text, needle, after=None):
    start = text.index(after) if after else 0
    return text.count('\n', 0, text.index(needle, start)) + 1


def item_line(text, i):
    """The line item i of the top list starts on, in a two-space-indented file."""
    n = -1
    for k, line in enumerate(text.split('\n')):
        if re.match(r'  [\[{"0-9-]', line):
            n += 1
            if n == i:
                return k + 1
    raise IndexError(i)


def cases():
    out = []

    def case(name, w, expected, edit=None):
        t = texts(w)
        if edit:
            t = edit(t)
        out.append({'name': name, 'files': t, 'expected': expected(t) if callable(expected) else expected})

    def nodes_line(i):
        return lambda t: item_line(t['nodes.json'], i)

    case('a good world', world(), [])
    w = world()
    case('Z0 not JSON', w, lambda t: [('Z0', 'nodes.json', line_of(t['nodes.json'], '"tower"') + 1, None)],
         edit=lambda t: {**t, 'nodes.json': t['nodes.json'].replace('"name": "tower",', '"name": "tower"', 1)})
    w = world()
    case('Z0 a comma before }', w, lambda t: [('Z0', 'metadata.json', 6, None)],
         edit=lambda t: {**t, 'metadata.json': t['metadata.json'].replace('"node_last_free": 7', '"node_last_free": 7,')})
    w = world()
    del w['nodes.json'][6]['child_indices']
    case('Z1 a node without child_indices', w, lambda t: [('Z1', 'nodes.json', item_line(t['nodes.json'], 6), 'node 6')])
    w = world()
    w['models.json'][1]['polygons'][0]['materials'] = []
    case('Z1 a polygon without a material', w,
         lambda t: [('Z1', 'models.json', item_line(t['models.json'], 1), 'model 1, polygon 0')])
    w = world()
    w['materials.json'] = {'Textured': {}}
    case('Z1 materials not a list', w, [('Z1', 'materials.json', None, 'materials.json')])
    w = world()
    case('Z2 decimals where whole numbers go', w,
         lambda t: [('Z2', 'materials.json', line_of(t['materials.json'], '0.0'), None),
                    ('Z2', 'nodes.json', line_of(t['nodes.json'], '9.0'), None)],
         edit=lambda t: {**t, 'materials.json': t['materials.json'].replace('"texture_index": 0', '"texture_index": 0.0', 1),
                         'nodes.json': t['nodes.json'].replace('      9\n', '      9.0\n', 1)})
    w = world()
    w['metadata.json']['node_last_free'] = -2
    del w['metadata.json']['model_array_size']
    case('Z3 metadata out of range or missing', w,
         [('Z3', 'metadata.json', None, 'model_array_size'), ('Z3', 'metadata.json', None, 'node_last_free')])
    w = world()
    w['textures.json'] = [{'name': f't{k}.tif'} for k in range(4096)]
    w['metadata.json'].update(material_array_size=3, model_array_size=2, node_array_size=8)
    w['metadata.json']['node_last_free'] = 7
    case('A1 more than the arrays hold', w,
         lambda t: [('A1', 'textures.json', None, None), ('A1', 'materials.json', None, None),
                    ('A1', 'models.json', None, None), ('A1', 'nodes.json', None, None),
                    ('C3', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    w['textures.json'] += [{'name': 'a_very_long_texture_name.tif'}, {'name': 'abcdefghijklmnopqrst'},
                           {'name': 'café.tif'}, {'name': 'exactly_nineteen_ch.tif'}]
    w['nodes.json'][8]['name'] = 'g' * 36
    w['nodes.json'][6]['name'] = 'röck'
    case('T1 names the file can\'t keep', w,
         lambda t: [('T1', 'textures.json', item_line(t['textures.json'], 2), 'texture 2'),
                    ('T1', 'textures.json', item_line(t['textures.json'], 3), 'texture 3'),
                    ('T1', 'textures.json', item_line(t['textures.json'], 4), 'texture 4'),
                    ('T1', 'nodes.json', item_line(t['nodes.json'], 6), 'node 6 (röck)'),
                    ('T1', 'nodes.json', item_line(t['nodes.json'], 8), 'node 8 (' + 'g' * 36 + ')')])
    w = world()
    w['materials.json'][0]['Textured']['texture_index'] = 2
    w['materials.json'][2]['Textured']['cycle']['texture_indices'] = [0, 5]
    w['textures.json'][1]['mip_index'] = 2
    case('X1 texture indices past the list', w,
         lambda t: [('X1', 'textures.json', item_line(t['textures.json'], 1), 'texture 1'),
                    ('X1', 'materials.json', item_line(t['materials.json'], 0), 'material 0'),
                    ('X1', 'materials.json', item_line(t['materials.json'], 2), 'material 2')])
    w = world()
    w['models.json'][1]['polygons'][0]['materials'][0]['material_index'] = 3
    case('X2 a material index past the list', w,
         lambda t: [('X2', 'models.json', item_line(t['models.json'], 1), 'model 1, polygon 0')])
    w = world()
    w['models.json'][0]['polygons'][0]['vertex_indices'] = [0, 1, 3]
    w['models.json'][1]['polygons'][0]['normal_indices'] = [0, 1, 0]
    case('X3 vertex and normal indices past the model\'s', w,
         lambda t: [('X3', 'models.json', item_line(t['models.json'], 0), 'model 0, polygon 0'),
                    ('X3', 'models.json', item_line(t['models.json'], 1), 'model 1, polygon 0')])
    w = world()
    w['nodes.json'][6]['model_index'] = 2
    case('X4 a model index past the list', w, lambda t: [('X4', 'nodes.json', item_line(t['nodes.json'], 6), 'node 6 (rock)')])
    w = world()
    w['nodes.json'][8]['child_indices'] = [99]
    w['nodes.json'][2]['data']['Camera']['window_index'] = 40
    w['nodes.json'][4]['data']['Light']['parent_indices'] = [12]
    w['nodes.json'][0]['data']['World']['partitions'][0][0]['node_indices'] = [6, 30]
    case('X5 node indices past the list', w,
         lambda t: [('X5', 'nodes.json', item_line(t['nodes.json'], 0), 'node 0 (world1)'),
                    ('X5', 'nodes.json', item_line(t['nodes.json'], 2), 'node 2 (camera1)'),
                    ('X5', 'nodes.json', item_line(t['nodes.json'], 4), 'node 4 (sunlight)'),
                    ('X5', 'nodes.json', item_line(t['nodes.json'], 8), 'node 8 (gun)')])
    w = world()
    w['models.json'][0]['polygons'][0]['vertex_colors'] = w['models.json'][0]['polygons'][0]['vertex_colors'][:2]
    case('X6 colors that don\'t match the points', w,
         lambda t: [('X6', 'models.json', item_line(t['models.json'], 0), 'model 0, polygon 0')])
    w = world()
    w['nodes.json'][8]['parent_indices'] = [6]
    case('L1 and L2 a link written once', w,
         lambda t: [('L1', 'nodes.json', item_line(t['nodes.json'], 5), 'node 5 (tower)'),
                    ('L2', 'nodes.json', item_line(t['nodes.json'], 8), 'node 8 (gun)')])
    w = world()
    w['nodes.json'][0]['data']['World']['partitions'][0][0]['node_indices'] = []
    case('L2 a world child neither listed nor partitioned', w,
         lambda t: [('L2', 'nodes.json', item_line(t['nodes.json'], 6), 'node 6 (rock)')])
    w = world()
    w['nodes.json'][0]['data']['World']['partitions'][0][0]['node_indices'] = [6, 8]
    case('L4 a partition holding another\'s child', w,
         lambda t: [('L4', 'nodes.json', item_line(t['nodes.json'], 0), 'node 0 (world1)')])
    w = world()
    w['nodes.json'][8]['child_indices'] = [7]
    case('L5 a link to a free slot', w, lambda t: [('L5', 'nodes.json', item_line(t['nodes.json'], 8), 'node 8 (gun)')])
    w = world()
    w['nodes.json'][7]['parent_indices'] = [9, 10]
    case('L6 a free slot with two nexts', w,
         lambda t: [('L6', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    w['nodes.json'].append(node('chem_trail.flt', 'Object3d', [0], [], data={'unk': 0.0}))
    w['nodes.json'][0]['child_indices'].append(9)
    case('C1 nodes added past the list (the chain reaches them)', w,
         lambda t: [('C1', 'nodes.json', item_line(t['nodes.json'], 9), 'node 9 (chem_trail.flt)')])
    w = world()
    w['metadata.json']['node_last_free'] = 5
    case('C1 node_last_free on a node in use', w,
         lambda t: [('C1', 'nodes.json', item_line(t['nodes.json'], 5), 'node 5 (tower)'),
                    ('C4', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    w['nodes.json'].append(node('free2', 'Empty', [7], []))
    w['nodes.json'][7]['parent_indices'] = [9]
    case('C2 a loop in the chain', w, lambda t: [('C2', 'nodes.json', item_line(t['nodes.json'], 9), 'node 9 (free2)')])
    w = world()
    w['nodes.json'][7]['parent_indices'] = [25]
    case('C3 the chain past the array', w, lambda t: [('C3', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    w['metadata.json']['node_last_free'] = 21
    case('C3 node_last_free past the array', w,
         lambda t: [('C3', 'metadata.json', None, 'node_last_free'),
                    ('C4', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    w['metadata.json']['node_last_free'] = -1
    case('node_last_free -1 is the list end', w, lambda t: [('C4', 'nodes.json', item_line(t['nodes.json'], 7), 'node 7 (free1)')])
    w = world()
    poly = w['models.json'][0]['polygons'][0]
    w['models.json'][0]['polygons'] = [dict(poly, vertex_indices=[0, 1, 7]) for _ in range(53)]
    case('Z9 past fifty of one rule', w,
         lambda t: [('X3', 'models.json', item_line(t['models.json'], 0), 'model 0, polygon ' + str(k)) for k in range(50)]
         + [('Z9', 'models.json', None, None)])
    w = world()
    del w['models.json']
    case('a file not given', w, [])

    # ---- the anim files and weapons.json beside the world ----
    def ln(name, needle, after=None):
        return lambda t: line_of_after(t[name], needle, after)

    def expect(*rows):
        return lambda t: [(c, f, l(t) if callable(l) else l, wh) for c, f, l, wh in rows]

    TF, GF, RF = 'anim/tower-tower_fire.json', 'anim/gun-gun_flash.json', 'anim/rock-rock_fall.json'
    case('a good world with its animations and weapons', full(), [])
    w = full()
    w['anim/metadata.json']['anim_def_names'].append('ghost-boo')
    w['anim/metadata.json']['script_names'].append('si-script-001.zan')
    case('D1 a listed animation or script without its file', w,
         expect(('D1', 'anim/metadata.json', ln('anim/metadata.json', '"ghost-boo"', '"anim_def_names"'), 'ghost-boo'),
                ('D1', 'anim/metadata.json', ln('anim/metadata.json', '"si-script-001.zan"', '"script_names"'),
                 'si-script-001.zan')))
    w = full()
    case('Z0 the anim list that isn\'t JSON', w, [('Z0', 'anim/metadata.json', 3, None)],
         edit=lambda t: {**t, 'anim/metadata.json': t['anim/metadata.json'].replace('"Test",', '"Test"', 1)})
    w = full()
    w['anim/spare-spare.json'] = anim_def('rock', 'spare', 'rock')
    case('D2 an animation file not in the list', w, [('D2', 'anim/spare-spare.json', None, 'spare-spare')])
    w = full()
    case('Z0 an animation that isn\'t JSON', w,
         expect(('Z0', RF, ln(RF, '"anim_root_name"'), 'rock-rock_fall'),
                ('W1', 'weapons.json', ln('weapons.json', '"rock_fall"'), 'rock_fall')),
         edit=lambda t: {**t, RF: t[RF].replace('"rock_fall",', '"rock_fall"', 1)})
    w = full()
    del w[GF]['anim_name']
    w['anim/metadata.json']['anim_def_names'][2] = 7
    case('Z1 an animation or the list the wrong shape', w,
         [('Z1', 'anim/metadata.json', None, 'anim/metadata.json')])
    w = full()
    del w[GF]['anim_name']
    case('Z1 an animation without anim_name', w,
         expect(('Z1', GF, None, 'gun-gun_flash'),
                ('D5', TF, ln(TF, '"gun_flash"', '"CallObjectConnector"'), 'tower-tower_fire'),
                ('W1', 'weapons.json', ln('weapons.json', '"gun_flash"'), 'gun_flash')))
    w = full()
    w[RF]['objects'] = refs('rock', 'a_name_far_longer_than_thirty_one_letters')
    w[TF]['lights'] = refs('tower_l\u00efght')
    w[TF]['nodes'] = refs('tower')
    case('T1 animation names the file can\'t keep', w,
         expect(('T1', TF, ln(TF, '"tower_l\u00efght"', '"lights"'), 'tower-tower_fire'),
                ('T1', RF, ln(RF, '"a_name_far_longer_than_thirty_one_letters"', '"objects"'), 'rock-rock_fall'),
                ('P2', GF, ln(GF, '"tower_light"', '"nodes"'), 'gun-gun_flash'),
                ('P2', RF, ln(RF, '"a_name_far_longer_than_thirty_one_letters"', '"objects"'), 'rock-rock_fall')))
    w = full()
    w[TF]['sequences'][0]['events'][0]['data']['CallObjectConnector']['name'] = 'gun_flsh'
    case('D5 a connector naming no animation', w,
         expect(('D5', TF, ln(TF, '"gun_flsh"', '"CallObjectConnector"'), 'tower-tower_fire')))
    w = full()
    w[RF]['name'] = 'boulder'
    case('P1 a node the world doesn\'t have', w, expect(('P1', RF, ln(RF, '"boulder"', '"name"'), 'rock-rock_fall')))
    w = full()
    w['anim/metadata.json']['anim_def_names'] = ['gun-gun_flash', 'tower-tower_fire', 'rock-rock_fall']
    w[GF]['name'] = 'tower_light'
    case('P1 and P2 a light named before the animation that makes it', w,
         expect(('P1', GF, ln(GF, '"tower_light"', '"name"'), 'gun-gun_flash'),
                ('P2', GF, ln(GF, '"tower_light"', '"nodes"'), 'gun-gun_flash')))
    w = full()
    w[TF]['anim_root_name'] = 'tower_light'
    w[RF]['objects'] = refs('rock', 'pebble')
    case('P2 a root before its own light, and a missing object', w,
         expect(('P2', TF, ln(TF, '"tower_light"', '"anim_root_name"'), 'tower-tower_fire'),
                ('P2', RF, ln(RF, '"pebble"', '"objects"'), 'rock-rock_fall')))
    w = full()
    w[GF]['activ_prereqs'][1]['Parent']['name'] = 'rock'
    case('P3 a parent prerequisite not under the one before', w,
         expect(('P3', GF, ln(GF, '"rock"', '"activ_prereqs"'), 'gun-gun_flash')))
    w = full()
    w[GF]['activ_prereqs'] = [{'Object': {'name': 'tower', 'required': True, 'active': True, 'ptr': 0}},
                              {'Parent': {'name': 'rock', 'required': True, 'active': True, 'ptr': 0}},
                              {'Object': {'name': 'gone', 'required': True, 'active': True, 'ptr': 0}}]
    case('P3 an object prerequisite resets the search; a missing one', w,
         expect(('P3', GF, ln(GF, '"gone"', '"activ_prereqs"'), 'gun-gun_flash')))
    w = full()
    w['weapons.json'][0][3][1][1][1] = ['gun_fl4sh']
    w['weapons.json'][0][3][1][1][3] = ['boulder']
    w['weapons.json'][0][3][1][3][1][1] = [[0.5, 'rock_drop']]
    case('W1 and W2 a weapon\'s animation and model the world lacks', w,
         expect(('W1', 'weapons.json', ln('weapons.json', '"gun_fl4sh"'), 'gun_fl4sh'),
                ('W2', 'weapons.json', ln('weapons.json', '"boulder"'), 'boulder'),
                ('W1', 'weapons.json', ln('weapons.json', '"rock_drop"'), 'rock_drop')))
    w = full()
    w['weapons.json'] = {'BALLISTICS': []}
    case('W0 weapons.json not a weapons list', w, [('W0', 'weapons.json', None, None)])
    w = full()
    del w['anim/metadata.json']
    w['weapons.json'][0][3][1][1][3] = ['boulder']
    case('weapons and the world without the anim files', w,
         expect(('W2', 'weapons.json', ln('weapons.json', '"boulder"'), 'boulder')))
    w = full()
    for k in range(53):
        w['anim/metadata.json']['anim_def_names'].append(f'lost{k}-lost{k}')
        w[f'anim/lost{k}-lost{k}.json'] = anim_def(f'lost{k}', f'lost{k}', 'rock')
    case('Z9 past fifty of one rule over the anim files', w,
         expect(*[('P1', f'anim/lost{k}-lost{k}.json', 2, f'lost{k}-lost{k}') for k in range(50)],
                ('Z9', 'anim/metadata.json', None, None)))
    return out


# ---- running both ----

def load_python(path):
    spec = importlib.util.spec_from_file_location('check_gamez_under_test', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


NODE_RUN = r'''
const G = require(process.argv[1]);
const cases = JSON.parse(require('fs').readFileSync(0, 'utf8'));
process.stdout.write(JSON.stringify(cases.map((c) => G.check(c))));
'''


def run_js(path, all_cases):
    r = subprocess.run(['node', '-e', NODE_RUN, str(path)], input=json.dumps([c['files'] for c in all_cases]),
                       capture_output=True, text=True, timeout=300)
    if r.returncode:
        raise RuntimeError(f'node failed: {r.stderr.strip()[:300]}')
    return json.loads(r.stdout)


def run_py(path, all_cases):
    m = load_python(path)
    out = []
    for c in all_cases:
        problems, summary = m.check(c['files'])
        out.append(json.loads(json.dumps({'problems': problems, 'summary': summary})))
    return out


def judge(all_cases, py, js):
    bad = []
    for c, p, j in zip(all_cases, py, js):
        got = [(x['code'], x['file'], x['line'], x['where']) for x in p['problems']]
        if got != c['expected']:
            bad.append(f'{c["name"]}: python gave {got}, wanted {c["expected"]}')
        if p != j:
            bad.append(f'{c["name"]}: python and the page differ')
    return bad


ZIP_RUN = r'''
const G = require(process.argv[1]);
const zips = JSON.parse(require('fs').readFileSync(0, 'utf8'));
Promise.all(zips.map((z) => G.readZip(Uint8Array.from(Buffer.from(z[1], 'base64')), z[0] + '/')
  .then((r) => ({ files: G.classify(r.entries), why: r.why }))))
  .then((r) => process.stdout.write(JSON.stringify(r)));
'''


def against_zip():
    """The page's zip reader and sorting give read_files' files: stored and deflated, at the top or in a folder, a
    BOM dropped, a first copy winning over a second; a whole world in one zip (gamez and anim folders, weapons.zrd.json),
    a second anim export left out; and a file that isn't a zip is refused."""
    import base64
    m = load_python(PY)
    t = texts(full())
    gamez = {k: t[k] for k in FILES}
    anim = {k[5:]: v for k, v in t.items() if k.startswith('anim/')}
    zips, want = [], []
    with tempfile.TemporaryDirectory() as tmp:
        def make(name, method, members):
            path = Path(tmp) / name
            with zipfile.ZipFile(path, 'w', method) as z:
                for k, v in members:
                    z.writestr(k, v)
            zips.append([name, base64.b64encode(path.read_bytes()).decode()])
            want.append({'files': m.read_files(path), 'why': None})
            return want[-1]['files']

        bom = dict(gamez, **{'nodes.json': '\ufeff' + gamez['nodes.json']})
        plain = make('0.zip', zipfile.ZIP_STORED, list(bom.items()) + [('other/NODES.JSON', '[]'), ('readme.txt', 'x')])
        make('1.zip', zipfile.ZIP_DEFLATED, [('c1/' + k, v) for k, v in bom.items()] + [('other/NODES.JSON', '[]')])
        whole = make('world.zip', zipfile.ZIP_DEFLATED,
                     [('c1/gamez/' + k, v) for k, v in gamez.items()] + [('c1/anim/' + k, v) for k, v in anim.items()] +
                     [('c2/anim/metadata.json', anim['metadata.json']), ('c2/anim/extra-extra.json', '{}'),
                      ('reader/weapons.zrd.json', t['weapons.json'])])
    zips.append(['bad.zip', base64.b64encode(b'not a zip at all, just some bytes that go on long enough').decode()])
    want.append({'files': {}, 'why': 'it isn\'t a zip'})
    r = subprocess.run(['node', '-e', ZIP_RUN, str(JS)], input=json.dumps(zips), capture_output=True, text=True,
                       timeout=120)
    if r.returncode:
        return [f'zip: node failed: {r.stderr.strip()[:300]}']
    got = json.loads(r.stdout)
    bad = [f'zip {zips[k][0]}: the page read {sorted(g["files"])} ({g["why"]}), python {sorted(w["files"])}'
           for k, (g, w) in enumerate(zip(got, want)) if g != w]
    if plain != gamez:
        bad.append('zip: read_files didn\'t give the gamez texts back')
    if whole != t:
        bad.append(f'zip: the whole world came back as {sorted(whole)}')
    return bad


# Whole-number keys the readers take through a name table or a loop, which the pattern below misses, with the
# text that reads each one; and keys the readers take as whole numbers that the table leaves out, with why.
READ_ELSEWHERE = {
    'mip_index': ('upgrades/json/gamez_json.cpp', 'at + ".mip_index", -1,'),
    'world_index': ('upgrades/json/gamez_json.cpp', '{"world_index", "window_index", "focus_node_xy", "focus_node_xz"}'),
    'window_index': ('upgrades/json/gamez_json.cpp', '{"world_index", "window_index", "focus_node_xy", "focus_node_xz"}'),
    'focus_node_xy': ('upgrades/json/gamez_json.cpp', '{"world_index", "window_index", "focus_node_xy", "focus_node_xz"}'),
    'focus_node_xz': ('upgrades/json/gamez_json.cpp', '{"world_index", "window_index", "focus_node_xy", "focus_node_xz"}'),
    'origin_x': ('upgrades/json/gamez_json.cpp', '{"origin_x", "origin_y", "resolution_x", "resolution_y"}'),
    'origin_y': ('upgrades/json/gamez_json.cpp', '{"origin_x", "origin_y", "resolution_x", "resolution_y"}'),
    'resolution_x': ('upgrades/json/gamez_json.cpp', '{"origin_x", "origin_y", "resolution_x", "resolution_y"}'),
    'resolution_y': ('upgrades/json/gamez_json.cpp', '{"origin_x", "origin_y", "resolution_x", "resolution_y"}'),
    'texture_indices': ('upgrades/json/gamez_json.cpp', 'ka + ".cycle.texture_indices[" + std::to_string(k) + "]", 0,'),
    'vertex_indices': ('gamez/zclass/cls_mechlib_json.cpp', 'std::pair{data[i].vi, "vertex_indices"}'),
    'normal_indices': ('gamez/zclass/cls_mechlib_json.cpp', 'std::pair{data[i].ni, "normal_indices"}'),
    'zone_set': ('gamez/zclass/cls_mechlib_json.cpp', 'pa + ".zone_set[" + std::to_string(k) + "]", &zz, 127'),
}
LEFT_OUT = {
    'flags': 'a model light\'s flags is a number, but a node\'s and a polygon\'s are { } blocks of switches',
    'x': 'a partition\'s x is whole, but every point\'s x is a decimal',
    'z': 'a partition\'s z is whole, but every point\'s z is a decimal',
    'unk': 'the World\'s unk is whole, but an Object3d\'s unk is a decimal',
}


def against_sources():
    """Each whole-number key in the table is one the game's JSON readers read as a whole number, and each key they
    read so is in the table or LEFT_OUT; the weapon keys the check reads as animation and model names are the ones
    the weapon reader looks up so."""
    files = ['upgrades/json/gamez_json.cpp', 'gamez/zclass/cls_mechlib_json.cpp']
    text = {f: (SRC / f).read_text() for f in files}
    read = set()
    for s in text.values():
        read |= set(re.findall(r'\b(?:i64|u32|i32|num)\(\s*[^,()]+,\s*[^,()]+(?:\s*\+\s*"[^"]*")?,\s*"(\w+)"', s))
        read |= set(re.findall(r'\bindices\(j,\s*[^,]+,\s*[^,]+,\s*"(\w+)"', s))
    bad = []
    for key, (f, needle) in READ_ELSEWHERE.items():
        if needle not in text[f]:
            bad.append(f'sources: {key} is no longer read in {f} by "{needle}"')
        read.add(key)
    table = load_python(PY).TABLE
    # The weapon keys read as an animation name (zwep::anim, 0x50b450) or a node (find_node on list 6): the key
    # of the nearest zrdr::find above each call.
    lines = (SRC / 'gamez/zweapon/zwep_init.cpp').read_text().split('\n')
    reads = {'weapon_anims': set(), 'weapon_nodes': set()}
    for i, line in enumerate(lines):
        for pattern, kind in ((r'\banim\(', 'weapon_anims'), (r'find_node\(6,', 'weapon_nodes')):
            if re.search(pattern, line) and 'Handle anim(' not in line:
                for k in range(i, max(i - 8, -1), -1):
                    keys = re.findall(r'zrdr::find\(\w+, "(\w+)"\)', lines[k])
                    if keys:
                        reads[kind].add(keys[-1])
                        break
    for kind, got in reads.items():
        if got != set(table[kind]):
            bad.append(f'sources: the table\'s {kind} is {sorted(table[kind])}, zwep_init.cpp reads {sorted(got)}')
    mine = set(table['whole']) | set(table['whole_lists'])
    for k in sorted(mine - read):
        bad.append(f'sources: the table has {k}, which the game\'s JSON readers don\'t read as a whole number')
    for k in sorted(read - mine - set(LEFT_OUT)):
        bad.append(f'sources: the readers read {k} as a whole number, and the table doesn\'t have it')
    return bad


def tagged(path, marker):
    return [i for i, line in enumerate(path.read_text().splitlines()) if marker in line]


def broken_copy(path, index, folder):
    """The file with the report on line `index` switched off: the call stays, its problem goes nowhere."""
    lines = path.read_text().splitlines(keepends=True)
    off = '(lambda *a, **k: None)(' if path.suffix == '.py' else '(function () {})('
    assert re.search(r'problem\((out|kept), ', lines[index]), lines[index]
    lines[index] = re.sub(r'problem\((out|kept), ', lambda m: off + m.group(1) + ', ', lines[index], count=1)
    folder = Path(tempfile.mkdtemp(dir=folder))
    copy_ = folder / path.name
    copy_.write_text(''.join(lines))
    if path.suffix == '.py':
        (folder / 'web').mkdir()
        shutil.copy(JS, folder / 'web' / JS.name)  # the table check_gamez.py reads
    return copy_


def main(argv):
    all_cases = cases()
    py, js = run_py(PY, all_cases), run_js(JS, all_cases)
    failures = judge(all_cases, py, js) + against_zip() + against_sources()
    for f in failures:
        print('FAIL', f)
    rules = sorted({line.split('rule:')[1].split()[0] for line in PY.read_text().splitlines() if '# rule:' in line})
    print(f'{len(all_cases)} cases, {len(rules)} rules ({" ".join(rules)}): '
          f'{"all agree" if not failures else f"{len(failures)} failures"}')
    if failures or '--no-breaks' in argv:
        return 1 if failures else 0

    missed = []
    with tempfile.TemporaryDirectory() as tmp:
        for path, marker in ((PY, '# rule:'), (JS, '// rule:')):
            for index in tagged(path, marker):
                rule = path.read_text().splitlines()[index].split('rule:')[1].split()[0]
                copy_ = broken_copy(path, index, tmp)
                if path == PY:
                    caught = judge(all_cases, run_py(copy_, all_cases), js)
                else:
                    caught = judge(all_cases, py, run_js(copy_, all_cases))
                what = f'{path.name} line {index + 1} ({rule})'
                print(f'break {what}: {"caught, " + str(len(caught)) + " failing" if caught else "MISSED"}')
                if not caught:
                    missed.append(what)
    print(f'breaks: {"all caught" if not missed else "missed " + ", ".join(missed)}')
    return 1 if missed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
