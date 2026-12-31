#!/usr/bin/env python3
"""Shootable missiles and what's already changed (web/missile-edit.js): reader.zbd in, what in it differs from the
game's own, each weapon that fires a shot in a table with its FLYOUT_HEALTH, reader.zbd out with only weapons.zrd
changed.

  1. made-up files: a reader.zbd this test writes itself (test_turret_edit.py's writer), its weapons covering each
     shape the table meets (a beam, a missile without FLYOUT_HEALTH, one with it as a decimal, as a whole number, as a
     word, as 0, a shot that isn't a missile). Unchanged, the download is the very same bytes; each edit changes only
     weapons.zrd, and that file, read back by this test's reader, is the weapon list with exactly that edit; each
     box gives the expected messages; a file that isn't a reader.zbd, has no weapons.zrd or only beams gives a plain
     message;
  2. the game's own zbd/reader.zbd, 1.0's and 1.2's (game/mw3-1.0 and game/mw3-1.2 at the top of the repository,
     each skipped, said so, when it isn't there; test_stock_diff.py checks the stock table itself): each
     reads as unchanged, that version, LRM_BG shootable only as a decimal; LRM_BG set to 1 changes only that (with
     --unzbd: unzbd reads the same edit, with --rezbd: rezbd on unzbd's JSON with that edit gives the page's bytes); a
     modded copy (a weapon changed and one added, a turret given PITCH, a file added) reads as exactly those changes,
     and an edit on it keeps every one of them;
  3. the page in a headless Chrome: the file dropped, the already-changed list shown, a box given a word (marked,
     Download off), boxes filled, the download the bytes the code gives, Undo all changes giving back the very file.

Then the code is broken in turn at each place the cases above should notice, and each break must be caught.

    python3 tools/weapon-patch/test_missile_edit.py [--unzbd PROGRAM] [--rezbd PROGRAM] [--chrome PROGRAM] [--no-breaks]

Needs Python 3 and Node 18 or later; part 3 needs Chrome or Chromium and Node 20.10 or later. The game's files are
read, never changed. Every file it makes goes to a temporary folder.
"""
import base64
import copy
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))
import test_turret_edit as tt  # noqa: E402  (the formats' reader and writer, unzbd, the page driver)
from test_turret_edit import F, zrd_bytes, zrd_value, archive_bytes, archive_files, from_json, to_json, run  # noqa: E402

page_kit = tt.page_kit
WEB = HERE / 'web'
PAGE_FILES = page_kit.PAGE_FILES + ('reader-zbd.js', 'stock-diff.js', 'turret-edit.js', 'missile-edit.js')
GAME = HERE.parents[1] / 'game'
I = lambda n: ('i', n)  # noqa: E731

# ---- the made-up reader.zbd ----

WEAPONS = ['VERSION', [I(2)], 'BALLISTICS', [
    'w_beam', ['DESC', ['MSG_X'], 'BEAM', ['TIME_TO_MAX_RANGE', [F(0.1)]], 'DAMAGE', [F(5)]],
    'w_missile', ['DESC', ['MSG_M'], 'LOCK_ON', [I(1)], 'FLYOUT', ['MODEL', ['miss.flt']], 'DAMAGE', [F(1.25)]],
    'w_dec', ['LOCK_ON', [I(1)], 'FLYOUT_HEALTH', [F(1.0)], 'FLYOUT', ['MODEL', ['m2.flt']]],
    'w_int', ['FLYOUT', ['MODEL', ['s.flt']], 'FLYOUT_HEALTH', [I(3)]],
    'w_odd', ['LOCK_ON', [I(1)], 'FLYOUT_HEALTH', ['lots']],
    'w_zero', ['FLYOUT_HEALTH', [I(0)]],
    'w_shot', ['DAMAGE', [F(2)], 'FLYOUT', ['MODEL', ['b.flt']]],
    'w_tiny', ['FLYOUT_HEALTH', [F(1e-7)]],  # its text has an exponent: the box can't take it back, so it's left alone
    'w_tenth', ['FLYOUT_HEALTH', [F(0.1)]],  # shown as 0.1, the float's shortest text
]]
MADE = [tt.MADE[0], ('weapons.zrd', zrd_bytes([WEAPONS]), (30800, b'C:\\w.TMP', 5, b'')), tt.MADE[1], tt.MADE[2]]
ROWS = [('w_missile', True, 'none', ''), ('w_dec', True, 'decimal', '1.0'), ('w_int', False, 'works', '3'),
        ('w_odd', True, 'odd', '(lots)'), ('w_zero', False, 'zero', '0'), ('w_shot', False, 'none', ''),
        ('w_tiny', False, 'decimal', '1e-7'), ('w_tenth', False, 'decimal', '0.1')]


