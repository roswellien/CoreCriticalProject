#!/usr/bin/env python3
"""Moves a node in a mech's model (mechlib.zbd, as mech3ax's unzbd writes it) for mech replacement mods: an elbow, a
knee, a foot's pivot, the torso's pivot or a firepoint, put where a new model needs it. The same move is made in the
mech's low-detail model. What the game does with a node's place is in docs/mechlib.md, "Moving a node".

    edit_mechlib.py mechlib.zip tree MECH
    edit_mechlib.py mechlib.zip -o out.zip move MECH NODE (--by X,Y,Z | --to X,Y,Z) [--pivot-only] [--dfn DFN]

A move is in the node's parent's frame, in meters (+x is the mech's right, +y up, -z forward). By default the node
moves with its model and everything under it. --pivot-only moves only the point it turns about: its model's vertices
and its children are moved back by the same amount, so nothing is seen to move. The output zip holds every file
rezbd needs, with the two models changed, and what-was-changed.txt. --dfn adds the mech's dfn_<mech>.zrd.json to the
check (its firepoints).

move_node (the operation) takes and changes the parsed model files and reads or writes nothing, so the page's
web/mechlib-edit.js is the same code in JavaScript, held to the same output by test_mechlib_edit.py. It checks
everything first and changes nothing when it refuses (EditError, in plain words). Standard library only.
"""
import argparse
import copy
import json
import math
import re
import struct
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check_mech  # noqa: E402

PARTS = ('hip', 'torso', 'head', 'larm', 'rarm', 'lhand', 'rhand', 'lthigh', 'rthigh', 'lcalf', 'rcalf', 'lfoot',
         'rfoot')
LEGS = (('lthigh', 'lcalf', 'lfoot'), ('rthigh', 'rcalf', 'rfoot'))
FAR = 100.0      # meters: no move or place beyond this
SHORT = 0.05     # meters: the shortest thigh or calf the knee's solve is given
STRETCH = 0.25   # a leg length changed by more than this share is warned about


class EditError(Exception):
    pass


def f32(v):
    """v as the files hold it, a 32-bit float."""
    return struct.unpack('<f', struct.pack('<f', v))[0]


def mm(v):
    """A number for the report, to the millimeter."""
    s = f'{math.floor(v * 1000 + 0.5) / 1000 + 0:.3f}'.rstrip('0').rstrip('.')
    return '0' if s in ('-0', '') else s


def place_text(p):
    return '(' + ', '.join(mm(v) for v in p) + ')'


def model_names(mech):
    return f'mech_{mech}.flt.json', f'mech_{mech}_1.flt.json'


def mechs_in(files):
    return sorted(m.group(1) for f in files for m in [re.fullmatch(r'mech_(.+)\.flt\.json', f)]
                  if m and not m.group(1).endswith('_1') and not m.group(1).endswith('_hud'))


# ---- a node's matrix (mech3ax's object_matrix: rows are the axes, the last row the place) ----

def transform_of(n):
    o = n['data'].get('Object3d')
    if o is None:
        raise EditError(f'{n["name"]} isn\'t an object (Object3d), so it has no place to move.')
    return o['transform']


def rows_of(n):
    """The node's 3x3 (rows) and its place: identity and zero for an Initial node."""
    t = transform_of(n)
    if t == 'Initial':
        return [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]], [0.0, 0.0, 0.0]
    if 'Matrix' in t:
        m = t['Matrix']
    elif t['RotateTranslateScale'].get('original'):
        m = t['RotateTranslateScale']['original']
    else:
        r = t['RotateTranslateScale']
        x, y, z = r['rotate']['x'], r['rotate']['y'], r['rotate']['z']
        sx, cx, sy, cy, sz, cz = math.sin(x), math.cos(x), math.sin(y), math.cos(y), math.sin(z), math.cos(z)
        s = r['scale']
        rows = [[sy * sx * sz + cy * cz, cx * sz, cy * sx * sz - sy * cz],
                [sy * sx * cz - cy * sz, cx * cz, cy * sx * cz + sy * sz],
                [sy * cx, -sx, cy * cx]]
        rows = [[v * k for v in row] for row, k in zip(rows, (s['x'], s['y'], s['z']))]
        tr = r['translate']
        return rows, [tr['x'], tr['y'], tr['z']]
    return ([[m['r00'], m['r01'], m['r02']], [m['r10'], m['r11'], m['r12']], [m['r20'], m['r21'], m['r22']]],
            [m['r30'], m['r31'], m['r32']])


