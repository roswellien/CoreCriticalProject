/* MechWarrior 3 weapons.json check: the rules of check_weapons.py, in the browser.
 * Everything runs here: the files are read with FileReader and never sent anywhere or kept.
 * test_weapon_check.py runs this file under Node beside check_weapons.py and wants the same output from both;
 * each rule's report line carries a `rule:` tag the two share. */
(function (root) {
  'use strict';

  var OLD_ROWS = 37, MAX_ROWS = 127, MAX_ROWS_PATCHED = 49, MAX_FAMILY = 14, MAX_NAME = 31;
  var TECH = { none: 0, clan: 1, sphere: 2, both: 3 };
  var TECH_KEYS = [[1, 'clan'], [2, 'sphere']];

  // ---- Python's repr and shlex, as patch_weapons.parse_rows uses them ----

  function pyRepr(s) {
    var q = (s.indexOf("'") >= 0 && s.indexOf('"') < 0) ? '"' : "'";
    var out = q;
    for (var i = 0; i < s.length; i++) {
      var c = s[i], n = s.charCodeAt(i);
      if (c === '\\') out += '\\\\';
      else if (c === q) out += '\\' + q;
      else if (c === '\t') out += '\\t';
      else if (c === '\n') out += '\\n';
      else if (c === '\r') out += '\\r';
      else if (n < 0x20 || (n >= 0x7f && n <= 0xa0) || n === 0xad) out += '\\x' + ('0' + n.toString(16)).slice(-2);
      else if (n === 0x2028 || n === 0x2029) out += '\\u' + n.toString(16);
      else out += c;
    }
    return out + q;
  }

  function shlexSplit(line) {  // shlex.split(line, comments=True)
    var WS = ' \t\r\n', QUOTES = '\'"', out = [], i = 0, n = line.length;
    for (;;) {
      var token = '', quoted = false, state = ' ', escaped = null;
      for (;;) {
        var c = i < n ? line[i++] : null;
        if (state === ' ') {
          if (c === null) { state = null; break; }
          if (WS.indexOf(c) >= 0) { if (token || quoted) break; continue; }
          if (c === '#') { i = n; continue; }
          if (c === '\\') { escaped = 'a'; state = c; continue; }
          if (QUOTES.indexOf(c) >= 0) { state = c; continue; }
          token = c; state = 'a';
        } else if (state === '"' || state === "'") {
          quoted = true;
          if (c === null) throw new Error('No closing quotation');
          if (c === state) state = 'a';
          else if (c === '\\' && state === '"') { escaped = state; state = c; }
          else token += c;
        } else if (state === '\\') {
          if (c === null) throw new Error('No escaped character');
          if (QUOTES.indexOf(escaped) >= 0 && c !== state && c !== escaped) token += state;
          token += c; state = escaped;
        } else {  // 'a'
          if (c === null) { state = null; break; }
          if (WS.indexOf(c) >= 0) { state = ' '; if (token || quoted) break; continue; }
          if (c === '#') { i = n; state = ' '; if (token || quoted) break; continue; }
          if (QUOTES.indexOf(c) >= 0) { state = c; continue; }
          if (c === '\\') { escaped = 'a'; state = c; continue; }
          token += c;
        }
      }
      if (!quoted && token === '') return out;  // shlex's end: None
      out.push(token);
      if (state === null) return out;
    }
  }

  function splitlines(text) {  // str.splitlines()
    if (text === '') return [];
    var parts = text.split(/\r\n|[\n\r\x0b\x0c\x1c\x1d\x1e\x85\u2028\u2029]/);
    if (/(\r\n|[\n\r\x0b\x0c\x1c\x1d\x1e\x85\u2028\u2029])$/.test(text)) parts.pop();
    return parts;
  }

  function int0(s) {  // int(s, 0) for a string INT0 accepts
    s = s.trim().replace(/_/g, '');
    var sign = 1;
    if (s[0] === '+' || s[0] === '-') { if (s[0] === '-') sign = -1; s = s.slice(1); }
    var p = s.slice(0, 2).toLowerCase();
    var v = p === '0x' ? parseInt(s.slice(2), 16) : p === '0o' ? parseInt(s.slice(2), 8) :
      p === '0b' ? parseInt(s.slice(2), 2) : parseInt(s, 10);
    return sign * v;
  }

  // ---- JSON with line numbers ----

  function JsonError(line, column, what) { this.line = line; this.column = column; this.what = what; }
  var NUMBER = /-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?/y;
  var ESCAPES = { '"': '"', '\\': '\\', '/': '/', b: '\b', f: '\f', n: '\n', r: '\r', t: '\t' };

  function parseJson(text) {
    if (text[0] === '\ufeff') text = text.slice(1);
    var pos = 0, line = 1, lineStart = 0, n = text.length;
    function fail(what, at) { throw new JsonError(line, (at === undefined ? pos : at) - lineStart + 1, what); }
    function skip() {
      while (pos < n && ' \t\r\n'.indexOf(text[pos]) >= 0) {
        if (text[pos] === '\n') { line++; lineStart = pos + 1; }
        pos++;
      }
    }
    function value() {
      skip();
      if (pos >= n) fail('the file ends where a value should be');
      var c = text[pos];
      if (c === '[') {
        var start = line, items = [];
        pos++;
        skip();
        if (pos < n && text[pos] === ']') { pos++; return { kind: 'list', value: items, line: start, end: line }; }
        for (;;) {
          items.push(value());
          skip();
          if (pos >= n) fail('the file ends inside a list: a ] is missing');
          if (text[pos] === ',') {
            pos++;
            skip();
            if (pos < n && text[pos] === ']') fail('a comma right before ]: delete the comma');
            continue;
          }
          if (text[pos] === ']') { pos++; return { kind: 'list', value: items, line: start, end: line }; }
          fail('expected , or ] here: a comma may be missing');
        }
      }
      if (c === '"') {
        var from = pos, out = '';
        pos++;
        for (;;) {
          if (pos >= n || text[pos] === '\n') fail('a string isn\'t closed: a " is missing', from);
          var ch = text[pos];
          if (ch === '"') { pos++; return { kind: 'str', value: out, line: line }; }
          if (ch === '\\') {
            var e = text.slice(pos + 1, pos + 2);
            if (Object.prototype.hasOwnProperty.call(ESCAPES, e)) { out += ESCAPES[e]; pos += 2; }
            else if (e === 'u' && /^[0-9a-fA-F]{4}$/.test(text.slice(pos + 2, pos + 6))) {
              out += String.fromCharCode(parseInt(text.slice(pos + 2, pos + 6), 16)); pos += 6;
            } else fail('a bad \\ escape in a string');
            continue;
          }
          if (ch.charCodeAt(0) < 0x20) fail('a control character inside a string');
          out += ch;
          pos++;
        }
      }
      if (c === '{') fail('a { here: this file uses only [ ] lists');
      NUMBER.lastIndex = pos;
      var m = NUMBER.exec(text);
      if (m && m[0].length > 0) { pos += m[0].length; return { kind: 'num', value: m[0], line: line }; }
      if (text.startsWith('null', pos)) {  // unzbd writes an empty list as null, and rezbd reads it back so
        pos += 4;
        return { kind: 'list', value: [], line: line, end: line };
      }
      ['true', 'false'].forEach(function (word) {
        if (text.startsWith(word, pos)) fail(word + ' here: rezbd takes no true or false');
      });
      fail('unexpected ' + pyRepr(c));
    }
    var root = value();
    skip();
    if (pos < n) fail('more text after the end of the file\'s list: a [ may be missing, or a ] doubled');
    return root;
  }

  // ---- the checks ----

  function problem(out, code, file, line, weapon, text, severity, names) {
    var p = { code: code, severity: severity || 'error', file: file, line: line, weapon: weapon, text: text };
    if (names !== undefined) p.names = names;
    out.push(p);
  }

  function describe(node) { return node.kind === 'str' ? '"' + node.value + '"' : node.kind === 'list' ? 'a list' : 'the number ' + node.value; }

  function isPairs(node) {
    var v = node.value;
    if (node.kind !== 'list' || v.length === 0 || v.length % 2) return false;
    for (var i = 0; i < v.length; i += 2) if (v[i].kind !== 'str' || v[i + 1].kind !== 'list') return false;
    return true;
  }

  function field(fields, key) {
    var v = fields.value;
    for (var i = 0; i < v.length - 1; i++) if (v[i].kind === 'str' && v[i].value === key) return v[i + 1];
    return null;
  }

  function hasString(node, key) {
    return node.kind === 'list' && node.value.some(function (x) { return x.kind === 'str' && x.value === key; });
  }

  function plural(n, one, many) { return n === 1 ? one : many; }

  function checkStructure(root, out) {
    var top;
    if (root.kind === 'list' && root.value.length === 1 && root.value[0].kind === 'list') top = root.value[0];
    else {
      problem(out, 'S2', 'weapons.json', root.line, null,  // rule:S2
        'The file should be one list holding VERSION and BALLISTICS, as unzbd writes it.');
      return { good: [], defs: new Map(), stray: [] };
    }
    var seen = new Map(), stray = [], late = [], items = top.value, i;
    for (i = 0; i < items.length; i += 2) {
      var key = items[i], val = i + 1 < items.length ? items[i + 1] : null;
      if (key.kind === 'str' && (key.value === 'VERSION' || key.value === 'BALLISTICS') && val !== null && val.kind === 'list') {
        if (seen.has(key.value)) {
          problem(out, 'S2', 'weapons.json', key.line, null,  // rule:S2
            key.value + ' is at the top level twice (first at line ' + seen.get(key.value).line + '). Keep one.');
        } else seen.set(key.value, key);
        continue;
      }
      if (seen.has('BALLISTICS') && key.kind === 'str' && val !== null && isPairs(val)) { stray.push(key); continue; }
      late.push([key, val]);
    }
    var ballistics = seen.has('BALLISTICS') ? items[items.indexOf(seen.get('BALLISTICS')) + 1] : null;

    var entries = [], defs = new Map(), fieldnames = new Set();
    if (ballistics !== null) {
      var v = ballistics.value;
      i = 0;
      while (i < v.length) {
        if (v[i].kind === 'str' && i + 1 < v.length && v[i + 1].kind === 'list') { entries.push([v[i], v[i + 1]]); i += 2; }
        else { entries.push([v[i], null]); i += 1; }
      }
      entries.forEach(function (e) {
        if (e[1] !== null && isPairs(e[1])) for (var j = 0; j < e[1].value.length; j += 2) fieldnames.add(e[1].value[j].value);
      });
    }

    if (stray.length) {
      var last = null;
      for (i = entries.length - 1; i >= 0; i--) if (entries[i][0].kind === 'str') { last = entries[i][0].value; break; }
      var n = stray.length, names = stray.map(function (s) { return s.value; });
      problem(out, 'S3', 'weapons.json', ballistics.end, last,  // rule:S3
        n + ' ' + plural(n, 'weapon is', 'weapons are') + ' outside the weapons list, so the game never reads ' +
        plural(n, 'it', 'them') + ': ' + names.join(', ') + '. A mech-lab row for one finds no definition and shows ' +
        '0 tons. The weapons list (BALLISTICS) closes early at line ' + ballistics.end +
        (last ? ', right after ' + last : '') +
        '. Look there for an extra ] or a pasted line, and move the closing ] back to the end of the list.',
        'error', names);
    }
    late.forEach(function (kv) {
      problem(out, 'S2', 'weapons.json', kv[0].line, null,  // rule:S2
        describe(kv[0]) + ' is at the top level, where only VERSION and BALLISTICS belong. The game ignores it.');
    });
    if (ballistics === null) {
      problem(out, 'S2', 'weapons.json', top.line, null,  // rule:S2
        'There is no BALLISTICS list, so the file has no weapons.');
    }
    if (!seen.has('VERSION')) {
      problem(out, 'S2', 'weapons.json', top.line, null,  // rule:S2
        'There is no VERSION entry at the top, as unzbd writes it.');
    }

    var good = [], firstSeen = new Map(), prev = null;
    entries.forEach(function (e, idx) {
      var name = e[0], fields = e[1];
      if (name.kind !== 'str') {
        problem(out, 'S4', 'weapons.json', name.line, prev,  // rule:S4
          'Entry ' + (idx + 1) + ' of the weapons list is ' + describe(name) + ', where a weapon name belongs.');
        return;
      }
      if (fields === null) {
        problem(out, 'S4', 'weapons.json', name.line, name.value,  // rule:S4
          '"' + name.value + '" in the weapons list is not followed by its list of fields.');
        return;
      }
      defs.set(name.value, fields);  // the last one wins, as in patch_weapons.weapon_defs
      if (fieldnames.has(name.value)) {
        problem(out, 'S5', 'weapons.json', name.line, name.value,  // rule:S5
          '"' + name.value + '" is a field name, not a weapon: it looks like part of ' +
          (prev ? 'the weapon above it (' + prev + ')' : 'a weapon') +
          ' pasted outside that weapon\'s list. The game would read it as a weapon called ' + name.value + '.');
        return;
      }
      if (!isPairs(fields)) {
        problem(out, 'S5', 'weapons.json', name.line, name.value,  // rule:S5
          name.value + ' isn\'t a weapon definition: its list should be field names, each followed by a list.');
        return;
      }
      if (firstSeen.has(name.value)) {
        problem(out, 'S6', 'weapons.json', name.line, name.value,  // rule:S6
          name.value + ' is in the weapons list twice (lines ' + firstSeen.get(name.value) + ' and ' + name.line + '). ' +
          'Keep one: which copy the game uses isn\'t certain.');
      } else firstSeen.set(name.value, name.line);
      var keys = new Map();
      for (var j = 0; j < fields.value.length; j += 2) {
        var f = fields.value[j];
        if (keys.has(f.value)) {
          problem(out, 'S7', 'weapons.json', f.line, name.value,  // rule:S7
            name.value + ' has ' + f.value + ' twice (lines ' + keys.get(f.value) + ' and ' + f.line + '). The shipped file has ' +
            'one such pair too, so it doesn\'t break the game, but check it\'s what you meant.', 'note');
        } else keys.set(f.value, f.line);
      }
      good.push([name, fields]);
      prev = name.value;
    });
    return { good: good, defs: defs, stray: stray };
  }

  var ROW_NAME = new RegExp('^[A-Za-z0-9_]{1,' + MAX_NAME + '}$');
  var INT0 = /^[+-]?(0[xX](_?[0-9a-fA-F])+|0[oO](_?[0-7])+|0[bB](_?[01])+|[1-9](_?[0-9])*|0(_?0)*)$/;

  function checkRows(text, out) {
    var rows = [];
    splitlines(text).forEach(function (line, k) {
      var number = k + 1, where = 'line ' + number + ': ', parts;
      try { parts = shlexSplit(line); } catch (e) {
        problem(out, 'R0', 'weapon-rows.txt', number, null, where + e.message);  // rule:R0
        return;
      }
      if (!parts.length) return;
      if (parts.length !== 5) {
        problem(out, 'R0', 'weapon-rows.txt', number, null,  // rule:R0
          where + 'wants name family tech ammo label, got ' + parts.length + ' fields');
        return;
      }
      var name = parts[0], family = parts[1], tech = parts[2], ammo = parts[3], label = parts[4], bad = null;
      if (!ROW_NAME.test(name)) bad = 'bad name ' + pyRepr(name);
      else if (!/^[0-9]+$/.test(family) || parseInt(family, 10) > MAX_FAMILY) bad = 'family ' + family + ' is not 0..' + MAX_FAMILY;
      else if (!Object.prototype.hasOwnProperty.call(TECH, tech)) bad = 'tech ' + tech + ' is not one of ' + Object.keys(TECH).join(', ');
      else if (ammo !== 'yes' && ammo !== 'no') bad = 'ammo ' + ammo + ' is not yes or no';
      else if (!INT0.test(label.trim())) bad = 'label ' + label + ' is not a message id';
      else if (!(int0(label) > 0 && int0(label) < 0x10000)) bad = 'message id ' + label + ' is out of range';
      if (bad) {
        problem(out, 'R0', 'weapon-rows.txt', number, null, where + bad);  // rule:R0
        return;
      }
      rows.push({ name: name, family: parseInt(family, 10), tech: TECH[tech], techname: tech,
        ammo: ammo === 'yes', label: int0(label), line: number });
    });
    return rows;
  }

  // ---- Mech3Msg.dll ----

  function messageIds(dll) {  // patch_weapons.message_ids: [lo, hi] ranges, or the reason it can't be read
    var dv = new DataView(dll.buffer, dll.byteOffset, dll.byteLength);
    function at(o, size) {  // struct.unpack_from: a negative offset counts from the end
      if (o < 0) o += dll.length;
      if (o < 0 || o + size > dll.length) throw new RangeError('out of the file');
      return o;
    }
    function u32(o) { return dv.getUint32(at(o, 4), true); }
    function u16(o) { return dv.getUint16(at(o, 2), true); }
    try {
      if (dll.length < 2 || dll[0] !== 0x4d || dll[1] !== 0x5a) return { why: 'it isn\'t a Windows DLL' };
      var pe = u32(0x3c);
      if (!(pe + 4 <= dll.length && dll[pe] === 0x50 && dll[pe + 1] === 0x45 && dll[pe + 2] === 0 && dll[pe + 3] === 0)) {
        return { why: 'it isn\'t a Windows DLL' };
      }
      var count = u16(pe + 6), table = pe + 24 + u16(pe + 20), va = null, raw = null;
      for (var i = 0; i < count; i++) {
        var nm = '';
        for (var k = 0; k < 8; k++) nm += String.fromCharCode(dll[table + i * 40 + k] || 0);  // a slice: short, never an error
        if (nm.replace(/\0+$/, '') === '.rsrc') { va = u32(table + i * 40 + 12); raw = u32(table + i * 40 + 20); break; }
      }
      if (va === null) return { why: 'it has no resources' };
      var entries = function (o) {
        var named = u16(o + 12), ids = u16(o + 14), list = [];
        for (var j = 0; j < named + ids; j++) list.push([u32(o + 16 + 8 * j), u32(o + 16 + 8 * j + 4)]);
        return list;
      };
      var ranges = [];
      entries(raw).forEach(function (kind) {
        if (kind[0] !== 11) return;  // RT_MESSAGETABLE
        entries(raw + (kind[1] & 0x7fffffff)).forEach(function (sub) {
          entries(raw + (sub[1] & 0x7fffffff)).forEach(function (leaf) {
            var p = u32(raw + leaf[1]) - va + raw, blocks = u32(p);
            for (var b = 0; b < blocks; b++) ranges.push([u32(p + 4 + 12 * b), u32(p + 8 + 12 * b)]);
          });
        });
      });
      return { ranges: ranges };
    } catch (e) {
      if (e instanceof RangeError) return { why: 'its resources can\'t be read' };
      throw e;
    }
  }

  function inRanges(ranges, id) { return ranges.some(function (r) { return r[0] <= id && id <= r[1]; }); }

  function latin1(bytes) {
    var s = '';
    for (var i = 0; i < bytes.length; i += 8192) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));
    return s;
  }

  function dllKnows(dllText, value) {
    for (var i = 0; i < value.length; i++) if (value.charCodeAt(i) > 255) return false;
    return dllText.indexOf('\0' + value + '\0') >= 0;
  }

  // ---- all of it ----

  function check(weaponsText, rowsText, dll) {
    var out = [], summary = { weapons: null, rows: null }, s = { good: [], defs: new Map(), stray: [] };
    var haveJson = weaponsText !== null && weaponsText !== undefined;
    if (haveJson) {
      var root = null;
      try { root = parseJson(weaponsText); } catch (e) {
        if (!(e instanceof JsonError)) throw e;
        problem(out, 'S1', 'weapons.json', e.line, null,  // rule:S1
          'weapons.json isn\'t valid JSON at line ' + e.line + ', column ' + e.column + ': ' + e.what + '. ' +
          'rezbd won\'t take it.');
        haveJson = false;
      }
      if (root !== null) { s = checkStructure(root, out); summary.weapons = s.good.length; }
    }
    out.sort(function (a, b) { return (a.code !== 'S3') - (b.code !== 'S3'); });  // the early-closed list first

    var ids = null;
    if (dll !== null && dll !== undefined) {
      var m = messageIds(dll);
      if (m.why) {
        problem(out, 'D0', 'Mech3Msg.dll', null, null,  // rule:D0
          'Mech3Msg.dll can\'t be checked: ' + m.why + '. Its ids and names were not checked.');
      } else ids = m.ranges;
    }
    if (ids !== null && haveJson) {
      var dllText = latin1(dll);
      s.good.forEach(function (g) {
        ['DESC', 'MILITARY_NAME'].forEach(function (key) {
          var v = field(g[1], key);
          if (v === null) return;
          var value = v.value.length ? v.value[0] : null;
          if (value === null || value.kind !== 'str' || !dllKnows(dllText, value.value)) {
            var shown = value !== null && value.kind === 'str' ? value.value : '(not a name)';
            problem(out, 'D2', 'weapons.json', (value || v).line, g[0].value,  // rule:D2
              g[0].value + ': ' + key + ' ' + shown + ' isn\'t in this Mech3Msg.dll, so the game finds no text ' +
              'for it (README.md\'s warning). Check against the Mech3Msg.dll you play with.');
          }
        });
      });
    }

    if (rowsText !== null && rowsText !== undefined) {
      var rows = checkRows(rowsText, out);
      summary.rows = rows.length;
      var strayNames = new Set(s.stray.map(function (x) { return x.value; }));
      var lower = new Map();
      s.defs.forEach(function (_, k) { lower.set(k.toLowerCase(), k); });
      var seen = new Map();
      rows.forEach(function (row) {
        var name = row.name, line = row.line;
        if (seen.has(name.toLowerCase())) {
          problem(out, 'R4', 'weapon-rows.txt', line, name,  // rule:R4
            name + ' is in weapon-rows.txt twice (lines ' + seen.get(name.toLowerCase()) + ' and ' + line + '); the lab\'s ' +
            'names ignore case.');
        } else seen.set(name.toLowerCase(), line);
        if (haveJson) {
          var fields = s.defs.has(name) ? s.defs.get(name) : null;
          if (fields === null) {
            var text = name + ' (weapon-rows.txt line ' + line + ') has no definition in the weapons list. Names must ' +
              'match exactly, case too.';
            if (strayNames.has(name)) text += ' It is in the file, but outside the weapons list (see the first problem).';
            else if (lower.has(name.toLowerCase())) text += ' The list has ' + lower.get(name.toLowerCase()) + '.';
            problem(out, 'R1', 'weapon-rows.txt', line, name, text);  // rule:R1
            return;
          }
          var mass = field(fields, 'MASS');
          if (mass === null || mass.kind !== 'list') {
            problem(out, 'R2', 'weapon-rows.txt', line, name,  // rule:R2
              name + ': its definition has no MASS, so the lab has no weight or slots for it.');
            return;
          }
          TECH_KEYS.forEach(function (tk) {
            if ((row.tech & tk[0]) && !hasString(mass, tk[1])) {
              problem(out, 'R2', 'weapon-rows.txt', line, name,  // rule:R2
                name + ': the row says ' + row.techname + ', which needs MASS ' + tk[1] + ' in its definition ' +
                '(weapons.json line ' + mass.line + '), and it has none.');
            }
          });
          if (row.ammo !== hasString(mass, 'ammo')) {
            problem(out, 'R3', 'weapon-rows.txt', line, name,  // rule:R3
              name + ': the row says ammo ' + (row.ammo ? 'yes' : 'no') + ', but its MASS ' +
              (row.ammo ? 'has no' : 'has an') + ' ammo entry (weapons.json line ' + mass.line + '). In ' +
              'every row the game has, ammo yes goes with a MASS ammo entry.');
          }
        }
        if (ids !== null && !inRanges(ids, row.label)) {
          problem(out, 'D1', 'weapon-rows.txt', line, name,  // rule:D1
            name + ': label 0x' + row.label.toString(16) + ' isn\'t in this Mech3Msg.dll\'s message table, so the lab ' +
            'finds no name for it (README.md\'s warning). Check against the Mech3Msg.dll you play with.');
        }
      });
      var n = rows.length;
      if (OLD_ROWS + n > MAX_ROWS) {
        problem(out, 'R5', 'weapon-rows.txt', null, null,  // rule:R5
          (OLD_ROWS + n) + ' weapons is over the limit of ' + MAX_ROWS + ': the game\'s ' + OLD_ROWS + ' and ' + n + ' rows. ' +
          'Remove ' + (OLD_ROWS + n - MAX_ROWS) + '.');
      } else if (OLD_ROWS + n > MAX_ROWS_PATCHED) {
        problem(out, 'R6', 'weapon-rows.txt', null, null,  // rule:R6
          n + ' rows is fine for the stand-in DLL (up to ' + (MAX_ROWS - OLD_ROWS) + '), but more than the patched ' +
          'copy takes (' + (MAX_ROWS_PATCHED - OLD_ROWS) + ' rows, ' + MAX_ROWS_PATCHED + ' weapons in all).', 'note');
      }
    }
    return { problems: out, summary: summary };
  }

  var api = { check: check, parseJson: parseJson, shlexSplit: shlexSplit, pyRepr: pyRepr, splitlines: splitlines };
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  root.WeaponCheck = api;

  // ---- the page ----

  if (typeof document === 'undefined') return;

  var SLOTS = [
    { key: 'weapons', file: 'weapons.json', what: 'from unzbd (needed)', accept: '.json,application/json', text: true },
    { key: 'rows', file: 'weapon-rows.txt', what: 'your rows (optional)', accept: '.txt,text/plain', text: true },
    { key: 'dll', file: 'Mech3Msg.dll', what: 'the one you play with (optional)', accept: '.dll', text: false }
  ];

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function decode(buf) { return new TextDecoder('utf-8').decode(buf); }  // drops a BOM, as read_text() in check_weapons.py

  function start(box) {
    var state = { weapons: null, rows: null, dll: null }, names = {}, ui = {};
    box.classList.add('wcheck');
    box.textContent = '';

    var slots = el('div', 'wc-slots');
    SLOTS.forEach(function (slot) {
      var card = el('div', 'wc-slot'), input = el('input');
      input.type = 'file';
      input.accept = slot.accept;
      input.id = 'wc-file-' + slot.key;
      input.className = 'wc-input';
      var label = el('label', 'wc-drop');
      label.htmlFor = input.id;
      label.appendChild(el('span', 'wc-name display', slot.file));
      label.appendChild(el('span', 'wc-what', slot.what));
      var status = el('span', 'wc-status', 'Drop it here, or click to choose');
      label.appendChild(status);
      card.appendChild(input);
      card.appendChild(label);
      var bar = el('div', 'wc-bar');
      if (slot.text) {
        var pasteBtn = el('button', 'wc-btn', 'Paste instead');
        pasteBtn.type = 'button';
        var area = el('textarea', 'wc-paste');
        area.hidden = true;
        area.spellcheck = false;
        area.setAttribute('aria-label', 'Paste ' + slot.file + ' here');
        area.placeholder = 'Paste ' + slot.file + ' here';
        pasteBtn.addEventListener('click', function () {
          area.hidden = !area.hidden;
          if (!area.hidden) area.focus();
        });
        area.addEventListener('input', function () {
          set(slot.key, area.value === '' ? null : area.value, area.value === '' ? null : 'pasted');
        });
        bar.appendChild(pasteBtn);
        ui[slot.key + 'Area'] = area;
      }
      var clear = el('button', 'wc-btn', 'Clear');
      clear.type = 'button';
      clear.addEventListener('click', function () {
        input.value = '';
        if (ui[slot.key + 'Area']) ui[slot.key + 'Area'].value = '';
        set(slot.key, null, null);
      });
      bar.appendChild(clear);
      card.appendChild(bar);
      if (ui[slot.key + 'Area']) card.appendChild(ui[slot.key + 'Area']);
      input.addEventListener('change', function () { if (input.files[0]) load(slot, input.files[0]); });
      ['dragenter', 'dragover'].forEach(function (t) {
        label.addEventListener(t, function (e) { e.preventDefault(); card.classList.add('wc-over'); });
      });
      ['dragleave', 'drop'].forEach(function (t) {
        label.addEventListener(t, function () { card.classList.remove('wc-over'); });
      });
      label.addEventListener('drop', function (e) {
        e.preventDefault();
        e.stopPropagation();
        if (e.dataTransfer.files[0]) load(slot, e.dataTransfer.files[0]);
      });
      ui[slot.key] = status;
      slots.appendChild(card);
    });
    box.appendChild(slots);

    // Files dropped anywhere else on the tool go where their names say.
    box.addEventListener('dragover', function (e) { e.preventDefault(); });
    box.addEventListener('drop', function (e) {
      e.preventDefault();
      Array.prototype.forEach.call(e.dataTransfer.files, function (f) {
        var n = f.name.toLowerCase();
        var slot = /\.dll$/.test(n) ? SLOTS[2] : /\.txt$/.test(n) ? SLOTS[1] : /\.json$/.test(n) ? SLOTS[0] : null;
        if (slot) load(slot, f);
      });
    });

    var results = el('div', 'wc-results');
    results.setAttribute('aria-live', 'polite');
    box.appendChild(results);
    box.appendChild(el('p', 'wc-private', 'Your files stay in your browser: nothing is uploaded or kept.'));

    function load(slot, f) {
      var r = new FileReader();
      r.onload = function () {
        var buf = new Uint8Array(r.result);
        if (slot.text && ui[slot.key + 'Area']) { ui[slot.key + 'Area'].value = ''; ui[slot.key + 'Area'].hidden = true; }
        set(slot.key, slot.text ? decode(buf) : buf, f.name + ', ' + f.size.toLocaleString() + ' bytes');
      };
      r.onerror = function () { ui[slot.key].textContent = 'Couldn\'t read ' + f.name; };
      r.readAsArrayBuffer(f);
    }

    function set(key, value, name) {
      state[key] = value;
      names[key] = name;
      ui[key].textContent = name || 'Drop it here, or click to choose';
      ui[key].parentNode.parentNode.classList.toggle('wc-has', !!name);
      render();
    }

    function context(file, line) {  // a few lines around the problem, from the file the person gave
      var text = file === 'weapons.json' ? state.weapons : file === 'weapon-rows.txt' ? state.rows : null;
      if (text === null || line === null) return null;
      var lines = file === 'weapons.json' ? text.replace(/^\ufeff/, '').split('\n') : splitlines(text);
      var pre = el('pre', 'wc-context');
      for (var k = Math.max(1, line - 3); k <= Math.min(lines.length, line + 2); k++) {
        var row = el('span', k === line ? 'wc-here' : '');
        row.appendChild(el('span', 'wc-ln', String(k)));
        row.appendChild(document.createTextNode(lines[k - 1].replace(/\r$/, '') + '\n'));
        pre.appendChild(row);
      }
      return pre;
    }

    function item(p) {
      var li = el('li', 'wc-p wc-' + p.severity);
      var head = el('div', 'wc-head');
      head.appendChild(el('span', 'wc-badge', p.severity === 'note' ? 'note' : 'problem'));
      if (p.line !== null) head.appendChild(el('span', 'wc-where', p.file + ' line ' + p.line));
      if (p.weapon) head.appendChild(el('span', 'wc-weapon', p.weapon));
      li.appendChild(head);
      li.appendChild(el('p', 'wc-text', p.text));
      var ctx = context(p.file, p.line);
      if (ctx) {
        var d = el('details', 'wc-show');
        d.appendChild(el('summary', '', 'Show the lines'));
        d.appendChild(ctx);
        li.appendChild(d);
      }
      return li;
    }

    function render() {
      results.textContent = '';
      if (state.weapons === null && state.rows === null) {
        results.appendChild(el('p', 'wc-hint', 'Give it weapons.json to start. Add weapon-rows.txt to check your rows, and ' +
          'Mech3Msg.dll to check the labels and DESC names.'));
        return;
      }
      var r = check(state.weapons, state.rows, state.dll), ps = r.problems;
      var errors = ps.filter(function (p) { return p.severity === 'error'; }).length;
      var parts = [];
      if (r.summary.weapons !== null) parts.push(r.summary.weapons + ' ' + plural(r.summary.weapons, 'weapon', 'weapons') + ' in the list');
      if (r.summary.rows !== null) parts.push(r.summary.rows + ' ' + plural(r.summary.rows, 'row', 'rows'));
      var sum = el('div', 'wc-summary ' + (errors ? 'wc-bad' : 'wc-good'));
      sum.appendChild(el('strong', 'display', errors ? errors + ' ' + plural(errors, 'problem', 'problems') : 'No problems found'));
      if (parts.length) sum.appendChild(el('span', '', parts.join(' · ')));
      results.appendChild(sum);

      var early = ps.filter(function (p) { return p.code === 'S3'; })[0];
      if (early) {
        var call = el('div', 'wc-early');
        call.appendChild(el('h3', 'display', 'The weapons list ends too early'));
        call.appendChild(el('p', '', early.names.length + ' ' + plural(early.names.length, 'weapon comes', 'weapons come') +
          ' after the end of the weapons list, so the game never sees ' + plural(early.names.length, 'it', 'them') +
          '. In the mech lab ' + plural(early.names.length, 'it shows', 'they show') + ' 0 tons. The list closes at line ' +
          early.line + (early.weapon ? ', right after ' + early.weapon : '') + ': look there for an extra ] or a pasted line.'));
        var ctx = context(early.file, early.line);
        if (ctx) call.appendChild(ctx);
        var d = el('details', 'wc-show');
        d.appendChild(el('summary', '', 'The ' + early.names.length + ' ' + plural(early.names.length, 'weapon', 'weapons') + ' outside the list'));
        d.appendChild(el('p', 'wc-names', early.names.join(', ')));
        d.open = early.names.length <= 8;
        call.appendChild(d);
        results.appendChild(call);
      }

      [['weapons.json', 'weapons.json'], ['weapon-rows.txt', 'weapon-rows.txt'], ['Mech3Msg.dll', 'Mech3Msg.dll']].forEach(function (g) {
        var mine = ps.filter(function (p) { return p.file === g[0] && p !== early; });
        if (!mine.length) return;
        var sec = el('section', 'wc-group');
        sec.appendChild(el('h3', 'display', g[1]));
        var ul = el('ul', 'wc-list');
        mine.sort(function (a, b) { return (a.severity === 'note') - (b.severity === 'note'); }).forEach(function (p) { ul.appendChild(item(p)); });
        sec.appendChild(ul);
        results.appendChild(sec);
      });

      var notes = [];
      if (state.weapons === null) notes.push('Without weapons.json, only the rows\' own lines were checked.');
      if (state.rows === null) notes.push('Add weapon-rows.txt to check your rows against the list.');
      if (state.dll === null) notes.push('Add the Mech3Msg.dll you play with to check the labels and every DESC and MILITARY_NAME.');
      notes.push('Not checked here: a row with the same name as one of the game\'s own weapons. The stand-in DLL checks that when the ' +
        'game starts, and proxy_install.py check does with your exe.');
      var ul2 = el('ul', 'wc-notes');
      notes.forEach(function (t) { ul2.appendChild(el('li', '', t)); });
      results.appendChild(ul2);
    }
    render();
  }

  function boot() {
    var box = document.getElementById('weapon-check');
    if (box) start(box);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})(typeof window !== 'undefined' ? window : globalThis);