def made_bytes():
    return archive_bytes(MADE, gap=b'\x01\x02\x03')


# {name: ({weapon: box}, {weapon: the FLYOUT_HEALTH value it must end with, or None for none})}
EDITS = {
    'unchanged': ({}, {}),
    'missile to 1': ({'w_missile': '1'}, {'w_missile': [I(1)]}),
    'decimal to 1': ({'w_dec': '1'}, {'w_dec': [I(1)]}),
    'whole number removed': ({'w_int': ''}, {'w_int': None}),
    'whole number to 50': ({'w_int': ' 50 '}, {'w_int': [I(50)]}),
    'decimal as it was': ({'w_dec': '1.0'}, {}),
    'a tenth as it was': ({'w_tenth': '0.1'}, {}),
    'a tenth to a fifth': ({'w_tenth': '0.2'}, {'w_tenth': [F(0.2)]}),
    'missile to 0.1': ({'w_missile': '0.1'}, {'w_missile': [F(0.1)]}),
    'decimal to 0.5': ({'w_dec': ' 0.5 '}, {'w_dec': [F(0.5)]}),
    'whole number to a decimal': ({'w_int': '2.5'}, {'w_int': [F(2.5)]}),
    'whole number to the same as a decimal': ({'w_int': '3.0'}, {'w_int': [F(3.0)]}),
    'a decimal of 0 ignored': ({'w_missile': '0.0'}, {}),
    'a word ignored': ({'w_missile': 'abc'}, {}),
    'the word in the file left alone': ({'w_odd': '5'}, {}),
    'several': ({'w_missile': '2', 'w_dec': '', 'w_shot': '7', 'w_zero': '1'},
                {'w_missile': [I(2)], 'w_dec': None, 'w_shot': [I(7)], 'w_zero': [I(1)]}),
    'page': ({'w_missile': '2', 'w_dec': '', 'w_zero': '1'}, {'w_missile': [I(2)], 'w_dec': None, 'w_zero': [I(1)]}),
}
# {name: (weapon, box, [(severity, words in the text)])}
REVIEWS = {
    'decimal as it was': ('w_dec', '1.0', [('warning', 'FLYOUT_HEALTH_DECIMALS line it\'s read as 1')]),
    'decimal typed': ('w_missile', '1.5', [('warning', 'needs the weapons patch with the FLYOUT_HEALTH_DECIMALS line')]),
    'a tenth typed': ('w_missile', '0.1', [('warning', 'over a billion')]),
    'point alone': ('w_missile', '2.', [('warning', 'FLYOUT_HEALTH_DECIMALS')]),
    'a decimal 0': ('w_missile', '0.0', [('error', 'Write more than 0')]),
    'a negative decimal': ('w_missile', '-0.5', [('error', 'Write more than 0')]),
    'a decimal too big': ('w_missile', '3000000000.5', [('error', 'more than the game can hold')]),
    'word': ('w_missile', 'abc', [('error', 'isn\'t a number')]),
    'zero': ('w_missile', '0', [('error', 'Write 1 or more')]),
    'negative': ('w_missile', '-3', [('error', 'Write 1 or more')]),
    'too big': ('w_missile', '3000000000', [('error', 'more than the game can hold')]),
    'empty': ('w_missile', '', []),
    'one': ('w_missile', '1', []),
    'decimal emptied': ('w_dec', '', []),
    'word in the file': ('w_odd', 'lots', [('warning', 'isn\'t a number in this file')]),
}


