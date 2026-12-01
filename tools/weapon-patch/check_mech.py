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
    if kind == 'w':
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


class Mech:
    """One file's check: its name, tech, firepoints and the known weapon names."""

    def __init__(self, file, name, out, weapons):
        self.file, self.name, self.out, self.weapons = file, name, out, weapons
        tech = FIELDS['mechs'].get(name)
        self.tech = CLAN if tech == 'clan' else SPHERE if tech == 'sphere' else None
        self.firepoints = set()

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
                self.firepoints.update(x.value for x in items[::2] if x.kind == 'str')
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
    summary = {'mechs': 0, 'loadouts': 0, 'weapons': 0}
    for file in sorted(files):
        mech = Mech(file, mech_name(file), out, weapons)
        try:
            root = parse_json(files[file])
        except JsonError as e:
            problem(out, 'M0', file, e.line, mech.name,  # rule:M0
                    f'This isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}.')
            continue
        mech.check(root)
        summary['mechs'] += 1
        configs = game_find(root, 'configurations')
        if configs and configs[1] is not None and configs[1].kind == 'list':
            bodies = configs[1].value[1::2]
            summary['loadouts'] += len(bodies)
            for b in bodies:
                w = game_find(b, 'weapons') if b.kind == 'list' else None
                if w and w[1] is not None and w[1].kind == 'list':
                    summary['weapons'] += len(w[1].value)
    return out, summary


def read_text(path):
    text = path.read_bytes().decode('utf-8', 'replace')
    return text[1:] if text.startswith('﻿') else text


def main(argv=None):
    parser = argparse.ArgumentParser(description='Checks mech definitions (dfn_<mech>.zrd.json from unzbd).')
    parser.add_argument('dfn', type=Path, nargs='+', help='dfn_<mech>.zrd.json files')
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
            print(f'{p["severity"]} {p["code"]} {where}: {p["text"]}')
        errors = sum(p['severity'] == 'error' for p in problems)
        print(f'{errors} {plural(errors, "problem", "problems")}; ' +
              ', '.join(f'{v} {k}' for k, v in summary.items()))
    return 1 if any(p['severity'] == 'error' for p in problems) else 0


if __name__ == '__main__':
    sys.exit(main())
