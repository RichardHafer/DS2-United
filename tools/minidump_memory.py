"""Read captured address ranges from full and ordinary Windows minidumps."""
import struct


def memory_ranges(data, streams):
    ranges = []

    def add(address, size, offset):
        if size and 0 <= offset <= len(data) and size <= len(data) - offset:
            ranges.append((address, size, offset))

    for offset, length in streams.get(9, []):
        if length < 16:
            raise ValueError("Truncated Memory64ListStream")
        count, position = struct.unpack_from("<QQ", data, offset)
        if count > (length - 16) // 16:
            raise ValueError("Invalid Memory64ListStream count")
        for i in range(count):
            address, size = struct.unpack_from("<QQ", data, offset + 16 + 16 * i)
            add(address, size, position)
            position += size
    for offset, length in streams.get(5, []):
        if length < 4:
            raise ValueError("Truncated MemoryListStream")
        count, = struct.unpack_from("<I", data, offset)
        if count > (length - 4) // 16:
            raise ValueError("Invalid MemoryListStream count")
        for i in range(count):
            address, size, position = struct.unpack_from("<QII", data, offset + 4 + 16 * i)
            add(address, size, position)
    return ranges


def read_memory(data, ranges, address, size):
    if size < 0:
        return None
    out = bytearray()
    while len(out) < size:
        current = address + len(out)
        hit = next(((base, length, offset) for base, length, offset in ranges
                    if base <= current < base + length), None)
        if hit is None:
            return None
        base, length, offset = hit
        count = min(size - len(out), base + length - current)
        out.extend(data[offset + current - base:offset + current - base + count])
    return bytes(out)