def bad_files():
    beams = ['BALLISTICS', ['b', ['BEAM', ['X', [I(1)]]]]]
    return {'not a zbd': b'hello', 'no weapons.zrd': archive_bytes([tt.MADE[1]]),
            'only beams': archive_bytes([('weapons.zrd', zrd_bytes([beams]), (1, b'', 0, b''))])}


BAD_WANT = {'not a zbd': 'too short', 'no weapons.zrd': 'has no weapons.zrd', 'only beams': 'only beams'}

# ---- the expected trees ----


def defs(tree):
    b = tree[0][tree[0].index('BALLISTICS') + 1]
    return {b[i]: b[i + 1] for i in range(0, len(b) - 1, 2)}


def want_edit(tree, changes):
    t = copy.deepcopy(tree)
    d = defs(t)
    for w, v in changes.items():
        lst = d[w]
        k = next((i for i in range(len(lst) - 1) if lst[i] == 'FLYOUT_HEALTH'), None)
        if v is None:
            del lst[k:k + 2]
        elif k is None:
            lst += ['FLYOUT_HEALTH', v]
        else:
            lst[k + 1] = v
    return t


NODE_RUN = r'''
const [web, zbd, outDir, specFile] = process.argv.slice(1);
const fs = require('fs'), path = require('path');
const M = require(path.join(web, 'missile-edit.js'));
const spec = JSON.parse(fs.readFileSync(specFile, 'utf8'));
const opened = M.open(new Uint8Array(fs.readFileSync(zbd)));
const out = { rows: opened.rows.map((r) => [r.name, r.missile, r.health.state, r.health.text]), mods: opened.mods,
              summary: M.summary(opened.mods), reviews: {}, errors: {} };
function boxes(cells) {
  return opened.rows.map((r) => ({ name: r.name, at: r.at, cells: { health: r.name in cells ? cells[r.name] : r.cells.health } }));
}
Object.keys(spec.edits).forEach((k, i) => {
  const saved = M.save(opened, boxes(spec.edits[k]));
  fs.writeFileSync(path.join(outDir, 'edit' + i + '.zbd'), saved);
  if (k === 'mods after') out.modsAfter = M.mods(require(path.join(web, 'reader-zbd.js')).readArchive(saved));
});
for (const [k, [w, cell]] of Object.entries(spec.reviews)) {
  const row = opened.rows.find((r) => r.name === w);
  out.reviews[k] = M.notes(row, cell).map((m) => [m.severity, m.text]);
}
for (const [k, b] of Object.entries(spec.bad)) {
  try { M.open(new Uint8Array(Buffer.from(b, 'base64'))); out.errors[k] = 'no error'; } catch (e) { out.errors[k] = e.message; }
}
fs.writeFileSync(path.join(outDir, 'out.json'), JSON.stringify(out));
'''


def node_run(web, zbd, out, edits, reviews=None, bad=None):
    out.mkdir(parents=True, exist_ok=True)
    spec = out / 'spec.json'
    spec.write_text(json.dumps({'edits': {k: v[0] for k, v in edits.items()},
                                'reviews': {k: v[:2] for k, v in (reviews or {}).items()},
                                'bad': {k: base64.b64encode(v).decode() for k, v in (bad or {}).items()}}))
    r = run(['node', '-e', NODE_RUN, str(web), str(zbd), str(out), str(spec)], timeout=600)
    if r.returncode:
        return None, f'the page\'s code failed: {r.stderr.strip()[-400:]}'
    return json.loads((out / 'out.json').read_text()), None


