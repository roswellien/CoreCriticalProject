#!/usr/bin/env python3
"""What's already changed from the game's own files (web/stock-diff.js), as every section of the weapons page shows it.

Needs the game's own files, 1.0's and 1.2's (game/mw3-1.0 and game/mw3-1.2 at the top of the repository); without
them the test says so and stops. They are read, never changed, and nothing of them leaves this machine.

  1. in Node: the page's STOCK table and stock-worlds.json are make_stock_sums.js's for these files; every reader*.zbd
     of each version reads as unchanged and the main one as that version; each Mech3Msg.dll is its version, one byte
     off is neither; weapons.json as unzbd writes it (this test's writer), stock, re-spaced, and with one weapon
     changed, one added and one whole number written as a decimal, reads as exactly that; a dfn_ file the same, and
     one changed; a reader.zbd without one of its files says which; a modded reader.zbd's turret shows in the turret
     table's list; every world of each version reads as unchanged (and is found without its name), and an edited t1
     (a node renamed, a texture added, a model dropped) as exactly those changes;
  2. the page in a headless Chrome: each section given files shows its list (the weapons check, the mech check, the
     turret table with the changed turret's row marked, the reader.zbd section, the world check and the world editor).

Then the code is broken in turn at each place the cases above should notice, and each break must be caught.

    python3 tools/weapon-patch/test_stock_diff.py [--chrome PROGRAM] [--no-breaks | --breaks 0,4,101]

Needs Python 3 and Node 18 or later; part 2 needs Chrome or Chromium and Node 20.10 or later. Every file it makes
goes to a temporary folder.
"""
import copy
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))
import test_turret_edit as tt  # noqa: E402
import test_missile_edit as tm  # noqa: E402
from test_turret_edit import F, zrd_bytes, zrd_value, archive_files, to_json, run  # noqa: E402

page_kit = tt.page_kit
WEB = HERE / 'web'
PAGE_FILES = tm.PAGE_FILES + ('stock-diff.js', 'stock-worlds.json')
GAME = HERE.parents[1] / 'game'
DIRS = [GAME / 'mw3-1.0', GAME / 'mw3-1.2']


def jtext(v, spaced=True):
    return json.dumps(to_json(v), indent=2 if spaced else None) + '\n'


def weapon_defs(tree):
    b = tree[0][tree[0].index('BALLISTICS') + 1]
    return {b[i]: b[i + 1] for i in range(0, len(b), 2)}


def first_int(v):
    """The first whole number in a value, as (list, index), or None."""
    for i, x in enumerate(v):
        if isinstance(x, tuple) and x[0] == 'i':
            return v, i
        if isinstance(x, list):
            hit = first_int(x)
            if hit:
                return hit
    return None


def inputs(tmp):
    """The files the cases read, made from the game's 1.2 reader.zbd: (spec for Node, what each should give)."""
    files = tmp / 'files'
    files.mkdir()
    original = (DIRS[1] / 'zbd' / 'reader.zbd').read_bytes()
    entries, _ = archive_files(original)
    byname = {n: d for n, d, _ in entries}
    w = zrd_value(byname['weapons.zrd'])
    count = len(weapon_defs(w))
    mod = copy.deepcopy(w)
    d = weapon_defs(mod)
    d['LRM5'][d['LRM5'].index('DAMAGE') + 1] = [F(9.5)]
    as_float = next(n for n in d if n != 'LRM5' and first_int(d[n]))
    lst, i = first_int(d[as_float])
    lst[i] = ('f', float(lst[i][1]))
    mod[0][mod[0].index('BALLISTICS') + 1] += ['MY_GUN', copy.deepcopy(d['LRM5'])]
    dfn = zrd_value(byname['dfn_avatar.zrd'])
    dfn_mod = copy.deepcopy(dfn)
    lst, i = first_int(dfn_mod)
    lst[i] = ('i', lst[i][1] + 1)
    (files / 'weapons.json').write_text(jtext(mod))
    (files / 'dfn_avatar.zrd.json').write_text(jtext(dfn))
    (files / 'dfn_daishi.zrd.json').write_text(jtext(dfn_mod))
    (files / 'Mech3Msg.dll').write_bytes((DIRS[1] / 'Mech3Msg.dll').read_bytes())
    modded, turret = tm.modded(original)
    (files / 'modded.zbd').write_bytes(modded)
    dropped = [e for e in entries if e[0] != 'sounds.zrd']
    (files / 'dropped.zbd').write_bytes(tt.archive_bytes([(n, b, (0, b'', 0, b'')) for n, b, _ in dropped]))
    spec = {
        'json': {'stock': ['weapons.zrd.json', jtext(w)], 'stock re-spaced': ['weapons.json', jtext(w, False)],
                 'modded': ['weapons.json', jtext(mod)], 'dfn stock': ['dfn_avatar.zrd.json', jtext(dfn)],
                 'dfn changed': ['dfn_avatar.zrd.json', jtext(dfn_mod)], 'new': ['mymod.zrd.json', jtext(['A', [F(1)]])]},
        'files': str(files),
    }
    want = {
        'json': {'stock': ['stock', None], 'stock re-spaced': ['stock', None], 'modded': ['changed', None],
                 'dfn stock': ['stock', None], 'dfn changed': ['changed', None], 'new': ['new', None]},
        'weapons': {'stock': [count, [], []], 'stock re-spaced': [count, [], []],
                    'modded': [count - 2, sorted(['LRM5', as_float]), ['MY_GUN']]},
        'turret': turret, 'as_float': as_float,
    }
    return spec, want


