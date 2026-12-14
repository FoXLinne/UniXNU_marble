#!/usr/bin/env python3
"""Build the Marble A725 kernel objects for the 22H384 target."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

DEVICE = Path(__file__).resolve().parents[1]
LLVM = Path('/opt/homebrew/opt/llvm/bin')
PROFILE = json.loads((DEVICE / 'profiles/gpu-22H384.json').read_text())


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_source(tree, source, obj, includes, log):
    record_path = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / (
        'bsd/DEVELOPMENT/kern_exec.o.json' if source.suffix == '.c'
        else 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    command, args = [], iter(record['arguments'])
    for value in args:
        if value == record['file']:
            command.append(str(source))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            next(args)
            if value == '-o':
                command += ['-o', str(obj)]
        elif value != '-flto' and not value.startswith('-O'):
            command.append(value)
    command += ['-O2', '-g', '-fno-sanitize=signed-integer-overflow', '-DMARBLE_IOS18_GPU=1',
                '-Wno-error', '-Wno-c99-designator', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-missing-include-dirs', '-Wno-unused-parameter', '-Wno-overloaded-virtual']
    for path in [tree / '.cache/xnu-work/osfmk', DEVICE / 'package', *includes]:
        command += ['-I', str(path)]
    subprocess.run(command, cwd=record['directory'], stdout=log, stderr=subprocess.STDOUT, check=True)
    magic, cpu, subtype, kind = struct.unpack_from('<4I', obj.read_bytes())
    if (magic, cpu, subtype & 0xffffff, kind) != (0xfeedfacf, 0x100000c, 2, 1):
        raise RuntimeError(f'GPU kernel object requires arm64e: {obj}')


def accelerator_abi(root, obj, out):
    sys.path.insert(0, str(root / 'XnuPrelink'))
    from kc_image import Image
    cache_path = root / 'ipsw/22H384/kernelcache.decompressed'
    original = Image(cache_path.read_bytes())
    if sha(cache_path) != PROFILE['kernelcache_sha256']:
        raise RuntimeError('GPU ABI requires the pinned 22H384 collection')
    fixups = original.fixups()
    vptr, meta = int(PROFILE['vptr'], 16), int(PROFILE['metaclass'], 16)
    # The base constructor calls IOService C2, installs the authenticated base vptr, and returns.
    constructor, destructor = int(PROFILE['constructor'], 16), int(PROFILE['destructor'], 16)
    if struct.unpack('<4I', original.read(constructor, 16)) != tuple(
            int(word, 16) for word in PROFILE['constructor_prefix']):
        raise RuntimeError('22H384 accelerator constructor contract changed')
    raw = obj.read_bytes()
    commands, segments, position = [], [], 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        kind, length = struct.unpack_from('<II', raw, position)
        commands.append((kind, position))
        if kind == 0x19:
            segments.append(position)
        position += length
    sym = next(position for kind, position in commands if kind == 2)
    symoff, count, stroff, _ = struct.unpack_from('<4I', raw, sym + 8)
    symbols = []
    for index in range(count):
        string, kind, _, _, value = struct.unpack_from('<IBBHQ', raw, symoff + index * 16)
        symbols.append((raw[stroff + string:raw.index(b'\0', stroff + string)].decode(), kind, value))
    table = next(value for name, _, value in symbols if name == '__ZTV14AGXAccelerator')
    entries = {}
    for position in segments:
        for index in range(struct.unpack_from('<I', raw, position + 64)[0]):
            section = position + 72 + index * 80
            va, size, fileoff = struct.unpack_from('<QQI', raw, section + 32)
            reloc, count = struct.unpack_from('<II', raw, section + 56)
            for n in range(count):
                offset, bits = struct.unpack_from('<II', raw, reloc + n * 8)
                if bits >> 27 & 1 and bits >> 28 == 11 and bits >> 25 & 3 == 3:
                    word = struct.unpack_from('<Q', raw, fileoff + offset)[0]
                    entries[va + offset] = (symbols[bits & 0xffffff][0], word >> 32 & 0xffff)
    for slot in range(168):
        name, diversity = entries[table + 16 + slot * 8]
        target, auth, key, expected, address = fixups[vptr + slot * 8]
        if (auth, key, address, diversity) != (1, 0, 1, expected):
            raise RuntimeError(f'22H384 accelerator PAC slot {slot} differs: {name}')
    bindings = {'__ZN15IOAcceleratorESC2EPK11OSMetaClass': constructor,
                '__ZN15IOAcceleratorESD2Ev': destructor}
    text, addresses = '.text\n.p2align 2\n', ''
    for name, address in bindings.items():
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
        addresses += f'.globl {name}.original\n.set {name}.original, {address:#x}\n'
    addresses += f'.globl __ZN15IOAcceleratorES10gMetaClassE\n.set __ZN15IOAcceleratorES10gMetaClassE, {meta:#x}\n'
    for name, contents in [('gpu-bindings', text), ('gpu-addresses', addresses)]:
        path = out / (name + '.S')
        path.write_text(contents)
        subprocess.run(['xcrun', 'clang', '--target=arm64e-apple-ios18.0', '-c', path,
                        '-o', path.with_suffix('.o')], check=True)
    profile = dict(build='22H384', kernelcache_sha256=sha(cache_path), instance_bytes=136,
                   virtual_entries=168, vptr=hex(vptr), metaclass=hex(meta),
                   constructor=hex(constructor), destructor=hex(destructor), pac_slots_checked=168)
    (out / 'gpu-abi.json').write_text(json.dumps(profile, indent=2) + '\n')
    return [out / 'gpu-bindings.o', out / 'gpu-addresses.o']


def kernel(root, source):
    tree = root / 'tree'
    out = tree / 'build/marble-gpu'
    out.mkdir(parents=True, exist_ok=True)
    driver = source / 'drivers/Adreno740'
    includes = [out, driver, source / 'drivers/AdrenoMetal', source / 'drivers/GopFramebuffer',
                source / 'kits/ArmSmmu4K', source / 'kits/AdrenoPM4', source / 'kits/AdrenoFirmware',
                DEVICE / 'package']
    for name in ('OriginalAcceleratorABI.h',):
        shutil.copyfile(source / 'drivers/AdrenoMetal' / name, out / name)
    accelerator = out / 'NativeAdrenoAccelerator.cpp'
    accelerator.write_text((driver / accelerator.name).read_text().replace(
        '#include "../AdrenoMetal/OriginalAcceleratorABI.h"', '#include "OriginalAcceleratorABI.h"'))
    sources = [DEVICE / 'package' / name for name in
               ('MarbleGpu.cpp', 'MarbleGmu.cpp', 'MarbleAdreno.cpp', 'MarbleZap.cpp')]
    sources += [driver / ('NativeAdreno' + name + '.cpp') for name in
                ('Memory', 'Pool', 'Cpu', 'SmmuMemory', 'SmmuContext', 'Vm', 'GpuContext', 'Ring', 'CpInit',
                 'Pwrup', 'Preempt', 'Submit', 'UserClient', 'Publish', 'Timer', 'KernelTime')]
    sources += sorted((source / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c'))
    sources += [source / 'kits/AdrenoPM4/AdrenoPM4.c']
    sources += [source / 'kits/AdrenoFirmware' / name for name in
                ('AdrenoFirmware.c', 'AdrenoHfi.c', 'AdrenoHfiVotes.c')]
    sources += [source / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp', accelerator]
    objects = []
    with (out / 'compile.log').open('w') as log:
        for path in sources:
            obj = out / (path.stem + '.o')
            print('GPU:', path.name, flush=True)
            compile_source(tree, path, obj, includes, log)
            if path.name == accelerator.name:
                objects += accelerator_abi(root, obj, out)
            if path.name in ('NativeAdrenoAccelerator.cpp', 'NativeGOPPresenter.cpp'):
                late = obj.with_suffix('.late.o')
                subprocess.run([LLVM / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                                '--globalize-symbol=__GLOBAL__sub_I_' + path.name, obj, late], check=True)
                obj = late
            objects.append(obj)
    firmware = DEVICE.parent / 'UniXNU/.cache/firmware/marble'
    assembly = '.section __DATA_CONST,__const\n'
    for name, file, expected in [
        ('gmu', 'gmu_gen70000.bin', 'b2d3f0e2a98fd6259ab9ffef16df63265542e6cc9a970d53d476e823d432042a'),
        ('sqe', 'a730_sqe.fw', 'e67d1829f57fc8326d806234b932dc3b78e28a9940df34c70752f17d5f38b7aa'),
        ('zap', 'a730_zap.mbn', 'f03e732d07046c01250998d7f1ee2a2fae3e3ae28872320cdd38334e60e9a10e')]:
        path = firmware / file
        if sha(path) != expected:
            raise RuntimeError(f'A725 firmware differs: {file}')
        label = f'_marble_{name}_firmware'
        assembly += (f'.p2align 12\n.globl {label}\n{label}:\n.incbin "{path}"\n'
                     f'{label}_end:\n.p2align 3\n.globl {label}_size\n{label}_size:\n.quad {label}_end-{label}\n')
    (out / 'firmware.S').write_text(assembly)
    subprocess.run(['xcrun', 'clang', '--target=arm64e-apple-ios18.0', '-c', out / 'firmware.S',
                    '-o', out / 'firmware.o'], check=True)
    objects.append(out / 'firmware.o')
    archive = out / 'libMarbleGpu.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    (out / 'build.json').write_text(json.dumps(dict(sources={'tree': str(source)}, archive=str(archive),
        sha256=sha(archive), objects=[p.name for p in objects], abi='arm64e / 22H384'), indent=2) + '\n')
    print(archive)
