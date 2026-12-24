#!/usr/bin/env python3
"""check_weapons.py and web/weapon-check.js on the same made-up files: each must give the expected problems, and both
the very same output. Row cases also go through proxy_install.py's `check` (a reader.zbd and Mech3Msg.dll built from
the same made-up data), which must refuse exactly when the page reports a row problem. Then each `rule:` line is
switched off, in either file, and the cases must catch it.

    python3 tools/weapon-patch/test_weapon_check.py [--no-breaks]

Needs Python 3 and Node. No game files: every file here is made up.
"""
import contextlib
import importlib.util
import io
import json
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True  # the breaks load several copies of one file
sys.path.insert(0, str(HERE))
import patch_weapons as pw  # noqa: E402
import proxy_install as pi  # noqa: E402

PY, JS = HERE / 'check_weapons.py', HERE / 'web' / 'weapon-check.js'

# ---- the made-up files ----

WEAPONS = [
    ('TestLaser', ['DESC', ['MSG_TEST_LASER'], 'DAMAGE', [5.0], 'FIRE_RATE', [0.25],
                   'MASS', ['sphere', [5, 2], 'clan', [4, 1]], 'NAMESOUND', ['snd_a']]),
    ('TestCannon', ['DESC', ['MSG_TEST_CANNON'], 'DAMAGE', [10.0], 'FIRE_RATE', [0.5],
                    'MASS', ['sphere', [12, 7], 'ammo', [1, 1]], 'NAMESOUND', ['snd_b']]),
    ('TestMissile', ['DESC', ['MSG_TEST_MISSILE'], 'MILITARY_NAME', ['MSG_TEST_MIL'], 'FIRE_RATE', [1.0],
                     'MASS', ['clan', [3, 1], 'ammo', [1, 1]], 'IMPACT', None]),
    ('TestBeam', ['DESC', ['MSG_TEST_BEAM'], 'BEAM', ['TIME_TO_MAX_RANGE', [0.0001], 'BOUNCE', [0]],
                  'FIRE_RATE', [0.0001], 'MASS', ['sphere', [1, 1]], 'NAMESOUND', ['snd_c']]),
    ('TestNoMass', ['DESC', ['MSG_TEST_BEAM'], 'DAMAGE', [1.0], 'FIRE_RATE', [0.25],
                    'FIRE', ['EFFECT', None, 'SOUND', ['snd_a', 'snd_b']],
                    'IMPACT', ['default', ['ANIMATION', None], 'mech', ['SOUND', ['snd_a']]]]),
]
SOUNDS = json.dumps([['SYNTAX', [2], 'SETS', ['common', [['snd_a', 'a.wav'], ['snd_b', 'b.wav', 'VOLUME', 0.5]],
                                               'mech', [['snd_c', 'c.wav']]],
                      'SOUND_GROUPS', [['snd_group', ['snd_a'], ['snd_b']]]]], indent=2) + '\n'
SOILS = json.dumps([['dirt', 'mud', 'mech', 'ice']], indent=2) + '\n'
NAMES = [b'MSG_TEST_LASER', b'MSG_TEST_CANNON', b'MSG_TEST_MISSILE', b'MSG_TEST_MIL', b'MSG_TEST_BEAM']
IDS = [(0x2ee, 0x2f0)]


def weapons_text(weapons=WEAPONS):
    """As unzbd writes it: one list holding VERSION and BALLISTICS, two-space indents, null for an empty list."""
    ballistics = []
    for name, fields in weapons:
        ballistics += [name, fields]
    return json.dumps([['VERSION', [2], 'BALLISTICS', ballistics]], indent=2) + '\n'


GOOD = weapons_text()
GOOD_ROWS = '# name family tech ammo label\nTestLaser 3 both no 0x2ee\n\nTestCannon   7  sphere  yes  0x2ef  # a note\n'


def line_of(text, needle, nth=1):
    at = -1
    for _ in range(nth):
        at = text.index(needle, at + 1)
    return text.count('\n', 0, at) + 1


def insert_before(text, needle, lines, nth=1):
    """`lines` inserted as whole lines before the line holding the nth `needle`."""
    at = -1
    for _ in range(nth):
        at = text.index(needle, at + 1)
    start = text.rindex('\n', 0, at) + 1
    return text[:start] + lines + text[start:]


def changed(name, fields, weapons=WEAPONS, drop=()):
    """The made-up weapons with `fields` added at the end of `name`'s, and the fields named in `drop` taken out."""
    out = []
    for n, f in weapons:
        if n == name:
            f = [x for i, x in enumerate(f) if not (i % 2 == 0 and x in drop or i % 2 and f[i - 1] in drop)] + fields
        out.append((n, f))
    return out


def with_fields(name, fields, drop=()):
    return weapons_text(changed(name, fields, drop=drop))


def drop_last_bracket(text):
    at = text.rindex(']')
    return text[:at] + text[at + 1:]


