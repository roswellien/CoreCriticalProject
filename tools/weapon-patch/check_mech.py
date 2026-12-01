#!/usr/bin/env python3
"""Checks a mech's definition, dfn_<mech>.zrd.json (mech3ax's unzbd output of reader.zbd), as the game reads it, and
says what is wrong, where, and what it means in the game.

    check_mech.py dfn_madcat.zrd.json [more dfn files] [--rows weapon-rows.txt] [--json]

web/mech-check.js is the same check for the browser; test_mech_check.py holds the two to the same output, and each
rule's report line carries a `rule:` tag both sides share. The readers it follows are mech3/mech_reader.cpp (read_dfn,
0x46ba40), player_view.cpp (the cameras) and mech_data.cpp (the canned effects and gaits); docs/mechdef-*.md.
Standard library only.
"""
import argparse
import json
import math
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from check_weapons import JsonError, check_rows, describe, game_find, is_decimal, parse_json, plural  # noqa: E402


def load_fields():
    """The field table shared with the page: the JSON between /*FIELDS*/ and /*END*/ in web/mech-check.js."""
    js = (HERE / 'web' / 'mech-check.js').read_text()
    return json.loads(js[js.index('/*FIELDS*/') + len('/*FIELDS*/'):js.index('/*END*/')])


FIELDS = load_fields()
TABLES = FIELDS['contexts']
CLAN, SPHERE, ANY_TECH = 1, 2, 3  # mech_names.h
MAX_WEAPONS = 16  # read_weapons
TEXT_NUMBER = re.compile(r'\s*[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?')  # what strtof takes
RECORD_NAMES = {'view': 'views', 'canned': 'canned', 'gait': 'gaits'}  # records the game looks up by name
NAME_WHAT = {'part': 'a part name', 'node': 'a node name', 'anim': 'an animation name', 'word': 'a word',
             'wep': 'a weapon name', 'fp': 'a firepoint name', 'eqp': 'an equipment name'}


def problem(out, code, file, line, where, text, severity='error'):
    out.append({'code': code, 'severity': severity, 'file': file, 'line': line, 'where': where, 'text': text})


def pairs_of(block, start=0):
    """Each string followed by a list, as the game's find sees a field; loose items in between are skipped."""
    v, i, out = block.value, start, []
    while i < len(v) - 1:
        if v[i].kind == 'str' and v[i + 1].kind == 'list':
            out.append((v[i], v[i + 1]))
            i += 2
        else:
            i += 1
    return out


def ftol(x):
    """The CRT's float to int: toward zero, and 0x80000000 for what doesn't fit."""
    return int(x) if math.isfinite(x) and -2147483648.0 < x < 2147483648.0 else -2147483648


def int_value(node):
    return int(node.value) if node is not None and node.kind == 'num' and not is_decimal(node) else None


def form_problem(kind, node):
    """What goes wrong when `node` sits where the reader takes `kind`, or None."""
    if kind == 'd':
        if node.kind != 'num':
            return f'{describe(node)} is where a number goes, so the game reads nonsense here.'
        if not is_decimal(node) and int(node.value) != 0:
            gets = 'almost 0' if int(node.value) > 0 else 'not a number at all'
            return (f'{node.value} is a whole number where the game reads a decimal, so it reads it as {gets}. '
                    f'Write {node.value}.0.')
    elif kind == 'w':
        if node.kind != 'num':
            return f'{describe(node)} is where a whole number goes, so the game reads nonsense here.'
        if is_decimal(node) and float(node.value) != 0:
            return f'{node.value} is a decimal where the game reads a whole number, so it reads a huge wrong number.'
    elif kind == 'i':
        if is_decimal(node):
            return f'{node.value} is a decimal where the game takes a whole number, so it ignores it.'
        if node.kind != 'num':
            return f'{describe(node)} is where a whole number goes, so the game ignores it.'
    elif kind in ('f', 'c'):
        if node.kind != 'num':
            return f'{describe(node)} is where a number goes, so the game ignores it.'
    elif kind == 'b':
        if node.kind == 'str' and node.value.lower() in ('true', 'on', 'false', 'off'):
            return None
        if is_decimal(node):
            return f'{node.value} is a decimal where a switch goes (0 or 1), so the game ignores it.'
        if node.kind != 'num':
            return f'{describe(node)} is where a switch goes (0 or 1, true or false), so the game ignores it.'
    elif node.kind != 'str':
        return f'{describe(node)} is where {NAME_WHAT[kind]} goes, so the game ignores it.'
    return None


class Check:
    """One file's report: what it says and where, and the value rules both files share."""

    def __init__(self, file, name, out):
        self.file, self.name, self.out = file, name, out

    def say(self, code, line, where, text, severity='error'):
        problem(self.out, code, self.file, line, where, text, severity)

    def values(self, where, key, spec, values):
        """One field's values against its spec; the values the game reads, or None."""
        items = values.value
        kinds = spec['v']
        need = spec.get('min', len(kinds))
        lead = f'{where}: {key}'
        if len(items) < need:
            self.say('F2', values.line, where,  # rule:F2
                     f'{lead} needs {need} {plural(need, "value", "values")} and has {len(items)}, so the game '
                     + ('reads past the end of the list: nonsense.' if kinds[0] == 'w' else 'ignores it.'))
            return None
        for kind, node in zip(kinds, items):
            text = form_problem(kind, node)
            number = TEXT_NUMBER.match(node.value) if node.kind == 'str' else None
            if text and spec.get('text_read') and number:
                self.say('M14', node.line, where,  # rule:M14
                         f'{lead}: "{node.value}" is text where a number goes, so the original game ignores it; this '
                         f'rebuild reads the {number.group(0).strip()} at its start. Write it as a number.',
                         severity='note')
            elif text:
                self.say('F1', node.line, where, f'{lead}: {text}')  # rule:F1
            elif kind == 'part' and node.value not in FIELDS['parts']:
                self.say('M7', node.line, where,  # rule:M7
                         f'{lead}: "{node.value}" isn\'t a part the game knows ({", ".join(FIELDS["parts"])}), so '
                         'it counts as on no part. Names must match exactly, capitals too.', severity='warning')
            elif kind == 'word' and node.value.lower() != 'endosteel':
                self.say('M9', node.line, where,  # rule:M9
                         f'{lead}: only "endosteel" (any capitals) means an endo steel structure, so the game '
                         f'reads "{node.value}" as a standard one.', severity='warning')
        return items


