#!/usr/bin/env python3
"""Holds check_mech.py and web/mech-check.js to the same output on made-up mech definitions, each rule's report to a
case that needs it (a break per tagged line on both sides), and the shared field table to the modding reference
(src/upgrades/reference/reference_dfn.cpp) and the ported readers.

    test_mech_check.py [--no-breaks] [--stock DIR [--mechlib DIR]]

--stock DIR also checks every dfn_*.json and sounds.zrd.json in DIR (unzbd's reader.zbd export), with --mechlib DIR
every mech_*.flt.json in it (unzbd's mechlib.zbd export): both sides agree, and only the game's own known quirks are
reported (against_stock).
Needs node. Standard library only.
"""
import copy
import importlib.util
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PY = HERE / 'check_mech.py'
JS = HERE / 'web' / 'mech-check.js'
SRC = HERE.parent.parent / 'src'
FILE = 'dfn_madcat.zrd.json'


def base():
    """A small mech that checks clean: 10 tons of standard armor, 160 points."""
    top = ['version', [2], 'chicken', [1], 'max_turn_rate', [1.0], 'torso_limits', [60.0, -30.0, 30.0],
           'recoil_slide', [0.5],
           'torso_shake', ['pitch_amp', [28.0], 'freq', [14.0]],
           'camera', ['attach', ['dist', [0.0], 'desired_pos', [0.0, 3, -0.9], 'look_limits', ['up', [17], 'down',
                                                                                               [-15]]]],
           'animations', ['canned', ['jumpjets', ['jumpjets', 'ofs', [0.0, 1.0, 0.0], 'node', ['hip']]],
                          'motion', ['walk', ['anim', ['madcat_walk'], 'trans', [0.02, 0.9]]]],
           'omnimech', ['true'],
           'firepoints', ['fp1', ['radius', [0.5], 'share', [0.5], 'part', ['rarm']], 'fp2', ['part', ['larm']]],
           'configurations', ['MSG_A', [
               'engine', ['rating', [375], 'xl', ['true'], 'max_speed', [64.8]],
               'weapons', [['AC20', 'fp1', 'group', [1], 'ammo', [5, 'part', ['ltorso'], 'extra', [5]]],
                           ['Laser_Large', 'fp2', 'group', [2]]],
               'equipment', [['case', 'ltorso'], 'ams'],
               'internal', ['endosteel'],
               'armor', ['ferro-fibrous', ['false'], 'mass', [10.0], 'head', [10], 'torso', [30, 10],
                         'torsolr', [15, 4], 'arms', [16], 'legs', [20]]]]]
    return top


def text(top):
    return json.dumps([top], indent=2)


def at(top, *path):
    """The list after each key in turn: at(top, 'configurations', 'MSG_A', 'armor')."""
    node = top
    for key in path:
        node = node[node.index(key) + 1]
    return node


def line_of(t, needle, nth=1, after=None):
    """The line of the nth `needle` (after the first `after`, if given)."""
    start = t.index(after) if after else 0
    pos = start - 1
    for _ in range(nth):
        pos = t.index(needle, pos + 1)
    return t.count('\n', 0, pos) + 1


