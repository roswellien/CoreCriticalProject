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
        ["MASS", ["sphere", [1, 1]]],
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


def write_cache(folder):
    (folder / "weapons.zrd.json").write_text(json.dumps(WEAPONS_DOCUMENT))
    (folder / "dfn_madcat.zrd.json").write_text(json.dumps(MADCAT_DFN))
    (folder / "dfn_orion.zrd.json").write_text(json.dumps(ORION_DFN))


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
        self.assertEqual(offered, {"MGUN", "LRM20", "ERPPC", "AC10", "Laser_Large"})
        for entry in options["weapons"]:
            self.assertTrue(entry["name"])
        mechs = options["mechs"]
        self.assertEqual(set(mechs), {"madcat", "orion"})
        self.assertEqual(mechs["madcat"]["player_mech"], "mech_madcat")
        self.assertEqual(set(mechs["madcat"]["weapons"]), {"MGUN", "LRM20", "ERPPC"})
        self.assertEqual(set(mechs["orion"]["weapons"]),
                         {"MGUN", "LRM20", "AC10", "Laser_Large"})
        for mech, entry in mechs.items():
            for weapon in entry["weapons"]:
                for part, mounts in entry["parts"].items():
                    if mounts:
                        record = self.compile({"player_mech": entry["player_mech"],
                                               "weapons": {part: weapon}})
                        self.assertEqual(weapons_of(record)[0][0], weapon)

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
        by_id = {entry["id"]: entry for entry in options["weapons"]}
        self.assertIn("clan er ppc", by_id["ERPPC"]["names"])
        self.assertIn("erppc", by_id["ERPPC"]["names"])
        self.assertIn("machine gun", by_id["MGUN"]["names"])
        self.assertIn("mgun", by_id["MGUN"]["names"])
        for entry in options["weapons"]:
            self.assertIn(entry["id"].lower(), entry["names"])
            self.assertTrue(entry["name"])


if __name__ == "__main__":
    unittest.main()
