/* MechWarrior 3 weapons.json check: the rules of check_weapons.py, in the browser.
 * Everything runs here: the files are read with FileReader and never sent anywhere or kept.
 * test_weapon_check.py runs this file under Node beside check_weapons.py and wants the same output from both;
 * each rule's report line carries a `rule:` tag the two share. */
(function (root) {
  'use strict';

  var OLD_ROWS = 37, MAX_ROWS = 127, MAX_ROWS_PATCHED = 49, MAX_FAMILY = 14, MAX_NAME = 31;
  var TECH = { none: 0, clan: 1, sphere: 2, both: 3 };
  var TECH_KEYS = [[1, 'clan'], [2, 'sphere']];

  // What the game reads in each block of weapons.zrd, and how (zwep_init.cpp 0x583880, weapon.cpp 0x4af5a0): v, the
  // read kind of each value (d a raw decimal, w a raw whole number, f/c any number, i a whole number, b a switch, or
  // a name kind); guard, a short list is ignored rather than misread; safe, a name read so a number is ignored.
  // check_weapons.py reads this block too; test_weapon_check.py holds it to the modding reference and the readers.
  var FIELDS = /*FIELDS*/{
   "names": {"text": "a name", "msg": "a message name", "snd": "a sound name", "anim": "an animation name",
             "wep": "a weapon name", "mdl": "a model name", "eff": "an effect name"},
   "soils": ["default", "water", "seafloor", "quicksand", "lava", "fire",
             "dirt", "mud", "grass", "concrete", "snow", "mech", "silt", "noslip"],
   "misnamed": {"BEAM": {"BOUNCE": "BOUNCES"}},
   "contexts": {
    "top": {
     "VERSION": {"v": ["w"], "is": 2},
     "LOCK_ON_WARNING": {"v": ["snd"]}, "NO_AMMO_WARNING": {"v": ["snd"]},
     "TRIGGER_INACTIVE": {"v": ["snd"]}, "WEAPON_INACTIVE": {"v": ["snd"]},
     "MAX_CRATER_RADIUS": {"v": ["f"]},
     "BALLISTICS": {"records": true}
    },
    "weapon": {
     "NAME": {"v": ["text"]}, "DESC": {"v": ["msg"]}, "MILITARY_NAME": {"v": ["msg"]},
     "ACCELERATION": {"v": ["f"]}, "AMMO_LIMIT": {"v": ["f"]},
     "BEAM": {"block": "BEAM"}, "CATCHES_FIRE": {"v": ["b"]}, "CRATER": {"block": "CRATER"},
     "DAMAGE": {"v": ["f"]}, "DETONATION_DISTANCE": {"v": ["d"]}, "DETONATE_AT_RANGE": {"v": ["b"]},
     "DETONATE_ON_WATER": {"v": ["b"]}, "DESTROY_ANIMATION": {"v": ["anim"]}, "RANDOM_DEVIATION": {"v": ["b"]},
     "EXPIRES": {"v": ["b"]}, "FIRE_RATE": {"v": ["d"]}, "FIXED_ROTATE": {"v": ["b"]}, "GRAVITY": {"v": ["d"]},
     "HIT_OWNER": {"v": ["b"]}, "IMPACT_PROXIMITY": {"v": ["d"]}, "IMPACT_TYPE": {"v": ["i"]},
     "INSTANT": {"v": ["b"]}, "LOCK_ON": {"v": ["d"]}, "LOCK_ON_LEAD": {"v": ["d", "d"], "min": 1, "guard": true},
     "MINE": {"v": ["b"]}, "MULTI_TARGET": {"v": ["b"]}, "QUICKSAND": {"block": "CRATER"}, "RANGE": {"v": ["d"]},
     "RANGE_MINIMUM": {"v": ["d", "d"]}, "RELATIVE_SPEED": {"v": ["b"]}, "REMOTE_DETONATE": {"v": ["b"]},
     "TETHER_GUIDED": {"v": ["b"]}, "TURN_RATE": {"v": ["f"]}, "TURN_SUSPEND_TIME": {"v": ["f"]},
     "PITCH_RATE": {"v": ["f"]}, "VELOCITY": {"v": ["d"]}, "RELOAD": {"v": ["b"]},
     "FIRE": {"block": "effect"}, "FLYOUT": {"block": "effect"}, "FLYOUT_HEALTH": {"v": ["w"]},
     "SHOW_ON_RADAR": {"v": ["b"]}, "IMPACT": {"block": "IMPACT"},
     "HEAT": {"v": ["d", "d"]}, "ZAPS_HUD": {"v": ["f", "f"], "min": 1}, "SALVO": {"block": "SALVO"},
     "MASS": {"block": "MASS"}, "BURST": {"block": "BURST"}, "ISNARC": {"v": ["b"]},
     "IMPACT_FORCE": {"v": ["f"]}, "RECOIL": {"v": ["f"]}, "U_FIRE_TIME": {"v": ["f"]},
     "U_RECHARGE_TIME": {"v": ["f"]}, "U_DESIGNATE_AIRSTRIKE": {"v": ["wep"], "safe": true},
     "U_LOOPED": {"v": ["snd"], "safe": true}, "U_RECHARGE_SND": {"v": ["snd"], "safe": true},
     "NAMESOUND": {"v": ["snd"]}
    },
    "BEAM": {
     "BOUNCES": {"v": ["b"]}, "TIMED_DAMAGE": {"v": ["b"]}, "ENERGY": {"v": ["f"]},
     "TIME_TO_MAX_RANGE": {"v": ["f"]}, "DAMAGE_AT_MAX_RANGE": {"v": ["f"]},
     "PULSE": {"v": ["d", "d", "d"], "guard": true}
    },
    "CRATER": {"points": {"v": ["c", "c"]}, "radius": {"v": ["c", "c"]}, "depth": {"v": ["c", "c"]}},
    "SALVO": {"count": {"v": ["i"]}, "delta": {"v": ["f"]}, "radius": {"v": ["f"]}, "delay": {"v": ["f"]},
              "truecount": {"v": ["i"]}},
    "MASS": {"clan": {"v": ["c", "c"]}, "sphere": {"v": ["c", "c"]}, "ammo": {"v": ["i"]}},
    "BURST": {"wep": {"v": ["wep"], "safe": true}, "count": {"v": ["i"]}, "radius": {"v": ["f"]}},
    "IMPACT": {
     "ANIMATION_ALWAYS": {"v": [], "min": 0},
     "FREEZE": {"v": ["d", "d", "d", "d", "d", "d"], "guard": true},
     "HEAT": {"v": ["d", "d", "d", "d", "d", "d"], "guard": true},
     "DESIGNATE": {"v": ["d", "d", "d", "d", "d", "d"], "guard": true},
     "KILL_ANIMATION": {"v": ["anim"]}, "DAMAGE_ANIMATION": {"v": ["anim"]},
     "DAMAGE_ANIM_ON_HEALTH": {"pairs": ["d", "anim"], "max": 4}
    },
    "effect": {
     "EFFECT": {"v": ["eff"], "guard": true}, "MODEL": {"v": ["mdl"], "guard": true},
     "ANIMATION_ATTACHED": {"v": ["anim"], "guard": true}, "ANIMATION_MIN_RANGE": {"v": ["anim"], "guard": true},
     "MODEL_ANIMATION": {"v": ["anim"], "guard": true}, "SURFACE_ANIMATION": {"v": ["anim"], "guard": true},
     "ANIMATION": {"v": ["anim", "w"], "min": 1, "guard": true}, "RANDOM_ROTATE": {"v": ["w"]},
     "SOUND": {"rep": "snd", "max": 4}, "BOUNCE_SOUND": {"rep": "snd", "max": 4}
    }
   }
  }/*END*/;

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
      if (key.kind === 'str' && TOP_KEYS.indexOf(key.value) >= 0 && val !== null && val.kind === 'list') continue;  // check_fields'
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
        describe(kv[0]) + ' is at the top level, where the game reads only VERSION, BALLISTICS and the warning ' +
        'sounds. It ignores this.');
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
          'Keep one: the game reads the first copy for both.');
      } else firstSeen.set(name.value, name.line);
      var keys = new Map();
      for (var j = 0; j < fields.value.length; j += 2) {
        var f = fields.value[j];
        if (keys.has(f.value)) {
          problem(out, 'S7', 'weapons.json', f.line, name.value,  // rule:S7
            name.value + ' has ' + f.value + ' twice (lines ' + keys.get(f.value) + ' and ' + f.line + '). The game reads ' +
            'the first. The shipped file has one such pair too, so it doesn\'t break the game, but check it\'s what ' +
            'you meant.', 'note');
        } else keys.set(f.value, f.line);
      }
      good.push([name, fields]);
      prev = name.value;
    });
    return { good: good, defs: defs, stray: stray };
  }

  // ---- the fields: what the game reads in each block, and how ----

  var TOP_KEYS = Object.keys(FIELDS.contexts.top);

  function isDecimal(node) { return node.kind === 'num' && /[.eE]/.test(node.value); }

  function gameFind(node, key) {  // the reader's find (0x5569e0): depth first, in order; [string, item after or null]
    var v = node.value;
    for (var i = 0; i < v.length; i++) {
      var item = v[i];
      if (item.kind === 'list') {
        var hit = gameFind(item, key);
        if (hit) return hit;
      } else if (item.kind === 'str' && item.value === key) return [item, i + 1 < v.length ? v[i + 1] : null];
    }
    return null;
  }

  function firstValue(found) {
    if (!found || found[1] === null || found[1].kind !== 'list' || !found[1].value.length) return null;
    return found[1].value[0];
  }

  function formProblem(kind, node, spec) {  // raw reads take the four bytes as they are: misread, not converted
    if (kind === 'd') {
      if (node.kind !== 'num') return describe(node) + ' is where a number goes, so the game reads nonsense here.';
      if (!isDecimal(node) && parseInt(node.value, 10) !== 0) {
        var gets = parseInt(node.value, 10) > 0 ? 'almost 0' : 'not a number at all';
        return node.value + ' is a whole number where the game reads a decimal, so it reads it as ' + gets + '. ' +
          'Write ' + node.value + '.0.';
      }
    } else if (kind === 'w') {
      if (node.kind !== 'num') return describe(node) + ' is where a whole number goes, so the game reads nonsense here.';
      if (isDecimal(node) && parseFloat(node.value) !== 0)
        return node.value + ' is a decimal where the game reads a whole number, so it reads a huge wrong number.';
    } else if (kind === 'i') {
      if (isDecimal(node)) return node.value + ' is a decimal where the game takes a whole number, so it ignores it and keeps its default.';
      if (node.kind !== 'num') return describe(node) + ' is where a whole number goes, so the game ignores it and keeps its default.';
    } else if (kind === 'f' || kind === 'c') {
      if (node.kind !== 'num') return describe(node) + ' is where a number goes, so the game ignores it and keeps its default.';
    } else if (kind === 'b') {
      if (node.kind === 'str' && ['true', 'on', 'false', 'off'].indexOf(node.value.toLowerCase()) >= 0) return null;
      if (isDecimal(node)) return node.value + ' is a decimal where a switch goes (0 or 1), so the game ignores it.';
      if (node.kind !== 'num') return describe(node) + ' is where a switch goes (0 or 1, true or false), so the game ignores it.';
    } else if (node.kind !== 'str') {
      var what = FIELDS.names[kind];
      if (spec.safe) return describe(node) + ' is where ' + what + ' goes, so the game ignores it.';
      return describe(node) + ' is where ' + what + ' goes; the game takes a number there for text, which can crash it.';
    }
    return null;
  }

  function checkValues(who, where, key, spec, values, out) {
    var items = values.value, lead = where === null ? key : where + ': ' + key, text, i;
    if (spec.rep || spec.pairs) {
      if (spec.max !== undefined && items.length > spec.max) {
        problem(out, 'F2', 'weapons.json', values.line, who,  // rule:F2
          lead + ' has ' + items.length + ' entries and the game has room for ' + spec.max + '. The original ' +
          'game writes the rest over the fields after them; this rebuild uses the first ' + spec.max + '.');
      }
      items.forEach(function (it) {
        var pairs;
        if (spec.rep) pairs = [[spec.rep, it]];
        else if (it.kind !== 'list' || it.value.length < spec.pairs.length) {
          problem(out, 'F1', 'weapons.json', it.line, who,  // rule:F1
            where + ': each entry of ' + key + ' is a list of a decimal and an animation name, such as ' +
            '[0.5, "name"]. The game reads nonsense from this one.');
          return;
        } else pairs = spec.pairs.map(function (k, j) { return [k, it.value[j]]; });
        pairs.forEach(function (kn) {
          var t = formProblem(kn[0], kn[1], spec);
          if (t) problem(out, 'F1', 'weapons.json', kn[1].line, who, lead + ': ' + t);  // rule:F1
        });
      });
      return;
    }
    var kinds = spec.v, need = spec.min !== undefined ? spec.min : kinds.length;
    if (spec.guard && !items.length) return;  // an empty list where the game checks the count: the shipped file's none
    if (items.length < need) {
      var misread = !(spec.guard || spec.safe) && ['f', 'i', 'b', 'c'].indexOf(kinds[0]) < 0;
      problem(out, 'F2', 'weapons.json', values.line, who,  // rule:F2
        lead + ' needs ' + need + ' ' + plural(need, 'value', 'values') + ' and has ' + items.length + ', so the game ' +
        (misread ? 'reads past the end of the list: nonsense.' : 'ignores it.'));
      return;
    }
    for (i = 0; i < Math.min(kinds.length, items.length); i++) {
      text = formProblem(kinds[i], items[i], spec);
      if (text) problem(out, 'F1', 'weapons.json', items[i].line, who, lead + ': ' + text);  // rule:F1
    }
    if (spec.is !== undefined && items[0].kind === 'num' && !isDecimal(items[0]) && parseInt(items[0].value, 10) !== spec.is) {
      problem(out, 'K4', 'weapons.json', items[0].line, who,  // rule:K4
        key + ' must be ' + spec.is + ': the game refuses the whole file otherwise, and no weapon loads.');
    }
  }

  function directPairs(block) {
    var v = block.value, out = [];
    for (var i = 0; i < v.length - 1; i += 2) if (v[i].kind === 'str' && v[i + 1].kind === 'list') out.push([v[i], v[i + 1]]);
    return out;
  }

  function own(obj, key) { return Object.prototype.hasOwnProperty.call(obj, key); }

  function plainValues(values) {  // a field's values as a modder wrote them: sparkpuffs, or 0.1, 0.2
    return values.value.map(function (x) { return x.kind === 'list' ? '[' + plainValues(x) + ']' : String(x.value); })
      .join(', ');
  }

  // A field a block above reads (with the reader's find), here but not the first one there: which one the game uses
  // instead, and how to get this one. False when no block above reads a field of this name.
  function unreadCopy(who, where, key, values, above, out) {
    var name = key.value, owner = null, i;
    for (i = above.length - 1; i >= 0 && !owner; i--) if (own(above[i][0], name)) owner = above[i];
    if (!owner) return false;
    var table = owner[0], block = owner[1], ctx = owner[2], found = gameFind(block, name);
    var label = ctx === 'top' ? 'the file' : ctx === 'weapon' ? who : ctx;
    var holder = null, pairs = directPairs(block);
    for (i = 0; i < pairs.length && !holder; i++) {
      var h = gameFind(pairs[i][1], name);
      if (h && h[0] === found[0]) holder = pairs[i][0];
    }
    var place, scope;
    if (!holder) { place = 'the one at ' + label + '\'s own level (line ' + found[0].line + ')'; scope = ''; }
    else if (ctx === 'IMPACT' && !own(table, holder.value)) {
      place = 'the one in "' + holder.value + '" (line ' + found[0].line + ')';
      scope = ', not just on "' + holder.value + '" ground';
    } else {
      place = 'the one inside ' + holder.value + ' (line ' + found[0].line + ')';
      scope = ', not just in ' + holder.value;
    }
    var use = found[1] !== null ? plainValues(found[1]) : '', mine = plainValues(values);
    var plays = (table[name].v || [])[0] === 'anim' ? 'plays' : 'uses', then;
    if (use === mine) then = '; it says the same, so nothing is lost.';
    else {
      then = ', so the game ' + plays + ' ' + use + ', not ' + mine + '. To get ' + mine + ', change the ' + name +
        ' at line ' + found[0].line + ' to it, or put one ' + name + ' at ' + label + '\'s own level, above ' +
        (ctx === 'IMPACT' ? 'the ground-type blocks' : 'the blocks in it') + ', and remove the others.';
    }
    problem(out, 'F6', 'weapons.json', key.line, who,  // rule:F6
      where + ': the game reads only the first ' + name + ' in ' + label + ', ' + place + ', and uses it ' +
      (ctx === 'IMPACT' ? 'for every hit, on anything' : 'for all of it') + scope + '. This one is never read' + then,
      use === mine ? 'note' : 'error');
    return true;
  }

  function checkBlock(who, ctx, where, block, out, names, above) {  // above: the blocks holding it, as [table, block, ctx]
    above = above || [];
    var table = FIELDS.contexts[ctx], inside = above.concat([[table, block, ctx]]);
    var pairs = directPairs(block), direct = new Set(), here = new Set();
    pairs.forEach(function (kv) { direct.add(kv[0]); here.add(kv[0].value); });
    pairs.forEach(function (kv) {
      var key = kv[0], values = kv[1], name = key.value;
      if (ctx === 'IMPACT' && !own(table, name) && isPairs(values)) {  // a ground type's block
        if (names.soils.indexOf(name) < 0) {
          problem(out, 'K1', 'weapons.json', key.line, who,  // rule:K1
            where + ' has a block for "' + name + '", which isn\'t a ground type the game knows (' +
            names.soils.join(', ') + '), so it is never used: hits there use "default". Names must match exactly, ' +
            'capitals too.');
        }
        checkBlock(who, 'effect', who + ': IMPACT "' + name + '"', values, out, names, inside);
        return;
      }
      var spec = own(table, name) ? table[name] : null;
      if (spec === null) {
        var right = own(FIELDS.misnamed, ctx) && own(FIELDS.misnamed[ctx], name) ? FIELDS.misnamed[ctx][name] : null;
        if (right && values.value.every(function (x) { return x.kind === 'num' && parseFloat(x.value) === 0; })) return;
        if (above.some(function (tb) { return own(tb[0], name) && gameFind(tb[1], name)[0] === key; })) return;
        if (unreadCopy(who, where, key, values, above, out)) return;
        if (name.indexOf('off') !== 0 && (ctx !== 'top' || who !== null)) {
          problem(out, 'F3', 'weapons.json', key.line, who,  // rule:F3
            where + ': the game never reads a field called ' + name + ' here, so it does nothing.' +
            (right ? ' The field the game reads is ' + right + '.' :
              ' Check the spelling (capitals count) and that it sits in the right block.'), 'note');
        }
        return;
      }
      var found = gameFind(block, name);
      if (found[0] !== key) {
        if (!direct.has(found[0])) {  // a copy at this level is S2's or S7's
          problem(out, 'F4', 'weapons.json', key.line, who,  // rule:F4
            where + ': the game doesn\'t read this ' + name + '. It looks through the blocks in order and finds the ' +
            name + ' at line ' + found[0].line + ', inside an earlier block, first. Move this ' + name + ' above that block.');
        }
        return;
      }
      if (spec.block) { checkBlock(who, spec.block, where + ': ' + name, values, out, names, inside); return; }
      if (spec.records) return;
      checkValues(who, who !== null ? where : null, name, spec, values, out);
      var kinds = spec.rep ? values.value.map(function () { return spec.rep; }) : spec.v || [];
      for (var i = 0; i < Math.min(kinds.length, values.value.length); i++) {
        var node = values.value[i];
        if (kinds[i] === 'snd' && node.kind === 'str' && names.sounds !== null && !names.sounds.has(node.value)) {
          problem(out, 'N1', 'weapons.json', node.line, who,  // rule:N1
            where + ': ' + name + ' names the sound "' + node.value + '", which sounds.zrd doesn\'t have, so the ' +
            'game plays nothing for it. Names must match exactly, capitals too.');
        }
      }
    });
    Object.keys(table).forEach(function (name) {
      if (here.has(name) || table[name].records) return;
      var found = gameFind(block, name);
      if (!found) return;
      var outer = null;
      for (var i = 0; i < pairs.length && !outer; i++) {
        var h = gameFind(pairs[i][1], name);
        if (h && h[0] === found[0]) outer = pairs[i];
      }
      if (!outer) return;  // a loose string at this level: S2's, S5's
      var soil = ctx === 'IMPACT' && !own(table, outer[0].value);
      var inner = soil ? 'effect' : own(table, outer[0].value) ? table[outer[0].value].block : undefined;
      var mine = inner !== undefined && own(FIELDS.contexts[inner], name);
      var blockName = soil ? '"' + outer[0].value + '"' : outer[0].value;
      var text = soil ?  // a ground type's block: the first one anywhere in IMPACT is the weapon's
        where + ' has no ' + name + ' of its own, so the game uses the ' + name + ' in ' + blockName + ' (line ' +
        found[0].line + '), the first one in ' + ctx + ', for every hit, on anything, not just on ' + blockName +
        ' ground.' :
        where + ' has no ' + name + ' of its own, so the game takes the ' + name + ' inside ' + blockName + ' (line ' +
        found[0].line + ') as its own' +
        (mine ? ', as well as ' + blockName + '\'s. Give it its own ' + name + ', above ' + blockName + '.' :
          ': it counts everywhere, not only in ' + blockName + '.');
      problem(out, 'F5', 'weapons.json', found[0].line, who, text,  // rule:F5
        mine ? 'error' : 'note');
    });
    if (ctx === 'effect') {
      var model = gameFind(block, 'MODEL');
      if (gameFind(block, 'EFFECT') && model) {
        problem(out, 'K5', 'weapons.json', model[0].line, who,  // rule:K5
          where + ': the game reads MODEL only when a block has no EFFECT, so this MODEL is never shown.', 'note');
      }
    }
  }

  function soundNames(text, out) {  // each SETS entry's name and each SOUND_GROUPS group's, or null
    var root;
    try { root = parseJson(text); } catch (e) {
      if (!(e instanceof JsonError)) throw e;
      problem(out, 'N0', 'sounds.zrd.json', e.line, null,  // rule:N0
        'sounds.zrd.json isn\'t valid JSON at line ' + e.line + ', column ' + e.column + ': ' + e.what + '. Its sound ' +
        'names were not checked.');
      return null;
    }
    var sets = root.kind === 'list' ? gameFind(root, 'SETS') : null;
    if (!sets || sets[1] === null || sets[1].kind !== 'list') {
      problem(out, 'N0', 'sounds.zrd.json', root.line, null,  // rule:N0
        'sounds.zrd.json has no SETS list, so its sound names were not checked.');
      return null;
    }
    var names = new Set(), lists = sets[1].value.filter(function (x, i) { return i % 2 === 1 && x.kind === 'list'; });
    var groups = gameFind(root, 'SOUND_GROUPS');
    if (groups && groups[1] !== null && groups[1].kind === 'list') lists.push(groups[1]);
    lists.forEach(function (entries) {
      entries.value.forEach(function (entry) {
        if (entry.kind === 'list' && entry.value.length && entry.value[0].kind === 'str') names.add(entry.value[0].value);
      });
    });
    return names;
  }

  function soilNames(text, out) {  // the game's own six ground types, then soils.zrd's first list, or null
    var root;
    try { root = parseJson(text); } catch (e) {
      if (!(e instanceof JsonError)) throw e;
      problem(out, 'N0', 'soils.zrd.json', e.line, null,  // rule:N0
        'soils.zrd.json isn\'t valid JSON at line ' + e.line + ', column ' + e.column + ': ' + e.what + '. The stock ' +
        'ground types were used instead.');
      return null;
    }
    if (root.kind !== 'list' || !root.value.length || root.value[0].kind !== 'list') {
      problem(out, 'N0', 'soils.zrd.json', root.line, null,  // rule:N0
        'soils.zrd.json should be one list of ground type names. The stock ground types were used instead.');
      return null;
    }
    var names = FIELDS.soils.slice(0, 6);
    root.value[0].value.forEach(function (x) { if (x.kind === 'str' && names.indexOf(x.value) < 0) names.push(x.value); });
    return names;
  }

  function checkFields(top, good, defs, out, names) {
    checkBlock(null, 'top', 'The file', top, out, names);
    var ballistics = gameFind(top, 'BALLISTICS');
    if (ballistics[1] === null || ballistics[1].kind !== 'list') return;
    var first = new Set();
    good.forEach(function (nf) {
      var name = nf[0], fields = nf[1], found = gameFind(ballistics[1], name.value);
      if (found[0] !== name && !first.has(found[0].value)) {
        problem(out, 'N2', 'weapons.json', name.line, name.value,  // rule:N2
          name.value + ': the game looks each weapon up by its name through the whole weapons list, and finds "' +
          name.value + '" first at line ' + found[0].line + ', inside an earlier weapon, so it reads the wrong fields ' +
          'for ' + name.value + '. Move ' + name.value + ' above that weapon.');
        return;
      }
      first.add(name.value);
      if (found[0] !== name) return;  // the second copy of a weapon: S6
      checkBlock(name.value, 'weapon', name.value, fields, out, names);
      var burst = gameFind(fields, 'BURST');
      [['BURST', burst && burst[1] !== null ? gameFind(burst[1], 'wep') : null],
        ['U_DESIGNATE_AIRSTRIKE', gameFind(fields, 'U_DESIGNATE_AIRSTRIKE')]].forEach(function (kh) {
        var node = firstValue(kh[1]);
        if (node !== null && node.kind === 'str' && !defs.has(node.value)) {
          problem(out, 'K2', 'weapons.json', node.line, name.value,  // rule:K2
            name.value + ': ' + kh[0] + ' names the weapon "' + node.value + '", which isn\'t in the weapons list, so ' +
            'it does nothing. Names must match exactly, capitals too.');
        }
      });
      var beam = gameFind(fields, 'BEAM'), rate = gameFind(fields, 'FIRE_RATE');
      if (beam === null && rate === null) {
        problem(out, 'K3', 'weapons.json', name.line, name.value,  // rule:K3
          name.value + ' has no FIRE_RATE. The game divides by it to size its store of shots in flight, so without ' +
          'one that size comes out as nonsense. Every weapon the game ships has one.');
      }
      rate = firstValue(rate);
      if (rate !== null && isDecimal(rate)) {
        var r = parseFloat(rate.value);
        if (r <= 0) {
          problem(out, 'K3', 'weapons.json', rate.line, name.value,  // rule:K3
            name.value + ': FIRE_RATE ' + rate.value + ' isn\'t above 0, so the time between shots (1 / FIRE_RATE) is ' +
            'endless or below 0. FIRE_RATE is shots per second.');
        } else if (beam === null && 1 / r > 60) {
          problem(out, 'K3', 'weapons.json', rate.line, name.value,  // rule:K3
            name.value + ': FIRE_RATE is shots per second, so ' + rate.value + ' fires once every ' +
            (1 / r < 1e9 ? Math.floor(1 / r + 0.5) + ' seconds' : 'billion seconds or more') +
            '. Beams keep a tiny FIRE_RATE; a weapon that isn\'t a beam needs a real one, such as 0.25 for a shot ' +
            'every 4 seconds.', 'note');
        }
      }
      if (beam !== null) {
        var vel = gameFind(fields, 'VELOCITY');
        if (vel) {
          problem(out, 'K3', 'weapons.json', vel[0].line, name.value,  // rule:K3
            name.value + ': a beam ignores VELOCITY; its speed comes from BEAM\'s TIME_TO_MAX_RANGE.', 'note');
        }
        var mass = gameFind(fields, 'MASS');
        if (mass && mass[1] !== null && gameFind(mass[1], 'ammo')) {
          problem(out, 'K3', 'weapons.json', mass[0].line, name.value,  // rule:K3
            name.value + ' is a beam with MASS ammo. No beam the game ships has ammo; check it\'s what you meant.',
            'note');
        }
      }
    });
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

  // patch_weapons.message_names: the DLL's {name: id}, as ZLocGetID finds a name (its export calls a binary search over
  // 8-byte {name, id} entries from `mov ebx, table` to `cmp ebx, end`). Empty without that export; a RangeError when a
  // read falls outside the file.
  function messageNames(dll) {
    function u8(o) {
      if (o < 0 || o >= dll.length) throw new RangeError('out of the file');
      return dll[o];
    }
    function u16(o) { return u8(o) | u8(o + 1) << 8; }
    function u32(o) { return (u16(o) | u16(o + 2) << 16) >>> 0; }
    var pe = u32(0x3c), count = u16(pe + 6), opt = pe + 24, base = u32(opt + 28), sections = [];
    for (var i = 0; i < count; i++) {
      var sh = opt + u16(pe + 20) + 40 * i, vsize = u32(sh + 8), rsize = u32(sh + 16);
      sections.push([u32(sh + 12), Math.max(vsize, rsize), u32(sh + 20), rsize]);
    }
    function off(rva) {  // the file offset of an address relative to the image, or 0
      for (var k = 0; k < sections.length; k++) {
        var x = sections[k];
        if (x[0] <= rva && rva < x[0] + x[1] && rva - x[0] < x[3]) return x[2] + rva - x[0];
      }
      return 0;
    }
    function text(rva) {  // the zero-ended name there, or null
      var o = off(rva);
      if (!o) return null;
      var t = '';
      for (var e = o; u8(e); e++) t += String.fromCharCode(dll[e]);
      return t;
    }
    var out = Object.create(null), exportsAt = off(u32(opt + 96));
    if (!exportsAt) return out;
    var named = u32(exportsAt + 0x18), funcs = u32(exportsAt + 0x1c), names = u32(exportsAt + 0x20);
    var ords = u32(exportsAt + 0x24), fn = 0;
    for (i = 0; i < Math.min(named, 0x10000); i++) {
      if (text(u32(off(names) + 4 * i)) === 'ZLocGetID') fn = u32(off(funcs) + 4 * u16(off(ords) + 2 * i));
    }
    var code = fn ? off(fn) : 0;
    if (!code) return out;
    for (i = code; i < code + 16; i++) {  // the export calls the search
      if (u8(i) === 0xe8) { code = off((fn + (i - code) + 5 + u32(i + 1)) >>> 0); break; }
    }
    var table = 0, end = 0;
    for (i = code; i < (code ? code + 0xc0 : code); i++) {
      if (!table && u8(i) === 0xbb) table = u32(i + 1);
      if (u8(i) === 0x81 && u8(i + 1) === 0xfb) end = u32(i + 2);
    }
    if (!table || end <= table || end - table > 0x100000) return out;
    for (var at = table; at < end; at += 8) {
      var o = off(at - base);
      if (!o) break;
      var name = text(u32(o) - base);
      if (name !== null) out[name] = u32(o + 4);
    }
    return out;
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

  function check(weaponsText, rowsText, dll, soundsText, soilsText) {
    var out = [], summary = { weapons: null, rows: null }, s = { good: [], defs: new Map(), stray: [] };
    var have = function (t) { return t !== null && t !== undefined; };
    var names = { sounds: have(soundsText) ? soundNames(soundsText, out) : null,
      soils: (have(soilsText) ? soilNames(soilsText, out) : null) || FIELDS.soils };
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
      if (root !== null) {
        s = checkStructure(root, out);
        summary.weapons = s.good.length;
        if (root.kind === 'list' && root.value.length === 1 && root.value[0].kind === 'list' && gameFind(root.value[0], 'BALLISTICS'))
          checkFields(root.value[0], s.good, s.defs, out, names);
      }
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

  var api = { check: check, parseJson: parseJson, shlexSplit: shlexSplit, pyRepr: pyRepr, splitlines: splitlines,
    // for mech-check.js
    JsonError: JsonError, checkRows: checkRows, gameFind: gameFind, describe: describe, isDecimal: isDecimal,
    plural: plural, messageNames: messageNames };
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  root.WeaponCheck = api;

  // ---- the page ----

  if (typeof document === 'undefined') return;

  var SLOTS = [
    { key: 'weapons', file: 'weapons.json', what: 'from unzbd (needed)', accept: '.json,application/json', text: true },
    { key: 'rows', file: 'weapon-rows.txt', what: 'your rows (optional)', accept: '.txt,text/plain', text: true },
    { key: 'dll', file: 'Mech3Msg.dll', what: 'the one you play with (optional)', accept: '.dll', text: false },
    { key: 'sounds', file: 'sounds.zrd.json', what: 'from the same reader.zbd, to check sound names (optional)',
      accept: '.json,application/json', text: true },
    { key: 'soils', file: 'soils.zrd.json', what: 'only if your mod changes the ground types (optional)',
      accept: '.json,application/json', text: true }
  ];
  var FILE_KEYS = { 'weapons.json': 'weapons', 'weapon-rows.txt': 'rows', 'sounds.zrd.json': 'sounds', 'soils.zrd.json': 'soils' };

  // What in the given files is already changed from the game's (stock-diff.js, when it is on the page):
  // weapons.json's weapons, sounds.zrd.json and soils.zrd.json as files, and Mech3Msg.dll.
  function stockGroups(state) {
    var sd = root.StockDiff, out = [];
    if (!sd) return out;
    if (state.weapons !== null) {
      var tree = null;
      try { tree = sd.fromJson(state.weapons); } catch (e) { tree = null; }
      if (tree) {
        var w = sd.entries('weapons', tree), f = sd.zrdFile('weapons.zrd.json', tree);
        if (f.state === 'stock') out.push({ head: 'weapons.json is as in ' + sd.baseText(f.version) + ': no weapon has been changed yet.', items: [] });
        else {
          out.push({ head: 'weapons.json: ' + w.same.length + ' of the game\'s weapons as they were.', items: [] });
          out = out.concat(sd.entryGroups('weapons', w));
        }
      }
    }
    [['sounds', 'sounds.zrd.json'], ['soils', 'soils.zrd.json']].forEach(function (k) {
      if (state[k[0]] === null) return;
      var r = sd.zrdFile(k[1], state[k[0]]);
      out.push({ head: k[1] + (r.state === 'stock' ? ' is as in ' + sd.baseText(r.version) + '.' : r.state === 'changed' ?
        ' is changed from the game\'s.' : ' couldn\'t be read to compare.'), items: [] });
    });
    if (state.dll !== null) {
      var v = sd.dll(state.dll);
      out.push({ head: 'Mech3Msg.dll is ' + (v ? 'the ' + v + ' game\'s own.' : 'not the 1.0 or 1.2 game\'s own (changed, or another language\'s).'), items: [] });
    }
    return out;
  }

  function slotFor(name) {  // a dropped file's slot, by its name
    var n = name.toLowerCase(), key = /\.dll$/.test(n) ? 'dll' : /\.txt$/.test(n) ? 'rows' :
      /^sounds.*\.json$/.test(n) ? 'sounds' : /^soils.*\.json$/.test(n) ? 'soils' : /\.json$/.test(n) ? 'weapons' : null;
    return SLOTS.filter(function (s) { return s.key === key; })[0] || null;
  }

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function decode(buf) { return new TextDecoder('utf-8').decode(buf); }  // drops a BOM, as read_text() in check_weapons.py

  function start(box) {
    var state = { weapons: null, rows: null, dll: null, sounds: null, soils: null }, names = {}, ui = {};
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
        var slot = slotFor(f.name);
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
      var text = own(FILE_KEYS, file) ? state[FILE_KEYS[file]] : null;
      if (text === null || line === null) return null;
      var lines = file !== 'weapon-rows.txt' ? text.replace(/^\ufeff/, '').split('\n') : splitlines(text);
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
        results.appendChild(el('p', 'wc-hint', 'Give it weapons.json to start. Add weapon-rows.txt to check your rows, ' +
          'Mech3Msg.dll to check the labels and DESC names, and sounds.zrd.json to check the sound names.'));
        return;
      }
      var r = check(state.weapons, state.rows, state.dll, state.sounds, state.soils), ps = r.problems;
      var errors = ps.filter(function (p) { return p.severity === 'error'; }).length;
      var parts = [];
      if (r.summary.weapons !== null) parts.push(r.summary.weapons + ' ' + plural(r.summary.weapons, 'weapon', 'weapons') + ' in the list');
      if (r.summary.rows !== null) parts.push(r.summary.rows + ' ' + plural(r.summary.rows, 'row', 'rows'));
      var sum = el('div', 'wc-summary ' + (errors ? 'wc-bad' : 'wc-good'));
      sum.appendChild(el('strong', 'display', errors ? errors + ' ' + plural(errors, 'problem', 'problems') : 'No problems found'));
      if (parts.length) sum.appendChild(el('span', '', parts.join(' · ')));
      results.appendChild(sum);
      var already = stockGroups(state);
      if (already.length) results.appendChild(root.StockDiff.panel(already));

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

      [['weapons.json', 'weapons.json'], ['weapon-rows.txt', 'weapon-rows.txt'], ['Mech3Msg.dll', 'Mech3Msg.dll'],
        ['sounds.zrd.json', 'sounds.zrd.json'], ['soils.zrd.json', 'soils.zrd.json']].forEach(function (g) {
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
      if (state.weapons !== null && state.sounds === null) notes.push('Add sounds.zrd.json, from the same reader.zbd, to check every sound name.');
      if (state.weapons !== null) notes.push('Not checked yet: animation, model and effect names. Those live in each mission\'s own files.');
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