def cases():
    out = []

    def case(name, edit=None, expect=(), files=None, rows=None):
        top = base()
        if edit:
            edit(top)
        t = text(top)
        fs = files(t) if files else {FILE: t}
        out.append({'name': name, 'files': fs, 'rows': rows,
                    'expected': [(c, f, line(t) if callable(line) else line, w) for c, f, line, w in expect]})

    A = 'madcat: MSG_A'
    case('clean')
    case('the stock keys the game never reads, quiet', lambda t: t.extend(['max_mass', [75.0], 'clan', ['true']]))
    case('not JSON', files=lambda t: {FILE: t[:-2] + ',]'},
         expect=[('M0', FILE, lambda t: t.count('\n'), 'madcat')])
    case('not a list of fields', files=lambda t: {'dfn_x.json': '[5]'}, expect=[('M0', 'dfn_x.json', 1, 'x')])
    case('version 3', lambda t: at(t, 'version').__setitem__(0, 3),
         expect=[('M1', FILE, lambda t: line_of(t, '"version"'), 'madcat')])
    case('version as text', lambda t: at(t, 'version').__setitem__(0, '2'),
         expect=[('M1', FILE, lambda t: line_of(t, '"version"'), 'madcat')])
    case('no version', lambda t: t.__delitem__(slice(0, 2)), expect=[('M1', FILE, 2, 'madcat')])
    case('no loadouts', lambda t: t.__delitem__(slice(t.index('configurations'), None)),
         expect=[('M2', FILE, 2, 'madcat')])
    case('a switch and a short list', lambda t: (at(t, 'chicken').__setitem__(0, 'yes'), at(t, 'torso_limits').pop()),
         expect=[('F1', FILE, lambda t: line_of(t, '"yes"'), 'madcat'),
                 ('F2', FILE, lambda t: line_of(t, '"torso_limits"') + 1, 'madcat')])
    case('unknown names', lambda t: (t.extend(['lean_angel', [1.0], 'parts', ['hip']]),
                                     at(t, 'camera').extend(['chase', ['dist', [3.0]]])),
         expect=[('F3', FILE, lambda t: line_of(t, '"chase"'), 'madcat: camera'),
                 ('F3', FILE, lambda t: line_of(t, '"lean_angel"'), 'madcat'),
                 ('F3', FILE, lambda t: line_of(t, '"parts"'), 'madcat')])
    case('a field found first inside an earlier block',
         lambda t: (at(t, 'torso_shake').extend(['lean_angle', [5.0]]), t.extend(['lean_angle', [25.0]])),
         expect=[('F3', FILE, lambda t: line_of(t, '"lean_angle"'), 'madcat: torso_shake'),
                 ('F4', FILE, lambda t: line_of(t, '"lean_angle"', 2), 'madcat')])
    case('a view found first inside an earlier view',
         lambda t: at(t, 'camera').__setitem__(slice(0, 0), ['tether', ['dist', [1.0], 'attach', [2.0]]]),
         expect=[('F3', FILE, lambda t: line_of(t, '"attach"'), 'madcat: camera tether'),
                 ('F4', FILE, lambda t: line_of(t, '"attach"', 2), 'madcat: camera')])
    case('the turn rate taken from a loadout',
         lambda t: (t.__delitem__(slice(t.index('max_turn_rate'), t.index('max_turn_rate') + 2)),
                    at(t, 'configurations', 'MSG_A', 'engine').extend(['max_turn_rate', [2.0]])),
         expect=[('F5', FILE, lambda t: line_of(t, '"max_turn_rate"'), 'madcat')])
    case('a loose key', lambda t: t.extend(['lean_angle', 5.0]),
         expect=[('F6', FILE, lambda t: line_of(t, '"lean_angle"'), 'madcat')])
    case('a field twice', lambda t: t.extend(['chicken', [0]]),
         expect=[('F7', FILE, lambda t: line_of(t, '"chicken"', 2), 'madcat')])
    case('records out of step', lambda t: at(t, 'firepoints').append('fp3'),
         expect=[('F8', FILE, lambda t: line_of(t, '"firepoints"') + 1, 'madcat: firepoints')])
    case('a canned effect without its animation',
         lambda t: at(t, 'animations', 'canned', 'jumpjets').__setitem__(0, 7),
         expect=[('F1', FILE, lambda t: line_of(t, '7', after='"canned"'), 'madcat: animations: canned jumpjets')])
    case('armor that does not add up', lambda t: at(t, 'configurations', 'MSG_A', 'armor', 'head').__setitem__(0, 9),
         expect=[('M3', FILE, lambda t: line_of(t, '"armor"', 1, after='"internal"') + 1, A)])
    case('no armor', lambda t: at(t, 'configurations', 'MSG_A').__delitem__(slice(-2, None)),
         expect=[('M3', FILE, lambda t: line_of(t, '"MSG_A"') + 1, A)])
    case('clan ferro-fibrous adds up', lambda t: [at(t, 'configurations', 'MSG_A', 'armor', k).__setitem__(*v) for k, v in
                                                  (('ferro-fibrous', (0, 'true')), ('mass', (0, 8.0)), ('head', (0, 3)))])
    case('a mod\'s mech: either tech', lambda t: None, files=lambda t: {'dfn_newmech.zrd.json': t})
    case('17 weapons', lambda t: at(t, 'configurations', 'MSG_A', 'weapons').extend([['AC2', 'fp1']] * 15),
         expect=[('M4', FILE, lambda t: line_of(t, '"weapons"') + 1, A)])
    case('a weapon the game lacks', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[1].__setitem__(0, 'Laser_X'),
         expect=[('M5', FILE, lambda t: line_of(t, '"Laser_X"'), A)])
    case('a weapon from the rows', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[1].__setitem__(0, 'laser_x'),
         rows='Laser_X 3 sphere no 0x2ee\n')
    case('a firepoint the block lacks', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[1].__setitem__(1, 'fp9'),
         expect=[('M6', FILE, lambda t: line_of(t, '"fp9"'), A)])
    case('unknown parts', lambda t: (at(t, 'firepoints', 'fp2', 'part').__setitem__(0, 'leftarm'),
                                     at(t, 'configurations', 'MSG_A', 'equipment')[0].__setitem__(1, 'lt')),
         expect=[('M7', FILE, lambda t: line_of(t, '"leftarm"'), 'madcat: firepoints fp2'),
                 ('M7', FILE, lambda t: line_of(t, '"lt"'), A)])
    case('an ammo part', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[0][5][2].__setitem__(0, 'Ltorso'),
         expect=[('M7', FILE, lambda t: line_of(t, '"Ltorso"'), A + ': AC20 ammo')])
    case('equipment the game lacks', lambda t: at(t, 'configurations', 'MSG_A', 'equipment').append('AMS'),
         expect=[('M8', FILE, lambda t: line_of(t, '"AMS"'), A)])
    case('endo steel misspelled', lambda t: at(t, 'configurations', 'MSG_A', 'internal').__setitem__(0, 'endo_steel'),
         expect=[('M9', FILE, lambda t: line_of(t, '"endo_steel"'), A)])
    case('malformed entries', lambda t: (at(t, 'configurations', 'MSG_A', 'equipment').append(4),
                                         at(t, 'configurations', 'MSG_A', 'weapons').append('PPC')),
         expect=[('M10', FILE, lambda t: line_of(t, '4', after='"equipment"'), A),
                 ('M10', FILE, lambda t: line_of(t, '"PPC"'), A)])
    case('extra beside ammo', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[0].__setitem__(
        slice(4, 6), ['ammo', [5, 'part', ['ltorso']], 'extra', [5]]),
         expect=[('M11', FILE, lambda t: line_of(t, '"extra"'), A)])
    case('group 9', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[1][3].__setitem__(0, 9),
         expect=[('M12', FILE, lambda t: line_of(t, '"group"', 2) + 1, A)])
    case('an equipment tech', lambda t: at(t, 'configurations', 'MSG_A', 'equipment')[0].append('inner'),
         expect=[('M13', FILE, lambda t: line_of(t, '"inner"'), A),
                 ('M13', FILE, lambda t: line_of(t, '"ams"'), A)])
    case('recoil_slide as text', lambda t: at(t, 'recoil_slide').__setitem__(0, '1.5.0'),
         expect=[('M14', FILE, lambda t: line_of(t, '"1.5.0"'), 'madcat')])
    case('other numbers as text', lambda t: at(t, 'max_turn_rate').__setitem__(0, '1.5'),
         expect=[('F1', FILE, lambda t: line_of(t, '"1.5"'), 'madcat')])
    case('ammo empty', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[0].__setitem__(5, []),
         expect=[('F2', FILE, lambda t: line_of(t, '"ammo"') + 1, A)])
    case('ammo a decimal', lambda t: at(t, 'configurations', 'MSG_A', 'weapons')[0][5].__setitem__(0, 5.5),
         expect=[('F1', FILE, lambda t: line_of(t, '5.5'), 'madcat: MSG_A: AC20 ammo')])
    return out


