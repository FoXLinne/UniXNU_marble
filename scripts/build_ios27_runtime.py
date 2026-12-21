"""Reassemble the accepted 24B119 v49 runtime from local component builds."""
import argparse
import os
import struct
import subprocess
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from marble_native_metal import pack_addon
from ios27_target import DEFAULT_OUTPUT, DEVICE, digest, save
from prepare_ios18_wallpaper import prepare_wallpaper
from prepare_phone_resources import pack_addon as pack_resources, unpack_addon

SOURCE_ADDON = '120e6815b281415da50a3bf4a689e384980ecdca9f067c72ca3b0f90c0f89755'
ADDON = 'ed329945150749ce863887027041502e1e4d68dafa4b16c5802558ed6980cca9'
OWNER = 'de47ced0b55f8aa1c60e286040237d764ffe51a4f10604332c6a4551ac076f18'


def assemble(os_root, output):
    root = DEFAULT_OUTPUT
    source = root / 'runtime-payload-piliplus-v49'
    report = json.loads((source/'report.json').read_text())
    if digest(source/'owner.trustcache') != OWNER or report['addon_sha256'] != SOURCE_ADDON:
        raise ValueError('Expected the v49 runtime manifest and trust cache')
    files = report['files']
    wanted = {v['sha256'] for v in files.values()}
    index = {}
    folders = ('runtime-cache-capacity', 'tree/build/adreno-metal-plugin27/NativeAdrenoMetal.bundle',
               'debug-agent-webkit-native', 'runtime-payload-webkit-valid/xpc',
               'runtime-payload-wifi-audio-retry', 'runtime-payload-webkit-memory-v2',
               'phone-ui-native-idle-v55', 'debug-agent-network-boot-v26', 'runtime-payload-lifecycle-v39',
               'runtime/appsync/libexec/appsync-licenses', 'wifi-firmware-input')
    for folder in folders:
        for path in (root/folder).rglob('*'):
            if path.is_file() and not path.is_symlink() and path.stat().st_size <= 64 << 20:
                h = digest(path)
                if h in wanted:
                    index[h] = path
    identity = json.loads((DEVICE/'profiles/runtime/ios27-24B119/target.json').read_text())['wallpaper']
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as work:
        resources = Path(work)/'resources.bin'
        pack_resources({}, resources)
        prepare_wallpaper(resources, os_root, identity, root/'runtime-upstream-gpu/wallpaper-cache')
        assets = {name: raw for name, (_, raw) in unpack_addon(resources).items()}
        assets['addons/NativeAdrenoMetal.publish'] = b'1\n'
        entries = []
        for name, meta in sorted(files.items()):
            h = meta['sha256']
            identity_name = (name.replace('D84', 'D83').replace('d84', 'd83')
                           .replace('375w-812h', '393w-852h'))
            raw = index[h].read_bytes() if h in index else assets.get(name, assets.get(identity_name, b''))
            if not raw:
                raise ValueError('Missing v49 component: ' + name)
            entries.append((name, meta['mode'], raw))
        renamed = []
        for name, mode, raw in entries:
            name = name.replace('D84', 'D83').replace('d84', 'd83')
            renamed.append((name, mode, raw))
        entries = renamed
        addon = Path(work)/'runtime.gpuaddon'
        pack_addon(entries, addon)
        global ADDON
        ADDON = digest(addon)
        addon.replace(output/addon.name)
    shutil.copyfile(source/'owner.trustcache', output/'owner.trustcache')
    save(output/'report.json', dict(build='24B119', version='v49', addon_sha256=ADDON,
                                   trust_cache_sha256=OWNER, files=files))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os-root', type=Path, default=Path('/Volumes/RaveB24B119.N104OS'))
    parser.add_argument('--output', type=Path, default=DEFAULT_OUTPUT/'os27/runtime')
    args = parser.parse_args()
    assemble(args.os_root, args.output)


def adapt_wallpaper(source, output):
    # The November release checks the older screen class during the bind mount.
    entries = unpack_addon(source/'runtime.gpuaddon')
    name = ('wallpaper/Collections/iOS_17~iphone.wallpaperCollection/Wallpapers/'
            '7565.iOS_17-375w-812h@3x~iphone.wallpaper/Wallpaper.plist')
    entries[name.replace('375w-812h','360w-800h')] = entries[name]
    output.mkdir(exist_ok=True, parents=True)
    addon = output/'runtime.gpuaddon'
    pack_addon([(k,*v) for k,v in sorted(entries.items())],addon)
    shutil.copyfile(source/"owner.trustcache",output/"owner.trustcache")
    save(output/'report.json',dict(build='24B119', base_sha256=ADDON, addon_sha256=digest(addon),
                                   trust_cache_sha256=OWNER, files=len(entries)))


def board_runtime(source, output):
    from marble_native_metal import OUT_ROOT
    entries = unpack_addon(source/'runtime.gpuaddon')
    wallpaper = ('wallpaper/Collections/iOS_17~iphone.wallpaperCollection/Wallpapers/'
                 '7565.iOS_17-375w-812h@3x~iphone.wallpaper/Wallpaper.plist')
    entries[wallpaper.replace('375w-812h', '393w-852h')] = entries[wallpaper]
    info = json.loads((source/'report.json').read_text())
    firmware = OUT_ROOT/'video-firmware/vpu20_4v.mbn'
    entries['firmware/qcom/sm7475/marble/vpu20_4v.mbn'] = (0o644, firmware.read_bytes())
    output.mkdir(exist_ok=True, parents=True)
    from build_marble_haptics import build_driver
    cellular = os.environ.get('MARBLE_CELLULAR') == '1'
    def sdk(name):
        return subprocess.check_output(['xcrun', '--sdk', name, '--show-sdk-path'], text=True).strip()
    with tempfile.TemporaryDirectory(dir=output) as temporary:
        work = Path(temporary)
        info['audio_cdhash'] = build_driver(work, sdk('iphoneos'), Path(sdk('macosx')),
                                            target='27.2', cellular=cellular)
        hashes = [info['audio_cdhash']]
        for path in (work/'MarbleHaptics.driver').rglob('*'):
            if path.is_file():
                entries['haptics-hal/'+str(path.relative_to(work))] = (path.stat().st_mode & 0o777, path.read_bytes())
        if cellular:
            from ios27_cellular import add_service
            cache = work/'launchd.plist'
            cache.write_bytes(entries['xpc/launchd.plist'][1])
            service = info['cellular'] = add_service(entries, output, cache)
            info['cellular_voice'] = os.environ.get('MARBLE_CELLULAR_DATA_ONLY') != '1'
            hashes.extend([service['cdhash'], service['signature']['cdhash']])
    cache = (source/'owner.trustcache').read_bytes()
    records = set(struct.iter_unpack('24s', cache[24:]))
    records.update((bytes.fromhex(h)+bytes([2,0,0,0]),) for h in hashes)
    body = b''.join(row[0] for row in sorted(records))
    owner = output/'owner.trustcache'
    owner.write_bytes(struct.pack('<I16sI', 2, hashlib.sha256(body).digest()[:16], len(records))+body)
    info['trust_cache_sha256'] = digest(owner)
    addon = output/'runtime.gpuaddon'
    pack_addon([(k,*v) for k,v in sorted(entries.items())],addon)
    save(output/'report.json',dict(info,addon_sha256=digest(addon),files=len(entries),
                                   video_firmware_sha256=digest(firmware)))
