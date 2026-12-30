#!/usr/bin/env python3
"""Checks a world's gamez files (mech3ax's unzbd output of a gamez.zbd: metadata.json, textures.json, materials.json,
models.json and nodes.json, or the zip unzbd writes), its anim files (unzbd's output of the same world's anim.zbd)
beside them, and weapons.json against both, and says what is wrong, where, and what it does in the game.

    check_gamez.py gamez.zip [anim.zip] [weapons.json] [--json]
    check_gamez.py folder/ [--json]        (a folder holding any of those, or their files in folders)

web/gamez-check.js is the same check for the browser; test_gamez_check.py holds the two to the same output, and each
rule's report line carries a `rule:` tag both sides share. What the rules rest on: docs/gamez.md (the free chain),
docs/render.md (which nodes are drawn), docs/anim.md (the anim fixup pass), src/upgrades/json/gamez_json.cpp and src/gamez/zclass/cls_mechlib_json.cpp
(what the game's own JSON reader takes). Standard library only.
"""
import argparse
import json
import re
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FILES = ('metadata.json', 'textures.json', 'materials.json', 'models.json', 'nodes.json')
MAX_EACH = 50  # problems of one rule in one file shown; the rest counted


def load_table():
    """The table shared with the page: the JSON between /*GAMEZ*/ and /*END*/ in web/gamez-check.js."""
    js = (HERE / 'web' / 'gamez-check.js').read_text()
    return json.loads(js[js.index('/*GAMEZ*/') + len('/*GAMEZ*/'):js.index('/*END*/')])


TABLE = load_table()


# ---- JSON ----

class JsonError(Exception):
    def __init__(self, line, column, what):
        super().__init__(what)
        self.line, self.column, self.what = line, column, what


def _no_constant(name):
    raise ValueError(name)


def parse(text):
    """The file's value, or a JsonError where it first goes wrong (json_error's place, the same on the page)."""
    try:
        return json.loads(text, parse_constant=_no_constant)
    except ValueError:
        raise json_error(text) from None


NUMBER = re.compile(r'-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?')


def json_error(text):
    """Where the text stops being JSON, and why, in plain words."""
    pos, line, line_start, n = 0, 1, 0, len(text)

    def fail(what, at=None):
        return JsonError(line, (pos if at is None else at) - line_start + 1, what)

    def skip():
        nonlocal pos, line, line_start
        while pos < n and text[pos] in ' \t\r\n':
            if text[pos] == '\n':
                line, line_start = line + 1, pos + 1
            pos += 1

    def string():
        nonlocal pos
        start = pos
        pos += 1
        while True:
            if pos >= n or text[pos] == '\n':
                raise fail('a string isn\'t closed: a " is missing', start)
            c = text[pos]
            if c == '"':
                pos += 1
                return
            if c == '\\':
                e = text[pos + 1:pos + 2]
                if e and e in '"\\/bfnrt':
                    pos += 2
                elif e == 'u' and re.fullmatch(r'[0-9a-fA-F]{4}', text[pos + 2:pos + 6]):
                    pos += 6
                else:
                    raise fail('a bad \\ escape in a string')
                continue
            if ord(c) < 0x20:
                raise fail('a control character inside a string')
            pos += 1

    def value():
        nonlocal pos
        skip()
        if pos >= n:
            raise fail('the file ends where a value should be')
        c = text[pos]
        if c in '[{':
            close = ']' if c == '[' else '}'
            pos += 1
            skip()
            if pos < n and text[pos] == close:
                pos += 1
                return
            while True:
                if c == '{':
                    skip()
                    if pos >= n:
                        raise fail('the file ends inside a { }: a } is missing')
                    if text[pos] != '"':
                        raise fail('a name here must be in " quotes')
                    string()
                    skip()
                    if pos >= n or text[pos] != ':':
                        raise fail('expected : here, after the name')
                    pos += 1
                value()
                skip()
                if pos >= n:
                    raise fail(f'the file ends inside a {c} {close}: a {close} is missing')
                if text[pos] == ',':
                    pos += 1
                    skip()
                    if pos < n and text[pos] == close:
                        raise fail(f'a comma right before {close}: delete the comma')
                    continue
                if text[pos] == close:
                    pos += 1
                    return
                raise fail(f'expected , or {close} here: a comma may be missing')
        if c == '"':
            string()
            return
        m = NUMBER.match(text, pos)
        if m and m.end() > pos:
            pos = m.end()
            return
        for word in ('true', 'false', 'null'):
            if text.startswith(word, pos):
                pos += len(word)
                return
        raise fail(f'unexpected {c!r}' if c.isprintable() else 'an unexpected character')

    if text.startswith('﻿'):
        text = text[1:]
        n = len(text)
    value()
    skip()
    if pos < n:
        return fail('more text after the end: a bracket may be doubled')
    return JsonError(None, None, 'something the game\'s JSON reader refuses')


TOKEN = re.compile(r'"(?:[^"\\\n]|\\.)*"|[\[\]{}]|\n')


def item_lines(text):
    """The line each item of the file's top list starts on."""
    lines, depth, line = [], 0, 1
    for m in TOKEN.finditer(text):
        t = m.group()
        if t == '\n':
            line += 1
        elif t in '[{':
            if depth == 1:
                lines.append(line)
            depth += 1
        elif t in ']}':
            depth -= 1
        elif depth == 1:
            lines.append(line)
    return lines


