"""Compile the shared graphics stack against the saved 24B119 release SDK."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import shlex
import subprocess
from pathlib import Path

from marble_gpu_sources import gpu_sources
from marble_panel_commands import generate
from ios27_target import DEFAULT_OUTPUT as ROOT, DEVICE, WORKSPACE

TREE = ROOT / 'tree'
BUILD = TREE / 'build'
OUT = ROOT / 'os27/aligned-build'
SHARED = DEVICE / 'ios18/sources'
DISPLAY = ('MarbleMetal', 'MarbleBacklight', 'MarbleDisplay', 'MarbleScanout', 'MarbleNativePanel', 'MarblePanel', 'NativeLegacyDisplay')
NAME = 'mach.release.bcm2837'
BASE = BUILD / 'xnu/ios-release-obj/RELEASE_ARM64_BCM2837'
LINK = BASE / (NAME + '.link')


def relocate(value):
    return (value.replace('/Volumes/Extra/https-github-com-oosexgang-hackios-xnu', str(WORKSPACE))
            .replace(str(DEVICE/'ios27/sources'), str(SHARED))
            .replace(str(TREE/'kits/marble'), str(DEVICE/'package'))
            .replace(str(TREE/'kits/'), str(SHARED) + '/')
            .replace(str(TREE/'drivers/'), str(SHARED) + '/')
            .replace(str(TREE/'.cache/xnu-work'), str(ROOT/'xnu-work/158a0b91d6d35e17')))


def depfile_paths(depfile):
    text = depfile.read_text().replace('\\\n', ' ')
    _, sep, rhs = text.partition(':')
    if not sep:
        return []
    paths = []
    token = []
    it = iter(rhs)
    for ch in it:
        if ch == '\\':
            nxt = next(it, '')
            if nxt in (' ', '\t', '#', '\\'):
                token.append(nxt)
            else:
                token.append(ch)
                if nxt:
                    token.append(nxt)
        elif ch in (' ', '\t', '\r', '\n'):
            if token:
                paths.append(Path(''.join(token)))
                token.clear()
        else:
            token.append(ch)
    if token:
        paths.append(Path(''.join(token)))
    return paths


def needs_compile(source, target, depfile, stamp, signature):
    if not target.is_file() or not depfile.is_file() or not stamp.is_file():
        return True
    if stamp.read_text().strip() != signature:
        return True
    target_mtime = target.stat().st_mtime_ns
    if not source.is_file() or source.stat().st_mtime_ns > target_mtime:
        return True
    for dep in depfile_paths(depfile):
        if not dep.is_file() or dep.stat().st_mtime_ns > target_mtime:
            return True
    return False


def compile_source(record, override=None, extra=(), late_init=False, audio_slots=None, incremental=False):
    recipe = json.loads(record.read_text())
    original = Path(recipe['source'])
    group = original.parent.name
    source = (DEVICE/'package' if group == 'marble' else SHARED/group)/original.name
    if original.stem == 'NativeAdrenoAccelerator':
        source = OUT/original.name
        text = (SHARED/'Adreno740'/original.name).read_text().replace(
            '../AdrenoMetal/OriginalAcceleratorABI.h', 'OriginalAcceleratorABI.h')
        if not source.is_file() or source.read_text() != text:
            source.write_text(text)
    source = override or source
    obj = OUT/(source.stem + '.o')
    is_late = late_init or source.stem in ('MarbleBacklight', 'NativeAdrenoAccelerator', 'NativeLegacyDisplay', 'NativeGOPPresenter')
    final_obj = obj.with_suffix('.late.o') if is_late else obj
    depfile = OUT/(source.stem + '.d')
    stamp = OUT/(source.stem + '.flags')
    # Historical compile records defined two targets at once.
    flags = [relocate(arg) for arg in recipe['arguments']
             if arg.partition('=')[0] not in ('-DMARBLE_IOS18', '-DMARBLE_IOS18_GPU')]
    flags[1:1] = ['-I', str(OUT)]
    flags[flags.index(relocate(str(original)))] = str(source)
    flags[flags.index('-o') + 1] = str(obj)
    flags.extend(extra)
    cwd = relocate(recipe['directory'])
    if audio_slots is None:
        flags += ['-MMD', '-MF', str(depfile)]
    signature = hashlib.sha256(json.dumps([flags, cwd, is_late, audio_slots is not None]).encode()).hexdigest()
    if incremental and audio_slots is None and not needs_compile(source, final_obj, depfile, stamp, signature):
        return final_obj
    if audio_slots is not None:
        from build_ios27_ioaudio import compile_driver
        compile_driver(flags, cwd, audio_slots, obj)
    else:
        with obj.with_suffix('.log').open('w') as log:
            result = subprocess.run(flags, cwd=cwd, stdout=log, stderr=log)
        if result.returncode:
            raise RuntimeError(obj.with_suffix('.log').read_text()[:1200])
        stamp.write_text(signature + '\n')
    if is_late:
        subprocess.run(['/opt/homebrew/opt/llvm/bin/llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                        '--globalize-symbol=__GLOBAL__sub_I_' + source.name, obj, final_obj], check=True)
        return final_obj
    return obj


def archive(family, name, records):
    original = BUILD/family/name
    target = OUT/name
    with ThreadPoolExecutor(max_workers=8) as pool:
        objects = list(pool.map(compile_source, records))
    target.write_bytes(original.read_bytes())
    if family == 'marble-gpu':
        # The shared publisher registers its metaclasses at kernel initialization.
        subprocess.run(['ar', 'd', target, 'NativeAdrenoPublish.late.o'], check=True)
    subprocess.run(['ar', 'rcs', target, *objects], check=True)


def link(families=('marble-gpu', 'marble-boot'), core=None):
    def saved(ext):
        return LINK/(NAME + '.' + ext)
    flags = shlex.split(relocate((BASE/'.LDFLAGS').read_text().strip('\0\n')))[1:]
    flags = ['-Wl,-object_path_lto,' + str(OUT/'lto.o') if 'object_path_lto' in s else s for s in flags]
    archives = relocate(saved('linkarchives').read_text())
    for family in families:
        archives = archives.replace(str(BUILD/family) + '/', str(OUT) + '/')
    # Give ld the arm64e.kernel subtype before it opens the archives.
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-arch', 'arm64e', '-mkernel', '-xc',
                    '-c', '/dev/null', '-o', OUT/'abi.o'], check=True)
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', *flags, OUT/'abi.o',
                    '-Wl,-force_load,' + str(core or saved('a')),
                    *shlex.split(archives), '-o', OUT/'kernel.unstripped'], cwd=TREE, check=True)
    subprocess.run(['xcrun', 'strip', '-S', OUT/'kernel.unstripped', '-o', OUT/'kernel.native.macho'], check=True)


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    generate(OUT)
    archive('marble-boot', 'libMarbleBoot.a', [ROOT/'marble-boot/obj'/(s+'.command.json') for s in DISPLAY])
    sources = gpu_sources(DEVICE/'package', SHARED, SHARED, OUT/'NativeAdrenoAccelerator.cpp')
    records = []
    for source in sources:
        record = ROOT/'marble-gpu/obj'/(source.stem + '.command.json')
        if Path(json.loads(record.read_text())['source']).name != source.name:
            raise ValueError(f'24B119 compile record differs from shared source {source}')
        records.append(record)
    archive('marble-gpu', 'libMarbleGpu.a', sorted(records))
    link()


if __name__ == '__main__':
    build()