def pe_dll(names=NAMES, ids=IDS, rsrc=True):
    """A small PE: a .data section holding the names, and a .rsrc with one RT_MESSAGETABLE holding the id ranges."""
    data = b'\0' + b'\0'.join(names) + b'\0'
    data += bytes(-len(data) % 0x200)
    va = 0x2000
    # Three directory levels (type 11, name 1, language 0x409), a data entry, then the MESSAGE_RESOURCE_DATA.
    blocks = struct.pack('<I', len(ids)) + b''.join(struct.pack('<III', lo, hi, 0) for lo, hi in ids)

    def directory(id_, target):
        return struct.pack('<IIHHHH', 0, 0, 0, 0, 0, 1) + struct.pack('<II', id_, target)
    res = directory(11, 0x80000000 | 24) + directory(1, 0x80000000 | 48) + directory(0x409, 72)
    res += struct.pack('<IIII', va + 88, len(blocks), 0, 0) + blocks
    res += bytes(-len(res) % 0x200)
    sections = [(b'.data', 0x1000, data)] + ([(b'.rsrc', va, res)] if rsrc else [])
    pe = 0x40
    head = bytearray(0x200)
    head[:2] = b'MZ'
    struct.pack_into('<I', head, 0x3c, pe)
    head[pe:pe + 4] = b'PE\0\0'
    struct.pack_into('<HH', head, pe + 4, 0x14c, len(sections))
    struct.pack_into('<H', head, pe + 20, 0xe0)
    raw = 0x200
    body = b''
    for i, (name, sva, blob) in enumerate(sections):
        o = pe + 24 + 0xe0 + i * 40
        head[o:o + 8] = name.ljust(8, b'\0')
        struct.pack_into('<IIII', head, o + 8, len(blob), sva, len(blob), raw)
        raw += len(blob)
        body += blob
    return bytes(head) + body


DLL = pe_dll()


def zrd(value, out):
    if isinstance(value, bool):
        raise ValueError('no booleans')
    if value is None:
        value = []
    if isinstance(value, int):
        out += struct.pack('<ii', 1, value)
    elif isinstance(value, float):
        out += struct.pack('<if', 2, value)
    elif isinstance(value, str):
        b = value.encode('latin-1')
        out += struct.pack('<iI', 3, len(b)) + b
    else:
        out += struct.pack('<iI', 4, len(value) + 1)
        for item in value:
            zrd(item, out)


def reader_zbd(text):
    """A reader.zbd holding weapons.zrd made from the JSON, as rezbd would (patch_weapons.weapon_defs reads it)."""
    body = bytearray()
    zrd(json.loads(text), body)
    entry = struct.pack('<II', 0, len(body)) + b'weapons.zrd'.ljust(64, b'\0')
    entry += bytes(0x94 - len(entry))
    return bytes(body) + entry + struct.pack('<II', 1, 1)


# ---- the cases: (name, weapons.json, rows, dll, expected [(code, line, weapon)]) ----

