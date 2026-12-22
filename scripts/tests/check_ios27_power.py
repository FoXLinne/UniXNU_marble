"""Check the assembled 24C101 power runtime against the cellular base."""
import plistlib
import struct
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_ios27_power import base, output, validate, DEVICE
from prepare_phone_resources import unpack_addon

from build_ios18_arm64e import read_adt

tree, _ = read_adt((output / 'stage/EFI/UniXNU/Payloads/kernel.macho.adt').read_bytes())
product = next(node[0] for node in tree[1] if node[0]['name'] == b'product\0')
assert struct.unpack('<II', product['display-corner-radius']) == (255000, 10000)
assert struct.unpack('<I', product['artwork-scale-factor']) == (3,)
old = validate(base)
new = validate(output)
assert old['data_uuid'] == new['data_uuid']
before, after = [unpack_addon(d / 'runtime.gpuaddon') for d in (base, output)]
cache, updated = [plistlib.loads(d['xpc/launchd.plist'][1]) for d in (before, after)]
jobs = cache['LaunchDaemons']
for label in ('mediaanalysisd', 'mediaanalysisd.service', 'photoanalysisd'):
    del jobs[f'/System/Library/LaunchDaemons/com.apple.{label}.plist']
env = jobs['/System/Library/LaunchDaemons/com.apple.SpringBoard.plist']['EnvironmentVariables']
env['FEATUREFLAGS_ENABLED'] = 'SpringBoard/CornerPocket:IntelligenceFlow/Campo'
assert cache == updated
labels = {j['Label'] for j in jobs.values()}
assert {'com.apple.powerexperienced', 'com.apple.assetsd', 'com.apple.cloudphotod', 'org.unixnu.marble.cellular'} <= labels
assert not any('MarbleMediaCPU' in name for name in after)
tc = (output / 'stage/EFI/UniXNU/Payloads/kernel.macho.trustcache').read_bytes()
with tempfile.TemporaryDirectory() as tmp:
    for name in ('MarblePhoneUI.dylib', 'MarblePowerThreads.dylib', 'launchd.plist'):
        path = Path(tmp) / name
        args = []
        if name == 'launchd.plist':
            key = 'xpc/' + name
            sig = path.with_suffix('.plist.sig')
            sig.write_bytes(after[key+'.sig'][1])
            args = ['--detached', str(sig)]
        else:
            key = 'addons/NativeAdrenoMetal.bundle/' + name
        path.write_bytes(after[key][1])
        subprocess.run(['codesign','--verify','--strict',*args,path],check=True)
        desc = subprocess.run(['codesign','-dvvv',*args,path],capture_output=True,text=True,check=True)
        cdhash = next(line[7:] for line in desc.stderr.splitlines() if line.startswith('CDHash='))
        assert bytes.fromhex(cdhash) in tc, name
    exe = Path(tmp) / 'threads'
    subprocess.run(['xcrun','clang','-Os','-Wall','-Werror','-I'+str(DEVICE/'package/ios27-runtime'),
                    Path(__file__).with_name('marble_power_threads.c'),'-o',exe],check=True)
    subprocess.run([exe],check=True)
    for source in ('marble_corner_pocket', 'marble_display_radius'):
        ui = Path(tmp) / source
        subprocess.run(['xcrun','clang','-Wall','-Werror','-framework','Foundation','-I'+str(DEVICE/'package'),
                        Path(__file__).with_name(source+'.m'),'-o',ui],check=True)
        subprocess.run([ui],check=True)
print('PASS: launch jobs, UI flags, signatures, trust cache, Data identity')
