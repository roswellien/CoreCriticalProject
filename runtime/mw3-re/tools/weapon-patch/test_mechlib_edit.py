#!/usr/bin/env python3
"""edit_mechlib.py's move_node and web/mechlib-edit.js's moveNode on the game's own mech models (BT-166):

  1. cases on the Mad Cat (a knee, an elbow's pivot, a firepoint, a foot, the torso's pivot, torso_polys, the hip, a
     shared model) and on models made wrong from it; each is judged by what must hold after it (the node's place, what
     stays where it was, the boxes' rules of docs/mechlib.md, the low model's lines and the notes), and each refusal
     must change nothing and say why;
  2. Python and JavaScript give the same report and the same models for every case;
  3. every stock mech: a knee moved, an elbow's pivot moved and a firepoint placed, through the page's path (unpack
     with the wasm, moveNode, pack, unpack again): the models come back as they were written, the boxes keep their
     rules and the mech check finds nothing new;
  4. breaks: parts of the operation switched off in turn, in both languages, and the judges must catch each.

    python3 tools/weapon-patch/test_mechlib_edit.py [--game GAME] [--no-breaks]
    python3 tools/weapon-patch/test_mechlib_edit.py --page [--game GAME] [--chrome PROGRAM] [--no-breaks]

--page runs the page instead (web/index.html's node mover in a headless Chrome, as test_gamez_page.py does): the
game's mechlib.zbd dropped on it, the Mad Cat's knee moved, its right elbow's pivot moved, a refusal, and the download;
the download must be the bytes the page's code gives straight in Node, and the refusal shown in words. Its breaks
switch off the form's steps.

GAME defaults to game/mw3-1.2 at the top of the repository (its zbd/mechlib.zbd is read, never changed). Needs Node
18 or later. Every file it makes goes to a temporary folder.
"""
import copy
import json
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOP = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))
import edit_mechlib as E  # noqa: E402

M = 'madcat'
FULL, LOW = E.model_names(M)

UNPACK_RUN = r'''
const fs = require('fs'), path = require('path');
const [web, zbd, out] = process.argv.slice(1);
const Z = require(path.join(web, 'gamez-zbd.js'));
Z.load(fs.readFileSync(path.join(web, 'mech3ax-gamez.wasm'))).then((z) => {
  fs.writeFileSync(out, JSON.stringify(z.mechlibUnpack(new Uint8Array(fs.readFileSync(zbd)))));
}).catch((e) => { console.error(e); process.exit(1); });
'''

# Each case: the models given (as JSON) and the move; prints {report} or {refused} and the models after.
CASE_RUN = r'''
const fs = require('fs'), path = require('path');
const [web, casesPath, out] = process.argv.slice(1);
const ME = require(path.join(web, 'mechlib-edit.js'));
const cases = JSON.parse(fs.readFileSync(casesPath, 'utf8')), res = [];
for (const c of cases) {
  const models = c.models;
  try {
    const r = ME.moveNode(models, c.mech, c.node, c.by, c.to, c.pivot, null);
    res.push({ report: r, models });
  } catch (e) {
    res.push(e instanceof ME.EditError ? { refused: e.message, models } : { crashed: String(e.stack || e), models });
  }
}
fs.writeFileSync(out, JSON.stringify(res));
'''

