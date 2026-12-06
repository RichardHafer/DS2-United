import struct
import unittest
from minidump_memory import memory_ranges, read_memory


class MemoryTests(unittest.TestCase):
    def test_normal_dump_and_adjacent_ranges(self):
        data = bytearray(128)
        struct.pack_into("<I", data, 0, 2)
        struct.pack_into("<QII", data, 4, 0x1000, 3, 100)
        struct.pack_into("<QII", data, 20, 0x1003, 3, 110)
        data[100:103], data[110:113] = b"abc", b"def"
        ranges = memory_ranges(data, {5: [(0, 36)]})
        self.assertEqual(read_memory(data, ranges, 0x1001, 4), b"bcde")
        self.assertIsNone(read_memory(data, ranges, 0x1000, 7))

    def test_full_dump(self):
        data = bytearray(128)
        struct.pack_into("<QQQQQQ", data, 0, 2, 100, 0x2000, 3, 0x3000, 3)
        data[100:106] = b"abcdef"
        ranges = memory_ranges(data, {9: [(0, 48)]})
        self.assertEqual(read_memory(data, ranges, 0x3000, 3), b"def")
        self.assertIsNone(read_memory(data, ranges, 0x2000, 4))

    def test_invalid_count_and_capture(self):
        data = bytearray(32)
        struct.pack_into("<I", data, 0, 10)
        with self.assertRaises(ValueError):
            memory_ranges(data, {5: [(0, 20)]})
        struct.pack_into("<IQII", data, 0, 1, 0x1000, 4, 31)
        self.assertEqual(memory_ranges(data, {5: [(0, 20)]}), [])


if __name__ == "__main__":
    unittest.main()
