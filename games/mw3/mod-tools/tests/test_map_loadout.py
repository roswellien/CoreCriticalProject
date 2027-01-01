"""Tests for editor.core.map_loadout with small authored documents (no game data)."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import map_loadout  # noqa: E402

WEAPONS_DOCUMENT = [
    ["VERSION", [2], "BALLISTICS", [
        "MGUN",
        ["MASS", ["clan", [0.25, 1], "sphere", [0.5, 1], "ammo", [50]],
         "SALVO", ["count", [1], "truecount", [4]]],
        "LRM20",
        ["MASS", ["clan", [1, 1], "sphere", [1, 1], "ammo", [6]],
         "SALVO", ["count", [5], "truecount", [20]]],
        "ERPPC",
        ["MASS", ["clan", [6, 2]]],
        "AC10",
        ["MASS", ["sphere", [1, 1], "ammo", [10]],
         "SALVO", ["count", [5], "truecount", [1]]],
        "Laser_Large",
        ["MASS", ["clan", [2, 1], "sphere", [1, 1]]],
        "ERLaser_Large",
        ["MASS", ["clan", [2, 1]]],
        "SRM6",
        ["MASS", ["clan", [1, 1], "sphere", [2, 1], "ammo", [15]]],
        "StreakSRM6",
        ["MASS", ["clan", [2, 1], "ammo", [15]]],
        "PPC",
        ["MASS", ["sphere", [7, 3]]],
        "TAG",
        ["MASS", ["sphere", [5, 2]]],
    ]],
]

MADCAT_BODY = [
    "internal", ["endosteel"],
    "engine", ["rating", [300], "xl", ["true"]],
    "weapons", [["MGUN", "firepoint05", "group", [1], "ammo", [200, "part", ["torso"]]]],
    "equipment", [["dsink", "rarm"], ["dsink", "larm"], ["case", "ltorso"], ["case", "rarm"]],
    "armor", ["ferro-fibrous", ["false"], "mass", [10], "head", [9],
              "torso", [31, 8], "torsolr", [16, 6], "arms", [16], "legs", [18]],
]

MADCAT_DFN = [
    ["version", [2],
     "firepoints", [
         "firepoint01", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
         "firepoint02", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
         "firepoint03", ["radius", [0.5], "share", [0.5], "part", ["ltorso"]],
         "firepoint04", ["radius", [0.5], "share", [0.5], "part", ["rtorso"]],
         "firepoint05", ["radius", [0.5], "share", [0.5], "part", ["torso"]],
     ],
     "configurations", ["MSG_CONFIG_PRIMARY", MADCAT_BODY],
     ],
]

ORION_BODY = [
    "engine", ["rating", [250]],
    "weapons", [["AC10", "firepoint09", "group", [1], "ammo", [10, "part", ["ltorso"]]]],
    "equipment", [["dsink", "larm"], ["dsink", "larm"], ["dsink", "larm"]],
    "armor", ["ferro-fibrous", ["true"], "mass", [9], "head", [9],
              "torso", [40, 6], "torsolr", [16, 6], "arms", [16], "legs", [15]],
]

ORION_DFN = [
    ["version", [2],
     "firepoints", [
         "firepoint06", ["radius", [0.5], "share", [0.5], "part", ["larm"]],
         "firepoint07", ["radius", [0.5], "share", [0.5], "part", ["larm"]],
         "firepoint08", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
         "firepoint09", ["radius", [0.5], "share", [0.5], "part", ["ltorso"]],
         "firepoint10", ["radius", [0.5], "share", [0.5], "part", ["rtorso"]],
     ],
     "configurations", ["MSG_CONFIG_PRIMARY", ORION_BODY],
     ],
]

VULTURE_BODY = [
    "engine", ["rating", [250]],
    "weapons", [["MGUN", "firepoint11", "group", [1], "ammo", [200, "part", ["ltorso"]]]],
    "equipment", [["dsink", "larm"], ["tag", "ltorso"]],
    "armor", ["ferro-fibrous", ["false"], "mass", [8], "head", [9],
              "torso", [20, 6], "torsolr", [12, 4], "arms", [10], "legs", [12]],
]

VULTURE_DFN = [
    ["version", [2],
     "firepoints", [
         "firepoint11", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
         "firepoint12", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
         "firepoint13", ["radius", [0.5], "share", [0.5], "part", ["ltorso"]],
     ],
     "configurations", ["MSG_CONFIG_PRIMARY", VULTURE_BODY],
     ],
]

# The stock left leg is overfull by itself (three double heat sinks in a leg that
# has room for two), the way one of the game's own mechs is.
SHADOWCAT_BODY = [
    "engine", ["rating", [300]],
    "weapons", [["MGUN", "firepoint20", "group", [1], "ammo", [200, "part", ["ltorso"]]]],
    "equipment", [["dsink", "lleg"], ["dsink", "lleg"], ["dsink", "lleg"]],
    "armor", ["ferro-fibrous", ["false"], "mass", [8], "head", [9],
              "torso", [29, 8], "torsolr", [15, 5], "arms", [15], "legs", [17]],
]

SHADOWCAT_DFN = [
    ["version", [2],
     "firepoints", [
         "firepoint20", ["radius", [0.5], "share", [0.5], "part", ["larm"]],
         "firepoint21", ["radius", [0.5], "share", [0.5], "part", ["rarm"]],
     ],
     "configurations", ["MSG_CONFIG_PRIMARY", SHADOWCAT_BODY],
     ],
]


def write_cache(folder):
    (folder / "weapons.zrd.json").write_text(json.dumps(WEAPONS_DOCUMENT))
    (folder / "dfn_madcat.zrd.json").write_text(json.dumps(MADCAT_DFN))
    (folder / "dfn_orion.zrd.json").write_text(json.dumps(ORION_DFN))
    (folder / "dfn_vulture.zrd.json").write_text(json.dumps(VULTURE_DFN))
    (folder / "dfn_shadowcat.zrd.json").write_text(json.dumps(SHADOWCAT_DFN))


def armor_points(armor):
    """The points of an armor block, the way the game's read_armor sums them."""
    torso = armor[armor.index("torso") + 1]
    torsolr = armor[armor.index("torsolr") + 1]
    return (armor[armor.index("head") + 1][0] + torso[0] + torso[1]
            + 2 * (torsolr[0] + torsolr[1]) + 2 * armor[armor.index("arms") + 1][0]
            + 2 * armor[armor.index("legs") + 1][0])