def cases():
    out = []

    def case(name, weapons, rows, dll, expected, names=None, sounds=None, soils=None, says=None):
        out.append({'name': name, 'weapons': weapons, 'rows': rows, 'dll': dll, 'expected': expected, 'names': names,
                    'sounds': sounds, 'soils': soils, 'says': says})

    case('good, all three', GOOD, GOOD_ROWS, DLL, [])
    case('good, the list alone', GOOD, None, None, [])
    case('good, the rows alone', None, GOOD_ROWS, None, [])
    case('good, with sounds and soils', GOOD, None, None, [], sounds=SOUNDS, soils=SOILS)

    # S1
    t = GOOD.replace('"DAMAGE",\n', '"DAMAGE"\n', 1)
    case('S1 a missing comma', t, None, None, [('S1', line_of(t, '"DAMAGE"') + 1, None)])
    t = GOOD.replace('"snd_a"\n', '"snd_a",\n', 1)
    case('S1 a comma before ]', t, None, None, [('S1', line_of(t, '"snd_a"') + 1, None)])
    t = GOOD.replace('5.0', 'true', 1)
    case('S1 true', t, None, None, [('S1', line_of(t, 'true'), None)])

    # S2
    case('S2 not one list', '[\n  1\n]\n', None, None, [('S2', 1, None)])
    t = insert_before(GOOD, '"BALLISTICS"', '    "VERSION",\n    [\n      3\n    ],\n')
    case('S2 VERSION twice', t, None, None, [('S2', line_of(t, '"VERSION"', 2), None)])
    t = GOOD[:GOOD.rindex('\n  ]\n]')] + ',\n    "JUNK",\n    [\n      1\n    ]\n  ]\n]\n'
    case('S2 a stray entry at the top', t, None, None, [('S2', line_of(t, '"JUNK"'), None)])
    case('S2 no BALLISTICS', '[\n  [\n    "VERSION",\n    [\n      2\n    ]\n  ]\n]\n', None, None, [('S2', 2, None)])
    t = GOOD.replace('    "VERSION",\n    [\n      2\n    ],\n', '', 1)
    case('S2 no VERSION', t, None, None, [('S2', 2, None)])

    # S3: a modder's real case, a field pasted with the ] that closed its weapon, in the middle and next to the end
    frag = '      "NAMESOUND",\n      [\n        "snd_x"\n      ]\n    ],\n'
    t = drop_last_bracket(insert_before(GOOD, '"TestMissile"', frag))
    rows = GOOD_ROWS + 'TestMissile 5 clan yes 0x2f0\n'
    case('S3 the list closed in the middle', t, rows, DLL,
         [('S3', line_of(t, '"snd_x"') + 2, 'NAMESOUND'),
          ('S5', line_of(t, '"NAMESOUND"', 3), 'NAMESOUND'),
          ('R1', 5, 'TestMissile')],
         names=['TestMissile', 'TestBeam', 'TestNoMass'])
    t = drop_last_bracket(insert_before(GOOD, '"TestNoMass"', frag))
    case('S3 the list closed next to the end', t, None, None,
         [('S3', line_of(t, '"snd_x"') + 2, 'NAMESOUND'), ('S5', line_of(t, '"NAMESOUND"', 4), 'NAMESOUND')],
         names=['TestNoMass'])
    t = drop_last_bracket(GOOD.replace('],\n      "TestMissile"', ']\n    ],\n      "TestMissile"', 1))
    case('S3 an extra ] alone', t, None, None, [('S3', line_of(t, '"TestMissile"') - 1, 'TestCannon')],
         names=['TestMissile', 'TestBeam', 'TestNoMass'])

    # S4 to S7
    t = insert_before(GOOD, '"TestBeam"', '      55555,\n')
    case('S4 a number for a name', t, None, None, [('S4', line_of(t, '      55555,'), 'TestMissile')])
    t = insert_before(GOOD, '"TestBeam"', '      "Lonely",\n')
    case('S4 a name without its list', t, None, None, [('S4', line_of(t, '"Lonely"'), 'Lonely')])
    t = insert_before(GOOD, '"TestBeam"', '      "Odd",\n      [\n        1,\n        2\n      ],\n')
    case('S5 a list that is not fields', t, None, None, [('S5', line_of(t, '"Odd"'), 'Odd')])
    t = weapons_text(WEAPONS + [WEAPONS[3]])
    case('S6 a weapon twice', t, None, None, [('S6', line_of(t, '"TestBeam"', 2), 'TestBeam')])
    w = [(n, f + ['DAMAGE', [6.0]] if n == 'TestLaser' else f) for n, f in WEAPONS]
    t = weapons_text(w)
    case('S7 a field twice (a note)', t, None, None, [('S7', line_of(t, '"DAMAGE"', 2), 'TestLaser')])

    # rows
    bad = ('TestLaser "3 both no 0x2ee\n'          # 1 No closing quotation
           'TestLaser 3 both no\n'                   # 2 4 fields
           'Test-Laser 3 both no 0x2ee\n'            # 3 bad name
           'TestLaser 15 both no 0x2ee\n'            # 4 family
           'TestLaser 3 neither no 0x2ee\n'          # 5 tech
           'TestLaser 3 both maybe 0x2ee\n'          # 6 ammo
           'TestLaser 3 both no 307x\n'              # 7 label
           'TestLaser 3 both no 0x10000\n'           # 8 out of range
           'TestLaser 3 both no 0\n'                 # 9 out of range
           'TestLaser 3 both no \\\n'                # 10 No escaped character
           "Test'Laser' 3 both no 0x2ee\n")          # 11 good: quotes join
    case('R0 the rows\' grammar', GOOD, bad, None, [('R0', n, None) for n in range(1, 11)])
    case('R1 no definition, and the wrong case', GOOD, 'testlaser 3 both no 0x2ee\nNoSuchGun 3 both no 0x2ee\n', None,
         [('R1', 1, 'testlaser'), ('R1', 2, 'NoSuchGun')])
    case('R2 no MASS', GOOD, 'TestNoMass 1 none no 0x2ee\n', None, [('R2', 1, 'TestNoMass')])
    case('R2 a tech without its MASS', GOOD, 'TestBeam 1 clan no 0x2ee\nTestMissile 1 both yes 0x2ee\n', None,
         [('R2', 1, 'TestBeam'), ('R2', 2, 'TestMissile')])
    case('R3 ammo against MASS', GOOD, 'TestLaser 3 sphere yes 0x2ee\nTestCannon 7 sphere no 0x2ef\n', None,
         [('R3', 1, 'TestLaser'), ('R3', 2, 'TestCannon')])
    case('R4 a row twice', GOOD, 'TestLaser 3 both no 0x2ee\nTESTLASER 3 both no 0x2ee\n', None,
         [('R4', 2, 'TESTLASER'), ('R1', 2, 'TESTLASER')])
    many = ''.join(f'Gun{i} 3 sphere no 0x2ee\n' for i in range(91))
    case('R5 over 127', None, many, None, [('R5', None, None)])
    case('R5 at 127 exactly', None, ''.join(f'Gun{i} 3 sphere no 0x2ee\n' for i in range(90)), None, [('R6', None, None)])
    case('R6 over the patched copy\'s 49', None, ''.join(f'Gun{i} 3 sphere no 0x2ee\n' for i in range(13)), None,
         [('R6', None, None)])
    case('R6 at 49 exactly', None, ''.join(f'Gun{i} 3 sphere no 0x2ee\n' for i in range(12)), None, [])

    # the DLL
    case('D0 not a DLL', GOOD, GOOD_ROWS, b'not a dll', [('D0', None, None)])
    case('D0 cut short', GOOD, GOOD_ROWS, b'MZ', [('D0', None, None)])
    case('D0 no resources', GOOD, GOOD_ROWS, pe_dll(rsrc=False), [('D0', None, None)])
    case('D1 a label the DLL lacks', GOOD, GOOD_ROWS + 'TestBeam 1 sphere no 0x2f5\n', DLL, [('D1', 5, 'TestBeam')])
    t = GOOD
    case('D2 a name the DLL lacks, on a weapon with no row', t, GOOD_ROWS, pe_dll([n for n in NAMES if n != b'MSG_TEST_MIL']),
         [('D2', line_of(t, '"MSG_TEST_MIL"'), 'TestMissile')])
    case('D2 a DESC that is plain text', GOOD.replace('MSG_TEST_LASER', 'Laser 600m'), GOOD_ROWS, DLL,
         [('D2', line_of(GOOD, '"MSG_TEST_LASER"'), 'TestLaser')])

    # the fields as the game reads them (made-up weapons, as a modder's would be)
    t = with_fields('TestLaser', ['VELOCITY', [900], 'RANGE', [-5], 'GRAVITY', [0]])
    case('F1 a whole number where the game reads a decimal', t, None, None,
         [('F1', line_of(t, '900'), 'TestLaser'), ('F1', line_of(t, '-5'), 'TestLaser')])
    t = with_fields('TestLaser', ['FLYOUT_HEALTH', [1.0], 'IMPACT_TYPE', [2.5], 'MASS', ['ammo', [0.5]],
                                  'U_FIRE_TIME', ['long']], drop=('MASS',))
    case('F1 a decimal where the game reads or takes a whole number, a word for a number', t, None, None,
         [('F1', line_of(t, '1.0'), 'TestLaser'), ('F1', line_of(t, '2.5'), 'TestLaser'),
          ('F1', line_of(t, '0.5', 1), 'TestLaser'), ('F1', line_of(t, '"long"'), 'TestLaser')])
    t = with_fields('TestLaser', ['EXPIRES', [0.5], 'MINE', ['yes'], 'INSTANT', ['On'], 'HIT_OWNER', [1]])
    case('F1 a switch', t, None, None, [('F1', line_of(t, '0.5'), 'TestLaser'), ('F1', line_of(t, '"yes"'), 'TestLaser')])
    t = with_fields('TestLaser', ['DESTROY_ANIMATION', [5], 'U_LOOPED', [7],
                                  'FIRE', ['ANIMATION', [3], 'SOUND', ['snd_a', 4]]])
    case('F1 a number for a name', t, None, None,
         [('F1', line_of(t, '"DESTROY_ANIMATION"') + 2, 'TestLaser'), ('F1', line_of(t, '"U_LOOPED"') + 2, 'TestLaser'),
          ('F1', line_of(t, '"ANIMATION"') + 2, 'TestLaser'), ('F1', line_of(t, '"SOUND"') + 3, 'TestLaser')])
    t = with_fields('TestLaser', ['IMPACT', ['DAMAGE_ANIM_ON_HEALTH', [[0.5, 'smoke'], [1, 'fire'], 'sparks', [0.2]]]])
    case('F1 DAMAGE_ANIM_ON_HEALTH\'s pairs', t, None, None,
         [('F1', line_of(t, '            1,'), 'TestLaser'), ('F1', line_of(t, '"sparks"'), 'TestLaser'),
          ('F1', line_of(t, '0.2\n') - 1, 'TestLaser')])
    t = GOOD.replace('"VERSION",\n    [\n      2\n', '"VERSION",\n    [\n      3\n', 1)
    case('K4 VERSION 3', t, None, None, [('K4', line_of(t, '      3'), None)])
    t = GOOD.replace('"VERSION",\n    [\n      2\n', '"VERSION",\n    [\n      2.0\n', 1)
    case('F1 VERSION 2.0', t, None, None, [('F1', line_of(t, '2.0'), None)])

    t = with_fields('TestLaser', ['HEAT', [0.5], 'FIRE', ['SOUND', ['a', 'b', 'c', 'd', 'e']],
                                  'LOCK_ON_LEAD', [], 'RANDOM_DEVIATION', []])
    case('F2 too few and too many', t, None, None,
         [('F2', line_of(t, '"HEAT"') + 1, 'TestLaser'), ('F2', line_of(t, '"SOUND"') + 1, 'TestLaser'),
          ('F2', line_of(t, '"RANDOM_DEVIATION"') + 1, 'TestLaser')])
    t = with_fields('TestBeam', ['BEAM', ['PULSE', [0.2, 0.5]], 'IMPACT', ['FREEZE', [1.0, 2.0]]], drop=('BEAM',))
    case('F2 a count the game checks', t, None, None,
         [('F2', line_of(t, '"PULSE"') + 1, 'TestBeam'), ('F2', line_of(t, '"FREEZE"') + 1, 'TestBeam')])

    t = with_fields('TestLaser', ['VELOCTY', [900.0], 'offRECOIL', [1.0], 'IMPACT', ['default', ['SOUNDS', ['snd_a']]]])
    t = t.replace('"BOUNCE",\n          [\n            0', '"BOUNCE",\n          [\n            1', 1)
    case('F3 fields the game never reads (notes)', t, None, None,
         [('F3', line_of(t, '"VELOCTY"'), 'TestLaser'), ('F3', line_of(t, '"SOUNDS"'), 'TestLaser'),
          ('F3', line_of(t, '"BOUNCE"'), 'TestBeam')])
    hot = [0.1, 0.2, 0.3, 0.4, 0.5, 0.6]
    t = with_fields('TestLaser', ['IMPACT', ['HEAT', hot], 'HEAT', [0.4, 0.1]])
    case('F4 a field after a block that has the same one', t, None, None, [('F4', line_of(t, '"HEAT"', 2), 'TestLaser')])
    t = with_fields('TestLaser', ['IMPACT', ['HEAT', hot, 'default', ['KILL_ANIMATION', ['boom'], 'SOUND', ['snd_a']]]])
    case('F5 a field only inside a block below', t, None, None,
         [('F5', line_of(t, '"KILL_ANIMATION"'), 'TestLaser'), ('F5', line_of(t, '"HEAT"'), 'TestLaser')])
    # A modder's real case: DAMAGE_ANIMATION in "default" and again in "mech". IMPACT reads the first one anywhere in
    # it, for every hit; the one in "mech" is never read.
    t = with_fields('TestLaser', ['IMPACT', ['default', ['DAMAGE_ANIMATION', ['sparkpuffs'], 'SOUND', ['snd_a']],
                                             'mech', ['DAMAGE_ANIMATION', ['exp_flash_small'], 'SOUND', ['snd_a']],
                                             'dirt', ['DAMAGE_ANIMATION', ['sparkpuffs']]]])
    first = line_of(t, '"DAMAGE_ANIMATION"')
    case('F6 a DAMAGE_ANIMATION after the first one in IMPACT', t, None, None,
         [('F6', line_of(t, '"DAMAGE_ANIMATION"', 2), 'TestLaser'), ('F6', line_of(t, '"DAMAGE_ANIMATION"', 3), 'TestLaser'),
          ('F5', first, 'TestLaser')],
         says=[['only the first DAMAGE_ANIMATION in IMPACT', f'"default" (line {first})', 'every hit, on anything',
                'never read', 'plays sparkpuffs, not exp_flash_small', f'change the DAMAGE_ANIMATION at line {first}',
                'IMPACT\'s own level'],
               ['only the first DAMAGE_ANIMATION in IMPACT', 'says the same'],
               ['in "default"', 'every hit, on anything, not just on "default" ground']])
    t = with_fields('TestLaser', ['IMPACT', ['default', ['DAMAGE_ANIMATION', ['sparkpuffs'], 'SOUND', ['snd_a']]]])
    case('F5 a lone DAMAGE_ANIMATION in a ground type counts for every hit', t, None, None,
         [('F5', line_of(t, '"DAMAGE_ANIMATION"'), 'TestLaser')],
         says=[['the DAMAGE_ANIMATION in "default"', 'every hit, on anything, not just on "default" ground']])

    t = with_fields('TestLaser', ['IMPACT', ['default', ['SOUND', ['snd_a']], 'ice', ['SOUND', ['snd_b']],
                                             'Mech', ['SOUND', ['snd_b']]]])
    case('K1 ground types the game doesn\'t know', t, None, None,
         [('K1', line_of(t, '"ice"'), 'TestLaser'), ('K1', line_of(t, '"Mech"'), 'TestLaser')])
    case('K1 a ground type a mod\'s soils.zrd adds', t, None, None, [('K1', line_of(t, '"Mech"'), 'TestLaser')],
         soils=SOILS)
    t = with_fields('TestLaser', ['BURST', ['wep', ['TestCanon'], 'count', [3], 'radius', [4.0]],
                                  'U_DESIGNATE_AIRSTRIKE', ['testnomass']])
    case('K2 a weapon name that isn\'t in the list', t, None, None,
         [('K2', line_of(t, '"TestCanon"'), 'TestLaser'), ('K2', line_of(t, '"testnomass"'), 'TestLaser')])
    t = with_fields('TestNoMass', ['U_DESIGNATE_AIRSTRIKE', ['TestCannon'], 'BURST', ['wep', ['TestLaser']]])
    case('K2 good weapon names', t, None, None, [])
    t = with_fields('TestLaser', [], drop=('FIRE_RATE',))
    case('K3 no FIRE_RATE', t, None, None, [('K3', line_of(t, '"TestLaser"'), 'TestLaser')])
    w = changed('TestLaser', ['FIRE_RATE', [0.0]], drop=('FIRE_RATE',))
    t = weapons_text(changed('TestCannon', ['FIRE_RATE', [0.001]], w, drop=('FIRE_RATE',)))
    case('K3 FIRE_RATE 0, and one shot every 1000 seconds (a note)', t, None, None,
         [('K3', line_of(t, '0.0'), 'TestLaser'), ('K3', line_of(t, '0.001'), 'TestCannon')])
    t = with_fields('TestBeam', ['VELOCITY', [900.0], 'MASS', ['sphere', [1, 1], 'ammo', [10]]], drop=('MASS',))
    case('K3 a beam with VELOCITY and ammo (notes)', t, None, None,
         [('K3', line_of(t, '"VELOCITY"'), 'TestBeam'), ('K3', line_of(t, '"MASS"', 4), 'TestBeam')])
    t = with_fields('TestLaser', ['FLYOUT', ['EFFECT', ['smoke'], 'MODEL', ['shell.flt']]])
    case('K5 MODEL with an EFFECT (a note)', t, None, None, [('K5', line_of(t, '"MODEL"'), 'TestLaser')])

    case('N0 sounds.zrd.json not JSON', GOOD, None, None, [('N0', 2, None)], sounds='[\n  {\n')
    case('N0 sounds.zrd.json without SETS', GOOD, None, None, [('N0', 1, None)], sounds='[\n  [\n    1\n  ]\n]\n')
    case('N0 soils.zrd.json not JSON', GOOD, None, None, [('N0', 3, None)], soils='[\n  "dirt",\n')
    case('N0 soils.zrd.json not a list of names', GOOD, None, None, [('N0', 1, None)], soils='[\n  "dirt"\n]\n')
    t = with_fields('TestLaser', ['FIRE', ['SOUND', ['snd_A', 'snd_group']], 'U_RECHARGE_SND', ['snd_d']])
    t = t.replace('"VERSION",', '"NO_AMMO_WARNING",\n    [\n      "click"\n    ],\n    "VERSION",', 1)
    case('N1 sound names sounds.zrd doesn\'t have', t, None, None,
         [('N1', line_of(t, '"click"'), None), ('N1', line_of(t, '"snd_A"'), 'TestLaser'),
          ('N1', line_of(t, '"snd_d"'), 'TestLaser')], sounds=SOUNDS)
    case('N1 not without sounds.zrd', t, None, None, [])
    t = with_fields('TestLaser', ['U_DESIGNATE_AIRSTRIKE', ['TestCannon']])
    case('N2 a weapon named inside an earlier one', t, None, None, [('N2', line_of(t, '"TestCannon"', 2), 'TestCannon')])
    return out