def whole_scan(text):
    """Each decimal written where the table's whole-number keys are: (line, key, the number as written)."""
    keys = '|'.join(re.escape(k) for k in TABLE['whole'] + TABLE['whole_lists'])
    found = []
    newlines = [m.start() for m in re.finditer('\n', text)]

    def line_at(at):
        lo, hi = 0, len(newlines)
        while lo < hi:
            mid = (lo + hi) // 2
            if newlines[mid] < at:
                lo = mid + 1
            else:
                hi = mid
        return lo + 1

    for m in re.finditer(r'"(' + keys + r')"\s*:\s*(\[[^\[\]{}"]*\]|-?[0-9][0-9.eE+-]*)', text):
        body = m.group(2)
        for t in re.finditer(r'-?[0-9][0-9.eE+-]*', body):
            if re.search('[.eE]', t.group()):
                found.append((line_at(m.start(2) + t.start()), m.group(1), t.group()))
    return found


# ---- the checks ----

def problem(out, code, file, line, where, text, severity='error'):
    out.append({'code': code, 'file': file, 'line': line, 'where': where, 'text': text, 'severity': severity})


def plural(n, one, many):
    return one if n == 1 else many


def is_int(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and v == int(v)


def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def show(v):
    """A JSON value as the person wrote it, near enough: whole numbers without .0."""
    if isinstance(v, bool):
        return 'true' if v else 'false'
    if is_num(v):
        return str(int(v)) if v == int(v) and abs(v) < 1e15 else repr(float(v))
    if v is None:
        return 'null'
    if isinstance(v, str):
        return '"' + v + '"'
    return 'a list' if isinstance(v, list) else 'a { } block'


def node_class(n):
    d = n.get('data')
    if isinstance(d, str):
        return d
    if isinstance(d, dict) and len(d) == 1:
        return next(iter(d))
    return None


def texture_stem(name):
    """The name the game looks the texture up by once rezbd has written it (mech3ax's from_str_suffix)."""
    b = name[:20]
    if '.' in b:
        return b[:b.rindex('.')]
    return b[:19] if len(b) == 20 else b


def wanted_stem(name):
    return name[:name.rindex('.')] if '.' in name else name


def ascii_only(s):
    return all(ord(c) < 128 for c in s)


def check(files):
    """files: each of FILES to its text, or None when not given. The problems, in the order the page shows them,
    and a summary."""
    out = []
    summary = {}
    data, lines = {}, {}
    for name in FILES:
        text = files.get(name)
        if text is None:
            continue
        if text.startswith('﻿'):
            text = text[1:]
        try:
            data[name] = parse(text)
        except JsonError as e:
            problem(out, 'Z0', name, e.line, None,  # rule:Z0
                    f'{name} isn\'t valid JSON' + (f' at line {e.line}, column {e.column}' if e.line else '') +
                    f': {e.what}. rezbd won\'t take it, and nothing else in it was checked.')
            continue
        for line, key, tok in whole_scan(text):
            whole = re.fullmatch(r'-?[0-9]+\.0+', tok)
            problem(out, 'Z2', name, line, None,  # rule:Z2
                    f'{key} has {tok}, a decimal, where the game needs a whole number. rezbd won\'t take it: write '
                    + (f'{tok.split(".")[0]}.' if whole else 'a whole number.'))
        lines[name] = (lambda t=text: item_lines(t))

    cache = {}

    def at(name, i):
        if name not in cache:
            cache[name] = lines[name]()
        got = cache[name]
        return got[i] if i < len(got) else None

    def shape(name, i, where, what):
        problem(out, 'Z1', name, at(name, i) if i is not None else None, where,  # rule:Z1
                f'{where}: {what}. unzbd writes it that way, and rezbd won\'t take it otherwise; the rest of '
                f'{"it" if i is not None else "this file"} wasn\'t checked.')

    def top_list(name):
        v = data.get(name)
        if v is None:
            return None
        if not isinstance(v, list):
            shape(name, None, name, 'should be one [ ] list')
            return None
        return v

    meta = data.get('metadata.json')
    sizes = {}
    if meta is not None:
        if not isinstance(meta, dict):
            shape('metadata.json', None, 'metadata.json', 'should be one { } block')
        else:
            for key, lo, hi in TABLE['metadata']:
                v = meta.get(key)
                if not is_int(v) or not lo <= v <= hi:
                    problem(out, 'Z3', 'metadata.json', None, key,  # rule:Z3
                            f'metadata.json: {key} is {show(v) if key in meta else "missing"}; the game reads '
                            f'{lo} to {hi} there.')
                else:
                    sizes[key] = int(v)

    textures = top_list('textures.json')
    nt = None
    if textures is not None:
        nt = len(textures)
        summary['textures'] = nt
        if nt > TABLE['most_textures']:
            problem(out, 'A1', 'textures.json', None, None,  # rule:A1
                    f'textures.json has {nt} textures; the game takes at most {TABLE["most_textures"]}.')
        for i, t in enumerate(textures):
            name = t.get('name') if isinstance(t, dict) else None
            if not isinstance(name, str):
                shape('textures.json', i, f'texture {i}', 'should have a "name"')
                continue
            if not ascii_only(name):
                problem(out, 'T1', 'textures.json', at('textures.json', i), f'texture {i}',  # rule:T1
                        f'texture {i}: "{name}" has a letter outside plain ASCII (an accent, a curly quote); '
                        'rezbd won\'t take it.')
            elif texture_stem(name) != wanted_stem(name):
                problem(out, 'T1', 'textures.json', at('textures.json', i), f'texture {i}',  # rule:T1
                        f'texture {i}: "{name}" is too long. The file keeps {TABLE["texture_name"]} characters '
                        f'before the ".", so rezbd writes "{texture_stem(name)}" without a word, and the game looks '
                        'for a texture of that name.')
            mip = t.get('mip_index')
            if is_int(mip) and not -1 <= mip < nt:
                problem(out, 'X1', 'textures.json', at('textures.json', i), f'texture {i}',  # rule:X1
                        f'texture {i}: mip_index {show(mip)} is past the end of textures.json ({nt} textures, '
                        f'0 to {nt - 1}; -1 for none). rezbd stops with an error.')

    materials = top_list('materials.json')
    nm = None
    if materials is not None:
        nm = len(materials)
        summary['materials'] = nm
        size = sizes.get('material_array_size')
        if size is not None and nm >= size:
            problem(out, 'A1', 'materials.json', None, None,  # rule:A1
                    f'materials.json has {nm} materials, and metadata.json\'s material_array_size is {size}: raise '
                    f'it to {nm + 1} or more (the array keeps one slot free).')
        for i, m in enumerate(materials):
            where = f'material {i}'
            if not isinstance(m, dict) or len(m) != 1 or next(iter(m)) not in ('Textured', 'Colored'):
                shape('materials.json', i, where, 'should be one Textured or Colored block')
                continue
            kind, v = next(iter(m.items()))
            if not isinstance(v, dict):
                shape('materials.json', i, where, f'its {kind} should be a {{ }} block')
                continue
            if kind == 'Textured' and nt is not None:
                refs = [('texture_index', v.get('texture_index'))]
                cycle = v.get('cycle')
                if isinstance(cycle, dict) and isinstance(cycle.get('texture_indices'), list):
                    refs += [('cycle texture_indices', x) for x in cycle['texture_indices']]
                for key, x in refs:
                    if is_int(x) and not 0 <= x < nt:
                        problem(out, 'X1', 'materials.json', at('materials.json', i), where,  # rule:X1
                                f'{where}: {key} {show(x)} is past the end of textures.json ({nt} textures, 0 to '
                                f'{nt - 1}). rezbd stops with an error.')

    models = top_list('models.json')
    nmo = None
    if models is not None:
        nmo = len(models)
        summary['models'] = nmo
        size = sizes.get('model_array_size')
        if size is not None and nmo >= size:
            problem(out, 'A1', 'models.json', None, None,  # rule:A1
                    f'models.json has {nmo} models, and metadata.json\'s model_array_size is {size}: raise it to '
                    f'{nmo + 1} or more (the array keeps one slot free).')
        for i, mo in enumerate(models):
            where = f'model {i}'
            if not isinstance(mo, dict) or not all(isinstance(mo.get(k), list) for k in ('vertices', 'normals',
                                                                                          'polygons')):
                shape('models.json', i, where, 'should have "vertices", "normals" and "polygons" lists')
                continue
            nv, nn_ = len(mo['vertices']), len(mo['normals'])
            for p, poly in enumerate(mo['polygons']):
                pw_ = f'{where}, polygon {p}'
                vi = poly.get('vertex_indices') if isinstance(poly, dict) else None
                mats = poly.get('materials') if isinstance(poly, dict) else None
                if not isinstance(vi, list) or not isinstance(mats, list) or not mats or \
                        not isinstance(mats[0], dict):
                    shape('models.json', i, pw_, 'should have "vertex_indices" and "materials" lists')
                    break
                bad = [x for x in vi if is_int(x) and not 0 <= x < nv]
                if bad:
                    problem(out, 'X3', 'models.json', at('models.json', i), pw_,  # rule:X3
                            f'{pw_}: vertex_indices has {", ".join(show(x) for x in bad)}, but the model has {nv} '
                            f'{plural(nv, "vertex", "vertices")} (0 to {nv - 1}). rezbd writes it, and the game '
                            'reads a point that isn\'t the model\'s: the polygon is stretched to a wrong place, or '
                            'the game crashes.')
                ni = poly.get('normal_indices')
                if isinstance(ni, list):
                    bad = [x for x in ni if is_int(x) and not 0 <= x < nn_]
                    if bad:
                        problem(out, 'X3', 'models.json', at('models.json', i), pw_,  # rule:X3
                                f'{pw_}: normal_indices has {", ".join(show(x) for x in bad)}, but the model has '
                                f'{nn_} {plural(nn_, "normal", "normals")}. rezbd writes it, and the game lights the '
                                'polygon with a direction that isn\'t the model\'s, or crashes.')
                vc = poly.get('vertex_colors')
                if isinstance(vc, list) and len(vc) != len(vi):
                    problem(out, 'X6', 'models.json', at('models.json', i), pw_,  # rule:X6
                            f'{pw_}: {len(vc)} vertex_colors for {len(vi)} {plural(len(vi), "point", "points")} in '
                            'vertex_indices. rezbd only warns and writes it, and the game reads one color per '
                            'point, so every later polygon of this model is read out of step.')
                x = mats[0].get('material_index')
                if nm is not None and is_int(x) and not 0 <= x < nm:
                    problem(out, 'X2', 'models.json', at('models.json', i), pw_,  # rule:X2
                            f'{pw_}: material_index {show(x)} is past the end of materials.json ({nm} materials, '
                            f'0 to {nm - 1}). rezbd writes it, and the game takes an unused slot or memory past the '
                            'materials as its material: it draws wrong, or the game crashes.')

    nodes = top_list('nodes.json')
    if nodes is not None:
        check_nodes(nodes, nmo, sizes, out, at, shape, summary)
    check_anim(files, nodes, out, summary)

    # Each rule's problems in each file (the anim definitions count as one file): the first MAX_EACH, then a count
    # of the rest.
    kept, counts = [], {}
    for p in out:
        k = (group_of(p['file']), p['code'])
        counts[k] = counts.get(k, 0) + 1
        if counts[k] <= MAX_EACH:
            kept.append(p)
    for (file, code), n in counts.items():
        if n > MAX_EACH:
            problem(kept, 'Z9', file if file != ANIM_DEFS else ANIM_META, None, None,  # rule:Z9
                    f'{n - MAX_EACH} more {code} problems in {file} like those above, not shown.', severity='note')
    return kept, summary


ANIM_META, ANIM_DEFS = 'anim/metadata.json', 'the anim files'


def group_of(file):
    return ANIM_DEFS if file.startswith('anim/') and file != ANIM_META else file


# ---- anim.zbd beside its world (docs/anim.md, the fixup pass) ----

def line_of(text, needle, after=None):
    """The line `needle` is first on, past the first `after` when given; None when it isn't there."""
    start = 0
    if after is not None:
        start = text.find(after)
        if start < 0:
            return None
    at = text.find(needle, start)
    return None if at < 0 else text.count('\n', 0, at) + 1


def quoted(s):
    return json.dumps(s, ensure_ascii=False)


def anim_shape(d):
    """What's wrong with a definition's shape for these checks, or None."""
    if not isinstance(d, dict):
        return 'should be one { } block'
    for k in ('name', 'anim_name', 'anim_root_name'):
        if not isinstance(d.get(k), str):
            return f'should have a "{k}"'
    for k in TABLE['anim_ref_lists']:
        v = d.get(k)
        if v is not None and not (isinstance(v, list) and all(isinstance(x, dict) and isinstance(x.get('name'), str)
                                                              for x in v)):
            return f'its "{k}" should be null or a list of {{ }} blocks, each with a "name"'
    v = d.get('activ_prereqs')
    if v is not None and not (isinstance(v, list) and all(
            isinstance(x, dict) and len(x) == 1 and isinstance(next(iter(x.values())), dict) and
            isinstance(next(iter(x.values())).get('name'), str) for x in v)):
        return 'its "activ_prereqs" should be null or a list of one-key { } blocks, each with a "name"'
    return None


def anim_events(d):
    """Each event of the definition, as (kind, its fields)."""
    seqs = [d.get('reset_state')] + (d.get('sequences') if isinstance(d.get('sequences'), list) else [])
    for s in seqs:
        evs = s.get('events') if isinstance(s, dict) else None
        for ev in evs if isinstance(evs, list) else []:
            data = ev.get('data') if isinstance(ev, dict) else None
            if isinstance(data, dict) and len(data) == 1:
                kind, v = next(iter(data.items()))
                yield kind, v if isinstance(v, dict) else {}


def weapon_names(w):
    """From weapons.json: (weapon, key, name) for each animation name and node name a weapon gives, in file order."""
    top = w[0] if isinstance(w, list) and len(w) == 1 and isinstance(w[0], list) else w
    if not isinstance(top, list) or 'BALLISTICS' not in top:
        return None
    k = top.index('BALLISTICS')
    b = top[k + 1] if k + 1 < len(top) and isinstance(top[k + 1], list) else []
    keys = set(TABLE['weapon_anims']) | set(TABLE['weapon_nodes'])
    found = []

    def strings(v):
        return [x for x in v if isinstance(x, str)] if isinstance(v, list) else []

    def walk(v, weapon):
        for j, x in enumerate(v):
            if isinstance(x, str) and x in keys and j + 1 < len(v) and isinstance(v[j + 1], list):
                if x == 'DAMAGE_ANIM_ON_HEALTH':
                    for pair in v[j + 1]:
                        found.extend((weapon, x, s) for s in strings(pair))
                elif strings(v[j + 1])[:1]:
                    found.append((weapon, x, strings(v[j + 1])[0]))
            elif isinstance(x, list):
                walk(x, weapon)

    for i in range(len(b) - 1):
        if isinstance(b[i], str) and isinstance(b[i + 1], list):
            walk(b[i + 1], b[i])
    return found


def check_anim(files, nodes, out, summary):
    n_anim, n_node = TABLE['anim_name'], TABLE['node_name']
    world, by_name = None, {}
    if isinstance(nodes, list):
        world = set()
        for i, n in enumerate(nodes):
            if isinstance(n, dict) and isinstance(n.get('name'), str) and node_class(n) not in (None, 'Empty'):
                world.add(n['name'][:n_node])
                by_name.setdefault(n['name'][:n_node], []).append(i)

    under = {}

    def subtree(name):
        """Every name at or under a world node of that name (0x4f9d60 searches a node and its children)."""
        if name not in under:
            got, todo, seen = {name}, list(by_name.get(name, [])), set()
            while todo:
                i = todo.pop()
                if i in seen or not 0 <= i < len(nodes) or not isinstance(nodes[i], dict) or \
                        not isinstance(nodes[i].get('name'), str):
                    continue
                seen.add(i)
                got.add(nodes[i]['name'][:n_node])
                kids = nodes[i].get('child_indices')
                todo.extend(int(c) for c in (kids if isinstance(kids, list) else []) if is_int(c))
            under[name] = got
        return under[name]

    anim_names, made = None, set()
    meta_text = files.get(ANIM_META)
    if meta_text is not None:
        meta_text = meta_text.lstrip('﻿')
        try:
            meta = parse(meta_text)
        except JsonError as e:
            meta = None
            problem(out, 'Z0', ANIM_META, e.line, None,  # rule:Z0
                    f'{ANIM_META} isn\'t valid JSON' + (f' at line {e.line}, column {e.column}' if e.line else '') +
                    f': {e.what}. rezbd won\'t take it, and the animations weren\'t checked.')
        listed = meta.get('anim_def_names') if isinstance(meta, dict) else None
        if meta is not None and not (isinstance(listed, list) and all(isinstance(x, str) for x in listed)):
            problem(out, 'Z1', ANIM_META, None, ANIM_META,  # rule:Z1
                    f'{ANIM_META}: its "anim_def_names" should be a list of names. unzbd writes it that way, and rezbd '
                    'won\'t take it otherwise; the animations weren\'t checked.')
            listed = None
        if listed is not None:
            summary['animations'] = len(listed)
            defs = []
            for name in listed:
                key = f'anim/{name}.json'
                text = files.get(key)
                if text is None:
                    problem(out, 'D1', ANIM_META, line_of(meta_text, quoted(name), '"anim_def_names"'), name,  # rule:D1
                            f'"{name}" is in anim_def_names, but there\'s no {name}.json beside it. rezbd stops with '
                            'an error.')
                    continue
                text = text.lstrip('﻿')
                try:
                    d = parse(text)
                except JsonError as e:
                    problem(out, 'Z0', key, e.line, name,  # rule:Z0
                            f'{name}.json isn\'t valid JSON' + (f' at line {e.line}, column {e.column}' if e.line
                                                                 else '') +
                            f': {e.what}. rezbd won\'t take it, and nothing else in it was checked.')
                    continue
                why = anim_shape(d)
                if why:
                    problem(out, 'Z1', key, None, name,  # rule:Z1
                            f'{name}.json {why}. unzbd writes it that way, and rezbd won\'t take it otherwise; the '
                            'rest of it wasn\'t checked.')
                    continue
                defs.append((key, name, d, text))
            scripts = meta.get('script_names')
            scripts = [x for x in scripts if isinstance(x, str)] if isinstance(scripts, list) else []
            for name in scripts:
                if f'anim/{name}.json' not in files:
                    problem(out, 'D1', ANIM_META, line_of(meta_text, quoted(name), '"script_names"'), name,  # rule:D1
                            f'"{name}" is in script_names, but there\'s no {name}.json beside it. rezbd stops with an '
                            'error.')
            wanted = {f'anim/{name}.json' for name in listed + scripts}
            for key in files:
                if key.startswith('anim/') and key != ANIM_META and key not in wanted:
                    stem = key[5:-5]
                    problem(out, 'D2', key, None, stem,  # rule:D2
                            f'{stem}.json isn\'t in {ANIM_META}\'s anim_def_names (or script_names), so rezbd leaves it '
                            f'out: nothing in it reaches the game. Add "{stem}" to the list to use it.', severity='warning')
            anim_names = {d['anim_name'][:n_anim] for _, _, d, _ in defs}

            for key, name, d, text in defs:
                # Names: rezbd keeps 31 characters of each (mech3ax's from_str_padded), and stops at non-ASCII ones.
                names = [('its node name', d['name'], '"name"'), ('anim_name', d['anim_name'], '"anim_name"'),
                         ('anim_root_name', d['anim_root_name'], '"anim_root_name"')]
                for lk in TABLE['anim_ref_lists']:
                    names += [(f'a name in {lk}', x['name'], f'"{lk}"') for x in d.get(lk) or []]
                names += [('an activation prerequisite', next(iter(x.values()))['name'], '"activ_prereqs"')
                          for x in d.get('activ_prereqs') or []]
                names += [('a CallObjectConnector', v['name'], '"CallObjectConnector"')
                          for kind, v in anim_events(d) if kind == 'CallObjectConnector' and isinstance(v.get('name'),
                                                                                                         str)]
                told = set()
                for what, s, after in names:
                    if s in told:
                        continue
                    told.add(s)
                    line = line_of(text, quoted(s), after)
                    if not ascii_only(s):
                        problem(out, 'T1', key, line, name,  # rule:T1
                                f'{name}: {what}, "{s}", has a letter outside plain ASCII (an accent, a curly quote); '
                                'rezbd won\'t take it.')
                    elif len(s) > n_anim:
                        problem(out, 'T1', key, line, name,  # rule:T1
                                f'{name}: {what}, "{s}", is {len(s)} characters, and the file keeps {n_anim}: rezbd '
                                f'writes "{s[:n_anim]}" without a word, and the game looks for that name.',
                                severity='warning')

                # A connector is started by the name of the animation it draws (0x506290); none of that name, none
                # is drawn.
                for kind, v in anim_events(d):
                    s = v.get('name')
                    if kind == 'CallObjectConnector' and isinstance(s, str) and s[:n_anim] not in anim_names:
                        problem(out, 'D5', key, line_of(text, quoted(s), '"CallObjectConnector"'), name,  # rule:D5
                                f'{name}: a CallObjectConnector starts "{s}", and no animation in these files has '
                                'that anim_name. The game finds none, so the connector is never drawn.',
                                severity='warning')

            # The pairing (docs/anim.md, Fixup pass): each definition's node, root and object and node names are
            # looked up in the world as the mission loads; the lights and sound nodes a definition makes join the
            # world under their names. The first name the game can't find ends the load.
            if world is not None:
                for key, name, d, text in defs:
                    def known(s):
                        return s[:n_anim] in world or s[:n_anim] in made

                    if not known(d['name']):
                        problem(out, 'P1', key, line_of(text, quoted(d['name']), '"name"'), name,  # rule:P1
                                f'{name}: its node, "{d["name"]}", isn\'t a node in this world\'s nodes.json. The '
                                'game looks each animation\'s node up as the mission loads, stops reading the '
                                'animations at the first it can\'t find, and the mission crashes as it starts. An '
                                'anim.zbd only works beside the gamez.zbd it was made for: check both from the same '
                                'world.')
                    if not known(d['anim_root_name']):
                        problem(out, 'P2', key, line_of(text, quoted(d['anim_root_name']), '"anim_root_name"'),  # rule:P2
                                name,
                                f'{name}: its anim_root_name, "{d["anim_root_name"]}", isn\'t a node in this world. '
                                'The game stops reading the animations there, and the mission crashes as it starts.')
                    for lk in TABLE['anim_made_lists']:
                        made |= {x['name'][:n_anim] for x in d.get(lk) or []}
                    for lk in TABLE['anim_found_lists']:
                        for x in d.get(lk) or []:
                            if not known(x['name']):
                                problem(out, 'P2', key, line_of(text, quoted(x['name']), f'"{lk}"'),  # rule:P2
                                        name,
                                        f'{name}: "{x["name"]}" in its {lk} isn\'t a node in this world. The game '
                                        'stops reading the animations there, and the mission crashes as it starts.')
                    last = None
                    for x in d.get('activ_prereqs') or []:
                        kind, v = next(iter(x.items()))
                        if kind == 'Animation':
                            continue
                        s = v['name'][:n_anim]
                        ok = s in subtree(last) if last is not None else known(s)
                        if not ok:
                            under_last = f' under "{last}" (the node the prerequisite before it found)' if last else ''
                            problem(out, 'P3', key, line_of(text, quoted(v['name']), '"activ_prereqs"'),  # rule:P3
                                    name,
                                    f'{name}: its activation prerequisite names the node "{v["name"]}", which isn\'t '
                                    f'in this world{under_last}. The game drops every activation prerequisite of this '
                                    'animation, so it runs without waiting for any of them.', severity='warning')
                            break
                        last = s if kind == 'Parent' else None

    # A weapon's animations are found by anim_name in the mission's anim.zbd (0x50b450), its MODEL among the world's
    # nodes; weapons.zrd is shared by every world, so each world's files need them all.
    wtext = files.get('weapons.json')
    if wtext is not None and (anim_names is not None or world is not None):
        wtext = wtext.lstrip('﻿')
        try:
            names = weapon_names(parse(wtext))
        except JsonError:
            names = None
        if names is None:
            problem(out, 'W0', 'weapons.json', None, None,  # rule:W0
                    'weapons.json isn\'t a weapons list this can read (check it with the weapons check), so its '
                    'animations and models weren\'t checked against this world.', severity='note')
            return
        missing = {}
        for weapon, k, s in names:
            is_node = k in TABLE['weapon_nodes']
            if is_node and world is not None and s[:n_node] not in world and s[:n_anim] not in made:
                missing.setdefault(('W2', s), []).append(f'{k} of {weapon}')
            elif not is_node and anim_names is not None and s[:n_anim] not in anim_names:
                missing.setdefault(('W1', s), []).append(f'{k} of {weapon}')
        for (code, s), uses in missing.items():
            line = line_of(wtext, quoted(s))
            if code == 'W1':
                problem(out, 'W1', 'weapons.json', line, s,  # rule:W1
                        f'"{s}" ({", ".join(uses)}) isn\'t the anim_name of any animation in this world\'s anim files. '
                        'The game finds none of that name, so none plays.', severity='warning')
            else:
                problem(out, 'W2', 'weapons.json', line, s,  # rule:W2
                        f'"{s}" ({", ".join(uses)}) isn\'t a node in this world\'s nodes.json. The game finds no '
                        'model of that name, so the shot has nothing to draw.', severity='warning')


def check_nodes(nodes, nmo, sizes, out, at, shape, summary):
    nn = len(nodes)
    summary['nodes'] = nn
    size = sizes.get('node_array_size')
    if size is not None and nn > size:
        problem(out, 'A1', 'nodes.json', None, None,  # rule:A1
                f'nodes.json has {nn} nodes, and metadata.json\'s node_array_size is {size}: raise it to {nn} or '
                'more.')
    good = []
    for i, n in enumerate(nodes):
        cls = node_class(n) if isinstance(n, dict) else None
        ok = cls is not None and isinstance(n.get('name'), str) and \
            all(isinstance(n.get(k), list) for k in ('parent_indices', 'child_indices'))
        good.append(ok)
        if not ok:
            shape('nodes.json', i, f'node {i}', 'should have a "name", "parent_indices", "child_indices" and one '
                  'node class in "data"')

    def who(i):
        return f'node {i} ({nodes[i]["name"]})' if good[i] else f'node {i}'

    def live(i):
        return good[i] and node_class(nodes[i]) != 'Empty'

    world = next((i for i in range(nn) if good[i] and node_class(nodes[i]) == 'World'), None)
    in_partition = set()
    for i, n in enumerate(nodes):
        if not good[i]:
            continue
        name, cls = n['name'], node_class(n)
        line = at('nodes.json', i)
        if not ascii_only(name):
            problem(out, 'T1', 'nodes.json', line, who(i),  # rule:T1
                    f'{who(i)}: the name has a letter outside plain ASCII (an accent, a curly quote); rezbd won\'t '
                    'take it.')
        elif len(name) > TABLE['node_name']:
            problem(out, 'T1', 'nodes.json', line, who(i),  # rule:T1
                    f'{who(i)}: the name is {len(name)} characters, and the file keeps {TABLE["node_name"]}: rezbd '
                    f'writes "{name[:TABLE["node_name"]]}" without a word, so a script or animation that names it '
                    'won\'t find it.')
        if cls == 'Empty':
            if len(n['parent_indices']) != 1:
                problem(out, 'L6', 'nodes.json', line, who(i),  # rule:L6
                        f'{who(i)} is a free slot (Empty), and its parent_indices holds the next free slot: it needs '
                        f'exactly one number, and has {len(n["parent_indices"])}. rezbd stops with an error.')
            continue
        model = n.get('model_index')
        if nmo is not None and is_int(model) and not -1 <= model < nmo:
            problem(out, 'X4', 'nodes.json', line, who(i),  # rule:X4
                    f'{who(i)}: model_index {show(model)} is past the end of models.json ({nmo} models, 0 to '
                    f'{nmo - 1}; -1 for none). rezbd writes it, and the game takes memory past the models as its '
                    'model: it draws garbage, or crashes.')
        refs = [('parent_indices', x) for x in n['parent_indices']] + \
               [('child_indices', x) for x in n['child_indices']]
        data = n['data'][cls] if isinstance(n['data'], dict) else None
        if isinstance(data, dict):
            for key in TABLE['node_lists'].get(cls, []):
                v = data.get(key)
                if isinstance(v, list):
                    refs += [(key, x) for x in v]
            for key in TABLE['node_fields'].get(cls, []):
                v = data.get(key)
                if is_int(v) and v != -1:
                    refs.append((key, v))
            if cls == 'World' and isinstance(data.get('partitions'), list):
                for row in data['partitions']:
                    for cell in (row if isinstance(row, list) else [row]):
                        got = cell.get('node_indices') if isinstance(cell, dict) else None
                        if isinstance(got, list):
                            for x in got:
                                refs.append(('a partition\'s node_indices', x))
                                if is_int(x):
                                    in_partition.add(int(x))
        for key, x in refs:
            if not is_int(x):
                continue
            x = int(x)
            if not 0 <= x < nn:
                problem(out, 'X5', 'nodes.json', line, who(i),  # rule:X5
                        f'{who(i)}: {key} has {x}, but nodes.json has {nn} nodes (0 to {nn - 1}). rezbd writes it, '
                        'and the game follows it into memory past the nodes, and crashes.')
            elif good[x] and not live(x):
                problem(out, 'L5', 'nodes.json', line, who(i),  # rule:L5
                        f'{who(i)}: {key} has {x}, which is {who(x)}, a free slot (Empty). The game hands free slots '
                        'out to new objects in play, so this link ends up pointing at something else: make it a '
                        'real node, or take the link out.')

    # The links, both ways: a child lists its parent, a parent its child; the world holds its children in its
    # child list or its partitions (docs/render.md: those are what it draws).
    for i, n in enumerate(nodes):
        if not live(i):
            continue
        for p in n['parent_indices']:
            if not is_int(p) or not 0 <= p < nn or not live(int(p)):
                continue
            p = int(p)
            if i in nodes[p]['child_indices'] or (p == world and i in in_partition):
                continue
            where = 'child_indices or any of its partitions' if p == world else 'child_indices'
            problem(out, 'L2', 'nodes.json', at('nodes.json', i), who(i),  # rule:L2
                    f'{who(i)} names {who(p)} as its parent, but {who(p)}\'s {where} doesn\'t list it. The game '
                    'draws and updates the world by going down those lists, so this node is never reached: it '
                    f'isn\'t drawn. Add {i} to {who(p)}\'s child_indices.')
        for c in n['child_indices']:
            if not is_int(c) or not 0 <= c < nn or not live(int(c)):
                continue
            c = int(c)
            if i not in nodes[c]['parent_indices']:
                problem(out, 'L1', 'nodes.json', at('nodes.json', i), who(i),  # rule:L1
                        f'{who(i)} lists {who(c)} as a child, but {who(c)}\'s parent_indices doesn\'t name it. Each '
                        'link is written in both nodes, and every link in the game\'s own worlds is: '
                        f'add {i} to {who(c)}\'s parent_indices, or take {c} out of this child list.')
    if world is not None:
        for x in sorted(in_partition):
            if 0 <= x < nn and live(x) and world not in nodes[x]['parent_indices']:
                problem(out, 'L4', 'nodes.json', at('nodes.json', world), who(world),  # rule:L4
                        f'{who(world)}: a partition lists {who(x)}, whose parent_indices doesn\'t name the world. '
                        'Partitions hold the world\'s own children, so this node is drawn as one while it belongs '
                        f'to another: add {world} to its parent_indices, or take it out of the partition.')

    # The free chain (docs/gamez.md, Adding nodes): from node_last_free through each free slot's parent_indices, then
    # every slot past the list. The game takes slots off it without looking at them.
    if 'node_last_free' not in sizes:
        return
    head, end = sizes['node_last_free'], TABLE['chain_end']
    if head == -1:
        head = nn  # rezbd writes the list's length
    size = sizes.get('node_array_size')
    i, seen, came = head, set(), None
    on_chain = set()
    while True:
        if i == end:
            break
        if i >= nn or i < 0:
            if size is not None and not 0 <= i < size:
                pointer = (f'the free slot {who(came)}\'s parent_indices' if came is not None
                           else 'metadata.json\'s node_last_free')
                problem(out, 'C3', 'nodes.json' if came is not None else 'metadata.json',  # rule:C3
                        at('nodes.json', came) if came is not None else None,
                        who(came) if came is not None else 'node_last_free',
                        f'{pointer[0].upper() + pointer[1:]} points to slot {i}, past the node array ({size} slots). '
                        'The game takes free slots from that chain without checking them, so the first new object '
                        f'in play past the last free slot crashes it. Set it to {nn}, the number of nodes in '
                        'nodes.json.')
            break
        if i in seen:
            problem(out, 'C2', 'nodes.json', at('nodes.json', came), who(came),  # rule:C2
                    f'The chain of free slots loops: {who(came)}\'s parent_indices points back to {who(i)}. Once '
                    'the game has handed both out it hands the same slots out again, wiping objects still in play. '
                    f'Set it to {nn}, the number of nodes in nodes.json.')
            break
        if not good[i]:
            break
        seen.add(i)
        if live(i):
            pointer = (f'the free slot {who(came)}\'s parent_indices' if came is not None
                       else 'metadata.json\'s node_last_free')
            fix = (f'set that parent_indices to [{nn}]' if came is not None
                   else f'set node_last_free to {nn} (or -1)')
            problem(out, 'C1', 'nodes.json', at('nodes.json', i), who(i),  # rule:C1
                    f'{who(i)} is in use, but the chain of free slots reaches it ({pointer} points to it). The '
                    'game takes free slots from that chain without looking at them: the new object it makes in play '
                    'wipes this node while it\'s still in the world, and the next one follows its data as if it '
                    f'were a free slot. Missions on this world crash while loading or soon after. To fix it, {fix}, '
                    'the number of nodes in nodes.json: the chain then goes on past the end of your list.')
            break
        on_chain.add(i)
        came, i = i, nodes[i]['parent_indices'][0] if len(nodes[i]['parent_indices']) == 1 else end
        if not is_int(i):
            break
        i = int(i)
    loose = [k for k in range(nn) if good[k] and node_class(nodes[k]) == 'Empty' and k not in on_chain]
    if loose:
        isnt = plural(len(loose), 'slot isn\'t', 'slots aren\'t')
        problem(out, 'C4', 'nodes.json', at('nodes.json', loose[0]), who(loose[0]),  # rule:C4
                f'{len(loose)} free {isnt} on the chain of free slots '
                f'(the first: {who(loose[0])}), so the game never uses {plural(len(loose), "it", "them")}. Harmless, '
                'but the world has that many fewer slots for new objects in play.', severity='note')


# ---- files ----

WEAPONS = ('weapons.json', 'weapons.zrd.json')


def classify(entries):
    """(path, text) pairs, from zips and folders, into the files check() takes. A folder whose metadata.json has
    anim_def_names is an anim export: its .json files go in as anim/<name>; any other folder gives the five gamez
    files by name; weapons.json (or weapons.zrd.json, as unzbd names it) is taken from anywhere. The first copy of
    each wins, and a second anim export is left out whole."""
    groups, order = {}, []
    for path, text in entries:
        path = path.replace('\\', '/')
        folder, _, base = path.rpartition('/')
        if folder not in groups:
            groups[folder] = []
            order.append(folder)
        groups[folder].append((base, text.lstrip('\ufeff')))
    files = {}
    for folder in order:
        group = groups[folder]
        meta = next((t for b, t in group if b.lower() == 'metadata.json'), None)
        is_anim = meta is not None and '"anim_def_names"' in meta
        if is_anim and ANIM_META in files:
            continue
        for base, text in group:
            low = base.lower()
            if low in WEAPONS:
                files.setdefault('weapons.json', text)
            elif is_anim and low.endswith('.json'):
                files.setdefault(ANIM_META if low == 'metadata.json' else 'anim/' + base, text)
            elif not is_anim and low in FILES:
                files.setdefault(low, text)
    return files


def read_entries(path, prefix=''):
    """Every .json in a folder (and in zips inside it) or a zip, as (path, text), in name order."""
    found = []
    if path.is_dir():
        for p in sorted(path.rglob('*')):
            rel = prefix + p.relative_to(path).as_posix()
            if p.is_file() and p.suffix.lower() == '.json':
                found.append((rel, p.read_bytes().decode('utf-8', 'replace')))
            elif p.is_file() and p.suffix.lower() == '.zip':
                found += read_entries(p, rel + '/')
    elif path.suffix.lower() == '.json':
        found.append((prefix + path.name, path.read_bytes().decode('utf-8', 'replace')))
    else:
        with zipfile.ZipFile(path) as z:
            for info in z.infolist():
                if info.filename.lower().endswith('.json'):
                    found.append((prefix + info.filename, z.read(info).decode('utf-8', 'replace')))
    return found


def read_files(*paths):
    entries = []
    for path in paths:
        path = Path(path)
        entries += read_entries(path, path.name + '/' if path.is_file() and path.suffix.lower() == '.zip' else '')
    return classify(entries)


def main(argv=None):
    parser = argparse.ArgumentParser(description='Checks a world\'s gamez and anim files from unzbd, and weapons.json '
                                                 'against them.')
    parser.add_argument('paths', type=Path, nargs='+',
                        help='the zips unzbd wrote for a world\'s gamez.zbd and anim.zbd, folders of their files, '
                             'weapons.json')
    parser.add_argument('--json', action='store_true', help='print the problems as JSON')
    args = parser.parse_args(argv)
    try:
        files = read_files(*args.paths)
    except (OSError, zipfile.BadZipFile) as e:
        print(f'refused: {e}', file=sys.stderr)
        return 2
    problems, summary = check(files)
    for name in FILES + (ANIM_META,):
        if name not in files:
            problems.insert(0, {'code': 'Z0', 'file': name, 'line': None, 'where': None, 'severity': 'note',
                                'text': f'{name} wasn\'t given, so the rules that need it weren\'t checked.'})
    if args.json:
        print(json.dumps({'problems': problems, 'summary': summary}, indent=1))
    else:
        for p in problems:
            where = p['file'] + (f' line {p["line"]}' if p['line'] else '')
            print(f'{p["severity"]} {p["code"]} {where}: {p["text"]}')
        errors = sum(p['severity'] == 'error' for p in problems)
        warnings = sum(p['severity'] == 'warning' for p in problems)
        print(f'{errors} {plural(errors, "problem", "problems")}, {warnings} {plural(warnings, "warning", "warnings")}; '
              + ', '.join(f'{v} {k}' for k, v in summary.items()))
    return 1 if any(p['severity'] == 'error' for p in problems) else 0


if __name__ == '__main__':
    sys.exit(main())