def body_of(record):
    """The loadout body of a compiled record (its "configuration" value holds one body)."""
    return record[record.index("configuration") + 1][0]


def weapons_of(record):
    body = body_of(record)
    return body[body.index("weapons") + 1]


def equipment_of(record):
    body = body_of(record)
    return body[body.index("equipment") + 1]


class MapLoadoutTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.folder = Path(self.tmp.name)
        write_cache(self.folder)

    def tearDown(self):
        self.tmp.cleanup()

    def compile(self, drop_config):
        return map_loadout.compile_loadout(drop_config, self.folder)

    def test_every_weapon_has_a_plain_and_unique_name(self):
        self.assertEqual(set(map_loadout.WEAPON_TITLES),
                         set(map_loadout.WEAPON_NAMES) - map_loadout.NON_MOUNTABLE_WEAPONS)
        self.assertEqual(len(set(map_loadout.WEAPON_TITLES.values())),
                         len(map_loadout.WEAPON_TITLES))

    def test_messages_name_a_weapon_as_the_editor_does(self):
        for weapon, title in (("Laser_Large", "Large Laser"), ("PPC", "PPC")):
            problems = map_loadout.check_loadout(
                {"player_mech": "mech_madcat", "weapons": {"right_arm": weapon}}, self.folder
            )["problems"]
            self.assertTrue(problems)
            self.assertIn(title, problems[0])
            self.assertNotIn("_Large", problems[0])

    def test_public_names_and_shape_basics(self):
        self.assertEqual(map_loadout.RECORD_NAME, "player_loadout.zrd")
        self.assertEqual(map_loadout.shape_problems(None),
                         ["drop_config: the drop loadout must be an object."])
        self.assertEqual(map_loadout.shape_problems({"nonsense": 1}),
                         ["drop_config.nonsense: the drop loadout has no such key."])
        self.assertEqual(map_loadout.shape_problems({"player_mech": 5}),
                         ["drop_config.player_mech: 5 is not one of the game's mechs."])
        self.assertEqual(map_loadout.shape_problems({"weapons": {"right_arm": "MGUN"}}),
                         ["drop_config.player_mech: the drop loadout needs a mech."])
        self.assertEqual(
            map_loadout.shape_problems({"player_mech": "mech_madcat",
                                        "weapons": {"left_leg": "MGUN"}}),
            ["drop_config.weapons: 'left_leg' is not a part a weapon goes on."])
        self.assertEqual(
            map_loadout.shape_problems({"player_mech": "mech_madcat", "heatsinks": "many"}),
            ["drop_config.heatsinks: it must be a whole number."])

    def test_stock_body_unchanged_with_only_player_mech(self):
        record = self.compile({"player_mech": "mech_madcat"})
        self.assertEqual(record[0], "version")
        self.assertEqual(record[1], [1])
        self.assertEqual(record[2:4], ["mech", ["madcat"]])
        self.assertEqual(record[4], "configuration")
        self.assertEqual(body_of(record), MADCAT_BODY)

    def test_stock_values_are_what_drop_config_would_say(self):
        stock = map_loadout.loadout_options(self.folder)["mechs"]["madcat"]["stock"]
        self.assertEqual(stock["weapons"], {"center_torso": ["MGUN"]})
        self.assertEqual(stock["armor_tons"], 10)
        self.assertEqual(stock["heatsinks"], 12)  # 10 in the engine, 2 on the arms
        self.assertEqual(stock["jump_jets"], 0)

    def test_stock_weapons_typed_in_again_keep_their_ammunition(self):
        # The stock machine gun has one ton as the file gives it, 200 rounds in the torso.
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"center_torso": "mgun"}})
        self.assertEqual(body_of(record), MADCAT_BODY)

    def test_single_name_and_list(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "LRM20"}})
        self.assertEqual(weapons_of(record), [
            ["LRM20", "firepoint01", "group", [1], "ammo", [120, "part", ["rarm"]]]])
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": ["MGUN", "ERPPC"]}})
        self.assertEqual(weapons_of(record), [
            ["MGUN", "firepoint01", "group", [1], "ammo", [200, "part", ["rarm"]]],
            ["ERPPC", "firepoint02", "group", [2]]])

    def test_mounts_shared_in_order(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": ["MGUN", "ERPPC", "LRM20"]}})
        placed = weapons_of(record)
        self.assertEqual([w[1] for w in placed],
                         ["firepoint01", "firepoint02", "firepoint01"])
        self.assertEqual([w[3] for w in placed], [[1], [2], [3]])
        self.assertEqual(placed[2][5], [120, "part", ["rarm"]])

    def test_unknown_weapon(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "weapons": {"right_arm": "BFG"}})
        self.assertIn("BFG", str(caught.exception))
        self.assertTrue(str(caught.exception).startswith("drop_config.weapons: "))

    def test_wrong_tech(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "weapons": {"right_arm": "AC10"}})
        self.assertIn("it is an Inner Sphere weapon.", str(caught.exception))
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_orion", "weapons": {"right_arm": "ERPPC"}})
        self.assertIn("it is a Clan weapon.", str(caught.exception))

    def test_no_mount(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "weapons": {"head": "MGUN"}})
        self.assertIn("head", str(caught.exception))
        self.assertIn("no mount", str(caught.exception))

    def test_seventeen_weapons(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat",
                          "weapons": {"right_arm": ["ERPPC"] * 17}})
        self.assertIn("16", str(caught.exception))
        self.assertIn("17", str(caught.exception))

    def test_ammunition_rounds_and_own_part(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "LRM20"}})
        self.assertEqual(weapons_of(record)[0][5], [120, "part", ["rarm"]])

    def test_ammunition_fallback_part(self):
        # the left arm of the orion has one free slot; the weapon takes it, so the
        # ammunition ton goes to the first part with a free slot (the left torso)
        record = self.compile({"player_mech": "mech_orion",
                               "weapons": {"left_arm": "AC10"}})
        self.assertEqual(weapons_of(record)[0][5], [10, "part", ["ltorso"]])

    def test_overfull_part(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_orion",
                          "weapons": {"left_arm": ["AC10", "AC10"]}})
        self.assertIn("left_arm", str(caught.exception))
        self.assertIn("no room left", str(caught.exception))

    def test_heatsinks(self):
        record = self.compile({"player_mech": "mech_madcat", "heatsinks": 14})
        self.assertEqual(equipment_of(record), [
            ["dsink", "rarm"], ["dsink", "larm"], ["case", "ltorso"], ["case", "rarm"],
            ["dsink", "ltorso"], ["dsink", "ltorso"]])
        record = self.compile({"player_mech": "mech_madcat", "heatsinks": 11})
        self.assertEqual(equipment_of(record), [
            ["dsink", "rarm"], ["case", "ltorso"], ["case", "rarm"]])
        self.assertNotIn("double_sinks", record)  # the one that is left tells the type
        # With the engine's ten alone nothing in the body tells it, so the record does.
        record = self.compile({"player_mech": "mech_madcat", "heatsinks": 10})
        self.assertEqual(record[record.index("double_sinks") + 1], ["true"])
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "heatsinks": 9})
        self.assertIn("10", str(caught.exception))

    def test_jump_jets(self):
        record = self.compile({"player_mech": "mech_madcat", "jump_jets": 2})
        self.assertEqual(equipment_of(record)[-2:], [["jjets", "rleg"], ["jjets", "rleg"]])
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "jump_jets": 5})
        self.assertIn("at most 4", str(caught.exception))
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "jump_jets": -1})
        self.assertIn("negative", str(caught.exception))

    def test_armor(self):
        record = self.compile({"player_mech": "mech_madcat", "armor_tons": 12})
        armor = body_of(record)[body_of(record).index("armor") + 1]
        self.assertEqual(armor[armor.index("mass") + 1], [12])
        self.assertEqual(armor_points(armor), 192)
        record = self.compile({"player_mech": "mech_madcat", "armor_tons": 8})
        armor = body_of(record)[body_of(record).index("armor") + 1]
        self.assertEqual(armor_points(armor), 128)
        record = self.compile({"player_mech": "mech_madcat", "armor_tons": 10})
        self.assertEqual(body_of(record), MADCAT_BODY)
        # the orion's ferro-fibrous armour gives 161 points at 9 tons; 10 tons is
        # 179 points, an odd number that must still be handed out exactly
        record = self.compile({"player_mech": "mech_orion", "armor_tons": 10})
        armor = body_of(record)[body_of(record).index("armor") + 1]
        self.assertEqual(armor_points(armor), 179)
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_orion", "armor_tons": 20})
        self.assertIn("carry", str(caught.exception))
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "armor_tons": 10.3})
        self.assertIn("0.5", str(caught.exception))

    def test_case(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "ERPPC"}})
        self.assertEqual(equipment_of(record), [["dsink", "rarm"], ["dsink", "larm"]])
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "LRM20"}})
        self.assertEqual(equipment_of(record), [
            ["dsink", "rarm"], ["dsink", "larm"], ["case", "rarm"]])

    def test_too_heavy(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat", "weapons": {
                "right_arm": ["ERPPC"] * 3, "left_torso": ["ERPPC"] * 3,
                "right_torso": ["ERPPC"] * 3, "center_torso": ["ERPPC"]}})
        message = str(caught.exception)
        self.assertIn("75", message)
        self.assertIn("tons", message)

    def test_ignored_keys_give_no_record(self):
        drop_config = {"lancemates": [], "drop_type": "x", "tonnage": 75}
        self.assertEqual(map_loadout.shape_problems(drop_config), [])
        self.assertIsNone(self.compile(drop_config))
        self.assertEqual(map_loadout.loadout_problems(drop_config, self.folder), [])

    def test_loadout_options_offer_only_what_compiles(self):
        options = map_loadout.loadout_options(self.folder)
        offered = {entry["id"] for entry in options["weapons"]}
        self.assertEqual(
            offered,
            {"MGUN", "LRM20", "ERPPC", "AC10", "Laser_Large", "ERLaser_Large", "SRM6",
             "StreakSRM6"},
        )
        for entry in options["weapons"]:
            self.assertTrue(entry["name"])
        mechs = options["mechs"]
        self.assertEqual(set(mechs), {"madcat", "orion", "vulture", "shadowcat"})
        self.assertEqual(mechs["madcat"]["player_mech"], "mech_madcat")
        self.assertEqual(set(mechs["madcat"]["weapons"]),
                         {"MGUN", "LRM20", "ERPPC", "ERLaser_Large", "SRM6", "StreakSRM6"})
        self.assertEqual(set(mechs["orion"]["weapons"]),
                         {"MGUN", "LRM20", "AC10", "Laser_Large", "SRM6"})
        # The made-up Shadow Cat is too close to its 45 tons for a heavy weapon, so only
        # these two are tried with everything they're offered.
        for mech in ("madcat", "orion"):
            entry = mechs[mech]
            for weapon in entry["weapons"]:
                for part, mounts in entry["parts"].items():
                    if mounts:
                        record = self.compile({"player_mech": entry["player_mech"],
                                               "weapons": {part: weapon}})
                        self.assertEqual(weapons_of(record)[0][0], weapon)

    def test_studio_names_are_one_per_weapon(self):
        options = map_loadout.loadout_options(self.folder)
        names = {entry["id"]: entry["name"] for entry in options["weapons"]}
        self.assertEqual(len(set(names.values())), len(names))
        self.assertEqual(names["Laser_Large"], "Large Laser")
        self.assertEqual(names["ERLaser_Large"], "ER Large Laser")
        self.assertEqual(names["ERPPC"], "ER PPC")
        self.assertEqual(names["SRM6"], "SRM-6")
        self.assertEqual(names["StreakSRM6"], "Streak SRM-6")

    def test_extra_ammunition_tons_count_toward_the_mass(self):
        # the game makes an ammunition item of the round count and of each of the
        # first three "extra" entries, and weighs every one of them
        plain_body = ["engine", ["rating", [200]],
                      "weapons", [["MGUN", "firepoint05", "group", [1],
                                   "ammo", [200, "part", ["torso"]]]]]
        extra_body = ["engine", ["rating", [200]],
                      "weapons", [["MGUN", "firepoint05", "group", [1],
                                   "ammo", [200, "part", ["torso"],
                                            "extra", [50, 50, 50, 999]]]]]
        plain = map_loadout.body_mass("madcat", plain_body, WEAPONS_DOCUMENT)
        with_extra = map_loadout.body_mass("madcat", extra_body, WEAPONS_DOCUMENT)
        # the machine gun holds 200 rounds a ton (50 a ton times the salvo's 4)
        self.assertAlmostEqual(with_extra - plain, 150 / 200)
        zero_body = ["engine", ["rating", [200]],
                     "weapons", [["MGUN", "firepoint05", "group", [1],
                                  "ammo", [0, "part", ["torso"], "extra", [50]]]]]
        # a zero round count takes its extras with it
        self.assertAlmostEqual(
            map_loadout.body_mass("madcat", zero_body, WEAPONS_DOCUMENT), plain - 1.0)

    def test_empty_weapons_object_keeps_the_stock_weapons(self):
        record = self.compile({"player_mech": "mech_madcat", "weapons": {}})
        self.assertEqual(body_of(record), MADCAT_BODY)

    def test_a_cleared_part_is_allowed_by_shape_but_not_alone(self):
        self.assertEqual(
            map_loadout.shape_problems({"player_mech": "mech_madcat",
                                        "weapons": {"right_arm": None, "left_arm": "MGUN"}}),
            [])
        self.assertEqual(
            map_loadout.shape_problems({"player_mech": "mech_madcat",
                                        "weapons": {"right_arm": None}}),
            ["drop_config.weapons: every part has no weapon, and the mech needs at "
             "least one."])

    def test_a_mech_with_no_weapons_at_all_is_refused(self):
        for weapons in ({"right_arm": None}, {"right_arm": []},
                        {"right_arm": "", "left_arm": "none"}):
            with self.subTest(weapons=weapons):
                with self.assertRaises(map_loadout.LoadoutError) as caught:
                    self.compile({"player_mech": "mech_madcat", "weapons": weapons})
                self.assertIn("needs at least one", str(caught.exception))

    def test_a_cleared_part_leaves_the_other_parts_weapons(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "none", "left_torso": "MGUN"}})
        self.assertEqual(weapons_of(record), [
            ["MGUN", "firepoint03", "group", [1], "ammo", [200, "part", ["ltorso"]]]])

    def test_weapon_tech_table_refuses_a_weapon_the_game_does_not_list(self):
        # the test document gives Laser_Large a Clan MASS row too, but the game's
        # tech table lists it for Inner Sphere only
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_madcat",
                          "weapons": {"right_arm": "Laser_Large"}})
        self.assertIn("Inner Sphere weapon", str(caught.exception))

    def test_plain_ppc_is_not_offered_but_still_read(self):
        options = map_loadout.loadout_options(self.folder)
        self.assertNotIn("PPC", {entry["id"] for entry in options["weapons"]})
        self.assertNotIn("PPC", options["mechs"]["orion"]["weapons"])
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_orion", "weapons": {"right_arm": "PPC"}})
        self.assertIn("every version of the game", str(caught.exception))
        # a stock loadout that already has one still weighs it
        plain = ["engine", ["rating", [250]], "weapons", []]
        with_ppc = ["engine", ["rating", [250]],
                    "weapons", [["PPC", "firepoint09", "group", [1]]]]
        self.assertAlmostEqual(
            map_loadout.body_mass("orion", with_ppc, WEAPONS_DOCUMENT)
            - map_loadout.body_mass("orion", plain, WEAPONS_DOCUMENT),
            7.0)

    def test_saved_weapon_names_pick_the_weapon_the_mech_can_carry(self):
        record = self.compile({"player_mech": "mech_madcat",
                               "weapons": {"right_arm": "Large Laser"}})
        self.assertEqual(weapons_of(record)[0][0], "ERLaser_Large")
        record = self.compile({"player_mech": "mech_orion",
                               "weapons": {"right_arm": "large laser"}})
        self.assertEqual(weapons_of(record)[0][0], "Laser_Large")
        record = self.compile({"player_mech": "mech_madcat", "weapons": {"right_arm": "SRM-6"}})
        self.assertEqual(weapons_of(record)[0][0], "StreakSRM6")
        record = self.compile({"player_mech": "mech_orion", "weapons": {"right_arm": "srm-6"}})
        self.assertEqual(weapons_of(record)[0][0], "SRM6")
        record = self.compile({"player_mech": "mech_madcat", "weapons": {"right_arm": "ER PPC"}})
        self.assertEqual(weapons_of(record)[0][0], "ERPPC")

    def test_tag_equipment_counts_toward_the_weapon_limit(self):
        # the vulture's stock loadout carries a TAG, which the game counts as one of
        # the 16 weapons
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            self.compile({"player_mech": "mech_vulture",
                          "weapons": {"right_arm": ["MGUN"] * 16}})
        self.assertIn("at most 16", str(caught.exception))
        self.assertIn("17", str(caught.exception))

    def test_removed_heat_sinks_free_the_slot_the_ammunition_needs(self):
        record = self.compile({"player_mech": "mech_orion",
                               "weapons": {"left_arm": "AC10"}, "heatsinks": 12})
        self.assertEqual(weapons_of(record)[0][5], [10, "part", ["larm"]])
        self.assertEqual(equipment_of(record), [["dsink", "larm"], ["dsink", "larm"]])

    def test_the_options_themselves_can_compile_a_loadout(self):
        options = map_loadout.loadout_options(self.folder)
        record = map_loadout.compile_loadout(
            {"player_mech": "mech_madcat", "heatsinks": 14}, options)
        self.assertEqual(len(equipment_of(record)), 6)
        problems = map_loadout.loadout_problems(
            {"player_mech": "mech_madcat", "weapons": {
                "right_arm": ["ERPPC"] * 3, "left_torso": ["ERPPC"] * 3,
                "right_torso": ["ERPPC"] * 3, "center_torso": ["ERPPC"]}},
            options)
        self.assertTrue(any("tons" in problem for problem in problems))

    def test_options_without_the_weapons_data_are_refused(self):
        with self.assertRaises(map_loadout.LoadoutError) as caught:
            map_loadout.loadout_problems({"player_mech": "mech_madcat"}, {"mechs": {}})
        self.assertIn("weight", str(caught.exception))

    def test_a_part_as_full_as_in_stock_is_left_alone(self):
        # the stock shadowcat's left leg is overfull by itself; changing the armour
        # must not refuse that untouched part
        record = self.compile({"player_mech": "mech_shadowcat", "armor_tons": 9})
        armor = body_of(record)[body_of(record).index("armor") + 1]
        self.assertEqual(armor[armor.index("mass") + 1], [9])
        self.assertEqual(
            map_loadout.loadout_problems({"player_mech": "mech_shadowcat", "armor_tons": 9},
                                         self.folder),
            [])

    def test_non_finite_numbers_are_refused_not_crashed(self):
        self.assertEqual(
            map_loadout.shape_problems({"player_mech": "mech_madcat",
                                        "armor_tons": float("inf")}),
            ["drop_config.armor_tons: it must be a number."])
        with self.assertRaises(map_loadout.LoadoutError):
            self.compile({"player_mech": "mech_madcat", "armor_tons": float("inf")})
        with self.assertRaises(map_loadout.LoadoutError):
            self.compile({"player_mech": "mech_madcat", "armor_tons": float("nan")})

    def test_body_mass_tech_sticks(self):
        # a tech given once sticks for the later equipment items, like read_equipment
        body = ["engine", ["rating", [200]],
                "equipment", [["bap", "torso", "clan"], ["ecm", "larm"]]]
        mass = map_loadout.body_mass("madcat", body, WEAPONS_DOCUMENT)
        self.assertAlmostEqual(mass, 22.5)


