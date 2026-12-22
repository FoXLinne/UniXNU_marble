#!/usr/bin/env python3
"""Shared arm64e NativeMetal compiler, linker, signing and addon format."""
import concurrent.futures
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))

DEVICE = Path(__file__).resolve().parents[1]
WORK = DEVICE.parent
ROOT_WS = WORK.parent
NM_REPO = WORK / 'upstream/NativeMetal'
UNIXNU_SOURCE = DEVICE / 'ios18/source'
OUT_ROOT = ROOT_WS / 'outputs/UniXNU_marble/ios18-port/native-metal'
MESA_SRC = OUT_ROOT / 'mesa-85fda3b3'
MESA_BLD = ROOT_WS / 'outputs/UniXNU_marble/ios27_24B119/os27/mesa-native'
DEPLOYMENT_TARGET = '27.2'
IOS_TARGET = 'arm64e-apple-ios' + DEPLOYMENT_TARGET
LLVM_OBJCOPY = Path('/opt/homebrew/opt/llvm/bin/llvm-objcopy')

PM4_SOURCES = (
    'src/ib_writer.cpp',
    'src/emitter.cpp',
    'src/sysmem_3d.cpp',
    'src/gmem_a740.cpp',
    'src/ubwc_a740.cpp',
    'src/descriptors_a740.cpp',
)

AIR_SOURCES = (
    'mtlb_parser.cpp',
    'bitcode_reader.cpp',
    'air_metadata.cpp',
    'air_to_nir.cpp',
    'ir3_pipeline.cpp',
    'air_to_nir_cabi.cpp',
    'air_cache.cpp',
)

MESA_LIBS = (
    'src/freedreno/ir3/libfreedreno_ir3.a',
    'src/freedreno/isa/libir3encode.a',
    'src/freedreno/isa/libir3decode.a',
    'src/freedreno/common/libfreedreno_common.a',
    'src/compiler/nir/libnir.a',
    'src/compiler/isaspec/libisaspec.a',
    'src/compiler/libcompiler.a',
    'src/util/libmesa_util.a',
    'src/c11/impl/libmesa_util_c11.a',
    'src/util/libmesa_util_simd.a',
    'src/util/blake3/libblake3.a',
)

PAC_RENAMES = {
    '_pthread_create': '_nmb_pac_pthread_create',
    '__tlv_atexit': '_nmb_pac_tlv_atexit',
    '_atexit': '_nmb_pac_atexit',
    '___cxa_atexit': '_nmb_pac_cxa_atexit',
    '__dyld_register_func_for_add_image': '_nmb_pac_dyld_register_func_for_add_image',
    '__Unwind_Backtrace': '_nmb_pac_Unwind_Backtrace',
    '_dlsym': '_nmb_pac_dlsym',
}


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd, **kwargs):
    print('+', ' '.join(str(c) for c in cmd[:8]), ('...' if len(cmd) > 8 else ''), flush=True)
    return subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def build_rust_ffi(out_dir: Path, features=()) -> Path:
    cargo_target = out_dir / 'cargo-target'
    env = os.environ.copy()
    env['RUSTC_BOOTSTRAP'] = '1'
    env['IPHONEOS_DEPLOYMENT_TARGET'] = DEPLOYMENT_TARGET
    env['CARGO_TARGET_DIR'] = str(cargo_target)
    env['PATH'] = str(Path.home() / '.cargo/bin') + os.pathsep + env['PATH']
    sysroot = subprocess.check_output(
        ['rustc', '+1.98.0', '--print', 'sysroot'], env=env, text=True
    ).strip()
    std_vendor = Path(sysroot) / 'lib/rustlib/src/rust/library/vendor'
    run([
        'cargo', '+1.98.0', '-Z', 'build-std=std,panic_unwind',
        'build', '--release', '--offline',
        '--config', 'source.crates-io.replace-with="rust-std-vendor"',
        '--config', f'source.rust-std-vendor.directory="{std_vendor}"',
        '--manifest-path', NM_REPO / 'Cargo.toml',
        '--target', 'arm64e-apple-ios',
        '-p', 'native-metal-v2-ffi',
        *(['--features', ','.join(features)] if features else []),
    ], env=env)
    src_a = cargo_target / 'arm64e-apple-ios/release/libnative_metal_v2_ffi.a'
    if not src_a.is_file():
        raise RuntimeError(f'Missing Rust archive: {src_a}')
    pac_a = out_dir / 'libnative_metal_v2_ffi_pac.a'
    run([
        LLVM_OBJCOPY,
        *[f'--redefine-sym={a}={b}' for a, b in PAC_RENAMES.items()],
        src_a, pac_a,
    ])
    return pac_a


