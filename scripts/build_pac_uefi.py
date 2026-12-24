#!/usr/bin/env python3
"""Build the board firmware and pack the boot image."""
import gzip
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tomllib

from prepare_firmware import prepare as prepare_firmware

DEVICE = Path(__file__).resolve().parents[1]


def build_applications(out, platform, stack):
    if platform.resolve() == (DEVICE / 'firmware').resolve():
        prepare_firmware()
    out.mkdir(parents=True, exist_ok=True)
    firmware = platform / 'Mu-Silicium'
    edk = firmware / 'Mu_Basecore'
    tools, conf = edk / 'BaseTools', out / 'Conf'
    conf.mkdir(exist_ok=True)
    for name in ('target', 'tools_def', 'build_rule'):
        path = conf / (name + '.txt')
        if not path.exists():
            shutil.copyfile(tools / 'Conf' / (name + '.template'), path)
    packages = [edk, DEVICE / 'package', stack / 'package', stack / 'drivers/DarwinBoot',
                firmware, firmware / 'Common/Mu', firmware / 'Silicon/Silicium']
    env = dict(os.environ, WORKSPACE=str(out), EDK_TOOLS_PATH=str(tools), CONF_PATH=str(conf),
               PACKAGES_PATH=os.pathsep.join(map(str, packages)), PYTHON_COMMAND=sys.executable,
               CLANG_BIN=str(platform / 'bin') + '/',
               PATH=os.pathsep.join([str(tools / 'BinWrappers/PosixLike'),
                                     str(tools / 'Source/C/bin'), os.environ['PATH']]))
    with (out / 'build.log').open('w') as log:
        subprocess.run(['build', '-p', 'MarblePkg/MarbleBoot.dsc', '-a', 'AARCH64',
                        '-b', 'RELEASE', '-t', 'CLANGPDB', '-n', '8'],
                       cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    binaries = out / 'Build/MarbleBoot/RELEASE_CLANGPDB/AARCH64'
    return binaries


def pack_boot_image(out, platform, payload, name):
    # The reserved panic log starts at 0xb7000000.
    if len(payload) > 0xb7000000 - 0xa8000000:
        raise RuntimeError('Payload reaches the marble panic-log reservation')
    firmware = platform / 'Mu-Silicium'
    spec = tomllib.loads((firmware / 'Resources/Configs/marble.toml').read_text())
    fd = firmware / 'Build/marblePkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd'
    if fd.stat().st_size != spec['uefi_fd']['size']:
        raise RuntimeError('Firmware size differs from the marble board configuration')
    shim_object, shim = out / 'BootShim.elf', out / 'BootShim.bin'
    shim_source = out / 'BootShim.S'
    shutil.copyfile(firmware / 'BootShim/BootShim.S', shim_source)
    subprocess.run(['patch', '--silent', shim_source,
                    DEVICE / 'patches/BootShim/payload-relocation.patch'], check=True)
    subprocess.run([platform / 'bin/clang', '--target=aarch64-linux-gnu', '-c',
                    shim_source, '-o', shim_object,
                    '-DREQUIRES_KERNEL_HEADER=1', f'-DFD_BASE={spec["uefi_fd"]["base"]:#x}',
                    '-DSHIM_BASE=0xa7000000', f'-DFD_SIZE={fd.stat().st_size:#x}',
                    '-DPAYLOAD_BASE=0xa8000000'], check=True)
    subprocess.run([platform / 'bin/llvm-objcopy', '-O', 'binary', shim_object, shim], check=True)
    raw = bytearray(shim.read_bytes() + fd.read_bytes() + payload)
    struct.pack_into('<Q', raw, 16, (len(raw) + 0x1fffff) & ~0x1fffff)
    kernel = out / 'firmware.bin'
    kernel.write_bytes(gzip.compress(raw, 6) + (platform / 'marble_live.dtb').read_bytes())
    output = out / name
    subprocess.run([sys.executable, firmware / 'Resources/Scripts/mkbootimg.py',
                    '--kernel', kernel, '--ramdisk', firmware / 'Resources/ramdisk',
                    '--header_version', str(spec['boot_image']['header_version']), '-o', output], check=True)
    return output