class MapLoadoutCheckTest(unittest.TestCase):
    """check_loadout: the same rules as _compile, plus the mass they weighed."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.folder = Path(self.tmp.name)
        write_cache(self.folder)

    def tearDown(self):
        self.tmp.cleanup()

    def test_stock_loadout_reports_its_mass_and_limit(self):
        check = map_loadout.check_loadout({"player_mech": "mech_madcat"}, self.folder)
        self.assertEqual(check["problems"], [])
        self.assertEqual(check["max_tons"], 75)  # kMaxMass for the Mad Cat
        expected = map_loadout.body_mass("madcat", MADCAT_BODY, WEAPONS_DOCUMENT)
        self.assertAlmostEqual(check["tons"], expected)

    def test_too_heavy_still_reports_the_real_mass(self):
        heavy = {"player_mech": "mech_madcat", "weapons": {
            "right_arm": ["ERPPC"] * 3, "left_torso": ["ERPPC"] * 3,
            "right_torso": ["ERPPC"] * 3, "center_torso": ["ERPPC"]}}
        check = map_loadout.check_loadout(heavy, self.folder)
        self.assertTrue(any("heavier" in problem for problem in check["problems"]))
        self.assertIsNotNone(check["tons"])
        self.assertGreater(check["tons"], check["max_tons"])

    def test_without_a_buildable_body_the_mass_is_null(self):
        check = map_loadout.check_loadout({"nonsense": 1}, self.folder)
        self.assertTrue(check["problems"])
        self.assertIsNone(check["tons"])
        self.assertIsNone(check["max_tons"])
        check = map_loadout.check_loadout({"player_mech": "mech_ghost"}, self.folder)
        self.assertTrue(check["problems"])
        self.assertIsNone(check["tons"])
        self.assertIsNone(check["max_tons"])
        # a refused weapon placement leaves no loadout to weigh
        check = map_loadout.check_loadout(
            {"player_mech": "mech_madcat", "weapons": {"head": "MGUN"}}, self.folder)
        self.assertTrue(check["problems"])
        self.assertIsNone(check["tons"])
        self.assertEqual(check["max_tons"], 75)

    def test_ignored_keys_alone_report_no_mass(self):
        check = map_loadout.check_loadout({"lancemates": [], "drop_type": "x", "tonnage": 75},
                                          self.folder)
        self.assertEqual(check["problems"], [])
        self.assertIsNone(check["tons"])
        self.assertIsNone(check["max_tons"])

    def test_options_carry_every_name_a_saved_value_matches(self):
        options = map_loadout.loadout_options(self.folder)
        aliases = options["weapon_aliases"]
        self.assertEqual(aliases["clan er ppc"], ["ERPPC"])
        self.assertEqual(aliases["machine gun"], ["MGUN"])
        # "ppc" is the plain PPC's own id with another meaning, so it is not offered as ER PPC.
        self.assertNotIn("ppc", aliases)
        offered = {entry["id"] for entry in options["weapons"]}
        for entry in options["weapons"]:
            self.assertTrue(entry["name"])
        for name, game_ids in aliases.items():
            self.assertTrue(game_ids and offered.issuperset(game_ids), name)
            # The order decides between the weapons that a mech can carry.
            expected = [one for one in map_loadout.WEAPON_ALIASES[name] if one in offered]
            self.assertEqual(game_ids, expected)


if __name__ == "__main__":
    unittest.main()