STOCK_RUN = r'''
const fs = require('fs'), path = require('path');
const [web, zbd, out] = process.argv.slice(1);
const Z = require(path.join(web, 'gamez-zbd.js')), ME = require(path.join(web, 'mechlib-edit.js'));
Z.load(fs.readFileSync(path.join(web, 'mech3ax-gamez.wasm'))).then((z) => {
  const files = z.mechlibUnpack(new Uint8Array(fs.readFileSync(zbd))), models = {}, moves = {};
  for (const mech of ME.mechsIn(files)) {
    const names = ME.modelNames(mech);
    names.forEach((f) => { if (files[f] !== undefined) models[f] = JSON.parse(files[f]); });
    const tree = ME.nodeTree(models[names[0]]), has = (n) => tree.some((t) => t.name === n);
    const fp = tree.filter((t) => t.kind === 'firepoint')[0];
    const did = [];
    const tryMove = (name, by, to, pivot) => {
      try { ME.moveNode(models, mech, name, by, to, pivot, null); did.push(name); }
      catch (e) { if (!(e instanceof ME.EditError)) throw e; did.push(name + ' refused: ' + e.message); }
    };
    if (has('lcalf')) tryMove('lcalf', [0, -0.2, 0.1], null, false);
    if (has('rhand')) tryMove('rhand', [0, 0.1, -0.2], null, true);
    if (fp) tryMove(fp.name, null, fp.place.map((v) => v + 0.1), false);
    moves[mech] = did;
  }
  const back = {};
  Object.keys(files).forEach((f) => { back[f] = f in models ? ME.toJson(models[f]) : files[f]; });
  const again = z.mechlibUnpack(z.mechlibPack(back)), read = {};
  Object.keys(models).forEach((f) => { read[f] = JSON.parse(again[f]); });
  fs.writeFileSync(out, JSON.stringify({ moves, written: models, read }));
}).catch((e) => { console.error(e); process.exit(1); });
'''


def f32(v):
    return struct.unpack('<f', struct.pack('<f', v))[0]


def as_f32(v):
    if isinstance(v, float):
        return f32(v)
    if isinstance(v, int) and not isinstance(v, bool):
        return v
    if isinstance(v, dict):
        return {k: as_f32(x) for k, x in v.items()}
    if isinstance(v, list):
        return [as_f32(x) for x in v]
    return v


def close(a, b, tol=1e-4):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


# ---- what must hold ----

def box_faults(model, tol=1e-4):
    """The boxes' rules (docs/mechlib.md, Moving a node: Boxes), node by node."""
    bad = []
    for i, n in enumerate(model['nodes']):
        kids = None
        for c in n['child_indices']:
            ch = model['nodes'][c]
            v = E.box_list(ch['node_bbox'])
            if E.empty(v):
                continue
            rows, t = E.rows_of(ch)
            b = E.through(rows, t, v)
            kids = b if kids is None else E.union(kids, b)
        if not close(E.box_list(n['child_bbox']), kids or [0] * 6, tol):
            bad.append(f'{n["name"]}: its children\'s box isn\'t its children\'s')
        own = E.box_list(n['model_bbox']) if n['model_index'] >= 0 else None
        whole = E.union(own, kids) if own and kids else own or kids or [0] * 6
        if not close(E.box_list(n['node_bbox']), whole, tol):
            bad.append(f'{n["name"]}: its box isn\'t its model\'s and children\'s')
        if own:
            m = model['models'][n['model_index']]
            vs = m['vertices']
            ext = [min(p[k] for p in vs) for k in 'xyz'] + [max(p[k] for p in vs) for k in 'xyz']
            if not close(own, ext, tol):
                bad.append(f'{n["name"]}: its model box isn\'t its vertices\' extent')
            mid = [(ext[k] + ext[k + 3]) / 2 for k in range(3)]
            if not close([m['bbox_mid'][k] for k in 'xyz'], mid, tol):
                bad.append(f'{n["name"]}: its model\'s bbox_mid isn\'t the middle')
    return bad


def world_of(model, i, p):
    """A point in node i's frame, in the model's frame."""
    while i is not None:
        rows, t = E.rows_of(model['nodes'][i])
        p = E.apply(rows, t, p)
        i = E.parent_of(model, i)
    return p


def seen(model, i, pivot):
    """What a move must keep where it was: for a pivot move, the node's vertices and its children's places, in the
    model's frame; for a move with everything, every node outside the moved subtree."""
    if pivot:
        n = model['nodes'][i]
        pts = []
        if n['model_index'] >= 0:
            pts += [world_of(model, i, [v['x'], v['y'], v['z']]) for v in model['models'][n['model_index']]['vertices']]
        pts += [world_of(model, c, [0, 0, 0]) for c in n['child_indices']]
        return pts
    inside = set(E.subtree(model, i))
    return [world_of(model, j, [0, 0, 0]) for j in range(len(model['nodes'])) if j not in inside]


