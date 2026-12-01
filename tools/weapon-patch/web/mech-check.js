/* MechWarrior 3 mech definition check: the rules of check_mech.py, in the browser, on a dfn_<mech>.zrd.json
 * (mech3ax's unzbd output). Everything runs here: nothing is sent anywhere or kept.
 * test_mech_check.py runs this file under Node beside check_mech.py and wants the same output from both; each rule's
 * report line carries a `rule:` tag the two share. */
(function (root) {
  'use strict';

  var W = (typeof module !== 'undefined' && module.exports) ? require('./weapon-check.js') : root.WeaponCheck;
  var gameFind = W.gameFind, describe = W.describe, isDecimal = W.isDecimal, plural = W.plural;

  // The field table, shared with check_mech.py (which reads it from between the markers). Its contexts follow the
  // modding reference's dfn registry (src/upgrades/reference/reference_dfn.cpp) and its read kinds the ported
  // readers' (mech_reader.cpp, player_view.cpp, mech_data.cpp); test_mech_check.py holds it to both.
  // Kinds: f a number (get_float), i a whole number (get_int: a decimal is ignored), b a switch, c a number in a
  // list (a decimal or whole number, anything else ignored), w a whole number read raw (a decimal is misread), and the
  // name kinds: part, eqp, wep, fp, node, anim, word.
  // A block's keys: v the values' kinds (min of them needed, the rest optional), is the only value the game takes,
  // block a nested block, records a block of NAME ( ... ) records, entries a list of entries, beside a key the game
  // reads only inside that block, unread a key the game never reads ("stock" ones are the game's own files': nothing
  // said), text_read a number written as text that this rebuild reads (FIX (bug)). _lead: the values a block
  // starts with, before its keys.
  var FIELDS = /*FIELDS*/{
    "parts": ["hip", "torso", "larm", "rarm", "lhand", "rhand", "lthigh", "rthigh", "lleg", "rleg", "lcalf", "rcalf",
              "lfoot", "rfoot", "head", "ltorso", "rtorso"],
    "equipment": ["ams", "armor", "armorff", "fcs", "bap", "case", "c3", "c3slave", "ecm", "sink", "dsink", "jjets",
                  "masc", "tag", "tc"],
    "weapons": ["AC2", "AC5", "AC10", "AC20", "ERLaser_Small", "ERLaser_Medium", "ERLaser_Large", "ERPPC", "Flamer",
                "GaussRifle", "Laser_Small", "Laser_Medium", "Laser_Large", "LB2XAC", "LB5XAC", "LB10XAC", "LB20XAC",
                "LRM5", "LRM10", "LRM15", "LRM20", "MGUN", "NARC", "PulseLaser_Small", "PulseLaser_Medium",
                "PulseLaser_Large", "SRM2", "SRM4", "SRM6", "StreakSRM2", "StreakSRM4", "StreakSRM6", "TAG",
                "UltraAC2", "UltraAC5", "UltraAC10", "UltraAC20"],
    "mechs": {"annihilator": "sphere", "avatar": "sphere", "blackhawk": "clan", "bushwacker": "sphere",
              "cauldron": "clan", "champion": "sphere", "daishi": "clan", "elemental": "clan", "firefly": "sphere",
              "madcat": "clan", "orion": "sphere", "owens": "sphere", "puma": "clan", "shadowcat": "clan",
              "strider": "sphere", "sunder": "sphere", "supernova": "clan", "thor": "clan", "vulture": "clan"},
    "names": {"views": ["tether", "attach", "zippercam", "godseye", "mcbtether", "area"],
              "canned": ["eject", "jumpjets", "narc"],
              "gaits": ["stand", "step", "walk", "trot", "run", "limp"]},
    "contexts": {
      "top": {
        "version": {"v": ["i"], "is": 2},
        "chicken": {"v": ["b"]},
        "max_turn_rate": {"v": ["f"]},
        "accel_rate": {"v": ["f"]},
        "decel_rate": {"v": ["f"]},
        "turn_accel_factor": {"v": ["f"]},
        "crouch_height": {"v": ["f"]},
        "engine_minmax": {"v": ["c", "c"]},
        "torso_limits": {"v": ["c", "c", "c"]},
        "torso_shake": {"block": "torso_shake"},
        "lod_range": {"v": ["c", "c"]},
        "lean_angle": {"v": ["f"]},
        "lean_factor": {"v": ["f"]},
        "lean_speed": {"v": ["f"]},
        "recoil_bend": {"v": ["f"]},
        "recoil_slide": {"v": ["f"], "text_read": true},
        "recoil_twist": {"v": ["f"]},
        "aim_slerp_freq": {"v": ["f"]},
        "aim_min_pitch": {"v": ["f"]},
        "aim_max_pitch": {"v": ["f"]},
        "aim_min_yaw": {"v": ["f"]},
        "aim_max_yaw": {"v": ["f"]},
        "aim_arm_pitch_factor": {"v": ["f"]},
        "aim_ignore_arms": {"v": ["b"]},
        "skins": {"records": "skin"},
        "firepoints": {"records": "firepoint"},
        "parts": {"unread": "looked up and ignored: every mech gets the same parts"},
        "configurations": {"records": "config"},
        "camera": {"records": "view"},
        "hud": {"unread": "stock: only whether it is there (the HUD model goes in the cockpit)"},
        "animations": {"block": "animations"},
        "omnimech": {"unread": "stock"},
        "clan": {"unread": "stock: the mech's tech is the game's own table"},
        "internal_mass": {"unread": "stock"},
        "max_mass": {"unread": "stock: the tonnage is the game's own table"},
        "weight_class": {"unread": "stock"},
        "maxPitch": {"unread": "stock"}
      },
      "torso_shake": {
        "pitch_amp": {"v": ["f"]},
        "yaw_amp": {"v": ["f"]},
        "roll_amp": {"v": ["f"]},
        "freq": {"v": ["f"]},
        "damp_freq": {"v": ["f"]}
      },
      "firepoint": {
        "part": {"v": ["part"]},
        "radius": {"v": ["f"]},
        "share": {"v": ["f"]}
      },
      "config": {
        "equipment": {"entries": "equipment"},
        "internal": {"v": ["word"]},
        "engine": {"block": "engine"},
        "armor": {"block": "armor"},
        "weapons": {"entries": "weapon"}
      },
      "engine": {
        "rating": {"v": ["i"]},
        "xl": {"v": ["b"]},
        "max_turn_rate": {"v": ["f"]},
        "max_speed": {"unread": "stock: the speed comes from the rating"}
      },
      "armor": {
        "ferro-fibrous": {"v": ["b"]},
        "mass": {"v": ["f"]},
        "head": {"v": ["i"]},
        "arms": {"v": ["i"]},
        "legs": {"v": ["i"]},
        "torso": {"v": ["c", "c"]},
        "torsolr": {"v": ["c", "c"]}
      },
      "weapon": {
        "_lead": ["wep", "fp"],
        "group": {"v": ["i"]},
        "ammo": {"block": "ammo"},
        "extra": {"beside": "ammo"}
      },
      "ammo": {
        "_lead": ["w"],
        "part": {"v": ["part"]},
        "extra": {"v": ["i", "i", "i"], "min": 0}
      },
      "view": {
        "dist": {"v": ["f"]},
        "dist_vary_factor": {"v": ["f"]},
        "dist_vary": {"v": ["f"]},
        "dist_factor": {"v": ["f"]},
        "dist_catch_up": {"v": ["f"]},
        "desired_pos": {"v": ["c", "c", "c"]},
        "delta_rot": {"v": ["c", "c", "c"]},
        "look_limits": {"block": "look_limits"}
      },
      "look_limits": {
        "left": {"v": ["f"]},
        "right": {"v": ["f"]},
        "up": {"v": ["f"]},
        "down": {"v": ["f"]}
      },
      "animations": {
        "canned": {"records": "canned"},
        "motion": {"records": "gait"}
      },
      "canned": {
        "_lead": ["anim"],
        "ofs": {"v": ["c", "c", "c"]},
        "node": {"v": ["node"]}
      },
      "gait": {
        "anim": {"v": ["anim"]},
        "trans": {"v": ["c", "c"]}
      }
    }
  }/*END*/;

  var TABLES = FIELDS.contexts;
  var CLAN = 1, SPHERE = 2;  // mech_names.h
  var MAX_WEAPONS = 16;  // read_weapons
  var TEXT_NUMBER = /^\s*[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?/;  // what strtof takes
  var RECORD_NAMES = { view: 'views', canned: 'canned', gait: 'gaits' };  // records the game looks up by name
  var NAME_WHAT = { part: 'a part name', node: 'a node name', anim: 'an animation name', word: 'a word',
    wep: 'a weapon name', fp: 'a firepoint name', eqp: 'an equipment name' };

  function own(obj, key) { return Object.prototype.hasOwnProperty.call(obj, key); }

  function problem(out, code, file, line, where, text, severity) {
    out.push({ code: code, severity: severity || 'error', file: file, line: line, where: where, text: text });
  }

  function pairsOf(block, start) {  // each string followed by a list, as the game's find sees a field
    var v = block.value, i = start || 0, out = [];
    while (i < v.length - 1) {
      if (v[i].kind === 'str' && v[i + 1].kind === 'list') { out.push([v[i], v[i + 1]]); i += 2; } else i += 1;
    }
    return out;
  }

  function ftol(x) {  // the CRT's float to int: toward zero, and 0x80000000 for what doesn't fit
    return isFinite(x) && x > -2147483648 && x < 2147483648 ? Math.trunc(x) : -2147483648;
  }

  function intValue(node) {
    return node && node.kind === 'num' && !isDecimal(node) ? parseInt(node.value, 10) : null;
  }

  function isList(found) { return !!found && found[1] !== null && found[1] !== undefined && found[1].kind === 'list'; }

  function formProblem(kind, node) {
    if (kind === 'w') {
      if (node.kind !== 'num') return describe(node) + ' is where a whole number goes, so the game reads nonsense here.';
      if (isDecimal(node) && parseFloat(node.value) !== 0)
        return node.value + ' is a decimal where the game reads a whole number, so it reads a huge wrong number.';
    } else if (kind === 'i') {
      if (isDecimal(node)) return node.value + ' is a decimal where the game takes a whole number, so it ignores it.';
      if (node.kind !== 'num') return describe(node) + ' is where a whole number goes, so the game ignores it.';
    } else if (kind === 'f' || kind === 'c') {
      if (node.kind !== 'num') return describe(node) + ' is where a number goes, so the game ignores it.';
    } else if (kind === 'b') {
      if (node.kind === 'str' && ['true', 'on', 'false', 'off'].indexOf(node.value.toLowerCase()) >= 0) return null;
      if (isDecimal(node)) return node.value + ' is a decimal where a switch goes (0 or 1), so the game ignores it.';
      if (node.kind !== 'num')
        return describe(node) + ' is where a switch goes (0 or 1, true or false), so the game ignores it.';
    } else if (node.kind !== 'str') {
      return describe(node) + ' is where ' + NAME_WHAT[kind] + ' goes, so the game ignores it.';
    }
    return null;
  }

  function Mech(file, name, out, weapons) {
    this.file = file; this.name = name; this.out = out; this.weapons = weapons;
    var tech = own(FIELDS.mechs, name) ? FIELDS.mechs[name] : null;
    this.tech = tech === 'clan' ? CLAN : tech === 'sphere' ? SPHERE : null;
    this.firepoints = Object.create(null);
  }

  Mech.prototype.say = function (code, line, where, text, severity) {
    problem(this.out, code, this.file, line, where, text, severity);
  };

  Mech.prototype.values = function (where, key, spec, values) {
    var items = values.value, kinds = spec.v, need = own(spec, 'min') ? spec.min : kinds.length;
    var lead = where + ': ' + key;
    if (items.length < need) {
      this.say('F2', values.line, where,  // rule:F2
        lead + ' needs ' + need + ' ' + plural(need, 'value', 'values') + ' and has ' + items.length + ', so the game ' +
        (kinds[0] === 'w' ? 'reads past the end of the list: nonsense.' : 'ignores it.'));
      return null;
    }
    for (var i = 0; i < Math.min(kinds.length, items.length); i++) {
      var kind = kinds[i], node = items[i];
      var text = formProblem(kind, node);
      var number = node.kind === 'str' ? TEXT_NUMBER.exec(node.value) : null;
      if (text && spec.text_read && number) {
        this.say('M14', node.line, where,  // rule:M14
          lead + ': "' + node.value + '" is text where a number goes, so the original game ignores it; this ' +
          'rebuild reads the ' + number[0].trim() + ' at its start. Write it as a number.', 'note');
      } else if (text) {
        this.say('F1', node.line, where, lead + ': ' + text);  // rule:F1
      } else if (kind === 'part' && FIELDS.parts.indexOf(node.value) < 0) {
        this.say('M7', node.line, where,  // rule:M7
          lead + ': "' + node.value + '" isn\'t a part the game knows (' + FIELDS.parts.join(', ') + '), so ' +
          'it counts as on no part. Names must match exactly, capitals too.', 'warning');
      } else if (kind === 'word' && node.value.toLowerCase() !== 'endosteel') {
        this.say('M9', node.line, where,  // rule:M9
          lead + ': only "endosteel" (any capitals) means an endo steel structure, so the game ' +
          'reads "' + node.value + '" as a standard one.', 'warning');
      }
    }
    return items;
  };

  Mech.prototype.block = function (ctx, where, block, lead) {
    var self = this, table = TABLES[ctx];
    lead = lead || [];
    for (var i = 0; i < Math.min(lead.length, block.value.length); i++) {
      var text = formProblem(lead[i], block.value[i]);
      if (text) this.say('F1', block.value[i].line, where, where + ': ' + text);  // rule:F1
    }
    var pairs = pairsOf(block, lead.length), seen = Object.create(null);
    pairs.forEach(function (p) {
      var key = p[0], values = p[1], name = key.value;
      var spec = own(table, name) ? table[name] : null;
      if (spec === null) {
        self.say('F3', key.line, where,  // rule:F3
          where + ': the game never reads a field called ' + name + ' here, so it does nothing. Check the ' +
          'spelling (capitals count) and that it sits in the right block.', 'note');
        return;
      }
      if (own(seen, name) && !own(spec, 'unread')) {
        self.say('F7', key.line, where,  // rule:F7
          where + ' has ' + name + ' twice (lines ' + seen[name] + ' and ' + key.line + '). The game reads the first.',
          'warning');
        return;
      }
      seen[name] = key.line;
      if (own(spec, 'unread')) {
        if (spec.unread.indexOf('stock') !== 0) {
          self.say('F3', key.line, where,  // rule:F3
            where + ': the game never reads ' + name + ' (' + spec.unread + ').', 'note');
        }
        return;
      }
      var found = gameFind(block, name);
      if (found[0] !== key) {
        self.say('F4', key.line, where,  // rule:F4
          where + ': the game doesn\'t read this ' + name + '. It looks through the file in order and ' +
          'finds the "' + name + '" at line ' + found[0].line + ' first, inside an earlier block. Move this ' +
          name + ' above that block.');
        return;
      }
      if (own(spec, 'beside')) return;
      if (own(spec, 'block')) {
        if (spec.block === 'ammo') return;
        self.block(spec.block, where + ': ' + name, values);
      } else if (own(spec, 'records')) {
        self.records(spec.records, where + ': ' + name, values);
      } else if (own(spec, 'entries')) {
        return;
      } else if (name === 'version') {
        return;
      } else {
        self.values(where, name, spec, values);
      }
    });
    var here = Object.create(null);
    pairs.forEach(function (p) { here[p[0].value] = true; });
    Object.keys(table).forEach(function (name) {
      var spec = table[name];
      if (own(here, name) || name[0] === '_' || own(spec, 'unread') || own(spec, 'beside')) return;
      var found = gameFind(block, name);
      if (!found) return;
      var outer = null;
      for (var k = 0; k < pairs.length; k++) {
        var hit = gameFind(pairs[k][1], name);
        if (hit && hit[0] === found[0]) { outer = pairs[k][0]; break; }
      }
      if (outer === null) {
        self.say('F6', found[0].line, where,  // rule:F6
          where + ': "' + name + '" (line ' + found[0].line + ') sits loose, not as a field, and the game reads ' +
          'the item after it as ' + name + '.', 'warning');
      } else {
        self.say('F5', found[0].line, where,  // rule:F5
          where + ' has no ' + name + ' of its own, so the game takes the ' + name + ' inside ' + outer.value + ' (line ' +
          found[0].line + ') as its own. Give it its own ' + name + ', above ' + outer.value + '.', 'warning');
      }
    });
  };

  Mech.prototype.records = function (ctx, where, block) {
    var items = block.value, bad = items.length % 2 !== 0;
    for (var i = 0; i < items.length - 1; i += 2) if (items[i].kind !== 'str' || items[i + 1].kind !== 'list') bad = true;
    if (bad) {
      this.say('F8', block.line, where,  // rule:F8
        where + ' is read as pairs: a name, then its ( ) block. This one isn\'t, so the game reads ' +
        'nonsense from it.');
      if (ctx === 'firepoint') {  // the names it does read, so the weapons aren't reported too
        for (var f = 0; f < items.length; f += 2) if (items[f].kind === 'str') this.firepoints[items[f].value] = true;
      }
      return;
    }
    if (!own(TABLES, ctx)) return;  // skins: not checked yet
    var known = own(RECORD_NAMES, ctx) ? FIELDS.names[RECORD_NAMES[ctx]] : null;
    for (var j = 0; j < items.length; j += 2) {
      var key = items[j], body = items[j + 1];
      if (known !== null) {
        if (known.indexOf(key.value) < 0) {
          this.say('F3', key.line, where,  // rule:F3
            where + ': the game never looks up a block called ' + key.value + ' here, so it does ' +
            'nothing. The names it reads are ' + known.join(', ') + '.', 'note');
          continue;
        }
        var found = gameFind(block, key.value);
        if (found[0] !== key) {
          this.say('F4', key.line, where,  // rule:F4
            where + ': the game doesn\'t read this ' + key.value + '. It finds the "' + key.value + '" at line ' +
            found[0].line + ' first.');
          continue;
        }
      }
      if (ctx === 'firepoint') this.firepoints[key.value] = true;
      if (ctx === 'config') this.loadout(this.name + ': ' + key.value, body);
      else this.block(ctx, where + ' ' + key.value, body, TABLES[ctx]._lead || []);
    }
  };

  Mech.prototype.loadout = function (where, body) {
    this.block('config', where, body);
    var found = gameFind(body, 'equipment');
    if (isList(found) && body.value.indexOf(found[0]) >= 0) this.equipment(where, found[1]);
    found = gameFind(body, 'armor');
    if (!isList(found)) {
      this.say('M3', body.line, where,  // rule:M3
        where + ' has no armor block, so the game gives it no armor at all.', 'warning');
    } else if (body.value.indexOf(found[0]) >= 0) {
      this.armor(where, found[1]);
    }
    found = gameFind(body, 'weapons');
    if (isList(found) && body.value.indexOf(found[0]) >= 0) this.weaponList(where, found[1]);
  };

  Mech.prototype.equipment = function (where, eq) {
    var self = this, techLine = null;
    eq.value.forEach(function (e) {
      var name, part, tech;
      if (e.kind === 'str') {
        name = e; part = null; tech = null;
      } else if (e.kind === 'list' && e.value.length >= 2 && e.value[0].kind === 'str' && e.value[1].kind === 'str') {
        name = e.value[0]; part = e.value[1];
        tech = e.value.length > 2 ? e.value[2] : null;
      } else {
        self.say('M10', e.line, where,  // rule:M10
          where + ': each equipment entry is a name, or a list of a name and a part such as ' +
          '["sink", "torso"]. The game reads this one as a name anyway, which can crash it.');
        return;
      }
      if (FIELDS.equipment.indexOf(name.value) < 0) {
        self.say('M8', name.line, where,  // rule:M8
          where + ': "' + name.value + '" isn\'t equipment the game knows (' + FIELDS.equipment.join(', ') + '), ' +
          'so it leaves it out. Names must match exactly, capitals too.', 'warning');
      }
      if (part !== null && FIELDS.parts.indexOf(part.value) < 0) {
        self.say('M7', part.line, where,  // rule:M7
          where + ': "' + part.value + '" isn\'t a part the game knows (' + FIELDS.parts.join(', ') + '), so ' +
          'the ' + name.value + ' is on no part. Names must match exactly, capitals too.', 'warning');
      }
      if (tech !== null) {
        if (tech.kind !== 'str' || (tech.value !== 'clan' && tech.value !== 'sphere')) {
          self.say('M13', tech.line, where,  // rule:M13
            where + ': the tech of an equipment entry is "clan" or "sphere"; the game reads ' +
            describe(tech) + ' as either.', 'note');
        }
        techLine = tech.line;
      } else if (techLine !== null) {
        self.say('M13', e.line, where,  // rule:M13
          where + ': this entry has no tech of its own, so the game gives it the tech written at ' +
          'line ' + techLine + ', not the mech\'s.', 'note');
      }
    });
  };

  Mech.prototype.armor = function (where, a) {
    function get(key) {
      var found = gameFind(a, key);
      return isList(found) ? found[1].value : [];
    }
    function num(key, whole) {
      var v = get(key);
      if (!v.length || v[0].kind !== 'num' || (whole && isDecimal(v[0]))) return 0;
      return isDecimal(v[0]) ? parseFloat(v[0].value) : parseInt(v[0].value, 10);
    }
    function pair(key) {  // get_ivec2: a decimal goes through ftol
      var v = get(key);
      if (v.length < 2) return [0, 0];
      return v.slice(0, 2).map(function (x) { return x.kind === 'num' ? ftol(parseFloat(x.value)) : 0; });
    }
    var ffV = get('ferro-fibrous');
    var ff = ffV.length > 0 && ((ffV[0].kind === 'num' && !isDecimal(ffV[0]) && parseInt(ffV[0].value, 10) !== 0) ||
      (ffV[0].kind === 'str' && ['true', 'on'].indexOf(ffV[0].value.toLowerCase()) >= 0));
    var mass = num('mass', false);
    var legs = num('legs', true), arms = num('arms', true), head = num('head', true);
    var torso = pair('torso'), lr = pair('torsolr');
    var assigned = 2 * legs + 2 * arms + head + torso[0] + torso[1] + 2 * lr[0] + 2 * lr[1];
    var halves = Math.max(ftol(Math.floor(2.0 * mass + 0.5)), 0);  // add_equipment's count, half tons
    var tons = halves * 0.5, k = 16.000099182128906;
    function points(tech) { return Math.floor((ff ? k * (tech === CLAN ? 1.2000000476837158 : 1.12) : k) * tons); }
    var techs = this.tech !== null ? [this.tech] : [CLAN, SPHERE];
    var computed = techs.map(points);
    if (mass > 0 && computed.indexOf(assigned) >= 0) return;
    var kind = ff ? 'ferro-fibrous' : 'standard';
    var makes = computed.filter(function (c, i) { return computed.indexOf(c) === i; })
      .sort(function (x, y) { return x - y; }).join(' or ');
    var shown = String(Math.floor(halves / 2)) + (halves % 2 ? '.5' : '');
    this.say('M3', a.line, where,  // rule:M3
      where + ': the armor adds up to ' + assigned + ' points, and ' + shown + ' ' + (halves === 2 ? 'ton' : 'tons') +
      ' of ' + kind + ' armor makes ' + makes + '. The game only logs an armor allocation error and uses the points ' +
      'as written.', 'note');
  };

  Mech.prototype.weaponList = function (where, w) {
    var self = this, entries = w.value;
    if (entries.length > MAX_WEAPONS) {
      this.say('M4', w.line, where,  // rule:M4
        where + ' has ' + entries.length + ' weapons and the game takes the first ' + MAX_WEAPONS + '.', 'warning');
    }
    entries.slice(0, MAX_WEAPONS).forEach(function (e) {
      if (e.kind !== 'list' || e.value.length < 2 || e.value[0].kind !== 'str' || e.value[1].kind !== 'str') {
        self.say('M10', e.line, where,  // rule:M10
          where + ': each weapon is a list that starts with its name and its firepoint, such as ' +
          '["AC20", "firepoint03", "group", [1]]. The game reads this one anyway, which can crash it.');
        return;
      }
      var name = e.value[0], fp = e.value[1];
      if (!own(self.weapons, name.value.toLowerCase())) {
        self.say('M5', name.line, where,  // rule:M5
          where + ': "' + name.value + '" isn\'t a weapon the game knows, so it leaves it out. Weapon names ' +
          'are the game\'s and your weapon-rows.txt\'s (capitals don\'t count).');
        return;
      }
      if (!own(self.firepoints, fp.value)) {
        self.say('M6', fp.line, where,  // rule:M6
          where + ': ' + name.value + '\'s firepoint ' + fp.value + ' isn\'t in the firepoints block, so the game ' +
          'makes one with no part.', 'warning');
      }
      self.block('weapon', where + ': ' + name.value, e, TABLES.weapon._lead);
      var group = gameFind(e, 'group');
      var g = isList(group) && group[1].value.length ? intValue(group[1].value[0]) : null;
      if (g !== null && !(g >= 1 && g <= 5)) {
        self.say('M12', group[1].line, where,  // rule:M12
          where + ': ' + name.value + ' is in group ' + g + ', and the groups are 1 to 5, so the game puts it in ' +
          (g < 1 ? 1 : 5) + '.', 'warning');
      }
      var ammo = gameFind(e, 'ammo');
      if (!isList(ammo)) return;
      if (!ammo[1].value.length) {
        self.say('F2', ammo[1].line, where,  // rule:F2
          where + ': ' + name.value + '\'s ammo needs its number of rounds first, and is empty, so the game ' +
          'reads past the end of the list: nonsense.');
        return;
      }
      self.block('ammo', where + ': ' + name.value + ' ammo', ammo[1], TABLES.ammo._lead);
      var inside = gameFind(ammo[1], 'extra'), beside = gameFind(e, 'extra');
      if (!inside && beside) {
        self.say('M11', beside[0].line, where,  // rule:M11
          where + ': ' + name.value + '\'s extra is beside its ammo, not inside it, so the original game ' +
          'loads none of it; this rebuild does. Move it inside ammo ( ).', 'note');
      }
    });
  };

  Mech.prototype.check = function (rootNode) {
    if (rootNode.kind !== 'list' || !rootNode.value.length || rootNode.value[0].kind !== 'list') {
      this.say('M0', rootNode.line, this.name,  // rule:M0
        'A mech definition is one list holding the mech\'s fields. This file isn\'t, so the game reads ' +
        'nothing from it.');
      return;
    }
    var top = rootNode.value[0];
    var version = gameFind(rootNode, 'version');
    var hasValue = isList(version) && version[1].value.length > 0;
    var v = hasValue ? intValue(version[1].value[0]) : null;
    var want = TABLES.top.version.is;
    if (v !== want) {
      this.say('M1', version ? version[0].line : top.line, this.name,  // rule:M1
        'version must be ' + want + ', and ' +
        (v === null && hasValue ? 'this file\'s is ' + describe(version[1].value[0]) :
          v !== null ? 'this file\'s is ' + v : 'this file has none') +
        ': the game refuses the mech (the original crashes when it frees it, on quitting at the latest).');
      return;
    }
    this.block('top', this.name, top);
    if (!isList(gameFind(rootNode, 'configurations'))) {
      this.say('M2', top.line, this.name,  // rule:M2
        'The file has no configurations block, so the mech has no loadouts (the original crashes ' +
        'when it frees the mech, on quitting at the latest).');
    }
  };

  function mechName(file) {  // dfn_<mech>.zrd.json's mech, lower case; else the name without its last extension
    var m = /^(?:.*[\/\\])?dfn_([A-Za-z0-9_]+?)(?:\.zrd)?\.json$/i.exec(file);
    if (m) return m[1].toLowerCase();
    var base = file.split(/[\/\\]/).pop(), dot = base.lastIndexOf('.');
    return dot > 0 ? base.slice(0, dot) : base;
  }

  function check(files, rowsText) {  // files: {file name: text}
    var out = [], weapons = Object.create(null);
    FIELDS.weapons.forEach(function (w) { weapons[w.toLowerCase()] = true; });
    if (rowsText !== null && rowsText !== undefined) {
      W.checkRows(rowsText, out).forEach(function (row) { weapons[row.name.toLowerCase()] = true; });
    }
    var summary = { mechs: 0, loadouts: 0, weapons: 0 };
    Object.keys(files).sort().forEach(function (file) {
      var mech = new Mech(file, mechName(file), out, weapons), rootNode;
      try {
        rootNode = W.parseJson(files[file]);
      } catch (e) {
        if (!(e instanceof W.JsonError)) throw e;
        problem(out, 'M0', file, e.line, mech.name,  // rule:M0
          'This isn\'t valid JSON at line ' + e.line + ', column ' + e.column + ': ' + e.what + '.');
        return;
      }
      mech.check(rootNode);
      summary.mechs += 1;
      var configs = gameFind(rootNode, 'configurations');
      if (isList(configs)) {
        var bodies = configs[1].value.filter(function (x, i) { return i % 2 === 1; });
        summary.loadouts += bodies.length;
        bodies.forEach(function (b) {
          var w = b.kind === 'list' ? gameFind(b, 'weapons') : null;
          if (isList(w)) summary.weapons += w[1].value.length;
        });
      }
    });
    return { problems: out, summary: summary };
  }

  var api = { check: check, FIELDS: FIELDS };
  if (typeof module !== 'undefined' && module.exports) { module.exports = api; return; }
  root.MechCheck = api;
})(typeof self !== 'undefined' ? self : this);