def check_edits(label, original, out, edits, unzbd=None, rezbd=None, base_json=None):
    bad = []
    files0, gap0 = archive_files(original)
    base = zrd_value(dict((n, d) for n, d, _ in files0)['weapons.zrd'])
    for i, (name, (boxes, changes)) in enumerate(edits.items()):
        got = (out / f'edit{i}.zbd').read_bytes()
        want = want_edit(base, changes)
        try:
            files, gap = archive_files(got)
            mine = zrd_value(dict((n, d) for n, d, _ in files)['weapons.zrd'])
        except (AssertionError, KeyError, Exception) as e:  # noqa: B014
            bad.append(f'{label} {name}: this test can\'t read the download back ({e!r})')
            continue
        if gap != gap0 or [(n, e) for n, _, e in files] != [(n, e) for n, _, e in files0]:
            bad.append(f'{label} {name}: the files\' table entries (or the bytes before the table) changed')
        for (n, d, _), (n0, d0, _) in zip(files, files0):
            if n != 'weapons.zrd' and d != d0:
                bad.append(f'{label} {name}: {n} changed')
        if mine != want:
            diff = [w for w in defs(want) if defs(want)[w] != defs(mine).get(w)]
            bad.append(f'{label} {name}: weapons.zrd isn\'t the file with that edit (differs at {diff[:4]})')
        if not changes and got != original:
            bad.append(f'{label} {name}: the download isn\'t the very same file')
        if unzbd and changes:
            texts, err = tt.unzbd_json(unzbd, out / f'edit{i}.zbd', out)
            if texts is None:
                bad.append(f'{label} {name}: unzbd refused the edited file: {err}')
                continue
            if from_json(json.loads(texts['weapons.zrd.json'])) != want:
                bad.append(f'{label} {name}: unzbd reads weapons.zrd as something else than the edit')
            others = [n for n in texts if n != 'weapons.zrd.json' and texts[n] != base_json.get(n)]
            if others:
                bad.append(f'{label} {name}: unzbd reads {others[:3]} differently from the original')
            if rezbd:
                z = out / f'edit{i}-want.zip'
                with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as f:
                    for n, t in base_json.items():
                        f.writestr(n, t if n != 'weapons.zrd.json' else json.dumps(to_json(want)))
                rz = out / f'edit{i}-rezbd.zbd'
                run([rezbd, 'mw', 'reader', str(z), str(rz)])
                if not rz.exists() or rz.read_bytes() != got:
                    bad.append(f'{label} {name}: rezbd on the same edit of unzbd\'s JSON doesn\'t give the page\'s bytes')
    return bad


def check_made(web, tmp):
    out = tmp / f'made-{web.parent.name}'
    out.mkdir(parents=True, exist_ok=True)
    zbd = out / 'made.zbd'
    zbd.write_bytes(made_bytes())
    got, err = node_run(web, zbd, out, EDITS, REVIEWS, bad_files())
    if err:
        return [f'made: {err}']
    bad = []
    if [tuple(r) for r in got['rows']] != ROWS:
        bad.append(f'made: the rows are {got["rows"]}')
    for k, (_, _, want) in REVIEWS.items():
        said = got['reviews'][k]
        if len(said) != len(want) or any(s[0] != w[0] or w[1] not in s[1] for s, w in zip(said, want)):
            bad.append(f'made: box {k!r} says {said}')
    for k, words in BAD_WANT.items():
        if words not in got['errors'][k]:
            bad.append(f'made: {k}: {got["errors"][k]!r}')
    m = got['mods']
    if (m['files']['added'] != ['aaa.zrd', 'zzz.zrd'] or m['files']['changed'] != ['weapons.zrd', 'aiTurrets.zrd']
            or len(m['files']['missing']) != 176 or m['stock'] or m['base']):
        bad.append(f'made: already changed: {str(m["files"])[:300]}, base {m["base"]}')
    if [(s['name'], s['health']['state']) for s in m['shootable']] != [('w_dec', 'decimal'), ('w_int', 'works'),
                                                                      ('w_odd', 'odd'), ('w_zero', 'zero'),
                                                                      ('w_tiny', 'decimal'), ('w_tenth', 'decimal')]:
        bad.append(f'made: shootable: {m["shootable"]}')
    if m['turrets']['pitch'] != ['t_both', 't_int']:
        bad.append(f'made: turrets with PITCH: {m["turrets"]["pitch"]}')
    return bad + check_edits('made', made_bytes(), out, EDITS)


# ---- part 2: the game's own files ----