SND = 'sounds.zrd.json'


def sounds_base():
    """A small sounds.zrd that checks clean."""
    return ['SYNTAX', [2], 'HIGH_DEFAULT', [22050, 8, 2], 'SPEED_OF_SOUND', [340.0],
            'PLAYBACK_FORMAT', ['HIGH', [22050, 16, 2], 'LOW', [11025, 16, 1]],
            'SETS', ['MENU', [['menu_select', 'sfx6.wav'], ['arrow', 'cheesit.wav', 'VOLUME', 0.7]],
                     'mech', [['mech_powerup', '0001.wav', 'VOICE', 'QUEUE', [], 'SUBTITLE', ['MSG_X']],
                              ['wep_fire', 'f.wav', '3D', 'RANGE', [50.0, 400.0], 'HIGH', 'f_hi.wav', 'A3DDIST', [1]]],
                     'c1', ['SUB_SET', ['mech'], ['c1_line', 'c1.wav', 'MINDELAY', [30.0], 'LOW', [11025, 8, 1]]]],
            'SOUND_GROUPS', [['menu_grp', 'DYNAMIC_WEIGHTS', 0.5, 'EXTRA', ['MINDELAY', [30.0]], ['menu_select'],
                              ['arrow', 'WEIGHT', 2.0]],
                             ['chain', 'PLAY_SOLO', ['NULL', 'DELAY_PLAY', 1, ['c1_line', 'PLAY_COUNT', 2],
                                                     ['menu_grp']]]]]


