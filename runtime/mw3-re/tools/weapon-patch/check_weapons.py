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
        if key.kind == 'str' and key.value in TOP_KEYS and val is not None and val.kind == 'list':
            continue  # the other keys the game reads at the top: check_fields checks them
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
                f'{describe(key)} is at the top level, where the game reads only VERSION, BALLISTICS and the '
                'warning sounds. It ignores this.')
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
                    'Keep one: the game reads the first copy for both.')
        else:
            first_seen[name.value] = name.line
        keys = {}
        for f in fields.value[::2]:
            if f.value in keys:
                problem(out, 'S7', 'weapons.json', f.line, name.value,  # rule:S7
                        f'{name.value} has {f.value} twice (lines {keys[f.value]} and {f.line}). The game reads the first. '
                        'The shipped file has one such pair too, so it doesn\'t break the game, but check it\'s what '
                        'you meant.',
                        severity='note')
            else:
                keys[f.value] = f.line
        good.append((name, fields))
        prev = name.value
    return good, defs, stray


# ---- the fields: what the game reads in each block, and how ----

def load_fields():
    """The field table shared with the page: the JSON between /*FIELDS*/ and /*END*/ in web/weapon-check.js. Its
    contexts are the modding reference's weapons.zrd registry (src/upgrades/reference/reference_weapons.cpp) and its
    read kinds the ported readers' (zwep_init.cpp, weapon.cpp); test_weapon_check.py holds it to both."""
    js = (HERE / 'web' / 'weapon-check.js').read_text()
    return json.loads(js[js.index('/*FIELDS*/') + len('/*FIELDS*/'):js.index('/*END*/')])


FIELDS = load_fields()
TOP_KEYS = set(FIELDS['contexts']['top'])


def is_decimal(node):
    return node.kind == 'num' and any(c in node.value for c in '.eE')


def game_find(node, key):
    """The reader's find (0x5569e0): the first string equal to `key` anywhere in the list, depth first, in order, as
    (that string, the item after it or None), or None."""
    for i, item in enumerate(node.value):
        if item.kind == 'list':
            hit = game_find(item, key)
            if hit:
                return hit
        elif item.kind == 'str' and item.value == key:
            return item, (node.value[i + 1] if i + 1 < len(node.value) else None)
    return None


def first_value(found):
    """The first value in a found key's list, or None."""
    if not found or found[1] is None or found[1].kind != 'list' or not found[1].value:
        return None
    return found[1].value[0]


def form_problem(kind, node, spec):
    """What goes wrong when `node` sits where the reader takes `kind`, or None. Raw reads take the four bytes as they
    are, so the other form of number is misread, not converted."""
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
            return f'{node.value} is a decimal where the game takes a whole number, so it ignores it and keeps its default.'
        if node.kind != 'num':
            return f'{describe(node)} is where a whole number goes, so the game ignores it and keeps its default.'
    elif kind in ('f', 'c'):
        if node.kind != 'num':
            return f'{describe(node)} is where a number goes, so the game ignores it and keeps its default.'
    elif kind == 'b':
        if node.kind == 'str' and node.value.lower() in ('true', 'on', 'false', 'off'):
            return None
        if is_decimal(node):
            return f'{node.value} is a decimal where a switch goes (0 or 1), so the game ignores it.'
        if node.kind != 'num':
            return f'{describe(node)} is where a switch goes (0 or 1, true or false), so the game ignores it.'
    elif node.kind != 'str':
        what = FIELDS['names'][kind]
        if spec.get('safe'):
            return f'{describe(node)} is where {what} goes, so the game ignores it.'
        return f'{describe(node)} is where {what} goes; the game takes a number there for text, which can crash it.'
    return None


