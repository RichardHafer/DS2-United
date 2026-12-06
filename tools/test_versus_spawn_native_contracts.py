"""Check the exact retail FuncSpawn entry/return ABI and GUID propagation."""
import re
import unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]


class Contracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image=Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work/pc_image/ds2_pc_image_2026-10-09.bin").read_bytes()
        cls.source=(ROOT/"src/runtime_coop_versus_spawns.inc").read_text(encoding="utf-8")
    def at(self,address,size):return self.image[address-0x400000:address-0x400000+size]
    def test_entries(self):
        for name,address in (("Handler",0xECB1D0),("Done",0xEBA610),("Lookup",0x776440),("BaseHandle",0x7CF6C0)):
            value=re.search(r"k"+name+r"Bytes\[\]=\{([^}]+)\}",self.source).group(1)
            expected=bytes(int(v,16) for v in value.split(','))
            self.assertEqual(self.at(address,len(expected)),expected)
    def test_returns_and_guid(self):
        for address in (0xECB1F6,0xECB274,0xECB296,0xECB425,0xECB4AD,0xEBA6E2):
            self.assertEqual(self.at(address,3),b'\xC2\x04\x00')
        self.assertEqual(self.at(0x84A54D,6),bytes.fromhex('8D 51 0C 89 50 0C'))
        self.assertEqual(self.at(0x7CF28D,11),bytes.fromhex('8B 4B 0C 8B 11 89 56 24 8B 51 04'))
        self.assertEqual(self.at(0xEBA6D4,6),bytes.fromhex('56 E8 D6 C1 89 FF'))


if __name__=='__main__':unittest.main()
