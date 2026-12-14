#!/usr/bin/env python3
"""Rebuild marble drivers and relink the iOS 18 release kernel with NativeMetal and Iris."""
import argparse
import json
import subprocess
import sys
import tomllib
from pathlib import Path

from build_ios18_arm64e import DEVICE, PROFILE, build_board, build_platform, prepare, release
from build_ios18_gpu import kernel as build_gpu, sha
from build_ios18_storage import build as build_storage
from marble_sources import stage_ios18

OLD_PREFIX = '/Volumes/Extra/https-github-com-oosexgang-hackios-xnu'
NEW_PREFIX = str(DEVICE.parents[1])
LLVM = Path('/opt/homebrew/opt/llvm/bin')


def rewrite_path(value: str) -> str:
    return value.replace(OLD_PREFIX, NEW_PREFIX)


def compile_from_record(record_path: Path, source: Path, obj: Path, extra_flags: list[str], env: dict, log):
    record = json.loads(record_path.read_text().strip().rstrip(','))
    directory = rewrite_path(record['directory'])
    rec_file = record['file']
    command = []
    args = iter(record['arguments'])
    for arg in args:
        if arg == rec_file:
            command.append(str(source))
        elif arg in ('-o', '-MF', '-MT', '-MJ'):
            next(args)
            if arg == '-o':
                command += ['-o', str(obj)]
        elif arg != '-flto' and not arg.startswith('-O'):
            command.append(rewrite_path(arg))
    command += extra_flags
    subprocess.run(command, cwd=directory, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=DEVICE.parents[1] /
                        'outputs/UniXNU_marble/ios18-port/native-metal/kernel')
    out = parser.parse_args().output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    base = DEVICE.parents[1] / 'outputs/UniXNU_marble/ios18-port/power-v62-ios18/build'
    profile = tomllib.loads(PROFILE.read_text())
    tree, env = prepare(base, DEVICE / 'ios18/source', base / 'stack', profile)
    boot_dir = tree / 'build/marble-boot'

    for name in ('ipsw', 'stack', 'XnuPrelink', 'tree', 'xnu'):
        link = out / name
        target = (base / name).resolve()
        if link.is_symlink() or link.exists():
            if link.resolve() != target:
                if not link.is_symlink():
                    raise SystemExit(f'Existing path conflicts with build input: {link}')
                link.unlink()
                link.symlink_to(target)
        else:
            link.symlink_to(target)

    build_platform(tree, out, env)
    dev_records = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    c_rec = dev_records / 'bsd/DEVELOPMENT/kern_exec.o.json'
    cxx_rec = dev_records / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    # Recreate panel commands, USB bindings and radio objects before the optimized pass.
    for name in ('SoftwareAES', 'AppleKeyStoreState'):
        stage_ios18(name, base / name)
    stage_ios18('RamBlock', base / 'NativeRamBlock')
    subprocess.run([sys.executable, DEVICE / 'ios18/sources/QcomIris/tools/fetch-sources.py'], check=True)
    build_gpu(base, source=base / 'stack')
    build_storage(tree, base / 'IOStorageFamily-323', base / 'NativeRamBlock')
    build_board(tree, env)
    smmu_src = DEVICE / 'ios18/sources/ArmSmmu4K'
    iris_src = DEVICE / 'ios18/sources/QcomIris'
    iris_linux = iris_src / 'deps/linux/drivers/media/platform/qcom/iris'

    boot_out = out / 'marble-boot'
    boot_out.mkdir(exist_ok=True)
    boot_flags = [
        '-O2', '-g', '-fno-sanitize=signed-integer-overflow', '-DMARBLE_IOS18_GPU=1',
        '-UDEVELOPMENT', '-UDEBUG', '-USCHED_HYGIENE_DEBUG', '-DRELEASE=1',
        '-Wno-error', '-Wno-c99-designator', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-missing-include-dirs', '-Wno-unused-parameter', '-Wno-overloaded-virtual',
        '-Wno-missing-prototypes', '-Wno-cast-align', '-Wno-atomic-implicit-seq-cst',
        '-I', str(boot_dir),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(DEVICE / 'package'),
        '-I', str(DEVICE / 'package/MarblePkg/Include'),
        '-I', str(DEVICE / 'ios18/source/package/UniXNUPkg/Include'),
    ]
    boot_sources = [
        DEVICE / 'package/MarbleSystemOS.c',
        DEVICE / 'package/MarbleMetal.c',
        DEVICE / 'package/MarbleAppPublication.c',
        DEVICE / 'package/MarbleUiPolicy.c',
        DEVICE / 'package/MarbleCpu.cpp',
        DEVICE / 'package/MarbleAudio.cpp',
        DEVICE / 'package/MarbleButtons.cpp',
        DEVICE / 'package/MarbleScanout.cpp',
        DEVICE / 'package/MarbleBacklight.cpp',
        DEVICE / 'package/MarbleUsb.cpp',
        DEVICE / 'package/KeyStoreEvents.cpp',
        DEVICE / 'package/RootWatchdogPolicy.c',
        DEVICE / 'ios18/sources/GopFramebuffer/NativeLegacyDisplay.cpp',
        DEVICE / 'package/MarbleVideoCc.c',
        DEVICE / 'package/MarbleAppsSmmu.c',
        DEVICE / 'package/MarbleVideoFirmware.c',
        DEVICE / 'package/MarbleVideo.cpp',
        DEVICE / 'package/MarbleVideoToolbox.cpp',
        iris_linux / 'iris_vpu_buffer.c',
        iris_src / 'src/IrisBuffers.c',
        iris_src / 'src/IrisCore.c',
        iris_src / 'src/IrisHfi.c',
        iris_src / 'src/IrisIova.c',
        iris_src / 'src/IrisMmu.c',
        iris_src / 'src/IrisSession.c',
        iris_src / 'src/IrisSystem.c',
        iris_src / 'src/IrisVpu.c',
        iris_src / 'kernel/IrisMedia.cpp',
        iris_src / 'kernel/VtHost.cpp',
        iris_src / 'kernel/VtParavirt.cpp',
    ]
    boot_flags += [
        '-I', str(smmu_src),
        '-I', str(iris_src / 'include'),
        '-I', str(iris_src / 'shim'),
        '-I', str(iris_src / 'kernel'),
        '-I', str(iris_linux),
    ]
    late_boot_sources = {'MarbleBacklight.cpp', 'MarbleUsb.cpp', 'NativeLegacyDisplay.cpp', 'VtParavirt.cpp'}
    updated_boot_objs = []
    with (boot_out / 'compile.log').open('w') as log:
        for src in boot_sources:
            obj = boot_out / (src.stem + '.o')
            print('BOOT:', src.name, flush=True)
            rec = c_rec if src.suffix == '.c' else cxx_rec
            compile_from_record(rec, src, obj, boot_flags, env, log)
            if src.name in late_boot_sources:
                late = obj.with_suffix('.late.o')
                subprocess.run([LLVM / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                                '--globalize-symbol=__GLOBAL__sub_I_' + src.name,
                                obj, late], check=True)
                obj = late
            updated_boot_objs.append(obj)

    boot_archive = boot_dir / 'libMarbleBoot.a'
    subprocess.run(['xcrun', 'ar', 'r', boot_archive, *updated_boot_objs], check=True)
    release(tree, out, env, profile)

    subprocess.run([sys.executable, DEVICE / 'scripts/build_ios18_arm64e.py', 'prelink', '--output', out],
                   env=env, check=True)
    fileset = out / 'kernel.fileset.macho'
    manifest = {
        'kernel': str(fileset),
        'kernel_sha256': sha(fileset),
        'native_sha256': sha(out / 'kernel.native.macho'),
    }
    (out / 'kernel-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