def place_of(n):
    return rows_of(n)[1]


def set_place(n, p):
    """The node's place set (32-bit); an Initial node becomes one with no turn, its place and a scale of 1."""
    o = n['data']['Object3d']
    p = [f32(v) for v in p]
    xyz = {'x': p[0], 'y': p[1], 'z': p[2]}
    t = o['transform']
    if t == 'Initial':
        o['transform'] = {'RotateTranslateScale': {'rotate': {'x': 0.0, 'y': 0.0, 'z': 0.0}, 'translate': xyz,
                                                   'scale': {'x': 1.0, 'y': 1.0, 'z': 1.0}, 'original': None}}
    elif 'Matrix' in t:
        t['Matrix'].update({'r30': p[0], 'r31': p[1], 'r32': p[2]})
    else:
        r = t['RotateTranslateScale']
        r['translate'] = xyz
        if r.get('original'):
            r['original'].update({'r30': p[0], 'r31': p[1], 'r32': p[2]})


def scaled(n):
    t = transform_of(n)
    return isinstance(t, dict) and 'RotateTranslateScale' in t and \
        any(v != 1 for v in t['RotateTranslateScale']['scale'].values())


def apply(rows, t, v):
    """v (a point in the node's frame) in its parent's frame."""
    return [v[0] * rows[0][k] + v[1] * rows[1][k] + v[2] * rows[2][k] + t[k] for k in range(3)]


def inverse(rows):
    (a, b, c), (d, e, f), (g, h, i) = rows
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def back(rows, t, p):
    """p (a point in the parent's frame) in the node's frame."""
    inv = inverse(rows)
    q = [p[k] - t[k] for k in range(3)]
    return [q[0] * inv[0][k] + q[1] * inv[1][k] + q[2] * inv[2][k] for k in range(3)]


def turn_back(rows, d):
    """An offset in the parent's frame as one in the node's frame (its turn undone)."""
    inv = inverse(rows)
    return [d[0] * inv[0][k] + d[1] * inv[1][k] + d[2] * inv[2][k] for k in range(3)]


# ---- the tree ----

def named(model, name):
    return [i for i, n in enumerate(model['nodes']) if n['name'] == name]


def parent_of(model, i):
    p = model['nodes'][i]['parent_indices']
    return p[0] if p else None


def subtree(model, i):
    out, todo = [], [i]
    while todo:
        j = todo.pop(0)
        out.append(j)
        todo.extend(model['nodes'][j]['child_indices'])
    return out


def rest_place(model, i):
    """Where the node's origin sits in the model's frame, the mech at rest."""
    p = [0.0, 0.0, 0.0]
    while i is not None:
        rows, t = rows_of(model['nodes'][i])
        p = apply(rows, t, p)
        i = parent_of(model, i)
    return p


def node_tree(model):
    """Each node, depth first: {name, depth, place (in its parent's frame), at (in the model's frame), kind}."""
    out = []

    def walk(i, depth):
        n = model['nodes'][i]
        name = n['name']
        kind = 'part' if name in PARTS else 'firepoint' if name.startswith('firepoint') else \
            'model' if n['model_index'] >= 0 else ''
        out.append({'name': name, 'depth': depth, 'place': place_of(n), 'at': rest_place(model, i), 'kind': kind})
        for c in n['child_indices']:
            walk(c, depth + 1)
    for i, n in enumerate(model['nodes']):
        if not n['parent_indices']:
            walk(i, 0)
    return out


