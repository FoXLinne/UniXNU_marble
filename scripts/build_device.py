"""Build the marble kernel, complete runtime and RootStage image."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import hashlib
import json
import os
import plistlib
import re
import runpy
import shutil
import struct
import subprocess
import sys
from target import (BUILD, DEVICE, INPUTS, KERNEL, OS_VOLUME, OUTPUT, SDK,
                    SYSTEM, WORKSPACE, IOS_TARGET, digest, save)
import build_board as board
import kernel_toolchain as k

base = INPUTS / 'runtime'
work = BUILD / 'kernel'
runtime = BUILD / 'runtime'
system = OS_VOLUME


def _seed_archives():
    for src in (INPUTS/'kernel').glob('lib*.a'):
        dst = work / src.name
        if not dst.is_file() or src.stat().st_mtime_ns > dst.stat().st_mtime_ns:
            shutil.copy2(src, dst)

def poster_provider_table():
    from prepare_phone_resources import unpack_addon
    cache = plistlib.loads(unpack_addon(base / 'runtime.gpuaddon')['xpc/launchd.plist'][1])
    register_posters(cache, None)
    directory = '/System/Library/ExtensionKit/Extensions/'
    records = []
    for bundle, entry in sorted(cache['AppExtensions'].items()):
        info = entry['_infoPlist']
        point = info.get('EXAppExtensionAttributes', {}).get('EXExtensionPointIdentifier')
        if point != 'com.apple.posterkit.provider' or not bundle.startswith(directory):
            continue
        executable = entry['_executablePath']
        if executable != bundle + '/' + info['CFBundleExecutable']:
            raise ValueError(f'Unexpected poster executable: {executable}')
        records.append('    {' + json.dumps(info['CFBundleIdentifier']) + ', ' + json.dumps(executable) + '},')
    (work / 'MarblePosterProviders.inc').write_text('\n'.join(records) + '\n')


def kernel_build():
    work.mkdir(parents=True, exist_ok=True)
    _seed_archives()
    board.generate(work)
    from marble_board_sources import prepare_board_sources
    prepare_board_sources(work)
    vendor_bin = SDK / 'sensor-work/registry/vendor.bin'
    vendor_inc = work / 'MarbleVendorData.inc'
    if not vendor_inc.is_file() or vendor_bin.stat().st_mtime_ns > vendor_inc.stat().st_mtime_ns:
        data = vendor_bin.read_bytes()
        lines = [f'static const uint8_t vendorBytes[{len(data)}] = {{']
        for i in range(0, len(data), 16):
            lines.append('    ' + ','.join(f'0x{b:02x}' for b in data[i:i+16]) + ',')
        lines.append('};')
        vendor_inc.write_text('\n'.join(lines) + '\n')
    poster_provider_table()
    units = list(board.board_sources())
    units.append((board.BOOT / 'MarbleExecutableDirectory27.command.json',
                  board.PKG / 'runtime/MarbleExecutableDirectory27.c'))
    voice_dir = os.environ.get('MARBLE_VOICE_DIR', WORKSPACE / 'cache/marble-voice-local/packs')
    extra_units, cellular, audio_mod, abi_mod = board.prepare_cellular(work, voice_dir)
    units.extend(extra_units)
    with ThreadPoolExecutor(max_workers=8) as pool:
        objects = list(pool.map(lambda u: board.compile_unit(u, cellular, incremental=True), units))
    functions, data = audio_mod.bindings(work, work / 'MarbleCodecDevice.o', cellular[1])
    for source in abi_mod.emit_bindings({**functions, **data}, work, 'ioa2'):
        obj = source.with_suffix('.o')
        abi_mod.assemble(source, obj)
        objects.append(obj)
    board.archive_replace(work / 'libMarbleBoot.a', objects)
    storage_units = [(board.STORAGE / (s + '.command.json'), board.PKG / (s + '.cpp'))
                     for s in ('MarbleRootDisk', 'MarbleUfs')]
    storage_units.append((board.STORAGE / 'IOBlockStorageDevice.command.json',
                          SDK / 'marble-storage/generated/IOBlockStorageDevice.cpp'))
    with ThreadPoolExecutor(max_workers=8) as pool:
        storage_objs = list(pool.map(lambda u: board.compile_unit(u, cellular, incremental=True), storage_units))
    board.archive_replace(work / 'libMarbleStorage.a', storage_objs)
    gpu_sources = board.gpu_sources(board.PKG, board.SRC, board.SRC, work / 'NativeAdrenoAccelerator.cpp')
    gpu_records = [SDK / 'marble-gpu/obj' / (s.stem + '.command.json') for s in gpu_sources]
    with ThreadPoolExecutor(max_workers=8) as pool:
        gpu_objs = list(pool.map(lambda r: k.compile_source(r, incremental=True), gpu_records))
    board.archive_replace(work / 'libMarbleGpu.a', gpu_objs)
    arm_cpu_obj = k.compile_source(board.BOOT / 'MarbleCpu.command.json',
                                   board.PKG / 'runtime/ArmCpu27.cpp', incremental=True)
    board.archive_replace(work / 'libArmCpu.a', [arm_cpu_obj])
    k.link(('marble-gpu','marble-boot','marble-storage','armcpu','armdt-platform'),INPUTS/'kernel/core.a')
    native = work/'kernel.native.macho'
    old = KERNEL['root']['systemos_volume_uuid'].encode()
    new = SYSTEM['images']['Cryptex1,SystemOS']['volume_uuid'].encode()
    raw = native.read_bytes()
    if old != new:
        if raw.count(old) != 1:
            raise ValueError('Kernel SystemOS volume reference must be unique')
        native.write_bytes(raw.replace(old, new))
    fileset = work/'kernel.fileset.macho'
    subprocess.run([sys.executable,DEVICE/'scripts/prelink.py','--native',native,'--work',work/'prelink','--out',fileset],check=True)
    finish_kernel(fileset)

def finish_kernel(fileset):
    import patch_swap_end as swap
    import patch_dyld_pins as pins
    collection = pins.Image(fileset.read_bytes())
    kernel = pins.Image(collection.data, collection.entries['com.apple.kernel'][1])
    text = next(seg for seg in kernel.segments if seg['name']=='__TEXT_EXEC')
    swap.STUB_VA = text['va'] + text['filesize'] - 512
    meta = json.loads(fileset.with_suffix('.json').read_text())
    meta['swap_end'] = swap.patch_swap_end(fileset)
    meta['dyld_pins'] = pins.patch_dyld_pins(fileset,INPUTS/'system/dyld-pins.json')
    old = b'/private/var/db/.marble-ls-bindfs-v4\0'
    fileset.write_bytes(fileset.read_bytes().replace(old,old.replace(b'v4',b'v9')))
    meta.update(ls_marker='v9',candidate_sha256=digest(fileset))
    save(fileset.with_suffix('.json'),meta)
    subprocess.run([sys.executable,DEVICE/'scripts/prepare_debug.py','--kernel',fileset,'--output',work/'kernel.release.macho'],check=True)

ANALYSIS_JOBS = {'com.apple.mediaanalysisd', 'com.apple.mediaanalysisd.service',
                 'com.apple.photoanalysisd',
                 'com.apple.bluetoothd', 'com.apple.bluetoothuserd',
                 'com.apple.bluetoothaudiod', 'com.apple.sensorkitd'}


def register_posters(cache, files):
    metadata = system / 'System/Library/Posters/DownloadablePosterAppMetadata'
    providers = {}
    for path in metadata.glob('*.dpmb/Info.plist'):
        manifest = plistlib.loads(path.read_bytes())
        for preview in manifest['previews']:
            if preview['deviceClass'] == 'iPhone':
                providers[preview['extensionBundleIdentifier']] = manifest['CFBundleIdentifier']
    if not providers:
        raise ValueError('Missing iPhone poster metadata')
    staged = system / 'private/var/staged_system_apps'
    extensions = cache['AppExtensions']
    registered = {}
    for app, ext in re.findall(r'^    POSTER\((\w+), (\w+)\),',
                               (DEVICE / 'package/MarbleMetal.c').read_text(), re.MULTILINE):
        bundle = staged / f'{app}.app'
        source = bundle / 'Extensions' / f'{ext}.appex'
        info = plistlib.loads((source / 'Info.plist').read_bytes())
        parent = plistlib.loads((bundle / 'Info.plist').read_bytes())['CFBundleIdentifier']
        name = info['CFBundleIdentifier']
        exe = info['CFBundleExecutable']
        if (providers.get(name) != parent or not (source / exe).is_file() or
                info['EXAppExtensionAttributes']['EXExtensionPointIdentifier'] != 'com.apple.posterkit.provider'):
            raise ValueError(f'Invalid poster provider: {source}')
        target = '/System/Library/ExtensionKit/Extensions/' + source.name
        extensions[target] = dict(_executablePath=target + '/' + exe, _infoPlist=info)
        registered[name] = parent
        if files is None:
            continue
        # CoreFoundation discovers languages via .lproj directories even
        # when every string lives in the bundle's top-level .loctable files.
        for language in sorted(source.glob('*.lproj')):
            if language.is_dir():
                files[f'posters-local/{source.name}/{language.name}/'] = (0o755, b'')
        for path in sorted(source.rglob('*')):
            if not path.is_file():
                continue
            if path.is_symlink():
                raise ValueError(f'Unexpected symlink: {path}')
            rel = path.relative_to(source.parent).as_posix()
            # The large kaleidoscope textures come from the mounted, signed app.
            if path.suffix == '.art' and ext == 'KaleidoscopePoster':
                files['poster-art/' + path.name] = (0o644, struct.pack('<Q', path.stat().st_size))
            else:
                files['posters-local/' + rel] = (0o755 if path.name == exe else 0o644, path.read_bytes())
    if registered != providers:
        raise ValueError(f'Poster catalog mismatch: {providers.keys() ^ registered.keys()}')
    return sorted(registered)


def configure_jobs(data):
    cache = plistlib.loads(data)
    jobs = cache['LaunchDaemons']
    for label in sorted(ANALYSIS_JOBS):
        key = '/System/Library/LaunchDaemons/' + label + '.plist'
        if jobs.pop(key)['Label'] != label:
            raise ValueError(key)
    return cache


def install_wallpapers(files, info):
    from prepare_wallpaper import wallpaper_resources
    identity = json.loads((DEVICE / 'profiles/wallpaper.json').read_text())
    resources, report = wallpaper_resources(system, identity, BUILD / 'wallpaper-cache')
    for key in list(files):
        if key.startswith(('wallpaper/', 'wp-local/')):
            del files[key]
    for key, value in resources.items():
        relative = key.removeprefix('wallpaper/')
        if key.endswith('/Wallpaper.plist'):
            metadata = plistlib.loads(value[1])
            screen = metadata['logicalScreenClass']
            if screen != 'any' and (screen != report['screen'] or screen not in Path(key).parent.name):
                raise ValueError(f'Invalid wallpaper screen: {key}')
            for variants in metadata['assets'].values():
                for properties in variants.values():
                    for asset in properties.values():
                        if isinstance(asset, str) and asset.endswith('.ca'):
                            layer = str(Path(key).parent / asset / 'main.caml')
                            if layer not in resources:
                                raise ValueError(f'Missing wallpaper animation: {layer}')
        files['wp-local/' + relative] = value
    for language in sorted((system / 'Library/Wallpaper/Collections').glob('*.wallpaperCollection/*.lproj')):
        if language.is_dir():
            relative = language.relative_to(system / 'Library/Wallpaper')
            files[f'wp-local/{relative}/'] = (0o755, b'')
    info['wallpaper'] = report


def runtime_build():
    from prepare_phone_resources import unpack_addon
    from marble_native_metal import NM_REPO, build_plugin, pack_addon, sign_4k
    runtime.mkdir(parents=True, exist_ok=True)
    files = unpack_addon(base/'runtime.gpuaddon')
    info = json.loads((base/'report.json').read_text())
    install_wallpapers(files, info)
    for key in list(files):
        if key.startswith('haptics-hal/'):
            entry = files.pop(key)
            if key.startswith('haptics-hal/MarbleHaptics.driver/'):
                files[key.replace('haptics-hal/', 'wired-hal/')] = entry
    hal = system/'System/Library/Audio/Plug-Ins/HAL'
    if not hal.is_dir():
        raise FileNotFoundError(hal)
    for path in hal.rglob('*'):
        if path.is_file() and path.relative_to(hal).parts[0] != 'BTAudioHALPlugin.driver':
            files['wired-hal/'+str(path.relative_to(hal))] = (path.stat().st_mode & 0o777, path.read_bytes())
    required = {
        'bin/marble-cellular', 'bin/unixnu-wpa_supplicant',
        'daemons/org.unixnu.wifi.supplicant.plist',
        'wired-hal/MarbleHaptics.driver/MarbleHaptics',
        'wp-local/DefaultWallpapers~iphone.plist',
    }
    required.update('firmware/ath11k/WCN6855/hw2.1/' + name for name in
                    ('amss.bin', 'board-2.bin', 'm3.bin', 'regdb.bin'))
    if required - files.keys():
        raise ValueError(f'Missing board services: {sorted(required - files.keys())}')
    bundle = 'addons/NativeAdrenoMetal.bundle/'
    nm_bundle = build_plugin(BUILD/'metal')
    for key in list(files):
        if key.startswith(bundle):
            rel = key[len(bundle):]
            if rel == 'Info.plist' or rel == 'air-cache.nmpack' or (rel.startswith('Marble') and rel.endswith('.dylib')):
                dst = nm_bundle/rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(files[key][1])
                dst.chmod(files[key][0])
            files.pop(key)
    seed = runtime/'air-cache-system.nmpack'
    seed_report = json.loads(seed.with_suffix('.json').read_text())
    if (seed_report.get('native_msaa') is not False or seed_report['build'] != SYSTEM['build'] or digest(seed) != seed_report['sha256'] or
            seed_report['compiler'] != digest(INPUTS/'nm_air_precompile')):
        raise ValueError('System shader cache mismatch')
    shutil.copyfile(seed, nm_bundle/'air-cache.nmpack')
    info['seed_sha256'] = digest(nm_bundle/'air-cache.nmpack')
    from build_phone_ui import build_phone_ui_dylib
    sdk = subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],text=True).strip()
    ui = build_phone_ui_dylib(runtime, nm_bundle, sdk)
    ui_hash = sign_4k(ui, 'org.unixnu.marble.phone-ui')
    subprocess.run(['xcrun', 'install_name_tool', '-change',
                    '/System/Library/Frameworks/Foundation.framework/Foundation',
                    '@loader_path/MarblePhoneUI.dylib', nm_bundle/'NativeAdrenoMetal'], check=True)
    exe = nm_bundle/'MarblePowerThreads.dylib'
    subprocess.run(['xcrun','--sdk','iphoneos','clang','-target',IOS_TARGET,
                    '-dynamiclib','-Os','-Wall','-Werror','-install_name','@rpath/'+exe.name,
                    DEVICE/'package/runtime/MarblePowerThreads.c','-o',exe],check=True)
    identity = sign_4k(exe,'org.unixnu.marble.power-threads')
    nm_rev = subprocess.check_output(['git', '-C', NM_REPO, 'rev-parse', '--short', 'HEAD'], text=True).strip()
    save(nm_bundle/'gpu-build.json', dict(build=SYSTEM['build'], driver='NativeAdrenoMetalV2',
                                          native_metal_commit=nm_rev, abi='submit-manifest',
                                          zero_vulkan=True, phone_ui_cdhash=ui_hash))
    nm_cdhash = sign_4k(nm_bundle, 'org.blu-sharky.NativeAdrenoMetal')
    for path in sorted(nm_bundle.rglob('*')):
        if path.is_file():
            rel = path.relative_to(nm_bundle).as_posix()
            mode = 0o755 if (rel == 'NativeAdrenoMetal' or rel.endswith('.dylib')) else 0o644
            files[bundle + rel] = (mode, path.read_bytes())
    cache = configure_jobs(files['xpc/launchd.plist'][1])
    info['poster_providers'] = register_posters(cache, files)
    path = runtime/'launchd.plist'
    path.write_bytes(plistlib.dumps(cache,sort_keys=False))
    subprocess.run(['plutil','-convert','binary1',path],check=True)
    assert plistlib.loads(path.read_bytes()) == cache
    boot = runpy.run_path(str(SDK/'tree/scripts/build-boot-runtime.py'))
    sig = boot['sign_launchd_cache'](path)
    for item in (path,path.with_suffix('.plist.sig')):
        files['xpc/'+item.name] = (0o644,item.read_bytes())
    retired = {bytes.fromhex(info['launchd_signature']['cdhash']),
               bytes.fromhex(info['phone_ui_cdhash']),
               bytes.fromhex(info['cdhash'])}
    for section in (info,info['cellular']):
        section['launchd'].update(output_sha256=digest(path),removed_jobs=sorted(ANALYSIS_JOBS),
                                  original_entries_preserved=False)
    info['cellular']['signature'] = info['launchd_signature'] = sig
    owner = runtime/'owner.trustcache'
    tc = base/'owner.trustcache'
    records = {r[0] for r in struct.iter_unpack('24s',tc.read_bytes()[24:])}
    assert retired <= {row[:20] for row in records}
    records = {row for row in records if row[:20] not in retired}
    for h in (identity, ui_hash, nm_cdhash, sig['cdhash']):
        records.add(bytes.fromhex(h)+bytes([2,0,0,0]))
    body = b''.join(sorted(records))
    owner.write_bytes(struct.pack('<I16sI',2,hashlib.sha256(body).digest()[:16],len(records))+body)
    addon = runtime/'runtime.gpuaddon'
    pack_addon([(key,*v) for key,v in sorted(files.items())],addon)
    info.pop('ui_flags', None)
    info.update(files=len(files),cdhash=nm_cdhash,native_metal_commit=nm_rev,
                power_threads_cdhash=identity,phone_ui_cdhash=ui_hash,
                addon_sha256=digest(addon),trust_cache_sha256=digest(owner))
    save(runtime/'report.json',info)

def pack():
    from pack_device import pack as assemble
    assemble(work / 'kernel.release.macho', runtime, OUTPUT)


def build():
    from prepare_shaders import prepare
    runtime.mkdir(parents=True, exist_ok=True)
    prepare(runtime)
    kernel_build()
    runtime_build()
    pack()


if __name__ == '__main__':
    build()