def sound_cases():
    out = []

    def case(name, edit=None, expect=(), raw=None):
        top = sounds_base()
        if edit:
            edit(top)
        t = raw if raw is not None else text(top)
        out.append({'name': 'sounds: ' + name, 'files': {SND: t}, 'rows': None,
                    'expected': [(c, SND, line(t) if callable(line) else line, w) for c, line, w in expect]})

    sets = lambda t: at(t, 'SETS')  # noqa: E731
    groups = lambda t: at(t, 'SOUND_GROUPS')  # noqa: E731
    case('clean')
    case('not JSON', raw='[["SYNTAX", [2]]', expect=[('A0', 1, None)])
    case('not a list of fields', raw='[5]', expect=[('A0', 1, None)])
    case('SYNTAX 1', lambda t: at(t, 'SYNTAX').__setitem__(0, 1), expect=[('A1', lambda t: line_of(t, '"SYNTAX"'), None)])
    case('no SYNTAX', lambda t: t.__delitem__(slice(0, 2)), expect=[('A1', 2, None)])
    case('no SETS', lambda t: t.__delitem__(slice(t.index('SETS'), t.index('SETS') + 2)),
         expect=[('A2', 2, None), ('A11', lambda t: line_of(t, '"menu_select"'), 'menu_grp: menu_select'),
                 ('A11', lambda t: line_of(t, '"arrow"'), 'menu_grp: arrow'), ('A11', lambda t: line_of(t, '"c1_line"'), 'chain: c1_line')])
    case('SETS out of step', lambda t: sets(t).append('extra'),
         expect=[('A2', lambda t: line_of(t, '"SETS"') + 1, None),
                 ('A11', lambda t: line_of(t, '"menu_select"', 2), 'menu_grp: menu_select'),
                 ('A11', lambda t: line_of(t, '"arrow"', 2), 'menu_grp: arrow'),
                 ('A11', lambda t: line_of(t, '"c1_line"', 2), 'chain: c1_line')])
    case('a sound without its file', lambda t: at(sets(t), 'MENU').append(['lonely']),
         expect=[('A3', lambda t: line_of(t, '"lonely"') - 1, 'set MENU')])
    case('a loose word in a set', lambda t: at(sets(t), 'MENU').extend(['LOOPED', ['x', 'x.wav']]),
         expect=[('A4', lambda t: line_of(t, '"LOOPED"'), 'set MENU')])
    case('SUB_SET not a list', lambda t: at(sets(t), 'c1').__setitem__(1, 'mech'),
         expect=[('A5', lambda t: line_of(t, '"SUB_SET"'), 'set c1')])
    case('SUB_SET naming a later set', lambda t: at(sets(t), 'MENU').__setitem__(slice(0, 0), ['SUB_SET', ['c1']]),
         expect=[('A5', lambda t: line_of(t, '"c1"'), 'set MENU')])
    case('VOLUME over 1', lambda t: at(sets(t), 'MENU')[1].__setitem__(3, 1.5),
         expect=[('A6', lambda t: line_of(t, '"VOLUME"'), 'set MENU: arrow')])
    case('RANGE not a list', lambda t: at(sets(t), 'mech')[1].__setitem__(4, 50.0),
         expect=[('A6', lambda t: line_of(t, '"RANGE"'), 'set mech: wep_fire')])
    case('words and values the game never reads',
         lambda t: at(sets(t), 'mech')[0].__setitem__(slice(2, 4), ['VOICE_QUEUE', 7, '3D', [100.0, 1000.0]]),
         expect=[('A7', lambda t: line_of(t, '"VOICE_QUEUE"'), 'set mech: mech_powerup'),
                 ('A7', lambda t: line_of(t, '7', after='"VOICE_QUEUE"'), 'set mech: mech_powerup'),
                 ('A7', lambda t: line_of(t, '"3D"') + 1, 'set mech: mech_powerup'),
                 ('A7', lambda t: line_of(t, '[]', after='"3D"'), 'set mech: mech_powerup')])
    case('a sound twice', lambda t: at(sets(t), 'MENU').append(['arrow', 'a2.wav']),
         expect=[('A8', lambda t: line_of(t, '"arrow"', 2), 'set MENU')])
    case('a group not a list', lambda t: groups(t).append('lost'),
         expect=[('A9', lambda t: line_of(t, '"lost"'), None)])
    case('keywords without numbers', lambda t: (groups(t)[0].__setitem__(2, 'half'),
                                                groups(t)[1][2].__setitem__(2, 'one')),
         expect=[('A9', lambda t: line_of(t, '"DYNAMIC_WEIGHTS"'), 'menu_grp'),
                 ('A9', lambda t: line_of(t, '"DELAY_PLAY"'), 'chain')])
    case('PLAY_COUNT for the group', lambda t: groups(t)[0].__setitem__(slice(1, 1), ['PLAY_COUNT', 2]),
         expect=[('A10', lambda t: line_of(t, '"PLAY_COUNT"'), 'menu_grp')])
    case('two names', lambda t: groups(t)[0].insert(1, 'menu_group'),
         expect=[('A10', lambda t: line_of(t, '"menu_group"'), 'menu_group')])
    case('no name', lambda t: groups(t)[1].__delitem__(0),
         expect=[('A10', lambda t: line_of(t, '"PLAY_SOLO"') - 1, None)])
    case('sounds no set has', lambda t: (groups(t)[0].append(['missing']), groups(t)[1][2].append(['missing']),
                                         groups(t)[1][2].append(['gone'])),
         expect=[('A11', lambda t: line_of(t, '"missing"'), 'menu_grp: missing'),
                 ('A11', lambda t: line_of(t, '"gone"'), 'chain: gone')])
    case('a group twice', lambda t: groups(t).append(['chain', ['NULL']]),
         expect=[('A12', lambda t: line_of(t, '"chain"', 2) - 1, 'chain')])
    case('values of the wrong kind', lambda t: (at(sets(t), 'MENU')[1].__setitem__(3, 'loud'),
                                                at(sets(t), 'mech')[1].__setitem__(6, 5),
                                                at(sets(t), 'mech')[0][6].__setitem__(0, 5)),
         expect=[('F1', lambda t: line_of(t, '"VOLUME"'), 'set MENU: arrow'),
                 ('F1', lambda t: line_of(t, '"SUBTITLE"') + 1, 'set mech: mech_powerup'),
                 ('F1', lambda t: line_of(t, '"HIGH"', 2), 'set mech: wep_fire')])
    case('raw numbers', lambda t: (at(sets(t), 'mech')[1][4].__setitem__(0, 50), at(t, 'HIGH_DEFAULT').__setitem__(0, 22.05),
                                   at(sets(t), 'c1')[2][3].pop()),
         expect=[('F1', lambda t: line_of(t, '22.05'), 'HIGH_DEFAULT'),
                 ('F1', lambda t: line_of(t, '50', after='"RANGE"'), 'set mech: wep_fire'),
                 ('F2', lambda t: line_of(t, '"MINDELAY"') + 1, 'set c1: c1_line')])
    return out


MF, LF = 'mech_madcat.flt.json', 'mech_madcat_1.flt.json'


def part(name, *children, kind='Object3d'):
    return [name, list(children), kind]


