"""Verify native state-setting branch contracts and exact catalog boundaries."""
import re
import struct
import unittest
from pathlib import Path
import build_versus_listeners as catalog

ROOT = Path(__file__).resolve().parents[1]


class Contracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = Path("D:/SteamLibrary/steamapps/common/Dead Space 2/work/pc_image/ds2_pc_image_2026-10-09.bin").read_bytes()
        cls.mixed, cls.records = catalog.collect()

    def test_every_runtime_guard_matches_retail(self):
        text = (ROOT / "src/runtime_coop_versus_listeners.inc").read_text(encoding="utf-8")
        guards = re.findall(r"\{0x([A-F0-9]+),(\d+),\{([^}]+)\}\}", text)
        self.assertEqual(len(guards), 16)
        for address, size, data in guards:
            start = int(address, 16) - 0x400000
            expected = bytes(int(v, 16) for v in data.split(","))
            self.assertEqual(len(expected), int(size))
            self.assertEqual(self.image[start:start + int(size)], expected, address)

    def test_primary_vtables_are_constructor_proven(self):
        text = (ROOT / "src/coop_versus_native_classes.h").read_text(encoding="utf-8")
        rows = re.findall(r'\{Hash\("([^"]+)"\),0x([A-F0-9]+),0x([A-F0-9]+)\}', text)
        self.assertEqual(len(rows), 11)
        for name, vt, store in rows:
            address = int(store, 16) - 0x400000
            self.assertEqual(self.image[address:address + 6], b'\xC7\x06' + struct.pack('<I', int(vt, 16)), name)
        # These valid retail classes would be rejected by the generic query-shape filter.
        for name in ("KeyLock", "UIMPObjectiveIndicator", "SimpleOneTimeDoor", "Switch", "SimplePressAndHoldSwitch", "ObjectiveEntry"):
            vt = next(int(v, 16) for n, v, s in rows if n == name)
            fn = struct.unpack_from('<I', self.image, vt + 16 - 0x400000)[0]
            head = self.image[fn - 0x400000:fn - 0x400000 + 6]
            self.assertFalse(head.startswith((bytes.fromhex('8B 54 24 04 B0 01'), bytes.fromhex('81 7C 24 04'), bytes.fromhex('8B 44 24 04 3D'))), name)

    def test_existing_paths_are_not_reclassified_as_missing(self):
        self.assertEqual(len(self.mixed), 24)
        once = {(r["map"], r["message"]) for r in self.mixed if r["prior_objonce"]}
        self.assertEqual(once, {(2, "obj_5_new"), (6, "key_lock_obj1_cables_complete"),
                               (6, "key_lock_obj2_circuit_complete"), (6, "key_lock_obj4_monitor_complete")})
        self.assertTrue(all((r["map"], r["message"]) not in once for r in self.records))
        titan = next(r for r in self.mixed if r["message"] == "spawn_base_3")
        self.assertEqual([r["path"] for r in titan["listeners"]], ["existing-split-manager"])
        added = [(r["map"], r["message"]) for r in self.mixed if r["objonce"] and not r["prior_objonce"]]
        self.assertEqual(added, [(4, "spawn_coordinates")])

    def test_exact_state_catalog(self):
        self.assertEqual(len(self.records), 41)
        self.assertEqual({r["map"] for r in self.records}, {0, 1, 2, 3, 4})
        self.assertTrue(all(r["cls"] not in {"FuncSpawn", "MultiManager", "MultiRemoveTarget", "OrEventGate"} for r in self.records))
        self.assertEqual((ROOT / "src/generated_versus_listeners.h").read_text(encoding="utf-8"), catalog.render(self.records))

    def test_solar_ui_gates_are_cosmetic_fanout(self):
        gates = [listener for row in self.mixed if row["map"] == 4 for listener in row["listeners"] if listener["cls"] == "OrEventGate"]
        self.assertEqual(len(gates), 65)
        self.assertTrue(all(len(g["outputs"]) == 1 and "_ui_mp_objectives_5_" in g["outputs"][0] for g in gates))
        self.assertTrue(all(g["output_receivers"] and all(r["cls"] == "NetExecuteVFX" for r in g["output_receivers"]) for g in gates))


if __name__ == "__main__":
    unittest.main()
