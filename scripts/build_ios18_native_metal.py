#!/usr/bin/env python3
"""Build NativeAdrenoMetalV2 (NativeMetal) for marble (Adreno 725, iOS 18.7.11 / 22H384)."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess

from marble_display_geometry import write_ui_header
from marble_native_metal import (DEVICE, NM_REPO, OUT_ROOT, build_plugin, pack_addon,
                                 run, sha, sign_4k, unpack_addon)

BASELINE_ADDON = OUT_ROOT / 'inputs/resources.gpuaddon'


def build_phone_ui_dylib(out_dir: Path, bundle: Path, sdk: str, target='ios18') -> Path:
    ui_dir = out_dir / 'phone-ui'
    ui_dir.mkdir(parents=True, exist_ok=True)
    write_ui_header(ui_dir / 'MarbleScreenGeometryProfile.h', target)
    library = bundle / 'MarblePhoneUI.dylib'
    run([
        'xcrun', 'clang', '-target', 'arm64e-apple-ios27.2' if target == 'ios27' else 'arm64e-apple-ios18.0',
        *(['-DMARBLE_IOS27=1'] if target == 'ios27' else []), '-isysroot', sdk,
        '-O2', '-Wall', '-Wextra', '-Werror', '-fno-objc-arc', '-dynamiclib',
        '-I', ui_dir, '-I', DEVICE / 'package',
        DEVICE / 'package/MarblePhoneUI.m',
        DEVICE / 'package/MarbleIdlePolicy.m',
        DEVICE / 'package/MarbleScreenGeometry.m',
        '-lobjc', '-framework', 'CoreFoundation', '-framework', 'IOKit',
        '-Wl,-reexport_framework,Foundation',
        '-install_name', '@loader_path/MarblePhoneUI.dylib',
        '-compatibility_version', '300.0.0', '-current_version', '300.0.0',
        '-o', library,
    ])
    return library


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        '--seed-pack', type=Path, default=OUT_ROOT / 'air-cache.nmpack',
        help='Optional NMAIRPK1 precompiled shader seed pack to bundle into NativeAdrenoMetal.bundle/air-cache.nmpack',
    )
    parser.add_argument('--no-seed-pack', action='store_true', help='Omit air-cache.nmpack from bundle')
    parser.add_argument('--output', type=Path, default=OUT_ROOT / 'userspace',
                        help='Directory for this signed userspace candidate')
    args = parser.parse_args()

    out_dir = args.output.resolve()
    bundle = build_plugin(out_dir)
    exe = bundle / 'NativeAdrenoMetal'
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()

    # Extract preserved non-bundle entries + QuartzCore.metallib + CIKernelMetalLib.h from baseline addon.
    baseline_entries = unpack_addon(BASELINE_ADDON)
    prefix = 'addons/NativeAdrenoMetal.bundle/'
    kept_entries = []
    for name, mode, data in baseline_entries:
        if name.startswith(prefix):
            rel = name[len(prefix):]
            if rel in ('QuartzCore.metallib', 'CIKernelMetalLib.h'):
                dest = bundle / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
                dest.chmod(0o644)
        else:
            kept_entries.append((name, mode, data))

    # Build MarblePhoneUI.dylib and inject into NativeAdrenoMetal via Foundation re-export.
    ui_lib = build_phone_ui_dylib(out_dir, bundle, sdk)
    run([
        'xcrun', 'install_name_tool', '-change',
        '/System/Library/Frameworks/Foundation.framework/Foundation',
        '@loader_path/MarblePhoneUI.dylib', exe,
    ])

    # Write Info.plist matching 22H384 iOS 18 Metal plugin discovery contract.
    (bundle / 'Info.plist').write_bytes(plistlib.dumps(dict(
        CFBundleIdentifier='org.blu-sharky.NativeAdrenoMetal',
        CFBundleExecutable='NativeAdrenoMetal',
        CFBundlePackageType='BNDL',
        CFBundleVersion='1',
        CFBundleShortVersionString='1',
        NSPrincipalClass='NativeAdrenoMetalDevice',
        MinimumOSVersion='18.0',
    ), fmt=plistlib.FMT_XML))

    seed_pack_info = None
    if not args.no_seed_pack and args.seed_pack and args.seed_pack.is_file():
        seed_dest = bundle / 'air-cache.nmpack'
        shutil.copyfile(args.seed_pack, seed_dest)
        seed_dest.chmod(0o644)
        seed_pack_info = dict(
            path=str(args.seed_pack),
            bytes=seed_dest.stat().st_size,
            sha256=sha(seed_dest),
        )
        print(f'Bundled seed pack {seed_dest.name}: {seed_pack_info["bytes"] / (1024 * 1024):.2f} MiB', flush=True)

    nm_rev = subprocess.check_output(['git', '-C', NM_REPO, 'rev-parse', 'HEAD'], text=True).strip()
    (bundle / 'gpu-build.json').write_text(json.dumps(dict(
        driver='NativeAdrenoMetalV2',
        native_metal_commit=nm_rev,
        target='arm64e-apple-ios18.0',
        chip_id='0x07030002',
        zero_vulkan=True,
        seed_pack=seed_pack_info,
    ), indent=2) + '\n')

    # Sign MarblePhoneUI.dylib first, then the bundle (so CodeResources covers final dylib bytes).
    phone_ui_cdhash = sign_4k(ui_lib, 'org.unixnu.marble.phone-ui')
    bundle_cdhash = sign_4k(bundle, 'org.blu-sharky.NativeAdrenoMetal')

    # Assemble NGPUADD2 addon (zero libvulkan_freedreno.dylib).
    final_entries = list(kept_entries)
    for path in sorted(bundle.rglob('*')):
        if path.is_file():
            rel = path.relative_to(bundle).as_posix()
            mode = 0o755 if path.name in ('NativeAdrenoMetal', 'MarblePhoneUI.dylib') else 0o644
            final_entries.append((prefix + rel, mode, path.read_bytes()))

    addon_out = out_dir / 'metal.gpuaddon'
    pack_addon(final_entries, addon_out)
    addon_bytes = addon_out.stat().st_size
    if addon_bytes > 63 * 1024 * 1024:
        raise RuntimeError(
            f'metal.gpuaddon is {addon_bytes / 1048576:.2f} MiB, exceeding the 63 MiB safe UEFI DarwinBoot limit'
        )

    # Build owner.trustcache containing NativeAdrenoMetal.bundle + MarblePhoneUI.dylib CDHashes.
    tc_entries = sorted([bytes.fromhex(phone_ui_cdhash), bytes.fromhex(bundle_cdhash)])
    tc_id = hashlib.sha256(b''.join(tc_entries)).digest()[:16]
    tc_bytes = struct.pack('<I16sI', 2, tc_id, len(tc_entries)) + b''.join(
        e + bytes([2, 0, 0, 0]) for e in tc_entries
    )
    tc_out = out_dir / 'owner.trustcache'
    tc_out.write_bytes(tc_bytes)

    manifest = dict(
        driver='NativeAdrenoMetalV2',
        native_metal_commit=nm_rev,
        target='arm64e-apple-ios18.0',
        addon=str(addon_out),
        addon_sha256=sha(addon_out),
        trust_cache=str(tc_out),
        trust_cache_sha256=sha(tc_out),
        bundle_executable_bytes=exe.stat().st_size,
        bundle_executable_sha256=sha(exe),
        frontend_source_sha256=sha(NM_REPO / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'),
        seed_pack=seed_pack_info,
        cdhashes=dict(cdhash=bundle_cdhash, phone_ui_cdhash=phone_ui_cdhash),
        sources=dict(NativeMetal=nm_rev),
    )
    (out_dir / 'userspace.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