NODE_RUN = r'''
const fs = require('fs'), path = require('path');
const [web, dirsJ, specFile, outFile] = process.argv.slice(1);
const dirs = JSON.parse(dirsJ), spec = JSON.parse(fs.readFileSync(specFile, 'utf8'));
const S = require(path.join(web, 'stock-diff.js')), R = require(path.join(web, 'reader-zbd.js'));
const MS = require(path.join(web, '..', 'make_stock_sums.js')), TE = require(path.join(web, 'turret-edit.js'));
const G = require(path.join(web, 'gamez-zbd.js'));
const out = { readers: {}, dll: {}, json: {}, weapons: {} };
const worlds = JSON.parse(fs.readFileSync(path.join(web, 'stock-worlds.json'), 'utf8'));
out.tableSame = JSON.stringify(MS.table(dirs)) === JSON.stringify(S.stock());
function readers(dir) { const o = []; (function walk(d) { for (const e of fs.readdirSync(d, { withFileTypes: true })) {
  const p = path.join(d, e.name); if (e.isDirectory()) walk(p); else if (/^reader.*\.zbd$/i.test(e.name)) o.push(p); } })(path.join(dir, 'zbd')); return o; }
['1.0', '1.2'].forEach((v, k) => {
  const bad = [];
  let main = null;
  for (const p of readers(dirs[k])) {
    const a = R.readArchive(new Uint8Array(fs.readFileSync(p))), m = S.archive(a);
    const changed = m.files.changed.length + m.files.added.length + m.files.missing.length + m.weapons.changed.length +
      m.weapons.added.length + m.turrets.changed.length + m.turrets.added.length;
    if (changed || m.stock !== a.entries.length) bad.push(path.relative(dirs[k], p) + ': ' + JSON.stringify(m).slice(0, 200));
    if (/zbd[\/\\]reader\.zbd$/.test(p)) main = m.base;
  }
  out.readers[v] = { bad, main, count: readers(dirs[k]).length };
  const dll = new Uint8Array(fs.readFileSync(path.join(dirs[k], 'Mech3Msg.dll')));
  out.dll[v] = S.dll(dll);
  dll[1000] ^= 1;
  out.dll[v + ' one byte off'] = S.dll(dll);
});
for (const [k, [name, text]] of Object.entries(spec.json)) {
  const r = S.zrdFile(name, text);
  out.json[k] = [r.state, r.version];
  if (/weapons/.test(name)) { const e = S.entries('weapons', S.fromJson(text)); out.weapons[k] = [e.same.length, e.changed.slice().sort(), e.added]; }
}
const files = spec.files;
const dropped = S.archive(R.readArchive(new Uint8Array(fs.readFileSync(path.join(files, 'dropped.zbd')))));
out.missing = dropped.files.missing;
out.turretStock = TE.stockGroups(TE.open(new Uint8Array(fs.readFileSync(path.join(dirs[1], 'zbd', 'reader.zbd')))).stock);
out.turretModded = TE.stockGroups(TE.open(new Uint8Array(fs.readFileSync(path.join(files, 'modded.zbd')))).stock);
G.load(fs.readFileSync(path.join(web, 'mech3ax-gamez.wasm'))).then((z) => {
  return MS.worldsTable(dirs).then((wt) => {
    out.worldsSame = JSON.stringify(wt) === JSON.stringify(worlds);
    out.worlds = {};
    ['1.0', '1.2'].forEach((v, k) => {
      for (const w of fs.readdirSync(path.join(dirs[k], 'zbd')).sort()) {
        const f = path.join(dirs[k], 'zbd', w, 'gamez.zbd');
        if (!fs.existsSync(f)) continue;
        const u = z.unpack(new Uint8Array(fs.readFileSync(f))), o = {};
        S.KINDS.forEach((kd) => { o[kd] = JSON.parse(u[kd + '.json']); });
        const r = S.world(null, S.hashWorld(o), worlds);
        out.worlds[v + ' ' + w] = r ? [r.name, r.version, r.same] : null;
        if (v === '1.2' && w === 't1') {
          const ed = Object.assign({}, E_world(u));
          ed.nodes[5].name = 'renamed';
          ed.textures.push({ name: 'mine.tif' });
          ed.models.pop();
          const kinds = S.world(null, S.hashWorld(ed), worlds);
          out.edited = kinds ? { name: kinds.name, kinds: kinds.kinds } : null;
          out.editedGroups = S.worldGroups(S.world('t1', S.hashWorld(ed), worlds));
          out.stockGroups = S.worldGroups(r);
          ed.models.push(JSON.parse(u['models.json']).pop());  // the world must still pack: put the model back
          const texts = { 'metadata.json': u['metadata.json'] };
          S.KINDS.forEach((kd) => { texts[kd + '.json'] = JSON.stringify(ed[kd]); });
          fs.mkdirSync(path.join(files, 't1json'), { recursive: true });
          for (const [n, t] of Object.entries(texts)) fs.writeFileSync(path.join(files, 't1json', n), t);
          fs.writeFileSync(path.join(files, 't1-edited.zbd'), z.pack(texts));
        }
      }
    });
  });
  function E_world(u) { const o = {}; S.KINDS.forEach((kd) => { o[kd] = JSON.parse(u[kd + '.json']); }); return o; }
}).then(() => fs.writeFileSync(outFile, JSON.stringify(out)), (e) => { console.error(e); process.exit(1); });
'''