def judge(c, before, got):
    """Problems with one result."""
    bad = []
    if 'crashed' in got:
        return [f'crashed: {got["crashed"][:300]}']
    want = c['want']
    if want.get('refused'):
        if 'refused' not in got:
            return ['wasn\'t refused']
        if want['refused'] not in got['refused']:
            bad.append(f'refused with "{got["refused"][:160]}", not "{want["refused"]}"')
        if as_f32(got['models']) != as_f32(before):
            bad.append('refused but the models changed')
        return bad
    if 'refused' in got:
        return [f'refused: {got["refused"]}']
    r, after = got['report'], got['models']
    full, low = E.model_names(c['mech'])
    for f in (full, low):
        if f not in before:
            continue
        b, a = before[f], after[f]
        hits = E.named(b, c['node'])
        if len(hits) != 1:
            continue
        i = hits[0]
        if f == low and c['want'].get('low_skipped'):
            if as_f32(a) != as_f32(b):
                bad.append(f'{f}: skipped, yet changed')
            continue
        old = E.place_of(b['nodes'][i])
        d = c['by'] if c['by'] is not None else [c['to'][k] - old[k] for k in range(3)]
        if not close(E.place_of(a['nodes'][i]), [old[k] + d[k] for k in range(3)], 1e-5):
            bad.append(f'{f}: {c["node"]} isn\'t at its old place plus the move')
        if not all(close(x, y) for x, y in zip(seen(b, i, c['pivot']), seen(a, i, c['pivot']))):
            bad.append(f'{f}: something that must stay where it was moved')
        if not c['pivot']:
            sub = set(E.subtree(b, i))
            for j in sub - {i}:
                if not close(E.place_of(a['nodes'][j]), E.place_of(b['nodes'][j]), 0):
                    bad.append(f'{f}: {a["nodes"][j]["name"]}, under the moved node, changed its own place')
                    break
        bad += [f'{f}: {x}' for x in box_faults(a)]
    for k in ('low', 'notes'):
        for s in want.get(k, []):
            if not any(s in x for x in r[k]):
                bad.append(f'no {k} line with "{s}" (got {r[k]})')
    for s in want.get('no_notes', []):
        if any(s in x for x in r['notes']):
            bad.append(f'a note with "{s}" it shouldn\'t have')
    if want.get('copied') and not any('own copy' in x for x in r['changes']):
        bad.append('the shared model wasn\'t copied')
    return bad


# ---- the cases ----

