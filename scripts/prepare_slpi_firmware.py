#!/usr/bin/env python3
"""Validate and join the unmodified split SLPI image for the marble board."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

BASE, LIMIT = 0x88000000, 0x89900000

def join(directory, reference=None):
    def read(name):
        blob = (directory / name).read_bytes()
        if reference and (reference / name).read_bytes() != blob:
            raise ValueError(f'{name} differs from stock ROM')
        return blob

    mdt = read('slpi2.mdt')
    if len(mdt) < 52 or mdt[:6] != b'\x7fELF\x01\x01':
        raise ValueError('expected little-endian ELF32')
    offset, = struct.unpack_from('<I', mdt, 28)
    stride, count = struct.unpack_from('<HH', mdt, 42)
    if stride != 32 or not 2 < count <= 64 or offset < 52 or offset + stride * count > len(mdt):
        raise ValueError('invalid program table')
    pieces, loads, hashes = [], [], []
    for i in range(count):
        typ, start, _, phys, size, mem, flags, _ = struct.unpack_from('<8I', mdt, offset + stride*i)
        if i == 0 and (typ != 0 or start or size != offset + stride*count):
            raise ValueError('unexpected header layout')
        if start + size > LIMIT - BASE:
            raise ValueError('invalid segment file bounds')
        if size:
            blob = read(f'slpi2.b{i:02d}')
            if len(blob) != size:
                raise ValueError(f'wrong file size for segment {i}')
            pieces.append((start, blob))
        if flags & 0x07000000 == 0x02000000:
            if not size: raise ValueError('empty hash segment')
            hashes.append(blob)
        elif typ == 1 and mem:
            if size > mem or not BASE <= phys < phys + mem <= LIMIT or not flags & 0x08000000:
                raise ValueError(f'invalid load range or flags for segment {i}')
            loads.append((phys, phys+mem))
    if len(hashes) != 1 or pieces[0][1] + hashes[0] != mdt:
        raise ValueError('MDT does not match header and hash pieces')
    loads.sort()
    if not loads or loads[0][0] != BASE or loads[-1][1] != LIMIT or any(a[1] > b[0] for a,b in zip(loads,loads[1:])):
        raise ValueError('unexpected memory span or overlapping load segments')
    data = bytearray()
    for at, blob in sorted(pieces):
        if at < len(data): raise ValueError('overlapping file pieces')
        data.extend(bytes(at-len(data)))
        data.extend(blob)
    return data, dict(sha256=hashlib.sha256(data).hexdigest(), file_bytes=len(data),
                      metadata_sha256=hashlib.sha256(mdt).hexdigest(), headers=count,
                      files=len(pieces), loads=len(loads), base=hex(BASE), limit=hex(LIMIT),
                      reference_compared=reference is not None)

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', required=True, type=Path)
    parser.add_argument('--reference', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    data, info = join(args.directory, args.reference)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)
    print(json.dumps(info,indent=2))