def modded(original):
    """The game's reader.zbd with LRM5's damage changed, a weapon added, the first turret given PITCH, a file added."""
    files, gap = archive_files(original)
    byname = {n: d for n, d, _ in files}
    w = zrd_value(byname['weapons.zrd'])
    d = defs(w)
    lrm5 = d['LRM5']
    lrm5[lrm5.index('DAMAGE') + 1] = [F(9.5)]
    b = w[0][w[0].index('BALLISTICS') + 1]
    b += ['MY_MISSILE', copy.deepcopy(lrm5)]
    t = zrd_value(byname['aiTurrets.zrd'])
    tl = t[0][t[0].index('TURRET') + 1]
    first = tl[0]
    tl[1] += ['LIMITS', ['PITCH', [F(-10), F(60)]]]
    rows = []
    for n, data, entry in files:
        data = zrd_bytes(w) if n == 'weapons.zrd' else zrd_bytes(t) if n == 'aiTurrets.zrd' else data
        rows.append((n, data, entry))
    rows.append(('mymod.zrd', zrd_bytes(['MINE', [I(1)]]), entry))
    blob = b''
    table = b''
    import struct
    for n, data, e in rows:
        e = (n.encode('ascii') + b'\0').ljust(64, b'\0') + e[64:] if n == 'mymod.zrd' else e
        table += struct.pack('<II', len(blob), len(data)) + e
        blob += data
    return blob + gap + table + struct.pack('<II', 1, len(rows)), first


def check_game(web, tmp, unzbd, rezbd):
    bad, done = [], []
    paths = [GAME / v / 'zbd' / 'reader.zbd' for v in ('mw3-1.0', 'mw3-1.2')]
    for version, reader in zip(('1.0', '1.2'), paths):
        if not reader.is_file():
            continue
        done.append(version)
        out = tmp / f'game{version}-{web.parent.name}'
        original = reader.read_bytes()
        edits = {'unchanged': ({}, {}), 'LRM_BG to 1': ({'LRM_BG': '1'}, {'LRM_BG': [I(1)]})}
        got, err = node_run(web, reader, out, edits)
        if err:
            bad.append(f'game {version}: {err}')
            continue
        m = got['mods']
        if (m['base'] != version or m['stock'] != 178 or any(m['files'].values()) or any(m['weapons'].values())
                or any(m['turrets'].values())):
            bad.append(f'game {version}: the game\'s own file reads as changed: {json.dumps(m)[:300]}')
        if [(s['name'], s['health']['state']) for s in m['shootable']] != [('LRM_BG', 'decimal')]:
            bad.append(f'game {version}: shootable: {m["shootable"]}')
        base_json = None
        if unzbd:
            base_json, e = tt.unzbd_json(unzbd, reader, out)
            if base_json is None:
                bad.append(f'game {version}: unzbd refused the game\'s file: {e}')
        bad += check_edits(f'game {version}', original, out, edits, unzbd if base_json else None, rezbd, base_json)
        # a modded copy: the changes are seen, and an edit keeps them
        mod, first = modded(original)
        mz = out / 'modded.zbd'
        mz.write_bytes(mod)
        mo = out / 'modded'
        medits = {'mods after': ({'LRM5': '1'}, {'LRM5': [I(1)]})}
        got, err = node_run(web, mz, mo, medits)
        if err:
            bad.append(f'game {version} modded: {err}')
            continue
        m, a = got['mods'], got['modsAfter']
        want = {'base': version, 'files': {'changed': ['weapons.zrd', 'aiTurrets.zrd'], 'added': ['mymod.zrd'], 'missing': []},
                'weapons': {'changed': ['LRM5'], 'added': ['MY_MISSILE']},
                'turrets': {'changed': [first], 'added': [], 'pitch': [first]}}
        for k, v in want.items():
            if m[k] != v:
                bad.append(f'game {version} modded: {k} reads as {m[k]}, not {v}')
            if a[k] != v:
                bad.append(f'game {version} modded: after an edit, {k} reads as {a[k]}, not {v} (a mod was lost)')
        if [s['name'] for s in a['shootable']] != ['LRM5', 'LRM_BG'] or a['shootable'][0]['health']['state'] != 'works':
            bad.append(f'game {version} modded: after the edit, shootable: {a["shootable"]}')
        bad += check_edits(f'game {version} modded', mod, mo, medits)
    return bad, done


# ---- part 3: the page in Chrome ----

DRIVER = tt.DRIVER.replace('turret-edit', 'missile-edit').replace(
    "summary: document.querySelector('#missile-edit .te-summary').textContent",
    "summary: document.querySelector('#missile-edit .te-summary').textContent, "
    "already: (document.querySelector('#missile-edit .me-already') || {}).textContent || ''")


