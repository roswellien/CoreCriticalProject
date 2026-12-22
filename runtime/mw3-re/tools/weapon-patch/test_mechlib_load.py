#!/usr/bin/env python3
"""The node mover's mechlib.zbd as the rebuild loads it (BT-166): the game's mechlib.zbd with the Mad Cat's left knee
moved down and back, its left foot moved out, and each firepoint moved, all by the page's code (mechlib-edit.js, packed
by the page's wasm), put in a folder that mw3tests' mech_build_moved_nodes_c1m1_headless mounts in front of the game
(MW3_MECHLIB_MOD). That test launches c1m1's Mad Cat and checks the left leg's thigh and calf lengths and stance
(0x004637b0) and every weapon's firepoint place (0x0046cb80) against want.txt, which this script writes from the moved
model (edit_mechlib.py's leg_lengths and the firepoints' places).

Then the break: the game's own mechlib.zbd in the folder with the same want.txt; the test must fail.

    python3 tools/weapon-patch/test_mechlib_load.py [--game GAME] [--build BUILD] [--no-breaks]

GAME defaults to game/mw3-1.2 at the top of the repository, BUILD to build. Runs mw3tests under run_capped.py with no
sound, the right folder through the test ledger; every file it makes goes to a temporary folder. The game's files are
read, never changed.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOP = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))
import edit_mechlib as E  # noqa: E402

TEST = 'mech_build_moved_nodes_c1m1_headless'

MOVE_RUN = r'''
const fs = require('fs'), path = require('path');
const [web, zbd, out] = process.argv.slice(1);
const Z = require(path.join(web, 'gamez-zbd.js')), ME = require(path.join(web, 'mechlib-edit.js'));
Z.load(fs.readFileSync(path.join(web, 'mech3ax-gamez.wasm'))).then((z) => {
  const files = z.mechlibUnpack(new Uint8Array(fs.readFileSync(zbd))), models = {};
  ME.modelNames('madcat').forEach((f) => { models[f] = JSON.parse(files[f]); });
  ME.moveNode(models, 'madcat', 'lcalf', [0, -0.4, 0.15], null, false, null);
  ME.moveNode(models, 'madcat', 'lfoot', [-0.25, 0, 0.1], null, false, null);
  ME.nodeTree(models['mech_madcat.flt.json']).filter((t) => t.kind === 'firepoint').forEach((t, k) => {
    ME.moveNode(models, 'madcat', t.name, [0.05 * (k % 3), 0.1, -0.07], null, false, null);
  });
  Object.keys(models).forEach((f) => { files[f] = ME.toJson(models[f]); });
  fs.mkdirSync(path.join(out, 'zbd'), { recursive: true });
  fs.writeFileSync(path.join(out, 'zbd', 'mechlib.zbd'), z.mechlibPack(files));
  fs.writeFileSync(path.join(out, 'model.json'), ME.toJson(models['mech_madcat.flt.json']));
}).catch((e) => { console.error(e); process.exit(1); });
'''


def want_text(model):
    thigh, calf = E.leg_lengths(model)[0]
    hip_x = E.place_of(model['nodes'][E.named(model, 'lfoot')[0]])[0]
    lines = [f'{thigh:.6f} {calf:.6f} {hip_x:.6f}']
    for t in E.node_tree(model):
        if t['kind'] == 'firepoint':
            lines.append(f'{t["name"]} ' + ' '.join(f'{v:.6f}' for v in t['place']))
    return '\n'.join(lines) + '\n'


def run_test(build, mod, brk):
    env = dict(os.environ, SDL_AUDIO_DRIVER='dummy', MW3_MECHLIB_MOD=str(mod))
    cap = [sys.executable, str(TOP / 'tests' / 'differential' / 'run_capped.py'), '--mem-gb', '6', '--secs', '900', '--']
    if brk:
        env['MW3_TEST'] = TEST
        cmd = cap + [str(build / 'mw3tests')]
    else:
        cmd = cap + [sys.executable, str(TOP / 'tools' / 'test_ledger.py'), 'run', str(build / 'mw3tests'),
                     '--tests', TEST, '--programs', 'mw3']
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=1000)
    return r.returncode == 0, r.stdout + r.stderr


def main(argv):
    def arg(name, default):
        return Path(argv[argv.index(name) + 1]) if name in argv else default
    game, build = arg('--game', TOP / 'game' / 'mw3-1.2'), arg('--build', TOP / 'build')
    zbd = game / 'zbd' / 'mechlib.zbd'
    if not zbd.is_file():
        print(f'no {zbd}: skipped')
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        mod = Path(tmp) / 'moved'
        subprocess.run(['node', '-e', MOVE_RUN, str(HERE / 'web'), str(zbd), str(mod)], check=True, timeout=600)
        want = want_text(json.loads((mod / 'model.json').read_text()))
        (mod / 'want.txt').write_text(want)
        print('want: ' + want.splitlines()[0] + f', {len(want.splitlines()) - 1} firepoints')
        ok, out = run_test(build, mod, False)
        print('\n'.join(x for x in out.splitlines() if x.startswith('  ') or 'FAIL' in x or 'pass' in x.lower())[-2500:])
        print(f'the moved Mad Cat as the rebuild builds it: {"pass" if ok else "FAILED"}')
        if not ok or '--no-breaks' in argv:
            return 0 if ok else 1
        stock = Path(tmp) / 'stock'
        (stock / 'zbd').mkdir(parents=True)
        shutil.copyfile(zbd, stock / 'zbd' / 'mechlib.zbd')
        (stock / 'want.txt').write_text(want)
        ok, out = run_test(build, stock, True)
        fails = [x for x in out.splitlines() if 'FAIL' in x or 'EXPECT' in x]
        print(f'break stock mechlib: {"MISSED" if ok else "caught: " + "; ".join(fails[:4])}')
        return 1 if ok else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
