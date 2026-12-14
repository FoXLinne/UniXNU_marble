#!/usr/bin/env python3
"""Copy marble's iOS 18 sources into a build directory."""
import argparse
from pathlib import Path

from marble_sources import DEVICE, stage_ios18_stack, stage_ios18


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os', choices=('18',), default='18')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    outputs = DEVICE.parents[1] / 'outputs/UniXNU_marble'
    output = (args.output or outputs / 'ios18_arm64e').resolve()
    output.mkdir(parents=True, exist_ok=True)
    stage_ios18_stack(output / 'stack')
    for name in ('XnuPrelink', 'RamBlock', 'SoftwareAES', 'AppleKeyStoreState', 'GopFramebuffer'):
        stage_ios18(name, output / ('NativeRamBlock' if name == 'RamBlock' else name))
    print(output)


if __name__ == '__main__':
    main()
