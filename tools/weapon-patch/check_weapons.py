#!/usr/bin/env python3
"""Checks a weapons.json (mech3ax's unzbd output of weapons.zrd), and optionally a weapon-rows.txt and a Mech3Msg.dll,
and says what is wrong, where, and what it means in the game.

    check_weapons.py weapons.json [--rows weapon-rows.txt] [--msg-dll Mech3Msg.dll] [--json]

web/weapon-check.js is the same check for the browser; test_weapon_check.py holds the two to the same output, and each
rule's report line carries a `rule:` tag both sides share. Row rules are parse_rows' and check_mass' in patch_weapons.py.
Standard library only.
"""
import argparse
import json
import re
import shlex
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import patch_weapons as pw  # noqa: E402

OLD_ROWS, MAX_ROWS, MAX_ROWS_PATCHED = pw.OLD_ROWS, pw.MAX_ROWS_PROXY, pw.MAX_ROWS
TECH_KEYS = ((1, 'clan'), (2, 'sphere'))


# ---- JSON with line numbers ----

class Node:
    __slots__ = ('kind', 'value', 'line', 'end')

    def __init__(self, kind, value, line, end=None):
        self.kind, self.value, self.line, self.end = kind, value, line, end


class JsonError(Exception):
    def __init__(self, line, column, what):
        super().__init__(what)
        self.line, self.column, self.what = line, column, what


NUMBER = re.compile(r'-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?')
ESCAPES = {'"': '"', '\\': '\\', '/': '/', 'b': '\b', 'f': '\f', 'n': '\n', 'r': '\r', 't': '\t'}


def parse_json(text):
    """The file as Nodes: lists ('list', [Node], line, line of its ]), strings, numbers and literals."""
    if text.startswith('\ufeff'):
        text = text[1:]
    pos, line, line_start = 0, 1, 0
    n = len(text)

    def fail(what, at=None):
        p = pos if at is None else at
        raise JsonError(line, p - line_start + 1, what)

    def skip():
        nonlocal pos, line, line_start
        while pos < n and text[pos] in ' \t\r\n':
            if text[pos] == '\n':
                line += 1
                line_start = pos + 1
            pos += 1

    def value():
        nonlocal pos
        skip()
        if pos >= n:
            fail('the file ends where a value should be')
        c = text[pos]
        if c == '[':
            start = line
            pos += 1
            items = []
            skip()
            if pos < n and text[pos] == ']':
                pos += 1
                return Node('list', items, start, line)
            while True:
                items.append(value())
                skip()
                if pos >= n:
                    fail('the file ends inside a list: a ] is missing')
                if text[pos] == ',':
                    pos += 1
                    skip()
                    if pos < n and text[pos] == ']':
                        fail('a comma right before ]: delete the comma')
                    continue
                if text[pos] == ']':
                    pos += 1
                    return Node('list', items, start, line)
                fail('expected , or ] here: a comma may be missing')
        if c == '"':
            start = pos
            pos += 1
            out = []
            while True:
                if pos >= n or text[pos] == '\n':
                    fail('a string isn\'t closed: a " is missing', start)
                ch = text[pos]
                if ch == '"':
                    pos += 1
                    return Node('str', ''.join(out), line)
                if ch == '\\':
                    e = text[pos + 1:pos + 2]
                    if e in ESCAPES:
                        out.append(ESCAPES[e])
                        pos += 2
                    elif e == 'u' and re.fullmatch(r'[0-9a-fA-F]{4}', text[pos + 2:pos + 6]):
                        out.append(chr(int(text[pos + 2:pos + 6], 16)))
                        pos += 6
                    else:
                        fail('a bad \\ escape in a string')
                    continue
                if ord(ch) < 0x20:
                    fail('a control character inside a string')
                out.append(ch)
                pos += 1
        if c == '{':
            fail('a { here: this file uses only [ ] lists')
        m = NUMBER.match(text, pos)
        if m and m.end() > pos:
            pos = m.end()
            return Node('num', m.group(0), line)
        if text.startswith('null', pos):  # unzbd writes an empty list as null, and rezbd reads it back so
            pos += 4
            return Node('list', [], line, line)
        for word in ('true', 'false'):
            if text.startswith(word, pos):
                fail(f'{word} here: rezbd takes no true or false')
        fail(f'unexpected {c!r}')

    root = value()
    skip()
    if pos < n:
        fail('more text after the end of the file\'s list: a [ may be missing, or a ] doubled')
    return root


