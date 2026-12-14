/* Shootable missiles, and what's already changed: the game's zbd/reader.zbd in; first what in it differs from the
 * English game's own (stock-diff.js: each file, each weapon and each turret, by checksum),
 * then each weapon that fires a shot in a row with its FLYOUT_HEALTH; the same reader.zbd out with only weapons.zrd
 * changed. reader-zbd.js reads and writes the files. Nothing is sent anywhere or kept. test_missile_edit.py runs this
 * file under Node and in Chrome. */
(function (root) {
  'use strict';

  var node = typeof module !== 'undefined' && module.exports;
  var R = node ? require('./reader-zbd.js') : root.ReaderZbd;
  var SD = node ? require('./stock-diff.js') : root.StockDiff;
  var FILE = 'weapons.zrd', TURRETS = 'aiTurrets.zrd', KEY = 'FLYOUT_HEALTH';
  var MAX = 2147483647;

  function str(s) { return { t: R.STRING, s: s }; }
  function list(items) { return { t: R.LIST, items: items }; }
  function clone(v) { return v.t === R.LIST ? list(v.items.map(clone)) : Object.assign({}, v); }
  function isNum(v) { return v && (v.t === R.INT || v.t === R.FLOAT); }

  // The reader's find (0x5569e0): depth first, in order. { at: the list holding the key, i: the key's place } or null.
  function find(where, key) {
    for (var i = 0; i < where.items.length; i++) {
      var v = where.items[i];
      if (v.t === R.LIST) {
        var hit = find(v, key);
        if (hit) return hit;
      } else if (v.t === R.STRING && v.s === key) return { at: where, i: i };
    }
    return null;
  }
  function valueOf(hit) { return hit && hit.i + 1 < hit.at.items.length ? hit.at.items[hit.i + 1] : null; }

  // A list of name, definition pairs under a key (BALLISTICS, TURRET): [{ name, at, def }].
  function pairs(tree, key) {
    var v = tree && tree.t === R.LIST ? valueOf(find(tree, key)) : null, out = [];
    if (!v || v.t !== R.LIST) return out;
    for (var i = 0; i + 1 < v.items.length; i += 2) {
      if (v.items[i].t === R.STRING && v.items[i + 1].t === R.LIST) out.push({ name: v.items[i].s, at: i + 1, def: v.items[i + 1] });
    }
    return out;
  }
  function ballistics(tree) { return valueOf(find(tree, 'BALLISTICS')); }

  function entryIndex(archive, name) {
    for (var i = 0; i < archive.entries.length; i++) if (archive.entries[i].name.toLowerCase() === name.toLowerCase()) return i;
    return -1;
  }
  // A float as the box shows it: the shortest decimal that is the same float (0.1, not 0.10000000149011612).
  function f32Text(v) {
    for (var p = 1; p <= 9; p++) {
      var x = Number(v.toPrecision(p));
      if (Math.fround(x) === v) return R.numberText(x);
    }
    return R.numberText(v);
  }
  function tryRead(bytes) { try { return R.readZrd(bytes); } catch (e) { return null; } }

  // A weapon's FLYOUT_HEALTH as the game reads it (0x5842ad: fild, so the value is taken as a whole number; the weapon
  // patch's FLYOUT_HEALTH_DECIMALS reads a decimal as itself):
  // { state: 'none' | 'works' | 'decimal' | 'zero' | 'odd', text (as the file has it), reads (what the game gets),
  //   value (what it is with the patch's line) }.
  function health(def) {
    var hit = find(def, KEY);
    if (!hit) return { state: 'none', text: '' };
    var v = valueOf(hit), x = v && v.t === R.LIST && v.items.length ? v.items[0] : null;
    if (!isNum(x)) return { state: 'odd', text: v ? brief(v) : '' };
    if (x.t === R.FLOAT) {
      var bits = new DataView(new ArrayBuffer(4));
      bits.setFloat32(0, x.v, true);
      return { state: x.v > 0 ? 'decimal' : 'zero', text: f32Text(x.v), reads: bits.getInt32(0, true), value: x.v };
    }
    return { state: x.v >= 1 ? 'works' : 'zero', text: String(x.v), reads: x.v, value: x.v };
  }

  function brief(v) {
    if (v.t === R.STRING) return v.s;
    if (v.t === R.INT) return String(v.v);
    if (v.t === R.FLOAT) return f32Text(v.v);
    return '(' + v.items.map(brief).join(' ') + ')';
  }

  function hasKey(def, key) {  // a key of the definition itself, not inside one of its blocks
    for (var i = 0; i < def.items.length; i++) if (def.items[i].t === R.STRING && def.items[i].s === key) return true;
    return false;
  }

  // The weapons that fire a shot (not a BEAM: a beam makes no shot to shoot down): [{ name, at, missile, health,
  // cells: { health } }]. A missile is one that locks on.
  function rows(tree) {
    return pairs(tree, 'BALLISTICS').filter(function (p) { return !hasKey(p.def, 'BEAM'); }).map(function (p) {
      var h = health(p.def);
      return { name: p.name, at: p.at, missile: hasKey(p.def, 'LOCK_ON'), health: h,
               cells: { health: h.state === 'odd' ? '' : h.text } };
    });
  }

  // What's already changed in this reader.zbd: stock-diff.js's comparison of the archive, plus the shots already
  // shootable and the turrets with PITCH.
  function mods(archive) {
    var out = SD.archive(archive);
    out.shootable = []; out.turrets.pitch = [];
    var wi = entryIndex(archive, FILE), wt = wi < 0 ? null : tryRead(archive.entries[wi].data);
    pairs(wt, 'BALLISTICS').forEach(function (p) {
      var h = health(p.def);
      if (h.state !== 'none') out.shootable.push({ name: p.name, health: h });
    });
    var ti = entryIndex(archive, TURRETS), tt = ti < 0 ? null : tryRead(archive.entries[ti].data);
    pairs(tt, 'TURRET').forEach(function (p) {
      var lim = valueOf(find(p.def, 'LIMITS'));
      if (lim && lim.t === R.LIST && find(lim, 'PITCH')) out.turrets.pitch.push(p.name);
    });
    return out;
  }

  var DECIMAL = /^[+-]?(\d+\.\d*|\.\d+)$/;
  var NEEDS_LINE = 'needs the weapons patch with the FLYOUT_HEALTH_DECIMALS line in weapon-patch-settings.txt; ' +
    'without it the game reads a decimal as a whole number of over a billion, and the shot can\'t be shot down.';
  // The box's own checks: a message, or null. A decimal is allowed; notes() says what it needs.
  function boxError(text) {
    var s = (text || '').trim();
    if (!s) return null;
    if (DECIMAL.test(s)) {
      var f = Math.fround(Number(s));
      if (!(f > 0)) return 'Write more than 0. With 0 the shot is shot down the moment it\'s fired; empty the box for a shot that can\'t be shot down.';
      if (f > MAX) return 'That\'s more than the game can hold (' + MAX + ').';
      return null;
    }
    if (!/^[+-]?\d+$/.test(s)) return '"' + s + '" isn\'t a number. Write a whole number like 1, or a decimal like 0.1.';
    var n = Number(s);
    if (n < 1) return 'Write 1 or more. With 0 the shot is shot down the moment it\'s fired; empty the box for a shot that can\'t be shot down.';
    if (n > MAX) return 'That\'s more than the game can hold (' + MAX + ').';
    return null;
  }

  // What to say about a row as it stands: [{ severity, text }].
  function notes(row, cell) {
    var said = [], s = (cell || '').trim(), h = row.health;
    var err = s === h.text || h.state === 'odd' ? null : boxError(s);  // as the file has it: said below, never blocks the download
    if (err) said.push({ severity: 'error', text: err });
    if (s === h.text && h.state === 'decimal') {
      said.push({ severity: 'warning', text: 'Written as ' + h.text + ', a decimal: the original game reads it as a whole number, ' +
        h.reads.toLocaleString('en-US') + ', so these shots can\'t be shot down by gunfire (AMS still downs missiles). ' +
        'With the weapons patch\'s FLYOUT_HEALTH_DECIMALS line it\'s read as ' + h.text + '. Or write 1.' });
    } else if (!err && s !== h.text && DECIMAL.test(s)) {
      said.push({ severity: 'warning', text: 'A decimal ' + NEEDS_LINE });
    }
    if (h.state === 'odd') said.push({ severity: 'warning', text: 'Its ' + KEY + ' isn\'t a number in this file, so the table leaves it as it is: ' + h.text });
    return said;
  }

  function put(def, cell) {  // one weapon's FLYOUT_HEALTH to the box: a whole number, a decimal (a float), or none
    var s = (cell || '').trim(), hit = find(def, KEY), h = health(def);
    if (h.state === 'odd' || s === h.text) return;
    if (!s) { if (hit) hit.at.items.splice(hit.i, 2); return; }
    var dec = DECIMAL.test(s), n = dec ? Math.fround(Number(s)) : Number(s), v = { t: dec ? R.FLOAT : R.INT, v: n };
    if (hit) {
      var old = valueOf(hit);
      if (old.items[0].t === v.t && old.items[0].v === n) return;  // unchanged: not a byte moves
      old.items[0] = v;
    } else def.items.push(str(KEY), list([v]));
  }

  function apply(tree, edited) {
    var out = clone(tree), b = ballistics(out);
    if (!b || b.t !== R.LIST) return out;
    edited.forEach(function (r) {
      var def = b.items[r.at];
      if (!def || def.t !== R.LIST) return;
      if ((r.cells.health || '').trim() !== health(def).text && boxError(r.cells.health)) return;
      put(def, r.cells.health);
    });
    return out;
  }

  // reader.zbd's bytes to { archive, index, tree, rows, mods }, or an Error with a plain message.
  function open(bytes) {
    var archive = R.readArchive(bytes), index = entryIndex(archive, FILE);
    if (index < 0) {
      throw new Error('This reader.zbd has no weapons.zrd. The weapons are in the reader.zbd in the game\'s zbd folder ' +
        'itself, not in a world\'s folder (c1, c2, ...).');
    }
    var tree;
    try { tree = R.readZrd(archive.entries[index].data); } catch (e) {
      throw new Error('weapons.zrd in this reader.zbd can\'t be read: ' + e.message + '.');
    }
    var r = rows(tree);
    if (!r.length) throw new Error('weapons.zrd in this reader.zbd has no weapon that fires a shot (no BALLISTICS list, or only beams in it).');
    return { archive: archive, index: index, tree: tree, rows: r, mods: mods(archive) };
  }

  function save(opened, edited) {
    var entries = opened.archive.entries.slice(), was = entries[opened.index];
    entries[opened.index] = { name: was.name, table: was.table, data: R.writeZrd(apply(opened.tree, edited)) };
    return R.writeArchive({ entries: entries, gap: opened.archive.gap });
  }

  // The "already changed" summary as lines of text: [{ head, items: [text] }].
  function summary(m) {
    var out = SD.archiveGroups(m);
    if (m.shootable.length) {
      out.push({ head: 'Shots that can be shot down (' + KEY + ')', items: m.shootable.map(function (s) {
        var h = s.health;
        return s.name + ': ' + h.text + (h.state === 'works' ? '' : h.state === 'decimal' ? ' (a decimal: the original game reads ' +
          h.reads.toLocaleString('en-US') + ' and it can\'t be shot down; with the weapons patch\'s FLYOUT_HEALTH_DECIMALS, ' +
          h.text + ')' : h.state === 'zero' ? ' (shot down as it\'s fired)' : ' (not a number)');
      }) });
    }
    if (m.turrets.pitch.length) out.push({ head: 'Turrets with an up and down limit (PITCH; needs the weapons patch) (' + m.turrets.pitch.length + ')', items: m.turrets.pitch });
    return out;
  }

  var api = { open: open, save: save, rows: rows, apply: apply, mods: mods, summary: summary, notes: notes,
              boxError: boxError, health: health };
  if (node) { module.exports = api; return; }
  root.MissileEdit = api;
  if (typeof document === 'undefined') return;

  // ---- the page ----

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

  var HEADS = [['Weapon', 'The weapon\'s name in weapons.zrd.'],
    ['Fires', 'A missile (it locks on) or another shot (read only).'],
    ['Health in flight', 'FLYOUT_HEALTH: how much damage brings one of its shots down. Empty: it can\'t be shot down by gunfire. 1: one hit from a laser or a gun brings it down; a pulse laser needs a third of a second on it, or a decimal such as 0.1 with the weapons patch.']];

  function start(box) {
    var opened = null, edited = [], said = '', busy = false, fileName = 'reader.zbd', all = false;
    box.classList.add('wcheck');
    box.textContent = '';
    var input = el('input');
    input.type = 'file'; input.accept = '.zbd'; input.id = 'me-file'; input.className = 'wc-input';
    var drop = el('label', 'wc-drop');
    drop.htmlFor = input.id;
    drop.appendChild(el('span', 'wc-name display', 'reader.zbd'));
    drop.appendChild(el('span', 'wc-what', 'From the game\'s zbd folder (the one in zbd itself, not in a world\'s folder), modded or not. Keep a copy of the original.'));
    var status = el('span', 'wc-status', 'Drop it here, or click to choose');
    drop.appendChild(status);
    var card = el('div', 'wc-slot');
    card.appendChild(input);
    card.appendChild(drop);
    box.appendChild(card);
    var work = el('div', 'te-work');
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
      busy = true; said = ''; opened = null;
      render();
      f.arrayBuffer().then(function (buf) {
        try {
          opened = open(new Uint8Array(buf));
          fileName = f.name;
        } catch (e) { said = f.name + ': ' + (e.message || e); }
        busy = false;
        reset();
      }, function () { busy = false; said = 'Couldn\'t read ' + f.name; render(); });
    }

    function reset() {
      edited = opened ? opened.rows.map(function (r) { return { name: r.name, at: r.at, cells: Object.assign({}, r.cells) }; }) : [];
      render();
    }

    var ui = null;
    function render() {
      card.classList.toggle('wc-has', !!opened);
      status.textContent = said || (opened ? fileName + ': ' + opened.rows.length + ' weapons that fire a shot. Drop another to start again.' : 'Drop it here, or click to choose');
      work.textContent = '';
      ui = null;
      if (busy) { work.appendChild(el('p', 'wc-hint', 'Reading…')); return; }
      if (!opened) return;

      var already = SD.panel(summary(opened.mods), 'Already changed in this reader.zbd');
      work.appendChild(already);

      work.appendChild(el('h3', 'display', 'Shots that can be shot down'));
      var legend = el('ul', 'wc-notes te-legend');
      ['Health in flight is how much damage brings one of the weapon\'s shots down. With 1, one hit does: a laser, a machine gun, an autocannon shell, a missile\'s splash. A model with several missiles in it (miss_lo_4) comes down all at once.',
        'Pulse lasers are the exception: they do their damage per second while the beam stays on the shot (a Medium Pulse Laser 4 a second, about a tenth of a point a frame), so swept across a missile with 1 they barely scratch it. The other lasers do their whole damage in one touch.',
        'Empty: its shots can\'t be shot down by gunfire (the game\'s default). AMS still downs missiles either way.',
        'Write a whole number. The original game reads this number as a whole number, so a decimal such as 1.0 comes out as over a billion and never works. With the weapons patch and its FLYOUT_HEALTH_DECIMALS line, a decimal works: 0.1 lets a pulse laser bring a missile down in one frame.',
        'A shot that can be hit can also be hit by the rest of its own salvo: the missiles leave the launcher one after another, each into the one before, and the volley blows up as it leaves the mech. The weapons patch\'s FLYOUT_IGNORE_OWN line stops that: a mech\'s missiles and bullets then never hit its own.',
        'Every other mod in the file is kept: the download changes weapons.zrd only, and in it only the boxes you changed.'
      ].forEach(function (t) { legend.appendChild(el('li', '', t)); });
      work.appendChild(legend);
      var toggle = el('label', 'me-all'), cb = el('input');
      cb.type = 'checkbox'; cb.checked = all;
      cb.addEventListener('change', function () { all = cb.checked; render(); });
      toggle.appendChild(cb);
      toggle.appendChild(document.createTextNode(' Show every weapon that fires a shot, not only missiles'));
      work.appendChild(toggle);
      var scroll = el('div', 'te-scroll'), table = el('table', 'te-table'), head = el('tr');
      HEADS.forEach(function (h) { var th = el('th', '', h[0]); th.title = h[1]; head.appendChild(th); });
      var thead = el('thead'); thead.appendChild(head); table.appendChild(thead);
      var tbody = el('tbody');
      table.appendChild(tbody);
      scroll.appendChild(table);
      work.appendChild(scroll);
      var inputs = {}, trs = {}, cells = {};
      edited.forEach(function (r, k) {
        var orig = opened.rows[k];
        if (!all && !orig.missile && orig.health.state === 'none' && (r.cells.health || '').trim() === '') return;
        var tr = el('tr');
        tr.appendChild(el('td', 'te-name', r.name));
        tr.appendChild(el('td', 'te-weapon', orig.missile ? 'missile' : 'shot'));
        var td = el('td'), inp = el('input', 'te-box');
        inp.type = 'text'; inp.inputMode = 'numeric'; inp.value = r.cells.health; inp.id = 'me-' + r.at;
        inp.setAttribute('aria-label', r.name + ' health in flight');
        inp.disabled = orig.health.state === 'odd';
        inp.addEventListener('input', function () { r.cells.health = inp.value; refresh(); });
        td.appendChild(inp);
        tr.appendChild(td);
        tbody.appendChild(tr);
        var noteRow = el('tr', 'te-notes'), td2 = el('td');
        td2.colSpan = HEADS.length;
        noteRow.appendChild(td2);
        tbody.appendChild(noteRow);
        inputs[r.at] = inp; trs[r.at] = tr; cells[r.at] = td2;
      });
      var sum = el('p', 'wc-p te-summary', '');
      work.appendChild(sum);
      var bar = el('div', 'wc-bar'), note = el('p', 'wc-hint', '');
      var dl = el('button', 'wc-btn', 'Download reader.zbd'), undo = el('button', 'wc-btn', 'Undo all changes'),
        again = el('button', 'wc-btn', 'Start over');
      [dl, undo, again].forEach(function (b) { b.type = 'button'; bar.appendChild(b); });
      work.appendChild(bar);
      work.appendChild(note);
      dl.addEventListener('click', function () {
        try {
          download('reader.zbd', save(opened, edited));
          note.textContent = 'Saved as reader.zbd. Put it in the game\'s zbd folder in place of the old one (keep the ' +
            'original, renamed, to go back). Every other file in it is exactly as it was. If you also edit weapons.json ' +
            'with unzbd and rezbd, unzbd this new reader.zbd first, or add the same lines to your weapons.json.';
        } catch (e) { note.textContent = 'Couldn\'t write reader.zbd: ' + (e.message || e); }
      });
      undo.addEventListener('click', reset);
      again.addEventListener('click', function () { opened = null; said = ''; edited = []; render(); });
      ui = { inputs: inputs, trs: trs, cells: cells, sum: sum, dl: dl, note: note };
      refresh();
    }

    function refresh() {
      if (!ui) return;
      var errors = 0, count = 0;
      edited.forEach(function (row, k) {
        var orig = opened.rows[k], c = (row.cells.health || '').trim(), mine = notes(orig, row.cells.health);
        var bad = mine.some(function (m) { return m.severity === 'error'; }), ch = c !== orig.cells.health;
        if (bad) errors++;
        if (ch) count++;
        if (!ui.inputs[row.at]) return;
        ui.inputs[row.at].classList.toggle('te-bad', bad);
        ui.inputs[row.at].classList.toggle('te-changed', ch);
        ui.trs[row.at].classList.toggle('te-edited', ch);
        var td = ui.cells[row.at];
        td.textContent = '';
        td.parentNode.hidden = !mine.length;
        mine.forEach(function (m) { td.appendChild(el('div', 'te-msg te-' + m.severity, m.text)); });
      });
      ui.dl.disabled = errors > 0;
      ui.note.textContent = '';
      ui.sum.textContent = errors ? errors + ' problem' + (errors === 1 ? '' : 's') + ' (the boxes marked in red) to fix before you can download.' :
        count ? count + ' weapon' + (count === 1 ? '' : 's') + ' changed. Download gives reader.zbd with only weapons.zrd changed.' :
          'No changes yet: the download would be the very same file.';
      ui.sum.classList.toggle('te-blocked', errors > 0);
    }

    render();
  }

  function boot() {
    var box = document.getElementById('missile-edit');
    if (box) start(box);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})(typeof self !== 'undefined' ? self : typeof window !== 'undefined' ? window : globalThis);