def check_node(web, tmp, spec, want):
    bad = []
    sp, of = tmp / f'spec-{web.parent.name}.json', tmp / f'out-{web.parent.name}.json'
    sp.write_text(json.dumps(spec))
    r = run(['node', '-e', NODE_RUN, str(web), json.dumps([str(d) for d in DIRS]), str(sp), str(of)], timeout=900)
    if r.returncode:
        return [f'node: the page\'s code failed: {r.stderr.strip()[-400:]}']
    print(f'  node: {r.stderr.strip()[-200:]}') if r.stderr.strip() else None
    got = json.loads(of.read_text())
    if not got['tableSame']:
        bad.append('node: the page\'s STOCK table isn\'t make_stock_sums.js\'s for the game\'s files')
    if not got['worldsSame']:
        bad.append('node: stock-worlds.json isn\'t make_stock_sums.js\'s for the game\'s worlds')
    for v in ('1.0', '1.2'):
        rd = got['readers'][v]
        if rd['bad'] or rd['main'] != v or rd['count'] < 50:
            bad.append(f'node: {v}\'s reader files read as changed ({rd["count"]} files, main {rd["main"]}): {rd["bad"][:3]}')
        if got['dll'][v] != v or got['dll'][v + ' one byte off'] is not None:
            bad.append(f'node: Mech3Msg.dll {v}: {got["dll"][v]}, one byte off: {got["dll"][v + " one byte off"]}')
    for k, (state, _) in want['json'].items():
        if got['json'][k][0] != state:
            bad.append(f'node: {k}: reads as {got["json"][k]}, wanted {state}')
    for k, w in want['weapons'].items():
        if got['weapons'][k] != w:
            bad.append(f'node: weapons in {k}: {got["weapons"][k]}, wanted {w}')
    if got['missing'] != ['sounds.zrd']:
        bad.append(f'node: a reader.zbd without sounds.zrd gives missing {got["missing"]}')
    ts = json.dumps(got['turretStock'])
    if 'no turret has been changed yet' not in ts:
        bad.append(f'node: the game\'s aiTurrets.zrd in the turret table: {ts[:200]}')
    if got['turretModded'] != [{'head': 'Turrets changed from the game\'s (1)', 'items': [want['turret']]}]:
        bad.append(f'node: the modded turret in the turret table: {json.dumps(got["turretModded"])[:200]}')
    for k, r in got['worlds'].items():
        if r is None or r[0] != k.split()[1] or not r[2] or r[1] not in ('both', k.split()[0]):
            bad.append(f'node: world {k} reads as {r}')
    if len(got['worlds']) != 12:
        bad.append(f'node: {len(got["worlds"])} worlds compared, wanted 12')
    e = got.get('edited') or {}
    kinds = e.get('kinds') or {}
    shape = {k: (len(o['changed']), o['added'], o['removed']) for k, o in kinds.items()}
    wanted = {'textures': (0, ['mine.tif'], 0), 'materials': (0, [], 0), 'models': (0, [], 1), 'nodes': (1, [], 0)}
    if e.get('name') != 't1' or shape != wanted or not kinds['nodes']['changed'][0].startswith('renamed (node 5)'):
        bad.append(f'node: the edited t1 reads as {json.dumps(shape)[:400]}')
    if [g['head'] for g in got.get('editedGroups', [])] != [
            'Compared with t1\'s gamez in the 1.0 or 1.2 game:', 'Textures added (1)', 'Models: 1 fewer than the game\'s',
            'Nodes changed (1)']:
        bad.append(f'node: the edited t1\'s list: {json.dumps(got.get("editedGroups"))[:300]}')
    if [g['head'] for g in got.get('stockGroups', [])] != ['t1\'s gamez is as in the 1.0 or 1.2 game: nothing has been changed yet.']:
        bad.append(f'node: the stock t1\'s list: {json.dumps(got.get("stockGroups"))[:300]}')
    return bad