# ---- the checks ----

def problem(out, code, file, line, weapon, text, severity='error', names=None):
    p = {'code': code, 'severity': severity, 'file': file, 'line': line, 'weapon': weapon, 'text': text}
    if names is not None:
        p['names'] = names
    out.append(p)


def describe(node):
    if node.kind == 'str':
        return f'"{node.value}"'
    return 'a list' if node.kind == 'list' else f'the number {node.value}'


def is_pairs(node):
    """A definition's shape: field name, list, field name, list..."""
    v = node.value
    return (node.kind == 'list' and len(v) > 0 and len(v) % 2 == 0 and
            all(v[i].kind == 'str' and v[i + 1].kind == 'list' for i in range(0, len(v), 2)))


def field(fields, key):
    """The list after the first `key` in a definition's pairs (as patch_weapons reads it), or None."""
    v = fields.value
    for i in range(0, len(v) - 1):
        if v[i].kind == 'str' and v[i].value == key:
            return v[i + 1]
    return None


def has_string(node, key):
    return node.kind == 'list' and any(x.kind == 'str' and x.value == key for x in node.value)


def plural(n, one, many):
    return one if n == 1 else many


def check_structure(root, out):
    """BALLISTICS's entries as (name Node, list Node) pairs, the definitions by name, and the stray weapons."""
    if root.kind == 'list' and len(root.value) == 1 and root.value[0].kind == 'list':
        top = root.value[0]
    else:
        problem(out, 'S2', 'weapons.json', root.line, None,  # rule:S2
                'The file should be one list holding VERSION and BALLISTICS, as unzbd writes it.')
        return [], {}, []
    seen, stray, late = {}, [], []
    items = top.value
    for i in range(0, len(items), 2):
        key, val = items[i], items[i + 1] if i + 1 < len(items) else None
        if key.kind == 'str' and key.value in ('VERSION', 'BALLISTICS') and val is not None and val.kind == 'list':
            if key.value in seen:
                problem(out, 'S2', 'weapons.json', key.line, None,  # rule:S2
                        f'{key.value} is at the top level twice (first at line {seen[key.value].line}). Keep one.')
            else:
                seen[key.value] = key
            continue
        if 'BALLISTICS' in seen and key.kind == 'str' and val is not None and is_pairs(val):
            stray.append(key)
            continue
        late.append((key, val))
    ballistics = items[items.index(seen['BALLISTICS']) + 1] if 'BALLISTICS' in seen else None

    entries, defs, fieldnames = [], {}, set()
    if ballistics is not None:
        v = ballistics.value
        i = 0
        while i < len(v):
            if v[i].kind == 'str' and i + 1 < len(v) and v[i + 1].kind == 'list':
                entries.append((v[i], v[i + 1]))
                i += 2
            else:
                entries.append((v[i], None))
                i += 1
        for name, fields in entries:
            if fields is not None and is_pairs(fields):
                fieldnames.update(x.value for x in fields.value[::2])

    if stray:
        last = next((name.value for name, _ in reversed(entries) if name.kind == 'str'), None)
        n = len(stray)
        names = [s.value for s in stray]
        problem(out, 'S3', 'weapons.json', ballistics.end, last,  # rule:S3
                f'{n} {plural(n, "weapon is", "weapons are")} outside the weapons list, so the game never reads '
                f'{plural(n, "it", "them")}: {", ".join(names)}. A mech-lab row for one finds no definition and shows '
                f'0 tons. The weapons list (BALLISTICS) closes early at line {ballistics.end}'
                + (f', right after {last}' if last else '') +
                '. Look there for an extra ] or a pasted line, and move the closing ] back to the end of the list.',
                names=names)
    for key, val in late:
        problem(out, 'S2', 'weapons.json', key.line, None,  # rule:S2
                f'{describe(key)} is at the top level, where only VERSION and BALLISTICS belong. '
                'The game ignores it.')
    if ballistics is None:
        problem(out, 'S2', 'weapons.json', top.line, None,  # rule:S2
                'There is no BALLISTICS list, so the file has no weapons.')
    if 'VERSION' not in seen:
        problem(out, 'S2', 'weapons.json', top.line, None,  # rule:S2
                'There is no VERSION entry at the top, as unzbd writes it.')

    good, first_seen, prev = [], {}, None
    for index, (name, fields) in enumerate(entries, 1):
        if name.kind != 'str':
            problem(out, 'S4', 'weapons.json', name.line, prev,  # rule:S4
                    f'Entry {index} of the weapons list is {describe(name)}, where a weapon name belongs.')
            continue
        if fields is None:
            problem(out, 'S4', 'weapons.json', name.line, name.value,  # rule:S4
                    f'"{name.value}" in the weapons list is not followed by its list of fields.')
            continue
        defs[name.value] = fields  # the last one wins, as in patch_weapons.weapon_defs
        if name.value in fieldnames:
            problem(out, 'S5', 'weapons.json', name.line, name.value,  # rule:S5
                    f'"{name.value}" is a field name, not a weapon: it looks like part of '
                    + (f'the weapon above it ({prev})' if prev else 'a weapon') +
                    ' pasted outside that weapon\'s list. The game would read it as a weapon '
                    f'called {name.value}.')
            continue
        if not is_pairs(fields):
            problem(out, 'S5', 'weapons.json', name.line, name.value,  # rule:S5
                    f'{name.value} isn\'t a weapon definition: its list should be field names, each followed '
                    'by a list.')
            continue
        if name.value in first_seen:
            problem(out, 'S6', 'weapons.json', name.line, name.value,  # rule:S6
                    f'{name.value} is in the weapons list twice (lines {first_seen[name.value]} and {name.line}). '
                    'Keep one: which copy the game uses isn\'t certain.')
        else:
            first_seen[name.value] = name.line
        keys = {}
        for f in fields.value[::2]:
            if f.value in keys:
                problem(out, 'S7', 'weapons.json', f.line, name.value,  # rule:S7
                        f'{name.value} has {f.value} twice (lines {keys[f.value]} and {f.line}). The shipped file has '
                        'one such pair too, so it doesn\'t break the game, but check it\'s what you meant.',
                        severity='note')
            else:
                keys[f.value] = f.line
        good.append((name, fields))
        prev = name.value
    return good, defs, stray


