"""Verify native objective signatures, vtable slots and return cleanup offline."""
import re
import struct
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
IMAGE = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work/pc_image/ds2_pc_image_2026-10-09.bin")


class RetailContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = IMAGE.read_bytes()
        cls.source = (ROOT / "src/runtime_coop_versus_objectives.inc").read_text(encoding="utf-8")

    def at(self, address, count):
        return self.image[address-0x400000:address-0x400000+count]

    def test_exact_native_prefixes(self):
        functions = {"Pickup":0xDEF210,"Use":0xDCE140,"Drop":0xDD79A0,"Unlock":0xBB4670,
                     "ItemPickup":0xDEF170,"Consume":0xDC0000,"Hide":0xDA8E50,"Show":0xDC0DC0,"Matrix":0xDBFDC0,"Handle":0x7CF6C0}
        for name, address in functions.items():
            body = re.search(r"k"+name+r"\[\] = \{([^}]+)\}", self.source).group(1)
            expected = bytes(int(word,16) for word in body.split(","))
            with self.subTest(name=name): self.assertEqual(self.at(address,len(expected)),expected)

    def test_vtable_contracts(self):
        for offset, target in [(0x2C,0xDBFDC0),(0x68,0xDA8E50),(0x6C,0xDC0DC0),(0x1F0,0xDD79A0)]:
            self.assertEqual(struct.unpack("<I",self.at(0x1B4EAC0+offset,4))[0],target)

    def test_return_cleanup(self):
        for address, expected in [(0xDEF206,b"\xC2\x08\x00"),(0xDC009D,b"\xC3"),
                                  (0xDD79F4,b"\xC2\x04\x00"),(0xBB47ED,b"\xC2\x08\x00")]:
            with self.subTest(address=hex(address)): self.assertEqual(self.at(address,len(expected)),expected)


if __name__ == "__main__":
    unittest.main()