def model_parts(hands=True, low=False):
    """hip and everything under it; fp1 and fp2 (base()'s firepoints) on the hands unless low."""
    fp = (lambda n: [part(n)]) if not low else (lambda n: [])
    rarm = part('rarm', part('rhand', *fp('fp1'))) if hands else part('rarm', *fp('fp1'))
    larm = part('larm', part('lhand', *fp('fp2'))) if hands else part('larm', *fp('fp2'))
    return part('hip', part('lfoot', part('ltoe01'), part('ltoe02')), part('rfoot', part('rtoe01'), part('rtoe02')),
                part('lthigh', part('lcalf')), part('rthigh', part('rcalf')), part('torso', rarm, larm, part('head')),
                part('butt'))


def model(spec):
    """unzbd's {"nodes": [...]} from nested [name, children, kind]."""
    nodes = []

    def add(n, parent):
        i = len(nodes)
        nodes.append({'name': n[0], 'parent_indices': [] if parent is None else [parent], 'child_indices': [],
                      'data': {n[2]: {}}})
        for c in n[1]:
            nodes[i]['child_indices'].append(add(c, i))
        return i
    add(spec, None)
    return json.dumps({'nodes': nodes}, indent=1)


def find_part(spec, name):
    if spec[0] == name:
        return spec
    for c in spec[1]:
        found = find_part(c, name)
        if found:
            return found
    return None


def drop(spec, name):
    """Takes the node called name out of the tree; returns it."""
    for i, c in enumerate(spec[1]):
        if c[0] == name:
            return spec[1].pop(i)
        found = drop(c, name)
        if found:
            return found
    return None


def model_cases():
    out = []

    def case(name, main=None, low=None, expect=(), extra=None, dfn=True):
        m, lo = model_parts(), model_parts(low=True)
        if main:
            main(m)
        if low:
            low(lo)
        t = text(base())
        fs = {MF: model(part('mech_madcat.flt', part('madcat', m))), LF: model(part('mech_madcat_1.flt',
                                                                                 part('madcat', lo)))}
        if dfn:
            fs[FILE] = t
        fs.update(extra or {})
        out.append({'name': 'models: ' + name, 'files': fs, 'rows': None,
                    'expected': [(c, f, line(t) if callable(line) else line, w) for c, f, line, w in expect]})

    case('clean')
    case('the cockpit model and other files are not mech models',
         extra={'mech_madcat_hud.flt.json': '{', 'lab.flt.json': '['})
    case('no hands is fine', main=lambda m: m.__setitem__(slice(0, 3), model_parts(hands=False)),
         low=lambda m: m.__setitem__(slice(0, 3), model_parts(hands=False, low=True)))
    case('a model alone', dfn=False)
    case('not JSON', extra={MF: '{"nodes": ['}, expect=[('L0', MF, None, 'madcat')])
    case('no nodes', extra={MF: '{"nodes": []}', LF: '[1]'},
         expect=[('L0', MF, None, 'madcat'), ('L0', LF, None, 'madcat')])
    case('nothing under the top node', extra={MF: model(part('mech_madcat.flt'))}, expect=[('L0', MF, None, 'madcat')])
    case('no left foot', main=lambda m: find_part(m, 'lfoot').__setitem__(0, 'lpaw'),
         expect=[('L1', MF, None, 'madcat')])
    case('a right foot that isn\'t an object3d', main=lambda m: find_part(m, 'rfoot').__setitem__(2, 'Empty'),
         expect=[('L1', MF, None, 'madcat')])
    case('no head', main=lambda m: drop(m, 'head'), expect=[('L2', MF, None, 'madcat')])
    case('a firepoint not in the model', main=lambda m: find_part(m, 'fp2').__setitem__(0, 'firepoint02'),
         expect=[('L3', FILE, lambda t: line_of(t, '"fp2"'), 'fp2')])
    case('a firepoint under no part',
         extra={MF: model(part('mech_madcat.flt', part('madcat', part('fp1'), (lambda m: (drop(m, 'fp1'), m)[1])(
             model_parts()))))},
         expect=[('L4', FILE, lambda t: line_of(t, '"fp1"'), 'fp1')])
    case('the low-detail model without a calf', low=lambda m: drop(m, 'rcalf'), expect=[('L5', LF, None, 'madcat')])
    case('toes numbered wrong', main=lambda m: find_part(m, 'ltoe02').__setitem__(0, 'ltoe03'),
         low=lambda m: find_part(m, 'rtoe01').__setitem__(0, 'rtoe_a'),
         expect=[('L6', MF, None, 'madcat'), ('L6', LF, None, 'madcat')])
    case('no butt', main=lambda m: drop(m, 'butt'), expect=[('L7', MF, None, 'madcat')])
    return out