def parse_row_line(line):
    """shlex.split(line, comments=True) as patch_weapons.parse_rows uses it."""
    return shlex.split(line, comments=True)


ROW_NAME = re.compile(r'[A-Za-z0-9_]{1,%d}' % pw.MAX_NAME)
INT0 = re.compile(r'[+-]?(0[xX](_?[0-9a-fA-F])+|0[oO](_?[0-7])+|0[bB](_?[01])+|[1-9](_?[0-9])*|0(_?0)*)')


def check_rows(text, out):
    """patch_weapons.parse_rows' grammar, reporting every line instead of stopping at the first."""
    rows = []
    for number, line in enumerate(text.splitlines(), 1):
        where = f'line {number}: '
        try:
            parts = parse_row_line(line)
        except ValueError as e:
            problem(out, 'R0', 'weapon-rows.txt', number, None, where + str(e))  # rule:R0
            continue
        if not parts:
            continue
        if len(parts) != 5:
            problem(out, 'R0', 'weapon-rows.txt', number, None,  # rule:R0
                    where + f'wants name family tech ammo label, got {len(parts)} fields')
            continue
        name, family, tech, ammo, label = parts
        bad = None
        if not ROW_NAME.fullmatch(name):
            bad = f'bad name {name!r}'
        elif not re.fullmatch(r'[0-9]+', family) or int(family) > pw.MAX_FAMILY:
            bad = f'family {family} is not 0..{pw.MAX_FAMILY}'
        elif tech not in pw.TECH:
            bad = f'tech {tech} is not one of {", ".join(pw.TECH)}'
        elif ammo not in ('yes', 'no'):
            bad = f'ammo {ammo} is not yes or no'
        elif not INT0.fullmatch(label.strip()):
            bad = f'label {label} is not a message id'
        elif not 0 < int(label, 0) < 0x10000:
            bad = f'message id {label} is out of range'
        if bad:
            problem(out, 'R0', 'weapon-rows.txt', number, None, where + bad)  # rule:R0
            continue
        rows.append({'name': name, 'family': int(family), 'tech': pw.TECH[tech], 'techname': tech,
                     'ammo': ammo == 'yes', 'label': int(label, 0), 'line': number})
    return rows