def check_values(who, where, key, spec, values, out):
    """One field's values against its spec."""
    items = values.value
    lead = key if where is None else f'{where}: {key}'
    if 'rep' in spec or 'pairs' in spec:
        if 'max' in spec and len(items) > spec['max']:
            problem(out, 'F2', 'weapons.json', values.line, who,  # rule:F2
                    f'{lead} has {len(items)} entries and the game has room for {spec["max"]}. The original '
                    'game writes the rest over the fields after them; this rebuild uses the first '
                    f'{spec["max"]}.')
        for it in items:
            if 'rep' in spec:
                pairs = [(spec['rep'], it)]
            elif it.kind != 'list' or len(it.value) < len(spec['pairs']):
                problem(out, 'F1', 'weapons.json', it.line, who,  # rule:F1
                        f'{where}: each entry of {key} is a list of a decimal and an animation name, such as '
                        '[0.5, "name"]. The game reads nonsense from this one.')
                continue
            else:
                pairs = zip(spec['pairs'], it.value)
            for kind, node in pairs:
                text = form_problem(kind, node, spec)
                if text:
                    problem(out, 'F1', 'weapons.json', node.line, who, f'{lead}: {text}')  # rule:F1
        return
    kinds = spec['v']
    need = spec.get('min', len(kinds))
    if spec.get('guard') and not items:
        return  # an empty list where the game checks the count: the shipped file's way of saying none
    if len(items) < need:
        misread = not (spec.get('guard') or spec.get('safe')) and kinds[0] not in ('f', 'i', 'b', 'c')
        problem(out, 'F2', 'weapons.json', values.line, who,  # rule:F2
                f'{lead} needs {need} {plural(need, "value", "values")} and has {len(items)}, so the game '
                + ('reads past the end of the list: nonsense.' if misread else 'ignores it.'))
        return
    for kind, node in zip(kinds, items):
        text = form_problem(kind, node, spec)
        if text:
            problem(out, 'F1', 'weapons.json', node.line, who, f'{lead}: {text}')  # rule:F1
    if 'is' in spec and items[0].kind == 'num' and not is_decimal(items[0]) and int(items[0].value) != spec['is']:
        problem(out, 'K4', 'weapons.json', items[0].line, who,  # rule:K4
                f'{key} must be {spec["is"]}: the game refuses the whole file otherwise, and no weapon loads.')


def direct_pairs(block):
    v = block.value
    return [(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2) if v[i].kind == 'str' and v[i + 1].kind == 'list']


def plain_values(values):
    """A field's values as a modder wrote them: sparkpuffs, or 0.1, 0.2."""
    return ', '.join(f'[{plain_values(x)}]' if x.kind == 'list' else str(x.value) for x in values.value)


def unread_copy(who, where, key, values, above, out):
    """A field a block above reads (with the reader's find), here but not the first one there: which one the game
    uses instead, and how to get this one. False when no block above reads a field of this name."""
    name = key.value
    owner = next(((t, b, c) for t, b, c in reversed(above) if name in t), None)
    if owner is None:
        return False
    table, block, ctx = owner
    found = game_find(block, name)
    label = {'top': 'the file', 'weapon': who}.get(ctx, ctx)
    holder = next((k for k, v in direct_pairs(block) if (game_find(v, name) or (None,))[0] is found[0]), None)
    if holder is None:
        place, scope = f'the one at {label}\'s own level (line {found[0].line})', ''
    elif ctx == 'IMPACT' and holder.value not in table:
        place, scope = f'the one in "{holder.value}" (line {found[0].line})', f', not just on "{holder.value}" ground'
    else:
        place, scope = f'the one inside {holder.value} (line {found[0].line})', f', not just in {holder.value}'
    use, mine = plain_values(found[1]) if found[1] is not None else '', plain_values(values)
    plays = 'plays' if table[name].get('v', [None])[:1] == ['anim'] else 'uses'
    if use == mine:
        then = '; it says the same, so nothing is lost.'
    else:
        then = (f', so the game {plays} {use}, not {mine}. To get {mine}, change the {name} at line {found[0].line} '
                f'to it, or put one {name} at {label}\'s own level, above '
                + ('the ground-type blocks' if ctx == 'IMPACT' else 'the blocks in it') + ', and remove the others.')
    problem(out, 'F6', 'weapons.json', key.line, who,  # rule:F6
            f'{where}: the game reads only the first {name} in {label}, {place}, and uses it '
            + ('for every hit, on anything' if ctx == 'IMPACT' else 'for all of it') + f'{scope}. This one is never '
            f'read{then}', severity='note' if use == mine else 'error')
    return True


