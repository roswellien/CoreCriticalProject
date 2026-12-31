#!/usr/bin/env node
/* The STOCK table of web/stock-diff.js: the checksums (crc32) of the English game's own files, 1.0's and 1.2's: every
 * reader file (.zrd) in every reader*.zbd, each weapon and turret of the main zbd/reader.zbd, and Mech3Msg.dll. Only
 * checksums go in the page, never the game's data.
 *
 *   node tools/weapon-patch/make_stock_sums.js GAME_1.0 GAME_1.2 [--write]
 *
 * GAME_1.0 and GAME_1.2 are installed game folders (each with zbd/ and Mech3Msg.dll). Prints the table; with --write,
 * puts it in web/stock-diff.js between its STOCK BEGIN and STOCK END lines, and writes web/stock-worlds.json: each
 * world's gamez.zbd, unpacked with the page's own mech3ax-gamez.wasm, as 3 bytes per texture, material, model and node. test_stock_diff.py checks the page's
 * table against this on the game's files. */
'use strict';
var fs = require('fs'), path = require('path');
var R = require('./web/reader-zbd.js'), S = require('./web/stock-diff.js');

function readers(dir) {  // every reader*.zbd under dir/zbd, as paths relative to dir, sorted
  var out = [];
  (function walk(d) {
    fs.readdirSync(d, { withFileTypes: true }).forEach(function (e) {
      var p = path.join(d, e.name);
      if (e.isDirectory()) walk(p);
      else if (/^reader.*\.zbd$/i.test(e.name)) out.push(path.relative(dir, p).split(path.sep).join('/'));
    });
  })(path.join(dir, 'zbd'));
  return out.sort();
}

function pairs(tree, key) {  // as stock-diff.js's
  function find(w) {
    for (var i = 0; i < w.items.length; i++) {
      var v = w.items[i];
      if (v.t === R.LIST) { var h = find(v); if (h) return h; } else if (v.t === R.STRING && v.s === key) return { at: w, i: i };
    }
    return null;
  }
  var h = find(tree), v = h ? h.at.items[h.i + 1] : null, out = [];
  if (!v || v.t !== R.LIST) return out;
  for (var i = 0; i + 1 < v.items.length; i += 2) {
    if (v.items[i].t === R.STRING && v.items[i + 1].t === R.LIST) out.push([v.items[i].s, v.items[i + 1]]);
  }
  return out;
}

function table(dirs) {
  var t = { places: [], zrd: {}, weapons: {}, turrets: {}, dll: {} };
  [['1.0', dirs[0]], ['1.2', dirs[1]]].forEach(function (vd, k) {
    var v = vd[0], dir = vd[1];
    readers(dir).forEach(function (rel) {
      var place = t.places.push(v + ' ' + rel) - 1;
      var arch = R.readArchive(new Uint8Array(fs.readFileSync(path.join(dir, rel))));
      arch.entries.forEach(function (e) {
        var byCrc = t.zrd[e.name] = t.zrd[e.name] || {}, c = S.crc32(e.data);
        (byCrc[c] = byCrc[c] || []).push(place);
        if (rel !== 'zbd/reader.zbd') return;
        var kind = e.name === 'weapons.zrd' ? ['weapons', 'BALLISTICS'] : e.name === 'aiTurrets.zrd' ? ['turrets', 'TURRET'] : null;
        if (!kind) return;
        pairs(R.readZrd(e.data), kind[1]).forEach(function (p) {
          var row = t[kind[0]][p[0]] = t[kind[0]][p[0]] || ['', ''];
          if (!row[k]) row[k] = S.crc32(R.writeZrd(p[1]));
        });
      });
    });
    var dll = path.join(dir, 'Mech3Msg.dll');
    if (fs.existsSync(dll)) t.dll[S.crc32(new Uint8Array(fs.readFileSync(dll)))] = v;
  });
  return t;
}

// stock-worlds.json: { worlds: { c1: { '1.2': { textures: base64, ... }, '1.0': ... } } }, 1.0 left out where it is
// the same as 1.2.
function worldsTable(dirs) {
  var G = require('./web/gamez-zbd.js');
  return G.load(fs.readFileSync(path.join(__dirname, 'web', 'mech3ax-gamez.wasm'))).then(function (z) {
    var out = { worlds: {} };
    fs.readdirSync(path.join(dirs[1], 'zbd')).sort().forEach(function (w) {
      var byV = {};
      [['1.2', dirs[1]], ['1.0', dirs[0]]].forEach(function (vd) {
        var f = path.join(vd[1], 'zbd', w, 'gamez.zbd');
        if (!fs.existsSync(f)) return;
        var files = z.unpack(new Uint8Array(fs.readFileSync(f))), one = {};
        S.KINDS.forEach(function (k) { one[k] = S.packHashes(JSON.parse(files[k + '.json']).map(S.itemHash)); });
        if (vd[0] === '1.0' && byV['1.2'] && S.KINDS.every(function (k) { return byV['1.2'][k] === one[k]; })) return;
        byV[vd[0]] = one;
      });
      if (Object.keys(byV).length) out.worlds[w] = byV;
    });
    return out;
  });
}

function text(t) {
  var j = JSON.stringify;
  function obj(o, ind, inner) {
    var keys = Object.keys(o);
    return '{\n' + keys.map(function (k, i) { return ind + '  ' + j(k) + ': ' + inner(o[k]) + (i + 1 < keys.length ? ',' : ''); }).join('\n') + '\n' + ind + '}';
  }
  return '  var STOCK = {\n' +
    '    places: [\n' + t.places.map(function (p, i) { return '      ' + j(p) + (i + 1 < t.places.length ? ',' : ''); }).join('\n') + '\n    ],\n' +
    '    zrd: ' + obj(t.zrd, '    ', function (v) { return j(v); }) + ',\n' +
    '    weapons: ' + obj(t.weapons, '    ', function (v) { return j(v); }) + ',\n' +
    '    turrets: ' + obj(t.turrets, '    ', function (v) { return j(v); }) + ',\n' +
    '    dll: ' + j(t.dll) + '\n  };';
}

if (require.main === module) {
  var args = process.argv.slice(2), write = args.indexOf('--write') >= 0;
  args = args.filter(function (x) { return x !== '--write'; });
  if (args.length !== 2) { console.error('usage: make_stock_sums.js GAME_1.0 GAME_1.2 [--write]'); process.exit(2); }
  var out = text(table(args));
  if (!write) { console.log(out); process.exit(0); }
  var page = path.join(__dirname, 'web', 'stock-diff.js'), src = fs.readFileSync(page, 'utf8');
  var re = /(\/\* STOCK BEGIN \*\/\n)[\s\S]*?(\n  \/\* STOCK END \*\/)/;
  if (!re.test(src)) { console.error('no STOCK BEGIN / STOCK END in ' + page); process.exit(1); }
  fs.writeFileSync(page, src.replace(re, function (m, a, b) { return a + out + b; }));
  console.log('wrote the table to ' + page + ' (' + out.length + ' characters)');
  worldsTable(args).then(function (w) {
    var f = path.join(__dirname, 'web', 'stock-worlds.json'), body = JSON.stringify(w) + '\n';
    fs.writeFileSync(f, body);
    console.log('wrote ' + f + ' (' + Object.keys(w.worlds).join(', ') + '; ' + body.length + ' characters)');
  });
}
module.exports = { table: table, text: text, worldsTable: worldsTable };