def compile_cpp_objects(out_dir: Path, sdk: str, display=None) -> list[Path]:
    obj_dir = out_dir / 'obj'
    obj_dir.mkdir(parents=True, exist_ok=True)
    common = [
        'xcrun', 'clang++', '-target', IOS_TARGET, '-isysroot', sdk,
        '-std=c++20', '-O2', '-g', '-fstack-protector-strong',
        '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wno-unused-parameter',
        '-Wno-deprecated-declarations',
    ]
    pm4_dir = NM_REPO / 'cpp/pm4-a740'
    air_dir = NM_REPO / 'cpp/air-to-nir'
    objc_dir = NM_REPO / 'objc/NativeAdrenoMetalV2'

    pm4_inc = [
        f'-I{NM_REPO / "schema/include"}',
        f'-I{pm4_dir / "include"}',
        f'-I{pm4_dir / "third_party/mesa-registers/generated"}',
    ]
    air_inc = [
        '-DHAVE_FUNC_ATTRIBUTE_PACKED=1',
        '-DNM_AIR_HAS_MESA=1',
        '-DNDEBUG',
        f'-I{NM_REPO / "schema/include"}',
        f'-I{air_dir / "include"}',
        '-isystem', str(MESA_SRC / 'include'),
        '-isystem', str(MESA_SRC / 'src'),
        '-isystem', str(MESA_SRC / 'src/compiler'),
        '-isystem', str(MESA_SRC / 'src/compiler/nir'),
        '-isystem', str(MESA_SRC / 'src/freedreno'),
        '-isystem', str(MESA_SRC / 'src/freedreno/common'),
        '-isystem', str(MESA_SRC / 'src/freedreno/ir3'),
        '-isystem', str(MESA_BLD / 'src'),
        '-isystem', str(MESA_BLD / 'src/compiler'),
        '-isystem', str(MESA_BLD / 'src/compiler/nir'),
        '-isystem', str(MESA_BLD / 'src/freedreno/ir3'),
        '-isystem', str(MESA_BLD / 'src/freedreno/isa'),
    ]

    tasks = []
    # RustPacBoundary.c
    boundary_obj = obj_dir / 'RustPacBoundary.o'
    tasks.append(([
        'xcrun', 'clang', '-target', IOS_TARGET, '-isysroot', sdk,
        '-std=c11', '-O2', '-g', '-fstack-protector-strong',
        '-c', objc_dir / 'RustPacBoundary.c', '-o', boundary_obj,
    ], boundary_obj))

    # pm4-a740
    for rel in PM4_SOURCES:
        src = pm4_dir / rel
        obj = obj_dir / f'pm4_{src.stem}.o'
        tasks.append((common + pm4_inc + ['-DNDEBUG', '-c', src, '-o', obj], obj))

    # air-to-nir
    for name in AIR_SOURCES:
        src = air_dir / 'src' / name
        obj = obj_dir / f'air_{src.stem}.o'
        tasks.append((common + air_inc + ['-c', src, '-o', obj], obj))

    # NativeAdrenoMetalV2.mm
    mm_obj = obj_dir / 'NativeAdrenoMetalV2.o'
    mm_flags = [
        '-fobjc-arc', '-DNDEBUG',
        f'-I{NM_REPO / "schema/include"}',
        f'-I{pm4_dir / "include"}',
        f'-I{pm4_dir / "third_party/mesa-registers/generated"}',
        f'-I{air_dir / "include"}',
        f'-I{objc_dir}',
    ]
    if display:
        mm_flags.append('-DNM_V2_DISPLAY_HANDOFF')
        obj = obj_dir / 'Scanout.o'
        tasks.append((common + ['-fobjc-arc', '-I', out_dir, '-I', DEVICE/'ios18/sources/AdrenoMetal',
                                '-c', display, '-o', obj], obj))
    tasks.append((common + mm_flags + ['-c', objc_dir / 'NativeAdrenoMetalV2.mm', '-o', mm_obj], mm_obj))

    def build_one(item):
        cmd, obj = item
        subprocess.run([str(c) for c in cmd], check=True)
        return obj

    objs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
        futs = [ex.submit(build_one, t) for t in tasks]
        for f in futs:
            objs.append(f.result())
    return objs