def cases(stock):
    base = {FULL: stock[FULL], LOW: stock[LOW]}

    def made(change=None, drop_low=False):
        m = copy.deepcopy(base)
        if drop_low:
            del m[LOW]
        if change:
            change(m)
        return m

    def node(m, f, name):
        return m[f]['nodes'][E.named(m[f], name)[0]]

    def dup(m):
        node(m, FULL, 'firepoint02')['name'] = 'firepoint01'

    def scale(m):
        node(m, FULL, 'lhand')['data']['Object3d']['transform']['RotateTranslateScale']['scale']['x'] = 2.0

    def stray(m):
        node(m, FULL, 'rhand')['name'] = 'rpalm'

    def share(m):
        a, b = node(m, FULL, 'lhand'), node(m, FULL, 'rhand')
        m[FULL]['models'][b['model_index']]['parent_count'] = 0
        b['model_index'] = a['model_index']
        m[FULL]['models'][a['model_index']]['parent_count'] = 2

    def low_moved(m):
        node(m, LOW, 'lhand')['parent_indices'] = [E.named(m[LOW], 'torso')[0]]

    fp = E.place_of(node(base, FULL, 'firepoint05'))
    out = [
        ('knee', made(), 'lcalf', [0, -0.5, 0], None, False, {'low': ['moved by the same amount'],
                                                               'notes': ['hit moves with']}),
        ('knee pivot', made(), 'rcalf', [0, 0.2, 0.1], None, True, {'low': ['moved by the same amount']}),
        ('elbow pivot', made(), 'lhand', [0, 0, -0.3], None, True, {'low': ['moved by the same amount'],
                                                                     'no_notes': ['hit moves with']}),
        ('firepoint to', made(), 'firepoint05', None, [fp[0] + 0.2, fp[1], fp[2] - 0.4], False,
         {'low': ['to the same place'], 'notes': ['firepoints from the full model']}),
        ('foot', made(), 'lfoot', [0.3, 0, 0], None, False, {'notes': ['stance width'], 'low': ['have no toes']}),
        ('foot pivot', made(), 'rfoot', [0, 0.1, 0.2], None, True, {'notes': ['stance width'],
                                                                    'low': ['rtoe01, rtoe02, rtoe03']}),
        ('torso pivot', made(), 'torso', [0, 0.2, 0.3], None, True, {'notes': ['centred on the torso\'s pivot, so it '
                                                                               'moves']}),
        ('torso_polys', made(), 'torso_polys', [0, 0, 0.5], None, False, {'notes': ['doesn\'t move the line']}),
        ('hip', made(), 'hip', [0, 0.4, 0], None, False, {'notes': ['crouches']}),
        ('long thigh', made(), 'lcalf', [0, -2.0, 0], None, False, {'notes': ['left leg\'s thigh and calf go']}),
        ('shared model', made(share), 'lhand', [0, 0.1, 0], None, True, {'copied': True}),
        ('no low model', made(drop_low=True), 'larm', [0.1, 0, 0], None, False, {'low': ['only the full model']}),
        ('low elsewhere', made(low_moved), 'lhand', [0, 0, -0.2], None, False,
         {'low': ['isn\'t under larm'], 'low_skipped': True}),
        ('no node', made(), 'lelbow', [0, 1, 0], None, False, {'refused': 'has no node named lelbow'}),
        ('twice named', made(dup), 'firepoint01', [0, 1, 0], None, False, {'refused': 'nodes named firepoint01'}),
        ('the top', made(), M, [0, 1, 0], None, False, {'refused': 'the model\'s top'}),
        ('far', made(), 'lhand', [0, 200, 0], None, False, {'refused': 'more than 100 m'}),
        ('not numbers', made(), 'lhand', [0, None, 0], None, False, {'refused': 'three numbers'}),
        ('both', made(), 'lhand', [0, 1, 0], [0, 1, 0], False, {'refused': 'not both'}),
        ('zero thigh', made(), 'lcalf', None, [0, 0, 0], False, {'refused': 'left leg\'s thigh would be'}),
        ('scaled pivot', made(scale), 'lhand', [0, 0.1, 0], None, True, {'refused': 'is scaled'}),
        ('stray firepoint', made(stray), 'rarm', [0, 0.1, 0], None, False, {'refused': 'not directly under a part'}),
        ('knee, own matrix', {f: stock[f] for f in E.model_names('daishi')}, 'rcalf', [0, -0.3, 0.1], None, False,
         {'low': ['moved by the same amount'], 'mech': 'daishi'}),
        ('no mech', made(), 'lhand', [0, 0.1, 0], None, False, {'refused': 'There\'s no mech_nomech', 'mech': 'nomech'}),
    ]
    return [{'name': n, 'models': ms, 'mech': w.get('mech', M), 'node': nd, 'by': by, 'to': to, 'pivot': pv, 'want': w}
            for n, ms, nd, by, to, pv, w in out]


def run_py(cs, mod=E):
    res = []
    for c in cs:
        models = copy.deepcopy(c['models'])
        try:
            r = mod.move_node(models, c['mech'], c['node'], c['by'], c['to'], c['pivot'])
            res.append({'report': r, 'models': models})
        except mod.EditError as e:
            res.append({'refused': str(e), 'models': models})
        except Exception as e:  # a crash is a failure, not an abort
            res.append({'crashed': repr(e), 'models': models})
    return res


def run_js(cs, web, tmp):
    src, out = Path(tmp) / 'cases.json', Path(tmp) / 'js.json'
    src.write_text(json.dumps([{k: v for k, v in c.items() if k != 'want'} for c in cs]))
    r = subprocess.run(['node', '-e', CASE_RUN, str(web), str(src), str(out)], capture_output=True, text=True,
                       timeout=600)
    if r.returncode:
        return [{'crashed': r.stderr[-300:], 'models': c['models']} for c in cs]
    return json.loads(out.read_text())


