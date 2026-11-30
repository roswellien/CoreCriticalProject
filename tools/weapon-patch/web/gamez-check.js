/* MechWarrior 3 world (gamez) check: the rules of check_gamez.py, in the browser.
 * Everything runs here: the files are read with FileReader and never sent anywhere or kept. The check itself runs in
 * a Web Worker made from this same file (a big world's models.json is tens of megabytes), or on the page when the
 * browser won't make one (a page opened from disk).
 * test_gamez_check.py runs this file under Node beside check_gamez.py and wants the same output from both; each
 * rule's report line carries a `rule:` tag the two share. */
(function (root) {
  'use strict';

  var FILES = ['metadata.json', 'textures.json', 'materials.json', 'models.json', 'nodes.json'];
  var MAX_EACH = 50;

  // What the rules need to know about the files (check_gamez.py reads this block too; test_gamez_check.py holds the
  // whole-number keys to the game's JSON readers, src/upgrades/json/gamez_json.cpp and cls_mechlib_json.cpp):
  // whole, the keys unzbd writes as whole numbers; whole_lists, the lists of whole numbers; metadata, each number's
  // range; node_lists and node_fields, where a node's data holds other nodes' indices; texture_name and node_name,
  // the characters the file keeps; chain_end, the free chain's end (0xffffff).
  var TABLE = /*GAMEZ*/{
    "whole": ["texture_index", "mip_index", "material_index", "model_index", "zone_id", "alpha", "current_frame",
              "priority", "parent_count", "update_flags", "field192", "field196", "field200", "field204",
              "world_index", "window_index", "focus_node_xy", "focus_node_xz", "origin_x", "origin_y",
              "resolution_x", "resolution_y", "material_array_size", "model_array_size", "node_array_size",
              "node_last_free", "index", "signs", "partition_max_dec_feature_count", "left", "top", "right",
              "bottom", "field00", "field48", "field68", "unk00", "unk04", "unk24", "unk60", "ptr", "nodes_ptr",
              "data_ptr", "parent_array_ptr", "child_array_ptr", "parent_ptr", "cycle_ptr", "tex_map_ptr",
              "polygons_ptr", "vertices_ptr", "normals_ptr", "lights_ptr", "morphs_ptr", "vertex_indices_ptr",
              "normal_indices_ptr", "uvs_ptr", "vertex_colors_ptr", "matl_refs_ptr"],
    "whole_lists": ["vertex_indices", "normal_indices", "zone_set", "parent_indices", "child_indices",
                    "texture_indices", "light_indices", "sound_indices", "node_indices"],
    "metadata": [["material_array_size", 1, 32767], ["model_array_size", 0, 2147483647],
                 ["node_array_size", 0, 2147483647], ["node_last_free", -1, 2147483647]],
    "most_textures": 4095,
    "texture_name": 19,
    "node_name": 35,
    "node_lists": {"World": ["light_indices", "sound_indices"], "Light": ["parent_indices"]},
    "node_fields": {"Camera": ["world_index", "window_index", "focus_node_xy", "focus_node_xz"]},
    "chain_end": 16777215
  }/*END*/;

  // ---- JSON ----

  function JsonError(line, column, what) { this.line = line; this.column = column; this.what = what; }
  var NUMBER = /-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?/y;

  function parse(text) {
    try {
      return JSON.parse(text);
    } catch (e) {
      throw jsonError(text);
    }
  }

  function pyRepr(c) {  // Python's repr() of one character
    return c === "'" ? '"\'"' : "'" + (c === '\\' ? '\\\\' : c) + "'";
  }

  function jsonError(text) {  // where the text stops being JSON, and why, in plain words
    var pos = 0, line = 1, lineStart = 0, n;
    if (text[0] === '﻿') text = text.slice(1);
    n = text.length;
    function fail(what, at) { return new JsonError(line, (at === undefined ? pos : at) - lineStart + 1, what); }
    function skip() {
      while (pos < n && ' \t\r\n'.indexOf(text[pos]) >= 0) {
        if (text[pos] === '\n') { line++; lineStart = pos + 1; }
        pos++;
      }
    }
    function string() {
      var start = pos;
      pos++;
      for (;;) {
        if (pos >= n || text[pos] === '\n') throw fail('a string isn\'t closed: a " is missing', start);
        var c = text[pos];
        if (c === '"') { pos++; return; }
        if (c === '\\') {
          var e = text.slice(pos + 1, pos + 2);
          if (e && '"\\/bfnrt'.indexOf(e) >= 0) pos += 2;
          else if (e === 'u' && /^[0-9a-fA-F]{4}$/.test(text.slice(pos + 2, pos + 6))) pos += 6;
          else throw fail('a bad \\ escape in a string');
          continue;
        }
        if (c.charCodeAt(0) < 0x20) throw fail('a control character inside a string');
        pos++;
      }
    }
    function value() {
      skip();
      if (pos >= n) throw fail('the file ends where a value should be');
      var c = text[pos];
      if (c === '[' || c === '{') {
        var close = c === '[' ? ']' : '}';
        pos++;
        skip();
        if (pos < n && text[pos] === close) { pos++; return; }
        for (;;) {
          if (c === '{') {
            skip();
            if (pos >= n) throw fail('the file ends inside a { }: a } is missing');
            if (text[pos] !== '"') throw fail('a name here must be in " quotes');
            string();
            skip();
            if (pos >= n || text[pos] !== ':') throw fail('expected : here, after the name');
            pos++;
          }
          value();
          skip();
          if (pos >= n) throw fail('the file ends inside a ' + c + ' ' + close + ': a ' + close + ' is missing');
          if (text[pos] === ',') {
            pos++;
            skip();
            if (pos < n && text[pos] === close) throw fail('a comma right before ' + close + ': delete the comma');
            continue;
          }
          if (text[pos] === close) { pos++; return; }
          throw fail('expected , or ' + close + ' here: a comma may be missing');
        }
      }
      if (c === '"') { string(); return; }
      NUMBER.lastIndex = pos;
      var m = NUMBER.exec(text);
      if (m && m[0].length > 0) { pos += m[0].length; return; }
      var words = ['true', 'false', 'null'];
      for (var k = 0; k < words.length; k++) {
        if (text.startsWith(words[k], pos)) { pos += words[k].length; return; }
      }
      throw fail(c >= ' ' && c !== '\x7f' ? 'unexpected ' + pyRepr(c) : 'an unexpected character');
    }
    try {
      value();
      skip();
    } catch (e) {
      if (e instanceof JsonError) return e;
      throw e;
    }
    if (pos < n) return fail('more text after the end: a bracket may be doubled');
    return new JsonError(null, null, 'something the game\'s JSON reader refuses');
  }

  function itemLines(text) {  // the line each item of the file's top list starts on
    var lines = [], depth = 0, line = 1, re = /"(?:[^"\\\n]|\\.)*"|[\[\]{}]|\n/g, m;
    while ((m = re.exec(text)) !== null) {
      var t = m[0];
      if (t === '\n') line++;
      else if (t === '[' || t === '{') { if (depth === 1) lines.push(line); depth++; }
      else if (t === ']' || t === '}') depth--;
      else if (depth === 1) lines.push(line);
    }
    return lines;
  }

  function escapeRe(s) { return s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'); }

  function wholeScan(text) {  // each decimal written where a whole-number key is: [line, key, the number as written]
    var keys = TABLE.whole.concat(TABLE.whole_lists).map(escapeRe).join('|'), found = [], newlines = [], m;
    var nl = /\n/g;
    while ((m = nl.exec(text)) !== null) newlines.push(m.index);
    function lineAt(at) {
      var lo = 0, hi = newlines.length;
      while (lo < hi) {
        var mid = (lo + hi) >> 1;
        if (newlines[mid] < at) lo = mid + 1; else hi = mid;
      }
      return lo + 1;
    }
    var re = new RegExp('"(' + keys + ')"\\s*:\\s*(\\[[^\\[\\]{}"]*\\]|-?[0-9][0-9.eE+-]*)', 'g');
    while ((m = re.exec(text)) !== null) {
      var body = m[2], start = m.index + m[0].length - body.length, t, num = /-?[0-9][0-9.eE+-]*/g;
      while ((t = num.exec(body)) !== null) {
        if (/[.eE]/.test(t[0])) found.push([lineAt(start + t.index), m[1], t[0]]);
      }
    }
    return found;
  }

  // ---- the checks ----

  function problem(out, code, file, line, where, text, severity) {
    out.push({ code: code, file: file, line: line, where: where, text: text, severity: severity || 'error' });
  }

  function plural(n, one, many) { return n === 1 ? one : many; }
  function isObj(v) { return v !== null && typeof v === 'object' && !Array.isArray(v); }
  function isNum(v) { return typeof v === 'number'; }
  function isInt(v) { return isNum(v) && Number.isInteger(v); }
  function own(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }
  function get(o, k) { return own(o, k) ? o[k] : undefined; }

  function show(v) {  // a JSON value as the person wrote it, near enough: whole numbers without .0
    if (typeof v === 'boolean') return v ? 'true' : 'false';
    if (isNum(v)) return Number.isInteger(v) && Math.abs(v) < 1e15 ? String(v) : String(v);
    if (v === null || v === undefined) return 'null';
    if (typeof v === 'string') return '"' + v + '"';
    return Array.isArray(v) ? 'a list' : 'a { } block';
  }

  function nodeClass(n) {
    var d = get(n, 'data');
    if (typeof d === 'string') return d;
    if (isObj(d) && Object.keys(d).length === 1) return Object.keys(d)[0];
    return null;
  }

  function textureStem(name) {  // the name the game looks the texture up by once rezbd has written it
    var b = name.slice(0, 20);
    if (b.indexOf('.') >= 0) return b.slice(0, b.lastIndexOf('.'));
    return b.length === 20 ? b.slice(0, 19) : b;
  }
  function wantedStem(name) { return name.indexOf('.') >= 0 ? name.slice(0, name.lastIndexOf('.')) : name; }
  function asciiOnly(s) { return /^[\x00-\x7f]*$/.test(s); }
  function range(a, b) { var r = []; for (var i = a; i < b; i++) r.push(i); return r; }

  function check(files) {
    var out = [], summary = {}, data = {}, texts = {};
    FILES.forEach(function (name) {
      var text = own(files, name) ? files[name] : null;
      if (text === null || text === undefined) return;
      if (text[0] === '﻿') text = text.slice(1);
      try {
        data[name] = parse(text);
      } catch (e) {
        if (!(e instanceof JsonError)) throw e;
        problem(out, 'Z0', name, e.line, null,  // rule:Z0
          name + ' isn\'t valid JSON' + (e.line ? ' at line ' + e.line + ', column ' + e.column : '') +
          ': ' + e.what + '. rezbd won\'t take it, and nothing else in it was checked.');
        return;
      }
      wholeScan(text).forEach(function (f) {
        var whole = /^-?[0-9]+\.0+$/.test(f[2]);
        problem(out, 'Z2', name, f[0], null,  // rule:Z2
          f[1] + ' has ' + f[2] + ', a decimal, where the game needs a whole number. rezbd won\'t take it: write ' +
          (whole ? f[2].split('.')[0] + '.' : 'a whole number.'));
      });
      texts[name] = text;
    });

    var cache = {};
    function at(name, i) {
      if (!own(cache, name)) cache[name] = itemLines(texts[name]);
      var got = cache[name];
      return i < got.length ? got[i] : null;
    }
    function shape(name, i, where, what) {
      problem(out, 'Z1', name, i !== null ? at(name, i) : null, where,  // rule:Z1
        where + ': ' + what + '. unzbd writes it that way, and rezbd won\'t take it otherwise; the rest of ' +
        (i !== null ? 'it' : 'this file') + ' wasn\'t checked.');
    }
    function topList(name) {
      if (!own(data, name)) return null;
      var v = data[name];
      if (!Array.isArray(v)) { shape(name, null, name, 'should be one [ ] list'); return null; }
      return v;
    }

    var meta = own(data, 'metadata.json') ? data['metadata.json'] : undefined, sizes = {};
    if (meta !== undefined) {
      if (!isObj(meta)) shape('metadata.json', null, 'metadata.json', 'should be one { } block');
      else {
        TABLE.metadata.forEach(function (row) {
          var key = row[0], lo = row[1], hi = row[2], v = get(meta, key);
          if (!isInt(v) || !(lo <= v && v <= hi)) {
            problem(out, 'Z3', 'metadata.json', null, key,  // rule:Z3
              'metadata.json: ' + key + ' is ' + (own(meta, key) ? show(v) : 'missing') + '; the game reads ' + lo +
              ' to ' + hi + ' there.');
          } else sizes[key] = v;
        });
      }
    }

    var textures = topList('textures.json'), nt = null;
    if (textures !== null) {
      nt = textures.length;
      summary.textures = nt;
      if (nt > TABLE.most_textures) {
        problem(out, 'A1', 'textures.json', null, null,  // rule:A1
          'textures.json has ' + nt + ' textures; the game takes at most ' + TABLE.most_textures + '.');
      }
      textures.forEach(function (t, i) {
        var name = isObj(t) ? get(t, 'name') : undefined;
        if (typeof name !== 'string') { shape('textures.json', i, 'texture ' + i, 'should have a "name"'); return; }
        if (!asciiOnly(name)) {
          problem(out, 'T1', 'textures.json', at('textures.json', i), 'texture ' + i,  // rule:T1
            'texture ' + i + ': "' + name + '" has a letter outside plain ASCII (an accent, a curly quote); ' +
            'rezbd won\'t take it.');
        } else if (textureStem(name) !== wantedStem(name)) {
          problem(out, 'T1', 'textures.json', at('textures.json', i), 'texture ' + i,  // rule:T1
            'texture ' + i + ': "' + name + '" is too long. The file keeps ' + TABLE.texture_name + ' characters ' +
            'before the ".", so rezbd writes "' + textureStem(name) + '" without a word, and the game looks ' +
            'for a texture of that name.');
        }
        var mip = get(t, 'mip_index');
        if (isInt(mip) && !(-1 <= mip && mip < nt)) {
          problem(out, 'X1', 'textures.json', at('textures.json', i), 'texture ' + i,  // rule:X1
            'texture ' + i + ': mip_index ' + show(mip) + ' is past the end of textures.json (' + nt + ' textures, ' +
            '0 to ' + (nt - 1) + '; -1 for none). rezbd stops with an error.');
        }
      });
    }

    var materials = topList('materials.json'), nm = null;
    if (materials !== null) {
      nm = materials.length;
      summary.materials = nm;
      var msize = own(sizes, 'material_array_size') ? sizes.material_array_size : null;
      if (msize !== null && nm >= msize) {
        problem(out, 'A1', 'materials.json', null, null,  // rule:A1
          'materials.json has ' + nm + ' materials, and metadata.json\'s material_array_size is ' + msize + ': raise ' +
          'it to ' + (nm + 1) + ' or more (the array keeps one slot free).');
      }
      materials.forEach(function (m, i) {
        var where = 'material ' + i;
        if (!isObj(m) || Object.keys(m).length !== 1 || ['Textured', 'Colored'].indexOf(Object.keys(m)[0]) < 0) {
          shape('materials.json', i, where, 'should be one Textured or Colored block');
          return;
        }
        var kind = Object.keys(m)[0], v = m[kind];
        if (!isObj(v)) { shape('materials.json', i, where, 'its ' + kind + ' should be a { } block'); return; }
        if (kind === 'Textured' && nt !== null) {
          var refs = [['texture_index', get(v, 'texture_index')]], cycle = get(v, 'cycle');
          if (isObj(cycle) && Array.isArray(get(cycle, 'texture_indices'))) {
            cycle.texture_indices.forEach(function (x) { refs.push(['cycle texture_indices', x]); });
          }
          refs.forEach(function (r) {
            var x = r[1];
            if (isInt(x) && !(0 <= x && x < nt)) {
              problem(out, 'X1', 'materials.json', at('materials.json', i), where,  // rule:X1
                where + ': ' + r[0] + ' ' + show(x) + ' is past the end of textures.json (' + nt + ' textures, 0 to ' +
                (nt - 1) + '). rezbd stops with an error.');
            }
          });
        }
      });
    }

    var models = topList('models.json'), nmo = null;
    if (models !== null) {
      nmo = models.length;
      summary.models = nmo;
      var size = own(sizes, 'model_array_size') ? sizes.model_array_size : null;
      if (size !== null && nmo >= size) {
        problem(out, 'A1', 'models.json', null, null,  // rule:A1
          'models.json has ' + nmo + ' models, and metadata.json\'s model_array_size is ' + size + ': raise it to ' +
          (nmo + 1) + ' or more (the array keeps one slot free).');
      }
      models.forEach(function (mo, i) {
        var where = 'model ' + i;
        if (!isObj(mo) || !['vertices', 'normals', 'polygons'].every(function (k) { return Array.isArray(get(mo, k)); })) {
          shape('models.json', i, where, 'should have "vertices", "normals" and "polygons" lists');
          return;
        }
        var nv = mo.vertices.length, nn = mo.normals.length;
        for (var p = 0; p < mo.polygons.length; p++) {
          var poly = mo.polygons[p], pw = where + ', polygon ' + p;
          var vi = isObj(poly) ? get(poly, 'vertex_indices') : undefined;
          var mats = isObj(poly) ? get(poly, 'materials') : undefined;
          if (!Array.isArray(vi) || !Array.isArray(mats) || !mats.length || !isObj(mats[0])) {
            shape('models.json', i, pw, 'should have "vertex_indices" and "materials" lists');
            break;
          }
          var bad = vi.filter(function (x) { return isInt(x) && !(0 <= x && x < nv); });
          if (bad.length) {
            problem(out, 'X3', 'models.json', at('models.json', i), pw,  // rule:X3
              pw + ': vertex_indices has ' + bad.map(show).join(', ') + ', but the model has ' + nv + ' ' +
              plural(nv, 'vertex', 'vertices') + ' (0 to ' + (nv - 1) + '). rezbd writes it, and the game ' +
              'reads a point that isn\'t the model\'s: the polygon is stretched to a wrong place, or ' +
              'the game crashes.');
          }
          var ni = get(poly, 'normal_indices');
          if (Array.isArray(ni)) {
            bad = ni.filter(function (x) { return isInt(x) && !(0 <= x && x < nn); });
            if (bad.length) {
              problem(out, 'X3', 'models.json', at('models.json', i), pw,  // rule:X3
                pw + ': normal_indices has ' + bad.map(show).join(', ') + ', but the model has ' +
                nn + ' ' + plural(nn, 'normal', 'normals') + '. rezbd writes it, and the game lights the ' +
                'polygon with a direction that isn\'t the model\'s, or crashes.');
            }
          }
          var vc = get(poly, 'vertex_colors');
          if (Array.isArray(vc) && vc.length !== vi.length) {
            problem(out, 'X6', 'models.json', at('models.json', i), pw,  // rule:X6
              pw + ': ' + vc.length + ' vertex_colors for ' + vi.length + ' ' + plural(vi.length, 'point', 'points') + ' in ' +
              'vertex_indices. rezbd only warns and writes it, and the game reads one color per ' +
              'point, so every later polygon of this model is read out of step.');
          }
          var x = get(mats[0], 'material_index');
          if (nm !== null && isInt(x) && !(0 <= x && x < nm)) {
            problem(out, 'X2', 'models.json', at('models.json', i), pw,  // rule:X2
              pw + ': material_index ' + show(x) + ' is past the end of materials.json (' + nm + ' materials, ' +
              '0 to ' + (nm - 1) + '). rezbd writes it, and the game takes an unused slot or memory past the ' +
              'materials as its material: it draws wrong, or the game crashes.');
          }
        }
      });
    }

    var nodes = topList('nodes.json');
    if (nodes !== null) checkNodes(nodes, nmo, sizes, out, at, shape, summary);

    // Each rule's problems in each file: the first MAX_EACH, then a count of the rest.
    var kept = [], counts = new Map();
    out.forEach(function (p) {
      var k = p.file + '\u0000' + p.code;
      counts.set(k, (counts.get(k) || 0) + 1);
      if (counts.get(k) <= MAX_EACH) kept.push(p);
    });
    counts.forEach(function (n, k) {
      var file = k.split('\u0000')[0], code = k.split('\u0000')[1];
      if (n > MAX_EACH) {
        problem(kept, 'Z9', file, null, null,  // rule:Z9
          (n - MAX_EACH) + ' more ' + code + ' problems in ' + file + ' like those above, not shown.', 'note');
      }
    });
    return { problems: kept, summary: summary };
  }

  function checkNodes(nodes, nmo, sizes, out, at, shape, summary) {
    var nn = nodes.length;
    summary.nodes = nn;
    var size = own(sizes, 'node_array_size') ? sizes.node_array_size : null;
    if (size !== null && nn > size) {
      problem(out, 'A1', 'nodes.json', null, null,  // rule:A1
        'nodes.json has ' + nn + ' nodes, and metadata.json\'s node_array_size is ' + size + ': raise it to ' + nn + ' or ' +
        'more.');
    }
    var good = nodes.map(function (n, i) {
      var cls = isObj(n) ? nodeClass(n) : null;
      var ok = cls !== null && typeof get(n, 'name') === 'string' &&
        ['parent_indices', 'child_indices'].every(function (k) { return Array.isArray(get(n, k)); });
      if (!ok) {
        shape('nodes.json', i, 'node ' + i, 'should have a "name", "parent_indices", "child_indices" and one ' +
          'node class in "data"');
      }
      return ok;
    });
    function who(i) { return good[i] ? 'node ' + i + ' (' + nodes[i].name + ')' : 'node ' + i; }
    function live(i) { return good[i] && nodeClass(nodes[i]) !== 'Empty'; }

    var world = null;
    for (var w = 0; w < nn; w++) if (good[w] && nodeClass(nodes[w]) === 'World') { world = w; break; }
    var inPartition = new Set();
    nodes.forEach(function (n, i) {
      if (!good[i]) return;
      var name = n.name, cls = nodeClass(n), line = at('nodes.json', i);
      if (!asciiOnly(name)) {
        problem(out, 'T1', 'nodes.json', line, who(i),  // rule:T1
          who(i) + ': the name has a letter outside plain ASCII (an accent, a curly quote); rezbd won\'t ' +
          'take it.');
      } else if (name.length > TABLE.node_name) {
        problem(out, 'T1', 'nodes.json', line, who(i),  // rule:T1
          who(i) + ': the name is ' + name.length + ' characters, and the file keeps ' + TABLE.node_name + ': rezbd ' +
          'writes "' + name.slice(0, TABLE.node_name) + '" without a word, so a script or animation that names it ' +
          'won\'t find it.');
      }
      if (cls === 'Empty') {
        if (n.parent_indices.length !== 1) {
          problem(out, 'L6', 'nodes.json', line, who(i),  // rule:L6
            who(i) + ' is a free slot (Empty), and its parent_indices holds the next free slot: it needs ' +
            'exactly one number, and has ' + n.parent_indices.length + '. rezbd stops with an error.');
        }
        return;
      }
      var model = get(n, 'model_index');
      if (nmo !== null && isInt(model) && !(-1 <= model && model < nmo)) {
        problem(out, 'X4', 'nodes.json', line, who(i),  // rule:X4
          who(i) + ': model_index ' + show(model) + ' is past the end of models.json (' + nmo + ' models, 0 to ' +
          (nmo - 1) + '; -1 for none). rezbd writes it, and the game takes memory past the models as its ' +
          'model: it draws garbage, or crashes.');
      }
      var refs = n.parent_indices.map(function (x) { return ['parent_indices', x]; })
        .concat(n.child_indices.map(function (x) { return ['child_indices', x]; }));
      var d = isObj(n.data) ? n.data[cls] : null;
      if (isObj(d)) {
        (own(TABLE.node_lists, cls) ? TABLE.node_lists[cls] : []).forEach(function (key) {
          var v = get(d, key);
          if (Array.isArray(v)) v.forEach(function (x) { refs.push([key, x]); });
        });
        (own(TABLE.node_fields, cls) ? TABLE.node_fields[cls] : []).forEach(function (key) {
          var v = get(d, key);
          if (isInt(v) && v !== -1) refs.push([key, v]);
        });
        if (cls === 'World' && Array.isArray(get(d, 'partitions'))) {
          d.partitions.forEach(function (row) {
            (Array.isArray(row) ? row : [row]).forEach(function (cell) {
              var got = isObj(cell) ? get(cell, 'node_indices') : undefined;
              if (Array.isArray(got)) {
                got.forEach(function (x) {
                  refs.push(['a partition\'s node_indices', x]);
                  if (isInt(x)) inPartition.add(x);
                });
              }
            });
          });
        }
      }
      refs.forEach(function (r) {
        var key = r[0], x = r[1];
        if (!isInt(x)) return;
        if (!(0 <= x && x < nn)) {
          problem(out, 'X5', 'nodes.json', line, who(i),  // rule:X5
            who(i) + ': ' + key + ' has ' + x + ', but nodes.json has ' + nn + ' nodes (0 to ' + (nn - 1) + '). rezbd writes it, ' +
            'and the game follows it into memory past the nodes, and crashes.');
        } else if (good[x] && !live(x)) {
          problem(out, 'L5', 'nodes.json', line, who(i),  // rule:L5
            who(i) + ': ' + key + ' has ' + x + ', which is ' + who(x) + ', a free slot (Empty). The game hands free slots ' +
            'out to new objects in play, so this link ends up pointing at something else: make it a ' +
            'real node, or take the link out.');
        }
      });
    });

    // The links, both ways: a child lists its parent, a parent its child; the world holds its children in its
    // child list or its partitions (docs/render.md: those are what it draws).
    nodes.forEach(function (n, i) {
      if (!live(i)) return;
      n.parent_indices.forEach(function (p) {
        if (!isInt(p) || !(0 <= p && p < nn) || !live(p)) return;
        if (nodes[p].child_indices.indexOf(i) >= 0 || (p === world && inPartition.has(i))) return;
        var where = p === world ? 'child_indices or any of its partitions' : 'child_indices';
        problem(out, 'L2', 'nodes.json', at('nodes.json', i), who(i),  // rule:L2
          who(i) + ' names ' + who(p) + ' as its parent, but ' + who(p) + '\'s ' + where + ' doesn\'t list it. The game ' +
          'draws and updates the world by going down those lists, so this node is never reached: it ' +
          'isn\'t drawn. Add ' + i + ' to ' + who(p) + '\'s child_indices.');
      });
      n.child_indices.forEach(function (c) {
        if (!isInt(c) || !(0 <= c && c < nn) || !live(c)) return;
        if (nodes[c].parent_indices.indexOf(i) < 0) {
          problem(out, 'L1', 'nodes.json', at('nodes.json', i), who(i),  // rule:L1
            who(i) + ' lists ' + who(c) + ' as a child, but ' + who(c) + '\'s parent_indices doesn\'t name it. Each ' +
            'link is written in both nodes, and every link in the game\'s own worlds is: ' +
            'add ' + i + ' to ' + who(c) + '\'s parent_indices, or take ' + c + ' out of this child list.');
        }
      });
    });
    if (world !== null) {
      Array.from(inPartition).sort(function (a, b) { return a - b; }).forEach(function (x) {
        if (0 <= x && x < nn && live(x) && nodes[x].parent_indices.indexOf(world) < 0) {
          problem(out, 'L4', 'nodes.json', at('nodes.json', world), who(world),  // rule:L4
            who(world) + ': a partition lists ' + who(x) + ', whose parent_indices doesn\'t name the world. ' +
            'Partitions hold the world\'s own children, so this node is drawn as one while it belongs ' +
            'to another: add ' + world + ' to its parent_indices, or take it out of the partition.');
        }
      });
    }

    // The free chain (docs/gamez.md, Adding nodes): from node_last_free through each free slot's parent_indices, then
    // every slot past the list. The game takes slots off it without looking at them.
    if (!own(sizes, 'node_last_free')) return;
    var head = sizes.node_last_free, end = TABLE.chain_end;
    if (head === -1) head = nn;  // rezbd writes the list's length
    var csize = own(sizes, 'node_array_size') ? sizes.node_array_size : null;
    var i = head, seen = new Set(), came = null, onChain = new Set(), pointer, fix;
    for (;;) {
      if (i === end) break;
      if (i >= nn || i < 0) {
        if (csize !== null && !(0 <= i && i < csize)) {
          pointer = came !== null ? 'the free slot ' + who(came) + '\'s parent_indices' : 'metadata.json\'s node_last_free';
          problem(out, 'C3', came !== null ? 'nodes.json' : 'metadata.json',  // rule:C3
            came !== null ? at('nodes.json', came) : null,
            came !== null ? who(came) : 'node_last_free',
            pointer[0].toUpperCase() + pointer.slice(1) + ' points to slot ' + i + ', past the node array (' + csize + ' slots). ' +
            'The game takes free slots from that chain without checking them, so the first new object ' +
            'in play past the last free slot crashes it. Set it to ' + nn + ', the number of nodes in ' +
            'nodes.json.');
        }
        break;
      }
      if (seen.has(i)) {
        problem(out, 'C2', 'nodes.json', at('nodes.json', came), who(came),  // rule:C2
          'The chain of free slots loops: ' + who(came) + '\'s parent_indices points back to ' + who(i) + '. Once ' +
          'the game has handed both out it hands the same slots out again, wiping objects still in play. ' +
          'Set it to ' + nn + ', the number of nodes in nodes.json.');
        break;
      }
      if (!good[i]) break;
      seen.add(i);
      if (live(i)) {
        pointer = came !== null ? 'the free slot ' + who(came) + '\'s parent_indices' : 'metadata.json\'s node_last_free';
        fix = came !== null ? 'set that parent_indices to [' + nn + ']' : 'set node_last_free to ' + nn + ' (or -1)';
        problem(out, 'C1', 'nodes.json', at('nodes.json', i), who(i),  // rule:C1
          who(i) + ' is in use, but the chain of free slots reaches it (' + pointer + ' points to it). The ' +
          'game takes free slots from that chain without looking at them: the new object it makes in play ' +
          'wipes this node while it\'s still in the world, and the next one follows its data as if it ' +
          'were a free slot. Missions on this world crash while loading or soon after. To fix it, ' + fix + ', ' +
          'the number of nodes in nodes.json: the chain then goes on past the end of your list.');
        break;
      }
      onChain.add(i);
      came = i;
      i = nodes[i].parent_indices.length === 1 ? nodes[i].parent_indices[0] : end;
      if (!isInt(i)) break;
    }
    var loose = range(0, nn).filter(function (k) { return good[k] && nodeClass(nodes[k]) === 'Empty' && !onChain.has(k); });
    if (loose.length) {
      problem(out, 'C4', 'nodes.json', at('nodes.json', loose[0]), who(loose[0]),  // rule:C4
        loose.length + ' free ' + plural(loose.length, 'slot isn\'t', 'slots aren\'t') + ' on the chain of free slots ' +
        '(the first: ' + who(loose[0]) + '), so the game never uses ' + plural(loose.length, 'it', 'them') + '. Harmless, ' +
        'but the world has that many fewer slots for new objects in play.', 'note');
    }
  }

  // ---- files ----

  function u16(b, o) { return b[o] | (b[o + 1] << 8); }
  function u32(b, o) { return (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0; }

  // The five texts from a zip (by name, in any folder inside it), as check_gamez.py's read_files: a promise of
  // { files, why } with why set when it isn't a zip this can read.
  function readZip(bytes) {
    var eocd = -1;
    for (var k = bytes.length - 22; k >= Math.max(0, bytes.length - 22 - 65535); k--) {
      if (u32(bytes, k) === 0x06054b50) { eocd = k; break; }
    }
    if (eocd < 0) return Promise.resolve({ files: {}, why: 'it isn\'t a zip' });
    var count = u16(bytes, eocd + 10), at = u32(bytes, eocd + 16), wanted = [], seen = {};
    for (var e = 0; e < count; e++) {
      if (u32(bytes, at) !== 0x02014b50) return Promise.resolve({ files: {}, why: 'its list of files is damaged' });
      var method = u16(bytes, at + 10), csize = u32(bytes, at + 20), nlen = u16(bytes, at + 28);
      var xlen = u16(bytes, at + 30), clen = u16(bytes, at + 32), local = u32(bytes, at + 42);
      var name = new TextDecoder('utf-8').decode(bytes.subarray(at + 46, at + 46 + nlen));
      var base = name.replace(/\\/g, '/').split('/').pop().toLowerCase();
      if (FILES.indexOf(base) >= 0 && !own(seen, base)) {
        seen[base] = true;
        var start = local + 30 + u16(bytes, local + 26) + u16(bytes, local + 28);
        wanted.push({ name: base, method: method, data: bytes.subarray(start, start + csize) });
      }
      at += 46 + nlen + xlen + clen;
    }
    return Promise.all(wanted.map(function (w) {
      if (w.method === 0) return Promise.resolve(w.data);
      if (w.method !== 8 || typeof DecompressionStream === 'undefined') return Promise.reject(new Error(w.name));
      var stream = new Blob([w.data]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
      return new Response(stream).arrayBuffer().then(function (b) { return new Uint8Array(b); });
    })).then(function (all) {
      var files = {};
      all.forEach(function (b, k) { files[wanted[k].name] = new TextDecoder('utf-8').decode(b); });
      return { files: files, why: null };
    }, function (err) {
      return { files: {}, why: 'this browser can\'t unpack ' + err.message + ' from it (unzip it and give the files)' };
    });
  }

  var api = { check: check, readZip: readZip, FILES: FILES, TABLE: TABLE };
  if (typeof module !== 'undefined' && module.exports) { module.exports = api; return; }

  // In a Web Worker: check what the page sends.
  if (typeof document === 'undefined') {
    root.onmessage = function (e) { root.postMessage(check(e.data)); };
    return;
  }

  // ---- the page ----

  var SELF = document.currentScript ? document.currentScript.src : null;

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function runCheck(files) {  // a promise of the result, in a worker when the browser makes one
    return new Promise(function (resolve, reject) {
      var worker = null;
      try { if (SELF && typeof Worker !== 'undefined') worker = new Worker(SELF); } catch (e) { worker = null; }
      if (!worker) {
        setTimeout(function () { try { resolve(check(files)); } catch (e) { reject(e); } }, 30);
        return;
      }
      worker.onmessage = function (e) { worker.terminate(); resolve(e.data); };
      worker.onerror = function (e) {
        e.preventDefault();
        worker.terminate();
        setTimeout(function () { try { resolve(check(files)); } catch (x) { reject(x); } }, 30);
      };
      worker.postMessage(files);
    });
  }

  function start(box) {
    var files = {}, label = {}, busy = 0;
    box.classList.add('wcheck');
    box.textContent = '';
    var input = el('input');
    input.type = 'file';
    input.multiple = true;
    input.accept = '.zip,.json';
    input.id = 'gc-files';
    input.className = 'wc-input';
    var drop = el('label', 'wc-drop');
    drop.htmlFor = input.id;
    drop.appendChild(el('span', 'wc-name display', 'gamez.zip'));
    drop.appendChild(el('span', 'wc-what', 'The zip unzbd wrote for a world\'s gamez.zbd, or the five .json files in it'));
    var status = el('span', 'wc-status', 'Drop it here, or click to choose');
    drop.appendChild(status);
    var card = el('div', 'wc-slot');
    card.appendChild(input);
    card.appendChild(drop);
    var chips = el('p', 'gc-chips');
    card.appendChild(chips);
    var clear = el('button', 'wc-btn', 'Clear');
    clear.type = 'button';
    var bar = el('div', 'wc-bar');
    bar.appendChild(clear);
    card.appendChild(bar);
    var slots = el('div', 'gc-slots');
    slots.appendChild(card);
    box.appendChild(slots);
    var results = el('div', 'wc-results');
    results.setAttribute('aria-live', 'polite');
    box.appendChild(results);
    box.appendChild(el('p', 'wc-private', 'Your files stay in your browser: nothing is uploaded or kept.'));

    clear.addEventListener('click', function () { input.value = ''; files = {}; label = {}; render(); });
    input.addEventListener('change', function () { take(input.files); });
    ['dragenter', 'dragover'].forEach(function (t) {
      box.addEventListener(t, function (e) { e.preventDefault(); card.classList.add('wc-over'); });
    });
    ['dragleave', 'drop'].forEach(function (t) {
      box.addEventListener(t, function () { card.classList.remove('wc-over'); });
    });
    box.addEventListener('drop', function (e) { e.preventDefault(); take(e.dataTransfer.files); });

    function take(list) {
      Array.prototype.forEach.call(list, function (f) {
        var n = f.name.toLowerCase();
        if (!/\.zip$/.test(n) && FILES.indexOf(n) < 0) return;
        busy++;
        render();
        f.arrayBuffer().then(function (buf) {
          var bytes = new Uint8Array(buf);
          if (/\.zip$/.test(n)) {
            return readZip(bytes).then(function (r) {
              if (r.why) { status.textContent = f.name + ': ' + r.why; return; }
              files = r.files;
              label = {};
              FILES.forEach(function (k) { if (own(files, k)) label[k] = f.name; });
            });
          }
          files[n] = new TextDecoder('utf-8').decode(bytes);
          label[n] = f.name;
        }).catch(function () { status.textContent = 'Couldn\'t read ' + f.name; })
          .then(function () { busy--; render(); });
      });
    }

    var run = 0;
    function render() {
      chips.textContent = '';
      FILES.forEach(function (k) { chips.appendChild(el('span', own(files, k) ? 'gc-chip gc-on' : 'gc-chip', k)); });
      card.classList.toggle('wc-has', Object.keys(files).length > 0);
      results.textContent = '';
      if (busy) { results.appendChild(el('p', 'wc-hint', 'Reading…')); return; }
      if (!Object.keys(files).length) {
        results.appendChild(el('p', 'wc-hint', 'Give it a world\'s gamez files and the problems show here.'));
        return;
      }
      status.textContent = Object.keys(files).length + ' of 5 files';
      var mine = ++run, t0 = Date.now();
      results.appendChild(el('p', 'wc-hint', 'Checking…'));
      runCheck(files).then(function (r) {
        if (mine !== run) return;
        show(r, Date.now() - t0);
      }, function (e) {
        if (mine !== run) return;
        results.textContent = '';
        results.appendChild(el('p', 'wc-hint', 'The check stopped: ' + e.message));
      });
    }

    function item(p) {
      var li = el('li', 'wc-p wc-' + p.severity);
      var head = el('div', 'wc-head');
      head.appendChild(el('span', 'wc-badge', p.severity === 'note' ? 'note' : 'problem'));
      if (p.line !== null) head.appendChild(el('span', 'wc-where', p.file + ' line ' + p.line));
      if (p.where) head.appendChild(el('span', 'wc-weapon', p.where));
      li.appendChild(head);
      li.appendChild(el('p', 'wc-text', p.text));
      return li;
    }

    function show(r, ms) {
      results.textContent = '';
      var ps = r.problems, errors = ps.filter(function (p) { return p.severity === 'error'; }).length;
      var sum = el('div', 'wc-summary ' + (errors ? 'wc-bad' : 'wc-good'));
      sum.appendChild(el('strong', 'display', errors ? errors + ' ' + plural(errors, 'problem', 'problems') : 'No problems found'));
      var parts = [];
      ['textures', 'materials', 'models', 'nodes'].forEach(function (k) {
        if (own(r.summary, k)) parts.push(r.summary[k] + ' ' + k);
      });
      sum.appendChild(el('span', '', parts.join(', ') + ' · checked in ' + (ms / 1000).toFixed(1) + ' s'));
      results.appendChild(sum);
      FILES.forEach(function (f) {
        var mine = ps.filter(function (p) { return p.file === f; });
        if (!mine.length) return;
        var sec = el('section', 'wc-group');
        sec.appendChild(el('h3', 'display', f));
        var ul = el('ul', 'wc-list');
        mine.sort(function (a, b) { return (a.severity === 'note') - (b.severity === 'note'); }).forEach(function (p) { ul.appendChild(item(p)); });
        sec.appendChild(ul);
        results.appendChild(sec);
      });
      var notes = [];
      FILES.forEach(function (f) { if (!own(files, f)) notes.push(f + ' wasn\'t given, so the rules that need it weren\'t checked.'); });
      notes.push('Not checked here: whether the textures are in the world\'s texture files, and the names animations ' +
        'and scripts use. Those live in other files.');
      var ul2 = el('ul', 'wc-notes');
      notes.forEach(function (t) { ul2.appendChild(el('li', '', t)); });
      results.appendChild(ul2);
    }
    render();
  }

  function boot() {
    var box = document.getElementById('gamez-check');
    if (box) start(box);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})(typeof self !== 'undefined' ? self : typeof window !== 'undefined' ? window : globalThis);