DRIVER = r'''
const [port, url, filesDir] = process.argv.slice(1);
const base = 'http://127.0.0.1:' + port;
(async () => {
  const target = await (await fetch(base + '/json/new?about:blank', { method: 'PUT' })).json();
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let id = 0; const waiting = new Map();
  ws.onmessage = (e) => { const m = JSON.parse(e.data); if (m.id && waiting.has(m.id)) { waiting.get(m.id)(m); waiting.delete(m.id); } };
  const send = (method, params = {}) => new Promise((r) => { const i = ++id; waiting.set(i, r); ws.send(JSON.stringify({ id: i, method, params })); });
  async function js(expr, byValue = true) {
    const r = await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: byValue });
    if (r.error || r.result.exceptionDetails) throw new Error(JSON.stringify(r.error || r.result.exceptionDetails).slice(0, 400));
    return byValue ? r.result.result.value : r.result.result;
  }
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  async function until(expr, what, secs = 120) {
    for (let t = 0; t < secs * 10; t++) { if (await js(expr)) return; await sleep(100); }
    throw new Error('timed out waiting for ' + what);
  }
  const panel = (box) => `Array.from(document.querySelectorAll('#${box} .me-already')).map((p) => p.textContent).join(' | ')`;
  async function drop(box, list) {
    await js(`(async () => { const dt = new DataTransfer();
      for (const [src, name] of ${JSON.stringify(list)}) dt.items.add(new File([await (await fetch(src)).blob()], name));
      document.getElementById('${box}').dispatchEvent(new DragEvent('drop', { dataTransfer: dt, bubbles: true, cancelable: true })); })()`);
  }
  async function pick(inputId, paths) {
    const box = await js(`document.getElementById('${inputId}')`, false);
    const r = await send('DOM.setFileInputFiles', { files: paths, objectId: box.objectId });
    if (r.error) throw new Error(JSON.stringify(r.error));
  }
  const out = {};
  try {
    await send('Page.navigate', { url });
    await sleep(300);
    await until(`document.readyState === 'complete' && !!document.querySelector('#gamez-edit .wc-drop')`, 'the page');
    const step = async (name, act, box, secs) => {
      try { await act(); await until(`${panel(box)}.length > 0`, name, secs); out[name] = await js(panel(box)); }
      catch (e) { out[name] = 'ERROR ' + e.message; }
    };
    await step('weapons', () => drop('weapon-check', [['/files/weapons.json', 'weapons.json'], ['/files/Mech3Msg.dll', 'Mech3Msg.dll']]), 'weapon-check', 30);
    await step('mech', () => pick('mc-files', [filesDir + '/dfn_avatar.zrd.json', filesDir + '/dfn_daishi.zrd.json']), 'mech-check', 60);
    await step('turrets', () => drop('turret-edit', [['/files/modded.zbd', 'reader.zbd']]), 'turret-edit', 30);
    out.turretTags = await js(`Array.from(document.querySelectorAll('#turret-edit tbody tr')).filter((tr) => tr.querySelector('.te-name[data-was="changed"]')).map((tr) => tr.querySelector('.te-name').textContent)`);
    await step('missiles', () => drop('missile-edit', [['/files/modded.zbd', 'reader.zbd']]), 'missile-edit', 30);
    await step('world check', () => pick('gc-files', ['metadata', 'textures', 'materials', 'models', 'nodes'].map((k) => filesDir + '/t1json/' + k + '.json')), 'gamez-check', 240);
    await step('world edit', () => drop('gamez-edit', [['/files/t1-edited.zbd', 'gamez.zbd']]), 'gamez-edit', 240);
  } catch (e) { out.error = String(e.message || e); }
  await fetch(base + '/json/close/' + target.id);
  ws.close();
  process.stdout.write(JSON.stringify(out));
})().catch((e) => { console.error(e); process.exit(1); });
'''


