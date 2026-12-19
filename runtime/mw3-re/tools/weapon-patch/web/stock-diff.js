/* What's already changed from the stock game, for every section of the page: the checksums (crc32) of the English
 * game's own files, 1.0's and 1.2's, and the comparisons each section shows. Only checksums are here, never the game's
 * data; make_stock_sums.js makes the STOCK table from the game's files and test_stock_diff.py checks it.
 *
 * Reader files (.zrd) are compared by their bytes: a .zrd.json from unzbd is read back into reader values (a number
 * with a point or an exponent is a decimal, as rezbd reads it) and written as rezbd would, so a file only re-saved by
 * unzbd and rezbd reads as unchanged. Needs reader-zbd.js on the page (read when called, so the order doesn't matter). */
(function (root) {
  'use strict';

  var node = typeof module !== 'undefined' && module.exports;
  function Rz() { return node ? require('./reader-zbd.js') : root.ReaderZbd; }

  // places: where a stock file comes from ('1.2 zbd/c1/readerm1.zbd'); zrd: a reader file's name to { crc: [place
  // indexes] }; weapons and turrets: the main reader.zbd's entries, name to [1.0's crc, 1.2's crc] ('' if none);
  // dll: Mech3Msg.dll's crc to its version.
  /* STOCK BEGIN */
  var STOCK = {
    places: [
      "1.0 zbd/c1/reader.zbd",
      "1.0 zbd/c1/readeria1.zbd",
      "1.0 zbd/c1/readeria2.zbd",
      "1.0 zbd/c1/readeria3.zbd",
      "1.0 zbd/c1/readerm1.zbd",
      "1.0 zbd/c1/readerm2.zbd",
      "1.0 zbd/c1/readerm3.zbd",
      "1.0 zbd/c1/readerm4.zbd",
      "1.0 zbd/c1/readermp1.zbd",
      "1.0 zbd/c1/readermp2.zbd",
      "1.0 zbd/c2/reader.zbd",
      "1.0 zbd/c2/readeria1.zbd",
      "1.0 zbd/c2/readeria2.zbd",
      "1.0 zbd/c2/readeria3.zbd",
      "1.0 zbd/c2/readerm1.zbd",
      "1.0 zbd/c2/readerm2.zbd",
      "1.0 zbd/c2/readerm3.zbd",
      "1.0 zbd/c2/readerm4.zbd",
      "1.0 zbd/c2/readermp1.zbd",
      "1.0 zbd/c2/readermp2.zbd",
      "1.0 zbd/c3/reader.zbd",
      "1.0 zbd/c3/readeria1.zbd",
      "1.0 zbd/c3/readeria2.zbd",
      "1.0 zbd/c3/readeria3.zbd",
      "1.0 zbd/c3/readerm1.zbd",
      "1.0 zbd/c3/readerm2.zbd",
      "1.0 zbd/c3/readerm3.zbd",
      "1.0 zbd/c3/readerm4.zbd",
      "1.0 zbd/c3/readerm5.zbd",
      "1.0 zbd/c3/readerm6.zbd",
      "1.0 zbd/c3/readermp1.zbd",
      "1.0 zbd/c3/readermp2.zbd",
      "1.0 zbd/c4/reader.zbd",
      "1.0 zbd/c4/readeria1.zbd",
      "1.0 zbd/c4/readeria2.zbd",
      "1.0 zbd/c4/readeria3.zbd",
      "1.0 zbd/c4/readerm1.zbd",
      "1.0 zbd/c4/readerm2.zbd",
      "1.0 zbd/c4/readerm3.zbd",
      "1.0 zbd/c4/readermp1.zbd",
      "1.0 zbd/c4/readermp2.zbd",
      "1.0 zbd/c4b/reader.zbd",
      "1.0 zbd/c4b/readerm4.zbd",
      "1.0 zbd/c4b/readerm5.zbd",
      "1.0 zbd/c4b/readerm6.zbd",
      "1.0 zbd/reader.zbd",
      "1.0 zbd/t1/reader.zbd",
      "1.0 zbd/t1/readeria1.zbd",
      "1.0 zbd/t1/readerm1.zbd",
      "1.0 zbd/t1/readerm2.zbd",
      "1.0 zbd/t1/readerm3.zbd",
      "1.0 zbd/t1/readerm4.zbd",
      "1.0 zbd/t1/readermp1.zbd",
      "1.2 zbd/c1/reader.zbd",
      "1.2 zbd/c1/readeria1.zbd",
      "1.2 zbd/c1/readeria2.zbd",
      "1.2 zbd/c1/readeria3.zbd",
      "1.2 zbd/c1/readerm1.zbd",
      "1.2 zbd/c1/readerm2.zbd",
      "1.2 zbd/c1/readerm3.zbd",
      "1.2 zbd/c1/readerm4.zbd",
      "1.2 zbd/c1/readermp1.zbd",
      "1.2 zbd/c1/readermp2.zbd",
      "1.2 zbd/c2/reader.zbd",
      "1.2 zbd/c2/readeria1.zbd",
      "1.2 zbd/c2/readeria2.zbd",
      "1.2 zbd/c2/readeria3.zbd",
      "1.2 zbd/c2/readerm1.zbd",
      "1.2 zbd/c2/readerm2.zbd",
      "1.2 zbd/c2/readerm3.zbd",
      "1.2 zbd/c2/readerm4.zbd",
      "1.2 zbd/c2/readermp1.zbd",
      "1.2 zbd/c2/readermp2.zbd",
      "1.2 zbd/c3/reader.zbd",
      "1.2 zbd/c3/readeria1.zbd",
      "1.2 zbd/c3/readeria2.zbd",
      "1.2 zbd/c3/readeria3.zbd",
      "1.2 zbd/c3/readerm1.zbd",
      "1.2 zbd/c3/readerm2.zbd",
      "1.2 zbd/c3/readerm3.zbd",
      "1.2 zbd/c3/readerm4.zbd",
      "1.2 zbd/c3/readerm5.zbd",
      "1.2 zbd/c3/readerm6.zbd",
      "1.2 zbd/c3/readermp1.zbd",
      "1.2 zbd/c3/readermp2.zbd",
      "1.2 zbd/c3/readermp3.zbd",
      "1.2 zbd/c3/readermp4.zbd",
      "1.2 zbd/c4/reader.zbd",
      "1.2 zbd/c4/readeria1.zbd",
      "1.2 zbd/c4/readeria2.zbd",
      "1.2 zbd/c4/readeria3.zbd",
      "1.2 zbd/c4/readerm1.zbd",
      "1.2 zbd/c4/readerm2.zbd",
      "1.2 zbd/c4/readerm3.zbd",
      "1.2 zbd/c4/readermp1.zbd",
      "1.2 zbd/c4/readermp2.zbd",
      "1.2 zbd/c4b/reader.zbd",
      "1.2 zbd/c4b/readerm4.zbd",
      "1.2 zbd/c4b/readerm5.zbd",
      "1.2 zbd/c4b/readerm6.zbd",
      "1.2 zbd/reader.zbd",
      "1.2 zbd/t1/reader.zbd",
      "1.2 zbd/t1/readeria1.zbd",
      "1.2 zbd/t1/readerm1.zbd",
      "1.2 zbd/t1/readerm2.zbd",
      "1.2 zbd/t1/readerm3.zbd",
      "1.2 zbd/t1/readerm4.zbd",
      "1.2 zbd/t1/readermp1.zbd"
    ],
    zrd: {
      "anim.zrd": {"2a69de08":[0,53],"14d22a5c":[10,63],"cc435bdf":[20,73],"8156b79e":[32,87],"7d6d2c69":[41,96],"80b06601":[46,101]},
      "declient.zrd": {"42704421":[10,63],"5fe5875c":[0,53],"0cb251b8":[20,73],"5f5f26c4":[32,87],"0f3e02b6":[41,96],"e4ccca6b":[46,101]},
      "location.zrd": {"4734ad61":[0,53],"68bb05eb":[10,63],"12bb3c19":[20,73],"e8a99f88":[32,87],"256c428f":[41,96],"f859c4a2":[46,101]},
      "objectives.zrd": {"b6f21149":[0],"79279e9e":[10,63],"5bf94313":[20,73],"ba402687":[32,87],"7be1bd7c":[41,96],"08010433":[46,101],"c4114be9":[53]},
      "start_single_c1.zrd": {"a128071e":[0,53]},
      "world.zrd": {"ce77e7b4":[0,53],"61a36eba":[10],"ac9d6a03":[20,73],"5c9fc0ff":[32,87],"f9d65d52":[41,96],"bd477c33":[46,101],"4faad09a":[63]},
      "landmines.zrd": {"7b4e65f1":[0,53],"3bc775bf":[10,63]},
      "reg_ionet_c1.zrd": {"f2eb6793":[0,53]},
      "start_multi_c1.zrd": {"8f77c45d":[0,53]},
      "waynet_1.zrd": {"71099e91":[0,53],"f043e450":[10,63],"b4e96ca6":[20,73],"0b9af608":[32,87],"efd88457":[46,101]},
      "waynet_2.zrd": {"8f179bf6":[0,53],"f95b6e32":[10,63],"94b5454a":[20,73],"c0d672cc":[32,87],"c52b0552":[46,101]},
      "waynet_3.zrd": {"06cd6e88":[0,53],"44e13876":[10,63],"33cf9d1d":[20,73],"69c7ac00":[32,87],"ec8b5d68":[46,101]},
      "waynet_4.zrd": {"0584f851":[0,53],"d262d890":[10,63],"fe144590":[20,73],"9331961a":[41,96],"6e834492":[46,101]},
      "waynet_ia1.zrd": {"ec11ed35":[0,53],"c21acb4d":[10,63],"35616ba7":[20,73],"522de189":[32,87]},
      "waynet_ia2.zrd": {"50460865":[10,63],"8bc749dd":[0,53],"52c0598f":[20,73],"d1dafa40":[32,87]},
      "waynet_ia3.zrd": {"361596a9":[0,53],"4228fa6a":[10,63],"77c04021":[20,73],"2d24a46e":[32,87]},
      "waynet_mp1.zrd": {"58a0e132":[0,53],"677560ea":[10,63],"425c5202":[20,73],"fe6c4eee":[32,87]},
      "waynet_mp2.zrd": {"810205d6":[0,53],"8a1b92de":[10,63],"3ec943ec":[20,73],"628ea556":[32,87]},
      "barlstk.zrd": {"b2bc1062":[0,53]},
      "c1_fishvill.zrd": {"c8d43a8a":[0,53]},
      "c1bunker.zrd": {"0b48105d":[0,53]},
      "c1citybuild.zrd": {"489dadba":[0,53]},
      "c1comcenter.zrd": {"16676eee":[0,53]},
      "c1pbridge.zrd": {"6361ad23":[0,53]},
      "c1plaza2.zrd": {"cb6753cf":[0,53]},
      "c1plazas.zrd": {"b0bdc0f7":[0,53]},
      "citydock.zrd": {"96e47e34":[0,53]},
      "crate01.zrd": {"bef1c9b2":[0,53],"edf95a89":[10,63],"1264ad59":[41,96]},
      "envsnds.zrd": {"e382a6dd":[0,53],"b15fbde6":[10,63],"f044ab21":[20,73],"85f87bfc":[32,87],"e48b2da3":[41,96],"2a7ac4c6":[46,101]},
      "facades.zrd": {"a92bfba1":[0,53]},
      "bossturr.zrd": {"a2463678":[0,53]},
      "fence.zrd": {"8052ca74":[0,53]},
      "hallway.zrd": {"738bf695":[0,53]},
      "m1ramp.zrd": {"d08077d2":[0,53]},
      "m2rbridge.zrd": {"b92ab727":[0,53]},
      "m4greenhouse.zrd": {"8434eca7":[0,53]},
      "m4powerplant.zrd": {"aeeffa26":[0,53]},
      "m4riverbridge.zrd": {"0843367c":[0,53]},
      "m4sbspan.zrd": {"55ca3474":[0,53]},
      "m4temple.zrd": {"be154f75":[0,53]},
      "m4warehouse.zrd": {"8cda9914":[0,53]},
      "mechfact.zrd": {"580e8a97":[0,53]},
      "mobile_hq.zrd": {"ced23129":[0,10,20,32,53,63,73,87]},
      "powerlines.zrd": {"2ee1f5f7":[0,53]},
      "barricade.zrd": {"7a64c4cb":[0,53]},
      "shrubs.zrd": {"df1cee9f":[0,53]},
      "seagull.zrd": {"900a30f8":[0,53]},
      "the_dude.zrd": {"fb2a95bb":[0,10,20,32,53,63,73,87]},
      "tweed.zrd": {"64fe1155":[0,53]},
      "vehicle_static.zrd": {"c6136713":[0,20,41,53,73,96],"72bdcd8a":[10,32,63,87]},
      "oxytank.zrd": {"dd9d014c":[0,53],"7a570c27":[32,87]},
      "m2javahut.zrd": {"1a72bb1c":[0,53]},
      "instant_action.zrd": {"b1d460fa":[0,53],"a9765294":[10,63],"0a1c7ce4":[20,73],"359e80aa":[32,87]},
      "triturret.zrd": {"ebd202fc":[0,53]},
      "stadiumlights.zrd": {"f5cf0eaf":[0,53],"7d568a95":[10,63]},
      "the_dude_ger.zrd": {"7d6b254f":[0,10,20,32,53,63,73,87]},
      "aiv.zrd": {"15899207":[97],"81789921":[49,104],"84c26e73":[1,54],"1054834d":[2,55],"d347d12e":[3,56],"d5d9c7e1":[4,57],"eef986f6":[5,58],"72d0a57a":[6,59],"7525acfb":[7,60],"194d8daa":[8,61],"4fafe19c":[9,62],"c9caaa32":[11,64],"fafbb343":[12,65],"05680e95":[13,66],"02df527e":[14,67],"eb918bd1":[15,68],"1b84d8ce":[16],"df803d52":[17,70],"a7efd58c":[18,71],"864b1ce0":[19,72],"567cbdb9":[21,74],"8721210f":[22,75],"c908d017":[23,76],"045bd376":[24,77],"55e931cd":[25,78],"8d9b0d79":[26,79],"b0459644":[27,80],"be38ca1d":[28,81],"ad89b804":[29,82],"9dd0bfc9":[30,83],"22d988cf":[31,84],"1b95f654":[33,88],"9088b311":[34,89],"df5b8324":[35,90],"4cd3bc03":[36,91],"93937ef0":[37,92],"2e774583":[38,93],"b035961b":[39,94],"a023b98e":[40,95],"4c82776d":[42],"ac3ac51c":[43,98],"c0994326":[44,99],"09c0fc39":[47,52,102,107],"107b9e96":[48,103],"cc4b214b":[50,105],"b1c17225":[51,106],"8fd887b8":[69],"62a95315":[85],"2e124026":[86]},
      "net_01.zrd": {"9bf48117":[1,2,54,55],"4fc70a2e":[3,56],"c6f96cb1":[4,57],"ce79b74a":[5,58],"c4d9c5a9":[6,59],"e7de1790":[7,60],"3664f1e4":[8,61],"da975823":[11,64],"d8f9317a":[12,65],"4cd8266c":[13,66],"400434c9":[14,67],"a6c1c4c3":[15,68],"3207341d":[16,69],"cf85d5db":[17,70],"bbbd1553":[21,74],"17b45295":[22,75],"8ac84548":[23,76],"6c48737c":[24,77],"d4895ca0":[25,78],"5f5f904d":[26,79],"13fbe154":[27,80],"426be4f7":[28,81],"c3139627":[29,82],"af4fb2eb":[33,34,88,89],"1836acae":[35,90],"987884ff":[36,91],"1df8f824":[37,92],"2adf0920":[42,97],"88e81fce":[43,98],"9283c3db":[44,99],"e96d65ae":[48,103],"45e2821b":[49,104],"31d3a1ba":[50,105]},
      "reg_p1.zrd": {"83318249":[3,56],"e676135d":[1,2,54,55],"5148b318":[4,57],"c7c666e3":[5,58],"b3c42530":[6,59],"2537fc9e":[7,60],"494db5c8":[11,64],"12dd80b2":[12,65],"a09bf89c":[13,66],"6f3c9776":[14,67],"547afccb":[15,68],"5042744d":[17,70],"07abc944":[21,74],"1fd25032":[22,75],"afe39723":[23,76],"b3644952":[24,77],"e472864f":[25,78],"f8666476":[26,79],"315ceeee":[27,80],"84a650d8":[28,81],"bbb9e08d":[29,82],"cd86040a":[33,34,88,89],"6c7f260b":[35,90],"b05b9944":[36,91],"823ac77f":[38,93],"b29e19d1":[42,97],"7815bfa9":[43,98],"c3953f3c":[44,99]},
      "reg_p2.zrd": {"fe550471":[1,2,54,55],"8897a273":[3,56],"c1f40ff9":[6,59],"6f9e1f77":[11,64],"246ce7f8":[13,66],"7ea894b0":[15,68],"e112abbb":[17,70],"74d59e72":[21,74],"0559a8cb":[22,75],"efde3c68":[23,76],"7e1cfcbb":[24,77],"ff7e6ead":[25,78],"cd1848ba":[28,81],"2acdf680":[33,34,88,89],"7499ccd0":[35,90],"a27da7b7":[44,99],"c765af12":[98]},
      "net_02.zrd": {"a807da1a":[1,2,54,55],"b5891bdc":[3,56],"e51ddce8":[4,57],"cd76ba49":[5,58],"f01ab7cd":[6,59],"89272a7f":[7,60],"452cb866":[11,64],"5b286ba4":[12,65],"d3d2d37a":[13,66],"11ac5e13":[14,67],"9036070c":[15,68],"9d07bdae":[16,69],"49c4fd99":[17,70],"990de147":[21,74],"a4c39f54":[22,75],"491bb8dd":[23,76],"c48aaaf9":[24,77],"0b9b3fba":[25,78],"c89ee047":[26,79],"c7aa598f":[27,80],"a9c321e1":[28,81],"6bcb2233":[29,82],"680e52bb":[33,88],"61539d48":[34,89],"3aa97eea":[35,90],"da927661":[36,91],"5ca3481e":[37,92],"6a6abad8":[43,98],"3ab2db9d":[44,99],"896dbf79":[49,104],"21ef346d":[50,105],"f9f16623":[51,106],"98c5800a":[97]},
      "net_03.zrd": {"dcf4cd9d":[1,54],"052dec21":[2,55],"1daf0fc5":[3,56],"083d195b":[4,57],"e9836b70":[5,58],"04a92ceb":[6,59],"9760fe9d":[7,60],"c63ccd43":[11,64],"bd6c72ae":[12,65],"ac7656c8":[13,66],"4f2ceabe":[14,67],"431b9efd":[15,68],"75b07701":[16,69],"c33768e6":[17,70],"4bf62b20":[21,74],"a63b85a1":[22,75],"e2bfc313":[23,76],"f1d9fc96":[24,77],"e0715c80":[25,78],"56ac9956":[26,79],"fd831205":[27,80],"19edd150":[28,81],"c627ccfe":[29,82],"34a663e5":[33,88],"46536d19":[34,89],"1aea9dab":[35,90],"a2b98675":[36,91],"2bf99089":[42,97],"4cdebdf7":[43,98],"1cc024fd":[44,99],"0d14f904":[51,106]},
      "net_04.zrd": {"fac55c04":[1,54],"5b6770d0":[2,55],"1041affc":[3,56],"d033067c":[4,57],"a10de3a2":[5,58],"bed6a78c":[6,59],"bdf37191":[7,60],"f498a514":[11,64],"caf6320d":[12,65],"8ac7cf90":[13,66],"d29860a9":[14,67],"1066fc15":[15,68],"ea2be1a5":[16,69],"e0ee1d44":[17,70],"ed744e34":[21,74],"94a29db9":[22,75],"c461af56":[23,76],"103e69c1":[24,77],"b0e1b257":[25,78],"e929c82b":[26,79],"9a529d8a":[27,80],"0c386bf1":[28,81],"6dd10dd7":[29,82],"1f104a2d":[33,88],"44b1d32b":[34,89],"8f2f0a81":[35,90],"8ff8e870":[36,91],"95873e4c":[42,97],"72c394aa":[43,98],"b9b964c5":[44,99],"da97ba3c":[51,106]},
      "net_05.zrd": {"6e573745":[1,54],"2372cecf":[2,55],"d07d1b91":[3,56],"1c03bf22":[4,57],"1a0952f3":[5,58],"b12cf661":[6,59],"c74e3a7e":[7,60],"d7a40e76":[11,64],"a5e1c4d7":[12,65],"0d828294":[13,66],"5ede837d":[14,67],"d2359cf9":[15,68],"d04fcf3e":[17,70],"1c02cf92":[22,75],"480345df":[23,76],"f487aacc":[24,77],"a666f4de":[25,78],"27c12e11":[26,79],"9042ea5f":[27,80],"d8aba3cf":[28,81],"a47ec373":[29,82],"8224af79":[33,88],"a8aad940":[34,89],"61114c7c":[35,90],"336bea6b":[36,91],"cda88334":[43,98],"427a6460":[44,99],"a39d9577":[51,106],"fa2b9541":[97]},
      "net_06.zrd": {"ec3de279":[1,54],"c3c11bdf":[2,55],"ab24004e":[3,56],"48f49d01":[4,57],"8ebb3bbc":[5,58],"f2d0eb10":[6,59],"06de24b2":[7,60],"103c7348":[11,64],"61382e92":[12,65],"9b5a59cb":[14,67],"ea18df59":[15,68],"fd15e676":[16,69],"9bc6c2ca":[17,70],"065e71aa":[22,75],"3e0a564f":[23,76],"09f24546":[24,77],"4cdf08f9":[25,78],"dcfa3af3":[26,79],"225e6557":[27,80],"43437d98":[28,81],"90c45847":[29,82],"7d71a900":[33,88],"7358f504":[34,89],"a8f300e3":[35,90],"9fff6715":[43,98],"572e2090":[44,99],"e38def3a":[51,106],"c1bfc06d":[97]},
      "reg_base.zrd": {"d1d567e5":[1,54],"5de4369f":[11,12,64,65],"d186bccd":[22,75],"6077b52c":[33,88],"08e1a01b":[34,89]},
      "reg_n3_retreat.zrd": {"1ba04c13":[1,2,54,55]},
      "reg_outpost.zrd": {"2c3181bb":[1,54]},
      "reg_water.zrd": {"aece2ba5":[1,54]},
      "valves.zrd": {"3d199c1c":[1,54],"8d4fbf30":[2,55],"04582bb6":[3,56],"64c6abce":[4,57],"a91579d4":[5,58],"3d97117c":[6,59],"ea4980f7":[7,60],"94576a08":[8,61],"2f83641b":[9,62],"554958f1":[11,64],"daa2674f":[12,65],"bf8c25a5":[13,66],"419d72d1":[14,67],"1c261e31":[15,68],"192cf886":[16,69],"7f4f8f91":[17,70],"1200bd49":[18,71],"c098b6ab":[19,72],"3c055d00":[21,74],"7f42b680":[22,75],"d0f4fa80":[23,76],"a42727e5":[24,77],"069143cc":[25,78],"7bddba88":[26,79],"dc63b2b2":[27,80],"f6c398c8":[28,81],"3ee69804":[29,82],"bd55fb94":[30,83],"78c0e402":[31,84],"9ad6d964":[33,88],"29f72bb8":[34,89],"d801ffc0":[35,90],"e6f856ad":[36,91],"98b05e73":[37,92],"49bb1d6a":[38,93],"c5de158a":[39,94],"17461e68":[40,95],"5e289bdd":[42,97],"c289624a":[43,98],"35067fa0":[44,99],"f615e267":[48,103],"a3f583b2":[49,104],"e96f9d71":[50,105],"79ac84c1":[51,106],"39e2afc5":[85],"93f14a39":[86]},
      "reg_inside_ia1.zrd": {"959d3bec":[1,2,3,54,55,56]},
      "reg_outside_ia1.zrd": {"0432154c":[1,2,3,54,55,56]},
      "targets.zrd": {"8fcd05d4":[2,55],"addfe3e6":[3,13,23,56,66,76],"04c0f3a6":[4,57],"e847f0d2":[5,58],"55632c56":[6,59],"b3542b0e":[7,60],"8f98d9d5":[12,22,65,75],"e105557a":[15,68],"439ece4a":[16],"ce009dbb":[17,70],"4401b8d6":[24,77],"391900db":[25],"8739fc6e":[27],"93ffe714":[28],"bdfacf52":[29],"87ac47f4":[34,89],"6f7f4ad3":[35,90],"50def865":[36,91],"26a4511f":[37,92],"e77bc3a2":[38,93],"9bdf3313":[42],"051ac376":[43],"7d1daba9":[49,50,104,105],"076ae098":[69],"d3814893":[78],"290ed85e":[80],"f54b4673":[81],"9c1b436a":[82],"521270a8":[97],"10b6e2e6":[98]},
      "reg_1a.zrd": {"2debd8d0":[4,57]},
      "reg_1b.zrd": {"bdd578a1":[4,57]},
      "reg_2a.zrd": {"1fb3f0a5":[4,57],"6bcdcd96":[29,82]},
      "reg_2back.zrd": {"3d31d996":[4,57]},
      "reg_3a.zrd": {"0b9bcdc2":[4,57]},
      "reg_3dn.zrd": {"ad9ec23e":[4,57]},
      "reg_3jp.zrd": {"cc6d8a48":[4,57]},
      "reg_3up.zrd": {"164f4799":[4,57]},
      "reg_all_units.zrd": {"c70f6a9b":[4,57]},
      "reg_apcadvance.zrd": {"3637298b":[4,57]},
      "reg_apcattack.zrd": {"7cf9a622":[4,57]},
      "reg_apcback.zrd": {"162d2601":[4,57]},
      "reg_apcdown.zrd": {"6d3dbdd4":[4,57]},
      "reg_apcup.zrd": {"51f50f94":[4,57]},
      "reg_bridge.zrd": {"3bb1906c":[4,57]},
      "reg_cliff.zrd": {"47a7b3d7":[4,57]},
      "reg_inside_c1m1.zrd": {"8b3b285f":[4,57],"bdd0d649":[8,61]},
      "reg_oleft.zrd": {"85974fce":[4,57]},
      "reg_oright.zrd": {"bb59e9a3":[4,57]},
      "reg_outside_c1m1.zrd": {"b810c3fc":[4,57],"6d033a02":[8,61]},
      "reg_friefly_02_go.zrd": {"e4aaca75":[4,57]},
      "reg_mfb.zrd": {"e3ff5334":[4,57]},
      "reg_firefly_02_nogo.zrd": {"169c92e3":[4,57]},
      "reg_firefly_retreat.zrd": {"e91727b8":[4,57],"73e7201a":[17,70]},
      "reg_firefly_02_go.zrd": {"3f2c3733":[4,57]},
      "reg_back.zrd": {"5b1b0142":[5,58]},
      "reg_batt.zrd": {"57ef3690":[5,58]},
      "reg_breturn.zrd": {"daaa21b2":[5,58]},
      "reg_crosseast.zrd": {"138c7ecc":[5,58]},
      "reg_crosslake.zrd": {"092e7bad":[5,58]},
      "reg_crosswest.zrd": {"ef3f2677":[5,58]},
      "reg_entsthlake.zrd": {"0d73c4c1":[5,58]},
      "reg_goeast.zrd": {"af6fd476":[5,58]},
      "reg_gowest.zrd": {"0633b6c6":[5,58]},
      "reg_inside_c1m2.zrd": {"9c04a69e":[5,58]},
      "reg_m2n3att.zrd": {"f6ac46cb":[5,58]},
      "reg_m2n3gonorth.zrd": {"8d3a0599":[5,58]},
      "reg_m2n3ne.zrd": {"b6b46591":[5,58]},
      "reg_m2n3nw.zrd": {"93bac6bd":[5,58]},
      "reg_m2n3owenslr.zrd": {"6b57045f":[5,58]},
      "reg_m2n3owensretreat.zrd": {"a7ea76d9":[5,58]},
      "reg_m2n3owensrun.zrd": {"aea87531":[5,58]},
      "reg_m2n3ret.zrd": {"c2eb845d":[5,58]},
      "reg_m2run.zrd": {"3ed511be":[5,58]},
      "reg_m2runleft.zrd": {"ea582580":[5,58]},
      "reg_m2wait.zrd": {"2a9f5265":[5,58]},
      "reg_m2wall.zrd": {"635e40d9":[5,58]},
      "reg_outside_c1m2.zrd": {"ec953312":[5,58]},
      "reg_wall1.zrd": {"60073873":[5,58]},
      "reg_wall2.zrd": {"96f80d83":[5,58]},
      "reg_wall3.zrd": {"fbba8f2c":[5,58]},
      "reg_westlake1.zrd": {"7d344cd0":[5,58]},
      "reg_westlake2.zrd": {"d07960d4":[5,58]},
      "reg_minefield.zrd": {"f54b0790":[5,58],"75cc7ecc":[7,60],"f7f9fd6d":[16,69]},
      "net_07.zrd": {"85005198":[28,81],"8fc70028":[5,58],"d87a1324":[6,59],"bd5a9c0c":[11,64],"1ea33b33":[12,65],"20d4f364":[14,67],"ac123569":[15,68],"f7d10928":[16,69],"b5f39d59":[17,70],"8828c556":[24,77],"bbc4d686":[25,78],"ebf71b7f":[27,80],"e7268752":[29,82],"6e2e9f22":[33,88],"77875bc6":[34,89],"0f0eb918":[44,99],"6c48ef2c":[97],"05372aea":[98]},
      "net_08.zrd": {"1931fb0c":[5,58],"c773101b":[11,13,64,66],"002248e9":[12,65],"a234549b":[14,67],"64d5357f":[15,68],"5af8d2f5":[16,69],"d9d1e6c3":[17,70],"1c448c71":[24,77],"bec27269":[25,78],"6a304d23":[28,81],"353b73fb":[29,82],"1c074028":[33,88],"8ac756f1":[34,89],"3e4fbcb3":[36,91],"a552f7d9":[44,98,99],"77e3d281":[97]},
      "reg_n7move.zrd": {"48561bbe":[5,58]},
      "reg_n8go.zrd": {"00ebd89f":[5,58]},
      "reg_barracks.zrd": {"39f96e88":[5,58]},
      "reg_inside_c1m3.zrd": {"704b51de":[6,59],"bdb141a4":[9,62]},
      "reg_outside_c1m3.zrd": {"736c185e":[6,59],"e2def42d":[9,62]},
      "reg_reach_charlie.zrd": {"862c962f":[6,59]},
      "reg_cross_river.zrd": {"6a8c5150":[6,59]},
      "reg_firefly_retreat2.zrd": {"f2d1b2a6":[6,59]},
      "reg_strider_down.zrd": {"a735f487":[6,59]},
      "reg_strider_overhill.zrd": {"888cf2e1":[6,59]},
      "reg_blackhawk_waits.zrd": {"7c9dd4ad":[7,60]},
      "reg_dominic_waits1.zrd": {"c2a3e1dd":[7,60]},
      "reg_dominic_waits2.zrd": {"09954178":[7,60]},
      "reg_greenhouse.zrd": {"15706764":[7,60]},
      "reg_orion_go.zrd": {"62a70897":[7,60]},
      "reg_second_wave_retreat.zrd": {"585084d6":[7,60]},
      "reg_inside_c1m4.zrd": {"f56e05a1":[7,60]},
      "reg_m4bridge_cross.zrd": {"6d01a9da":[7,60]},
      "reg_outside_c1m4.zrd": {"7bfc70e9":[7,60]},
      "reg_inside_mp1c1.zrd": {"914c1205":[8,61]},
      "reg_outside_mp1c1.zrd": {"f7c8d31b":[8,61]},
      "reg_inside_mp2c1.zrd": {"f459cf92":[9,62]},
      "reg_outside_mp2c1.zrd": {"5f947af8":[9,62]},
      "start_single_c2.zrd": {"c08e2d50":[10,63]},
      "reg_ionet_c2.zrd": {"a5abb66d":[10,63]},
      "start_multi_c2.zrd": {"67e02f22":[10],"6924300d":[63]},
      "apartments.zrd": {"5aeee5a5":[10,63]},
      "barrel.zrd": {"83979f92":[10,63]},
      "boatblast.zrd": {"86b066b9":[10,63]},
      "boilelev.zrd": {"fe319906":[10,63]},
      "boiler.zrd": {"d9078835":[10,63]},
      "bridgereflect.zrd": {"6e31b28d":[10,63]},
      "c2_cabins.zrd": {"0d72aff8":[10,63]},
      "canyon_bridge.zrd": {"a5cbae27":[10,63]},
      "factory_mechs.zrd": {"493090fe":[10,63]},
      "factory_robot.zrd": {"fd260057":[10,63]},
      "fogchange.zrd": {"17e00585":[10,63],"c7a815e5":[41,96]},
      "foggate.zrd": {"ad7d749b":[10,63],"88e17de7":[41,96]},
      "highway.zrd": {"4af79bb8":[10,63]},
      "hotel.zrd": {"66533bd5":[10,63]},
      "m1debris.zrd": {"3bbafd39":[10,63]},
      "m1shaftdown.zrd": {"d32ddfbd":[10,63]},
      "m3dock.zrd": {"76b3d86c":[10,63]},
      "mine.zrd": {"2a0de85f":[10,63]},
      "minepit.zrd": {"aed52fc4":[10,63]},
      "mudcity.zrd": {"cf1f613c":[10,63]},
      "noruff.zrd": {"9684858d":[10,63]},
      "outpost.zrd": {"dc9971bd":[10,63]},
      "rockslide.zrd": {"66a3c5d4":[10,63]},
      "spikes.zrd": {"e8b164c9":[10,63]},
      "trees.zrd": {"86b973b0":[10,63],"7c5a41c3":[32,87]},
      "tunnelrocks.zrd": {"cc60b420":[10,63]},
      "ventfans.zrd": {"db29a7e1":[10,63]},
      "z5exit.zrd": {"ee5a8cb0":[10,63]},
      "factory.zrd": {"8bcf888a":[10,63]},
      "c2_fshdock.zrd": {"229874ab":[10,63]},
      "farmbld.zrd": {"048c0a01":[10,63]},
      "c2_vbridge.zrd": {"b3495f72":[10,63]},
      "m3trashdump.zrd": {"b7c219e4":[10,63]},
      "envlights.zrd": {"25d5d9a0":[10,63],"450d6a86":[20,73],"db4569e1":[46,101],"0a440e2b":[53]},
      "m3shanty.zrd": {"faedc889":[10,63]},
      "stump.zrd": {"03ce63e7":[10,63]},
      "factory_lights.zrd": {"1cd0423b":[10,63]},
      "spotlights.zrd": {"4fb44021":[10,63]},
      "chopper.zrd": {"6f5a8896":[10,63],"95ed3c9b":[20,73],"34659e5d":[32,87],"72caf53e":[41,96]},
      "z5tubes.zrd": {"16c15340":[10,63]},
      "reg_enemy_08_retreat.zrd": {"23c83b98":[11,64]},
      "reg_inside_ia2.zrd": {"5642d343":[11,12,13,64,65,66]},
      "reg_outside_ia2.zrd": {"606d60f0":[11,12,13,64,65,66]},
      "reg_enemy_01_retreat.zrd": {"1dcc1bcd":[12,65]},
      "reg_enemy_06_retreat.zrd": {"5964d942":[12,65]},
      "reg_in_base.zrd": {"38fd0fb4":[12,65],"6542d5db":[34,35,89,90]},
      "reg_other_side.zrd": {"043dc077":[12,65]},
      "net_09.zrd": {"f85a1d3c":[14,67],"4df69457":[15,68],"86ab008b":[16,69],"c729ee80":[17,70],"a4961d99":[24,77],"37a0162d":[25,78],"ea4cb837":[28,81],"f12715a2":[29,82],"44d7aef3":[33,88],"ab6098d7":[34,89],"785915b3":[36,91],"0855ae17":[42],"26e3e487":[44,98,99],"d89a67f5":[97]},
      "reg_inside_c2m1.zrd": {"7aeeb8c2":[14,18,67,71]},
      "reg_outside_c2m1.zrd": {"8d1c3189":[14,18,67,71]},
      "reg_c2m1dialogue16.zrd": {"03582914":[14,67]},
      "reg_c2m1dialogue8a.zrd": {"812f7358":[14,67]},
      "reg_c2m1dialogue8b.zrd": {"0db69c2f":[14,67]},
      "reg_c2m1dialogue8c.zrd": {"f16e404b":[14,67]},
      "reg_c2m1dialogue9.zrd": {"6202c21a":[14,67]},
      "net_11.zrd": {"ee6802f7":[14,67],"4a17bb2d":[15,68],"834ae406":[16,69],"8ff3c3d4":[28,81],"d15d5fc4":[29,82],"b79120c8":[33,88],"ae5b7545":[42,97],"ba0ffd6b":[44,98,99]},
      "reg_op_baker.zrd": {"25bcc801":[14,67]},
      "reg_attack_moves_up.zrd": {"4dc7e3f0":[14,67]},
      "reg_dam_line.zrd": {"55d9ece9":[14,67]},
      "reg_elemental_ready.zrd": {"ce8d4109":[14,67]},
      "reg_hill.zrd": {"dfd820ab":[14,67]},
      "reg_near_island.zrd": {"00d88140":[14,67]},
      "reg_1to2.zrd": {"087e0185":[15,68]},
      "reg_1to3.zrd": {"de113954":[15,68]},
      "reg_2to1.zrd": {"92289347":[15,68]},
      "reg_2to3.zrd": {"ba16d225":[15,68]},
      "reg_convoy.zrd": {"ab96248e":[15,68]},
      "reg_m2n2defend.zrd": {"5ae5e0d7":[15,68]},
      "reg_m2n2end.zrd": {"8c2fb441":[15,68]},
      "reg_m2n2lastchamber.zrd": {"bd4fc521":[15,68]},
      "reg_m2n3defend.zrd": {"fbbceac2":[15,68]},
      "reg_m2n3ledge1.zrd": {"201ace96":[15,68]},
      "reg_m2n3ledge2.zrd": {"94889a52":[15,68]},
      "reg_m2n3right.zrd": {"27b773fd":[15,68]},
      "reg_m2n5attack.zrd": {"2993811c":[15,68]},
      "reg_m2n5go.zrd": {"575b377f":[15,68],"f083ed02":[25,78]},
      "reg_m2n8elemental.zrd": {"7bfb4edf":[15,68]},
      "reg_last_mech_on.zrd": {"0666271a":[15,68]},
      "reg_gas.zrd": {"0eda4cfb":[15,68]},
      "net_10.zrd": {"426a4949":[15,68],"70b86c4e":[16,69],"a97a0588":[28,81],"ad855a07":[29,82],"2923f817":[33,88],"eb5da200":[42,97],"74e87b8a":[44,99],"0c15c99b":[98]},
      "net_12.zrd": {"22306257":[44,99],"1b81e741":[15,68],"8428a37e":[16,69],"be2c2948":[28,81],"a4183bd6":[33,88],"b4b28bf9":[38,93],"63ce1893":[42,97],"2526b60f":[98]},
      "reg_ionet.zrd": {"891b325b":[15,68],"3823209c":[17,70]},
      "reg_shadowcat_02_wakes.zrd": {"a9972eeb":[15,68]},
      "net_13.zrd": {"f7936e0a":[16,69],"e2ae429b":[28,81],"c607135b":[33,88],"ac7fd26d":[36,91],"3a26d8d3":[42,97],"d70d0d3b":[44,99],"888a746a":[98]},
      "net_16.zrd": {"f28dcc84":[16,69],"51fd748d":[37,92],"84960a7f":[42,97],"e7b3456e":[44,98,99]},
      "net_17.zrd": {"815f4ce9":[16,69],"8b5dda35":[37,92],"edcb3c07":[42,97],"6c3c7f05":[44,98,99]},
      "reg_inside_c2m3.zrd": {"4e3faa50":[16,19,69,72]},
      "reg_outside_c2m3.zrd": {"1f4b9d1a":[16,19,69,72]},
      "reg_01.zrd": {"d510e419":[16,69]},
      "reg_mine_approach.zrd": {"a4b698fb":[16,69]},
      "reg_inside2_c2m3.zrd": {"ea7a7831":[16,19,69,72]},
      "reg_outside2_c2m3.zrd": {"6b035d04":[16,19,69,72]},
      "reg_02.zrd": {"a77096c5":[16,69]},
      "reg_03.zrd": {"d00274be":[16,69]},
      "reg_04.zrd": {"e1cef51c":[16,69]},
      "reg_05.zrd": {"f15dcc93":[16,69]},
      "reg_tunnel_area.zrd": {"fe8a8f80":[16,69]},
      "reg_inside1_c2m4.zrd": {"4088df18":[17,70]},
      "reg_inside2_c2m4.zrd": {"58c116fa":[17,70]},
      "reg_m4n2go.zrd": {"183ac329":[17,70]},
      "reg_m4n2retreat.zrd": {"91bcb75d":[17,70]},
      "reg_m4n4go.zrd": {"2ac18a71":[17,70]},
      "reg_m4n4jump1.zrd": {"35c5942c":[17,70]},
      "reg_m4n4jump2.zrd": {"8587c245":[17,70]},
      "reg_m4n5go.zrd": {"3282d087":[17,70]},
      "reg_m4n6power.zrd": {"b5d2ecc1":[17,70]},
      "reg_outside1_c2m4.zrd": {"00801388":[17,70]},
      "reg_outside2_c2m4.zrd": {"b4fd9edb":[17,70]},
      "reg_c2m4dialogue10.zrd": {"d5193d8d":[17,70]},
      "reg_c2m4dialogue11.zrd": {"4797b89e":[17,70]},
      "reg_c2m4dialogue15.zrd": {"6a63cf09":[17,70]},
      "reg_c2m4dialogue16.zrd": {"23d8c018":[17,70]},
      "reg_c2m4dialogue3.zrd": {"78198126":[17,70]},
      "reg_c2m4dialogue4.zrd": {"014edaba":[17,70]},
      "reg_c2m4dialogue9.zrd": {"efb81a97":[17,70]},
      "reg_inside_mp1c2.zrd": {"9e0e1d56":[18,71]},
      "reg_outside_mp1c2.zrd": {"453e829d":[18,71]},
      "reg_ionet_c3.zrd": {"2155f9f4":[20,73]},
      "start_multi_c3.zrd": {"e6c536b4":[20,73]},
      "start_single_c3.zrd": {"54dba405":[20,73]},
      "waynet_5.zrd": {"7948e3ff":[20,73],"2a57f094":[41,96],"8afa0767":[46,101]},
      "waynet_6.zrd": {"a449ad11":[20,73],"6fb6ec40":[41,96]},
      "c3_corebld.zrd": {"d2777485":[20,73]},
      "c3_trees.zrd": {"6740d86b":[20,73]},
      "cityextras.zrd": {"87fb6c9c":[20,73]},
      "dropcrash.zrd": {"81b2ec2f":[20,73]},
      "holoimages.zrd": {"7930359d":[20,73]},
      "lasertower.zrd": {"86c73cda":[20,32,73,87]},
      "m1build.zrd": {"7b7a8a8d":[20,73]},
      "m1stoneh.zrd": {"236bed83":[20,73]},
      "m1wallruins.zrd": {"8bf7815a":[20,73]},
      "m2wall.zrd": {"2f23feff":[20,73]},
      "m2wedge.zrd": {"f9b4dd54":[20,73]},
      "m3clst.zrd": {"940ddcd9":[20,73]},
      "m3dome.zrd": {"bcf7d100":[20,73]},
      "m4bridges.zrd": {"d8ee62e2":[20,73]},
      "m4factory.zrd": {"e71293f4":[20,73]},
      "m4outpost.zrd": {"7060323f":[20,73]},
      "m5gate.zrd": {"460ce7d7":[20,73]},
      "m6fortress.zrd": {"f96a15cb":[20,73]},
      "m6spaceport.zrd": {"9c9143f0":[20,73]},
      "reg_1.zrd": {"5d0d4e88":[21,74]},
      "reg_2.zrd": {"445123e3":[21,74]},
      "reg_3.zrd": {"39e8e7d7":[21,74]},
      "reg_4.zrd": {"96d76b3f":[21,74]},
      "reg_5.zrd": {"a4ab74d7":[21,74]},
      "reg_6.zrd": {"f8cf84bc":[21,74]},
      "reg_7.zrd": {"609d8cfd":[21,74]},
      "reg_allies.zrd": {"1951e691":[21,74]},
      "reg_inside_c3m3.zrd": {"8278e0f4":[21,26,30,74,83],"ecfd2ce3":[79]},
      "reg_outside_c3m3.zrd": {"fbb81988":[21,26,30,74,83],"9fdc2da1":[79]},
      "reg_p3.zrd": {"595a96ec":[21,74]},
      "reg_start.zrd": {"50d5b6bc":[21,74]},
      "reg_inside_ia3.zrd": {"ce869b90":[22,23,75,76]},
      "reg_outside_ia3.zrd": {"20ab1a00":[22,23,75,76]},
      "reg_inside_c3m1.zrd": {"9b6bd625":[24,77]},
      "reg_m1n4attack.zrd": {"2c007a96":[24,77]},
      "reg_m1n4retreat.zrd": {"8229215a":[24,77]},
      "reg_m1n4tovillage1.zrd": {"b3c483b5":[24,77]},
      "reg_m1n4tovillage2.zrd": {"ec268e5c":[24,77]},
      "reg_m1n6sect1.zrd": {"b022d54a":[24,77]},
      "reg_m1n6sect2.zrd": {"b0012f10":[24,77]},
      "reg_m1n6sect3.zrd": {"f17cab70":[24,77]},
      "reg_m1n6sect4.zrd": {"857bc9d1":[24,77]},
      "reg_m1n7go1.zrd": {"00643b0d":[24,77]},
      "reg_m1n7go2.zrd": {"3ed34e24":[24,77]},
      "reg_m1n7ruin.zrd": {"da90274a":[24,77]},
      "reg_madcat.zrd": {"12c38155":[24,77]},
      "reg_outside_c3m1.zrd": {"77dd79ce":[24,77]},
      "reg_inside_c3m2.zrd": {"ccfd86bc":[25,78]},
      "reg_m2n3go1.zrd": {"a5b150a7":[25,78]},
      "reg_m2n3go2.zrd": {"07045522":[25,78]},
      "reg_m2n3retreat.zrd": {"343ef384":[25,78]},
      "reg_m2n3wall.zrd": {"060e0b1c":[25,78]},
      "reg_m2n6go.zrd": {"495aa3e0":[25,78]},
      "reg_outside_c3m2.zrd": {"7846d5d6":[25,78]},
      "reg_down_circle.zrd": {"26807b20":[25,78]},
      "reg_up_circle.zrd": {"a640353d":[25,78]},
      "reg_ambush1.zrd": {"a11eb3d8":[26,79]},
      "reg_ambush2.zrd": {"05585eac":[26,79]},
      "reg_m3n3blackhawkgo.zrd": {"e1c16b9d":[26,79]},
      "reg_m3n3valley1.zrd": {"81012444":[26,79]},
      "reg_m3n3valley2.zrd": {"c1e6ae15":[26,79]},
      "reg_m3n3valley3.zrd": {"00ee8908":[26,79]},
      "reg_m3n4go.zrd": {"c4203b30":[26,79]},
      "reg_before_fact01.zrd": {"078263a2":[27,80]},
      "reg_behind_fact01.zrd": {"329fcb2a":[27,80]},
      "reg_factories.zrd": {"96907299":[27,80]},
      "reg_inside_c3m4.zrd": {"9f1ba9e6":[27,31,80,84]},
      "reg_m4n2opening.zrd": {"3bfda63c":[27,80]},
      "reg_m4n2retreat1.zrd": {"411ef231":[27,80]},
      "reg_m4n2retreat2.zrd": {"0df61841":[27,80]},
      "reg_m4n2river.zrd": {"69c9e04f":[27,80]},
      "reg_m4n5vulturego.zrd": {"1aa0f4c3":[27,80]},
      "reg_m4n6go.zrd": {"4113cea5":[27,80]},
      "reg_outside_c3m4.zrd": {"bb7a1acc":[27,31,80,84]},
      "reg_inside_c3m5.zrd": {"b544a23d":[28,81]},
      "reg_m5n2attack.zrd": {"ede2493f":[28,81]},
      "reg_m5n2go.zrd": {"f07ed34c":[28,81]},
      "reg_m5n2leave.zrd": {"fc5e18ca":[28,81]},
      "reg_m5n2overriver.zrd": {"af46f1c2":[28,81]},
      "reg_m5n2retreat.zrd": {"46b104cb":[28,81]},
      "reg_m5n2retreat2.zrd": {"99dc4adf":[28,81]},
      "reg_outside_c3m5.zrd": {"a56d3988":[28,81]},
      "reg_urban.zrd": {"9237dd6f":[28,81]},
      "reg_2b.zrd": {"b88dfc8d":[29,82]},
      "reg_2c.zrd": {"d067d3f6":[29,82]},
      "reg_2d.zrd": {"7d97d6a1":[29,82]},
      "reg_2e.zrd": {"657f8287":[29,82]},
      "reg_6a.zrd": {"85b5d595":[29,82]},
      "reg_9a.zrd": {"e2ad2fa9":[29,82]},
      "reg_epowerup.zrd": {"ee01be91":[29,82]},
      "reg_inside_c3m6.zrd": {"821facfc":[29,82]},
      "reg_m6east1.zrd": {"96dc3bdd":[29,82]},
      "reg_m6east2.zrd": {"4b5509b3":[29,82]},
      "reg_m6nova.zrd": {"0e302c2a":[29,82]},
      "reg_m6sporte.zrd": {"1418b8d0":[29,82]},
      "reg_m6sportn.zrd": {"49ee68b7":[29,82]},
      "reg_m6sports.zrd": {"0920e4a9":[29,82]},
      "reg_m6westend.zrd": {"75d7fc53":[29,82]},
      "reg_outside_c3m6.zrd": {"fbb0d3a5":[29,82]},
      "reg_strikergo.zrd": {"5afb6cd5":[29,82]},
      "reg_inside_mp1c3.zrd": {"e28380f3":[30,83]},
      "reg_outside_mp1c3.zrd": {"e6ccba59":[30,83]},
      "reg_inside_mp2c3.zrd": {"6f23cf88":[31,84]},
      "reg_outside_mp2c3.zrd": {"012c9673":[31,84]},
      "start_single_c4.zrd": {"dc45a942":[32,87]},
      "reg_ionet_c4.zrd": {"8fe3bb0d":[32,87]},
      "start_multi_c4.zrd": {"dc139786":[32,87]},
      "c4_bm1dock.zrd": {"63132400":[32,87]},
      "brgfalls.zrd": {"f0282dbf":[32,87]},
      "litening.zrd": {"a2456c88":[32,87],"a9a32685":[46,101]},
      "brgclan.zrd": {"7f1e1587":[32,87]},
      "chateau.zrd": {"a44899bf":[32,87]},
      "m1station.zrd": {"2488ac61":[32,87]},
      "c4carve.zrd": {"9a9eb28b":[32,87]},
      "m4runway.zrd": {"c5fa843e":[32,87]},
      "command_ctr.zrd": {"7d215c19":[32,87]},
      "gorgebrg.zrd": {"1b22b814":[32,87]},
      "m2village.zrd": {"19c40170":[32,87]},
      "hwydrop.zrd": {"0d946dc3":[32,87]},
      "traindest.zrd": {"bf71577e":[32,87]},
      "supply.zrd": {"db74d3a1":[32,87]},
      "boats.zrd": {"034b84ac":[32,87]},
      "commtower.zrd": {"87d07b8e":[32,87]},
      "tires.zrd": {"7193ff48":[32,87]},
      "truck01.zrd": {"f6b7ec54":[32,87]},
      "m1village.zrd": {"9e5bb6c1":[32,87]},
      "brglake.zrd": {"20b17dc6":[32,87]},
      "net_14.zrd": {"8dde2224":[33,88],"99c3d68c":[42,97],"472f1d9a":[44,99],"9655c7a7":[69],"372e572f":[98]},
      "reg_upriver.zrd": {"b053a00f":[33,88]},
      "reg_village.zrd": {"2afe4ef9":[33,88]},
      "reg_inside_ia4.zrd": {"f0616a1d":[33,34,35,88,89,90]},
      "reg_outside_ia4.zrd": {"7a3448d3":[33,34,35,88,89,90]},
      "reg_backside.zrd": {"1da246dd":[34,89]},
      "reg_n2retreat.zrd": {"589e08fc":[34,89]},
      "reg_inside_c4m1.zrd": {"f4675324":[36,91],"8caeb3c9":[39,94]},
      "reg_outside_c4m1.zrd": {"38e8652b":[36,91],"64ac694f":[39,94]},
      "reg_minetown.zrd": {"ff9a51ee":[36,91]},
      "reg_inside_c4m2.zrd": {"6db6bfe3":[37,92]},
      "reg_outside_c4m2.zrd": {"659a9b5c":[37,92]},
      "net_15.zrd": {"99d40883":[37,92],"0b3f85b3":[42,97],"6c02f982":[44,98,99]},
      "net_18.zrd": {"12aea6b0":[37,92],"769cba12":[42,97],"58631ec3":[44,98,99]},
      "net_19.zrd": {"5e767fdf":[37,92],"6e4c0f29":[38,93],"379c56d7":[42,97],"8de1566a":[44,98,99]},
      "net_20.zrd": {"4132f5f1":[37,92],"714c1fef":[38,93],"54e57c1a":[42,97],"c79573ce":[98]},
      "reg_advance.zrd": {"ea6f6b53":[37,92]},
      "reg_inside_c4m3.zrd": {"e7ebd4c1":[38,93],"ff6b84b7":[40,95]},
      "reg_outside_c4m3.zrd": {"43ed3591":[38,93],"ca568ad6":[40,95]},
      "reg_ig4302.zrd": {"e9fe7aa7":[38,93]},
      "reg_ig4303.zrd": {"d31b608d":[38,93]},
      "net_21.zrd": {"16f8f376":[38,93]},
      "net_22.zrd": {"ca7a7226":[38,93]},
      "net_23.zrd": {"92cfa9a9":[38,93]},
      "net_24.zrd": {"d9b8c928":[38,93]},
      "net_25.zrd": {"85041f61":[38,93]},
      "net_26.zrd": {"99745588":[38,93]},
      "reg_inside_mp1c4.zrd": {"1c63ba3b":[39,94]},
      "reg_outside_mp1c4.zrd": {"e5b00718":[39,94]},
      "start_single_c4b.zrd": {"46463f71":[41,96]},
      "reg_ionet_c4b.zrd": {"456ad120":[41,96]},
      "start_multi_c4b.zrd": {"8a5185ff":[41,96]},
      "warehouse.zrd": {"c80ee918":[41,96]},
      "comet.zrd": {"763585b9":[41,96]},
      "dometurr.zrd": {"0ddf2ad2":[41,96]},
      "lavaroom.zrd": {"ee525fd5":[41,96]},
      "batch_bdgs.zrd": {"d9c56ec5":[41,96]},
      "m6gate.zrd": {"1fa04d92":[41,96]},
      "m6elev.zrd": {"255fd981":[41,96]},
      "m7runway.zrd": {"de7bdfe3":[41,96]},
      "iceberg.zrd": {"435e218e":[41,96]},
      "hanger.zrd": {"4fc979f5":[41,96]},
      "mark7.zrd": {"47f96460":[41,96]},
      "m7puffs.zrd": {"09aded3c":[41,96]},
      "domegen.zrd": {"6146dc87":[41,96]},
      "reg_base_interior.zrd": {"963d0237":[42,97,98]},
      "reg_inside_c4bm5.zrd": {"ea9e75c8":[42,97],"205b600b":[98]},
      "reg_outside_c4bm5.zrd": {"6402489a":[42,97],"95c7798f":[98]},
      "reg_warehouse.zrd": {"c1d91547":[42,97,98]},
      "reg_inside_c4m5.zrd": {"695dd1ad":[43,98]},
      "reg_outside_c4m5.zrd": {"3608df01":[43,98]},
      "reg_inside_c4bm6.zrd": {"35cb8661":[44,98,99]},
      "reg_lava.zrd": {"26cb7edb":[44,98,99]},
      "reg_outside_c4bm6.zrd": {"a0e0ee1c":[44,98,99]},
      "reg_behind_cover.zrd": {"84654cb3":[44,99]},
      "reg_inside_c4bm7.zrd": {"748b8442":[44,99]},
      "reg_outside_c4bm7.zrd": {"d415c208":[44,99]},
      "briefing.zrd": {"81e31903":[45],"11f5e4de":[100]},
      "camera.zrd": {"98e74876":[45,100]},
      "commonAnim.zrd": {"767e548a":[45,100]},
      "dialog.zrd": {"9e94578d":[45],"f1c9d66f":[100]},
      "effects.zrd": {"ece97332":[45,100]},
      "fmv.zrd": {"4579453b":[45,100]},
      "fonts.zrd": {"44737ea4":[45,100]},
      "hud.zrd": {"5aaabb97":[45],"b0bbfe74":[100]},
      "mechs.zrd": {"75f90a91":[45,100]},
      "player.zrd": {"d258444f":[45,100]},
      "soils.zrd": {"680cf388":[45,100]},
      "sounds.zrd": {"8a124150":[45],"cedcccd7":[100]},
      "vehicle.zrd": {"6a8fb2c5":[45,100]},
      "weapons.zrd": {"2afb605d":[45],"4b365042":[100]},
      "dlgPause.zrd": {"9c4747fd":[45,100]},
      "aiTurrets.zrd": {"95ec4833":[45,100]},
      "mechlib.zrd": {"df92a1f2":[45,100]},
      "dlgWeapon.zrd": {"770aac4a":[45,100]},
      "dlgMechLab.zrd": {"6db79519":[45,100]},
      "maps.zrd": {"446d1b01":[45,100]},
      "dlgSalvage.zrd": {"8bb0d7a2":[45,100]},
      "equipment.zrd": {"a11fe8b0":[45,100]},
      "dlgWin.zrd": {"0ab29614":[45,100]},
      "dlgMessage.zrd": {"e6d2ba9e":[45,100]},
      "dlgMechLabII.zrd": {"937ec7ba":[45,100]},
      "intensity.zrd": {"f2629c43":[45,100]},
      "detail.zrd": {"607856c9":[45,100]},
      "dlgOptions.zrd": {"c39f78ae":[45,100]},
      "mechLibDemo.zrd": {"30dec562":[45,100]},
      "dlgCredits.zrd": {"7a7f0f45":[45,100]},
      "bulldog.zrd": {"25664c91":[45,100]},
      "harasser.zrd": {"4b5972f5":[45,100]},
      "mobmissle.zrd": {"f97dbee3":[45,100]},
      "striker.zrd": {"ba600cfe":[45,100]},
      "tredtruck.zrd": {"85c986b7":[45,100]},
      "turret.zrd": {"15b2a3be":[45,100]},
      "apc.zrd": {"b39e3cc0":[45,100]},
      "mobhq_destroy.zrd": {"49de1e90":[45,100]},
      "mover.zrd": {"c3d77294":[45,100]},
      "mfbeffects.zrd": {"da22ad06":[45,100]},
      "dust_fly.zrd": {"94262ce5":[45,100]},
      "ex_demo.zrd": {"e0f58e2e":[45,100]},
      "ex_demol.zrd": {"6a1b6d0a":[45,100]},
      "ex_demom.zrd": {"754dff62":[45,100]},
      "ex_demos.zrd": {"2a69dce1":[45,100]},
      "expstn01.zrd": {"3fb1bb6d":[45,100]},
      "expstn02.zrd": {"3329f099":[45,100]},
      "expstn03.zrd": {"dc658a4e":[45,100]},
      "flyparts.zrd": {"9f2b235c":[45,100]},
      "critical_hit.zrd": {"18981502":[45,100]},
      "exp_flash.zrd": {"46aae263":[45,100]},
      "starburst.zrd": {"a4b18636":[45,100]},
      "dust_puff.zrd": {"55b68958":[45,100]},
      "droplets.zrd": {"b4bb6214":[45,100]},
      "ric_yellow.zrd": {"e87802b4":[45,100]},
      "shockwave.zrd": {"39e3953f":[45,100]},
      "sizzle.zrd": {"f19bc7c4":[45,100]},
      "corrosion_light.zrd": {"797f6cc5":[45,100]},
      "smoke_trails.zrd": {"5c317d52":[45,100]},
      "smokebillow.zrd": {"e9559f14":[45,100]},
      "smokeblk.zrd": {"b462ae29":[45,100]},
      "smokewht.zrd": {"30b131ef":[45,100]},
      "spark_part.zrd": {"09911aa4":[45,100]},
      "sparkpuff.zrd": {"0c17ae6a":[45,100]},
      "splash1.zrd": {"31813518":[45,100]},
      "splash_big.zrd": {"04d4b7f4":[45,100]},
      "standard_exp.zrd": {"d1708497":[45,100]},
      "xplflare.zrd": {"3964fedf":[45,100]},
      "nukem.zrd": {"259d3093":[45,100]},
      "jump_smoke.zrd": {"594d652b":[45,100]},
      "ripples.zrd": {"0d8d41fa":[45,100]},
      "fire_f.zrd": {"4dec080d":[45,100]},
      "flame_ball.zrd": {"f01bacaa":[45,100]},
      "waypoint.zrd": {"a76e0b16":[45,100]},
      "big_dust.zrd": {"04ab2e28":[45,100]},
      "pockmarks.zrd": {"7dad085f":[45,100]},
      "bodyparts.zrd": {"83cb9826":[45,100]},
      "steam.zrd": {"ec6c6237":[45,100]},
      "rocket_puff.zrd": {"9b6adad3":[45,100]},
      "light_effects.zrd": {"e0444b33":[45,100]},
      "light_flicker.zrd": {"d046e876":[45,100]},
      "anim_annihilator.zrd": {"9588f1bd":[45,100]},
      "anim_avatar.zrd": {"a45bb6e1":[45,100]},
      "anim_blackhawk.zrd": {"b920a2f0":[45,100]},
      "anim_bushwacker.zrd": {"a8e98cf7":[45,100]},
      "anim_elemental.zrd": {"587c3731":[45,100]},
      "anim_madcat.zrd": {"9bf9eba0":[45,100]},
      "anim_orion.zrd": {"aece7701":[45,100]},
      "anim_owens.zrd": {"4e69b278":[45,100]},
      "anim_shadowcat.zrd": {"038b99bf":[45,100]},
      "anim_strider.zrd": {"903f5753":[45,100]},
      "anim_sunder.zrd": {"9ee51d7c":[45,100]},
      "anim_thor.zrd": {"1a29d76c":[45,100]},
      "anim_vulture.zrd": {"8e13e876":[45,100]},
      "destroy_larm.zrd": {"1328d660":[45,100]},
      "dfn_daishi.zrd": {"3965f47f":[45],"b3ebdad2":[100]},
      "destroy_lthigh.zrd": {"80c042cb":[45,100]},
      "destroy_rarm.zrd": {"0390f2b5":[45,100]},
      "dfn_bushwacker.zrd": {"e3c5d994":[45],"3a17fcf3":[100]},
      "destroy_rthigh.zrd": {"a2bc0cdd":[45,100]},
      "dfn_annihilator.zrd": {"4a96f961":[45],"3cf3f59f":[100]},
      "dfn_avatar.zrd": {"42299156":[100],"2d3c8dfb":[45]},
      "dfn_blackhawk.zrd": {"6ce568a7":[45],"286b873e":[100]},
      "dfn_cauldron.zrd": {"79ecdffc":[45],"40b8af46":[100]},
      "dfn_champion.zrd": {"a9e20a83":[45],"969c9fb7":[100]},
      "dfn_elemental.zrd": {"b761717c":[45,100]},
      "dfn_madcat.zrd": {"e692efd4":[45],"6a614f06":[100]},
      "dfn_orion.zrd": {"d8bbed1e":[45],"cb873229":[100]},
      "dfn_owens.zrd": {"8037c963":[45],"856926ea":[100]},
      "dfn_shadowcat.zrd": {"22e08a37":[45],"6bc407a5":[100]},
      "dfn_strider.zrd": {"26dfd3b0":[45],"f64ed182":[100]},
      "dfn_sunder.zrd": {"e898afe2":[45],"7fa583a6":[100]},
      "dfn_thor.zrd": {"e7f8d643":[45],"d796356f":[100]},
      "dfn_vulture.zrd": {"f305eba3":[45],"6c4bbeb0":[100]},
      "eject.zrd": {"1adce6dd":[45,100]},
      "mech_destroy_ger.zrd": {"3476eee4":[45,100]},
      "anim_puma.zrd": {"631ee405":[45,100]},
      "dfn_puma.zrd": {"2d8335a5":[45],"e2b8af0e":[100]},
      "jump.zrd": {"c9e72e2e":[45,100]},
      "anim_cauldron.zrd": {"9e9c3570":[45,100]},
      "anim_champion.zrd": {"ff4214d7":[45,100]},
      "anim_firefly.zrd": {"100aa7e4":[45,100]},
      "dfn_firefly.zrd": {"fc43b457":[45,100]},
      "dfn_supernova.zrd": {"dada7ba1":[45],"e40c2880":[100]},
      "anim_daishi.zrd": {"72980f96":[45,100]},
      "anim_supernova.zrd": {"9d5dfd89":[45,100]},
      "mech_destroy.zrd": {"53e99603":[45,100]},
      "mech_disable.zrd": {"2730e782":[45,100]},
      "detach_larm.zrd": {"1c61b795":[45,100]},
      "detach_lthigh.zrd": {"7457d328":[45,100]},
      "detach_rarm.zrd": {"de1e751b":[45,100]},
      "detach_rthigh.zrd": {"6bc08fee":[45,100]},
      "mech_cpit_effects.zrd": {"f11aa675":[45,100]},
      "mech_fall.zrd": {"e3cfec56":[45,100]},
      "mechwake.zrd": {"30ab4f32":[45,100]},
      "ams_mzl.zrd": {"5406f445":[45,100]},
      "flamer.zrd": {"6182cf23":[45,100]},
      "gauss_mzl.zrd": {"b09e1dc8":[45,100]},
      "lasr_mzl.zrd": {"a2a473af":[45,100]},
      "lbx_mzl.zrd": {"124c92a4":[45,100]},
      "mac_mzl.zrd": {"370ccb70":[45,100]},
      "ppc_mzl.zrd": {"711553c5":[45,100]},
      "ultra_mzl.zrd": {"b4d354f8":[45,100]},
      "ppc_trail.zrd": {"5e8e2210":[45,100]},
      "miss_launch.zrd": {"c47f53fc":[45,100]},
      "smkbrst.zrd": {"e9433112":[45,100]},
      "flamer_fire.zrd": {"cbb91436":[45,100]},
      "gaus_fire.zrd": {"e60e702d":[45,100]},
      "laser_fire.zrd": {"3d0a6d9c":[45,100]},
      "lbx_fire.zrd": {"f2819bb5":[45,100]},
      "ppc_fire.zrd": {"ee2d85b4":[45,100]},
      "ultra_fire.zrd": {"c207a8c0":[45,100]},
      "impact_ppc_mech.zrd": {"cafd424b":[45,100]},
      "gaus_impact.zrd": {"1e520eac":[45,100]},
      "impact_mgun.zrd": {"1f927fd8":[45,100]},
      "impact_missle.zrd": {"8d9b542c":[45,100]},
      "autocannon.zrd": {"9a421ba0":[45,100]},
      "gaus_trail.zrd": {"1038bfef":[45,100]},
      "laser_impact.zrd": {"211b063a":[45,100]},
      "annihilator_prints.zrd": {"51bce2ef":[45,100]},
      "avatar_prints.zrd": {"56a30228":[45,100]},
      "blackhawk_prints.zrd": {"f0179de2":[45,100]},
      "bushwacker_prints.zrd": {"40c4781b":[45,100]},
      "cauldron_prints.zrd": {"3ec738fd":[45,100]},
      "champion_prints.zrd": {"33c973f9":[45,100]},
      "daishi_prints.zrd": {"4c968e0a":[45,100]},
      "firefly_prints.zrd": {"a2ce3f52":[45,100]},
      "madcat_prints.zrd": {"4b8ed7f7":[45,100]},
      "mechSoilFX.zrd": {"87f60f87":[45],"28697ae7":[100]},
      "orion_prints.zrd": {"98d41a0b":[45,100]},
      "owens_prints.zrd": {"85a3bd64":[45,100]},
      "puma_prints.zrd": {"6dc0c8e0":[45,100]},
      "shadowcat_prints.zrd": {"3268a597":[45,100]},
      "strider_prints.zrd": {"66e2a264":[45,100]},
      "sunder_prints.zrd": {"d5b0e06c":[45,100]},
      "supernova_prints.zrd": {"8523a130":[45,100]},
      "thor_prints.zrd": {"85eee4e6":[45,100]},
      "vulture_prints.zrd": {"ec02188c":[45,100]},
      "ai.zrd": {"e847f0d2":[46,101]},
      "start_single_t1.zrd": {"f3eb6989":[46,101]},
      "reg_ionet_t1.zrd": {"71bf1aff":[46,101]},
      "popup.zrd": {"22aa63f6":[46,101]},
      "training.zrd": {"fd6b7e5c":[46,101]},
      "basestart.zrd": {"d7fcef06":[46,101]},
      "lighthouse.zrd": {"40f636a7":[46,101]},
      "reg_inside_t1m1.zrd": {"3176123c":[48,103]},
      "reg_outside_t1m1.zrd": {"caedc7a3":[48,103]},
      "reg_instruct.zrd": {"6e114cb5":[48,103]},
      "reg_beach.zrd": {"3ba6bf89":[48,103],"c46387f9":[51,106]},
      "reg_inside_t1m2.zrd": {"0717eb5c":[49,104]},
      "reg_outside_t1m2.zrd": {"fc8c3ec3":[49,104]},
      "reg_inside_t1m3.zrd": {"a3e7be43":[50,105]},
      "reg_outside_t1m3.zrd": {"587c6bdc":[50,105]},
      "reg_hillside.zrd": {"5e47dfa0":[50,105]},
      "reg_inside_t1m4.zrd": {"6bd4199c":[51,106]},
      "reg_outside_t1m4.zrd": {"904fcc03":[51,106]},
      "reg_inside_mp1t1.zrd": {"a4674e68":[52,107]},
      "reg_outside_mp1t1.zrd": {"4896dd0e":[52,107]},
      "intro.zrd": {"e023020d":[53]},
      "mobilerepair.zrd": {"59d4b6f6":[63]},
      "reg_inside_mp3c3.zrd": {"e3340022":[85]},
      "reg_outside_mp3c3.zrd": {"2506e9d0":[85]},
      "waynet_mp3.zrd": {"b55f8c05":[85]},
      "mpinfo.zrd": {"fa466236":[85],"7ba43b53":[86]},
      "reg_inside_mp4c3.zrd": {"26898c6c":[86]},
      "reg_outside_mp4c3.zrd": {"986f22a0":[86]},
      "waynet_mp4.zrd": {"44278278":[86]}
    },
    weapons: {
      "Laser_Large": ["2a38e8d8","2a38e8d8"],
      "Laser_Medium": ["8bd95ec5","cd510016"],
      "Laser_Small": ["fe3b4e32","c2dfcb4a"],
      "ERLaser_Large": ["510c9c2a","510c9c2a"],
      "ERLaser_Medium": ["646d75ed","6cf3b4f2"],
      "ERLaser_Small": ["ce81b044","204092bf"],
      "PPC": ["64d50208","9418999d"],
      "ERPPC": ["60c1527a","bb28d180"],
      "Flamer": ["230d53ef","230d53ef"],
      "PulseLaser_Large": ["2ffbd155","2ffbd155"],
      "PulseLaser_Medium": ["c38c9bdb","948f5c14"],
      "PulseLaser_Small": ["e43a7909","24a748bc"],
      "GaussRifle": ["4f1cd90c","4f1cd90c"],
      "lb2xburst": ["1f083b60","8e5ca6e4"],
      "lb5xburst": ["49f4fbc8","6b4aa5f2"],
      "lb10xburst": ["2b793ec6","c1742f88"],
      "lb20xburst": ["21c3b887","7c9d8e21"],
      "LB2XAC": ["a61a0ee8","588ca347"],
      "LB5XAC": ["0f2c9a43","2a7e7050"],
      "LB10XAC": ["ac61c8aa","5975298e"],
      "LB20XAC": ["08775823","e527fdab"],
      "UltraAC2": ["01b7ed07","3d56a982"],
      "UltraAC5": ["358a0089","6746f42c"],
      "UltraAC10": ["a2a232bf","2871b9bd"],
      "UltraAC20": ["3b3e8308","340228ba"],
      "AC2": ["4f2fe7dd","b008f230"],
      "AC5": ["5a2914c3","a4d12682"],
      "AC10": ["457204b0","f68b988e"],
      "AC20": ["a87fbc21","dfdac395"],
      "MGUN": ["c2dc4f2c","c2dc4f2c"],
      "LRM5": ["c861098c","da2dbd0c"],
      "LRM10": ["604bdcff","0880fc7c"],
      "LRM15": ["a462b8c5","42ce2330"],
      "LRM20": ["ff601262","c910bda3"],
      "SRM2": ["4f0710c6","e23fc7ff"],
      "SRM4": ["c2c3dabb","6ffb0d82"],
      "SRM6": ["bb09813e","a6f467f7"],
      "StreakSRM2": ["3921951e","94194227"],
      "StreakSRM4": ["6cc9eef4","1ecc0ca2"],
      "StreakSRM6": ["31f24251","9b800a23"],
      "NARC": ["c0b03ebb","c0b03ebb"],
      "LRM_BG": ["5c57a546","1854154f"],
      "mine_turr": ["f239a06b","f239a06b"],
      "LANDMINE": ["799387f5","799387f5"],
      "NUKE": ["f5e44ad2","f5e44ad2"],
      "GASTANK": ["4d2e4018","4d2e4018"],
      "CAUSECRATER": ["d82e4a16","d82e4a16"],
      "TAG_MISSILE": ["c6ce04fc","c6ce04fc"],
      "TAG": ["53e8338d","53e8338d"]
    },
    turrets: {
      "tur_srm": ["5405f16e","5405f16e"],
      "tur_gauss01": ["255cf538","255cf538"],
      "tur_gauss02": ["e713dede","e713dede"],
      "tur_gauss03": ["10063a43","10063a43"],
      "tur_stk": ["824764fe","824764fe"],
      "tur_lrm": ["db3748f5","db3748f5"],
      "tur_lbx": ["1f44b546","1f44b546"],
      "tur_ult": ["f3358457","f3358457"],
      "tur_las": ["6ee0c835","6ee0c835"],
      "tur_medlas": ["3cf601f9","3cf601f9"],
      "tur_smalas": ["8777a25c","8777a25c"],
      "tur_ams": ["0d91eb66","0d91eb66"],
      "tur_ppc": ["e3de5595","e3de5595"],
      "tur_wallppc01": ["7aa74aaa","7aa74aaa"],
      "tur_wallppc02": ["f383deb6","f383deb6"],
      "tur_boss01": ["6f0462f4","6f0462f4"],
      "tur_boss02": ["d6bca9a5","d6bca9a5"],
      "mineturret": ["e0c52d00","e0c52d00"],
      "triturret": ["ac54dfa5","ac54dfa5"],
      "tur_train": ["d604a766","d604a766"],
      "tur_carve01": ["6452e646","6452e646"],
      "choppr01": ["7afa0b11","7afa0b11"],
      "choppr02": ["4735ea46","4735ea46"],
      "choppr03": ["538f4a8b","538f4a8b"],
      "choppr04": ["3caa28e8","3caa28e8"],
      "choppr05": ["28108825","28108825"],
      "choppr06": ["15df6972","15df6972"]
    },
    dll: {"36cddc12":"1.0","57e6cda1":"1.2"}
  };
  /* STOCK END */

  var TABLE = (function () {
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
    for (var i = 0; i < bytes.length; i++) c = TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    return ('0000000' + ((c ^ 0xffffffff) >>> 0).toString(16)).slice(-8);
  }
  function own(o, k) { return !!o && Object.prototype.hasOwnProperty.call(o, k); }
  function stock() { return STOCK || { places: [], zrd: {}, weapons: {}, turrets: {}, dll: {} }; }

  // unzbd's JSON of a .zrd to reader values: { t: 1 whole, 2 decimal, 3 text, 4 list }; null is an empty list.
  function fromJson(text) {
    var R = Rz(), at = 0, n = text.length;
    if (text.charCodeAt(0) === 0xfeff) at = 1;
    function ws() { while (at < n && ' \t\r\n'.indexOf(text[at]) >= 0) at++; }
    function fail(what) { throw new Error(what + ' at character ' + at); }
    function value() {
      ws();
      var c = text[at];
      if (c === '[') {
        at++; ws();
        var items = [];
        if (text[at] === ']') { at++; return { t: R.LIST, items: items }; }
        for (;;) {
          items.push(value()); ws();
          if (text[at] === ',') { at++; continue; }
          if (text[at] === ']') { at++; return { t: R.LIST, items: items }; }
          fail('expected , or ]');
        }
      }
      if (c === '"') {
        var end = at + 1;
        while (end < n && text[end] !== '"') end += text[end] === '\\' ? 2 : 1;
        var s = JSON.parse(text.slice(at, end + 1));
        at = end + 1;
        return { t: R.STRING, s: s };
      }
      if (text.startsWith('null', at)) { at += 4; return { t: R.LIST, items: [] }; }
      var m = /^-?\d+(\.\d+)?([eE][+-]?\d+)?/.exec(text.slice(at, at + 40));
      if (!m) fail('not a value');
      at += m[0].length;
      if (/[.eE]/.test(m[0])) return { t: R.FLOAT, v: Math.fround(parseFloat(m[0])) };
      return { t: R.INT, v: parseInt(m[0], 10) | 0 };
    }
    var v = value();
    ws();
    if (at < n) fail('more text after the end');
    return v;
  }

  function placeNames(ids) { var p = stock().places; return ids.map(function (i) { return p[i]; }); }
  function versionOf(places) {  // '1.0', '1.2', 'both' or null, from place names
    var a = places.some(function (p) { return p.indexOf('1.0 ') === 0; }), b = places.some(function (p) { return p.indexOf('1.2 ') === 0; });
    return a && b ? 'both' : b ? '1.2' : a ? '1.0' : null;
  }

  // One reader file (its bytes, or its .zrd.json text, or reader values) against the stock files of that name:
  // { name, state: 'stock' | 'changed' | 'new' | 'unreadable', places: ['1.2 zbd/reader.zbd', ...], version }.
  function zrdFile(name, data) {
    var R = Rz(), base = name.split(/[\/\\]/).pop().replace(/\.json$/i, ''), bytes = data;
    if (!/\.zrd$/i.test(base)) base += '.zrd';  // weapons.json is weapons.zrd's
    try {
      if (typeof data === 'string') bytes = R.writeZrd(fromJson(data));
      else if (data && data.t) bytes = R.writeZrd(data);
    } catch (e) { return { name: base, state: 'unreadable', places: [], version: null }; }
    var table = stock().zrd, key = Object.keys(table).filter(function (k) { return k.toLowerCase() === base.toLowerCase(); })[0];
    if (!key) return { name: base, state: 'new', places: [], version: null };
    var hits = table[key][crc32(bytes)];
    if (!hits) return { name: base, state: 'changed', places: [], version: null };
    var places = placeNames(hits);
    return { name: base, state: 'stock', places: places, version: versionOf(places) };
  }

  // The name, definition pairs under a key (BALLISTICS, TURRET).
  function find(where, key) {
    for (var i = 0; i < where.items.length; i++) {
      var v = where.items[i];
      if (v.t === 4) { var hit = find(v, key); if (hit) return hit; } else if (v.t === 3 && v.s === key) return { at: where, i: i };
    }
    return null;
  }
  function pairs(tree, key) {
    var h = tree && tree.t === 4 ? find(tree, key) : null, v = h && h.i + 1 < h.at.items.length ? h.at.items[h.i + 1] : null, out = [];
    if (!v || v.t !== 4) return out;
    for (var i = 0; i + 1 < v.items.length; i += 2) {
      if (v.items[i].t === 3 && v.items[i + 1].t === 4) out.push({ name: v.items[i].s, at: i + 1, def: v.items[i + 1] });
    }
    return out;
  }

  // Each weapon of weapons.zrd ('weapons', 'BALLISTICS') or turret of aiTurrets.zrd ('turrets', 'TURRET') against the
  // game's: { same: [names], changed: [names], added: [names], state: { name: 'same' | 'changed' | 'added' } }.
  function entries(kind, tree) {
    var R = Rz(), table = stock()[kind], out = { same: [], changed: [], added: [], state: {} }, seen = {};
    pairs(tree, kind === 'weapons' ? 'BALLISTICS' : 'TURRET').forEach(function (p) {
      if (own(seen, p.name)) return;
      seen[p.name] = true;
      var c = crc32(R.writeZrd(p.def)), s = own(table, p.name) ? table[p.name] : null;
      var st = !s ? 'added' : s[0] === c || s[1] === c ? 'same' : 'changed';
      out[st].push(p.name);
      out.state[p.name] = st;
    });
    return out;
  }

  function dll(bytes) { var d = stock().dll, c = crc32(bytes); return own(d, c) ? d[c] : null; }

  // A whole reader archive (its readArchive): { base, stock, files: { changed, added, missing }, weapons: { changed,
  // added }, turrets: { changed, added } }. missing is only said for the game's main reader.zbd.
  function archive(arch) {
    var R = Rz(), out = { base: null, stock: 0, files: { changed: [], added: [], missing: [] }, weapons: { changed: [], added: [] },
                          turrets: { changed: [], added: [] } }, votes = { '1.0': 0, '1.2': 0 }, main = false, have = {};
    arch.entries.forEach(function (e) {
      have[e.name.toLowerCase()] = true;
      var r = zrdFile(e.name, e.data);
      if (r.state === 'stock') {
        out.stock++;
        if (r.places.some(function (p) { return / zbd\/reader\.zbd$/.test(p); })) main = true;
        if (r.version === '1.0' || r.version === '1.2') votes[r.version]++;
      } else (r.state === 'new' ? out.files.added : out.files.changed).push(e.name);
      var low = e.name.toLowerCase();
      if (low === 'weapons.zrd' || low === 'aiturrets.zrd') {
        var tree = null;
        try { tree = R.readZrd(e.data); } catch (x) { tree = null; }
        var kind = low === 'weapons.zrd' ? 'weapons' : 'turrets', en = entries(kind, tree);
        out[kind].changed = en.changed; out[kind].added = en.added;
        if (low === 'weapons.zrd' || low === 'aiturrets.zrd') main = true;
      }
    });
    if (main) {
      Object.keys(stock().zrd).forEach(function (k) {
        var places = placeNames([].concat.apply([], Object.keys(stock().zrd[k]).map(function (c) { return stock().zrd[k][c]; })));
        if (places.some(function (p) { return / zbd\/reader\.zbd$/.test(p); }) && !have[k.toLowerCase()]) out.files.missing.push(k);
      });
    }
    out.base = votes['1.2'] > votes['1.0'] ? '1.2' : votes['1.0'] > votes['1.2'] ? '1.0' : out.stock ? 'either' : null;
    return out;
  }

  function baseText(v) { return v === 'either' || v === 'both' ? 'the 1.0 or 1.2 game' : v ? 'the ' + v + ' game' : 'the game'; }

  // Text groups for a panel: [{ head, items }].
  function archiveGroups(m) {
    var out = [], total = m.stock + m.files.changed.length + m.files.added.length;
    if (!m.files.changed.length && !m.files.added.length && !m.files.missing.length) {
      out.push({ head: 'Every file in it is as in ' + baseText(m.base) + ': nothing has been changed yet.', items: [] });
    } else {
      out.push({ head: m.stock + ' of its ' + total + ' files are as in ' + baseText(m.base) + '.', items: [] });
      if (m.files.changed.length) out.push({ head: 'Changed files (' + m.files.changed.length + ')', items: m.files.changed });
      if (m.files.added.length) out.push({ head: 'Files the game doesn\'t have (' + m.files.added.length + ')', items: m.files.added });
      if (m.files.missing.length) out.push({ head: 'Files missing from it (' + m.files.missing.length + ')', items: m.files.missing });
    }
    return out.concat(entryGroups('weapons', m.weapons), entryGroups('turrets', m.turrets));
  }
  function entryGroups(kind, e) {
    var out = [], what = kind === 'weapons' ? 'Weapons' : 'Turrets';
    if (e.added.length) out.push({ head: what + ' added (' + e.added.length + ')', items: e.added });
    if (e.changed.length) out.push({ head: what + ' changed from the game\'s (' + e.changed.length + ')', items: e.changed });
    return out;
  }
  function fileGroups(results) {  // zrdFile results to groups
    var g = { stock: [], changed: [], new: [], unreadable: [] };
    results.forEach(function (r) { g[r.state].push(r.state === 'stock' ? r.name + ' (as in ' + baseText(r.version) + ')' : r.name); });
    var out = [];
    if (g.changed.length) out.push({ head: 'Changed from the game\'s (' + g.changed.length + ')', items: g.changed });
    if (g.new.length) out.push({ head: 'Not one of the game\'s files (' + g.new.length + ')', items: g.new });
    if (g.stock.length) out.push({ head: 'As in the game (' + g.stock.length + ')', items: g.stock });
    if (g.unreadable.length) out.push({ head: 'Couldn\'t be read to compare (' + g.unreadable.length + ')', items: g.unreadable });
    return out;
  }

  // The panel every section shows: a heading, then each group's line and its names.
  function panel(groups, title) {
    var box = document.createElement('div');
    box.className = 'me-already';
    var h = document.createElement('h3');
    h.className = 'display';
    h.textContent = title || 'Already changed from the stock game';
    box.appendChild(h);
    groups.forEach(function (g) {
      var p = document.createElement('p');
      p.className = 'wc-p';
      p.textContent = g.head;
      box.appendChild(p);
      if (!g.items.length) return;
      var ul = document.createElement('ul');
      ul.className = 'wc-notes me-list';
      g.items.forEach(function (t) { var li = document.createElement('li'); li.textContent = t; ul.appendChild(li); });
      box.appendChild(ul);
    });
    return box;
  }

  // ---- worlds (gamez.zbd) ----
  // stock-worlds.json, beside this script, fetched only when a world is compared: for each world and version, each of
  // textures, materials, models and nodes as 3 bytes per item (the low 24 bits of the crc32 of the item's JSON, as
  // JSON.stringify writes what mech3ax's gamez reader gives), in base64. A version that is the same as 1.2 is left out.
  // An Object3d's signs is left out of its node: mech3ax works it out again when it packs, and it moves in hundreds of
  // nodes when one node is renamed (docs in tools/weapon-patch/README.md).
  var SELF = !node && typeof document !== 'undefined' && document.currentScript ? document.currentScript.src : '';
  var KINDS = ['textures', 'materials', 'models', 'nodes'];
  var worldsTable = null;
  function skipSigns(k, v) { return k === 'signs' ? undefined : v; }
  function itemHash(item) { return crc32(new TextEncoder().encode(JSON.stringify(item, skipSigns))).slice(2); }
  function unpackHashes(b64) {
    var bin = typeof atob === 'function' ? atob(b64) : Buffer.from(b64, 'base64').toString('binary'), out = [];
    for (var i = 0; i + 2 < bin.length; i += 3) {
      out.push(('0' + bin.charCodeAt(i).toString(16)).slice(-2) + ('0' + bin.charCodeAt(i + 1).toString(16)).slice(-2) +
               ('0' + bin.charCodeAt(i + 2).toString(16)).slice(-2));
    }
    return out;
  }
  function packHashes(list) {
    var bin = '';
    list.forEach(function (h) { for (var i = 0; i < 6; i += 2) bin += String.fromCharCode(parseInt(h.slice(i, i + 2), 16)); });
    return typeof btoa === 'function' ? btoa(bin) : Buffer.from(bin, 'binary').toString('base64');
  }
  // A promise of the table (given, for Node and the tests, or fetched once).
  function worlds(given) {
    if (given) { worldsTable = given; return Promise.resolve(given); }
    if (worldsTable) return Promise.resolve(worldsTable);
    return fetch(SELF.replace(/[^\/]*$/, '') + 'stock-worlds.json').then(function (r) {
      if (!r.ok) throw new Error('stock-worlds.json wasn\'t found');
      return r.json();
    }).then(function (t) { worldsTable = t; return t; });
  }
  // A world's parsed textures, materials, models and nodes to what the comparison needs: each item's hash and label.
  // Done when the files are given, before any edit changes them.
  function hashWorld(w) {
    var out = { hashes: {}, labels: {} };
    KINDS.forEach(function (k) {
      var list = w[k] || [];
      out.hashes[k] = list.map(itemHash);
      out.labels[k] = list.map(function (item, i) {
        return k === 'textures' ? String(item && item.name) : k === 'nodes' ? (item && item.name) + ' (node ' + i + ')' : k.slice(0, -1) + ' ' + i;
      });
    });
    return out;
  }
  // A world (hashWorld's) against the game's world of that name, or, with no name, against the game's world it is
  // most like: { name, version, same, kinds: { kind: { same: n, changed: [label], added: [label], removed: n } } }, or
  // null when it is like none of them.
  function world(name, hw, table) {
    var all = (table && table.worlds) || {}, best = null;
    (name && own(all, name) ? [name] : Object.keys(all)).forEach(function (wn) {
      Object.keys(all[wn]).forEach(function (v) {
        var r = { name: wn, version: Object.keys(all[wn]).length === 1 ? 'both' : v, kinds: {}, matched: 0 };
        KINDS.forEach(function (k) {
          var st = unpackHashes(all[wn][v][k] || ''), m = hw.hashes[k];
          var o = { same: 0, changed: [], added: [], removed: Math.max(0, st.length - m.length) };
          m.forEach(function (h, i) {
            if (i >= st.length) o.added.push(hw.labels[k][i]);
            else if (st[i] === h) o.same++;
            else o.changed.push(hw.labels[k][i]);
          });
          r.kinds[k] = o;
          r.matched += o.same;
        });
        if (!best || r.matched > best.matched) best = r;
      });
    });
    if (!best || !best.matched) return null;
    best.same = KINDS.every(function (k) { var o = best.kinds[k]; return !o.changed.length && !o.added.length && !o.removed; });
    return best;
  }
  function worldGroups(r) {
    if (!r) return [{ head: 'This gamez is like none of the game\'s worlds, so what\'s changed can\'t be shown.', items: [] }];
    var name = r.name;
    if (r.same) return [{ head: name + '\'s gamez is as in ' + baseText(r.version) + ': nothing has been changed yet.', items: [] }];
    var out = [{ head: 'Compared with ' + name + '\'s gamez in ' + baseText(r.version) + ':', items: [] }];
    KINDS.forEach(function (k) {
      var o = r.kinds[k], cap = k[0].toUpperCase() + k.slice(1);
      if (o.changed.length) out.push({ head: cap + ' changed (' + o.changed.length + ')', items: o.changed.slice(0, 300) });
      if (o.added.length) out.push({ head: cap + ' added (' + o.added.length + ')', items: o.added.slice(0, 300) });
      if (o.removed) out.push({ head: cap + ': ' + o.removed + ' fewer than the game\'s', items: [] });
    });
    return out;
  }

  var api = { crc32: crc32, worlds: worlds, world: world, hashWorld: hashWorld, worldGroups: worldGroups, itemHash: itemHash,
              packHashes: packHashes, unpackHashes: unpackHashes, KINDS: KINDS, fromJson: fromJson, zrdFile: zrdFile, entries: entries, dll: dll, archive: archive,
              archiveGroups: archiveGroups, entryGroups: entryGroups, fileGroups: fileGroups, panel: panel,
              baseText: baseText, stock: function () { return STOCK; } };
  if (node) { module.exports = api; return; }
  root.StockDiff = api;
})(typeof self !== 'undefined' ? self : typeof window !== 'undefined' ? window : globalThis);
