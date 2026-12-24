"""Build the shared marble firmware with the DarwinBoot handoff."""
from pathlib import Path
import subprocess
import sys

from build_pac_uefi import build_applications, DEVICE
from marble_sources import stage_shared_build, stage_shared


def build(out):
    stack = stage_shared_build(out / 'firmware-stack')
    subprocess.run(['patch', '-s', '-p1', '-i', str(DEVICE / 'patches/UniXNU/apple-boot-splash.patch')],
                   cwd=stack, check=True)
    loader = stage_shared('DarwinBoot', stack / 'drivers/DarwinBoot')
    subprocess.run(['git', 'apply', str(DEVICE / 'patches/DarwinBoot/board.patch')],
                   cwd=loader, check=True)
    subprocess.run(['patch', '-s', '-p1', '-i', str(DEVICE / 'patches/DarwinBoot/apple-boot-splash.patch')],
                   cwd=loader, check=True)
    return build_applications(out, DEVICE / 'firmware', stack)


if __name__ == '__main__':
    print(build(Path(sys.argv[1]).resolve()))
