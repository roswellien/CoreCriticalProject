/* Shootable missiles, and what's already changed: the game's zbd/reader.zbd in; first what in it differs from the
 * English game's own (1.0 or 1.2: each file, each weapon and each turret, by checksum, so no game data is shipped),
 * then each weapon that fires a shot in a row with its FLYOUT_HEALTH; the same reader.zbd out with only weapons.zrd
 * changed. reader-zbd.js reads and writes the files. Nothing is sent anywhere or kept. test_missile_edit.py runs this
 * file under Node and in Chrome; make_stock_sums.js makes the STOCK table below from the game's files. */
(function (root) {
  'use strict';

  var node = typeof module !== 'undefined' && module.exports;
  var R = node ? require('./reader-zbd.js') : root.ReaderZbd;
  var FILE = 'weapons.zrd', TURRETS = 'aiTurrets.zrd', KEY = 'FLYOUT_HEALTH';
  var MAX = 2147483647;

  // The checksums of the English game's reader.zbd: each file, each weapon's definition and each turret's, as
  // [1.0's, 1.2's] (crc32 in hex). Made by make_stock_sums.js; test_missile_edit.py checks it against the game's files.
  /* STOCK BEGIN */
  var STOCK = {
    files: {
      "briefing.zrd": ["81e31903", "11f5e4de"],
      "camera.zrd": ["98e74876", "98e74876"],
      "commonAnim.zrd": ["767e548a", "767e548a"],
      "dialog.zrd": ["9e94578d", "f1c9d66f"],
      "effects.zrd": ["ece97332", "ece97332"],
      "fmv.zrd": ["4579453b", "4579453b"],
      "fonts.zrd": ["44737ea4", "44737ea4"],
      "hud.zrd": ["5aaabb97", "b0bbfe74"],
      "mechs.zrd": ["75f90a91", "75f90a91"],
      "player.zrd": ["d258444f", "d258444f"],
      "soils.zrd": ["680cf388", "680cf388"],
      "sounds.zrd": ["8a124150", "cedcccd7"],
      "vehicle.zrd": ["6a8fb2c5", "6a8fb2c5"],
      "weapons.zrd": ["2afb605d", "4b365042"],
      "dlgPause.zrd": ["9c4747fd", "9c4747fd"],
      "aiTurrets.zrd": ["95ec4833", "95ec4833"],
      "mechlib.zrd": ["df92a1f2", "df92a1f2"],
      "dlgWeapon.zrd": ["770aac4a", "770aac4a"],
      "dlgMechLab.zrd": ["6db79519", "6db79519"],
      "maps.zrd": ["446d1b01", "446d1b01"],
      "dlgSalvage.zrd": ["8bb0d7a2", "8bb0d7a2"],
      "equipment.zrd": ["a11fe8b0", "a11fe8b0"],
      "dlgWin.zrd": ["0ab29614", "0ab29614"],
      "dlgMessage.zrd": ["e6d2ba9e", "e6d2ba9e"],
      "dlgMechLabII.zrd": ["937ec7ba", "937ec7ba"],
      "intensity.zrd": ["f2629c43", "f2629c43"],
      "detail.zrd": ["607856c9", "607856c9"],
      "dlgOptions.zrd": ["c39f78ae", "c39f78ae"],
      "mechLibDemo.zrd": ["30dec562", "30dec562"],
      "dlgCredits.zrd": ["7a7f0f45", "7a7f0f45"],
      "bulldog.zrd": ["25664c91", "25664c91"],
      "harasser.zrd": ["4b5972f5", "4b5972f5"],
      "mobmissle.zrd": ["f97dbee3", "f97dbee3"],
      "striker.zrd": ["ba600cfe", "ba600cfe"],
      "tredtruck.zrd": ["85c986b7", "85c986b7"],
      "turret.zrd": ["15b2a3be", "15b2a3be"],
      "apc.zrd": ["b39e3cc0", "b39e3cc0"],
      "mobhq_destroy.zrd": ["49de1e90", "49de1e90"],
      "mover.zrd": ["c3d77294", "c3d77294"],
      "mfbeffects.zrd": ["da22ad06", "da22ad06"],
      "dust_fly.zrd": ["94262ce5", "94262ce5"],
      "ex_demo.zrd": ["e0f58e2e", "e0f58e2e"],
      "ex_demol.zrd": ["6a1b6d0a", "6a1b6d0a"],
      "ex_demom.zrd": ["754dff62", "754dff62"],
      "ex_demos.zrd": ["2a69dce1", "2a69dce1"],
      "expstn01.zrd": ["3fb1bb6d", "3fb1bb6d"],
      "expstn02.zrd": ["3329f099", "3329f099"],
      "expstn03.zrd": ["dc658a4e", "dc658a4e"],
      "flyparts.zrd": ["9f2b235c", "9f2b235c"],
      "critical_hit.zrd": ["18981502", "18981502"],
      "exp_flash.zrd": ["46aae263", "46aae263"],
      "starburst.zrd": ["a4b18636", "a4b18636"],
      "dust_puff.zrd": ["55b68958", "55b68958"],
      "droplets.zrd": ["b4bb6214", "b4bb6214"],
      "ric_yellow.zrd": ["e87802b4", "e87802b4"],
      "shockwave.zrd": ["39e3953f", "39e3953f"],
      "sizzle.zrd": ["f19bc7c4", "f19bc7c4"],
      "corrosion_light.zrd": ["797f6cc5", "797f6cc5"],
      "smoke_trails.zrd": ["5c317d52", "5c317d52"],
      "smokebillow.zrd": ["e9559f14", "e9559f14"],
      "smokeblk.zrd": ["b462ae29", "b462ae29"],
      "smokewht.zrd": ["30b131ef", "30b131ef"],
      "spark_part.zrd": ["09911aa4", "09911aa4"],
      "sparkpuff.zrd": ["0c17ae6a", "0c17ae6a"],
      "splash1.zrd": ["31813518", "31813518"],
      "splash_big.zrd": ["04d4b7f4", "04d4b7f4"],
      "standard_exp.zrd": ["d1708497", "d1708497"],
      "xplflare.zrd": ["3964fedf", "3964fedf"],
      "nukem.zrd": ["259d3093", "259d3093"],
      "jump_smoke.zrd": ["594d652b", "594d652b"],
      "ripples.zrd": ["0d8d41fa", "0d8d41fa"],
      "fire_f.zrd": ["4dec080d", "4dec080d"],
      "flame_ball.zrd": ["f01bacaa", "f01bacaa"],
      "waypoint.zrd": ["a76e0b16", "a76e0b16"],
      "big_dust.zrd": ["04ab2e28", "04ab2e28"],
      "pockmarks.zrd": ["7dad085f", "7dad085f"],
      "bodyparts.zrd": ["83cb9826", "83cb9826"],
      "steam.zrd": ["ec6c6237", "ec6c6237"],
      "rocket_puff.zrd": ["9b6adad3", "9b6adad3"],
      "light_effects.zrd": ["e0444b33", "e0444b33"],
      "light_flicker.zrd": ["d046e876", "d046e876"],
      "anim_annihilator.zrd": ["9588f1bd", "9588f1bd"],
      "anim_avatar.zrd": ["a45bb6e1", "a45bb6e1"],
      "anim_blackhawk.zrd": ["b920a2f0", "b920a2f0"],
      "anim_bushwacker.zrd": ["a8e98cf7", "a8e98cf7"],
      "anim_elemental.zrd": ["587c3731", "587c3731"],
      "anim_madcat.zrd": ["9bf9eba0", "9bf9eba0"],
      "anim_orion.zrd": ["aece7701", "aece7701"],
      "anim_owens.zrd": ["4e69b278", "4e69b278"],
      "anim_shadowcat.zrd": ["038b99bf", "038b99bf"],
      "anim_strider.zrd": ["903f5753", "903f5753"],
      "anim_sunder.zrd": ["9ee51d7c", "9ee51d7c"],
      "anim_thor.zrd": ["1a29d76c", "1a29d76c"],
      "anim_vulture.zrd": ["8e13e876", "8e13e876"],
      "destroy_larm.zrd": ["1328d660", "1328d660"],
      "dfn_daishi.zrd": ["3965f47f", "b3ebdad2"],
      "destroy_lthigh.zrd": ["80c042cb", "80c042cb"],
      "destroy_rarm.zrd": ["0390f2b5", "0390f2b5"],
      "dfn_bushwacker.zrd": ["e3c5d994", "3a17fcf3"],
      "destroy_rthigh.zrd": ["a2bc0cdd", "a2bc0cdd"],
      "dfn_annihilator.zrd": ["4a96f961", "3cf3f59f"],
      "dfn_avatar.zrd": ["2d3c8dfb", "42299156"],
      "dfn_blackhawk.zrd": ["6ce568a7", "286b873e"],
      "dfn_cauldron.zrd": ["79ecdffc", "40b8af46"],
      "dfn_champion.zrd": ["a9e20a83", "969c9fb7"],
      "dfn_elemental.zrd": ["b761717c", "b761717c"],
      "dfn_madcat.zrd": ["e692efd4", "6a614f06"],
      "dfn_orion.zrd": ["d8bbed1e", "cb873229"],
      "dfn_owens.zrd": ["8037c963", "856926ea"],
      "dfn_shadowcat.zrd": ["22e08a37", "6bc407a5"],
      "dfn_strider.zrd": ["26dfd3b0", "f64ed182"],
      "dfn_sunder.zrd": ["e898afe2", "7fa583a6"],
      "dfn_thor.zrd": ["e7f8d643", "d796356f"],
      "dfn_vulture.zrd": ["f305eba3", "6c4bbeb0"],
      "eject.zrd": ["1adce6dd", "1adce6dd"],
      "mech_destroy_ger.zrd": ["3476eee4", "3476eee4"],
      "anim_puma.zrd": ["631ee405", "631ee405"],
      "dfn_puma.zrd": ["2d8335a5", "e2b8af0e"],
      "jump.zrd": ["c9e72e2e", "c9e72e2e"],
      "anim_cauldron.zrd": ["9e9c3570", "9e9c3570"],
      "anim_champion.zrd": ["ff4214d7", "ff4214d7"],
      "anim_firefly.zrd": ["100aa7e4", "100aa7e4"],
      "dfn_firefly.zrd": ["fc43b457", "fc43b457"],
      "dfn_supernova.zrd": ["dada7ba1", "e40c2880"],
      "anim_daishi.zrd": ["72980f96", "72980f96"],
      "anim_supernova.zrd": ["9d5dfd89", "9d5dfd89"],
      "mech_destroy.zrd": ["53e99603", "53e99603"],
      "mech_disable.zrd": ["2730e782", "2730e782"],
      "detach_larm.zrd": ["1c61b795", "1c61b795"],
      "detach_lthigh.zrd": ["7457d328", "7457d328"],
      "detach_rarm.zrd": ["de1e751b", "de1e751b"],
      "detach_rthigh.zrd": ["6bc08fee", "6bc08fee"],
      "mech_cpit_effects.zrd": ["f11aa675", "f11aa675"],
      "mech_fall.zrd": ["e3cfec56", "e3cfec56"],
      "mechwake.zrd": ["30ab4f32", "30ab4f32"],
      "ams_mzl.zrd": ["5406f445", "5406f445"],
      "flamer.zrd": ["6182cf23", "6182cf23"],
      "gauss_mzl.zrd": ["b09e1dc8", "b09e1dc8"],
      "lasr_mzl.zrd": ["a2a473af", "a2a473af"],
      "lbx_mzl.zrd": ["124c92a4", "124c92a4"],
      "mac_mzl.zrd": ["370ccb70", "370ccb70"],
      "ppc_mzl.zrd": ["711553c5", "711553c5"],
      "ultra_mzl.zrd": ["b4d354f8", "b4d354f8"],
      "ppc_trail.zrd": ["5e8e2210", "5e8e2210"],
      "miss_launch.zrd": ["c47f53fc", "c47f53fc"],
      "smkbrst.zrd": ["e9433112", "e9433112"],
      "flamer_fire.zrd": ["cbb91436", "cbb91436"],
      "gaus_fire.zrd": ["e60e702d", "e60e702d"],
      "laser_fire.zrd": ["3d0a6d9c", "3d0a6d9c"],
      "lbx_fire.zrd": ["f2819bb5", "f2819bb5"],
      "ppc_fire.zrd": ["ee2d85b4", "ee2d85b4"],
      "ultra_fire.zrd": ["c207a8c0", "c207a8c0"],
      "impact_ppc_mech.zrd": ["cafd424b", "cafd424b"],
      "gaus_impact.zrd": ["1e520eac", "1e520eac"],
      "impact_mgun.zrd": ["1f927fd8", "1f927fd8"],
      "impact_missle.zrd": ["8d9b542c", "8d9b542c"],
      "autocannon.zrd": ["9a421ba0", "9a421ba0"],
      "gaus_trail.zrd": ["1038bfef", "1038bfef"],
      "laser_impact.zrd": ["211b063a", "211b063a"],
      "annihilator_prints.zrd": ["51bce2ef", "51bce2ef"],
      "avatar_prints.zrd": ["56a30228", "56a30228"],
      "blackhawk_prints.zrd": ["f0179de2", "f0179de2"],
      "bushwacker_prints.zrd": ["40c4781b", "40c4781b"],
      "cauldron_prints.zrd": ["3ec738fd", "3ec738fd"],
      "champion_prints.zrd": ["33c973f9", "33c973f9"],
      "daishi_prints.zrd": ["4c968e0a", "4c968e0a"],
      "firefly_prints.zrd": ["a2ce3f52", "a2ce3f52"],
      "madcat_prints.zrd": ["4b8ed7f7", "4b8ed7f7"],
      "mechSoilFX.zrd": ["87f60f87", "28697ae7"],
      "orion_prints.zrd": ["98d41a0b", "98d41a0b"],
      "owens_prints.zrd": ["85a3bd64", "85a3bd64"],
      "puma_prints.zrd": ["6dc0c8e0", "6dc0c8e0"],
      "shadowcat_prints.zrd": ["3268a597", "3268a597"],
      "strider_prints.zrd": ["66e2a264", "66e2a264"],
      "sunder_prints.zrd": ["d5b0e06c", "d5b0e06c"],
      "supernova_prints.zrd": ["8523a130", "8523a130"],
      "thor_prints.zrd": ["85eee4e6", "85eee4e6"],
      "vulture_prints.zrd": ["ec02188c", "ec02188c"]
    },
    weapons: {
      "Laser_Large": ["2a38e8d8", "2a38e8d8"],
      "Laser_Medium": ["8bd95ec5", "cd510016"],
      "Laser_Small": ["fe3b4e32", "c2dfcb4a"],
      "ERLaser_Large": ["510c9c2a", "510c9c2a"],
      "ERLaser_Medium": ["646d75ed", "6cf3b4f2"],
      "ERLaser_Small": ["ce81b044", "204092bf"],
      "PPC": ["64d50208", "9418999d"],
      "ERPPC": ["60c1527a", "bb28d180"],
      "Flamer": ["230d53ef", "230d53ef"],
      "PulseLaser_Large": ["2ffbd155", "2ffbd155"],
      "PulseLaser_Medium": ["c38c9bdb", "948f5c14"],
      "PulseLaser_Small": ["e43a7909", "24a748bc"],
      "GaussRifle": ["4f1cd90c", "4f1cd90c"],
      "lb2xburst": ["1f083b60", "8e5ca6e4"],
      "lb5xburst": ["49f4fbc8", "6b4aa5f2"],
      "lb10xburst": ["2b793ec6", "c1742f88"],
      "lb20xburst": ["21c3b887", "7c9d8e21"],
      "LB2XAC": ["a61a0ee8", "588ca347"],
      "LB5XAC": ["0f2c9a43", "2a7e7050"],
      "LB10XAC": ["ac61c8aa", "5975298e"],
      "LB20XAC": ["08775823", "e527fdab"],
      "UltraAC2": ["01b7ed07", "3d56a982"],
      "UltraAC5": ["358a0089", "6746f42c"],
      "UltraAC10": ["a2a232bf", "2871b9bd"],
      "UltraAC20": ["3b3e8308", "340228ba"],
      "AC2": ["4f2fe7dd", "b008f230"],
      "AC5": ["5a2914c3", "a4d12682"],
      "AC10": ["457204b0", "f68b988e"],
      "AC20": ["a87fbc21", "dfdac395"],
      "MGUN": ["c2dc4f2c", "c2dc4f2c"],
      "LRM5": ["c861098c", "da2dbd0c"],
      "LRM10": ["604bdcff", "0880fc7c"],
      "LRM15": ["a462b8c5", "42ce2330"],
      "LRM20": ["ff601262", "c910bda3"],
      "SRM2": ["4f0710c6", "e23fc7ff"],
      "SRM4": ["c2c3dabb", "6ffb0d82"],
      "SRM6": ["bb09813e", "a6f467f7"],
      "StreakSRM2": ["3921951e", "94194227"],
      "StreakSRM4": ["6cc9eef4", "1ecc0ca2"],
      "StreakSRM6": ["31f24251", "9b800a23"],
      "NARC": ["c0b03ebb", "c0b03ebb"],
      "LRM_BG": ["5c57a546", "1854154f"],
      "mine_turr": ["f239a06b", "f239a06b"],
      "LANDMINE": ["799387f5", "799387f5"],
      "NUKE": ["f5e44ad2", "f5e44ad2"],
      "GASTANK": ["4d2e4018", "4d2e4018"],
      "CAUSECRATER": ["d82e4a16", "d82e4a16"],
      "TAG_MISSILE": ["c6ce04fc", "c6ce04fc"],
      "TAG": ["53e8338d", "53e8338d"]
    },
    turrets: {
      "tur_srm": ["5405f16e", "5405f16e"],
      "tur_gauss01": ["255cf538", "255cf538"],
      "tur_gauss02": ["e713dede", "e713dede"],
      "tur_gauss03": ["10063a43", "10063a43"],
      "tur_stk": ["824764fe", "824764fe"],
      "tur_lrm": ["db3748f5", "db3748f5"],
      "tur_lbx": ["1f44b546", "1f44b546"],
      "tur_ult": ["f3358457", "f3358457"],
      "tur_las": ["6ee0c835", "6ee0c835"],
      "tur_medlas": ["3cf601f9", "3cf601f9"],
      "tur_smalas": ["8777a25c", "8777a25c"],
      "tur_ams": ["0d91eb66", "0d91eb66"],
      "tur_ppc": ["e3de5595", "e3de5595"],
      "tur_wallppc01": ["7aa74aaa", "7aa74aaa"],
      "tur_wallppc02": ["f383deb6", "f383deb6"],
      "tur_boss01": ["6f0462f4", "6f0462f4"],
      "tur_boss02": ["d6bca9a5", "d6bca9a5"],
      "mineturret": ["e0c52d00", "e0c52d00"],
      "triturret": ["ac54dfa5", "ac54dfa5"],
      "tur_train": ["d604a766", "d604a766"],
      "tur_carve01": ["6452e646", "6452e646"],
      "choppr01": ["7afa0b11", "7afa0b11"],
      "choppr02": ["4735ea46", "4735ea46"],
      "choppr03": ["538f4a8b", "538f4a8b"],
      "choppr04": ["3caa28e8", "3caa28e8"],
      "choppr05": ["28108825", "28108825"],
      "choppr06": ["15df6972", "15df6972"]
    }
  };
  /* STOCK END */

  var CRC = (function () {
    var t = new Uint32Array(256);
    for (var n = 0; n < 256; n++) {
      var c = n;
      for (var k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
      t[n] = c >>> 0;
    }
    return t;
  })();
  function crc32(bytes) {
    var c = 0xffffffff;
    for (var i = 0; i < bytes.length; i++) c = CRC[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    return ('0000000' + ((c ^ 0xffffffff) >>> 0).toString(16)).slice(-8);
  }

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
  function tryRead(bytes) { try { return R.readZrd(bytes); } catch (e) { return null; } }

  // The checksums of one reader.zbd (what make_stock_sums.js stores, and what the page compares).
  function sums(archive) {
    var out = { files: {}, weapons: {}, turrets: {} };
    archive.entries.forEach(function (e) { out.files[e.name] = crc32(e.data); });
    [[FILE, 'BALLISTICS', 'weapons'], [TURRETS, 'TURRET', 'turrets']].forEach(function (w) {
      var i = entryIndex(archive, w[0]), tree = i < 0 ? null : tryRead(archive.entries[i].data);
      pairs(tree, w[1]).forEach(function (p) { if (!(p.name in out[w[2]])) out[w[2]][p.name] = crc32(R.writeZrd(p.def)); });
    });
    return out;
  }

  // Which stock game a checksum matches: '1.0', '1.2', 'both' or null.
  function stockOf(table, name, sum) {
    var s = table && Object.prototype.hasOwnProperty.call(table, name) ? table[name] : null;
    if (!s) return null;
    if (s[0] === sum && s[1] === sum) return 'both';
    return s[1] === sum ? '1.2' : s[0] === sum ? '1.0' : null;
  }

  // A weapon's FLYOUT_HEALTH as the game reads it (0x5842ad: fild, so the value is taken as a whole number):
  // { state: 'none' | 'works' | 'decimal' | 'zero' | 'odd', text (as the file has it), reads (what the game gets) }.
  function health(def) {
    var hit = find(def, KEY);
    if (!hit) return { state: 'none', text: '' };
    var v = valueOf(hit), x = v && v.t === R.LIST && v.items.length ? v.items[0] : null;
    if (!isNum(x)) return { state: 'odd', text: v ? brief(v) : '' };
    if (x.t === R.FLOAT) {
      var bits = new DataView(new ArrayBuffer(4));
      bits.setFloat32(0, x.v, true);
      return { state: 'decimal', text: R.numberText(x.v), reads: bits.getInt32(0, true) };
    }
    return { state: x.v >= 1 ? 'works' : 'zero', text: String(x.v), reads: x.v };
  }

  function brief(v) {
    if (v.t === R.STRING) return v.s;
    if (v.t === R.INT) return String(v.v);
    if (v.t === R.FLOAT) return R.numberText(v.v);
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

  // What's already changed in this reader.zbd: { base: '1.2' | '1.0' | null, stock: count, files: { changed, added,
  // missing }, weapons: { changed, added }, turrets: { changed, added, pitch }, shootable: [{ name, health }] }.
  function mods(archive) {
    var mine = sums(archive), S = STOCK || { files: {}, weapons: {}, turrets: {} }, votes = { '1.0': 0, '1.2': 0 };
    var out = { base: null, stock: 0, files: { changed: [], added: [], missing: [] }, weapons: { changed: [], added: [] },
                turrets: { changed: [], added: [], pitch: [] }, shootable: [] };
    Object.keys(mine.files).forEach(function (n) {
      var k = stockOf(S.files, n, mine.files[n]);
      if (k) { out.stock++; if (k !== 'both') votes[k]++; } else if (Object.prototype.hasOwnProperty.call(S.files, n)) out.files.changed.push(n);
      else out.files.added.push(n);
    });
    Object.keys(S.files).forEach(function (n) { if (!(n in mine.files)) out.files.missing.push(n); });
    out.base = votes['1.2'] > votes['1.0'] ? '1.2' : votes['1.0'] > votes['1.2'] ? '1.0' : out.stock ? 'either' : null;
    ['weapons', 'turrets'].forEach(function (w) {
      Object.keys(mine[w]).forEach(function (n) {
        if (stockOf(S[w], n, mine[w][n])) return;
        (Object.prototype.hasOwnProperty.call(S[w], n) ? out[w].changed : out[w].added).push(n);
      });
    });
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

  // The box's own checks: a message, or null.
  function boxError(text) {
    var s = (text || '').trim();
    if (!s) return null;
    if (/^[+-]?(\d+\.\d*|\.\d+)$/.test(s)) {
      return '"' + s + '" has a decimal point. The game reads this number as a whole number, so a decimal comes out as ' +
        'a huge health and the missile can\'t be shot down. Write a whole number, like 1.';
    }
    if (!/^[+-]?\d+$/.test(s)) return '"' + s + '" isn\'t a number. Write a whole number, like 1.';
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
      said.push({ severity: 'warning', text: 'Written as ' + h.text + ', a decimal: the game reads it as a whole number, ' +
        h.reads.toLocaleString('en-US') + ', so these shots can\'t be shot down by gunfire (AMS still downs missiles). ' +
        'Write 1 to make them shootable.' });
    }
    if (h.state === 'odd') said.push({ severity: 'warning', text: 'Its ' + KEY + ' isn\'t a number in this file, so the table leaves it as it is: ' + h.text });
    return said;
  }

  function put(def, cell) {  // one weapon's FLYOUT_HEALTH to the box: a whole number, or none
    var s = (cell || '').trim(), hit = find(def, KEY), h = health(def);
    if (h.state === 'odd' || s === h.text) return;
    if (!s) { if (hit) hit.at.items.splice(hit.i, 2); return; }
    var n = Number(s), v = { t: R.INT, v: n };
    if (hit) {
      var old = valueOf(hit);
      if (old.items[0].t === R.INT && old.items[0].v === n) return;  // unchanged: not a byte moves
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
    var out = [], base = m.base === 'either' ? 'the 1.0 or 1.2 game' : m.base ? 'the ' + m.base + ' game' : 'the English game';
    var total = m.stock + m.files.changed.length + m.files.added.length;
    if (!m.files.changed.length && !m.files.added.length && !m.files.missing.length) {
      out.push({ head: 'Every file in it is as in ' + base + ': nothing has been changed yet.', items: [] });
    } else {
      out.push({ head: m.stock + ' of its ' + total + ' files are as in ' + base + '.', items: [] });
      if (m.files.changed.length) out.push({ head: 'Changed files (' + m.files.changed.length + ')', items: m.files.changed });
      if (m.files.added.length) out.push({ head: 'Files the game doesn\'t have (' + m.files.added.length + ')', items: m.files.added });
      if (m.files.missing.length) out.push({ head: 'Files missing from it (' + m.files.missing.length + ')', items: m.files.missing });
    }
    if (m.weapons.added.length) out.push({ head: 'Weapons added (' + m.weapons.added.length + ')', items: m.weapons.added });
    if (m.weapons.changed.length) out.push({ head: 'Weapons changed from the game\'s (' + m.weapons.changed.length + ')', items: m.weapons.changed });
    if (m.shootable.length) {
      out.push({ head: 'Shots that can be shot down (' + KEY + ')', items: m.shootable.map(function (s) {
        var h = s.health;
        return s.name + ': ' + h.text + (h.state === 'works' ? '' : h.state === 'decimal' ? ' (a decimal, read as ' +
          h.reads.toLocaleString('en-US') + ': can\'t be shot down)' : h.state === 'zero' ? ' (shot down as it\'s fired)' : ' (not a number)');
      }) });
    }
    if (m.turrets.added.length) out.push({ head: 'Turrets added (' + m.turrets.added.length + ')', items: m.turrets.added });
    if (m.turrets.changed.length) out.push({ head: 'Turrets changed from the game\'s (' + m.turrets.changed.length + ')', items: m.turrets.changed });
    if (m.turrets.pitch.length) out.push({ head: 'Turrets with an up and down limit (PITCH; needs the weapons patch) (' + m.turrets.pitch.length + ')', items: m.turrets.pitch });
    return out;
  }

  var api = { open: open, save: save, rows: rows, apply: apply, mods: mods, summary: summary, sums: sums, notes: notes,
              boxError: boxError, health: health, crc32: crc32, stock: function () { return STOCK; } };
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
    ['Health in flight', 'FLYOUT_HEALTH: how much damage brings one of its shots down. Empty: it can\'t be shot down by gunfire. 1: any hit brings it down.']];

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

      var already = el('div', 'me-already');
      already.appendChild(el('h3', 'display', 'Already changed in this reader.zbd'));
      summary(opened.mods).forEach(function (g) {
        already.appendChild(el('p', 'wc-p', g.head));
        if (g.items.length) {
          var ul = el('ul', 'wc-notes me-list');
          g.items.forEach(function (t) { ul.appendChild(el('li', '', t)); });
          already.appendChild(ul);
        }
      });
      work.appendChild(already);

      work.appendChild(el('h3', 'display', 'Shots that can be shot down'));
      var legend = el('ul', 'wc-notes te-legend');
      ['Health in flight is how much damage brings one of the weapon\'s shots down. With 1, any hit does: a laser, a machine gun, an autocannon shell, a missile\'s splash.',
        'Empty: its shots can\'t be shot down by gunfire (the game\'s default). AMS still downs missiles either way.',
        'Write a whole number. The game reads this number as a whole number, so a decimal such as 1.0 comes out as over a billion and never works.',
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