# ---- boxes (docs/mechlib.md, Moving a node: Boxes) ----

def box_list(b):
    return [b['a']['x'], b['a']['y'], b['a']['z'], b['b']['x'], b['b']['y'], b['b']['z']]


def box_obj(v):
    v = [f32(x) for x in v]
    return {'a': {'x': v[0], 'y': v[1], 'z': v[2]}, 'b': {'x': v[3], 'y': v[4], 'z': v[5]}}


def empty(v):
    return all(x == 0 for x in v)


def through(rows, t, v):
    """A box through a node's matrix: the extent of its corners in the parent's frame."""
    lo, hi = [], []
    for k in range(3):
        a = b = t[k]
        for i in range(3):
            e, f = rows[i][k] * v[i], rows[i][k] * v[i + 3]
            a += min(e, f)
            b += max(e, f)
        lo.append(a)
        hi.append(b)
    return lo + hi


def union(a, b):
    return [min(a[k], b[k]) for k in range(3)] + [max(a[k], b[k]) for k in range(3, 6)]


def rebox(model, i):
    """The node's children's box and its own, worked out again from its children and its model."""
    n = model['nodes'][i]
    kids = None
    for c in n['child_indices']:
        ch = model['nodes'][c]
        v = box_list(ch['node_bbox'])
        if empty(v):
            continue
        rows, t = rows_of(ch)
        b = through(rows, t, v)
        kids = b if kids is None else union(kids, b)
    n['child_bbox'] = box_obj(kids or [0.0] * 6)
    own = box_list(n['model_bbox']) if n['model_index'] >= 0 else None
    whole = union(own, kids) if own and kids else own or kids or [0.0] * 6
    n['node_bbox'] = box_obj(whole)


def rebox_up(model, i):
    while i is not None:
        rebox(model, i)
        i = parent_of(model, i)


def shift_box(b, d):
    v = box_list(b)
    return box_obj([v[k] - d[k % 3] for k in range(6)])


# ---- legs ----

def leg_lengths(model):
    """Each leg's (thigh, calf) lengths as the game reads them when the mech is built (0x4637b0), or None."""
    out = []
    for thigh, calf, foot in LEGS:
        ii = [named(model, x) for x in (thigh, calf, foot)]
        if not all(len(x) == 1 for x in ii):
            out.append(None)
            continue
        tn, cn, fn = (model['nodes'][x[0]] for x in ii)
        c = place_of(cn)
        rt, tt = rows_of(tn)
        rc, tc = rows_of(cn)
        a = back(rc, tc, back(rt, tt, place_of(fn)))
        out.append((math.hypot(c[1], c[2]), math.hypot(a[1], a[2])))
    return out


# ---- the move ----

