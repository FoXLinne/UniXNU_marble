"""Read the board runtime addon as a path-to-resource mapping."""
import struct
import zlib


def unpack_addon(path):
    blob = path.read_bytes()
    if blob[:8] != b'NGPUADD2':
        raise ValueError('expected NGPUADD2 addon')
    entries, at = {}, 24
    for _ in range(struct.unpack_from('<I', blob, 8)[0]):
        length, mode, size, packed = struct.unpack_from('<IIQQ', blob, at)
        at += 24
        name = blob[at:at + length - 1].decode()
        at += (length + 7) & ~7
        data = zlib.decompress(blob[at:at + packed])
        at += (packed + 7) & ~7
        if len(data) != size:
            raise ValueError(name)
        entries[name] = (mode, data)
    if at != len(blob):
        raise ValueError('trailing addon bytes')
    return entries