def check_block(who, ctx, where, block, out, names, above=()):
    """Every field of one block (`where` names it in the text; `above`, the blocks holding it as (table, block,
    context)): whether the game reads it, which copy it finds, its values and the names in it."""
    table = FIELDS['contexts'][ctx]
    inside = above + ((table, block, ctx),)
    pairs = direct_pairs(block)
    direct = {id(k) for k, _ in pairs}
    here = {k.value for k, _ in pairs}
    for key, values in pairs:
        name = key.value
        if ctx == 'IMPACT' and name not in table and is_pairs(values):  # a ground type's block
            if name not in names['soils']:
                problem(out, 'K1', 'weapons.json', key.line, who,  # rule:K1
                        f'{where} has a block for "{name}", which isn\'t a ground type the game knows '
                        f'({", ".join(names["soils"])}), so it is never used: hits there use "default". Names '
                        'must match exactly, capitals too.')
            check_block(who, 'effect', f'{who}: IMPACT "{name}"', values, out, names, inside)
            continue
        spec = table.get(name)
        if spec is None:
            right = FIELDS['misnamed'].get(ctx, {}).get(name)
            if right and all(x.kind == 'num' and float(x.value) == 0 for x in values.value):
                continue  # the shipped beams' BOUNCE 0: never read, and off either way
            if any(name in t and game_find(b, name)[0] is key for t, b, _ in above):
                continue  # read from a block above: its F5
            if unread_copy(who, where, key, values, above, out):
                continue
            if not name.startswith('off') and (ctx != 'top' or who is not None):
                problem(out, 'F3', 'weapons.json', key.line, who,  # rule:F3
                        f'{where}: the game never reads a field called {name} here, so it does nothing.'
                        + (f' The field the game reads is {right}.' if right else
                           ' Check the spelling (capitals count) and that it sits in the right block.'),
                        severity='note')
            continue
        found = game_find(block, name)
        if found[0] is not key:
            if id(found[0]) not in direct:  # a copy at this level is S2's or S7's
                problem(out, 'F4', 'weapons.json', key.line, who,  # rule:F4
                        f'{where}: the game doesn\'t read this {name}. It looks through the blocks in order and '
                        f'finds the {name} at line {found[0].line}, inside an earlier block, first. Move this {name} '
                        'above that block.')
            continue
        if 'block' in spec:
            check_block(who, spec['block'], f'{where}: {name}', values, out, names, inside)
            continue
        if 'records' in spec:
            continue
        check_values(who, where if who is not None else None, name, spec, values, out)
        kinds = [spec['rep']] * len(values.value) if 'rep' in spec else spec.get('v', [])
        for kind, node in zip(kinds, values.value):
            if kind == 'snd' and node.kind == 'str' and names['sounds'] is not None and \
                    node.value not in names['sounds']:
                problem(out, 'N1', 'weapons.json', node.line, who,  # rule:N1
                        f'{where}: {name} names the sound "{node.value}", which sounds.zrd doesn\'t have, so the '
                        'game plays nothing for it. Names must match exactly, capitals too.')
    for name in table:
        if name in here or 'records' in table[name]:
            continue
        found = game_find(block, name)
        if not found:
            continue
        outer = next(((k, v) for k, v in pairs if (game_find(v, name) or (None,))[0] is found[0]), None)
        if outer is None:
            continue  # a loose string at this level: S2's, S5's
        inner = 'effect' if ctx == 'IMPACT' and outer[0].value not in table else \
            table.get(outer[0].value, {}).get('block')
        own = inner is not None and name in FIELDS['contexts'][inner]
        soil = ctx == 'IMPACT' and outer[0].value not in table
        block_name = f'"{outer[0].value}"' if soil else outer[0].value
        if soil:  # a ground type's block: the first one anywhere in IMPACT is the weapon's
            text = (f'{where} has no {name} of its own, so the game uses the {name} in {block_name} (line '
                    f'{found[0].line}), the first one in {ctx}, for every hit, on anything, not just on {block_name} '
                    'ground.')
        else:
            text = (f'{where} has no {name} of its own, so the game takes the {name} inside {block_name} (line '
                    f'{found[0].line}) as its own'
                    + (f', as well as {block_name}\'s. Give it its own {name}, above {block_name}.' if own else
                       f': it counts everywhere, not only in {block_name}.'))
        problem(out, 'F5', 'weapons.json', found[0].line, who, text,  # rule:F5
                severity='error' if own else 'note')
    if ctx == 'effect':
        effect, model = game_find(block, 'EFFECT'), game_find(block, 'MODEL')
        if effect and model:
            problem(out, 'K5', 'weapons.json', model[0].line, who,  # rule:K5
                    f'{where}: the game reads MODEL only when a block has no EFFECT, so this MODEL is never shown.',
                    severity='note')