def check_page(node, port, url, files, want):
    r = subprocess.run(node + ['-e', DRIVER, port, url, str(files)], capture_output=True, text=True, timeout=900)
    if r.returncode:
        return [f'page: the driver failed: {r.stderr.strip()[-400:]}']
    got = json.loads(r.stdout)
    if 'error' in got:
        return [f'page: {got["error"]}']
    musts = {
        'weapons': ['weapons.json: ' + str(want['weapons']['modded'][0]) + ' of the game\'s weapons as they were.',
                    'Weapons added (1)MY_GUN', 'Weapons changed from the game\'s (2)', 'Mech3Msg.dll is the 1.2 game\'s own.'],
        'mech': ['Changed from the game\'s (1)dfn_daishi.zrd', 'As in the game (1)dfn_avatar.zrd (as in the 1.'],
        'turrets': ['Turrets changed from the game\'s (1)' + want['turret']],
        'missiles': ['Weapons added (1)MY_MISSILE', 'Changed files (2)', 'Files the game doesn\'t have (1)mymod.zrd'],
        'world check': ['Compared with t1\'s gamez in the 1.0 or 1.2 game:', 'Textures added (1)mine.tif', 'Nodes changed (1)renamed (node 5)'],
        'world edit': ['Compared with t1\'s gamez in the 1.0 or 1.2 game:', 'Nodes changed (1)renamed (node 5)'],
    }
    bad = []
    for k, texts in musts.items():
        for t in texts:
            if t not in got.get(k, ''):
                bad.append(f'page: {k}: {t!r} not in {got.get(k, "")[:300]!r}')
    if got.get('turretTags') != [want['turret']]:
        bad.append(f'page: turret rows marked {got.get("turretTags")}, wanted [{want["turret"]!r}]')
    return bad


def copy_web(dst, replace=None):
    dst.mkdir(parents=True)
    for f in PAGE_FILES:
        shutil.copyfile(WEB / f, dst / f)
    shutil.copyfile(HERE / 'make_stock_sums.js', dst.parent / 'make_stock_sums.js')
    if replace:
        f, old, new = replace[:3]
        src = (WEB / f).read_text()
        assert src.count(old) == 1, old
        (dst / f).write_text(src.replace(old, new))
    return dst