class Mech(Check):
    """One mech definition's check: its name, tech, firepoints and the known weapon names."""

    def __init__(self, file, name, out, weapons):
        super().__init__(file, name, out)
        self.weapons = weapons
        tech = FIELDS['mechs'].get(name)
        self.tech = CLAN if tech == 'clan' else SPHERE if tech == 'sphere' else None
        self.firepoints = set()
        self.fp_lines = {}  # each firepoint name's first line, for the model check

    def block(self, ctx, where, block, lead=()):
        """Every field of one block: whether the game reads it, which copy it finds, its values and names."""
        table = TABLES[ctx]
        for kind, node in zip(lead, block.value):
            text = form_problem(kind, node)
            if text:
                self.say('F1', node.line, where, f'{where}: {text}')  # rule:F1
        pairs = pairs_of(block, len(lead))
        seen = {}
        for key, values in pairs:
            name = key.value
            spec = table.get(name)
            if spec is None:
                self.say('F3', key.line, where,  # rule:F3
                         f'{where}: the game never reads a field called {name} here, so it does nothing. Check the '
                         'spelling (capitals count) and that it sits in the right block.', severity='note')
                continue
            if name in seen and 'unread' not in spec:
                self.say('F7', key.line, where,  # rule:F7
                         f'{where} has {name} twice (lines {seen[name]} and {key.line}). The game reads the first.',
                         severity='warning')
                continue
            seen[name] = key.line
            if 'unread' in spec:
                if not spec['unread'].startswith('stock'):
                    self.say('F3', key.line, where,  # rule:F3
                             f'{where}: the game never reads {name} ({spec["unread"]}).', severity='note')
                continue
            found = game_find(block, name)
            if found[0] is not key:
                self.say('F4', key.line, where,  # rule:F4
                         f'{where}: the game doesn\'t read this {name}. It looks through the file in order and '
                         f'finds the "{name}" at line {found[0].line} first, inside an earlier block. Move this '
                         f'{name} above that block.')
                continue
            if 'beside' in spec:
                continue  # read_weapons' own
            if 'block' in spec:
                if spec['block'] == 'ammo':
                    continue  # read_weapons' own
                self.block(spec['block'], f'{where}: {name}', values)
            elif 'records' in spec:
                self.records(spec['records'], f'{where}: {name}', values)
            elif 'entries' in spec:
                continue  # the loadout's own
            elif name == 'version':
                continue  # the head's own
            else:
                self.values(where, name, spec, values)
        here = {k.value for k, _ in pairs}
        for name, spec in table.items():
            if name in here or name.startswith('_') or 'unread' in spec or 'beside' in spec:
                continue
            found = game_find(block, name)
            if not found:
                continue
            outer = next((k for k, v in pairs if (game_find(v, name) or (None,))[0] is found[0]), None)
            if outer is None:
                self.say('F6', found[0].line, where,  # rule:F6
                         f'{where}: "{name}" (line {found[0].line}) sits loose, not as a field, and the game reads '
                         f'the item after it as {name}.', severity='warning')
            else:
                self.say('F5', found[0].line, where,  # rule:F5
                         f'{where} has no {name} of its own, so the game takes the {name} inside {outer.value} (line '
                         f'{found[0].line}) as its own. Give it its own {name}, above {outer.value}.',
                         severity='warning')

    def records(self, ctx, where, block):
        """A block of NAME ( ... ) records."""
        items = block.value
        if any(items[i].kind != 'str' or items[i + 1].kind != 'list' for i in range(0, len(items) - 1, 2)) or \
                len(items) % 2:
            self.say('F8', block.line, where,  # rule:F8
                     f'{where} is read as pairs: a name, then its ( ) block. This one isn\'t, so the game reads '
                     'nonsense from it.')
            if ctx == 'firepoint':  # the names it does read, so the weapons aren't reported too
                for x in items[::2]:
                    if x.kind == 'str':
                        self.firepoints.add(x.value)
                        self.fp_lines.setdefault(x.value, x.line)
            return
        if ctx not in TABLES:
            return  # skins: not checked yet
        known = FIELDS['names'].get(RECORD_NAMES.get(ctx))
        for key, body in zip(items[::2], items[1::2]):
            if known is not None:
                if key.value not in known:
                    self.say('F3', key.line, where,  # rule:F3
                             f'{where}: the game never looks up a block called {key.value} here, so it does '
                             f'nothing. The names it reads are {", ".join(known)}.', severity='note')
                    continue
                found = game_find(block, key.value)
                if found[0] is not key:
                    self.say('F4', key.line, where,  # rule:F4
                             f'{where}: the game doesn\'t read this {key.value}. It finds the "{key.value}" at line '
                             f'{found[0].line} first.')
                    continue
            if ctx == 'firepoint':
                self.firepoints.add(key.value)
                self.fp_lines.setdefault(key.value, key.line)
            if ctx == 'config':
                self.loadout(f'{self.name}: {key.value}', body)
            else:
                self.block(ctx, f'{where} {key.value}', body, TABLES[ctx].get('_lead', ()))

    def loadout(self, where, body):
        """One loadout: its fields, equipment, armor and weapons (read_configurations)."""
        self.block('config', where, body)
        found = game_find(body, 'equipment')
        if found and found[1] is not None and found[1].kind == 'list' and found[0] in body.value:
            self.equipment(where, found[1])
        found = game_find(body, 'armor')
        if not found or found[1] is None or found[1].kind != 'list':
            self.say('M3', body.line, where,  # rule:M3
                     f'{where} has no armor block, so the game gives it no armor at all.', severity='warning')
        elif found[0] in body.value:
            self.armor(where, found[1])
        found = game_find(body, 'weapons')
        if found and found[1] is not None and found[1].kind == 'list' and found[0] in body.value:
            self.weapon_list(where, found[1])

    def equipment(self, where, eq):
        tech_line = None
        for e in eq.value:
            if e.kind == 'str':
                name, part, tech = e, None, None
            elif e.kind == 'list' and len(e.value) >= 2 and all(x.kind == 'str' for x in e.value[:2]):
                name, part = e.value[0], e.value[1]
                tech = e.value[2] if len(e.value) > 2 else None
            else:
                self.say('M10', e.line, where,  # rule:M10
                         f'{where}: each equipment entry is a name, or a list of a name and a part such as '
                         '["sink", "torso"]. The game reads this one as a name anyway, which can crash it.')
                continue
            if name.value not in FIELDS['equipment']:
                self.say('M8', name.line, where,  # rule:M8
                         f'{where}: "{name.value}" isn\'t equipment the game knows ({", ".join(FIELDS["equipment"])}), '
                         'so it leaves it out. Names must match exactly, capitals too.', severity='warning')
            if part is not None and (part.value not in FIELDS['parts']):
                self.say('M7', part.line, where,  # rule:M7
                         f'{where}: "{part.value}" isn\'t a part the game knows ({", ".join(FIELDS["parts"])}), so '
                         f'the {name.value} is on no part. Names must match exactly, capitals too.',
                         severity='warning')
            if tech is not None:
                if tech.kind != 'str' or tech.value not in ('clan', 'sphere'):
                    self.say('M13', tech.line, where,  # rule:M13
                             f'{where}: the tech of an equipment entry is "clan" or "sphere"; the game reads '
                             f'{describe(tech)} as either.', severity='note')
                tech_line = tech.line
            elif tech_line is not None:
                self.say('M13', e.line, where,  # rule:M13
                         f'{where}: this entry has no tech of its own, so the game gives it the tech written at '
                         f'line {tech_line}, not the mech\'s.', severity='note')

    def armor(self, where, a):
        """read_armor: the points written against what the tonnage gives (0x424760)."""
        def get(key):
            found = game_find(a, key)
            return found[1].value if found and found[1] is not None and found[1].kind == 'list' else []

        def num(key, whole):
            v = get(key)
            if not v or v[0].kind != 'num' or (whole and is_decimal(v[0])):
                return 0
            return float(v[0].value) if is_decimal(v[0]) else int(v[0].value)

        def pair(key):  # get_ivec2: a decimal goes through ftol
            v = get(key)
            if len(v) < 2:
                return [0, 0]
            return [ftol(float(x.value)) if x.kind == 'num' else 0 for x in v[:2]]

        ff_v = get('ferro-fibrous')
        ff = bool(ff_v) and ((ff_v[0].kind == 'num' and not is_decimal(ff_v[0]) and int(ff_v[0].value) != 0) or
                             (ff_v[0].kind == 'str' and ff_v[0].value.lower() in ('true', 'on')))
        mass = float(num('mass', False))
        legs, arms, head = num('legs', True), num('arms', True), num('head', True)
        torso, lr = pair('torso'), pair('torsolr')
        assigned = 2 * legs + 2 * arms + head + torso[0] + torso[1] + 2 * lr[0] + 2 * lr[1]
        halves = max(ftol(math.floor(2.0 * mass + 0.5)), 0)  # add_equipment's count, half tons
        tons = halves * 0.5
        k = 16.000099182128906

        def points(tech):
            return math.floor((k * (1.2000000476837158 if tech == CLAN else 1.12) if ff else k) * tons)

        techs = [self.tech] if self.tech is not None else [CLAN, SPHERE]
        computed = [points(t) for t in techs]
        if mass > 0 and assigned in computed:
            return
        kind = 'ferro-fibrous' if ff else 'standard'
        makes = ' or '.join(str(c) for c in sorted(set(computed)))
        shown = str(halves // 2) + ('.5' if halves % 2 else '')
        self.say('M3', a.line, where,  # rule:M3
                 f'{where}: the armor adds up to {assigned} points, and {shown} {"ton" if halves == 2 else "tons"} '
                 f'of {kind} armor makes {makes}. The game only logs an armor allocation error and uses the points '
                 'as written.', severity='note')

    def weapon_list(self, where, w):
        entries = w.value
        if len(entries) > MAX_WEAPONS:
            self.say('M4', w.line, where,  # rule:M4
                     f'{where} has {len(entries)} weapons and the game takes the first {MAX_WEAPONS}.',
                     severity='warning')
        for e in entries[:MAX_WEAPONS]:
            if e.kind != 'list' or len(e.value) < 2 or any(x.kind != 'str' for x in e.value[:2]):
                self.say('M10', e.line, where,  # rule:M10
                         f'{where}: each weapon is a list that starts with its name and its firepoint, such as '
                         '["AC20", "firepoint03", "group", [1]]. The game reads this one anyway, which can crash it.')
                continue
            name, fp = e.value[0], e.value[1]
            if name.value.lower() not in self.weapons:
                self.say('M5', name.line, where,  # rule:M5
                         f'{where}: "{name.value}" isn\'t a weapon the game knows, so it leaves it out. Weapon names '
                         'are the game\'s and your weapon-rows.txt\'s (capitals don\'t count).')
                continue
            if fp.value not in self.firepoints:
                self.say('M6', fp.line, where,  # rule:M6
                         f'{where}: {name.value}\'s firepoint {fp.value} isn\'t in the firepoints block, so the game '
                         'makes one with no part.', severity='warning')
            self.block('weapon', f'{where}: {name.value}', e, TABLES['weapon']['_lead'])
            group = game_find(e, 'group')
            g = int_value(group[1].value[0]) if group and group[1] is not None and group[1].kind == 'list' and \
                group[1].value else None
            if g is not None and not 1 <= g <= 5:
                self.say('M12', group[1].line, where,  # rule:M12
                         f'{where}: {name.value} is in group {g}, and the groups are 1 to 5, so the game puts it in '
                         f'{1 if g < 1 else 5}.', severity='warning')
            ammo = game_find(e, 'ammo')
            if not ammo or ammo[1] is None or ammo[1].kind != 'list':
                continue
            if not ammo[1].value:
                self.say('F2', ammo[1].line, where,  # rule:F2
                         f'{where}: {name.value}\'s ammo needs its number of rounds first, and is empty, so the game '
                         'reads past the end of the list: nonsense.')
                continue
            self.block('ammo', f'{where}: {name.value} ammo', ammo[1], TABLES['ammo']['_lead'])
            inside, beside = game_find(ammo[1], 'extra'), game_find(e, 'extra')
            if not inside and beside:
                self.say('M11', beside[0].line, where,  # rule:M11
                         f'{where}: {name.value}\'s extra is beside its ammo, not inside it, so the original game '
                         'loads none of it; this rebuild does. Move it inside ammo ( ).', severity='note')

    def check(self, root):
        if root.kind != 'list' or not root.value or root.value[0].kind != 'list':
            self.say('M0', root.line, self.name,  # rule:M0
                     'A mech definition is one list holding the mech\'s fields. This file isn\'t, so the game reads '
                     'nothing from it.')
            return
        top = root.value[0]
        version = game_find(root, 'version')
        v = int_value(version[1].value[0]) if version and version[1] is not None and version[1].kind == 'list' and \
            version[1].value else None
        if v != TABLES['top']['version']['is']:
            self.say('M1', version[0].line if version else top.line, self.name,  # rule:M1
                     f'version must be {TABLES["top"]["version"]["is"]}, and '
                     + (f'this file\'s is {describe(version[1].value[0])}' if v is None and version and
                        version[1] is not None and version[1].kind == 'list' and version[1].value else
                        f'this file\'s is {v}' if v is not None else 'this file has none')
                     + ': the game refuses the mech (the original crashes when it frees it, on quitting at the '
                     'latest).')
            return
        self.block('top', self.name, top)
        configs = game_find(root, 'configurations')
        if not configs or configs[1] is None or configs[1].kind != 'list':
            self.say('M2', top.line, self.name,  # rule:M2
                     'The file has no configurations block, so the mech has no loadouts (the original crashes '
                     'when it frees the mech, on quitting at the latest).')

SOUND_FLAGS = ('3D', 'LOOPED', 'FREQUENCY', 'HARDWARE', 'PURGEABLE', 'VOICE')  # read_syntax2's has()
SOUND_FORMATS = ('HIGH', 'MEDIUM', 'MED', 'LOW')  # MED: the original's spelling (read_format)
GROUP_VALUES = ('DELAY_REPEAT', 'DELAY_TERMINATION', 'DYNAMIC_WEIGHTS', 'REPEAT')  # read_group, a number after each
ENTRY_VALUES = ('DELAY_PLAY', 'PLAY_COUNT', 'WEIGHT')  # read_entry


class Sounds(Check):
    """sounds.zrd as read_syntax2 (0x570af0), read_groups (0x573420) and the sounds' EXTRA reader read it."""

    def __init__(self, file, out):
        super().__init__(file, 'sounds', out)
        self.names = set()
        self.summary = {'sets': 0, 'sounds': 0, 'groups': 0}

    def check(self, root):
        if root.kind != 'list' or not root.value or root.value[0].kind != 'list':
            self.say('A0', root.line, None,  # rule:A0
                     'sounds.zrd is one list holding its fields. This file isn\'t, so the game reads nothing from it.')
            return
        top = root.value[0]
        syntax = game_find(root, 'SYNTAX')
        v = int_value(syntax[1].value[0]) if syntax and syntax[1] is not None and syntax[1].kind == 'list' and \
            syntax[1].value else None
        if v != 2:
            self.say('A1', syntax[0].line if syntax else top.line, None,  # rule:A1
                     ('SYNTAX isn\'t 2' if syntax else 'There is no SYNTAX') + ', so the game reads the file the '
                     'older way (sounds.md): no keywords, sub-sets or groups\' load callback, and every sound as name, '
                     'file, volume and TRUE words. Write SYNTAX (2).', severity='warning')
            return
        for key in ('HIGH_DEFAULT', 'MEDIUM_DEFAULT', 'LOW_DEFAULT'):
            found = game_find(root, key)
            if found and found[1] is not None and found[1].kind == 'list':
                self.values(key, 'rate, bits and channels', {'v': ['w', 'w', 'w']}, found[1])
        found = game_find(root, 'SPEED_OF_SOUND')
        if found and found[1] is not None and found[1].kind == 'list':
            self.values('SPEED_OF_SOUND', 'its value', {'v': ['f']}, found[1])
        playback = game_find(root, 'PLAYBACK_FORMAT')
        if playback and playback[1] is not None and playback[1].kind == 'list':
            for key in ('HIGH', 'MEDIUM', 'LOW'):
                found = game_find(playback[1], key)
                if found and found[1] is not None and found[1].kind == 'list':
                    self.values(f'PLAYBACK_FORMAT {key}', 'rate, bits and channels', {'v': ['w', 'w', 'w']},
                                found[1])
        sets = game_find(root, 'SETS')
        if not sets or sets[1] is None or sets[1].kind != 'list':
            self.say('A2', top.line, None,  # rule:A2
                     'There is no SETS block, so the game has no sounds at all.', severity='warning')
        else:
            self.sets(sets[1])
        groups = game_find(root, 'SOUND_GROUPS')
        if groups and groups[1] is not None and groups[1].kind == 'list':
            self.groups(groups[1])

    def sets(self, block):
        items = block.value
        if len(items) % 2 or any(items[i].kind != 'str' or items[i + 1].kind != 'list'
                                 for i in range(0, len(items) - 1, 2)):
            self.say('A2', block.line, None,  # rule:A2
                     'SETS is read as pairs: a set\'s name, then its ( ) list of sounds. This one isn\'t, so the game '
                     'reads nonsense from it.')
            return
        defined = set()
        for name, body in zip(items[::2], items[1::2]):
            where = f'set {name.value}'
            self.summary['sets'] += 1
            sub = game_find(body, 'SUB_SET')
            if sub and sub[0] in body.value:
                if sub[1] is None or sub[1].kind != 'list' or any(x.kind != 'str' for x in sub[1].value):
                    self.say('A5', sub[0].line, where,  # rule:A5
                             f'{where}: SUB_SET takes a list of set names, such as SUB_SET ( dom alan ). The game '
                             'reads nonsense from this one.')
                else:
                    for x in sub[1].value:
                        if x.value not in defined:
                            self.say('A5', x.line, where,  # rule:A5
                                     f'{where}: its SUB_SET names {x.value}, which isn\'t a set above this one, so '
                                     'the game loads nothing for it. The game only finds sets written earlier.',
                                     severity='warning')
            seen = {}
            i = 0
            while i < len(body.value):
                e = body.value[i]
                if e.kind != 'list':
                    if not (sub and e is sub[0]):
                        self.say('A4', e.line, where,  # rule:A4
                                 f'{where}: {describe(e)} sits among the sounds, and the game skips it and the item '
                                 'after it. A set holds sounds, each a ( name file ... ) list, and one SUB_SET.',
                                 severity='warning')
                    i += 2
                    continue
                i += 1
                name_node = self.sound(where, e)
                if name_node is None:
                    continue
                if name_node.value in seen:
                    self.say('A8', name_node.line, where,  # rule:A8
                             f'{where} has a sound called {name_node.value} twice (lines {seen[name_node.value]} and '
                             f'{name_node.line}). The game plays the first.', severity='warning')
                else:
                    seen[name_node.value] = name_node.line
            defined.add(name.value)

    def sound(self, where, e):
        """One ( name file ... ) entry; its name node, or None."""
        items = e.value
        if len(items) < 2 or items[0].kind != 'str' or items[1].kind != 'str':
            self.say('A3', e.line, where,  # rule:A3
                     f'{where}: each sound is a list that starts with its name and its file, such as '
                     '["menu_select", "sfx_button6.wav"]. The game reads this one anyway, which can crash it.')
            return None
        self.summary['sounds'] += 1
        self.names.add(items[0].value)
        here = f'{where}: {items[0].value}'
        k = 2
        while k < len(items):
            x = items[k]
            v = items[k + 1] if k + 1 < len(items) else None
            if x.kind != 'str':
                self.say('A7', x.line, here,  # rule:A7
                         f'{here}: {describe(x)} isn\'t after a keyword that takes it, so the game never reads it.',
                         severity='note')
                k += 1
            elif x.value in SOUND_FLAGS:
                if v is not None and v.kind == 'list' and v.value:
                    self.say('A7', v.line, here,  # rule:A7
                             f'{here}: {x.value} is a word by itself, so the game never reads the list after it.'
                             + (' RANGE ( near far ) sets how far a 3D sound is heard.' if x.value == '3D' else ''),
                             severity='note')
                    k += 2
                else:
                    k += 1
            elif x.value in ('VOLUME', 'A3DDIST'):
                if v is None or (v.kind == 'list' and not v.value) or (v.kind == 'list' and v.value[0].kind != 'num') \
                        or v.kind == 'str':
                    self.say('F1', x.line, here,  # rule:F1
                             f'{here}: {x.value} needs a number after it, so the game ignores it.')
                else:
                    n = float((v.value[0] if v.kind == 'list' else v).value)
                    if x.value == 'VOLUME' and not 0 <= n <= 1:
                        self.say('A6', x.line, here,  # rule:A6
                                 f'{here}: VOLUME goes from 0 to 1, so the game plays it at {0 if n < 0 else 1}.',
                                 severity='note')
                k += 2
            elif x.value in ('QUEUE', 'RANGE', 'MINDELAY', 'SUBTITLE'):
                need = {'QUEUE': 0, 'RANGE': 2, 'MINDELAY': 1, 'SUBTITLE': 1}[x.value]
                if v is None or v.kind != 'list':
                    self.say('A6', x.line, here,  # rule:A6
                             f'{here}: {x.value} takes a list after it, such as {x.value} '
                             + {'QUEUE': '( ) or QUEUE ( 2.0 )', 'RANGE': '( 50.0 400.0 )',
                                'MINDELAY': '( 30.0 )', 'SUBTITLE': '( MSG_NAME )'}[x.value]
                             + ', so the game reads nonsense here.')
                elif x.value == 'SUBTITLE':
                    self.subtitle(here, v)
                else:
                    self.values(here, x.value, {'v': {'QUEUE': ['d'], 'RANGE': ['d', 'd'], 'MINDELAY': ['d']}[x.value],
                                                'min': need}, v)
                k += 2
            elif x.value in SOUND_FORMATS:
                if v is not None and v.kind == 'list':
                    self.values(here, x.value, {'v': ['w', 'w', 'w']}, v)
                elif v is None or v.kind != 'str':
                    self.say('F1', x.line, here,  # rule:F1
                             f'{here}: {x.value} takes a file name or a list of rate, bits and channels, so the game '
                             'ignores this one.')
                k += 2
            else:
                self.say('A7', x.line, here,  # rule:A7
                         f'{here}: the game doesn\'t know the word {x.value}, so it does nothing. The words a sound '
                         f'takes are {", ".join(SOUND_FLAGS)}, QUEUE, VOLUME, A3DDIST, RANGE, HIGH, MEDIUM, LOW, '
                         'MINDELAY and SUBTITLE.', severity='note')
                k += 2 if v is not None and v.kind == 'list' else 1
        return items[0]

    def subtitle(self, here, v):
        if not v.value or v.value[0].kind != 'str':
            self.say('F1', v.line, here,  # rule:F1
                     f'{here}: SUBTITLE takes a message name, such as SUBTITLE ( MSG_NAME ), so the game reads '
                     'nonsense here.')

    def groups(self, block):
        named = {}
        self.missing = {}
        # an entry may name a group too: find() (0x56f6f0) tries the sets, then every group, when it first plays
        self.group_names = {x.value for g in block.value if g.kind == 'list' for x in g.value
                            if x.kind == 'str' and x.value not in GROUP_VALUES + ('EXTRA', 'PLAY_COUNT', 'PLAY_SOLO')}
        for g in block.value:
            if g.kind != 'list':
                self.say('A9', g.line, None,  # rule:A9
                         f'SOUND_GROUPS: {describe(g)} isn\'t a group (a list), so the game skips it.',
                         severity='warning')
                continue
            self.summary['groups'] += 1
            name = None
            items = g.value
            i = 0
            while i < len(items):
                x = items[i]
                if x.kind == 'list':
                    self.entry(name, x)
                elif x.kind == 'str' and x.value in GROUP_VALUES:
                    v = items[i + 1] if i + 1 < len(items) else None
                    if v is None or v.kind != 'num':
                        self.say('A9', x.line, name,  # rule:A9
                                 f'group {name}: {x.value} needs a number after it, so the game logs an error and '
                                 'keeps its default.')
                    i += 1
                elif x.kind == 'str' and x.value == 'EXTRA':
                    i += 1
                elif x.kind == 'str' and x.value == 'PLAY_COUNT':
                    self.say('A10', x.line, name,  # rule:A10
                             f'group {name}: PLAY_COUNT belongs inside each entry. The original game takes it as the '
                             'group\'s name, so nothing finds this group; this rebuild gives every entry the count.',
                             severity='note')
                    i += 1
                elif x.kind == 'str' and x.value != 'PLAY_SOLO':
                    if name is not None:
                        self.say('A10', x.line, x.value,  # rule:A10
                                 f'group {name}: "{x.value}" isn\'t a group keyword, so the game takes it as the '
                                 f'group\'s name instead: the group is called {x.value}.', severity='warning')
                    name = x.value
                i += 1
            if name is None:
                self.say('A10', g.line, None,  # rule:A10
                         'SOUND_GROUPS: this group has no name, so nothing can play it.', severity='warning')
            elif name in named:
                self.say('A12', g.line, name,  # rule:A12
                         f'group {name} is in SOUND_GROUPS twice (lines {named[name]} and {g.line}). The game finds '
                         'this later one.', severity='warning')
            else:
                named[name] = g.line
        for sound, (line, group, count) in self.missing.items():
            self.say('A11', line, sound if group is None else f'{group}: {sound}',  # rule:A11
                     f'group {group}: {sound} is neither a sound in SETS nor a group, so this entry plays nothing'
                     + (f' (and in {count - 1} more {plural(count - 1, "place", "places")}).' if count > 1 else '.'),
                     severity='note')

    def entry(self, group, e):
        items = e.value
        i = 0
        while i < len(items):
            x = items[i]
            if x.kind == 'list':
                self.entry(group, x)
            elif x.kind == 'str' and x.value in ENTRY_VALUES:
                v = items[i + 1] if i + 1 < len(items) else None
                if v is None or v.kind != 'num':
                    self.say('A9', x.line, group,  # rule:A9
                             f'group {group}: {x.value} needs a number after it, so the game logs an error and keeps '
                             'its default.')
                i += 1
            elif x.kind == 'str' and x.value != 'PLAY_SOLO' and x.value != 'NULL' and x.value not in self.names \
                    and x.value not in self.group_names:
                line, first, count = self.missing.get(x.value, (x.line, group, 0))
                self.missing[x.value] = (line, first, count + 1)
            i += 1


# part_name (0x484cc0) by id - 1, and the order mech_parts (0x415e40) makes them in: each marks its node's whole
# subtree as its own, so a later (inner) part takes over from an earlier one.
PART_NAMES = ('torso', 'larm', 'rarm', 'lthigh', 'rthigh', 'head', 'ltorso', 'rtorso', 'lhand', 'rhand', 'lcalf',
              'rcalf', 'lfoot', 'rfoot', 'hip')
BUILD_ORDER = ('hip', 'torso', 'head', 'larm', 'lhand', 'rarm', 'rhand', 'lthigh', 'lcalf', 'lfoot', 'rthigh', 'rcalf',
               'rfoot')
OPTIONAL_PARTS = ('lhand', 'rhand')  # four stock mechs have no hands


class Tree:
    """A mechlib model as unzbd writes it ({"nodes": [...]}), or None when it isn't one."""

    def __init__(self, data):
        self.ok = False
        if not isinstance(data, dict) or not isinstance(data.get('nodes'), list) or not data['nodes']:
            return
        nodes = data['nodes']
        for n in nodes:
            if not isinstance(n, dict) or not isinstance(n.get('name'), str) or \
                    not isinstance(n.get('child_indices'), list) or \
                    any(not isinstance(c, int) or isinstance(c, bool) or not 0 <= c < len(nodes)
                        for c in n['child_indices']):
                return
        self.nodes = nodes
        self.ok = True

    def child(self, i, k=0):
        c = self.nodes[i]['child_indices']
        return c[k] if len(c) > k else None

    def name(self, i):
        return self.nodes[i]['name']

    def object3d(self, i):
        d = self.nodes[i].get('data')
        return isinstance(d, dict) and 'Object3d' in d

    def walk(self, start):
        """start and everything under it, depth first (as zClass's find walks), each node once."""
        seen, order, stack = set(), [], [start]
        while stack:
            i = stack.pop()
            if i in seen:
                continue
            seen.add(i)
            order.append(i)
            stack.extend(reversed(self.nodes[i]['child_indices']))
        return order

    def find(self, start, name):
        if start is None:
            return None
        return next((i for i in self.walk(start) if self.nodes[i]['name'] == name), None)

    def owners(self, start):
        """Each node's part, as the parts' set-up marks them (0x460050)."""
        out = {}
        for part in BUILD_ORDER:
            i = self.find(start, part)
            if i is not None and self.object3d(i):
                for j in self.walk(i):
                    out[j] = part
        return out


class Model(Check):
    """mech_<name>.flt (and mech_<name>_1.flt, the low-detail one) as the mech's build reads it (0x415b00, 0x415e40,
    the feet 0x462590, the firepoints 0x46cb80), against the mech's definition when it's given."""

    def check(self, main, main_file, low, low_file, mech):
        top = main.child(0) if main else None
        if main and top is None:
            self.file = main_file
            self.say('L0', None, self.name,  # rule:L0
                     f'{self.name}: the model has nothing under its top node, so the game can\'t build the mech '
                     '("Failed to copy Mech Database Tree").')
            return
        low_top = low.child(low.child(0)) if low and low.child(0) is not None else None
        if main:
            self.file = main_file
            for part in BUILD_ORDER:
                i = main.find(top, part)
                if i is None or not main.object3d(i):
                    what = 'no node called' if i is None else 'a node that isn\'t an object3d for'
                    if part in ('lfoot', 'rfoot'):
                        self.say('L1', None, self.name,  # rule:L1
                                 f'{self.name}: the model has {what} {part}, and the original game crashes building '
                                 'a mech without its feet.')
                    elif part not in OPTIONAL_PARTS:
                        self.say('L2', None, self.name,  # rule:L2
                                 f'{self.name}: the model has {what} {part}, so that part has nothing to move or '
                                 'show. Every stock mech has one.', severity='warning')
                elif low and low_top is not None and low.find(low_top, part) is None:
                    self.file = low_file
                    self.say('L5', None, self.name,  # rule:L5
                             f'{self.name}: the low-detail model has no {part}, so at a distance that part doesn\'t '
                             'move with the mech, and stays on when it\'s shot off.', severity='warning')
                    self.file = main_file
            self.feet(main, top)
            if main.find(top, 'butt') is None:
                self.say('L7', None, self.name,  # rule:L7
                         f'{self.name}: the model has no node called butt, so the jump jets show no flame.',
                         severity='note')
            if mech is not None:
                owners = main.owners(top)
                self.file = mech.file
                for fp in sorted(mech.fp_lines, key=lambda k: mech.fp_lines[k]):
                    i = main.find(top, fp)
                    if i is None:
                        self.say('L3', mech.fp_lines[fp], fp,  # rule:L3
                                 f'{fp} isn\'t in {main_file}\'s tree. The original game crashes when it builds this '
                                 'mech; this rebuild leaves the firepoint on no part.')
                    elif i not in owners:
                        self.say('L4', mech.fp_lines[fp], fp,  # rule:L4
                                 f'{fp} is in {main_file}, but not under any of the mech\'s parts (hip, torso, arms, '
                                 'legs, head). The original game crashes when it builds this mech; this rebuild leaves '
                                 'the firepoint on no part.')
        if low and low_top is not None:
            self.file = low_file
            self.feet(low, low_top)

    def feet(self, tree, top):
        for part in ('lfoot', 'rfoot'):
            i = tree.find(top, part)
            if i is None:
                continue
            c = tree.name(i)[:1]
            count = sum(tree.name(k).startswith(c + 'toe') for k in tree.nodes[i]['child_indices'])
            missing = [f'{c}toe{n:02d}' for n in range(1, count + 1) if tree.find(i, f'{c}toe{n:02d}') is None]
            if missing:
                self.say('L6', None, self.name,  # rule:L6
                         f'{self.name}: {part} has {count} {plural(count, "child", "children")} named {c}toe..., and '
                         f'the game looks them up as {c}toe01 to {c}toe{count:02d}, so it finds no '
                         f'{", ".join(missing)}. Number the toes from 01.', severity='warning')


def model_name(file):
    """mech_<mech>.flt.json: (mech, '' or '_1' or '_hud'); any other .flt model: ('', 'other'); else None."""
    m = re.match(r'(?:.*[/\\])?mech_([A-Za-z0-9]+?)(_1|_hud)?\.flt(?:\.json)?$', file, re.I)
    if m:
        return m.group(1).lower(), (m.group(2) or '').lower()
    return ('', 'other') if re.search(r'\.flt(?:\.json)?$', file, re.I) else None


def is_sounds(file):
    """sounds.zrd.json (or any .json named sounds...): the sounds check, not a mech's."""
    return re.split(r'[/\\]', file)[-1].lower().startswith('sounds')


def mech_name(file):
    """dfn_<mech>.zrd.json's mech, lower case; else the file's name without its last extension."""
    m = re.match(r'(?:.*[/\\])?dfn_([A-Za-z0-9_]+?)(?:\.zrd)?\.json$', file, re.I)
    if m:
        return m.group(1).lower()
    base = re.split(r'[/\\]', file)[-1]
    dot = base.rfind('.')
    return base[:dot] if dot > 0 else base


def check(files, rows_text=None):
    """files: {file name: text}. Returns (problems, summary)."""
    out = []
    weapons = {w.lower() for w in FIELDS['weapons']}
    if rows_text is not None:
        weapons |= {row['name'].lower() for row in check_rows(rows_text, out)}
    summary = {'mechs': 0, 'loadouts': 0, 'weapons': 0, 'models': 0, 'sets': 0, 'sounds': 0, 'groups': 0}
    mechs, models = {}, {}
    for file in sorted(files):
        named = model_name(file)
        if named:
            if named[1] not in ('_hud', 'other'):  # the cockpit's model, the mech lab's: not the mech's build
                models.setdefault(named[0], {})[named[1]] = file
            continue
        if is_sounds(file):
            sounds = Sounds(file, out)
            try:
                root = parse_json(files[file])
            except JsonError as e:
                problem(out, 'A0', file, e.line, None,  # rule:A0
                        f'This isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}.')
                continue
            sounds.check(root)
            for k, v in sounds.summary.items():
                summary[k] += v
            continue
        mech = Mech(file, mech_name(file), out, weapons)
        try:
            root = parse_json(files[file])
        except JsonError as e:
            problem(out, 'M0', file, e.line, mech.name,  # rule:M0
                    f'This isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}.')
            continue
        mech.check(root)
        mechs[mech.name] = mech
        summary['mechs'] += 1
        configs = game_find(root, 'configurations')
        if configs and configs[1] is not None and configs[1].kind == 'list':
            bodies = configs[1].value[1::2]
            summary['loadouts'] += len(bodies)
            for b in bodies:
                w = game_find(b, 'weapons') if b.kind == 'list' else None
                if w and w[1] is not None and w[1].kind == 'list':
                    summary['weapons'] += len(w[1].value)
    for name in sorted(models):
        trees = {}
        for kind, file in sorted(models[name].items()):
            try:
                tree = Tree(json.loads(files[file]))
            except ValueError:
                tree = None
            if tree is None or not tree.ok:
                problem(out, 'L0', file, None, name,  # rule:L0
                        f'{name}: this isn\'t a mechlib model as unzbd writes it (valid JSON with a "nodes" list), so '
                        'it isn\'t checked.')
                continue
            trees[kind] = (tree, file)
        if not trees:
            continue
        summary['models'] += 1
        main, main_file = trees.get('', (None, None))
        low, low_file = trees.get('_1', (None, None))
        Model(main_file or low_file, name, out).check(main, main_file, low, low_file, mechs.get(name))
    mark_stock(out)
    return out, summary


def mark_stock(out):
    """The game's own files raise these too: say so, so a modder knows they aren't theirs."""
    for p in out:
        base = '' if p['file'] is None else re.split(r'[/\\]', p['file'])[-1]
        if f'{p["code"]} {base} {p["where"]}' in FIELDS['stock_notes']:
            p['stock'] = True


def read_text(path):
    text = path.read_bytes().decode('utf-8', 'replace')
    return text[1:] if text.startswith('﻿') else text


def main(argv=None):
    parser = argparse.ArgumentParser(description='Checks mech definitions (dfn_<mech>.zrd.json from unzbd).')
    parser.add_argument('dfn', type=Path, nargs='+',
                        help='dfn_<mech>.zrd.json, sounds.zrd.json and mechlib\'s mech_<mech>(_1).flt.json files')
    parser.add_argument('--rows', type=Path, help='weapon-rows.txt, when a mod adds weapons')
    parser.add_argument('--json', action='store_true', help='print the problems as JSON')
    args = parser.parse_args(argv)
    try:
        files = {p.name: read_text(p) for p in args.dfn}
        problems, summary = check(files, read_text(args.rows) if args.rows else None)
    except OSError as e:
        print(f'refused: {e}', file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps({'problems': problems, 'summary': summary}, indent=1))
    else:
        for p in problems:
            where = p['file'] + (f' line {p["line"]}' if p['line'] else '')
            print(f'{p["severity"]} {p["code"]} {where}: {p["text"]}' + (' (also in the stock game)' if p.get('stock') else ''))
        errors = sum(p['severity'] == 'error' for p in problems)
        print(f'{errors} {plural(errors, "problem", "problems")}; ' +
              ', '.join(f'{v} {k}' for k, v in summary.items()))
    return 1 if any(p['severity'] == 'error' for p in problems) else 0


if __name__ == '__main__':
    sys.exit(main())