def judge_all(cs, py, js):
    bad = []
    for c, p, j in zip(cs, py, js):
        for side, got in (('python', p), ('js', j)):
            bad += [f'{c["name"]} ({side}): {x}' for x in judge(c, c['models'], got)]
        same_report = {k: v for k, v in p.items() if k != 'models'} == {k: v for k, v in j.items() if k != 'models'}
        if not same_report:
            bad.append(f'{c["name"]}: python and js say different things: {str(p.get("report") or p.get("refused"))[:200]}'
                       f' / {str(j.get("report") or j.get("refused"))[:200]}')
        elif as_f32(p['models']) != as_f32(j['models']):
            bad.append(f'{c["name"]}: python and js give different models')
    return bad


def stock_check(game, web, tmp):
    out = Path(tmp) / 'stock.json'
    r = subprocess.run(['node', '-e', STOCK_RUN, str(web), str(game / 'zbd' / 'mechlib.zbd'), str(out)],
                       capture_output=True, text=True, timeout=900)
    if r.returncode:
        return [f'the page\'s path failed: {r.stderr[-300:]}'], {}
    got = json.loads(out.read_text())
    bad = []
    for mech, did in got['moves'].items():
        bad += [f'{mech}: {x}' for x in did if 'refused' in x]
        if len(did) < 2:
            bad.append(f'{mech}: only {did} moved')
    for f, m in got['written'].items():
        if as_f32(m) != as_f32(got['read'][f]):
            bad.append(f'{f}: packed and read back, it isn\'t what was written')
        bad += [f'{f}: {x}' for x in box_faults(got['read'][f])]
    texts = {f: json.dumps(m) for f, m in got['read'].items()}
    found = [p for p in E.check_mech.check(texts)[0] if p['severity'] == 'error']
    bad += [f'mech check: {p["code"]} {p["text"][:120]}' for p in found]
    return bad, got['moves']


# ---- breaks ----

BREAKS = [  # (name, python (old, new), js (old, new))
    ('pivot leaves the children', ("            set_place(ch, [p[k] - dl[k] for k in range(3)])", "            pass"),
     ("        setPlace(ch, range3(function (k) { return p[k] - dl[k]; }));", "")),
    ('pivot leaves the vertices', ("                v['x'], v['y'], v['z'] = f32(v['x'] - dl[0]), f32(v['y'] - dl[1]), "
                                   "f32(v['z'] - dl[2])", "                pass"),
     ("        m.vertices.forEach(function (v) { v.x = f32(v.x - dl[0]); v.y = f32(v.y - dl[1]); v.z = f32(v.z - dl[2]); });",
      "")),
    ('the offset not turned', ("        dl = turn_back(rows, d)", "        dl = d"),
     ("      var dl = turnBack(rowsOf(n)[0], d);", "      var dl = d;")),
    ('no boxes up the chain', ("        rebox_up(model, parent_of(model, i))", "        pass"),
     ("      reboxUp(model, parentOf(model, i));", "")),
    ('the low model left', ("                changes += [f'{lname}: ' + x for x in move_one(lm, li[0], ld, pivot)]",
                            "                changes += []"),
     ("          changes = changes.concat(moveOne(lm, li[0], ld, pivot).map(function (x) { return lname + ': ' + x; }));",
      "")),
    ('no leg check', ("        if min(a) < SHORT:", "        if False:"),
     ("      if (Math.min(a[0], a[1]) < SHORT) {", "      if (false) {")),
    ('no firepoint check', ("    check_firepoints(m, i, full)\n", ""), ("    checkFirepoints(m, i, full);\n", "")),
    ('shared model edited', ("            if len(users) > 1:", "            if False:"),
     ("        if (users.length > 1) {", "        if (false) {")),
    ('the place not kept in the original', ("            r['original'].update({'r30': p[0], 'r31': p[1], 'r32': p[2]})",
                                            "            pass"),
     ("      if (r.original) { r.original.r30 = p[0]; r.original.r31 = p[1]; r.original.r32 = p[2]; }", "")),
]


def broken_py(old, new, tmp):
    src = (HERE / 'edit_mechlib.py').read_text()
    assert src.count(old) == 1, old
    d = Path(tempfile.mkdtemp(dir=tmp))
    (d / 'edit_mechlib_broken.py').write_text(src.replace(old, new))
    sys.path.insert(0, str(d))
    try:
        import importlib
        return importlib.import_module('edit_mechlib_broken')
    finally:
        sys.path.remove(str(d))
        sys.modules.pop('edit_mechlib_broken', None)