def move_one(model, i, d, pivot):
    """The move made in one model: its lines of what changed."""
    n = model['nodes'][i]
    old = place_of(n)
    new = [old[k] + d[k] for k in range(3)]
    lines = []
    if pivot:
        rows, _ = rows_of(n)
        dl = turn_back(rows, d)
        set_place(n, new)
        lines.append(f'{n["name"]}: its pivot moved from {place_text(old)} to {place_text(place_of(n))}')
        if n['model_index'] >= 0:
            users = [j for j, m in enumerate(model['nodes']) if m['model_index'] == n['model_index']]
            if len(users) > 1:
                m = copy.deepcopy(model['models'][n['model_index']])
                model['models'][n['model_index']]['parent_count'] = max(0, model['models'][n['model_index']]
                                                                       ['parent_count'] - 1)
                m['parent_count'] = 1
                model['models'].append(m)
                n['model_index'] = len(model['models']) - 1
                lines.append(f'{n["name"]}: its model was shared with {len(users) - 1} other node(s), so it has its own '
                             f'copy now (model {n["model_index"]})')
            m = model['models'][n['model_index']]
            for v in m['vertices']:
                v['x'], v['y'], v['z'] = f32(v['x'] - dl[0]), f32(v['y'] - dl[1]), f32(v['z'] - dl[2])
            bm = m['bbox_mid']
            bm['x'], bm['y'], bm['z'] = f32(bm['x'] - dl[0]), f32(bm['y'] - dl[1]), f32(bm['z'] - dl[2])
            n['model_bbox'] = shift_box(n['model_bbox'], dl)
            lines.append(f'{n["name"]}: its model\'s {len(m["vertices"])} vertices moved back by {place_text(dl)} '
                         f'in its own frame')
        moved = []
        for c in n['child_indices']:
            ch = model['nodes'][c]
            p = place_of(ch)
            set_place(ch, [p[k] - dl[k] for k in range(3)])
            moved.append(ch['name'])
        if moved:
            lines.append(f'{n["name"]}: {", ".join(moved)} moved back by {place_text(dl)}, so they stay where they were')
        if not empty(box_list(n['child_bbox'])):
            n['child_bbox'] = shift_box(n['child_bbox'], dl)
        if not empty(box_list(n['node_bbox'])):
            n['node_bbox'] = shift_box(n['node_bbox'], dl)
    else:
        set_place(n, new)
        under = len(subtree(model, i)) - 1
        lines.append(f'{n["name"]}: moved from {place_text(old)} to {place_text(place_of(n))}' +
                     (f', with the {under} node(s) under it' if under else ''))
        rebox_up(model, parent_of(model, i))
    return lines


def check_firepoints(model, i, file):
    for j in subtree(model, i):
        n = model['nodes'][j]
        if not n['name'].startswith('firepoint'):
            continue
        p = parent_of(model, j)
        pname = model['nodes'][p]['name'] if p is not None else None
        if pname not in PARTS:
            raise EditError(f'{file}: {n["name"]} sits under {pname or "nothing"}, not directly under a part '
                            f'({", ".join(PARTS)}). The game reads a firepoint\'s place in its part\'s frame, so it '
                            f'already fires from the wrong place; give it a part as its parent before moving it.')


def problems_of(files, dfn):
    texts = {f: json.dumps(m) for f, m in files.items()}
    if dfn is not None:
        texts[dfn[0]] = dfn[1]
    return [(p['code'], p['where'], p['text'])
            for p in check_mech.check(texts)[0] if p['severity'] == 'error']


