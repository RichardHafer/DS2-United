"""DS1 to DS2 collision and NAV conversion: synthetic NAV checks, retail round trips when the games are present."""
from pathlib import Path
import struct
import sys
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import ds1_to_ds2_nav as nav  # noqa: E402
import ds1_to_ds2_collision as col  # noqa: E402

DS1_WORKSHOP = Path(r"W:/SteamLibrary/steamapps/common/Dead Space/ch01_flt/ch01_flt/workshop_z01.str")


def box_room(x0, x1, z0, z1, y=0.0, h=3.0, open_side=None):
    """Floor, ceiling and walls of a box room as triangles; open_side 'x1' leaves that wall out."""
    def quad(a, b, c, d):
        return [[a, b, c], [a, c, d]]
    t = quad((x0, y, z0), (x0, y, z1), (x1, y, z1), (x1, y, z0))
    t += quad((x0, y + h, z0), (x1, y + h, z0), (x1, y + h, z1), (x0, y + h, z1))
    walls = {"x0": quad((x0, y, z0), (x0, y + h, z0), (x0, y + h, z1), (x0, y, z1)),
             "x1": quad((x1, y, z0), (x1, y, z1), (x1, y + h, z1), (x1, y + h, z0)),
             "z0": quad((x0, y, z0), (x1, y, z0), (x1, y + h, z0), (x0, y + h, z0)),
             "z1": quad((x0, y, z1), (x0, y + h, z1), (x1, y + h, z1), (x1, y, z1))}
    for k, w in walls.items():
        if k not in (open_side or ()):
            t += w
    return np.array(t, np.float64)


def zone(tris, nodes=()):
    return {"tris": tris, "nodes": np.array(nodes, np.float64).reshape(-1, 3), "edges": []}


class NavTests(unittest.TestCase):
    def test_single_room(self):
        zones = {"a_z01": zone(box_room(0, 6, 0, 4), [(3, 0, 2)])}
        blob, rep = nav.build_zone_nav("a_z01", zones)
        self.assertEqual(nav.check_ds2(blob), [])
        self.assertEqual(rep["portal_edges"], 0)
        g = nav.nv.read_collection(blob).graphs()[0]
        lo, hi = g.bbox[:3], g.bbox[3:]
        # the mesh keeps the agent radius off the walls
        self.assertAlmostEqual(lo[0], 0.5, delta=0.26)
        self.assertAlmostEqual(hi[0], 5.5, delta=0.26)
        self.assertEqual(rep["coverage"]["on_mesh"], 1)

    def test_seam_gets_portals_on_both_sides(self):
        zones = {"a_z01": zone(box_room(0, 6, 0, 4, open_side=("x1",)), [(3, 0, 2)]),
                 "b_z01": zone(box_room(6, 12, 0, 4, open_side=("x0",)), [(9, 0, 2)])}
        ga = nav.build_zone_nav("a_z01", zones)
        gb = nav.build_zone_nav("b_z01", zones)
        for blob, rep in (ga, gb):
            self.assertEqual(nav.check_ds2(blob), [])
            self.assertGreater(rep["portal_edges"], 0)
            self.assertGreater(rep["portal_areas"], 0)
        ea = [e for a in nav.nv.read_collection(ga[0]).graphs()[0].areas for e in a.edges if e.portal]
        eb = [e for a in nav.nv.read_collection(gb[0]).graphs()[0].areas for e in a.edges if e.portal]
        xa = max(e.pos[0] for e in ea)
        xb = min(e.pos[0] for e in eb)
        # the gap is inside NavPower's 2 m join distance and not zero
        self.assertGreater(xb - xa, 0.0001)
        self.assertLessEqual(xb - xa, 2.0)

    def test_one_shared_edge_per_pair(self):
        # hallB_z01 areas 72-74 of the 28.11. hang: bumpy 0.25 m strips sharing four edges each
        ys = [-303.0, -302.985, -302.97, -302.985, -303.0]

        def strip(x0, x1):
            left = [(x0, y, 44.0 + 0.25 * k) for k, y in enumerate(ys)]
            right = [(x1, y, 44.0 + 0.25 * k) for k, y in enumerate(ys)]
            return [tuple(nav.nv.f32(c) for c in p) for p in left + right[::-1]]
        polys = [strip(2.5, 2.75), strip(2.75, 3.0), strip(3.0, 3.25)]
        g = nav.ds2_collection([nav.ds2_area(p) for p in polys]).graphs()[0]
        self.assertTrue(any("shares 4 edges" in p for p in nav.obstacle_mesh_problems(g)))
        fixed = nav.single_shared_edges(polys)
        blob = nav.nv.write_collection(nav.ds2_collection([nav.ds2_area(p) for p in fixed]))
        self.assertEqual(nav.check_ds2(blob), [])

    def test_area_flags(self):
        a = nav.ds2_area([(0, 0, 0), (0, 0, 1), (1, 0, 1), (1, 0, 0)], {1})
        self.assertEqual(a.flags[0], 4 | (0xFFFF << 7))
        self.assertEqual(a.flags[1], 0x1100 | (1 << 26))
        self.assertGreaterEqual(a.flags[2] >> 24, 2)


class CollisionTests(unittest.TestCase):
    @unittest.skipUnless(DS1_WORKSHOP.exists() and col.DS2_WORK.exists(), "needs the DS1 and DS2 installs")
    def test_workshop(self):
        tpl = col.Templates(col.load_donors())
        for meta, data in col.zone_collision_assets(DS1_WORKSHOP):
            out, report, val = col.convert_data(data, tpl, {})
            self.assertEqual(val["problems"], [])
            self.assertEqual(val["geometry"]["missing"], 0)
            self.assertEqual(out[:8], struct.pack("<II", 0x57E0E057, 0x10C0C010))
            self.assertTrue(all(r["mopp"]["ok"] for r in report if "mopp" in r))


if __name__ == "__main__":
    unittest.main()