def broken_js(old, new, tmp):
    src = (HERE / 'web' / 'mechlib-edit.js').read_text()
    assert src.count(old) == 1, old
    d = Path(tempfile.mkdtemp(dir=tmp))
    for f in ('mech-check.js', 'weapon-check.js'):
        (d / f).write_text((HERE / 'web' / f).read_text())
    (d / 'mechlib-edit.js').write_text(src.replace(old, new))
    return d


PAGE_DRIVER = r'''
const [port, url, zbd] = process.argv.slice(1);
const base = 'http://127.0.0.1:' + port;
(async () => {
  const target = await (await fetch(base + '/json/new?about:blank', { method: 'PUT' })).json();
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let id = 0; const waiting = new Map();
  ws.onmessage = (e) => { const m = JSON.parse(e.data); if (m.id && waiting.has(m.id)) { waiting.get(m.id)(m); waiting.delete(m.id); } };
  const send = (method, params = {}) => new Promise((r) => { const i = ++id; waiting.set(i, r); ws.send(JSON.stringify({ id: i, method, params })); });
  async function js(expr) {
    const r = await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true });
    if (r.error || r.result.exceptionDetails) throw new Error(JSON.stringify(r.error || r.result.exceptionDetails).slice(0, 400));
    return r.result.result.value;
  }
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  async function until(expr, what, secs = 120) {
    for (let t = 0; t < secs * 10; t++) { if (await js(expr)) return; await sleep(100); }
    throw new Error('timed out waiting for ' + what);
  }
  const box = "document.getElementById('mechlib-edit')";
  const button = (label) => `Array.from(${box}.querySelectorAll('button')).find((b) => b.textContent === ${JSON.stringify(label)})`;
  const radio = (name, value) => `(() => { const r = ${box}.querySelector('input[name=${name}][value=${value}]'); r.checked = true; r.dispatchEvent(new Event('change')); })()`;
  async function move(node, how, what, xyz) {
    await js(`${button(node)}.click()`);
    await js(radio('me-how', how));
    await js(radio('me-what', what));
    await js(`(() => { const v = ${JSON.stringify(xyz)}; ['x', 'y', 'z'].forEach((k, i) => { document.getElementById('me-' + k).value = String(v[i]); }); })()`);
    const n = await js(`${box}.querySelectorAll('.me-report').length`);
    await js(`document.getElementById('me-go').click()`);
    await sleep(100);
    return { reports: await js(`${box}.querySelectorAll('.me-report').length`) - n,
      said: await js(`(${box}.querySelector('.me-form .wc-hint') || {}).textContent || ''`) };
  }
  const out = {};
  try {
    await send('Page.navigate', { url });
    await until(`document.readyState === 'complete' && !!${box}.querySelector('.wc-drop')`, 'the page');
    await js(`(() => { window.__dl = []; window.__pending = 0;
      HTMLAnchorElement.prototype.click = function () {
        if (!this.download) return;
        const name = this.download; window.__pending++;
        fetch(this.href).then((r) => r.arrayBuffer()).then((b) => { window.__dl.push({ name, blob: new Blob([b]) }); window.__pending--; });
      }; })()`);
    await js(`(async () => { const b = await (await fetch(${JSON.stringify(zbd)})).blob(); const dt = new DataTransfer();
      dt.items.add(new File([b], 'mechlib.zbd'));
      ${box}.dispatchEvent(new DragEvent('drop', { dataTransfer: dt, bubbles: true, cancelable: true })); })()`);
    await until(`!!document.getElementById('me-mech')`, 'mechlib.zbd to be read');
    await js(`(() => { const s = document.getElementById('me-mech'); s.value = 'madcat'; s.dispatchEvent(new Event('change')); })()`);
    out.knee = await move('lcalf', 'by', 'with', [0, -0.5, 0]);
    out.elbow = await move('rhand', 'by', 'pivot', [0, 0.1, -0.2]);
    out.refused = await move('lcalf', 'to', 'with', [0, 0, 0]);
    await js(`${button('Download mechlib.zbd')}.click()`);
    await until('window.__dl.length > 0 && !window.__pending', 'the download');
    out.download = await js(`window.__dl[0].blob.arrayBuffer().then(async (b) => ({ name: window.__dl[0].name, size: b.byteLength,
      sha256: Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', b))).map((x) => x.toString(16).padStart(2, '0')).join('') }))`);
  } catch (e) { out.error = String(e.message || e); }
  await fetch(base + '/json/close/' + target.id);
  ws.close();
  process.stdout.write(JSON.stringify(out));
})().catch((e) => { console.error(e); process.exit(1); });
'''

