"""Checks for the DS1 chapter gap pass (read-only on game files)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import ds1_to_ds2_enemy_inject as ei  # noqa: E402
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

IDENT = [1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0]


class GapTests(unittest.TestCase):
    def test_vent_clone_keeps_every_component(self):
        c = ei.Cloner(0x1234, set())
        r = c.clone("vent_wall", "49C89E9A-66272737-0F077C46-4B53574F", IDENT)
        g = c.groups[0]
        types = [g["types"][im["type"]][0] for im in g["images"][1:]]
        self.assertEqual(len(r["components"]), 8)
        svac = sw.sdbm("StreamVisAssociationComponent")
        self.assertIn(svac, types)
        self.assertEqual(g["images"][1 + types.index(svac)]["rows"], [])

    def test_component_fix_restores_retail_set(self):
        c = ei.Cloner(0x1234, set())
        c.clone("vent_wall", "49C89E9A-66272737-0F077C46-4B53574F", IDENT)
        g = c.groups[0]
        # the old converter output: StreamVisAssociationComponent missing
        svac = sw.sdbm("StreamVisAssociationComponent")
        r = g["records"][0]
        r["components"] = [i for i in r["components"]
                           if g["types"][next(im for im in g["images"] if im["image_id"] == i)["type"]][0] != svac]
        self.assertEqual(len(r["components"]), 7)
        names, retail = gaps.Names(), gaps.load_json(gaps.RETAIL_TYPES)
        log = []
        self.assertEqual(gaps.fix_component_sets(g, names, retail, set(), log), 1)
        data = sw.write_group(g)
        back = sw.read_group(data)
        self.assertEqual(len(back["records"][0]["components"]), 8)
        self.assertEqual(sw.write_group(back), data)

    def test_door_filter_typed_like_closing_filter(self):
        names, retail = gaps.Names(), gaps.load_json(gaps.RETAIL_TYPES)
        g = {"types": []}
        row = gaps.field_row(names, retail, g, "CMD_DoorSetFilter", "PLAYERS", "enum")
        self.assertIsNotNone(row)
        self.assertEqual(row["flags"], 1)


if __name__ == "__main__":
    unittest.main()