def run_driver(node, port, url, steps):
    r = subprocess.run(node + ['-e', DRIVER, port, url], input=json.dumps(steps), capture_output=True, text=True,
                       timeout=600)
    if r.returncode:
        return [{'error': f'the driver failed: {r.stderr.strip()[-400:]}'}]
    return json.loads(r.stdout)


def page_runs(node, port, url, original, want_sha):
    steps = [['open'], ['drop', '/files/made.zbd', 'reader.zbd'], ['state'], ['download'],
             ['type', 'w_missile', 'health', 'abc'], ['state']]
    for w, v in EDITS['page'][0].items():
        steps.append(['type', w, 'health', v])
    steps += [['state'], ['download'], ['undo'], ['state'], ['download']]
    got = run_driver(node, port, url, steps)
    errors = [g['error'] for g in got if isinstance(g, dict) and 'error' in g]
    if errors:
        return [f'page: {errors[0]}']
    bad = []
    fresh, dl0, worded, filled, dl1, undone, dl2 = got[2], got[3], got[5], got[-5], got[-4], got[-2], got[-1]
    orig = hashlib.sha256(original).hexdigest()
    if fresh['rows'] != 7 or fresh['disabled'] or fresh['bad'] or 'Files the game doesn\'t have (2)' not in fresh['already']:
        bad.append(f'page: as dropped, {fresh}')
    if dl0['sha256'] != orig or dl0['name'] != 'reader.zbd':
        bad.append('page: unchanged, the download isn\'t the very same file')
    if not worded['disabled'] or worded['bad'] != ['w_missile health in flight']:
        bad.append(f'page: a word in w_missile\'s box: {worded}')
    if filled['disabled'] or filled['bad'] or '3 weapons changed' not in filled['summary']:
        bad.append(f'page: with the boxes filled: {filled}')
    if dl1['sha256'] != want_sha:
        bad.append(f'page: the download with the boxes filled isn\'t what the code gives for them ({dl1["size"]} bytes)')
    if undone['bad'] or undone['disabled'] or 'No changes' not in undone['summary']:
        bad.append(f'page: after Undo all changes: {undone}')
    if dl2['sha256'] != orig:
        bad.append('page: after Undo all changes, the download isn\'t the very same file')
    return bad


def copy_web(dst, replace=None):
    dst.mkdir(parents=True)
    for f in PAGE_FILES:
        shutil.copyfile(WEB / f, dst / f)
    if replace:
        f, old, new = replace[:3]
        src = (WEB / f).read_text()
        assert src.count(old) == 1, old
        (dst / f).write_text(src.replace(old, new))
    return dst


BREAKS = [  # (file, old, new): parts 1 and 2 must catch each
    ('missile-edit.js', "if (h.state === 'odd' || s === h.text) return;", "if (h.state === 'odd') return;"),
    ('missile-edit.js', "    if (DECIMAL.test(s)) {", "    if (false) {"),
    ('missile-edit.js', "v = { t: dec ? R.FLOAT : R.INT, v: n };", "v = { t: R.INT, v: n };"),
    ('missile-edit.js', "v = { t: dec ? R.FLOAT : R.INT, v: n };", "v = { t: R.FLOAT, v: n };"),
    ('missile-edit.js', "if (!(f > 0)) return", "if (!(f >= 0)) return"),
    ('missile-edit.js', "} else if (!err && s !== h.text && DECIMAL.test(s)) {", "} else if (false) {"),
    ('missile-edit.js', "if (old.items[0].t === v.t && old.items[0].v === n) return;", "if (old.items[0].v === n) return;"),
    ('missile-edit.js', "return !hasKey(p.def, 'BEAM');", "return true;"),
    ('missile-edit.js', "    if (x.t === R.FLOAT) {", "    if (false) {"),
    ('missile-edit.js', "text: f32Text(x.v), reads:", "text: R.numberText(x.v), reads:"),
    ('missile-edit.js', "if (hit) hit.at.items.splice(hit.i, 2);", "if (hit) hit.at.items.splice(hit.i, 1);"),
    ('missile-edit.js', "    if (n < 1) return", "    if (n < 0) return"),
    ('missile-edit.js', "&& boxError(r.cells.health)) return;", ") {}"),
    ('missile-edit.js', "if (lim && lim.t === R.LIST && find(lim, 'PITCH'))", "if (lim && lim.t === R.LIST && find(lim, 'YAW'))"),
]
PAGE_BREAKS = [  # part 3 must catch each
    ('missile-edit.js', "inp.addEventListener('input', function () { r.cells.health = inp.value; refresh(); });",
     "inp.addEventListener('input', function () { r.cells.health = inp.value; });"),
    ('missile-edit.js', "ui.dl.disabled = errors > 0;", "ui.dl.disabled = false;"),
    ('missile-edit.js', "undo.addEventListener('click', reset);", "undo.addEventListener('click', refresh);"),
    ('missile-edit.js', "      work.appendChild(already);\n", "\n"),
]