PAGE_WANT = r'''
const fs = require('fs'), path = require('path'), crypto = require('crypto');
const [web, zbd] = process.argv.slice(1);
const Z = require(path.join(web, 'gamez-zbd.js')), ME = require(path.join(web, 'mechlib-edit.js'));
Z.load(fs.readFileSync(path.join(web, 'mech3ax-gamez.wasm'))).then((z) => {
  const files = z.mechlibUnpack(new Uint8Array(fs.readFileSync(zbd))), models = {};
  ME.modelNames('madcat').forEach((f) => { models[f] = JSON.parse(files[f]); });
  ME.moveNode(models, 'madcat', 'lcalf', [0, -0.5, 0], null, false, null);
  ME.moveNode(models, 'madcat', 'rhand', [0, 0.1, -0.2], null, true, null);
  let refused = '';
  try { ME.moveNode(models, 'madcat', 'lcalf', null, [0, 0, 0], false, null); } catch (e) { refused = e.message; }
  Object.keys(models).forEach((f) => { files[f] = ME.toJson(models[f]); });
  const b = z.mechlibPack(files);
  process.stdout.write(JSON.stringify({ sha256: crypto.createHash('sha256').update(b).digest('hex'), refused }));
}).catch((e) => { console.error(e); process.exit(1); });
'''

PAGE_BREAKS = [
    "          modelNames(mech).forEach(function (f) { if (f in models) moved[f] = true; });\n",
    "          var r = moveNode(models, mech, picked, by, to, whole[1].checked, null);\n",
    "          msg.textContent = 'Not changed: ' + e.message;\n",
    "          var by = modes[0].checked ? v : null, to = modes[1].checked ? v : null;\n",
]
PAGE_SWAPS = {  # a break's stand-in line, where taking the line out would only stop the page
    PAGE_BREAKS[1]: "          var r = moveNode(models, mech, picked, by, to, false, null);\n",
    PAGE_BREAKS[3]: "          var by = v, to = null;\n",
}


def page_runs(node, port, url, game, want):
    import test_gamez_page as P
    r = subprocess.run(node + ['-e', PAGE_DRIVER, port, url, '/game/mechlib.zbd'], capture_output=True, text=True,
                       timeout=900)
    if r.returncode:
        return [f'the driver failed: {r.stderr.strip()[-300:]}']
    got = json.loads(r.stdout)
    if 'error' in got:
        return [got['error']]
    bad = []
    if got['knee']['reports'] != 1 or got['elbow']['reports'] != 1:
        bad.append(f'the two moves didn\'t each give a report: {got["knee"]}, {got["elbow"]}')
    if got['refused']['reports'] != 0 or got['refused']['said'] != 'Not changed: ' + want['refused']:
        bad.append(f'the refusal shows "{got["refused"]["said"][:120]}", not "Not changed: {want["refused"][:80]}"')
    if got['download']['name'] != 'mechlib.zbd' or got['download']['sha256'] != want['sha256']:
        bad.append(f'the download ({got["download"]}) isn\'t the code\'s (sha256 {want["sha256"][:16]})')
    return bad


