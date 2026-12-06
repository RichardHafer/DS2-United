"""DS1 -> DS2 render geometry converter: retail DS2 round trip and a DS1 zone conversion (read only)."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import ds1_to_ds2_geo as g  # noqa: E402

DS2_ZONE = g.WORK / "ds2dat7/ch01_hos/ch01_hos/emergency/hacking_room_z01/hacking_room_z01.str"
DS1_ZONE = Path("W:/SteamLibrary/steamapps/common/Dead Space/ch01_flt/ch01_flt/workshop_z01.str")


@unittest.skipUnless(DS2_ZONE.is_file(), "DS2 work folder not present")
class Ds2RoundTrip(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.res = g.read_archive(DS2_ZONE, {"Mesh", "MeshVolatile", "Material"})

    def test_static_meshes_byte_exact(self):
        vols = {a["rid"]: a["data"] for a in self.res if a["type"] == "MeshVolatile"}
        n = 0
        for a in self.res:
            if a["type"] != "Mesh" or g.u32(a["data"], 0x38):
                continue
            vol = vols[~a["rid"] & 0xFFFFFFFF]
            self.assertEqual(g.write_v50(g.read_v50(a["data"], vol)), (a["data"], vol), a["path"])
            n += 1
        self.assertGreater(n, 10)

    def test_materials_byte_exact(self):
        for a in self.res:
            if a["type"] == "Material":
                self.assertEqual(g.write_v19(g.read_v19(a["data"])), a["data"], a["name"])


@unittest.skipUnless(DS1_ZONE.is_file() and DS2_ZONE.is_file(), "game folders not present")
class Ds1Conversion(unittest.TestCase):
    def test_zone_mesh_geometry_survives(self):
        sys.path.insert(0, str(g.DS1_TOOLS))
        import ds1_level_geo
        import numpy as np
        mesh = next(a for a in g.read_archive(DS1_ZONE, {"Mesh"}) if "\\opt\\export\\" in a["path"])
        m2, v2, _ = g.convert_mesh(mesh["data"])
        self.assertEqual(g.write_v50(g.read_v50(m2, v2)), (m2, v2))
        subs = g.decode_v50(m2, v2)
        geo = ds1_level_geo.read_geo(mesh["data"])
        self.assertEqual(len(subs), len(geo["subs"]))
        for a, b in zip(subs, geo["subs"]):
            self.assertEqual(a["material"], b["material"])
            self.assertTrue(np.array_equal(a["positions"], np.asarray(b["positions"], np.float32)))
            self.assertEqual(len(a["triangles"]), len(b["triangles"]))

    def test_texture_header_version(self):
        h = next(a for a in g.read_archive(DS1_ZONE, {"tg4h"}))["data"]
        out = g.convert_tg4h(h)
        self.assertEqual(g.u16(out, 4), 4)
        self.assertEqual(out[6:], h[6:])


TEMPLATE_DIR = Path("E:/DS1_Work/ds1_to_ds2/geometry/scratch/ds2_templates")


@unittest.skipUnless(DS1_ZONE.is_file() and TEMPLATE_DIR.is_dir(), "DS1 zone or template folder not present")
class Ds1Materials(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bank = g.TemplateBank()
        for p in TEMPLATE_DIR.glob("*.Material"):
            cls.bank.add(p.read_bytes())
        cls.mats = [a for a in g.read_archive(DS1_ZONE, {"Material"}) if a["type"] == "Material"]

    def test_group_ranges_match_template(self):
        # every group range must name the parameters its template group names, alpha templates included
        checked = 0
        for a in self.mats:
            tpl, _ = self.bank.find(g.read_v16(a["data"]))
            if tpl is None:
                continue
            m = g.read_v19(g.convert_material(a["data"], self.bank)[0])
            for (h, f, c, _), (h2, f2, c2, _) in zip(m["groups"], tpl["groups"]):
                self.assertEqual([p["name"] for p in m["params"][f:f + c]],
                                 [p["name"] for p in tpl["params"][f2:f2 + c2]], a["name"])
            checked += 1
        self.assertGreater(checked, 200)

    def test_overlay_parts_get_flag(self):
        keys = g.overlay_material_keys(a["data"] for a in self.mats)
        mesh = next(a for a in g.read_archive(DS1_ZONE, {"Mesh"}) if "\\opt\\export\\" in a["path"])
        m2, v2, _ = g.convert_mesh(mesh["data"], overlay_keys=keys)
        for s in g.decode_v50(m2, v2):
            if s["material"] in keys:
                self.assertTrue(s["flags"] & g.OVERLAY_FLAG)
                self.assertGreater(s["layer"] & 0xFF, 0)


if __name__ == "__main__":
    unittest.main()
