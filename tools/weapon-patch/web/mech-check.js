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
    },
    "_stock_notes": "what the game's own files raise (code, file, where): marked so a modder knows they aren't theirs",
    "stock_notes": [
      "M3 dfn_elemental.zrd.json elemental: MSG_CONFIG_PRIMARY",
      "M14 dfn_strider.zrd.json strider",
      "M11 dfn_sunder.zrd.json sunder: MSG_CONFIG_ALTERNATE_B",
      "A7 sounds.zrd.json set mech: mech_heat_critical",
      "A7 sounds.zrd.json set mech: snd_gyro_overload",
      "A7 sounds.zrd.json set mech: snd_gyro_ok",
      "A7 sounds.zrd.json set common: wep_ams_fire",
      "A10 sounds.zrd.json dom_low_ammo",
      "A10 sounds.zrd.json alan_low_ammo",
      "A10 sounds.zrd.json epona_low_ammo",
      "A10 sounds.zrd.json dom_out_of_ammo",
      "A10 sounds.zrd.json alan_out_of_ammo",
      "A10 sounds.zrd.json epona_out_of_ammo",
      "A11 sounds.zrd.json wep_ppc_impact: wep_ppc_impact01",
      "A11 sounds.zrd.json wep_ppc_impact: wep_ppc_impact02",
      "A11 sounds.zrd.json wep_ppc_impact: wep_ppc_impact03",
      "A11 sounds.zrd.json wep_ppc_impact: wep_ppc_impact04",
      "A11 sounds.zrd.json wep_ppc_impact: wep_ppc_impact05",
      "A11 sounds.zrd.json train26: snd_t1212"
    ]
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
    if (kind === 'd') {
      if (node.kind !== 'num') return describe(node) + ' is where a number goes, so the game reads nonsense here.';
      if (!isDecimal(node) && parseInt(node.value, 10) !== 0) {
        return node.value + ' is a whole number where the game reads a decimal, so it reads it as ' +
          (parseInt(node.value, 10) > 0 ? 'almost 0' : 'not a number at all') + '. Write ' + node.value + '.0.';
      }
    } else if (kind === 'w') {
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
    this.fpLines = new Map();  // each firepoint name's first line, for the model check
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
        for (var f = 0; f < items.length; f += 2) {
          if (items[f].kind === 'str') {
            this.firepoints[items[f].value] = true;
            if (!this.fpLines.has(items[f].value)) this.fpLines.set(items[f].value, items[f].line);
          }
        }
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
      if (ctx === 'firepoint') {
        this.firepoints[key.value] = true;
        if (!this.fpLines.has(key.value)) this.fpLines.set(key.value, key.line);
      }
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

  // ---- sounds.zrd ----

  var SOUND_FLAGS = ['3D', 'LOOPED', 'FREQUENCY', 'HARDWARE', 'PURGEABLE', 'VOICE'];  // read_syntax2's has()
  var SOUND_FORMATS = ['HIGH', 'MEDIUM', 'MED', 'LOW'];  // MED: the original's spelling (read_format)
  var GROUP_VALUES = ['DELAY_REPEAT', 'DELAY_TERMINATION', 'DYNAMIC_WEIGHTS', 'REPEAT'];  // read_group
  var ENTRY_VALUES = ['DELAY_PLAY', 'PLAY_COUNT', 'WEIGHT'];  // read_entry

  function Sounds(file, out) {  // read_syntax2 (0x570af0), read_groups (0x573420) and the sounds' EXTRA reader
    this.file = file; this.name = 'sounds'; this.out = out;
    this.names = Object.create(null);
    this.summary = { sets: 0, sounds: 0, groups: 0 };
  }
  Sounds.prototype.say = Mech.prototype.say;
  Sounds.prototype.values = Mech.prototype.values;

  Sounds.prototype.check = function (rootNode) {
    var self = this;
    if (rootNode.kind !== 'list' || !rootNode.value.length || rootNode.value[0].kind !== 'list') {
      this.say('A0', rootNode.line, null,  // rule:A0
        'sounds.zrd is one list holding its fields. This file isn\'t, so the game reads nothing from it.');
      return;
    }
    var top = rootNode.value[0];
    var syntax = gameFind(rootNode, 'SYNTAX');
    var v = isList(syntax) && syntax[1].value.length ? intValue(syntax[1].value[0]) : null;
    if (v !== 2) {
      this.say('A1', syntax ? syntax[0].line : top.line, null,  // rule:A1
        (syntax ? 'SYNTAX isn\'t 2' : 'There is no SYNTAX') + ', so the game reads the file the ' +
        'older way (sounds.md): no keywords, sub-sets or groups\' load callback, and every sound as name, ' +
        'file, volume and TRUE words. Write SYNTAX (2).', 'warning');
      return;
    }
    ['HIGH_DEFAULT', 'MEDIUM_DEFAULT', 'LOW_DEFAULT'].forEach(function (key) {
      var found = gameFind(rootNode, key);
      if (isList(found)) self.values(key, 'rate, bits and channels', { v: ['w', 'w', 'w'] }, found[1]);
    });
    var found = gameFind(rootNode, 'SPEED_OF_SOUND');
    if (isList(found)) this.values('SPEED_OF_SOUND', 'its value', { v: ['f'] }, found[1]);
    var playback = gameFind(rootNode, 'PLAYBACK_FORMAT');
    if (isList(playback)) {
      ['HIGH', 'MEDIUM', 'LOW'].forEach(function (key) {
        var f = gameFind(playback[1], key);
        if (isList(f)) self.values('PLAYBACK_FORMAT ' + key, 'rate, bits and channels', { v: ['w', 'w', 'w'] }, f[1]);
      });
    }
    var sets = gameFind(rootNode, 'SETS');
    if (!isList(sets)) {
      this.say('A2', top.line, null,  // rule:A2
        'There is no SETS block, so the game has no sounds at all.', 'warning');
    } else {
      this.sets(sets[1]);
    }
    var groups = gameFind(rootNode, 'SOUND_GROUPS');
    if (isList(groups)) this.groups(groups[1]);
  };

  Sounds.prototype.sets = function (block) {
    var items = block.value, bad = items.length % 2 !== 0;
    for (var i = 0; i < items.length - 1; i += 2) if (items[i].kind !== 'str' || items[i + 1].kind !== 'list') bad = true;
    if (bad) {
      this.say('A2', block.line, null,  // rule:A2
        'SETS is read as pairs: a set\'s name, then its ( ) list of sounds. This one isn\'t, so the game ' +
        'reads nonsense from it.');
      return;
    }
    var defined = Object.create(null);
    for (var s = 0; s < items.length; s += 2) {
      var name = items[s], body = items[s + 1], where = 'set ' + name.value;
      this.summary.sets += 1;
      var sub = gameFind(body, 'SUB_SET');
      if (sub && body.value.indexOf(sub[0]) >= 0) {
        if (!isList(sub) || sub[1].value.some(function (x) { return x.kind !== 'str'; })) {
          this.say('A5', sub[0].line, where,  // rule:A5
            where + ': SUB_SET takes a list of set names, such as SUB_SET ( dom alan ). The game ' +
            'reads nonsense from this one.');
        } else {
          for (var k = 0; k < sub[1].value.length; k++) {
            var x = sub[1].value[k];
            if (!own(defined, x.value)) {
              this.say('A5', x.line, where,  // rule:A5
                where + ': its SUB_SET names ' + x.value + ', which isn\'t a set above this one, so ' +
                'the game loads nothing for it. The game only finds sets written earlier.', 'warning');
            }
          }
        }
      }
      var seen = Object.create(null), j = 0;
      while (j < body.value.length) {
        var e = body.value[j];
        if (e.kind !== 'list') {
          if (!(sub && e === sub[0])) {
            this.say('A4', e.line, where,  // rule:A4
              where + ': ' + describe(e) + ' sits among the sounds, and the game skips it and the item ' +
              'after it. A set holds sounds, each a ( name file ... ) list, and one SUB_SET.', 'warning');
          }
          j += 2;
          continue;
        }
        j += 1;
        var nameNode = this.sound(where, e);
        if (nameNode === null) continue;
        if (own(seen, nameNode.value)) {
          this.say('A8', nameNode.line, where,  // rule:A8
            where + ' has a sound called ' + nameNode.value + ' twice (lines ' + seen[nameNode.value] + ' and ' +
            nameNode.line + '). The game plays the first.', 'warning');
        } else {
          seen[nameNode.value] = nameNode.line;
        }
      }
      defined[name.value] = true;
    }
  };

  var LIST_EXAMPLE = { QUEUE: '( ) or QUEUE ( 2.0 )', RANGE: '( 50.0 400.0 )', MINDELAY: '( 30.0 )', SUBTITLE: '( MSG_NAME )' };
  var LIST_NEED = { QUEUE: 0, RANGE: 2, MINDELAY: 1, SUBTITLE: 1 };
  var LIST_KINDS = { QUEUE: ['d'], RANGE: ['d', 'd'], MINDELAY: ['d'] };

  Sounds.prototype.sound = function (where, e) {  // one ( name file ... ) entry; its name node, or null
    var items = e.value;
    if (items.length < 2 || items[0].kind !== 'str' || items[1].kind !== 'str') {
      this.say('A3', e.line, where,  // rule:A3
        where + ': each sound is a list that starts with its name and its file, such as ' +
        '["menu_select", "sfx_button6.wav"]. The game reads this one anyway, which can crash it.');
      return null;
    }
    this.summary.sounds += 1;
    this.names[items[0].value] = true;
    var here = where + ': ' + items[0].value, k = 2;
    while (k < items.length) {
      var x = items[k], v = k + 1 < items.length ? items[k + 1] : null;
      if (x.kind !== 'str') {
        this.say('A7', x.line, here,  // rule:A7
          here + ': ' + describe(x) + ' isn\'t after a keyword that takes it, so the game never reads it.', 'note');
        k += 1;
      } else if (SOUND_FLAGS.indexOf(x.value) >= 0) {
        if (v !== null && v.kind === 'list' && v.value.length) {
          this.say('A7', v.line, here,  // rule:A7
            here + ': ' + x.value + ' is a word by itself, so the game never reads the list after it.' +
            (x.value === '3D' ? ' RANGE ( near far ) sets how far a 3D sound is heard.' : ''), 'note');
          k += 2;
        } else {
          k += 1;
        }
      } else if (x.value === 'VOLUME' || x.value === 'A3DDIST') {
        if (v === null || (v.kind === 'list' && !v.value.length) || (v.kind === 'list' && v.value[0].kind !== 'num') ||
            v.kind === 'str') {
          this.say('F1', x.line, here,  // rule:F1
            here + ': ' + x.value + ' needs a number after it, so the game ignores it.');
        } else {
          var n = parseFloat((v.kind === 'list' ? v.value[0] : v).value);
          if (x.value === 'VOLUME' && !(n >= 0 && n <= 1)) {
            this.say('A6', x.line, here,  // rule:A6
              here + ': VOLUME goes from 0 to 1, so the game plays it at ' + (n < 0 ? 0 : 1) + '.', 'note');
          }
        }
        k += 2;
      } else if (own(LIST_NEED, x.value)) {
        if (v === null || v.kind !== 'list') {
          this.say('A6', x.line, here,  // rule:A6
            here + ': ' + x.value + ' takes a list after it, such as ' + x.value + ' ' + LIST_EXAMPLE[x.value] +
            ', so the game reads nonsense here.');
        } else if (x.value === 'SUBTITLE') {
          this.subtitle(here, v);
        } else {
          this.values(here, x.value, { v: LIST_KINDS[x.value], min: LIST_NEED[x.value] }, v);
        }
        k += 2;
      } else if (SOUND_FORMATS.indexOf(x.value) >= 0) {
        if (v !== null && v.kind === 'list') {
          this.values(here, x.value, { v: ['w', 'w', 'w'] }, v);
        } else if (v === null || v.kind !== 'str') {
          this.say('F1', x.line, here,  // rule:F1
            here + ': ' + x.value + ' takes a file name or a list of rate, bits and channels, so the game ' +
            'ignores this one.');
        }
        k += 2;
      } else {
        this.say('A7', x.line, here,  // rule:A7
          here + ': the game doesn\'t know the word ' + x.value + ', so it does nothing. The words a sound ' +
          'takes are ' + SOUND_FLAGS.join(', ') + ', QUEUE, VOLUME, A3DDIST, RANGE, HIGH, MEDIUM, LOW, ' +
          'MINDELAY and SUBTITLE.', 'note');
        k += v !== null && v.kind === 'list' ? 2 : 1;
      }
    }
    return items[0];
  };

  Sounds.prototype.subtitle = function (here, v) {
    if (!v.value.length || v.value[0].kind !== 'str') {
      this.say('F1', v.line, here,  // rule:F1
        here + ': SUBTITLE takes a message name, such as SUBTITLE ( MSG_NAME ), so the game reads ' +
        'nonsense here.');
    }
  };

  Sounds.prototype.groups = function (block) {
    var self = this, named = Object.create(null), skip = GROUP_VALUES.concat(['EXTRA', 'PLAY_COUNT', 'PLAY_SOLO']);
    this.missing = new Map();
    // an entry may name a group too: find() (0x56f6f0) tries the sets, then every group, when it first plays
    this.groupNames = Object.create(null);
    block.value.forEach(function (g) {
      if (g.kind === 'list') g.value.forEach(function (x) {
        if (x.kind === 'str' && skip.indexOf(x.value) < 0) self.groupNames[x.value] = true;
      });
    });
    block.value.forEach(function (g) {
      if (g.kind !== 'list') {
        self.say('A9', g.line, null,  // rule:A9
          'SOUND_GROUPS: ' + describe(g) + ' isn\'t a group (a list), so the game skips it.', 'warning');
        return;
      }
      self.summary.groups += 1;
      var name = null, items = g.value, i = 0;
      while (i < items.length) {
        var x = items[i];
        if (x.kind === 'list') {
          self.entry(name, x);
        } else if (x.kind === 'str' && GROUP_VALUES.indexOf(x.value) >= 0) {
          var v = i + 1 < items.length ? items[i + 1] : null;
          if (v === null || v.kind !== 'num') {
            self.say('A9', x.line, name,  // rule:A9
              'group ' + name + ': ' + x.value + ' needs a number after it, so the game logs an error and ' +
              'keeps its default.');
          }
          i += 1;
        } else if (x.kind === 'str' && x.value === 'EXTRA') {
          i += 1;
        } else if (x.kind === 'str' && x.value === 'PLAY_COUNT') {
          self.say('A10', x.line, name,  // rule:A10
            'group ' + name + ': PLAY_COUNT belongs inside each entry. The original game takes it as the ' +
            'group\'s name, so nothing finds this group; this rebuild gives every entry the count.', 'note');
          i += 1;
        } else if (x.kind === 'str' && x.value !== 'PLAY_SOLO') {
          if (name !== null) {
            self.say('A10', x.line, x.value,  // rule:A10
              'group ' + name + ': "' + x.value + '" isn\'t a group keyword, so the game takes it as the ' +
              'group\'s name instead: the group is called ' + x.value + '.', 'warning');
          }
          name = x.value;
        }
        i += 1;
      }
      if (name === null) {
        self.say('A10', g.line, null,  // rule:A10
          'SOUND_GROUPS: this group has no name, so nothing can play it.', 'warning');
      } else if (own(named, name)) {
        self.say('A12', g.line, name,  // rule:A12
          'group ' + name + ' is in SOUND_GROUPS twice (lines ' + named[name] + ' and ' + g.line + '). The game finds ' +
          'this later one.', 'warning');
      } else {
        named[name] = g.line;
      }
    });
    this.missing.forEach(function (m, sound) {
      self.say('A11', m[0], m[1] === null ? sound : m[1] + ': ' + sound,  // rule:A11
        'group ' + m[1] + ': ' + sound + ' is neither a sound in SETS nor a group, so this entry plays nothing' +
        (m[2] > 1 ? ' (and in ' + (m[2] - 1) + ' more ' + plural(m[2] - 1, 'place', 'places') + ').' : '.'), 'note');
    });
  };

  Sounds.prototype.entry = function (group, e) {
    var items = e.value, i = 0;
    while (i < items.length) {
      var x = items[i];
      if (x.kind === 'list') {
        this.entry(group, x);
      } else if (x.kind === 'str' && ENTRY_VALUES.indexOf(x.value) >= 0) {
        var v = i + 1 < items.length ? items[i + 1] : null;
        if (v === null || v.kind !== 'num') {
          this.say('A9', x.line, group,  // rule:A9
            'group ' + group + ': ' + x.value + ' needs a number after it, so the game logs an error and keeps ' +
            'its default.');
        }
        i += 1;
      } else if (x.kind === 'str' && x.value !== 'PLAY_SOLO' && x.value !== 'NULL' && !own(this.names, x.value) &&
          !own(this.groupNames, x.value)) {
        var m = this.missing.get(x.value) || [x.line, group, 0];
        this.missing.set(x.value, [m[0], m[1], m[2] + 1]);
      }
      i += 1;
    }
  };

  // ---- mechlib models ----

  // part_name (0x484cc0) by id - 1, and the order mech_parts (0x415e40) makes them in: each marks its node's whole
  // subtree as its own, so a later (inner) part takes over from an earlier one.
  var PART_NAMES = ['torso', 'larm', 'rarm', 'lthigh', 'rthigh', 'head', 'ltorso', 'rtorso', 'lhand', 'rhand', 'lcalf',
    'rcalf', 'lfoot', 'rfoot', 'hip'];
  var BUILD_ORDER = ['hip', 'torso', 'head', 'larm', 'lhand', 'rarm', 'rhand', 'lthigh', 'lcalf', 'lfoot', 'rthigh',
    'rcalf', 'rfoot'];
  var OPTIONAL_PARTS = ['lhand', 'rhand'];  // four stock mechs have no hands

  function Tree(data) {  // a mechlib model as unzbd writes it ({"nodes": [...]}); ok false when it isn't one
    this.ok = false;
    if (data === null || typeof data !== 'object' || Array.isArray(data) || !Array.isArray(data.nodes) ||
        !data.nodes.length) return;
    var nodes = data.nodes;
    for (var i = 0; i < nodes.length; i++) {
      var n = nodes[i];
      if (n === null || typeof n !== 'object' || Array.isArray(n) || typeof n.name !== 'string' ||
          !Array.isArray(n.child_indices)) return;
      for (var k = 0; k < n.child_indices.length; k++) {
        var c = n.child_indices[k];
        if (typeof c !== 'number' || !Number.isInteger(c) || c < 0 || c >= nodes.length) return;
      }
    }
    this.nodes = nodes;
    this.ok = true;
  }
  Tree.prototype.child = function (i, k) {
    var c = this.nodes[i].child_indices;
    return c.length > (k || 0) ? c[k || 0] : null;
  };
  Tree.prototype.name = function (i) { return this.nodes[i].name; };
  Tree.prototype.object3d = function (i) {
    var d = this.nodes[i].data;
    return d !== null && typeof d === 'object' && !Array.isArray(d) && Object.prototype.hasOwnProperty.call(d, 'Object3d');
  };
  Tree.prototype.walk = function (start) {  // start and everything under it, depth first, each node once
    var seen = new Set(), order = [], stack = [start];
    while (stack.length) {
      var i = stack.pop();
      if (seen.has(i)) continue;
      seen.add(i);
      order.push(i);
      var c = this.nodes[i].child_indices;
      for (var k = c.length - 1; k >= 0; k--) stack.push(c[k]);
    }
    return order;
  };
  Tree.prototype.find = function (start, name) {
    if (start === null) return null;
    var w = this.walk(start);
    for (var k = 0; k < w.length; k++) if (this.nodes[w[k]].name === name) return w[k];
    return null;
  };
  Tree.prototype.owners = function (start) {  // each node's part, as the parts' set-up marks them (0x460050)
    var out = new Map(), self = this;
    BUILD_ORDER.forEach(function (part) {
      var i = self.find(start, part);
      if (i !== null && self.object3d(i)) self.walk(i).forEach(function (j) { out.set(j, part); });
    });
    return out;
  };

  // mech_<name>.flt (and _1, the low-detail one) as the mech's build reads it (0x415b00, 0x415e40, the feet 0x462590,
  // the firepoints 0x46cb80), against the mech's definition when it's given.
  function Model(file, name, out) { this.file = file; this.name = name; this.out = out; }
  Model.prototype.say = Mech.prototype.say;

  Model.prototype.check = function (main, mainFile, low, lowFile, mech) {
    var self = this, top = main ? main.child(0) : null, name = this.name;
    if (main && top === null) {
      this.file = mainFile;
      this.say('L0', null, name,  // rule:L0
        name + ': the model has nothing under its top node, so the game can\'t build the mech ' +
        '("Failed to copy Mech Database Tree").');
      return;
    }
    var lowTop = low && low.child(0) !== null ? low.child(low.child(0)) : null;
    if (main) {
      this.file = mainFile;
      BUILD_ORDER.forEach(function (part) {
        var i = main.find(top, part);
        if (i === null || !main.object3d(i)) {
          var what = i === null ? 'no node called' : 'a node that isn\'t an object3d for';
          if (part === 'lfoot' || part === 'rfoot') {
            self.say('L1', null, name,  // rule:L1
              name + ': the model has ' + what + ' ' + part + ', and the original game crashes building ' +
              'a mech without its feet.');
          } else if (OPTIONAL_PARTS.indexOf(part) < 0) {
            self.say('L2', null, name,  // rule:L2
              name + ': the model has ' + what + ' ' + part + ', so that part has nothing to move or ' +
              'show. Every stock mech has one.', 'warning');
          }
        } else if (low && lowTop !== null && low.find(lowTop, part) === null) {
          self.file = lowFile;
          self.say('L5', null, name,  // rule:L5
            name + ': the low-detail model has no ' + part + ', so at a distance that part doesn\'t ' +
            'move with the mech, and stays on when it\'s shot off.', 'warning');
          self.file = mainFile;
        }
      });
      this.feet(main, top);
      if (main.find(top, 'butt') === null) {
        this.say('L7', null, name,  // rule:L7
          name + ': the model has no node called butt, so the jump jets show no flame.', 'note');
      }
      if (mech) {
        var owners = main.owners(top);
        this.file = mech.file;
        Array.from(mech.fpLines.keys()).sort(function (a, b) { return mech.fpLines.get(a) - mech.fpLines.get(b); })
          .forEach(function (fp) {
            var i = main.find(top, fp);
            if (i === null) {
              self.say('L3', mech.fpLines.get(fp), fp,  // rule:L3
                fp + ' isn\'t in ' + mainFile + '\'s tree. The original game crashes when it builds this ' +
                'mech; this rebuild leaves the firepoint on no part.');
            } else if (!owners.has(i)) {
              self.say('L4', mech.fpLines.get(fp), fp,  // rule:L4
                fp + ' is in ' + mainFile + ', but not under any of the mech\'s parts (hip, torso, arms, ' +
                'legs, head). The original game crashes when it builds this mech; this rebuild leaves ' +
                'the firepoint on no part.');
            }
          });
      }
    }
    if (low && lowTop !== null) {
      this.file = lowFile;
      this.feet(low, lowTop);
    }
  };

  function two(n) { return (n < 10 ? '0' : '') + n; }

  Model.prototype.feet = function (tree, top) {
    var self = this;
    ['lfoot', 'rfoot'].forEach(function (part) {
      var i = tree.find(top, part);
      if (i === null) return;
      var c = tree.name(i).slice(0, 1), count = 0, missing = [];
      tree.nodes[i].child_indices.forEach(function (k) { if (tree.name(k).indexOf(c + 'toe') === 0) count += 1; });
      for (var n = 1; n <= count; n++) if (tree.find(i, c + 'toe' + two(n)) === null) missing.push(c + 'toe' + two(n));
      if (missing.length) {
        self.say('L6', null, self.name,  // rule:L6
          self.name + ': ' + part + ' has ' + count + ' ' + plural(count, 'child', 'children') + ' named ' + c +
          'toe..., and the game looks them up as ' + c + 'toe01 to ' + c + 'toe' + two(count) + ', so it finds no ' +
          missing.join(', ') + '. Number the toes from 01.', 'warning');
      }
    });
  };

  function modelName(file) {  // mech_<mech>.flt.json: [mech, '' or '_1' or '_hud']; any other .flt: ['', 'other']
    var m = /^(?:.*[\/\\])?mech_([A-Za-z0-9]+?)(_1|_hud)?\.flt(?:\.json)?$/i.exec(file);
    if (m) return [m[1].toLowerCase(), (m[2] || '').toLowerCase()];
    return /\.flt(?:\.json)?$/i.test(file) ? ['', 'other'] : null;
  }

  function isSounds(file) {  // sounds.zrd.json (or any .json named sounds...): the sounds check, not a mech's
    return file.split(/[\/\\]/).pop().toLowerCase().indexOf('sounds') === 0;
  }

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
    var summary = { mechs: 0, loadouts: 0, weapons: 0, models: 0, sets: 0, sounds: 0, groups: 0 };
    var mechs = new Map(), models = new Map();
    Object.keys(files).sort().forEach(function (file) {
      var named = modelName(file);
      if (named) {
        if (named[1] !== '_hud' && named[1] !== 'other') {  // the cockpit's model, the mech lab's: not the build
          if (!models.has(named[0])) models.set(named[0], new Map());
          models.get(named[0]).set(named[1], file);
        }
        return;
      }
      if (isSounds(file)) {
        var sounds = new Sounds(file, out), soundsRoot;
        try {
          soundsRoot = W.parseJson(files[file]);
        } catch (e) {
          if (!(e instanceof W.JsonError)) throw e;
          problem(out, 'A0', file, e.line, null,  // rule:A0
            'This isn\'t valid JSON at line ' + e.line + ', column ' + e.column + ': ' + e.what + '.');
          return;
        }
        sounds.check(soundsRoot);
        Object.keys(sounds.summary).forEach(function (k) { summary[k] += sounds.summary[k]; });
        return;
      }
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
      mechs.set(mech.name, mech);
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
    Array.from(models.keys()).sort().forEach(function (name) {
      var trees = new Map(), kinds = models.get(name);
      Array.from(kinds.keys()).sort().forEach(function (kind) {
        var file = kinds.get(kind), tree = null;
        try {
          tree = new Tree(JSON.parse(files[file]));
        } catch (e) {
          if (!(e instanceof SyntaxError)) throw e;
        }
        if (tree === null || !tree.ok) {
          problem(out, 'L0', file, null, name,  // rule:L0
            name + ': this isn\'t a mechlib model as unzbd writes it (valid JSON with a "nodes" list), so ' +
            'it isn\'t checked.');
          return;
        }
        trees.set(kind, [tree, file]);
      });
      if (!trees.size) return;
      summary.models += 1;
      var main = trees.get('') || [null, null], low = trees.get('_1') || [null, null];
      new Model(main[1] || low[1], name, out).check(main[0], main[1], low[0], low[1], mechs.get(name) || null);
    });
    markStock(out);
    return { problems: out, summary: summary };
  }

  function markStock(out) {  // the game's own files raise these too: say so, so a modder knows they aren't theirs
    out.forEach(function (p) {
      var base = p.file === null ? '' : p.file.split(/[\/\\]/).pop();
      if (FIELDS.stock_notes.indexOf(p.code + ' ' + base + ' ' + p.where) >= 0) p.stock = true;
    });
  }

  var api = { check: check, FIELDS: FIELDS, wanted: wanted };
  if (typeof module !== 'undefined' && module.exports) { module.exports = api; return; }
  root.MechCheck = api;
  if (typeof document === 'undefined') return;

  // ---- the page ----

  function wanted(path) {  // the files this check reads, by name: from a zip or folder the rest are skipped
    var base = path.split(/[\/\\]/).pop();
    if (/\.txt$/i.test(base)) return 'rows';
    if (/^dfn_.+\.json$/i.test(base) || /^sounds.*\.json$/i.test(base)) return 'reader';
    var named = modelName(base);
    return named && named[1] !== '_hud' && named[1] !== 'other' ? 'model' : null;
  }

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function start(box) {
    var entries = [], said = [], skipped = 0, busy = 0;
    box.classList.add('wcheck');
    box.textContent = '';
    var input = el('input');
    input.type = 'file';
    input.multiple = true;
    input.accept = '.zip,.json,.txt';
    input.id = 'mc-files';
    input.className = 'wc-input';
    var folder = el('input');
    folder.type = 'file';
    folder.multiple = true;
    folder.setAttribute('webkitdirectory', '');
    folder.id = 'mc-folder';
    folder.className = 'wc-input';
    var drop = el('label', 'wc-drop');
    drop.htmlFor = input.id;
    drop.appendChild(el('span', 'wc-name display', 'A mech\'s files'));
    drop.appendChild(el('span', 'wc-what', 'dfn_<mech>.zrd.json and sounds.zrd.json from reader.zbd, mech_<mech>.flt.json ' +
      'and mech_<mech>_1.flt.json from mechlib.zbd, weapon-rows.txt if you added weapons; or the zips unzbd wrote'));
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

    clear.addEventListener('click', function () {
      input.value = ''; folder.value = ''; entries = []; said = []; skipped = 0; render();
    });
    input.addEventListener('change', function () { take(Array.prototype.map.call(input.files, function (f) { return [f.name, f]; })); });
    folder.addEventListener('change', function () {
      take(Array.prototype.map.call(folder.files, function (f) { return [f.webkitRelativePath || f.name, f]; }));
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
          take([].concat.apply([], lists));
        }, function () { busy--; said.push('Couldn\'t read that folder'); render(); });
      } else {
        take(Array.prototype.map.call(e.dataTransfer.files, function (f) { return [f.name, f]; }));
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

    function keep(list) {  // [path, text] pairs this check reads; the count of the rest
      return list.filter(function (p) {
        if (wanted(p[0])) return true;
        skipped++;
        return false;
      });
    }

    function take(list) {
      list = list.filter(function (p) {
        if (/\.zip$/i.test(p[0]) || wanted(p[0])) return true;
        skipped++;
        return false;
      });
      if (!list.length) { render(); return; }
      busy++;
      render();
      Promise.all(list.map(function (p) {
        return p[1].arrayBuffer().then(function (buf) {
          var bytes = new Uint8Array(buf);
          if (/\.zip$/i.test(p[0])) {
            if (!root.GamezCheck) { said.push(p[1].name + ': zips need gamez-check.js on the page'); return []; }
            return root.GamezCheck.readZip(bytes, p[0] + '/').then(function (r) {
              if (r.why) said.push(p[1].name + ': ' + r.why);
              return keep(r.entries);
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
      var files = Object.create(null), rows = null, kinds = { reader: 0, model: 0, rows: 0 };
      entries.forEach(function (p) {
        var kind = wanted(p[0]);
        kinds[kind]++;
        if (kind === 'rows') rows = (rows === null ? '' : rows + '\n') + p[1];
        else files[p[0]] = p[1];
      });
      chips.textContent = '';
      [['reader', 'reader files'], ['model', 'models'], ['rows', 'weapon rows']].forEach(function (k) {
        chips.appendChild(el('span', kinds[k[0]] ? 'gc-chip gc-on' : 'gc-chip', k[1] + ' (' + kinds[k[0]] + ')'));
      });
      card.classList.toggle('wc-has', entries.length > 0);
      results.textContent = '';
      if (busy) { results.appendChild(el('p', 'wc-hint', 'Reading…')); return; }
      var tell = said.slice();
      if (skipped) tell.push(skipped + ' ' + plural(skipped, 'file', 'files') + ' this check doesn\'t read, skipped');
      status.textContent = tell.length ? tell.join('; ') : entries.length ? 'Add more, or Clear to start again' :
        'Drop them here, or click to choose';
      if (!Object.keys(files).length) {
        results.appendChild(el('p', 'wc-hint', 'Give it a mech\'s files and the problems show here.'));
        return;
      }
      var mine = ++run, t0 = Date.now();
      results.appendChild(el('p', 'wc-hint', 'Checking…'));
      setTimeout(function () {
        if (mine !== run) return;
        var r;
        try {
          r = check(files, rows);
        } catch (e) {
          results.textContent = '';
          results.appendChild(el('p', 'wc-hint', 'The check stopped: ' + e.message));
          return;
        }
        show(r, files, Date.now() - t0);
      }, 30);
    }

    function item(p) {
      var li = el('li', 'wc-p wc-' + p.severity);
      var head = el('div', 'wc-head');
      head.appendChild(el('span', 'wc-badge', p.severity === 'error' ? 'problem' : p.severity));
      if (p.line !== null) head.appendChild(el('span', 'wc-where', p.file + ' line ' + p.line));
      if (p.where) head.appendChild(el('span', 'wc-weapon', p.where));
      if (p.stock) head.appendChild(el('span', 'wc-stock', 'also in the stock game'));
      li.appendChild(head);
      li.appendChild(el('p', 'wc-text', p.text));
      return li;
    }

    function count(ps, sev) { return ps.filter(function (p) { return p.severity === sev; }).length; }

    function show(r, files, ms) {
      results.textContent = '';
      var ps = r.problems, errors = count(ps, 'error'), warnings = count(ps, 'warning');
      var sum = el('div', 'wc-summary ' + (errors ? 'wc-bad' : 'wc-good'));
      var head = [];
      if (errors) head.push(errors + ' ' + plural(errors, 'problem', 'problems'));
      if (warnings) head.push(warnings + ' ' + plural(warnings, 'warning', 'warnings'));
      sum.appendChild(el('strong', 'display', head.length ? head.join(', ') : 'No problems found'));
      var parts = [];
      ['mechs', 'loadouts', 'weapons', 'models', 'sets', 'sounds', 'groups'].forEach(function (k) {
        if (r.summary[k]) parts.push(r.summary[k] + ' ' + plural(r.summary[k], k.slice(0, -1), k));
      });
      sum.appendChild(el('span', '', parts.join(', ') + ' · checked in ' + (ms / 1000).toFixed(1) + ' s'));
      results.appendChild(sum);
      var order = [];
      ps.forEach(function (p) { if (order.indexOf(p.file) < 0) order.push(p.file); });
      var rank = { error: 0, warning: 1, note: 2 };
      order.forEach(function (f) {
        var sec = el('section', 'wc-group');
        sec.appendChild(el('h3', 'display', f === null ? 'weapon-rows.txt' : f));
        var ul = el('ul', 'wc-list');
        ps.filter(function (p) { return p.file === f; })
          .sort(function (a, b) { return rank[a.severity] - rank[b.severity]; })
          .forEach(function (p) { ul.appendChild(item(p)); });
        sec.appendChild(ul);
        results.appendChild(sec);
      });
      var names = Object.keys(files), notes = [];
      var dfns = names.filter(function (f) { return /dfn_[^\/\\]*$/i.test(f); });
      var models = names.filter(function (f) { return modelName(f); });
      if (dfns.length && !models.length) notes.push('No mech_<mech>.flt.json was given (from mechlib.zbd), so the firepoints weren\'t checked against the model.');
      if (models.length && !dfns.length) notes.push('No dfn_<mech>.zrd.json was given, so the model\'s firepoints weren\'t checked.');
      notes.push('Not checked here: the skins, the mech lab\'s names (Mech3Msg.dll), and whether each sound\'s file is in the sound archives.');
      var ul2 = el('ul', 'wc-notes');
      notes.forEach(function (t) { ul2.appendChild(el('li', '', t)); });
      results.appendChild(ul2);
    }
    render();
  }

  function boot() {
    var box = document.getElementById('mech-check');
    if (box) start(box);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})(typeof self !== 'undefined' ? self : this);