BREAKS = [  # (file, old, new): part 1 must catch each
    ('stock-diff.js', "if (/[.eE]/.test(m[0])) return", "if (false) return"),
    ('stock-diff.js', "!s ? 'added' : s[0] === c || s[1] === c ? 'same' : 'changed'", "!s ? 'added' : s[1] === c ? 'same' : 'changed'"),
    ('stock-diff.js', "!have[k.toLowerCase()]) out.files.missing.push(k);", "false) out.files.missing.push(k);"),
    ('stock-diff.js', "return own(d, c) ? d[c] : null; }", "return own(d, c) ? d[c] : '1.2'; }"),
    ('stock-diff.js', "else if (st[i] === h) o.same++;", "else if (true) o.same++;"),
    ('stock-diff.js', "removed: Math.max(0, st.length - m.length) };", "removed: 0 };"),
    ('stock-diff.js', "version: Object.keys(all[wn]).length === 1 ? 'both' : v,", "version: v,"),
    ('stock-diff.js', "JSON.stringify(item, skipSigns))).slice(2); }", "JSON.stringify(item, skipSigns))).slice(0, 6); }"),
    ('stock-diff.js', "      \"weapons.zrd\": {", "      \"weapons.zrdx\": {"),
    ('stock-diff.js', "    if (!/\\.zrd$/i.test(base)) base += '.zrd';", ""),
    ('turret-edit.js', "if (st.file.state === 'stock') return", "if (true) return"),
]
PAGE_BREAKS = [  # part 2 must catch each
    ('weapon-check.js', "      if (already.length) results.appendChild(root.StockDiff.panel(already));\n\n", "\n"),
    ('mech-check.js', "      if (already.length) results.appendChild(root.StockDiff.panel(already));\n", "\n"),
    ('turret-edit.js', "if (was === 'changed' || was === 'added') nameCell", "if (false) nameCell"),
    ('stock-diff.js', "JSON.stringify(item, skipSigns)", "JSON.stringify(item)"),
    ('gamez-check.js', "      compareStock(spot);\n", "\n"),
    ('gamez-edit.js', "      if (already) work.appendChild(root.StockDiff.panel(already, 'Already changed in this world'));\n", "\n"),
    ('stock-diff.js', "      p.textContent = g.head;\n", "\n"),
    ('weapon-check.js', "    if (state.dll !== null) {\n      var v = sd.dll(state.dll);", "    if (false) {\n      var v = sd.dll(state.dll);"),
]


def main(argv):
    if not all((d / 'zbd' / 'reader.zbd').is_file() and (d / 'Mech3Msg.dll').is_file() for d in DIRS):
        print('no game/mw3-1.0 and game/mw3-1.2: this test needs the game\'s own files, so it was skipped')
        return 0
    chrome, node = page_kit.find_chrome(arg(argv, '--chrome')), page_kit.find_node()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        spec, want = inputs(tmp)
        web = copy_web(tmp / 'web' / 'web')
        failures = check_node(web, tmp, spec, want)
        print('node:', 'tables, every reader file and world of 1.0 and 1.2, the DLLs, JSON, edits as wanted'
              if not failures else 'failures')
        page = None
        if chrome and node:
            server = page_kit.serve(tmp)
            proc, port = page_kit.start_chrome(chrome, tmp / 'profile')
            page = (server, proc, port)
            url = lambda folder: f'http://127.0.0.1:{server.server_address[1]}/{folder}/web/index.html'  # noqa: E731
            page_bad = check_page(node, port, url('web'), tmp / 'files', want)
            print('page:', 'every section\'s list shown' if not page_bad else 'failures')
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
            only = [int(x) for x in arg(argv, '--breaks', '').split(',') if x]  # node breaks n, page breaks 100+n
            for k, b in enumerate(BREAKS):
                if only and k not in only:
                    continue
                caught = check_node(copy_web(tmp / f'break{k}' / 'web', b), tmp, spec, want)
                print(f'break {b[1].strip()[:60]!r}: {"caught: " + caught[0][:110] if caught else "MISSED"}')
                if not caught:
                    missed.append(b[1].strip()[:60])
            if page:
                for k, b in enumerate(PAGE_BREAKS):
                    if only and 100 + k not in only:
                        continue
                    copy_web(tmp / f'pbreak{k}' / 'web', b)
                    caught = check_page(node, page[2], url(f'pbreak{k}'), tmp / 'files', want)
                    print(f'page break {b[1].strip()[:60]!r}: {"caught: " + caught[0][:110] if caught else "MISSED"}')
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


def arg(argv, name, default=None):
    return argv[argv.index(name) + 1] if name in argv else default


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
