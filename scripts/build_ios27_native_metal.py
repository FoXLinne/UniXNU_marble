"""Build the 24B119 NativeMetal runtime with the original phone resources."""
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess

from marble_display_geometry import display_layout
from marble_native_metal import IOS_TARGET, NM_REPO, build_plugin, pack_addon, sign_4k, unpack_addon
from build_ios27_runtime import OWNER
from ios27_target import DEVICE, DEFAULT_OUTPUT, digest, save

BASE = '0f6d5d0e7900ce369c04410c525d7d89d3bad8a50e6233c4c1cbadda19989a94'
RETIRED = {bytes.fromhex(h) for h in ('c81fb9e77d4749e841bf06d21287f0434eac102d',
                                      '85d78ba4451f7e05c0ed4f548ef9d783aaff9697')}
PREFIX = 'addons/NativeAdrenoMetal.bundle/'


def build_phone_ui_dylib(out_dir: Path, bundle: Path, sdk: str) -> Path:
    library = bundle / 'MarblePhoneUI.dylib'
    subprocess.run([
        'xcrun', 'clang', '-target', IOS_TARGET,
        '-isysroot', sdk,
        '-O2', '-Wall', '-Wextra', '-Werror', '-fno-objc-arc', '-dynamiclib',
        '-I', DEVICE / 'package',
        f"-DMARBLE_DISPLAY_RADIUS={display_layout()['corner_radius_points']}",
        DEVICE / 'package/MarblePhoneUI.m',
        DEVICE / 'package/MarbleIdlePolicy.m',
        '-lobjc', '-framework', 'CoreFoundation', '-framework', 'IOKit',
        '-Wl,-reexport_framework,Foundation',
        '-install_name', '@loader_path/MarblePhoneUI.dylib',
        '-compatibility_version', '300.0.0', '-current_version', '300.0.0',
        '-o', library,
    ], check=True)
    return library


def replace_driver(cache, cdhash, ui_hash=None):
    version, _, count = struct.unpack_from('<I16sI', cache)
    if version != 2 or len(cache) != 24 + count * 24:
        raise ValueError('Expected v2 owner module')
    entries = [cache[i:i+24] for i in range(24, len(cache), 24)]
    if not RETIRED <= {e[:20] for e in entries}:
        raise ValueError('Missing v49 driver identities')
    entries = [e for e in entries if e[:20] not in RETIRED]
    entries.append(bytes.fromhex(cdhash) + bytes([2, 0, 0, 0]))
    if ui_hash:
        entries.append(bytes.fromhex(ui_hash) + bytes([2, 0, 0, 0]))
    body = b''.join(sorted(set(entries)))
    return struct.pack('<I16sI', 2, hashlib.sha256(body).digest()[:16], len(body)//24) + body


def assemble(source, output, bundle, seed=None, abi="task-map-abi", board=False):
    if digest(source/'runtime.gpuaddon') != BASE or digest(source/'owner.trustcache') != OWNER:
        raise ValueError('Expected wallpaper-compatible 24B119 v49 runtime')
    output.mkdir(parents=True, exist_ok=True)
    entries = []
    modes = {}
    for name, mode, data in unpack_addon(source/'runtime.gpuaddon'):
        if not name.startswith(PREFIX):
            entries.append((name, mode, data))
            continue
        rel = name[len(PREFIX):]
        if rel == 'Info.plist' or (rel.startswith('Marble') and rel.endswith('.dylib')):
            modes[rel] = mode
            (bundle/rel).write_bytes(data)
            (bundle/rel).chmod(mode)
    revision = subprocess.check_output(['git', '-C', NM_REPO, 'rev-parse', 'HEAD'], text=True).strip()
    info = dict(build='24B119', driver='NativeAdrenoMetalV2', native_metal_commit=revision,
                abi=abi, zero_vulkan=True)
    if seed:
        shutil.copyfile(seed, bundle/'air-cache.nmpack')
        info['seed_sha256'] = digest(seed)
    ui_hash = None
    if board:
        sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
        ui = build_phone_ui_dylib(output, bundle, sdk)
        subprocess.run(['xcrun', 'install_name_tool', '-change',
                        '/System/Library/Frameworks/Foundation.framework/Foundation',
                        '@loader_path/MarblePhoneUI.dylib', bundle/'NativeAdrenoMetal'], check=True)
        ui_hash = sign_4k(ui, 'org.unixnu.marble.phone-ui')
        info['phone_ui_cdhash'] = ui_hash
    save(bundle/'gpu-build.json', info)
    cdhash = sign_4k(bundle, 'org.blu-sharky.NativeAdrenoMetal')
    for path in sorted(bundle.rglob('*')):
        if path.is_file():
            rel = path.relative_to(bundle).as_posix()
            mode = modes.get(rel, 0o755 if rel == 'NativeAdrenoMetal' else 0o644)
            entries.append((PREFIX + rel, mode, path.read_bytes()))
    addon, owner = output/'runtime.gpuaddon', output/'owner.trustcache'
    pack_addon(sorted(entries), addon)
    owner.write_bytes(replace_driver((source/owner.name).read_bytes(), cdhash, ui_hash))
    save(output/'report.json', dict(info, cdhash=cdhash, files=len(entries), addon_sha256=digest(addon),
                                    trust_cache_sha256=digest(owner), base_sha256=BASE))


def build(root=DEFAULT_OUTPUT/'os27', optimized=True, aligned=False, board=False):
    from prepare_ios27_shaders import prepare
    seed = prepare(root, full=aligned) if optimized else None
    if aligned:
        bundle = build_plugin(root/('nm-board' if board else 'nm-aligned'))
        assemble(root/'runtime-compat', root/('runtime-board-ui' if board else 'runtime-aligned'), bundle, seed, 'submit-manifest', board)
        return
    display = DEVICE/'package/ios27-display'
    work = root/'nm-build'
    work.mkdir(exist_ok=True, parents=True)
    library = work/'Scanout.metallib'
    subprocess.run(['xcrun', '-sdk', 'iphoneos', 'metal', '-std=ios-metal2.4', '-o', library,
                    display/'Scanout.metal'], check=True)
    data = ','.join(map(str, library.read_bytes()))
    (work/'ScanoutLibrary.h').write_text('static const unsigned char scanoutLibrary[] = {' + data + '};\n')
    bundle = build_plugin(work, ['task-map-abi'], display/'Scanout.mm')
    assemble(root/'runtime-compat', root/('runtime-fast' if optimized else 'runtime-native'), bundle, seed)


if __name__ == '__main__':
    build()
