"""Verify the original USB baseline and compare a rebuilt kernel or package offline."""
import argparse
import json
from pathlib import Path
import struct

from marble import DEVICE, ROOT, IMAGE, REPORT
from marble_package import compare, file_digest, inventory, verify


def check_hashes(root, files):
    for name, value in files.items():
        if file_digest(root / name) != value:
            raise ValueError(f'Baseline SHA-256 mismatch: {name}')


def compare_kernel(original, candidate):
    if original == candidate:
        return 'identical'
    # The baseline pins this fileset, including the location of LC_UUID.
    start = 0x9360
    if (struct.unpack_from('<II', original, start - 8) != (0x1b, 24) or
            original[:start] != candidate[:start] or original[start + 16:] != candidate[start + 16:]):
        raise ValueError('Kernel differs outside the baseline LC_UUID value')
    return 'LC_UUID changed, all other bytes identical'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, default=ROOT / 'final/apple-usb-v1')
    parser.add_argument('--compare', type=Path, help='Directory containing a rebuilt temporary image')
    args = parser.parse_args()
    spec = json.loads((DEVICE / 'profiles/apple-usb-v1.json').read_text())
    check_hashes(DEVICE, spec['xnu'])
    check_hashes(ROOT, spec['resources'])
    check_hashes(args.baseline, spec['sha256'])
    report = json.loads((args.baseline / REPORT).read_text())
    print(verify(args.baseline, IMAGE, report))
    files = inventory(args.baseline / 'runtime.gpuaddon')
    for name, digest in spec['runtime'].items():
        if files[name][1] != digest:
            raise ValueError(name)
    if args.compare:
        candidate = json.loads((args.compare / REPORT).read_text())
        print(verify(args.compare, IMAGE, candidate))
        for key in ('usb_owner', 'enabled_cpu_affinities', 'boot_args', 'system_source'):
            if report[key] != candidate[key]:
                raise ValueError(f'Different boot configuration: {key}')
        print(compare_kernel((args.baseline / 'kernel.macho').read_bytes(),
                             (args.compare / 'kernel.macho').read_bytes()))
        print(compare(files, inventory(args.compare / 'runtime.gpuaddon')))


if __name__ == '__main__':
    main()