def sound_names(text, out):
    """The names in sounds.zrd: each SETS entry's and each SOUND_GROUPS group's, or None when it can't be read."""
    try:
        root = parse_json(text)
    except JsonError as e:
        problem(out, 'N0', 'sounds.zrd.json', e.line, None,  # rule:N0
                f'sounds.zrd.json isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}. Its sound names '
                'were not checked.')
        return None
    sets = game_find(root, 'SETS') if root.kind == 'list' else None
    if not sets or sets[1] is None or sets[1].kind != 'list':
        problem(out, 'N0', 'sounds.zrd.json', root.line, None,  # rule:N0
                'sounds.zrd.json has no SETS list, so its sound names were not checked.')
        return None
    names = set()
    lists = [x for x in sets[1].value[1::2] if x.kind == 'list']
    groups = game_find(root, 'SOUND_GROUPS')
    if groups and groups[1] is not None and groups[1].kind == 'list':
        lists.append(groups[1])
    for entries in lists:
        for entry in entries.value:
            if entry.kind == 'list' and entry.value and entry.value[0].kind == 'str':
                names.add(entry.value[0].value)
    return names


def soil_names(text, out):
    """The ground types: the game's own six, then soils.zrd's (its first list), or None when it can't be read."""
    try:
        root = parse_json(text)
    except JsonError as e:
        problem(out, 'N0', 'soils.zrd.json', e.line, None,  # rule:N0
                f'soils.zrd.json isn\'t valid JSON at line {e.line}, column {e.column}: {e.what}. The stock ground '
                'types were used instead.')
        return None
    if root.kind != 'list' or not root.value or root.value[0].kind != 'list':
        problem(out, 'N0', 'soils.zrd.json', root.line, None,  # rule:N0
                'soils.zrd.json should be one list of ground type names. The stock ground types were used instead.')
        return None
    names = list(FIELDS['soils'][:6])
    for x in root.value[0].value:
        if x.kind == 'str' and x.value not in names:
            names.append(x.value)
    return names


