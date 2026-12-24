"""Check the assembled development power runtime against the cellular base."""
import hashlib
import json
import plistlib
import struct
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_device import base, DEVICE, runtime, work
from target import BUILD, OUTPUT as output, SYSTEM, storage
from marble_native_metal import NM_REPO
from prepare_phone_resources import unpack_addon

from adt import read_adt

tree, _ = read_adt((BUILD / 'package/stage/EFI/UniXNU/Payloads/kernel.macho.adt').read_bytes())
product = next(node[0] for node in tree[1] if node[0]['name'] == b'product\0')
assert struct.unpack('<II', product['display-corner-radius']) == (255000, 10000)
assert struct.unpack('<I', product['artwork-scale-factor']) == (3,)
new = json.loads((output / 'image.json').read_text())
assert storage()['data_volume_uuid'].upper() == new['data_uuid'].upper()
before, after = [unpack_addon(d / 'runtime.gpuaddon') for d in (base, runtime)]
cache, updated = [plistlib.loads(d['xpc/launchd.plist'][1]) for d in (before, after)]
jobs = cache['LaunchDaemons']
for label in ('mediaanalysisd', 'mediaanalysisd.service', 'photoanalysisd',
              'bluetoothd', 'bluetoothuserd', 'bluetoothaudiod', 'sensorkitd'):
    del jobs[f'/System/Library/LaunchDaemons/com.apple.{label}.plist']
providers = set(updated['AppExtensions']) - set(cache['AppExtensions'])
assert len(providers) == 10
for path in providers:
    entry = updated['AppExtensions'].pop(path)
    info = entry['_infoPlist']
    assert path.startswith('/System/Library/ExtensionKit/Extensions/')
    assert entry['_executablePath'] == path + '/' + info['CFBundleExecutable']
    folder = 'posters-local/' + Path(path).name + '/'
    assert after[folder + 'zh_CN.lproj/'] == (0o755, b'')
    assert plistlib.loads(after[folder + 'InfoPlist.loctable'][1])['zh_CN']['CFBundleDisplayName']
    assert after[folder + info['CFBundleExecutable']][0] == 0o755
    assert entry['_executablePath'] in (work / 'MarblePosterProviders.inc').read_text()
    assert info['EXAppExtensionAttributes']['EXExtensionPointIdentifier'] == 'com.apple.posterkit.provider'
assert cache == updated
labels = {j['Label'] for j in jobs.values()}
assert {'com.apple.powerexperienced', 'com.apple.assetsd', 'com.apple.cloudphotod', 'org.unixnu.marble.cellular'} <= labels
assert not any('MarbleMediaCPU' in name for name in after)
tc = (BUILD / 'package/stage/EFI/UniXNU/Payloads/kernel.macho.trustcache').read_bytes()
bundle = 'addons/NativeAdrenoMetal.bundle/'
assert 'marble-dpu-ubwc=2' in new['boot_args'].split()
assert (output/'kernel.macho').read_bytes() == (work/'kernel.release.macho').read_bytes()
seed = after[bundle+'air-cache.nmpack'][1]
seed_info = json.loads((runtime/'air-cache-system.json').read_text())
assert hashlib.sha256(seed).hexdigest() == seed_info['sha256']
assert seed_info['build'] == SYSTEM['build'] and seed_info['native_msaa'] is False
assert seed_info['libraries']['System/Library/Frameworks/Metal.framework/MTLBVHBuilder.metallib']['cache_stores']
assert json.loads(after[bundle+'gpu-build.json'][1])['native_metal_commit'] == json.loads((runtime / 'report.json').read_text())['native_metal_commit']
magic, count, reserved = struct.unpack_from('<8sII', seed)
assert magic == b'NMAIRPK1' and count and not reserved
end, previous = 16 + count * 48, b''
for i in range(count):
    key, offset, size = struct.unpack_from('<32sQQ', seed, 16 + i * 48)
    assert previous < key and offset == end and 128 <= size <= len(seed) - offset
    assert seed[offset:offset+4] == b'NMAC' and seed[offset+64:offset+96] == key
    previous, end = key, offset + size
assert end == len(seed)
print(f'PASS: kernel, UBWC mode, NativeMetal and {count} indexed shaders')
with tempfile.TemporaryDirectory() as tmp:
    pm = NM_REPO/'cpp/pm4-a740'
    dcvs = Path(tmp)/'dcvs'
    subprocess.run(['xcrun','clang++','-std=c++20','-O1','-Wall','-Wextra','-Werror',
                    DEVICE/'package/tests/marble_gpu_dcvs.cpp','-o',dcvs], check=True)
    subprocess.run([dcvs], check=True)
    ubwc = Path(tmp)/'ubwc'
    subprocess.run(['xcrun','clang++','-std=c++20','-O1','-fsanitize=address,undefined',
                    '-I'+str(NM_REPO/'schema/include'),'-I'+str(pm/'include'),
                    '-I'+str(pm/'third_party/mesa-registers/generated'),
                    pm/'src/ubwc_a740.cpp', DEVICE/'package/tests/marble_ubwc.cpp','-o',ubwc], check=True)
    subprocess.run([ubwc], check=True)
    for name in ('NativeAdrenoMetal', 'MarblePhoneUI.dylib', 'MarblePowerThreads.dylib', 'launchd.plist'):
        path = Path(tmp) / name
        args = []
        if name == 'NativeAdrenoMetal':
            path = Path(tmp)/'NativeAdrenoMetal.bundle'
            for key, (mode, data) in after.items():
                if key.startswith(bundle):
                    dst = path/key[len(bundle):]
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(data)
                    dst.chmod(mode & 0o777)
        elif name == 'launchd.plist':
            key = 'xpc/' + name
            sig = path.with_suffix('.plist.sig')
            sig.write_bytes(after[key+'.sig'][1])
            args = ['--detached', str(sig)]
        else:
            key = 'addons/NativeAdrenoMetal.bundle/' + name
        if name != 'NativeAdrenoMetal':
            path.write_bytes(after[key][1])
        subprocess.run(['codesign','--verify','--strict',*args,path],check=True)
        desc = subprocess.run(['codesign','-dvvv',*args,path],capture_output=True,text=True,check=True)
        cdhash = next(line[7:] for line in desc.stderr.splitlines() if line.startswith('CDHash='))
        assert bytes.fromhex(cdhash) in tc, name
    exe = Path(tmp) / 'threads'
    subprocess.run(['xcrun','clang','-Os','-Wall','-Werror','-I'+str(DEVICE/'package/runtime'),
                    Path(__file__).with_name('marble_power_threads.c'),'-o',exe],check=True)
    subprocess.run([exe],check=True)
    for source in ('marble_display_radius',):
        ui = Path(tmp) / source
        subprocess.run(['xcrun','clang','-Wall','-Werror','-framework','Foundation','-framework','IOKit','-I'+str(DEVICE/'package'),
                        Path(__file__).with_name(source+'.m'),'-o',ui],check=True)
        subprocess.run([ui],check=True)
print('PASS: launch jobs, signatures, trust cache, Data identity')
