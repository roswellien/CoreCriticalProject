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
    "chain_end": 16777215,
    "anim_name": 31,
    "anim_ref_lists": ["objects", "nodes", "lights", "puffers", "dynamic_sounds", "static_sounds"],
    "anim_found_lists": ["objects", "nodes"],
    "anim_made_lists": ["lights", "dynamic_sounds"],
    "weapon_anims": ["ANIMATION", "ANIMATION_ATTACHED", "ANIMATION_MIN_RANGE", "MODEL_ANIMATION", "SURFACE_ANIMATION",
                     "DESTROY_ANIMATION", "KILL_ANIMATION", "DAMAGE_ANIMATION", "DAMAGE_ANIM_ON_HEALTH"],
    "weapon_nodes": ["MODEL"]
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
    checkAnim(files, nodes, out, summary);

    // Each rule's problems in each file (the anim definitions count as one file): the first MAX_EACH, then a count
    // of the rest.
    var kept = [], counts = new Map();
    out.forEach(function (p) {
      var k = groupOf(p.file) + '\u0000' + p.code;
      counts.set(k, (counts.get(k) || 0) + 1);
      if (counts.get(k) <= MAX_EACH) kept.push(p);
    });
    counts.forEach(function (n, k) {
      var file = k.split('\u0000')[0], code = k.split('\u0000')[1];
      if (n > MAX_EACH) {
        problem(kept, 'Z9', file !== ANIM_DEFS ? file : ANIM_META, null, null,  // rule:Z9
          (n - MAX_EACH) + ' more ' + code + ' problems in ' + file + ' like those above, not shown.', 'note');
      }
    });
    return { problems: kept, summary: summary };
  }

  var ANIM_META = 'anim/metadata.json', ANIM_DEFS = 'the anim files';

  function groupOf(file) { return file.indexOf('anim/') === 0 && file !== ANIM_META ? ANIM_DEFS : file; }

  // ---- anim.zbd beside its world (docs/anim.md, the fixup pass) ----

  function lineOf(text, needle, after) {  // the line needle is first on, past the first `after` when given
    var start = 0;
    if (after !== undefined) {
      start = text.indexOf(after);
      if (start < 0) return null;
    }
    var at = text.indexOf(needle, start);
    return at < 0 ? null : text.slice(0, at).split('\n').length;
  }

  function quoted(s) { return JSON.stringify(s); }
  function noBom(t) { return t.replace(/^﻿+/, ''); }
  function only(o) { return o[Object.keys(o)[0]]; }

  function animShape(d) {  // what's wrong with a definition's shape for these checks, or null
    if (!isObj(d)) return 'should be one { } block';
    var keys = ['name', 'anim_name', 'anim_root_name'];
    for (var i = 0; i < keys.length; i++) if (typeof get(d, keys[i]) !== 'string') return 'should have a "' + keys[i] + '"';
    var lists = TABLE.anim_ref_lists;
    for (i = 0; i < lists.length; i++) {
      var v = get(d, lists[i]);
      if (v !== undefined && v !== null && !(Array.isArray(v) && v.every(function (x) { return isObj(x) && typeof get(x, 'name') === 'string'; }))) {
        return 'its "' + lists[i] + '" should be null or a list of { } blocks, each with a "name"';
      }
    }
    v = get(d, 'activ_prereqs');
    if (v !== undefined && v !== null && !(Array.isArray(v) && v.every(function (x) {
      return isObj(x) && Object.keys(x).length === 1 && isObj(only(x)) && typeof get(only(x), 'name') === 'string';
    }))) return 'its "activ_prereqs" should be null or a list of one-key { } blocks, each with a "name"';
    return null;
  }

  function animEvents(d) {  // each event of the definition, as [kind, its fields]
    var seqs = [get(d, 'reset_state')].concat(Array.isArray(get(d, 'sequences')) ? d.sequences : []), r = [];
    seqs.forEach(function (s) {
      var evs = isObj(s) ? get(s, 'events') : null;
      (Array.isArray(evs) ? evs : []).forEach(function (ev) {
        var data = isObj(ev) ? get(ev, 'data') : null;
        if (isObj(data) && Object.keys(data).length === 1) {
          var kind = Object.keys(data)[0];
          r.push([kind, isObj(data[kind]) ? data[kind] : {}]);
        }
      });
    });
    return r;
  }

  function listOf(d, k) { var v = get(d, k); return Array.isArray(v) ? v : []; }

  function weaponNames(w) {  // from weapons.json: [weapon, key, name] for each animation and node name, in file order
    var top = Array.isArray(w) && w.length === 1 && Array.isArray(w[0]) ? w[0] : w;
    if (!Array.isArray(top) || top.indexOf('BALLISTICS') < 0) return null;
    var k = top.indexOf('BALLISTICS');
    var b = k + 1 < top.length && Array.isArray(top[k + 1]) ? top[k + 1] : [];
    var keys = TABLE.weapon_anims.concat(TABLE.weapon_nodes), found = [];
    function strings(v) { return Array.isArray(v) ? v.filter(function (x) { return typeof x === 'string'; }) : []; }
    function walk(v, weapon) {
      v.forEach(function (x, j) {
        if (typeof x === 'string' && keys.indexOf(x) >= 0 && j + 1 < v.length && Array.isArray(v[j + 1])) {
          if (x === 'DAMAGE_ANIM_ON_HEALTH') {
            v[j + 1].forEach(function (pair) { strings(pair).forEach(function (s) { found.push([weapon, x, s]); }); });
          } else if (strings(v[j + 1]).length) {
            found.push([weapon, x, strings(v[j + 1])[0]]);
          }
        } else if (Array.isArray(x)) {
          walk(x, weapon);
        }
      });
    }
    for (var i = 0; i < b.length - 1; i++) if (typeof b[i] === 'string' && Array.isArray(b[i + 1])) walk(b[i + 1], b[i]);
    return found;
  }

  function checkAnim(files, nodes, out, summary) {
    var nAnim = TABLE.anim_name, nNode = TABLE.node_name, world = null, byName = new Map();
    if (Array.isArray(nodes)) {
      world = new Set();
      nodes.forEach(function (n, i) {
        if (isObj(n) && typeof get(n, 'name') === 'string' && [null, 'Empty'].indexOf(nodeClass(n)) < 0) {
          var nm = n.name.slice(0, nNode);
          world.add(nm);
          if (!byName.has(nm)) byName.set(nm, []);
          byName.get(nm).push(i);
        }
      });
    }

    var under = new Map();
    function subtree(name) {  // every name at or under a world node of that name (0x4f9d60 searches a node and its children)
      if (!under.has(name)) {
        var got = new Set([name]), todo = (byName.get(name) || []).slice(), seen = new Set();
        while (todo.length) {
          var i = todo.pop();
          if (seen.has(i) || !(i >= 0 && i < nodes.length) || !isObj(nodes[i]) || typeof get(nodes[i], 'name') !== 'string') continue;
          seen.add(i);
          got.add(nodes[i].name.slice(0, nNode));
          var kids = get(nodes[i], 'child_indices');
          (Array.isArray(kids) ? kids : []).forEach(function (c) { if (isInt(c)) todo.push(c); });
        }
        under.set(name, got);
      }
      return under.get(name);
    }

    var animNames = null, made = new Set();
    var metaText = own(files, ANIM_META) ? files[ANIM_META] : null;
    if (metaText !== null && metaText !== undefined) {
      metaText = noBom(metaText);
      var meta = null;
      try {
        meta = parse(metaText);
      } catch (e) {
        if (!(e instanceof JsonError)) throw e;
        problem(out, 'Z0', ANIM_META, e.line, null,  // rule:Z0
          ANIM_META + ' isn\'t valid JSON' + (e.line ? ' at line ' + e.line + ', column ' + e.column : '') +
          ': ' + e.what + '. rezbd won\'t take it, and the animations weren\'t checked.');
      }
      var listed = isObj(meta) ? get(meta, 'anim_def_names') : undefined;
      if (listed === undefined) listed = null;
      if (meta !== null && !(Array.isArray(listed) && listed.every(function (x) { return typeof x === 'string'; }))) {
        problem(out, 'Z1', ANIM_META, null, ANIM_META,  // rule:Z1
          ANIM_META + ': its "anim_def_names" should be a list of names. unzbd writes it that way, and rezbd ' +
          'won\'t take it otherwise; the animations weren\'t checked.');
        listed = null;
      }
      if (listed !== null) {
        summary.animations = listed.length;
        var defs = [];
        listed.forEach(function (name) {
          var key = 'anim/' + name + '.json';
          var text = own(files, key) ? files[key] : null;
          if (text === null || text === undefined) {
            problem(out, 'D1', ANIM_META, lineOf(metaText, quoted(name), '"anim_def_names"'), name,  // rule:D1
              '"' + name + '" is in anim_def_names, but there\'s no ' + name + '.json beside it. rezbd stops with ' +
              'an error.');
            return;
          }
          text = noBom(text);
          var d;
          try {
            d = parse(text);
          } catch (e) {
            if (!(e instanceof JsonError)) throw e;
            problem(out, 'Z0', key, e.line, name,  // rule:Z0
              name + '.json isn\'t valid JSON' + (e.line ? ' at line ' + e.line + ', column ' + e.column : '') +
              ': ' + e.what + '. rezbd won\'t take it, and nothing else in it was checked.');
            return;
          }
          var why = animShape(d);
          if (why) {
            problem(out, 'Z1', key, null, name,  // rule:Z1
              name + '.json ' + why + '. unzbd writes it that way, and rezbd won\'t take it otherwise; the ' +
              'rest of it wasn\'t checked.');
            return;
          }
          defs.push([key, name, d, text]);
        });
        var scripts = get(meta, 'script_names');
        scripts = Array.isArray(scripts) ? scripts.filter(function (x) { return typeof x === 'string'; }) : [];
        scripts.forEach(function (name) {
          if (!own(files, 'anim/' + name + '.json')) {
            problem(out, 'D1', ANIM_META, lineOf(metaText, quoted(name), '"script_names"'), name,  // rule:D1
              '"' + name + '" is in script_names, but there\'s no ' + name + '.json beside it. rezbd stops with an ' +
              'error.');
          }
        });
        var wanted = new Set(listed.concat(scripts).map(function (name) { return 'anim/' + name + '.json'; }));
        Object.keys(files).forEach(function (key) {
          if (key.indexOf('anim/') === 0 && key !== ANIM_META && !wanted.has(key)) {
            var stem = key.slice(5, -5);
            problem(out, 'D2', key, null, stem,  // rule:D2
              stem + '.json isn\'t in ' + ANIM_META + '\'s anim_def_names (or script_names), so rezbd leaves it ' +
              'out: nothing in it reaches the game. Add "' + stem + '" to the list to use it.', 'warning');
          }
        });
        animNames = new Set(defs.map(function (x) { return x[2].anim_name.slice(0, nAnim); }));

        defs.forEach(function (x) {
          var key = x[0], name = x[1], d = x[2], text = x[3];
          // Names: rezbd keeps 31 characters of each (mech3ax's from_str_padded), and stops at non-ASCII ones.
          var names = [['its node name', d.name, '"name"'], ['anim_name', d.anim_name, '"anim_name"'],
            ['anim_root_name', d.anim_root_name, '"anim_root_name"']];
          TABLE.anim_ref_lists.forEach(function (lk) {
            listOf(d, lk).forEach(function (r) { names.push(['a name in ' + lk, r.name, '"' + lk + '"']); });
          });
          listOf(d, 'activ_prereqs').forEach(function (r) { names.push(['an activation prerequisite', only(r).name, '"activ_prereqs"']); });
          animEvents(d).forEach(function (ev) {
            if (ev[0] === 'CallObjectConnector' && typeof get(ev[1], 'name') === 'string') {
              names.push(['a CallObjectConnector', ev[1].name, '"CallObjectConnector"']);
            }
          });
          var told = new Set();
          names.forEach(function (n) {
            var what = n[0], s = n[1], after = n[2];
            if (told.has(s)) return;
            told.add(s);
            var line = lineOf(text, quoted(s), after);
            if (!asciiOnly(s)) {
              problem(out, 'T1', key, line, name,  // rule:T1
                name + ': ' + what + ', "' + s + '", has a letter outside plain ASCII (an accent, a curly quote); ' +
                'rezbd won\'t take it.');
            } else if (s.length > nAnim) {
              problem(out, 'T1', key, line, name,  // rule:T1
                name + ': ' + what + ', "' + s + '", is ' + s.length + ' characters, and the file keeps ' + nAnim + ': rezbd ' +
                'writes "' + s.slice(0, nAnim) + '" without a word, and the game looks for that name.', 'warning');
            }
          });

          // A connector is started by the name of the animation it draws (0x506290); none of that name, none is drawn.
          animEvents(d).forEach(function (ev) {
            var s = get(ev[1], 'name');
            if (ev[0] === 'CallObjectConnector' && typeof s === 'string' && !animNames.has(s.slice(0, nAnim))) {
              problem(out, 'D5', key, lineOf(text, quoted(s), '"CallObjectConnector"'), name,  // rule:D5
                name + ': a CallObjectConnector starts "' + s + '", and no animation in these files has ' +
                'that anim_name. The game finds none, so the connector is never drawn.', 'warning');
            }
          });
        });

        // The pairing (docs/anim.md, Fixup pass): each definition's node, root and object and node names are looked
        // up in the world as the mission loads; the lights and sound nodes a definition makes join the world under
        // their names. The first name the game can't find ends the load.
        if (world !== null) {
          defs.forEach(function (x) {
            var key = x[0], name = x[1], d = x[2], text = x[3];
            function known(s) { return world.has(s.slice(0, nAnim)) || made.has(s.slice(0, nAnim)); }
            if (!known(d.name)) {
              problem(out, 'P1', key, lineOf(text, quoted(d.name), '"name"'), name,  // rule:P1
                name + ': its node, "' + d.name + '", isn\'t a node in this world\'s nodes.json. The ' +
                'game looks each animation\'s node up as the mission loads, stops reading the ' +
                'animations at the first it can\'t find, and the mission crashes as it starts. An ' +
                'anim.zbd only works beside the gamez.zbd it was made for: check both from the same ' +
                'world.');
            }
            if (!known(d.anim_root_name)) {
              problem(out, 'P2', key, lineOf(text, quoted(d.anim_root_name), '"anim_root_name"'),  // rule:P2
                name,
                name + ': its anim_root_name, "' + d.anim_root_name + '", isn\'t a node in this world. ' +
                'The game stops reading the animations there, and the mission crashes as it starts.');
            }
            TABLE.anim_made_lists.forEach(function (lk) {
              listOf(d, lk).forEach(function (r) { made.add(r.name.slice(0, nAnim)); });
            });
            TABLE.anim_found_lists.forEach(function (lk) {
              listOf(d, lk).forEach(function (r) {
                if (!known(r.name)) {
                  problem(out, 'P2', key, lineOf(text, quoted(r.name), '"' + lk + '"'),  // rule:P2
                    name,
                    name + ': "' + r.name + '" in its ' + lk + ' isn\'t a node in this world. The game ' +
                    'stops reading the animations there, and the mission crashes as it starts.');
                }
              });
            });
            var last = null, prereqs = listOf(d, 'activ_prereqs');
            for (var i = 0; i < prereqs.length; i++) {
              var kind = Object.keys(prereqs[i])[0], v = prereqs[i][kind];
              if (kind === 'Animation') continue;
              var s = v.name.slice(0, nAnim);
              var ok = last !== null ? subtree(last).has(s) : known(s);
              if (!ok) {
                var underLast = last ? ' under "' + last + '" (the node the prerequisite before it found)' : '';
                problem(out, 'P3', key, lineOf(text, quoted(v.name), '"activ_prereqs"'),  // rule:P3
                  name,
                  name + ': its activation prerequisite names the node "' + v.name + '", which isn\'t ' +
                  'in this world' + underLast + '. The game drops every activation prerequisite of this ' +
                  'animation, so it runs without waiting for any of them.', 'warning');
                break;
              }
              last = kind === 'Parent' ? s : null;
            }
          });
        }
      }
    }

    // A weapon's animations are found by anim_name in the mission's anim.zbd (0x50b450), its MODEL among the world's
    // nodes; weapons.zrd is shared by every world, so each world's files need them all.
    var wtext = own(files, 'weapons.json') ? files['weapons.json'] : null;
    if (wtext !== null && wtext !== undefined && (animNames !== null || world !== null)) {
      wtext = noBom(wtext);
      var names = null;
      try {
        names = weaponNames(parse(wtext));
      } catch (e) {
        if (!(e instanceof JsonError)) throw e;
      }
      if (names === null) {
        problem(out, 'W0', 'weapons.json', null, null,  // rule:W0
          'weapons.json isn\'t a weapons list this can read (check it with the weapons check), so its ' +
          'animations and models weren\'t checked against this world.', 'note');
        return;
      }
      var missing = new Map();
      names.forEach(function (n) {
        var weapon = n[0], k = n[1], s = n[2], isNode = TABLE.weapon_nodes.indexOf(k) >= 0, code = null;
        if (isNode && world !== null && !world.has(s.slice(0, nNode)) && !made.has(s.slice(0, nAnim))) code = 'W2';
        else if (!isNode && animNames !== null && !animNames.has(s.slice(0, nAnim))) code = 'W1';
        if (code === null) return;
        var mk = code + '\u0000' + s;
        if (!missing.has(mk)) missing.set(mk, []);
        missing.get(mk).push(k + ' of ' + weapon);
      });
      missing.forEach(function (uses, mk) {
        var code = mk.split('\u0000')[0], s = mk.slice(code.length + 1), line = lineOf(wtext, quoted(s));
        if (code === 'W1') {
          problem(out, 'W1', 'weapons.json', line, s,  // rule:W1
            '"' + s + '" (' + uses.join(', ') + ') isn\'t the anim_name of any animation in this world\'s anim files. ' +
            'The game finds none of that name, so none plays.', 'warning');
        } else {
          problem(out, 'W2', 'weapons.json', line, s,  // rule:W2
            '"' + s + '" (' + uses.join(', ') + ') isn\'t a node in this world\'s nodes.json. The game finds no ' +
            'model of that name, so the shot has nothing to draw.', 'warning');
        }
      });
    }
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

  // Every .json in a zip, as [path, text] in the zip's order (check_gamez.py's read_entries): a promise of
  // { entries, why } with why set when it isn't a zip this can read.
  function readZip(bytes, prefix) {
    prefix = prefix || '';
    var eocd = -1;
    for (var k = bytes.length - 22; k >= Math.max(0, bytes.length - 22 - 65535); k--) {
      if (u32(bytes, k) === 0x06054b50) { eocd = k; break; }
    }
    if (eocd < 0) return Promise.resolve({ entries: [], why: 'it isn\'t a zip' });
    var count = u16(bytes, eocd + 10), at = u32(bytes, eocd + 16), wanted = [];
    for (var e = 0; e < count; e++) {
      if (u32(bytes, at) !== 0x02014b50) return Promise.resolve({ entries: [], why: 'its list of files is damaged' });
      var method = u16(bytes, at + 10), csize = u32(bytes, at + 20), nlen = u16(bytes, at + 28);
      var xlen = u16(bytes, at + 30), clen = u16(bytes, at + 32), local = u32(bytes, at + 42);
      var name = new TextDecoder('utf-8').decode(bytes.subarray(at + 46, at + 46 + nlen));
      if (/\.json$/i.test(name)) {
        var start = local + 30 + u16(bytes, local + 26) + u16(bytes, local + 28);
        wanted.push({ name: name, method: method, data: bytes.subarray(start, start + csize) });
      }
      at += 46 + nlen + xlen + clen;
    }
    return Promise.all(wanted.map(function (w) {
      if (w.method === 0) return Promise.resolve(w.data);
      if (w.method !== 8 || typeof DecompressionStream === 'undefined') return Promise.reject(new Error(w.name));
      var stream = new Blob([w.data]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
      return new Response(stream).arrayBuffer().then(function (b) { return new Uint8Array(b); });
    })).then(function (all) {
      return { entries: all.map(function (b, k) { return [prefix + wanted[k].name, new TextDecoder('utf-8').decode(b)]; }), why: null };
    }, function (err) {
      return { entries: [], why: 'this browser can\'t unpack ' + err.message + ' from it (unzip it and give the files)' };
    });
  }

  var WEAPONS = ['weapons.json', 'weapons.zrd.json'];

  // [path, text] pairs, from zips and folders, into the files check() takes (check_gamez.py's classify): a folder
  // whose metadata.json has anim_def_names is an anim export, its .json files going in as anim/<name>; any other
  // folder gives the five gamez files by name; weapons.json (or weapons.zrd.json) is taken from anywhere. The first
  // copy of each wins, and a second anim export is left out whole.
  function classify(entries) {
    var groups = new Map();
    entries.forEach(function (e) {
      var path = e[0].replace(/\\/g, '/'), cut = path.lastIndexOf('/');
      var folder = cut < 0 ? '' : path.slice(0, cut), base = path.slice(cut + 1);
      if (!groups.has(folder)) groups.set(folder, []);
      groups.get(folder).push([base, noBom(e[1])]);
    });
    var files = {};
    function take(k, t) { if (!own(files, k)) files[k] = t; }
    groups.forEach(function (group) {
      var meta = null;
      for (var i = 0; i < group.length; i++) if (group[i][0].toLowerCase() === 'metadata.json') { meta = group[i][1]; break; }
      var isAnim = meta !== null && meta.indexOf('"anim_def_names"') >= 0;
      if (isAnim && own(files, ANIM_META)) return;
      group.forEach(function (g) {
        var base = g[0], low = base.toLowerCase();
        if (WEAPONS.indexOf(low) >= 0) take('weapons.json', g[1]);
        else if (isAnim && /\.json$/.test(low)) take(low === 'metadata.json' ? ANIM_META : 'anim/' + base, g[1]);
        else if (!isAnim && FILES.indexOf(low) >= 0) take(low, g[1]);
      });
    });
    return files;
  }

  var api = { check: check, readZip: readZip, classify: classify, runCheck: runCheck, FILES: FILES, TABLE: TABLE };
  if (typeof module !== 'undefined' && module.exports) { module.exports = api; return; }
  root.GamezCheck = api;  // the mech check's page reads zips with readZip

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
    var entries = [], files = {}, busy = 0, said = [];
    box.classList.add('wcheck');
    box.textContent = '';
    var input = el('input');
    input.type = 'file';
    input.multiple = true;
    input.accept = '.zip,.json';
    input.id = 'gc-files';
    input.className = 'wc-input';
    var folder = el('input');
    folder.type = 'file';
    folder.multiple = true;
    folder.setAttribute('webkitdirectory', '');
    folder.id = 'gc-folder';
    folder.className = 'wc-input';
    var drop = el('label', 'wc-drop');
    drop.htmlFor = input.id;
    drop.appendChild(el('span', 'wc-name display', 'A world\'s files'));
    drop.appendChild(el('span', 'wc-what', 'The zips unzbd wrote for a world\'s gamez.zbd and anim.zbd, their folders, ' +
      'and weapons.json (from reader.zbd), or one folder holding them'));
    var status = el('span', 'wc-status', 'Drop them here, or click to choose');
    drop.appendChild(status);
    var card = el('div', 'wc-slot');
    card.appendChild(input);
    card.appendChild(folder);
    card.appendChild(drop);
    var chips = el('p', 'gc-chips');
    card.appendChild(chips);
    var pick = el('label', 'wc-btn', 'Choose a folder');
    pick.htmlFor = folder.id;
    var clear = el('button', 'wc-btn', 'Clear');
    clear.type = 'button';
    var bar = el('div', 'wc-bar');
    bar.appendChild(pick);
    bar.appendChild(clear);
    card.appendChild(bar);
    var slots = el('div', 'gc-slots');
    slots.appendChild(card);
    box.appendChild(slots);
    var results = el('div', 'wc-results');
    results.setAttribute('aria-live', 'polite');
    box.appendChild(results);
    box.appendChild(el('p', 'wc-private', 'Your files stay in your browser: nothing is uploaded or kept.'));

    clear.addEventListener('click', function () { input.value = ''; folder.value = ''; entries = []; said = []; render(); });
    input.addEventListener('change', function () { takeFiles(Array.prototype.map.call(input.files, function (f) { return [f.name, f]; })); });
    folder.addEventListener('change', function () {
      takeFiles(Array.prototype.map.call(folder.files, function (f) { return [f.webkitRelativePath || f.name, f]; }));
    });
    ['dragenter', 'dragover'].forEach(function (t) {
      box.addEventListener(t, function (e) { e.preventDefault(); card.classList.add('wc-over'); });
    });
    ['dragleave', 'drop'].forEach(function (t) {
      box.addEventListener(t, function () { card.classList.remove('wc-over'); });
    });
    box.addEventListener('drop', function (e) {
      e.preventDefault();
      var items = e.dataTransfer.items, roots = [];
      if (items && items.length && items[0].webkitGetAsEntry) {
        Array.prototype.forEach.call(items, function (it) { var en = it.webkitGetAsEntry(); if (en) roots.push(en); });
        busy++;
        render();
        Promise.all(roots.map(function (en) { return walk(en, ''); })).then(function (lists) {
          busy--;
          takeFiles([].concat.apply([], lists));
        }, function () { busy--; status.textContent = 'Couldn\'t read that folder'; render(); });
      } else {
        takeFiles(Array.prototype.map.call(e.dataTransfer.files, function (f) { return [f.name, f]; }));
      }
    });

    function walk(en, at) {  // a promise of [path, File] for each file under a dropped entry
      if (en.isFile) return new Promise(function (ok, no) { en.file(function (f) { ok([[at + en.name, f]]); }, no); });
      var reader = en.createReader(), all = [];
      return new Promise(function (ok, no) {
        (function more() {
          reader.readEntries(function (got) {
            if (!got.length) {
              Promise.all(all.map(function (c) { return walk(c, at + en.name + '/'); }))
                .then(function (lists) { ok([].concat.apply([], lists)); }, no);
              return;
            }
            all = all.concat(Array.prototype.slice.call(got));
            more();
          }, no);
        })();
      });
    }

    function takeFiles(list) {
      list = list.filter(function (p) { return /\.(zip|json)$/i.test(p[0]); });
      if (!list.length) { render(); return; }
      busy++;
      render();
      Promise.all(list.map(function (p) {
        return p[1].arrayBuffer().then(function (buf) {
          var bytes = new Uint8Array(buf);
          if (/\.zip$/i.test(p[0])) {
            return readZip(bytes, p[0] + '/').then(function (r) {
              if (r.why) said.push(p[1].name + ': ' + r.why);
              return r.entries;
            });
          }
          return [[p[0], new TextDecoder('utf-8').decode(bytes)]];
        }, function () { said.push('Couldn\'t read ' + p[1].name); return []; });
      })).then(function (lists) {
        lists.forEach(function (l) { entries = entries.concat(l); });
        busy--;
        render();
      });
    }

    var run = 0;
    function render() {
      files = classify(entries);
      var defs = Object.keys(files).filter(function (k) { return groupOf(k) === ANIM_DEFS; }).length;
      chips.textContent = '';
      FILES.concat(['anim', 'weapons.json']).forEach(function (k) {
        var on = k === 'anim' ? own(files, ANIM_META) : own(files, k);
        chips.appendChild(el('span', on ? 'gc-chip gc-on' : 'gc-chip', k === 'anim' ? 'anim (' + defs + ' files)' : k));
      });
      card.classList.toggle('wc-has', Object.keys(files).length > 0);
      results.textContent = '';
      if (busy) { results.appendChild(el('p', 'wc-hint', 'Reading…')); return; }
      if (said.length) status.textContent = said.join('; ');
      if (!Object.keys(files).length) {
        results.appendChild(el('p', 'wc-hint', 'Give it a world\'s files and the problems show here.'));
        return;
      }
      if (!said.length) status.textContent = 'Add more, or Clear to start again';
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
      head.appendChild(el('span', 'wc-badge', p.severity === 'error' ? 'problem' : p.severity));
      if (p.line !== null) head.appendChild(el('span', 'wc-where', p.file + ' line ' + p.line));
      if (p.where) head.appendChild(el('span', 'wc-weapon', p.where));
      li.appendChild(head);
      li.appendChild(el('p', 'wc-text', p.text));
      return li;
    }

    // What's already changed in the gamez given, against the game's world it is most like (stock-diff.js, when it is
    // on the page). Needs textures, materials, models and nodes.
    function compareStock(spot) {
      var sd = root.StockDiff, mine = run;
      if (!sd || !sd.KINDS.every(function (k) { return own(files, k + '.json'); })) return;
      var hw;
      try {
        var w = {};
        sd.KINDS.forEach(function (k) { w[k] = JSON.parse(files[k + '.json'].replace(/^\ufeff/, '')); });
        hw = sd.hashWorld(w);
      } catch (e) { return; }
      sd.worlds().then(function (t) {
        if (mine !== run) return;
        spot.appendChild(sd.panel(sd.worldGroups(sd.world(null, hw, t)), 'Already changed in this world'));
      }, function () {});
    }

    function count(ps, sev) { return ps.filter(function (p) { return p.severity === sev; }).length; }

    function show(r, ms) {
      results.textContent = '';
      var ps = r.problems, errors = count(ps, 'error'), warnings = count(ps, 'warning');
      var sum = el('div', 'wc-summary ' + (errors ? 'wc-bad' : 'wc-good'));
      var head = [];
      if (errors) head.push(errors + ' ' + plural(errors, 'problem', 'problems'));
      if (warnings) head.push(warnings + ' ' + plural(warnings, 'warning', 'warnings'));
      sum.appendChild(el('strong', 'display', head.length ? head.join(', ') : 'No problems found'));
      var parts = [];
      ['textures', 'materials', 'models', 'nodes', 'animations'].forEach(function (k) {
        if (own(r.summary, k)) parts.push(r.summary[k] + ' ' + k);
      });
      sum.appendChild(el('span', '', parts.join(', ') + ' · checked in ' + (ms / 1000).toFixed(1) + ' s'));
      results.appendChild(sum);
      var spot = el('div');
      results.appendChild(spot);
      compareStock(spot);
      var order = FILES.concat(['weapons.json', ANIM_META]);
      ps.forEach(function (p) { if (order.indexOf(p.file) < 0) order.push(p.file); });
      order.forEach(function (f) {
        var mine = ps.filter(function (p) { return p.file === f; });
        if (!mine.length) return;
        var sec = el('section', 'wc-group');
        sec.appendChild(el('h3', 'display', f));
        var ul = el('ul', 'wc-list');
        var rank = { error: 0, warning: 1, note: 2 };
        mine.sort(function (a, b) { return rank[a.severity] - rank[b.severity]; }).forEach(function (p) { ul.appendChild(item(p)); });
        sec.appendChild(ul);
        results.appendChild(sec);
      });
      var notes = [];
      FILES.forEach(function (f) { if (!own(files, f)) notes.push('gamez ' + f + ' wasn\'t given, so the rules that need it weren\'t checked.'); });
      if (!own(files, ANIM_META)) notes.push('The anim files weren\'t given (the zip unzbd writes for the same world\'s anim.zbd), so the animations weren\'t checked against this world.');
      if (!own(files, 'weapons.json')) notes.push('weapons.json wasn\'t given, so the weapons\' animations and models weren\'t checked against this world.');
      notes.push('Not checked here: whether the textures are in the world\'s texture files, the sound names, the names ' +
        'scripts use, and the animations one animation starts or stops by name (the game\'s own files name many ' +
        'that don\'t exist, which does nothing).');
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