def move_node(models, mech, name, by=None, to=None, pivot=False, dfn=None):
    """models: {file name: parsed model}, changed in place when the move is made. by or to: [x, y, z] in the node's
    parent's frame. dfn: (file name, text) of the mech's definition, for the check. Returns {changes, notes, low}."""
    full, low = model_names(mech)
    if full not in models:
        have = mechs_in(models)
        raise EditError(f'There\'s no {full}.' + (f' The mechs here: {", ".join(have)}.' if have else ''))
    if (by is None) == (to is None):
        raise EditError('Give the move (by how much) or the place (where to), not both.')
    want = by if by is not None else to
    if len(want) != 3 or not all(isinstance(v, (int, float)) and math.isfinite(v) for v in want):
        raise EditError('Give three numbers: x, y and z, in meters.')
    if any(abs(v) > FAR for v in want):
        raise EditError(f'{place_text(want)} is more than {mm(FAR)} m out; a mech is about 10 m tall.')
    work = {f: copy.deepcopy(models[f]) for f in (full, low) if f in models}
    m = work[full]
    hits = named(m, name)
    if not hits:
        raise EditError(f'{full} has no node named {name}.')
    if len(hits) > 1:
        raise EditError(f'{full} has {len(hits)} nodes named {name}; the game finds only the first, so moving one is '
                        f'a guess. Rename the others first.')
    i = hits[0]
    root = parent_of(m, i)
    if root is None or parent_of(m, root) is None:
        raise EditError(f'{name} is the model\'s top (it holds the whole mech); moving it moves the whole mech, which '
                        f'the game places itself.')
    n = m['nodes'][i]
    transform_of(n)
    if pivot and scaled(n):
        raise EditError(f'{name} is scaled, so its pivot can\'t be moved without moving what it shows.')
    check_firepoints(m, i, full)
    here = place_of(n)
    d = list(by) if by is not None else [to[k] - here[k] for k in range(3)]
    before = leg_lengths(m)
    found_before = problems_of(work, dfn)
    changes = [f'{full[:-5]}: ' + x for x in move_one(m, i, d, pivot)]
    lows = []
    if low in work:
        lm = work[low]
        li = named(lm, name)
        carried = m['nodes'][i]['child_indices'] if pivot else subtree(m, i)[1:]
        miss = [x for x in (m['nodes'][j]['name'] for j in carried) if not named(lm, x)]
        lname = low[:-5]
        if len(li) != 1:
            lows.append(f'{lname}: skipped, it has no {name}.' if not li else
                        f'{lname}: skipped, it has {len(li)} nodes named {name}.')
        else:
            lp, fp = parent_of(lm, li[0]), parent_of(m, i)
            if lp is None or lm['nodes'][lp]['name'] != m['nodes'][fp]['name']:
                lows.append(f'{lname}: skipped, its {name} isn\'t under {m["nodes"][fp]["name"]} as in the full model.')
            elif pivot and scaled(lm['nodes'][li[0]]):
                lows.append(f'{lname}: skipped, its {name} is scaled.')
            else:
                lhere = place_of(lm['nodes'][li[0]])
                ld = d if by is not None else [to[k] - lhere[k] for k in range(3)]
                changes += [f'{lname}: ' + x for x in move_one(lm, li[0], ld, pivot)]
                lows.append(f'{lname}: {name} moved ' + ('by the same amount.' if by is not None else
                                                          f'to the same place, {place_text(to)}.'))
        if miss:
            toes = all('toe' in x for x in miss)
            lows.append(f'{lname}: not in the low model, so not moved there: {", ".join(miss)}' +
                        (' (the low models have no toes).' if toes else '.'))
    else:
        lows.append(f'There\'s no {low}: only the full model was moved. Far off, the game shows the low model, whose '
                    f'{name} stays where it was.')
    after = leg_lengths(m)
    notes = []
    for (thigh, _, _), b, a in zip(LEGS, before, after):
        if a is None:
            continue
        side = 'left' if thigh[0] == 'l' else 'right'
        if min(a) < SHORT:
            raise EditError(f'The {side} leg\'s {"thigh" if a[0] < SHORT else "calf"} would be {mm(min(a))} m long. '
                            f'The knee is solved from the thigh\'s and calf\'s lengths and needs both above '
                            f'{mm(SHORT)} m.')
        if b and any(abs(x - y) > STRETCH * y for x, y in zip(a, b)):
            notes.append(f'The {side} leg\'s thigh and calf go from {mm(b[0])} and {mm(b[1])} m to {mm(a[0])} and '
                         f'{mm(a[1])} m. The stock motions put the feet where they always did, so the leg may '
                         f'straighten (a foot out of reach) or fold deeper than before.')
    found_after = problems_of(work, dfn)
    new = [p for p in found_after if p not in found_before]
    if new:
        raise EditError('The check finds new problems in the moved model, so nothing was changed: ' +
                        '; '.join(f'{p[0]}: {p[2]}' for p in new[:3]))
    base = name
    if base == 'hip':
        notes.append('The motions set the hip\'s height and turn while the mech moves, so this changes its pose at rest. '
                     'Its height in the model still sets how deep the mech crouches (0.7 of it) when the mech\'s '
                     'definition gives no crouch_height.')
    if base in ('lfoot', 'rfoot'):
        notes.append('The motions place the feet while the mech moves. The foot\'s place in the model still sets the '
                     'calf\'s length (knee to ankle), and its sideways place (x) sets hip_x, the stance width.')
    if base == 'torso' and pivot:
        notes.append('The line between front and rear torso hits is centred on the torso\'s pivot, so it moves with '
                     'it.')
    if base == 'torso_polys':
        notes.append('Only the size of torso_polys sets how wide and deep the front and rear torso hit areas are; they '
                     'stay centred on the torso\'s pivot, so this move doesn\'t move the line between them.')
    if base.startswith('firepoint'):
        notes.append('The game reads firepoints from the full model only, when the mech is built; the low model\'s is '
                     'moved to match anyway.')
    if not pivot and any(m['nodes'][j]['model_index'] >= 0 for j in subtree(m, i)):
        notes.append('Where the mech can be hit moves with what you see: shots hit the models, as the part that owns '
                     'them.')
    for f in work:
        models[f] = work[f]
    return {'changes': changes, 'notes': notes, 'low': lows}