def check_fields(top, good, defs, out, names):
    """Each weapon's fields as the game reads them, the names it looks up, and the rules between fields."""
    check_block(None, 'top', 'The file', top, out, names)
    ballistics = game_find(top, 'BALLISTICS')
    if ballistics[1] is None or ballistics[1].kind != 'list':
        return
    first = {}
    for name, fields in good:
        found = game_find(ballistics[1], name.value)
        if found[0] is not name and found[0].value not in first:
            problem(out, 'N2', 'weapons.json', name.line, name.value,  # rule:N2
                    f'{name.value}: the game looks each weapon up by its name through the whole weapons list, and '
                    f'finds "{name.value}" first at line {found[0].line}, inside an earlier weapon, so it reads the '
                    f'wrong fields for {name.value}. Move {name.value} above that weapon.')
            continue
        first.setdefault(name.value, name)
        if found[0] is not name:
            continue  # the second copy of a weapon: S6
        check_block(name.value, 'weapon', name.value, fields, out, names)
        burst = game_find(fields, 'BURST')
        for key, hit in (('BURST', game_find(burst[1], 'wep') if burst and burst[1] is not None else None),
                         ('U_DESIGNATE_AIRSTRIKE', game_find(fields, 'U_DESIGNATE_AIRSTRIKE'))):
            node = first_value(hit)
            if node is not None and node.kind == 'str' and node.value not in defs:
                problem(out, 'K2', 'weapons.json', node.line, name.value,  # rule:K2
                        f'{name.value}: {key} names the weapon "{node.value}", which isn\'t in the weapons list, so '
                        'it does nothing. Names must match exactly, capitals too.')
        beam = game_find(fields, 'BEAM')
        rate = game_find(fields, 'FIRE_RATE')
        if beam is None and rate is None:
            problem(out, 'K3', 'weapons.json', name.line, name.value,  # rule:K3
                    f'{name.value} has no FIRE_RATE. The game divides by it to size its store of shots in flight, '
                    'so without one that size comes out as nonsense. Every weapon the game ships has one.')
        rate = first_value(rate)
        if rate is not None and rate.kind == 'num' and is_decimal(rate):
            r = float(rate.value)
            if r <= 0:
                problem(out, 'K3', 'weapons.json', rate.line, name.value,  # rule:K3
                        f'{name.value}: FIRE_RATE {rate.value} isn\'t above 0, so the time between shots (1 / '
                        'FIRE_RATE) is endless or below 0. FIRE_RATE is shots per second.')
            elif beam is None and 1 / r > 60:
                problem(out, 'K3', 'weapons.json', rate.line, name.value,  # rule:K3
                        f'{name.value}: FIRE_RATE is shots per second, so {rate.value} fires once every '
                        + (f'{int(1 / r + 0.5)} seconds' if 1 / r < 1e9 else 'billion seconds or more') +
                        '. Beams keep a tiny FIRE_RATE; a weapon that isn\'t a beam '
                        'needs a real one, such as 0.25 for a shot every 4 seconds.', severity='note')
        if beam is not None:
            vel = game_find(fields, 'VELOCITY')
            if vel:
                problem(out, 'K3', 'weapons.json', vel[0].line, name.value,  # rule:K3
                        f'{name.value}: a beam ignores VELOCITY; its speed comes from BEAM\'s TIME_TO_MAX_RANGE.',
                        severity='note')
            mass = game_find(fields, 'MASS')
            if mass and mass[1] is not None and game_find(mass[1], 'ammo'):
                problem(out, 'K3', 'weapons.json', mass[0].line, name.value,  # rule:K3
                        f'{name.value} is a beam with MASS ammo. No beam the game ships has ammo; check it\'s what '
                        'you meant.', severity='note')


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


def check(weapons_text=None, rows_text=None, dll=None, sounds_text=None, soils_text=None):
    """The problems, in the order the page shows them, and a summary."""
    out = []
    names = {'sounds': sound_names(sounds_text, out) if sounds_text is not None else None,
             'soils': (soil_names(soils_text, out) if soils_text is not None else None) or FIELDS['soils']}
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
            if root.kind == 'list' and len(root.value) == 1 and root.value[0].kind == 'list' and \
                    game_find(root.value[0], 'BALLISTICS'):
                check_fields(root.value[0], good, defs, out, names)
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
    parser.add_argument('--sounds', type=Path, help='sounds.zrd.json from unzbd, to check sound names')
    parser.add_argument('--soils', type=Path, help='soils.zrd.json from unzbd, when a mod changes the ground types')
    parser.add_argument('--json', action='store_true', help='print the problems as JSON')
    args = parser.parse_args(argv)
    if not (args.weapons or args.rows):
        parser.error('give weapons.json, --rows, or both')
    try:
        problems, summary = check(read_text(args.weapons) if args.weapons else None,
                                  read_text(args.rows) if args.rows else None,
                                  args.msg_dll.read_bytes() if args.msg_dll else None,
                                  read_text(args.sounds) if args.sounds else None,
                                  read_text(args.soils) if args.soils else None)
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
