#!/usr/bin/env node
/* The STOCK table of web/missile-edit.js: the checksums (crc32) of each file, each weapon and each turret in the
 * English game's zbd/reader.zbd, 1.0's and 1.2's. Only checksums go in the page, never the game's data.
 *
 *   node tools/weapon-patch/make_stock_sums.js READER_1.0 READER_1.2 [--write]
 *
 * Prints the table; with --write, puts it in web/missile-edit.js between its STOCK BEGIN and STOCK END lines.
 * test_missile_edit.py checks the table in the page against this on the game's files. */
'use strict';
var fs = require('fs'), path = require('path');
var R = require('./web/reader-zbd.js'), M = require('./web/missile-edit.js');

function table(p10, p12) {
  var a = M.sums(R.readArchive(new Uint8Array(fs.readFileSync(p10))));
  var b = M.sums(R.readArchive(new Uint8Array(fs.readFileSync(p12))));
  var out = {};
  ['files', 'weapons', 'turrets'].forEach(function (k) {
    out[k] = {};
    var names = Object.keys(a[k]);
    Object.keys(b[k]).forEach(function (n) { if (names.indexOf(n) < 0) names.push(n); });
    names.forEach(function (n) { out[k][n] = [a[k][n] || '', b[k][n] || '']; });
  });
  return out;
}

function text(t) {
  var lines = ['  var STOCK = {'];
  ['files', 'weapons', 'turrets'].forEach(function (k, i) {
    lines.push('    ' + k + ': {');
    var names = Object.keys(t[k]);
    names.forEach(function (n, j) {
      lines.push('      ' + JSON.stringify(n) + ': ' + JSON.stringify(t[k][n]).replace(',', ', ') + (j + 1 < names.length ? ',' : ''));
    });
    lines.push('    }' + (i < 2 ? ',' : ''));
  });
  lines.push('  };');
  return lines.join('\n');
}

if (require.main === module) {
  var args = process.argv.slice(2), write = args.indexOf('--write') >= 0;
  args = args.filter(function (x) { return x !== '--write'; });
  if (args.length !== 2) { console.error('usage: make_stock_sums.js READER_1.0 READER_1.2 [--write]'); process.exit(2); }
  var t = text(table(args[0], args[1]));
  if (!write) { console.log(t); process.exit(0); }
  var page = path.join(__dirname, 'web', 'missile-edit.js'), src = fs.readFileSync(page, 'utf8');
  var re = /(\/\* STOCK BEGIN \*\/\n)[\s\S]*?(\n  \/\* STOCK END \*\/)/;
  if (!re.test(src)) { console.error('no STOCK BEGIN / STOCK END in ' + page); process.exit(1); }
  fs.writeFileSync(page, src.replace(re, function (m, a, b) { return a + t + b; }));
  console.log('wrote the table to ' + page);
}
module.exports = { table: table, text: text };