def report_text(r):
    out = ['What changed:'] + [f'  {x}' for x in r['changes']]
    out += ['', 'The low-detail model:'] + [f'  {x}' for x in r['low']]
    if r['notes']:
        out += ['', 'Notes:'] + [f'  {x}' for x in r['notes']]
    out += ['', 'Every player needs the same mechlib.zbd: nothing in multiplayer compares it, and each machine draws '
                'and hits mechs with its own.']
    return '\n'.join(out) + '\n'


# ---- files ----

def read_files(path):
    if path.is_dir():
        return {f.name: f.read_text(encoding='utf-8') for f in path.iterdir() if f.suffix == '.json'}
    with zipfile.ZipFile(path) as z:
        return {n: z.read(n).decode('utf-8') for n in z.namelist() if n.endswith('.json')}


def triple(v):
    try:
        x = [float(y) for y in v.split(',')]
    except ValueError:
        x = []
    if len(x) != 3:
        raise EditError(f'{v}: give x,y,z, three numbers.')
    return x


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('mechlib', type=Path, help='the zip unzbd wrote for mechlib.zbd, or a folder of its files')
    p.add_argument('-o', '--out', type=Path)
    sub = p.add_subparsers(dest='op', required=True)
    s = sub.add_parser('tree')
    s.add_argument('mech')
    s = sub.add_parser('move')
    s.add_argument('mech')
    s.add_argument('node')
    s.add_argument('--by', metavar='X,Y,Z')
    s.add_argument('--to', metavar='X,Y,Z')
    s.add_argument('--pivot-only', action='store_true')
    s.add_argument('--dfn', type=Path)
    a = p.parse_args(argv)
    try:
        texts = read_files(a.mechlib)
        full, low = model_names(a.mech)
        if full not in texts:
            raise EditError(f'There\'s no {full} in {a.mechlib}. The mechs there: {", ".join(mechs_in(texts))}.')
        models = {f: json.loads(texts[f]) for f in (full, low) if f in texts}
        if a.op == 'tree':
            for t in node_tree(models[full]):
                print(f'{"  " * t["depth"]}{t["name"]}  {place_text(t["place"])}  at {place_text(t["at"])}'
                      f'{"  " + t["kind"] if t["kind"] else ""}')
            return 0
        if not a.out:
            raise EditError('Give -o, the zip to write.')
        dfn = (a.dfn.name, a.dfn.read_text(encoding='utf-8-sig')) if a.dfn else None
        r = move_node(models, a.mech, a.node, triple(a.by) if a.by else None, triple(a.to) if a.to else None,
                      a.pivot_only, dfn)
    except EditError as e:
        print(f'Not changed: {e}')
        return 1
    text = report_text(r)
    with zipfile.ZipFile(a.out, 'w', zipfile.ZIP_DEFLATED) as z:
        for f, t in sorted(texts.items()):
            z.writestr(f, json.dumps(models[f], indent=2) if f in models else t)
        z.writestr('what-was-changed.txt', text)
    print(text, end='')
    print(f'Wrote {a.out}: rezbd mw mechlib {a.out} mechlib.zbd')
    return 0


if __name__ == '__main__':
    sys.exit(main())