def main(argv):
    def arg(name, default=None):
        return argv[argv.index(name) + 1] if name in argv else default
    unzbd, rezbd = arg('--unzbd'), arg('--rezbd')
    chrome, node = page_kit.find_chrome(arg('--chrome')), page_kit.find_node()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def parts(web, quiet=True):
            b = check_made(web, tmp)
            g, done = check_game(web, tmp, unzbd, rezbd)
            return b + g, done

        web = copy_web(tmp / 'web' / 'web')
        failures, done = parts(web)
        print('made-up reader.zbd:', 'rows, edits, boxes, errors as wanted' if not [f for f in failures if f.startswith('made')] else 'failures')
        for v in ('1.0', '1.2'):
            if v in done:
                ok = not [f for f in failures if f.startswith(f'game {v}')]
                what = 'unchanged, LRM_BG edit, a modded copy\'s changes kept' + (', unzbd' if unzbd else '') + (', rezbd' if rezbd else '')
                print(f'game {v} reader.zbd: {what if ok else "failures"}')
            else:
                print(f'no game/mw3-{v}: that part was skipped')
        page = None
        if chrome and node:
            server = page_kit.serve(tmp)
            (tmp / 'files').mkdir()
            (tmp / 'files' / 'made.zbd').write_bytes(made_bytes())
            proc, port = page_kit.start_chrome(chrome, tmp / 'profile')
            page = (server, proc, port)
            url = lambda folder: f'http://127.0.0.1:{server.server_address[1]}/{folder}/web/index.html'  # noqa: E731
            want = hashlib.sha256((tmp / 'made-web' / f'edit{list(EDITS).index("page")}.zbd').read_bytes()).hexdigest()
            page_bad = page_runs(node, port, url('web'), made_bytes(), want)
            print(f'page: {"drop, already-changed list, a word marked, boxes filled, download = the code, undo = the file" if not page_bad else "failures"}')
            failures += page_bad
        else:
            print('no Chrome, or no Node with WebSocket: the page part was skipped')
        try:
            for f in failures:
                print('FAIL', f[:400])
            print(f'{"all pass" if not failures else f"{len(failures)} failures"}')
            if failures or '--no-breaks' in argv:
                return 1 if failures else 0
            missed = []
            for k, b in enumerate(BREAKS):
                caught, _ = parts(copy_web(tmp / f'break{k}' / 'web', b))
                print(f'break {b[1].strip()[:60]!r}: {"caught, " + str(len(caught)) + " failing" if caught else "MISSED"}')
                if not caught:
                    missed.append(b[1].strip()[:60])
            if page:
                for k, b in enumerate(PAGE_BREAKS):
                    copy_web(tmp / f'pbreak{k}' / 'web', b)
                    caught = page_runs(node, page[2], url(f'pbreak{k}'), made_bytes(), want)
                    print(f'page break {b[1].strip()[:60]!r}: {"caught, " + str(len(caught)) + " failing" if caught else "MISSED"}')
                    if not caught:
                        missed.append(b[1].strip()[:60])
            print(f'breaks: {"all caught" if not missed else "missed " + "; ".join(missed)}')
            return 1 if missed else 0
        finally:
            if page:
                page[1].terminate()
                try:
                    page[1].wait(timeout=20)
                except subprocess.TimeoutExpired:
                    page[1].kill()
                page[0].shutdown()


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