def load_python(path):
    spec = importlib.util.spec_from_file_location('check_mech_under_test', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


NODE_RUN = r'''
const M = require(process.argv[1]);
const cases = JSON.parse(require('fs').readFileSync(0, 'utf8'));
process.stdout.write(JSON.stringify(cases.map((c) => M.check(c.files, c.rows))));
'''


def run_js(path, all_cases):
    r = subprocess.run(['node', '-e', NODE_RUN, str(path)], input=json.dumps(all_cases), capture_output=True,
                       text=True, timeout=300)
    if r.returncode:
        raise RuntimeError(f'node failed: {r.stderr.strip()[:300]}')
    return json.loads(r.stdout)


def run_py(path, all_cases):
    m = load_python(path)
    out = []
    for c in all_cases:
        problems, summary = m.check(c['files'], c['rows'])
        out.append(json.loads(json.dumps({'problems': problems, 'summary': summary})))
    return out


def judge(all_cases, py, js):
    bad = []
    for c, p, j in zip(all_cases, py, js):
        got = [(x['code'], x['file'], x['line'], x['where']) for x in p['problems']]
        if got != [tuple(e) for e in c['expected']]:
            bad.append(f'{c["name"]}: python gave {got}, wanted {c["expected"]}')
        if p != j:
            bad.append(f'{c["name"]}: python and the page differ')
    return bad


# ---- the field table against the port ----

# The reference's paths, as the table's contexts (or its record names).
REFERENCE_PATHS = {
    '': ['top'], 'torso_shake': ['torso_shake'], 'firepoints/<node>, ammo': ['firepoint', 'ammo'],
    'firepoints/<node>': ['firepoint'], 'configurations/<name>': ['config'], 'configurations/<name>/engine': ['engine'],
    'configurations/<name>/armor': ['armor'], 'configurations/<name>/weapons/(...)': ['weapon'],
    'configurations/<name>/weapons/(...)/ammo': ['ammo'], 'camera': ['=views'], 'camera/<view>': ['view'],
    'camera/<view>/look_limits': ['look_limits'], 'animations': ['animations'], 'animations/canned': ['=canned'],
    'animations/canned/<effect>': ['canned'], 'animations/motion': ['=gaits'], 'animations/motion/<gait>': ['gait'],
}
# Where each context's keys are read: (file, the text it starts at, the text it ends before).
READERS = {
    'top': [('mech3/mech_reader.cpp', 'bool read_head(', 'void read_firepoints(')],
    'torso_shake': [('mech3/mech_reader.cpp', '"torso_shake"', 'lod_range')],
    'firepoint': [('mech3/mech_reader.cpp', 'void read_firepoints(', 'void read_part_slots(')],
    'config': [('mech3/mech_reader.cpp', 'void read_equipment(', 'void read_armor('),
               ('mech3/mech_reader.cpp', 'bool read_configurations(', 'LoadSaved g_load_saved')],
    'engine': [('mech3/mech_reader.cpp', 'bool read_configurations(', 'LoadSaved g_load_saved')],
    'armor': [('mech3/mech_reader.cpp', 'void read_armor(', 'void read_weapons(')],
    'weapon': [('mech3/mech_reader.cpp', 'void read_weapons(', '}  // namespace')],
    'ammo': [('mech3/mech_reader.cpp', 'void read_weapons(', '}  // namespace')],
    'view': [('mech3/player_view.cpp', 'bool MechCamera::read(', 'deg("down"')],
    'look_limits': [('mech3/player_view.cpp', '"look_limits"', 'deg("down", &look_down);\n')],
    'animations': [('mech3/mech_data.cpp', 'void load_animations(', 'for (int i = 0; i <= 6; ++i)')],
    'canned': [('mech3/mech_data.cpp', 'bool load_canned(', 'void make_cockpit(')],
    'gait': [('mech3/mech_data.cpp', 'bool load_gait(', 'bool load_action_motion(')],
}
# How a stretch of reader code takes its value, as the table's read kinds (a name kind is n).
READS = [('f', r'get_float\(|float_key\(|angle_key\(|reader_float\(|\bdeg\('), ('i', r'get_int\(|int_key\(|== zrdr::Int'),
         ('b', r'get_bool\('), ('c', r'get_i?vec[23]\(|reader_vec3\('),
         ('n', r'get_string\(|reader_string\(|list\[1\]\.type == zrdr::String')]
NAME_KINDS = {'part', 'node', 'anim', 'word', 'wep', 'fp', 'eqp'}


def region(file, start, end):
    t = (SRC / file).read_text()
    a = t.index(start)
    return t[a:t.index(end, a + len(start)) + (len(end) if end.endswith('\n') else 0)]


def against_sources():
    """The table's keys and record names are the modding reference's; each key's read kinds are the ones the ported
    readers use on it; the part, equipment, weapon and mech names are the game's tables (mech_names.cpp)."""
    bad = []
    fields = load_python(PY).FIELDS
    reference = set()
    for path, key in re.findall(r'^\s*\{("[^"]*"|C|A|Cam), "([^"]+)"',
                                (SRC / 'upgrades/reference/reference_dfn.cpp').read_text(), re.M):
        path = {'C': 'configurations/<name>', 'A': 'configurations/<name>/armor', 'Cam': 'camera/<view>'}.get(
            path, path.strip('"'))
        for ctx in REFERENCE_PATHS[path]:
            reference.add((ctx, key))
    table = {(ctx, key) for ctx, keys in fields['contexts'].items() for key, spec in keys.items()
             if not key.startswith('_') and not spec.get('unread', '').startswith('stock') and 'beside' not in spec}
    table |= {(ctx, 'hud') for ctx in ['top']}  # read for whether it is there
    table |= {('=' + kind, name) for kind, names in fields['names'].items() for name in names}
    for ctx, key in sorted(table - reference):
        bad.append(f'the table has {ctx} {key}, which the modding reference lacks')
    for ctx, key in sorted(reference - table):
        bad.append(f'the modding reference has {ctx} {key}, which the table lacks')
    every = {key for _, keys in fields['contexts'].items() for key in keys}
    for ctx, keys in fields['contexts'].items():
        code = [region(*r) for r in READERS[ctx]]
        for key, spec in keys.items():
            if 'v' not in spec:
                continue
            spans = []
            for t in code:
                lines = t.splitlines()
                for i, line in enumerate(lines):
                    if f'"{key}"' in line:
                        j = i + 1
                        while j < len(lines) and not any(f'"{k}"' in lines[j] for k in every if k != key):
                            j += 1
                        spans.append('\n'.join(lines[i:j]))
            if not spans:
                bad.append(f'{ctx} {key}: no reader reads it')
                continue
            got = {kind for kind, pattern in READS for span in spans if re.search(pattern, span)}
            want = {'n' if k in NAME_KINDS else k for k in spec['v']}
            if not want <= got:
                bad.append(f'{ctx} {key}: the table says {sorted(want)}, the readers read {sorted(got)}')
    names = (SRC / 'mech3/mech_names.cpp').read_text()
    parts = re.findall(r'\{"(\w+)", \d+\}', names[names.index('kIds[]'):names.index('const char* part_name')])
    if parts != fields['parts']:
        bad.append(f'the table\'s parts are not part_id\'s: {parts}')
    eq = re.findall(r'"(\w+)"', names[names.index('kEquipment[15]'):names.index('kWeapons[38]')])
    if eq != fields['equipment']:
        bad.append(f'the table\'s equipment is not the game\'s: {eq}')
    weapons = re.findall(r'"(\w+)"', names[names.index('kWeapons[38]'):names.index('};', names.index('kWeapons[38]'))])
    if weapons[:37] != fields['weapons']:
        bad.append(f'the table\'s weapons are not the game\'s 37: {weapons[:37]}')
    m = load_python(PY)
    init = (SRC / 'gamez/zsound/zsnd_init.cpp').read_text()
    syntax2 = init[init.index('int32_t read_syntax2('):init.index('int32_t open_device(')]
    flags = tuple(re.findall(r'has\(node, "(\w+)"\)', syntax2))
    if flags != m.SOUND_FLAGS:
        bad.append(f'sounds: the flags {m.SOUND_FLAGS} are not read_syntax2\'s has(): {flags}')
    finds = {w for pair in re.findall(r'find\(node, (?:zfix::options\(\)\.fixed \? "(\w+)" : )?"(\w+)"\)', syntax2)
             for w in pair if w}
    finds |= set(re.findall(r'get_float\(node, "(\w+)"', syntax2))
    finds |= set(re.findall(r'find\(extra, "(\w+)"\)', (SRC / 'mech3/sound_extra.cpp').read_text()))
    mine = {'QUEUE', 'RANGE', 'MINDELAY', 'SUBTITLE', 'VOLUME', 'A3DDIST'} | set(m.SOUND_FORMATS)
    if finds != mine:
        bad.append(f'sounds: the valued words {sorted(mine)} are not the readers\' {sorted(finds)}')
    grp = (SRC / 'gamez/zsound/zsnd_grp.cpp').read_text()
    group = grp[grp.index('Group* read_group('):grp.index('void groups_update(')]
    entry = grp[grp.index('void read_entry('):grp.index('GroupEntry* pick(')]
    gwords = set(re.findall(r'strcmp\(s, "(\w+)"\)', group))
    if gwords != set(m.GROUP_VALUES) | {'PLAY_SOLO', 'EXTRA', 'PLAY_COUNT'}:
        bad.append(f'sounds: the group words are not read_group\'s: {sorted(gwords)}')
    ewords = set(re.findall(r'strcmp\(s, "(\w+)"\)', entry))
    if ewords != set(m.ENTRY_VALUES) | {'PLAY_SOLO'}:
        bad.append(f'sounds: the entry words are not read_entry\'s: {sorted(ewords)}')
    names = (SRC / 'mech3/mech_names.cpp').read_text()
    table = names[names.index('const char* part_name('):]
    table = re.findall(r'"(\w+)"', table[:table.index('}')])
    if tuple(table) != m.PART_NAMES:
        bad.append(f'models: PART_NAMES {m.PART_NAMES} are not part_name\'s {tuple(table)}')
    build = (SRC / 'mech3/mech_build.cpp').read_text()
    body = build[build.index('bool mech_parts(Mech& m) {'):]
    body = body[:body.index('h.part_setup(')]
    ids = {}
    for header in sorted((SRC / 'mech3').glob('*.h')):
        e = re.search(r'kTorso = 1,([^}]*)', header.read_text())
        if e:
            ids = {k: i for i, k in enumerate(['kTorso'] + re.findall(r'(k\w+)', e.group(1)), 1)}
            break
    order = tuple(m.PART_NAMES[ids[k] - 1] for k in re.findall(r'dfn\.parts\[(k\w+)\]', body))
    if order != m.BUILD_ORDER:
        bad.append(f'models: BUILD_ORDER {m.BUILD_ORDER} is not mech_parts\' {order}')
    if '"butt"' not in build or '"%ctoe%02d"' not in (SRC / 'mech3/mech_part_build.cpp').read_text():
        bad.append('models: the jump jets\' "butt" or the toes\' "%ctoe%02d" are no longer in the build')
    mechs = {m: 'clan' if t == '1' else 'sphere' for m, t in
             re.findall(r'\{"(\w+)", (\d)\}', names[names.index('kMechs[19]'):names.index('kEquipment[15]')])}
    if mechs != fields['mechs']:
        bad.append(f'the table\'s mechs are not the game\'s: {mechs}')
    return bad


def against_marks():
    """A note the game's own files raise is marked on both sides; the same fault a mod adds elsewhere isn't."""
    snd = sounds_base()
    mech = at(snd, 'SETS', 'mech')
    mech[0][0:3] = ['mech_heat_critical', '0001.wav', 'VOICE_QUEUE']
    mech.append(['snd_new', 'new.wav', 'VOICE_QUEUE'])
    dfn = base()
    at(dfn, 'recoil_slide')[0] = '1.5.0'
    c = [{'name': 'marks', 'files': {SND: text(snd), 'dfn_strider.zrd.json': text(dfn), FILE: text(dfn)},
          'rows': None, 'expected': []}]
    py, js = run_py(PY, c), run_js(JS, c)
    got = sorted((p['code'], p['file'], p['where'], bool(p.get('stock'))) for p in py[0]['problems'])
    want = [('A7', SND, 'set mech: mech_heat_critical', True), ('A7', SND, 'set mech: snd_new', False),
            ('M14', FILE, 'madcat', False), ('M14', 'dfn_strider.zrd.json', 'strider', True)]
    bad = [] if got == want else [f'marks: got {got}, wanted {want}']
    if py != js:
        bad.append('marks: python and the page differ')
    return bad


def against_stock(folder, mechlib=None):
    """Every stock dfn and sounds.zrd: both sides agree, and only the game's own known faults are reported, as notes:
    the Elemental's armor, the Strider's recoil_slide, the Sunder's extra; in sounds.zrd three VOICE_QUEUEs, the AMS's
    3D list, the six ammo groups' PLAY_COUNT and six names neither a sound nor a group (docs/discoveries.md)."""
    files = {p.name: p.read_text() for p in sorted(Path(folder).glob('dfn_*.json'))}
    if len(files) != 19 or not (Path(folder) / SND).exists():
        return [f'stock: {len(files)} dfn files in {folder}, wanted 19, and {SND}']
    files[SND] = (Path(folder) / SND).read_text()
    if mechlib:
        models = {p.name: p.read_text() for p in sorted(Path(mechlib).glob('mech_*.flt.json'))}
        if len(models) != 56:  # 19 mechs, each with _1, and _hud but for the Elemental
            return [f'stock: {len(models)} mech models in {mechlib}, wanted 56']
        files.update(models)
    c = [{'name': 'stock', 'files': files, 'rows': None, 'expected': []}]
    py, js = run_py(PY, c), run_js(JS, c)
    got = sorted((x['code'], x['file'], x['severity']) for x in py[0]['problems'])
    want = sorted([('M3', 'dfn_elemental.zrd.json', 'note'), ('M14', 'dfn_strider.zrd.json', 'note'),
                   ('M11', 'dfn_sunder.zrd.json', 'note')] + [('A7', SND, 'note')] * 4 + [('A10', SND, 'note')] * 6 +
                  [('A11', SND, 'note')] * 6)
    bad = [] if got == want else [f'stock: got {got}, wanted {want}']
    unmarked = [(p['code'], p['file'], p['where']) for p in py[0]['problems'] if not p.get('stock')]
    if unmarked:
        bad.append(f'stock: not marked as also in the stock game: {unmarked}')
    if mechlib and py[0]['summary']['models'] != 19:
        bad.append(f'stock: {py[0]["summary"]["models"]} models checked, wanted 19')
    if py != js:
        bad.append('stock: python and the page differ')
    return bad


def tagged(path, marker):
    return [i for i, line in enumerate(path.read_text().splitlines()) if marker in line]


def broken_copy(path, index, folder):
    """The file with the report on line `index` switched off: the call stays, its problem goes nowhere."""
    lines = path.read_text().splitlines(keepends=True)
    if path.suffix == '.py':
        assert re.search(r'(self\.say|problem)\(', lines[index]), lines[index]
        lines[index] = re.sub(r'(self\.say|problem)\(', '(lambda *a, **k: None)(', lines[index], count=1)
    else:
        assert re.search(r'(self\.say|this\.say|problem)\(', lines[index]), lines[index]
        lines[index] = re.sub(r'(self\.say|this\.say|problem)\(', '(function () {})(', lines[index], count=1)
    folder = Path(tempfile.mkdtemp(dir=folder))  # its own folder: same size, same second, so a shared one reuses .pyc
    copy_ = folder / path.name
    copy_.write_text(''.join(lines))
    if path.suffix == '.py':
        (folder / 'web').mkdir()
        shutil.copy(JS, folder / 'web' / JS.name)  # the table check_mech.py reads
        shutil.copy(HERE / 'check_weapons.py', folder)
        shutil.copy(HERE / 'patch_weapons.py', folder)
        shutil.copy(HERE / 'web' / 'weapon-check.js', folder / 'web')
    else:
        shutil.copy(HERE / 'web' / 'weapon-check.js', folder)
    return copy_


def main(argv):
    all_cases = cases() + sound_cases() + model_cases()
    py, js = run_py(PY, all_cases), run_js(JS, all_cases)
    failures = judge(all_cases, py, js) + against_sources() + against_marks()
    if '--stock' in argv:
        failures += against_stock(argv[argv.index('--stock') + 1],
                                  argv[argv.index('--mechlib') + 1] if '--mechlib' in argv else None)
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