def unpack_addon(addon_path: Path):
    blob = addon_path.read_bytes()
    if blob[:8] != b'NGPUADD2':
        raise ValueError(f'Expected NGPUADD2: {addon_path}')
    entries = []
    at = 24
    for _ in range(struct.unpack_from('<I', blob, 8)[0]):
        length, mode, size, packed = struct.unpack_from('<IIQQ', blob, at)
        at += 24
        name = blob[at:at + length - 1].decode()
        at += (length + 7) & ~7
        data = zlib.decompress(blob[at:at + packed])
        at += (packed + 7) & ~7
        if len(data) != size:
            raise ValueError(f'Invalid size for {name}')
        entries.append((name, mode, data))
    return entries


def pack_addon(entries, out_path: Path):
    body = bytearray()
    for name, mode, data in entries:
        encoded = name.encode() + b'\0'
        packed = zlib.compress(data, 9)
        if len(encoded) > 160:
            raise ValueError(f'Addon path exceeds 160 bytes: {name}')
        body += struct.pack('<IIQQ', len(encoded), mode, len(data), len(packed))
        body += encoded + bytes(-len(encoded) % 8) + packed + bytes(-len(packed) % 8)
    out_path.write_bytes(b'NGPUADD2' + struct.pack('<IIQ', len(entries), 0, len(body) + 24) + body)


def sign_4k(target: Path, identifier: str) -> str:
    run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', identifier, target])
    run(['codesign', '--verify', '--strict', target])
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(target)],
        check=True, capture_output=True, text=True,
    ).stderr
    if not re.search(r'^Page size=4096$', detail, re.M):
        raise RuntimeError(f'Expected 4096 page size signature for {target}')
    return re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)[1]


def build_plugin(out_dir, features=(), display=None):
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    out_dir.mkdir(parents=True, exist_ok=True)

    if not all((MESA_BLD / rel).is_file() for rel in MESA_LIBS) or not MESA_SRC.is_dir():
        raise SystemExit('Run scripts/build_marble_mesa.py with the Mesa Python environment first')
    pac_ffi = build_rust_ffi(out_dir, features)
    objs = compile_cpp_objects(out_dir, sdk, display)

    bundle = out_dir / 'NativeAdrenoMetal.bundle'
    if bundle.exists():
        shutil.rmtree(bundle)
    bundle.mkdir(parents=True)

    exe = bundle / 'NativeAdrenoMetal'
    link_map = out_dir / 'NativeAdrenoMetal.map'
    mesa_libs = [MESA_BLD / rel for rel in MESA_LIBS]
    for lib in mesa_libs:
        if not lib.is_file():
            raise RuntimeError(f'Missing Mesa compiler archive: {lib}')

    run([
        'xcrun', 'clang++', '-target', IOS_TARGET, '-isysroot', sdk,
        '-bundle', '-O2',
        *objs, pac_ffi, *mesa_libs,
        *(['-Wl,-U,_NBWaitInFlight', '-Wl,-U,_NBTraceSwap'] if display else []),
        '-Wl,-dead_strip', f'-Wl,-map,{link_map}',
        '-lobjc', '-lc++', '-lz',
        '-framework', 'Foundation', '-framework', 'Metal',
        '-framework', 'IOSurface', '-framework', 'CoreFoundation',
        '-framework', 'IOKit',
        '-o', exe,
    ])

    # Rewrite Rust indirect branches through RustPacBoundary trampolines for arm64e PAC safety.
    run([sys.executable, UNIXNU_SOURCE / 'scripts/rust-pac-rewrite.py',
         exe, link_map, pac_ffi.name])
    run(['strip', '-x', exe])

    # Verify zero Vulkan/Turnip/metal2vulkan/LLVM linkage.
    otool = subprocess.check_output(['otool', '-L', str(exe)], text=True)
    for forbidden in ('vulkan', 'freedreno', 'LLVM', 'metal2vulkan', 'IOGPU'):
        if forbidden.lower() in otool.lower():
            raise RuntimeError(f'Forbidden linkage {forbidden!r} found in {exe}:\n{otool}')
    print('Verified otool -L:\n' + otool, flush=True)

    # Verify arm64e Mach-O header.
    magic, cpu, subtype = struct.unpack_from('<3I', exe.read_bytes(), 0)
    if (magic, cpu, subtype & 0xffffff) != (0xfeedfacf, 0x100000c, 2):
        raise RuntimeError(f'Expected arm64e Mach-O, got {(hex(magic), hex(cpu), hex(subtype))}')

    return bundle
