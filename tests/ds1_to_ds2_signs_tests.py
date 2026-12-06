"""Checks for the DS1 sign text pass (read-only on game files)."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import ds1_to_ds2_signs as signs  # noqa: E402

DS2_MM = signs.E / "geometry/out/workshop_z01/workshop_z01.meta.xml_4b94f049.MetaModel"
DS1_MM = signs.DS1_CACHE / "workshop_z01/MetaModel/1116_workshop_z01.mm"


@unittest.skipUnless(DS2_MM.is_file() and DS1_MM.is_file(), "converted workshop or DS1 cache missing")
class SignTests(unittest.TestCase):
    def test_metamodels_rewrite_identically(self):
        for p in (DS2_MM, DS1_MM):
            d = p.read_bytes()
            self.assertEqual(signs.MetaModel(d).write(), d)

    def test_text_parts_append(self):
        parts = signs.text_parts(DS1_MM.read_bytes())
        self.assertEqual([p["strings"] for p in parts],
                         [["Sign_fltText10A", "Sign_fltText10B"], ["Sign_fltText09A", "Sign_fltText09B"]])
        mm = signs.MetaModel(DS2_MM.read_bytes())
        old = mm.parts_view()
        for k, p in enumerate(parts):
            mm.add_text_parts([dict(p, name="opt_part%d" % (4 + k))])
        new = mm.write()
        back = signs.MetaModel(new)
        view = back.parts_view()
        self.assertEqual([p["name"] for p in view[:3]], [p["name"] for p in old])
        self.assertEqual([p["attrs"] for p in view[:3]], [p["attrs"] for p in old])
        text = [p for p in view if p["class"] == "TextVFXPart"]
        self.assertEqual(len(text), 2)
        xform = [a for a in text[0]["attrs"] if a["type"] == signs.T_MATRIX][0]
        self.assertEqual((xform["name"], xform["hash"]), ("XFORM", signs.XFORM_HASH))
        self.assertAlmostEqual(struct.unpack_from("<f", xform["value"], 48)[0], 73.852, places=3)
        ref = [a for a in text[1]["attrs"] if a["type"] == signs.T_REF][0]["value"]
        self.assertEqual(struct.unpack_from("<8I", ref)[1:7], (0x8243075D, signs.VFX_TYPE) + (0x8243075D,) * 4)
        # a second rewrite of the extended file is stable
        self.assertEqual(signs.MetaModel(new).write(), new)

    def test_lh2_layout(self):
        t = signs.build_lh2({signs.hash65599("Sign_fltText10A"): "To Tram Control Room", 5: "x"})
        magic, total, w8, zero, count, cols = struct.unpack_from("<4sIIIII", t, 0)
        self.assertEqual((magic, total, w8, count, cols), (b"LCH2", len(t), 0x40000001, 2, 1))
        keys = struct.unpack_from("<2I", t, 0x20)
        self.assertEqual(list(keys), sorted(keys))
        self.assertEqual(signs.hash65599("Sign_fltText10A"), 0xAA2E9A69)


if __name__ == "__main__":
    unittest.main()
