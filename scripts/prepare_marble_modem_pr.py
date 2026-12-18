#!/usr/bin/env python3
"""Build the read-only MPSS firmware catalog from marble NON-HLOS /image/modem_pr."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import struct

# name[128] relative to /readonly/firmware/image, offset, size, SHA256.
RECORD = struct.Struct('<128sII32s')
HEADER = struct.Struct('<8sII')
MAGIC = b'MPRFS001'


def build(root):
    root = root.resolve(strict=True)
    paths = sorted(p for p in root.rglob('*') if p.is_file())
    count = len(paths)
    if not 0 < count <= 512:
        raise ValueError('Invalid number of firmware files')
    base = HEADER.size + RECORD.size * count
    directory = bytearray(HEADER.pack(MAGIC, count, base))
    image = bytearray()
    names = set()
    for path in paths:
        relative = path.relative_to(root)
        name = ('modem_pr/' + relative.as_posix()).encode('ascii')
        if (path.is_symlink() or path.resolve() != path or len(name) >= 128 or
                not re.fullmatch(rb'[a-zA-Z0-9_.+/-]+', name) or name.lower() in names or
                path.suffix.lower() not in {'.mbn', '.txt', '.dig', '.md5sum'}):
            raise ValueError(f'Unexpected firmware file {relative}')
        names.add(name.lower())
        data = path.read_bytes()
        if len(data) > 4 * 1024**2 or len(image) + len(data) > 64 * 1024**2:
            raise ValueError(f'Oversized file {relative}')
        directory.extend(RECORD.pack(name, base + len(image), len(data), sha256(data).digest()))
        image.extend(data)
    return bytes(directory), image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('modem_pr', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    directory, image = build(args.modem_pr)
    with args.output.open('wb') as fp:
        fp.write(directory)
        fp.write(image)
    print('files', HEADER.unpack_from(directory)[1], 'index_bytes', len(directory),
          'total', len(directory)+len(image), 'index_sha256', sha256(directory).hexdigest(),
          'image_sha256', sha256(directory+image).hexdigest())


if __name__ == '__main__':
    main()
