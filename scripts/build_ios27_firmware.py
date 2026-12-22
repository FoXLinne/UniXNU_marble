"""Build the shared marble firmware with the 24B119 DarwinBoot handoff."""
from pathlib import Path
import subprocess
import sys

from build_pac_uefi import build_applications, DEVICE
from marble_sources import stage_ios18_build, stage_ios18


def build(out):
    stack = stage_ios18_build(out / 'firmware-stack')
    subprocess.run(['patch', '-s', '-p1', '-i', str(DEVICE / 'patches/UniXNU/apple-boot-splash.patch')],
                   cwd=stack, check=True)
    loader = stage_ios18('DarwinBoot', stack / 'drivers/DarwinBoot')
    subprocess.run(['git', 'apply', str(DEVICE / 'patches/DarwinBoot/ios27-24B119.patch')],
                   cwd=loader, check=True)
    subprocess.run(['patch', '-s', '-p1', '-i', str(DEVICE / 'patches/DarwinBoot/apple-boot-splash.patch')],
                   cwd=loader, check=True)
    return build_applications(out, DEVICE / 'firmware', stack)


if __name__ == '__main__':
    print(build(Path(sys.argv[1]).resolve()))
