"""Checks for the DS1 light logic pass (read-only on game files)."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds1_to_ds2_light as L  # noqa: E402
import ds1_to_ds2_lightlogic as ll  # noqa: E402


class LightLogicTests(unittest.TestCase):
    def test_root_toc_holds_retail_lights_and_mutes_zone_ambient(self):
        payload, rows = ll.root_light_toc()
        _, recs, boxes = L.read_toc(payload, L.DS2_SIZE)
        self.assertEqual(len(recs), ll.RETAIL_LIGHTS + 1)
        self.assertFalse(boxes)
        last = recs[-1]
        self.assertEqual(struct.unpack_from("<4I", last, 0), L.GLOBAL_AMBIENT_GUID)
        self.assertTrue(struct.unpack_from("<H", last, 0x56)[0] & ll.START_DISABLED)
        self.assertEqual(struct.unpack_from("<f", last, 0x64)[0], 0.0)
        ambients = [r for r in recs if r[0x54] == 2]
        self.assertTrue(all(struct.unpack_from("<H", r, 0x56)[0] & 0xC000 == 0xC000 for r in ambients))

    def test_command_maps_name_real_fields(self):
        names = gaps.Names()
        for cls, cmap in (("AnimateLight", ll.ANIMATE_MAP), ("TriggerShadowLight", ll.SHADOW_MAP)):
            info = ll.cmd_info(names, cls)
            for k, cmd in cmap.items():
                self.assertIn(cmd, info, "%s index %d" % (cls, k))
        self.assertEqual(ll.ANIMATE_MAP[29], "CMD_LightOn")
        self.assertEqual(ll.ANIMATE_MAP[33], "CMD_LightOff")
        self.assertEqual(ll.ANIMATE_MAP[41], "CMD_FadeIn")

    def test_streamset_property_one_is_the_complete_message(self):
        sets = ll.ds1_streamsets()
        ws = sets["49C89E81-C8DD64C3-4B544E45-4B53574F"]
        self.assertEqual(ws["complete"], "mm_g_checkpoint_workshop")


if __name__ == "__main__":
    unittest.main()