def message_ids(dll):
    """Mech3Msg.dll's message ids (patch_weapons.message_ids), or the reason it can't be read."""
    try:
        if dll[:2] != b'MZ' or dll[struct.unpack_from('<I', dll, 0x3c)[0]:][:4] != b'PE\0\0':
            return None, 'it isn\'t a Windows DLL'
        return pw.message_ids(dll), None
    except pw.Refused:
        return None, 'it has no resources'
    except (struct.error, IndexError, ValueError, OverflowError, MemoryError):
        return None, 'its resources can\'t be read'


def dll_knows(dll, value):
    try:
        return b'\0' + value.encode('latin-1') + b'\0' in dll
    except UnicodeEncodeError:
        return False


def check(weapons_text=None, rows_text=None, dll=None):
    """The problems, in the order the page shows them, and a summary."""
    out = []
    summary = {'weapons': None, 'rows': None}
    good, defs, stray = [], {}, []
    have_json = weapons_text is not None
    if have_json:
        try:
            root = parse_json(weapons_text)
        except JsonError as e:
            problem(out, 'S1', 'weapons.json', e.line, None,  # rule:S1
                    f'weapons.json isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}. '
                    'rezbd won\'t take it.')
            have_json = False
        else:
            good, defs, stray = check_structure(root, out)
            summary['weapons'] = len(good)
    out.sort(key=lambda p: p['code'] != 'S3')  # the early-closed list first: it explains the rest

    ids, why = (None, None)
    if dll is not None:
        ids, why = message_ids(dll)
        if why:
            problem(out, 'D0', 'Mech3Msg.dll', None, None,  # rule:D0
                    f'Mech3Msg.dll can\'t be checked: {why}. Its ids and names were not checked.')
    if ids is not None and have_json:
        for name, fields in good:
            for key in ('DESC', 'MILITARY_NAME'):
                v = field(fields, key)
                if v is None:
                    continue
                value = v.value[0] if v.value else None
                if value is None or value.kind != 'str' or not dll_knows(dll, value.value):
                    shown = value.value if value is not None and value.kind == 'str' else '(not a name)'
                    problem(out, 'D2', 'weapons.json', (value or v).line, name.value,  # rule:D2
                            f'{name.value}: {key} {shown} isn\'t in this Mech3Msg.dll, so the game finds no text '
                            'for it (README.md\'s warning). Check against the Mech3Msg.dll you play with.')

    if rows_text is not None:
        rows = check_rows(rows_text, out)
        summary['rows'] = len(rows)
        stray_names = {s.value for s in stray}
        lower = {k.lower(): k for k in defs}
        seen = {}
        for row in rows:
            name, line = row['name'], row['line']
            if name.lower() in seen:
                problem(out, 'R4', 'weapon-rows.txt', line, name,  # rule:R4
                        f'{name} is in weapon-rows.txt twice (lines {seen[name.lower()]} and {line}); the lab\'s '
                        'names ignore case.')
            else:
                seen[name.lower()] = line
            if have_json:
                fields = defs.get(name)
                if fields is None:
                    text = (f'{name} (weapon-rows.txt line {line}) has no definition in the weapons list. Names must '
                            'match exactly, case too.')
                    if name in stray_names:
                        text += ' It is in the file, but outside the weapons list (see the first problem).'
                    elif name.lower() in lower:
                        text += f' The list has {lower[name.lower()]}.'
                    problem(out, 'R1', 'weapon-rows.txt', line, name, text)  # rule:R1
                    continue
                mass = field(fields, 'MASS')
                if mass is None or mass.kind != 'list':
                    problem(out, 'R2', 'weapon-rows.txt', line, name,  # rule:R2
                            f'{name}: its definition has no MASS, so the lab has no weight or slots for it.')
                    continue
                for bit, key in TECH_KEYS:
                    if row['tech'] & bit and not has_string(mass, key):
                        problem(out, 'R2', 'weapon-rows.txt', line, name,  # rule:R2
                                f'{name}: the row says {row["techname"]}, which needs MASS {key} in its definition '
                                f'(weapons.json line {mass.line}), and it has none.')
                if row['ammo'] != has_string(mass, 'ammo'):
                    problem(out, 'R3', 'weapon-rows.txt', line, name,  # rule:R3
                            f'{name}: the row says ammo {"yes" if row["ammo"] else "no"}, but its MASS '
                            f'{"has no" if row["ammo"] else "has an"} ammo entry (weapons.json line {mass.line}). In '
                            'every row the game has, ammo yes goes with a MASS ammo entry.')
            if ids is not None and row['label'] not in ids:
                problem(out, 'D1', 'weapon-rows.txt', line, name,  # rule:D1
                        f'{name}: label {row["label"]:#x} isn\'t in this Mech3Msg.dll\'s message table, so the lab '
                        'finds no name for it (README.md\'s warning). Check against the Mech3Msg.dll you play with.')
        n = len(rows)
        if OLD_ROWS + n > MAX_ROWS:
            problem(out, 'R5', 'weapon-rows.txt', None, None,  # rule:R5
                    f'{OLD_ROWS + n} weapons is over the limit of {MAX_ROWS}: the game\'s {OLD_ROWS} and {n} rows. '
                    f'Remove {OLD_ROWS + n - MAX_ROWS}.')
        elif OLD_ROWS + n > MAX_ROWS_PATCHED:
            problem(out, 'R6', 'weapon-rows.txt', None, None,  # rule:R6
                    f'{n} rows is fine for the stand-in DLL (up to {MAX_ROWS - OLD_ROWS}), but more than the patched '
                    f'copy takes ({MAX_ROWS_PATCHED - OLD_ROWS} rows, {MAX_ROWS_PATCHED} weapons in all).',
                    severity='note')
    return out, summary


def read_text(path):
    text = path.read_bytes().decode('utf-8', 'replace')
    return text[1:] if text.startswith('\ufeff') else text


def main(argv=None):
    parser = argparse.ArgumentParser(description='Checks a weapons.json, its rows and Mech3Msg.dll.')
    parser.add_argument('weapons', type=Path, nargs='?', help='weapons.json from unzbd')
    parser.add_argument('--rows', type=Path, help='weapon-rows.txt')
    parser.add_argument('--msg-dll', type=Path, help='the Mech3Msg.dll you play with')
    parser.add_argument('--json', action='store_true', help='print the problems as JSON')
    args = parser.parse_args(argv)
    if not (args.weapons or args.rows):
        parser.error('give weapons.json, --rows, or both')
    try:
        problems, summary = check(read_text(args.weapons) if args.weapons else None,
                                  read_text(args.rows) if args.rows else None,
                                  args.msg_dll.read_bytes() if args.msg_dll else None)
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
              ', '.join(f'{v} {k}' for k, v in summary.items() if v is not None))
    return 1 if any(p['severity'] == 'error' for p in problems) else 0


if __name__ == '__main__':
    sys.exit(main())
