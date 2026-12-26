/* The node mover: the game's zbd/mechlib.zbd in, a mech's model shown as a tree of its nodes, one node moved (an elbow,
 * a knee, a foot's pivot, the torso's pivot, a firepoint), and the same mechlib.zbd out with only that mech's two
 * models changed. moveNode is edit_mechlib.py's move_node in JavaScript, held to the same output by
 * test_mechlib_edit.py; gamez-zbd.js reads and writes the file (mech3ax's own code); mech-check.js checks the result.
 * What the game does with a node's place: docs/mechlib.md, "Moving a node". Nothing is sent anywhere or kept. */
(function (root) {
  'use strict';

  var node = typeof module !== 'undefined' && module.exports;
  var MC = node ? require('./mech-check.js') : root.MechCheck;
  var PARTS = ['hip', 'torso', 'head', 'larm', 'rarm', 'lhand', 'rhand', 'lthigh', 'rthigh', 'lcalf', 'rcalf', 'lfoot',
    'rfoot'];
  var LEGS = [['lthigh', 'lcalf', 'lfoot'], ['rthigh', 'rcalf', 'rfoot']];
  var FAR = 100.0, SHORT = 0.05, STRETCH = 0.25;

  function EditError(message) { this.message = message; this.name = 'EditError'; }
  EditError.prototype = Object.create(Error.prototype);

  var f32 = Math.fround;

  // A deep copy of parsed JSON, and JSON text, that keep -0: unzbd's files hold -0.0 where the sign is a bit of the
  // file rezbd writes (an object's `signs`), and JSON.stringify writes -0 as 0. As gamez-edit.js's.
  function clone(v) {
    if (Array.isArray(v)) return v.map(clone);
    if (v !== null && typeof v === 'object') {
      var o = {};
      Object.keys(v).forEach(function (k) { o[k] = clone(v[k]); });
      return o;
    }
    return v;
  }
  var NEG_ZERO = '\u0000-0.0';
  function negZero(k, v) { return v === 0 && 1 / v === -Infinity ? NEG_ZERO : v; }
  function toJson(v) { return JSON.stringify(v, negZero, 2).split('"\\u0000-0.0"').join('-0.0'); }

  function mm(v) {
    var s = (Math.floor(v * 1000 + 0.5) / 1000 + 0).toFixed(3).replace(/0+$/, '').replace(/\.$/, '');
    return s === '-0' || s === '' ? '0' : s;
  }
  function placeText(p) { return '(' + p.map(mm).join(', ') + ')'; }
  function modelNames(mech) { return ['mech_' + mech + '.flt.json', 'mech_' + mech + '_1.flt.json']; }
  function mechsIn(files) {
    return Object.keys(files).map(function (f) { return /^mech_(.+)\.flt\.json$/.exec(f); })
      .filter(function (m) { return m && !/_1$/.test(m[1]) && !/_hud$/.test(m[1]); })
      .map(function (m) { return m[1]; }).sort();
  }
  function range3(f) { return [f(0), f(1), f(2)]; }

  // ---- a node's matrix (mech3ax's object_matrix: rows are the axes, the last row the place) ----

  function transformOf(n) {
    var o = n.data.Object3d;
    if (o === undefined) throw new EditError(n.name + ' isn\'t an object (Object3d), so it has no place to move.');
    return o.transform;
  }

  function rowsOf(n) {
    var t = transformOf(n), m;
    if (t === 'Initial') return [[[1, 0, 0], [0, 1, 0], [0, 0, 1]], [0, 0, 0]];
    if (t.Matrix) m = t.Matrix;
    else if (t.RotateTranslateScale.original) m = t.RotateTranslateScale.original;
    else {
      var r = t.RotateTranslateScale, x = r.rotate.x, y = r.rotate.y, z = r.rotate.z;
      var sx = Math.sin(x), cx = Math.cos(x), sy = Math.sin(y), cy = Math.cos(y), sz = Math.sin(z), cz = Math.cos(z);
      var s = r.scale, k = [s.x, s.y, s.z];
      var rows = [[sy * sx * sz + cy * cz, cx * sz, cy * sx * sz - sy * cz],
        [sy * sx * cz - cy * sz, cx * cz, cy * sx * cz + sy * sz],
        [sy * cx, -sx, cy * cx]].map(function (row, i) { return row.map(function (v) { return v * k[i]; }); });
      return [rows, [r.translate.x, r.translate.y, r.translate.z]];
    }
    return [[[m.r00, m.r01, m.r02], [m.r10, m.r11, m.r12], [m.r20, m.r21, m.r22]], [m.r30, m.r31, m.r32]];
  }
  function placeOf(n) { return rowsOf(n)[1]; }

  function setPlace(n, p) {
    var o = n.data.Object3d, t = o.transform;
    p = p.map(f32);
    var xyz = { x: p[0], y: p[1], z: p[2] };
    if (t === 'Initial') {
      o.transform = { RotateTranslateScale: { rotate: { x: 0, y: 0, z: 0 }, translate: xyz, scale: { x: 1, y: 1, z: 1 },
        original: null } };
    } else if (t.Matrix) {
      t.Matrix.r30 = p[0]; t.Matrix.r31 = p[1]; t.Matrix.r32 = p[2];
    } else {
      var r = t.RotateTranslateScale;
      r.translate = xyz;
      if (r.original) { r.original.r30 = p[0]; r.original.r31 = p[1]; r.original.r32 = p[2]; }
    }
  }

  function scaled(n) {
    var t = transformOf(n);
    if (typeof t !== 'object' || !t.RotateTranslateScale) return false;
    var s = t.RotateTranslateScale.scale;
    return s.x !== 1 || s.y !== 1 || s.z !== 1;
  }

  function apply(rows, t, v) {
    return range3(function (k) { return v[0] * rows[0][k] + v[1] * rows[1][k] + v[2] * rows[2][k] + t[k]; });
  }
  function inverse(rows) {
    var a = rows[0][0], b = rows[0][1], c = rows[0][2], d = rows[1][0], e = rows[1][1], f = rows[1][2],
      g = rows[2][0], h = rows[2][1], i = rows[2][2];
    var det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
      [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
      [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]];
  }
  function back(rows, t, p) {
    var inv = inverse(rows), q = range3(function (k) { return p[k] - t[k]; });
    return range3(function (k) { return q[0] * inv[0][k] + q[1] * inv[1][k] + q[2] * inv[2][k]; });
  }
  function turnBack(rows, d) {
    var inv = inverse(rows);
    return range3(function (k) { return d[0] * inv[0][k] + d[1] * inv[1][k] + d[2] * inv[2][k]; });
  }

  // ---- the tree ----

  function named(model, name) {
    var out = [];
    model.nodes.forEach(function (n, i) { if (n.name === name) out.push(i); });
    return out;
  }
  function parentOf(model, i) { var p = model.nodes[i].parent_indices; return p.length ? p[0] : null; }
  function subtree(model, i) {
    var out = [], todo = [i];
    while (todo.length) {
      var j = todo.shift();
      out.push(j);
      todo.push.apply(todo, model.nodes[j].child_indices);
    }
    return out;
  }
  function restPlace(model, i) {
    var p = [0, 0, 0];
    while (i !== null) {
      var rt = rowsOf(model.nodes[i]);
      p = apply(rt[0], rt[1], p);
      i = parentOf(model, i);
    }
    return p;
  }
  function kindOf(n) {
    return PARTS.indexOf(n.name) >= 0 ? 'part' : n.name.indexOf('firepoint') === 0 ? 'firepoint' :
      n.model_index >= 0 ? 'model' : '';
  }
  function nodeTree(model) {
    var out = [];
    function walk(i, depth) {
      var n = model.nodes[i];
      out.push({ name: n.name, depth: depth, place: placeOf(n), at: restPlace(model, i), kind: kindOf(n) });
      n.child_indices.forEach(function (c) { walk(c, depth + 1); });
    }
    model.nodes.forEach(function (n, i) { if (!n.parent_indices.length) walk(i, 0); });
    return out;
  }

  // ---- boxes ----

  function boxList(b) { return [b.a.x, b.a.y, b.a.z, b.b.x, b.b.y, b.b.z]; }
  function boxObj(v) {
    v = v.map(f32);
    return { a: { x: v[0], y: v[1], z: v[2] }, b: { x: v[3], y: v[4], z: v[5] } };
  }
  function empty(v) { return v.every(function (x) { return x === 0; }); }
  function through(rows, t, v) {
    var lo = [], hi = [];
    for (var k = 0; k < 3; k++) {
      var a = t[k], b = t[k];
      for (var i = 0; i < 3; i++) {
        var e = rows[i][k] * v[i], f = rows[i][k] * v[i + 3];
        a += Math.min(e, f);
        b += Math.max(e, f);
      }
      lo.push(a); hi.push(b);
    }
    return lo.concat(hi);
  }
  function union(a, b) {
    return [Math.min(a[0], b[0]), Math.min(a[1], b[1]), Math.min(a[2], b[2]),
      Math.max(a[3], b[3]), Math.max(a[4], b[4]), Math.max(a[5], b[5])];
  }
  function rebox(model, i) {
    var n = model.nodes[i], kids = null;
    n.child_indices.forEach(function (c) {
      var ch = model.nodes[c], v = boxList(ch.node_bbox);
      if (empty(v)) return;
      var rt = rowsOf(ch), b = through(rt[0], rt[1], v);
      kids = kids === null ? b : union(kids, b);
    });
    n.child_bbox = boxObj(kids || [0, 0, 0, 0, 0, 0]);
    var own = n.model_index >= 0 ? boxList(n.model_bbox) : null;
    var whole = own && kids ? union(own, kids) : own || kids || [0, 0, 0, 0, 0, 0];
    n.node_bbox = boxObj(whole);
  }
  function reboxUp(model, i) { while (i !== null) { rebox(model, i); i = parentOf(model, i); } }
  function shiftBox(b, d) { var v = boxList(b); return boxObj(v.map(function (x, k) { return x - d[k % 3]; })); }

  // ---- legs ----

  function legLengths(model) {
    return LEGS.map(function (leg) {
      var ii = leg.map(function (x) { return named(model, x); });
      if (!ii.every(function (x) { return x.length === 1; })) return null;
      var tn = model.nodes[ii[0][0]], cn = model.nodes[ii[1][0]], fn = model.nodes[ii[2][0]];
      var c = placeOf(cn), rt = rowsOf(tn), rc = rowsOf(cn);
      var a = back(rc[0], rc[1], back(rt[0], rt[1], placeOf(fn)));
      return [Math.hypot(c[1], c[2]), Math.hypot(a[1], a[2])];
    });
  }

  // ---- the move ----

  function moveOne(model, i, d, pivot) {
    var n = model.nodes[i], old = placeOf(n), lines = [];
    var nw = range3(function (k) { return old[k] + d[k]; });
    if (pivot) {
      var dl = turnBack(rowsOf(n)[0], d);
      setPlace(n, nw);
      lines.push(n.name + ': its pivot moved from ' + placeText(old) + ' to ' + placeText(placeOf(n)));
      if (n.model_index >= 0) {
        var users = [];
        model.nodes.forEach(function (o, j) { if (o.model_index === n.model_index) users.push(j); });
        if (users.length > 1) {
          var copy = clone(model.models[n.model_index]);
          model.models[n.model_index].parent_count = Math.max(0, model.models[n.model_index].parent_count - 1);
          copy.parent_count = 1;
          model.models.push(copy);
          n.model_index = model.models.length - 1;
          lines.push(n.name + ': its model was shared with ' + (users.length - 1) + ' other node(s), so it has its own ' +
            'copy now (model ' + n.model_index + ')');
        }
        var m = model.models[n.model_index];
        m.vertices.forEach(function (v) { v.x = f32(v.x - dl[0]); v.y = f32(v.y - dl[1]); v.z = f32(v.z - dl[2]); });
        var bm = m.bbox_mid;
        bm.x = f32(bm.x - dl[0]); bm.y = f32(bm.y - dl[1]); bm.z = f32(bm.z - dl[2]);
        n.model_bbox = shiftBox(n.model_bbox, dl);
        lines.push(n.name + ': its model\'s ' + m.vertices.length + ' vertices moved back by ' + placeText(dl) +
          ' in its own frame');
      }
      var moved = [];
      n.child_indices.forEach(function (c) {
        var ch = model.nodes[c], p = placeOf(ch);
        setPlace(ch, range3(function (k) { return p[k] - dl[k]; }));
        moved.push(ch.name);
      });
      if (moved.length) lines.push(n.name + ': ' + moved.join(', ') + ' moved back by ' + placeText(dl) +
        ', so they stay where they were');
      if (!empty(boxList(n.child_bbox))) n.child_bbox = shiftBox(n.child_bbox, dl);
      if (!empty(boxList(n.node_bbox))) n.node_bbox = shiftBox(n.node_bbox, dl);
    } else {
      setPlace(n, nw);
      var under = subtree(model, i).length - 1;
      lines.push(n.name + ': moved from ' + placeText(old) + ' to ' + placeText(placeOf(n)) +
        (under ? ', with the ' + under + ' node(s) under it' : ''));
      reboxUp(model, parentOf(model, i));
    }
    return lines;
  }

  function checkFirepoints(model, i, file) {
    subtree(model, i).forEach(function (j) {
      var n = model.nodes[j];
      if (n.name.indexOf('firepoint') !== 0) return;
      var p = parentOf(model, j), pname = p !== null ? model.nodes[p].name : null;
      if (PARTS.indexOf(pname) < 0) {
        throw new EditError(file + ': ' + n.name + ' sits under ' + (pname || 'nothing') + ', not directly under a part (' +
          PARTS.join(', ') + '). The game reads a firepoint\'s place in its part\'s frame, so it already fires from ' +
          'the wrong place; give it a part as its parent before moving it.');
      }
    });
  }

  function problemsOf(files, dfn) {
    var texts = {};
    Object.keys(files).forEach(function (f) { texts[f] = toJson(files[f]); });
    if (dfn) texts[dfn[0]] = dfn[1];
    return MC.check(texts).problems.filter(function (p) { return p.severity === 'error'; })
      .map(function (p) { return [p.code, p.where, p.text]; });
  }
  function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

  function moveNode(models, mech, name, by, to, pivot, dfn) {
    by = by === undefined ? null : by; to = to === undefined ? null : to;
    var names = modelNames(mech), full = names[0], low = names[1];
    if (!(full in models)) {
      var have = mechsIn(models);
      throw new EditError('There\'s no ' + full + '.' + (have.length ? ' The mechs here: ' + have.join(', ') + '.' : ''));
    }
    if ((by === null) === (to === null)) throw new EditError('Give the move (by how much) or the place (where to), not both.');
    var want = by !== null ? by : to;
    if (want.length !== 3 || !want.every(function (v) { return typeof v === 'number' && isFinite(v); })) {
      throw new EditError('Give three numbers: x, y and z, in meters.');
    }
    if (want.some(function (v) { return Math.abs(v) > FAR; })) {
      throw new EditError(placeText(want) + ' is more than ' + mm(FAR) + ' m out; a mech is about 10 m tall.');
    }
    var work = {};
    [full, low].forEach(function (f) { if (f in models) work[f] = clone(models[f]); });
    var m = work[full], hits = named(m, name);
    if (!hits.length) throw new EditError(full + ' has no node named ' + name + '.');
    if (hits.length > 1) {
      throw new EditError(full + ' has ' + hits.length + ' nodes named ' + name + '; the game finds only the first, so ' +
        'moving one is a guess. Rename the others first.');
    }
    var i = hits[0], top = parentOf(m, i);
    if (top === null || parentOf(m, top) === null) {
      throw new EditError(name + ' is the model\'s top (it holds the whole mech); moving it moves the whole mech, which ' +
        'the game places itself.');
    }
    var n = m.nodes[i];
    transformOf(n);
    if (pivot && scaled(n)) throw new EditError(name + ' is scaled, so its pivot can\'t be moved without moving what it shows.');
    checkFirepoints(m, i, full);
    var here = placeOf(n);
    var d = by !== null ? by.slice() : range3(function (k) { return to[k] - here[k]; });
    var before = legLengths(m), foundBefore = problemsOf(work, dfn);
    var changes = moveOne(m, i, d, pivot).map(function (x) { return full.slice(0, -5) + ': ' + x; });
    var lows = [];
    if (low in work) {
      var lm = work[low], li = named(lm, name), lname = low.slice(0, -5);
      var carried = pivot ? m.nodes[i].child_indices : subtree(m, i).slice(1);
      var miss = carried.map(function (j) { return m.nodes[j].name; }).filter(function (x) { return !named(lm, x).length; });
      if (li.length !== 1) {
        lows.push(!li.length ? lname + ': skipped, it has no ' + name + '.' :
          lname + ': skipped, it has ' + li.length + ' nodes named ' + name + '.');
      } else {
        var lp = parentOf(lm, li[0]), fp = parentOf(m, i);
        if (lp === null || lm.nodes[lp].name !== m.nodes[fp].name) {
          lows.push(lname + ': skipped, its ' + name + ' isn\'t under ' + m.nodes[fp].name + ' as in the full model.');
        } else if (pivot && scaled(lm.nodes[li[0]])) {
          lows.push(lname + ': skipped, its ' + name + ' is scaled.');
        } else {
          var lhere = placeOf(lm.nodes[li[0]]);
          var ld = by !== null ? d : range3(function (k) { return to[k] - lhere[k]; });
          changes = changes.concat(moveOne(lm, li[0], ld, pivot).map(function (x) { return lname + ': ' + x; }));
          lows.push(lname + ': ' + name + ' moved ' + (by !== null ? 'by the same amount.' :
            'to the same place, ' + placeText(to) + '.'));
        }
      }
      if (miss.length) {
        var toes = miss.every(function (x) { return x.indexOf('toe') >= 0; });
        lows.push(lname + ': not in the low model, so not moved there: ' + miss.join(', ') +
          (toes ? ' (the low models have no toes).' : '.'));
      }
    } else {
      lows.push('There\'s no ' + low + ': only the full model was moved. Far off, the game shows the low model, whose ' +
        name + ' stays where it was.');
    }
    var after = legLengths(m), notes = [];
    LEGS.forEach(function (leg, k) {
      var b = before[k], a = after[k];
      if (a === null) return;
      var side = leg[0][0] === 'l' ? 'left' : 'right';
      if (Math.min(a[0], a[1]) < SHORT) {
        throw new EditError('The ' + side + ' leg\'s ' + (a[0] < SHORT ? 'thigh' : 'calf') + ' would be ' +
          mm(Math.min(a[0], a[1])) + ' m long. The knee is solved from the thigh\'s and calf\'s lengths and needs both ' +
          'above ' + mm(SHORT) + ' m.');
      }
      if (b && (Math.abs(a[0] - b[0]) > STRETCH * b[0] || Math.abs(a[1] - b[1]) > STRETCH * b[1])) {
        notes.push('The ' + side + ' leg\'s thigh and calf go from ' + mm(b[0]) + ' and ' + mm(b[1]) + ' m to ' +
          mm(a[0]) + ' and ' + mm(a[1]) + ' m. The stock motions put the feet where they always did, so the leg may ' +
          'straighten (a foot out of reach) or fold deeper than before.');
      }
    });
    var foundAfter = problemsOf(work, dfn);
    var fresh = foundAfter.filter(function (p) { return !foundBefore.some(function (q) { return same(p, q); }); });
    if (fresh.length) {
      throw new EditError('The check finds new problems in the moved model, so nothing was changed: ' +
        fresh.slice(0, 3).map(function (p) { return p[0] + ': ' + p[2]; }).join('; '));
    }
    if (name === 'hip') {
      notes.push('The motions set the hip\'s height and turn while the mech moves, so this changes its pose at rest. ' +
        'Its height in the model still sets how deep the mech crouches (0.7 of it) when the mech\'s definition gives ' +
        'no crouch_height.');
    }
    if (name === 'lfoot' || name === 'rfoot') {
      notes.push('The motions place the feet while the mech moves. The foot\'s place in the model still sets the calf\'s ' +
        'length (knee to ankle), and its sideways place (x) sets hip_x, the stance width.');
    }
    if (name === 'torso' && pivot) {
      notes.push('The line between front and rear torso hits is centred on the torso\'s pivot, so it moves with it.');
    }
    if (name === 'torso_polys') {
      notes.push('Only the size of torso_polys sets how wide and deep the front and rear torso hit areas are; they stay ' +
        'centred on the torso\'s pivot, so this move doesn\'t move the line between them.');
    }
    if (name.indexOf('firepoint') === 0) {
      notes.push('The game reads firepoints from the full model only, when the mech is built; the low model\'s is moved ' +
        'to match anyway.');
    }
    if (!pivot && subtree(m, i).some(function (j) { return m.nodes[j].model_index >= 0; })) {
      notes.push('Where the mech can be hit moves with what you see: shots hit the models, as the part that owns them.');
    }
    Object.keys(work).forEach(function (f) { models[f] = work[f]; });
    return { changes: changes, notes: notes, low: lows };
  }

  function reportText(r) {
    var out = ['What changed:'].concat(r.changes.map(function (x) { return '  ' + x; }));
    out = out.concat(['', 'The low-detail model:'], r.low.map(function (x) { return '  ' + x; }));
    if (r.notes.length) out = out.concat(['', 'Notes:'], r.notes.map(function (x) { return '  ' + x; }));
    out = out.concat(['', 'Every player needs the same mechlib.zbd: nothing in multiplayer compares it, and each machine ' +
      'draws and hits mechs with its own.']);
    return out.join('\n') + '\n';
  }

  var api = { moveNode: moveNode, toJson: toJson, nodeTree: nodeTree, legLengths: legLengths, reportText: reportText, mechsIn: mechsIn,
    modelNames: modelNames, placeText: placeText, mm: mm, EditError: EditError, PARTS: PARTS };
  if (node) { module.exports = api; return; }
  root.MechlibEdit = api;
  if (typeof document === 'undefined') return;

  // ---- the page ----

  var Z = root.GamezZbd;
  var WASM = (document.currentScript ? document.currentScript.src : '').replace(/[^\/]*$/, '') + 'mech3ax-gamez.wasm';

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function download(name, bytes) {
    var url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
    var a = el('a');
    a.href = url; a.download = name;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(function () { URL.revokeObjectURL(url); }, 10000);
  }

  var wasm = null;
  function zbd() {
    if (!wasm) {
      wasm = fetch(WASM).then(function (r) {
        if (!r.ok) throw new Error('mech3ax-gamez.wasm didn\'t load (' + r.status + ')');
        return r.arrayBuffer();
      }).then(function (b) { return Z.load(b); });
      wasm.catch(function () { wasm = null; });
    }
    return wasm;
  }

  function start(box) {
    var files = null, models = {}, moved = {}, done = [], mech = '', picked = '', said = '', busy = false;
    box.classList.add('wcheck');
    box.textContent = '';
    var input = el('input');
    input.type = 'file'; input.accept = '.zbd'; input.id = 'me-file'; input.className = 'wc-input';
    var drop = el('label', 'wc-drop');
    drop.htmlFor = input.id;
    drop.appendChild(el('span', 'wc-name display', 'mechlib.zbd'));
    drop.appendChild(el('span', 'wc-what', 'From the game\'s zbd folder. Keep a copy of the original.'));
    var status = el('span', 'wc-status', 'Drop it here, or click to choose');
    drop.appendChild(status);
    var card = el('div', 'wc-slot');
    card.appendChild(input);
    card.appendChild(drop);
    box.appendChild(card);
    var work = el('div', 'me-work');
    box.appendChild(work);
    box.appendChild(el('p', 'wc-private', 'Your file stays in your browser: nothing is uploaded or kept.'));

    input.addEventListener('change', function () { if (input.files.length) take(input.files[0]); input.value = ''; });
    ['dragenter', 'dragover'].forEach(function (t) { box.addEventListener(t, function (e) { e.preventDefault(); card.classList.add('wc-over'); }); });
    ['dragleave', 'drop'].forEach(function (t) { box.addEventListener(t, function () { card.classList.remove('wc-over'); }); });
    box.addEventListener('drop', function (e) {
      e.preventDefault();
      var f = Array.prototype.filter.call(e.dataTransfer.files, function (x) { return /\.zbd$/i.test(x.name); })[0];
      if (f) take(f);
    });

    function take(f) {
      busy = true; said = ''; files = null; models = {}; moved = {}; done = []; mech = ''; picked = '';
      render();
      Promise.all([f.arrayBuffer(), zbd()]).then(function (got) {
        try {
          files = got[1].mechlibUnpack(new Uint8Array(got[0]));
          if (!mechsIn(files).length) { said = f.name + ' has no mech models: is it mechlib.zbd?'; files = null; }
        } catch (e) { said = f.name + ' isn\'t a mechlib.zbd the page can read (' + (e.message || e) + ').'; }
        busy = false;
        render();
      }, function (e) { busy = false; said = 'Couldn\'t read ' + f.name + ': ' + (e.message || e); render(); });
    }

    function model(f) {
      if (!(f in models) && files[f] !== undefined) models[f] = JSON.parse(files[f]);
      return models[f];
    }

    function render() {
      card.classList.toggle('wc-has', !!files);
      status.textContent = said || (files ? 'mechlib.zbd: ' + mechsIn(files).length + ' mechs. Drop another to start again.' :
        'Drop it here, or click to choose');
      work.textContent = '';
      if (busy) { work.appendChild(el('p', 'wc-hint', 'Reading…')); return; }
      if (!files) return;
      var row = el('div', 'me-row'), lab = el('label', 'me-label', 'Mech '), sel = el('select', 'me-mech');
      sel.id = 'me-mech';
      sel.appendChild(el('option', '', 'choose…')).value = '';
      mechsIn(files).forEach(function (m) { var o = el('option', '', m); o.value = m; sel.appendChild(o); });
      sel.value = mech;
      lab.htmlFor = sel.id;
      row.appendChild(lab); row.appendChild(sel);
      work.appendChild(row);
      sel.addEventListener('change', function () { mech = sel.value; picked = ''; render(); });
      if (done.length) {
        var log = el('div', 'me-done');
        log.appendChild(el('p', 'wc-p', done.length + ' move' + (done.length === 1 ? '' : 's') + ' made (each below). ' +
          'Download gives mechlib.zbd with only these models changed.'));
        done.forEach(function (r) { log.appendChild(el('pre', 'me-report', r)); });
        var bar = el('div', 'wc-bar'), dl = el('button', 'wc-btn', 'Download mechlib.zbd'),
          txt = el('button', 'wc-btn', 'Download what-was-changed.txt'), undo = el('button', 'wc-btn', 'Undo all moves');
        [dl, txt, undo].forEach(function (b) { b.type = 'button'; bar.appendChild(b); });
        var note = el('p', 'wc-hint', '');
        log.appendChild(bar); log.appendChild(note);
        dl.addEventListener('click', function () {
          zbd().then(function (z) {
            var out = Object.assign({}, files);
            Object.keys(moved).forEach(function (f) { out[f] = toJson(models[f]); });
            download('mechlib.zbd', z.mechlibPack(out));
            note.textContent = 'Saved as mechlib.zbd. Put it in the game\'s zbd folder in place of the old one (keep the ' +
              'original, renamed, to go back). Every player in a multiplayer game needs the same file.';
          }).catch(function (e) { note.textContent = 'Couldn\'t write mechlib.zbd: ' + (e.message || e); });
        });
        txt.addEventListener('click', function () {
          download('what-was-changed.txt', new TextEncoder().encode(done.join('\n')));
        });
        undo.addEventListener('click', function () { models = {}; moved = {}; done = []; render(); });
        work.appendChild(log);
      }
      if (!mech) return;
      var full = modelNames(mech)[0], m = model(full);
      model(modelNames(mech)[1]);
      var legend = el('ul', 'wc-notes');
      ['Each node\'s place is in its parent\'s frame, in meters: +x is the mech\'s right, +y up, -z forward. "At" is where ' +
        'it sits in the whole mech, standing at rest.',
      'Click a node, then give the move (by how much) or the place (where to). The same move is made in the low-detail ' +
        'model the game shows far off.',
      '"With everything under it" moves the node, its model and its children. "Only the pivot" moves the point it turns ' +
        'about and moves its model and children back, so nothing is seen to move: an elbow or knee put where a new model ' +
        'bends.'].forEach(function (t) { legend.appendChild(el('li', '', t)); });
      work.appendChild(legend);
      var scroll = el('div', 'te-scroll'), table = el('table', 'te-table me-tree'), head = el('tr');
      ['Node', 'Kind', 'Place', 'At'].forEach(function (h) { head.appendChild(el('th', '', h)); });
      var thead = el('thead'); thead.appendChild(head); table.appendChild(thead);
      var tbody = el('tbody');
      nodeTree(m).forEach(function (t) {
        var tr = el('tr', t.name === picked ? 'me-picked' : '');
        var nameCell = el('td', 'me-name');
        nameCell.style.paddingLeft = (0.4 + t.depth * 0.9) + 'em';
        var b = el('button', 'me-pick', t.name);
        b.type = 'button';
        b.addEventListener('click', function () { picked = t.name; render(); });
        nameCell.appendChild(b);
        tr.appendChild(nameCell);
        tr.appendChild(el('td', '', t.kind));
        tr.appendChild(el('td', '', placeText(t.place)));
        tr.appendChild(el('td', '', placeText(t.at)));
        tbody.appendChild(tr);
      });
      table.appendChild(tbody);
      scroll.appendChild(table);
      work.appendChild(scroll);
      if (!picked) return;
      var form = el('div', 'me-form');
      form.appendChild(el('p', 'wc-p', 'Move ' + picked + ':'));
      var how = el('div', 'me-row');
      var modes = [['by', 'by'], ['to', 'to the place']].map(function (x) {
        var l = el('label'), r = el('input');
        r.type = 'radio'; r.name = 'me-how'; r.value = x[0]; r.checked = x[0] === 'by';
        l.appendChild(r); l.appendChild(document.createTextNode(' ' + x[1] + ' '));
        how.appendChild(l);
        return r;
      });
      var boxes = ['x', 'y', 'z'].map(function (k) {
        var l = el('label', 'me-label', k + ' '), inp = el('input', 'te-box');
        inp.type = 'text'; inp.inputMode = 'decimal'; inp.value = '0'; inp.id = 'me-' + k;
        l.htmlFor = inp.id;
        how.appendChild(l); how.appendChild(inp);
        return inp;
      });
      form.appendChild(how);
      var what = el('div', 'me-row');
      var whole = [['with', 'with everything under it'], ['pivot', 'only the pivot']].map(function (x) {
        var l = el('label'), r = el('input');
        r.type = 'radio'; r.name = 'me-what'; r.value = x[0]; r.checked = x[0] === 'with';
        l.appendChild(r); l.appendChild(document.createTextNode(' ' + x[1] + ' '));
        what.appendChild(l);
        return r;
      });
      form.appendChild(what);
      var go = el('button', 'wc-btn', 'Move'), msg = el('p', 'wc-hint', '');
      go.type = 'button'; go.id = 'me-go';
      modes[1].addEventListener('change', function () {
        var p = nodeTree(m).filter(function (t) { return t.name === picked; })[0].place;
        boxes.forEach(function (b, k) { b.value = mm(p[k]); });
      });
      modes[0].addEventListener('change', function () { boxes.forEach(function (b) { b.value = '0'; }); });
      go.addEventListener('click', function () {
        var v = boxes.map(function (b) { return /^\s*[+-]?(\d+\.?\d*|\.\d+)\s*$/.test(b.value) ? Number(b.value) : NaN; });
        try {
          var by = modes[0].checked ? v : null, to = modes[1].checked ? v : null;
          var r = moveNode(models, mech, picked, by, to, whole[1].checked, null);
          modelNames(mech).forEach(function (f) { if (f in models) moved[f] = true; });
          done.push(reportText(r));
          render();
        } catch (e) {
          if (!(e instanceof EditError)) throw e;
          msg.textContent = 'Not changed: ' + e.message;
        }
      });
      form.appendChild(go);
      form.appendChild(msg);
      work.appendChild(form);
    }

    render();
  }

  function boot() {
    var box = document.getElementById('mechlib-edit');
    if (box) start(box);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})(typeof self !== 'undefined' ? self : typeof window !== 'undefined' ? window : globalThis);