def page_main(argv, game):
    import shutil
    import test_gamez_page as P
    chrome, node = P.find_chrome(argv[argv.index('--chrome') + 1] if '--chrome' in argv else None), P.find_node()
    if not chrome or not node:
        print('no Chrome, or no Node with WebSocket: the page test was skipped')
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'game').mkdir()
        shutil.copyfile(game / 'zbd' / 'mechlib.zbd', tmp / 'game' / 'mechlib.zbd')
        r = subprocess.run(['node', '-e', PAGE_WANT, str(HERE / 'web'), str(game / 'zbd' / 'mechlib.zbd')],
                           capture_output=True, text=True, timeout=600)
        if r.returncode:
            print(f'FAIL the code\'s own result couldn\'t be made: {r.stderr[-300:]}')
            return 1
        want = json.loads(r.stdout)
        server = P.serve(tmp)
        proc, port = P.start_chrome(chrome, tmp / 'profile')
        try:
            def page(folder, src=None):
                d = tmp / folder
                d.mkdir()
                for f in P.PAGE_FILES + ('reader-zbd.js', 'stock-diff.js', 'turret-edit.js', 'missile-edit.js',
                                         'mechlib-edit.js'):
                    shutil.copyfile(HERE / 'web' / f, d / f)
                if src is not None:
                    (d / 'mechlib-edit.js').write_text(src)
                return f'http://127.0.0.1:{server.server_address[1]}/{folder}/index.html'

            bad = page_runs(node, port, page('web'), game, want)
            for f in bad:
                print('FAIL', f)
            ok = 'a knee, an elbow\'s pivot and a refusal: the download is the code\'s, the refusal in words'
            print(f'the page: {ok if not bad else f"{len(bad)} failures"}')
            if bad or '--no-breaks' in argv:
                return 1 if bad else 0
            missed, src = [], (HERE / 'web' / 'mechlib-edit.js').read_text()
            for k, old in enumerate(PAGE_BREAKS):
                assert src.count(old) == 1, old
                caught = page_runs(node, port, page(f'break{k}', src.replace(old, PAGE_SWAPS.get(old, '\n'))), game,
                                   want)
                print(f'break {old.strip()[:60]!r}: {"caught: " + caught[0][:100] if caught else "MISSED"}')
                if not caught:
                    missed.append(old.strip()[:60])
            print(f'breaks: {"all caught" if not missed else "missed " + "; ".join(missed)}')
            return 1 if missed else 0
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.kill()
            server.shutdown()


def main(argv):
    game = Path(argv[argv.index('--game') + 1]) if '--game' in argv else TOP / 'game' / 'mw3-1.2'
    zbd = game / 'zbd' / 'mechlib.zbd'
    if not zbd.is_file():
        print(f'no {zbd}: skipped')
        return 0
    if '--page' in argv:
        return page_main(argv, game)
    with tempfile.TemporaryDirectory() as tmp:
        texts = Path(tmp) / 'stock-files.json'
        subprocess.run(['node', '-e', UNPACK_RUN, str(HERE / 'web'), str(zbd), str(texts)], check=True, timeout=600)
        files = json.loads(texts.read_text())
        stock = {f: json.loads(files[f]) for f in (FULL, LOW) + E.model_names('daishi')}
        cs = cases(stock)
        bad = judge_all(cs, run_py(cs), run_js(cs, HERE / 'web', tmp))
        print(f'{len(cs)} cases on the Mad Cat and the Daishi, python and js: {"all hold" if not bad else ""}')
        for b in bad:
            print(f'  FAIL {b}')
        sbad, moves = stock_check(game, HERE / 'web', tmp)
        print(f'{len(moves)} stock mechs, a knee, an elbow pivot and a firepoint each, through the page\'s path: '
              f'{"packed and read back as written, boxes right, check quiet" if not sbad else ""}')
        for b in sbad:
            print(f'  FAIL {b}')
        bad += sbad
        if bad or '--no-breaks' in argv:
            return 1 if bad else 0
        missed = []
        for name, (po, pn), (jo, jn) in BREAKS:
            caught_py = judge_all(cs, run_py(cs, broken_py(po, pn, tmp)), run_js(cs, HERE / 'web', tmp))
            caught_js = judge_all(cs, run_py(cs), run_js(cs, broken_js(jo, jn, tmp), tmp))
            for side, caught in (('python', caught_py), ('js', caught_js)):
                print(f'break {name} ({side}): {"caught: " + caught[0][:110] if caught else "MISSED"}')
                if not caught:
                    missed.append(f'{name} ({side})')
        print(f'breaks: {"all caught" if not missed else "missed " + ", ".join(missed)}')
        return 1 if missed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