# ---- running both ----

def load_python(path):
    spec = importlib.util.spec_from_file_location('check_weapons_under_test', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


NODE_RUN = r'''
const W = require(process.argv[1]);
const cases = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const out = cases.map((c) => W.check(c.weapons, c.rows, c.dll === null ? null : Uint8Array.from(Buffer.from(c.dll, 'base64')),
  c.sounds, c.soils));
process.stdout.write(JSON.stringify(out));
'''


def run_js(path, all_cases):
    import base64
    payload = [{'weapons': c['weapons'], 'rows': c['rows'], 'sounds': c['sounds'], 'soils': c['soils'],
                'dll': None if c['dll'] is None else base64.b64encode(c['dll']).decode()} for c in all_cases]
    r = subprocess.run(['node', '-e', NODE_RUN, str(path)], input=json.dumps(payload), capture_output=True, text=True,
                       timeout=120)
    if r.returncode:
        raise RuntimeError(f'node failed: {r.stderr.strip()[:300]}')
    return json.loads(r.stdout)


def run_py(path, all_cases):
    m = load_python(path)
    results = []
    for c in all_cases:
        problems, summary = m.check(c['weapons'], c['rows'], c['dll'], c['sounds'], c['soils'])
        results.append(json.loads(json.dumps({'problems': problems, 'summary': summary})))
    return results


def judge(all_cases, py, js):
    """Lines saying what failed; empty when every case is right on both sides."""
    bad = []
    for c, p, j in zip(all_cases, py, js):
        got = [(x['code'], x['line'], x['weapon']) for x in p['problems']]
        if got != c['expected']:
            bad.append(f'{c["name"]}: python gave {got}, wanted {c["expected"]}')
        if p != j:
            bad.append(f'{c["name"]}: python and the page differ')
        for x, words in zip(p['problems'], c['says'] or []):
            missing = [w for w in words if w not in x['text']]
            if missing:
                bad.append(f'{c["name"]}: {x["code"]} line {x["line"]} doesn\'t say {missing}: {x["text"]}')
        if c['names'] is not None:
            s3 = [x for x in p['problems'] if x['code'] == 'S3']
            if not s3 or s3[0].get('names') != c['names']:
                bad.append(f'{c["name"]}: the weapons outside the list are not {c["names"]}')
    return bad


def against_proxy_check(all_cases):
    """proxy_install's check (reader.zbd and Mech3Msg.dll built from the case) refuses exactly when the page
    finds a row problem: R0-R5, D1, or a D2 on a row's own weapon."""
    bad = []
    m = load_python(PY)
    with tempfile.TemporaryDirectory() as tmp:
        for c in all_cases:
            if c['weapons'] is None or c['rows'] is None:
                continue
            dll = DLL if c['dll'] is None else c['dll']
            problems, _ = m.check(c['weapons'], c['rows'], dll)
            if any(p['code'] in ('S1', 'S2', 'S3', 'S4', 'S5', 'S6') for p in problems):
                continue  # no reader.zbd can hold a broken list as the page sees it
            game = Path(tmp) / c['name'].replace(' ', '_').replace("'", '')
            (game / 'zbd').mkdir(parents=True)
            (game / 'zbd' / 'reader.zbd').write_bytes(reader_zbd(c['weapons']))
            (game / 'Mech3Msg.dll').write_bytes(dll)
            row_names = set()
            for line in c['rows'].splitlines():
                try:
                    parts = shlex.split(line, comments=True)
                except ValueError:
                    continue
                if parts:
                    row_names.add(parts[0])
            page = any(p['severity'] == 'error' and (p['code'][0] == 'R' or p['code'] in ('D0', 'D1') or
                                                     (p['code'] == 'D2' and p['weapon'] in row_names)) for p in problems)
            try:
                pi.check_rows(game, c['rows'])
                proxy = False
            except (pw.Refused, ValueError, struct.error, IndexError):
                proxy = True
            if page != proxy:
                bad.append(f'{c["name"]}: the page {"refuses" if page else "passes"}, proxy_install check '
                           f'{"refuses" if proxy else "passes"}')
    return bad


def against_check_json(all_cases):
    """proxy_install.py check --weapons refuses exactly when the page finds an error, structure ones included, and its
    command line says so in its exit code."""
    bad = []
    m = load_python(PY)
    with tempfile.TemporaryDirectory() as tmp:
        for i, c in enumerate(all_cases):
            if c['weapons'] is None or c['rows'] is None:
                continue
            game = Path(tmp) / str(i)
            game.mkdir()
            if c['dll'] is not None:
                (game / 'Mech3Msg.dll').write_bytes(c['dll'])
            problems, _ = m.check(c['weapons'], c['rows'], c['dll'])
            page = any(p['severity'] == 'error' for p in problems)
            try:
                pi.check_json(game, c['weapons'], c['rows'])
                proxy = False
            except pw.Refused as e:
                proxy = True
                if problems and problems[0]['text'] not in str(e):
                    bad.append(f'{c["name"]}: check --weapons does not say {problems[0]["code"]} as the page does')
            if page != proxy:
                bad.append(f'{c["name"]}: the page {"refuses" if page else "passes"}, check --weapons '
                           f'{"refuses" if proxy else "passes"}')
            (game / 'w.json').write_text(c['weapons'])
            (game / 'rows.txt').write_text(c['rows'])
            if c['name'] in ('good, all three', 'S3 the list closed in the middle'):
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    code = pi.main(['check', str(game), str(game / 'rows.txt'), '--weapons', str(game / 'w.json')])
                if code != (1 if page else 0):
                    bad.append(f'{c["name"]}: check --weapons exits {code}')
    return bad


def against_parse_rows(all_cases):
    """Every R0 text is parse_rows' own refusal for that line, word for word, and no other line is refused."""
    bad = []
    m = load_python(PY)
    for c in all_cases:
        if c['rows'] is None:
            continue
        problems, _ = m.check(None, c['rows'], None)
        mine = {p['line']: p['text'] for p in problems if p['code'] == 'R0'}
        for n, line in enumerate(c['rows'].splitlines(), 1):
            try:
                pw.parse_rows('\n' * (n - 1) + line)
                theirs = None
            except pw.Refused as e:
                theirs = str(e)
            if mine.get(n) != theirs:
                bad.append(f'{c["name"]} line {n}: page {mine.get(n)!r}, parse_rows {theirs!r}')
    return bad


# ---- the field table against the port ----

SRC = HERE.parent.parent / 'src'
# The modding reference's path column, as the table's contexts.
REFERENCE_PATHS = {'': ['top'], 'W': ['weapon'], 'E': ['effect'], 'BEAM': ['BEAM'], 'CRATER, QUICKSAND': ['CRATER'],
                   'IMPACT': ['IMPACT'], 'SALVO, BURST': ['SALVO', 'BURST'], 'SALVO': ['SALVO'], 'MASS': ['MASS'],
                   'BURST': ['BURST'], 'a weapon, IMPACT': ['weapon', 'IMPACT']}
# Where each context's keys are read: (file, the line it starts after, the line it ends before).
READERS = {
    'top': [('gamez/zweapon/zwep_init.cpp', 'int init(', 'if (bal) {')],
    'weapon': [('gamez/zweapon/zwep_init.cpp', 'Node* n = zrdr::find(bal, item(bal, k).s);', 'Node* imp = zrdr::find(n'),
               ('gamez/zweapon/zwep_init.cpp', 'Node* imp = zrdr::find(n', 'read_effect(imp,'),
               ('mech3/weapon.cpp', 'WeaponType::WeaponType(', 'WeaponType::~WeaponType')],
    'BEAM': [('gamez/zweapon/zwep_init.cpp', 'zrdr::find(n, "BEAM")', 'zrdr::find(n, "CRATER")')],
    'CRATER': [('gamez/zweapon/zwep_init.cpp', 'void read_crater(', 'void read_target_heat(')],
    'IMPACT': [('gamez/zweapon/zwep_init.cpp', 'Node* imp = zrdr::find(n', 'Shells with gravity')],
    'effect': [('gamez/zweapon/zwep_init.cpp', 'void read_effect(', 'int init(')],
    'SALVO': [('mech3/weapon.cpp', 'zrdr::find(node, "SALVO")', 'zrdr::find(node, "MASS")')],
    'MASS': [('mech3/weapon.cpp', 'zrdr::find(node, "MASS")', 'zrdr::find(node, "BURST")')],
    'BURST': [('mech3/weapon.cpp', 'zrdr::find(node, "BURST")', 'zrdr::get_bool(node, "ISNARC"')],
}
# How a stretch of reader code takes its value, as the table's read kinds (a name kind is n).
READS = [('f', r'get_float\(|type == zrdr::Float'), ('i', r'get_int\('), ('b', r'read_bit\(|get_bool\('),
         ('c', r'get_i?vec2\('), ('n', r'get_string\(|\.s\b'), ('d', r'\.f\b|read_target_heat\('), ('w', r'\.i\b')]


def region(file, start, end):
    text = (SRC / file).read_text()
    a = text.index(start)
    return text[a:text.index(end, a + len(start))]


def against_sources():
    """The table's keys are the modding reference's, context by context, and each key's read kinds are the ones the
    ported readers use on it; the first six ground types are the game's own."""
    import re
    bad = []
    fields = load_python(PY).FIELDS
    reference = set()
    for path, key in re.findall(r'^\s*\{(W|E|"[^"]*"), "([^"]+)"', (SRC / 'upgrades/reference/reference_weapons.cpp')
                                .read_text(), re.M):
        for ctx in REFERENCE_PATHS[path.strip('"')]:
            reference.add((ctx, key))
    table = {(ctx, key) for ctx, keys in fields['contexts'].items() for key in keys}
    for ctx, key in sorted(table - reference):
        bad.append(f'the table has {ctx} {key}, which the modding reference lacks')
    for ctx, key in sorted(reference - table):
        bad.append(f'the modding reference has {ctx} {key}, which the table lacks')
    every = {key for _, key in table}
    for ctx, keys in fields['contexts'].items():
        code = [region(*r) for r in READERS[ctx]]
        for key, spec in keys.items():
            spans = []
            for text in code:
                lines = text.splitlines()
                for i, line in enumerate(lines):
                    if f'"{key}"' in line:
                        j = i + 1
                        while j < len(lines) and not any(f'"{k}"' in lines[j] for k in every if k != key):
                            j += 1
                        spans.append('\n'.join(lines[i:j]))
            if not spans:
                bad.append(f'{ctx} {key}: no reader reads it')
                continue
            got = set()
            for span in spans:
                kinds = {kind for kind, pattern in READS if re.search(pattern, span)}
                got |= kinds - {'d', 'w'} if re.search(r'type == zrdr::(Int|Float)', span) else kinds  # read by type
            want = {'n' if k in fields['names'] else k for k in spec.get('v', []) + spec.get('pairs', []) +
                    ([spec['rep']] if 'rep' in spec else [])}
            if not want <= got:
                bad.append(f'{ctx} {key}: the table says {sorted(want)}, the readers read {sorted(got)}')
            for kind in sorted(got & {'f', 'd'} - want) if want & {'f', 'd'} else []:
                bad.append(f'{ctx} {key}: the readers read it as {kind} too, and the table doesn\'t say so')
    own = re.search(r'g_soils = \{([^}]*)\}', (SRC / 'gamez/zmodel/gmod_matl.cpp').read_text())
    if re.findall(r'"([^"]+)"', own.group(1)) != fields['soils'][:6]:
        bad.append(f'the table\'s first six ground types are not the game\'s own ({own.group(1)})')
    return bad


def tagged(path, marker):
    return [i for i, line in enumerate(path.read_text().splitlines()) if marker in line]


def broken_copy(path, index, folder):
    """The file with the report on line `index` switched off: the call stays, its problem goes nowhere."""
    lines = path.read_text().splitlines(keepends=True)
    off = '(lambda *a, **k: None)(' if path.suffix == '.py' else '(function () {})('
    assert 'problem(out, ' in lines[index], lines[index]
    lines[index] = lines[index].replace('problem(out, ', off + 'out, ', 1)
    folder = Path(tempfile.mkdtemp(dir=folder))  # its own folder: same size, same second, so a shared one reuses .pyc
    copy = folder / path.name
    copy.write_text(''.join(lines))
    shutil.copy(HERE / 'patch_weapons.py', folder / 'patch_weapons.py')
    if path.suffix == '.py':
        (folder / 'web').mkdir()
        shutil.copy(JS, folder / 'web' / JS.name)  # the field table check_weapons.py reads
    return copy


def main(argv):
    all_cases = cases()
    py, js = run_py(PY, all_cases), run_js(JS, all_cases)
    failures = (judge(all_cases, py, js) + against_proxy_check(all_cases) + against_check_json(all_cases) +
                against_parse_rows(all_cases) + against_sources())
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
                copy = broken_copy(path, index, tmp)
                if path == PY:
                    caught = judge(all_cases, run_py(copy, all_cases), js)
                else:
                    caught = judge(all_cases, py, run_js(copy, all_cases))
                what = f'{path.name} line {index + 1} ({rule})'
                print(f'break {what}: {"caught, " + str(len(caught)) + " failing" if caught else "MISSED"}')
                if not caught:
                    missed.append(what)
    print(f'breaks: {"all caught" if not missed else "missed " + ", ".join(missed)}')
    return 1 if missed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
