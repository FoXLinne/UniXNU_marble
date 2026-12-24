"""Build the board speaker, cellular audio and actuator HAL."""
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile

from target import DEVICE, DEPLOYMENT_TARGET, IOS_TARGET


def build_driver(hal, ios, mac):
    bundle = hal / 'MarbleHaptics.driver'
    bundle.mkdir(exist_ok=True)
    binary = bundle / 'MarbleHaptics'
    with tempfile.TemporaryDirectory() as temporary:
        headers = Path(temporary) / 'CoreAudio'
        headers.mkdir()
        for name in ('AudioServerPlugIn.h', 'AudioHardware.h', 'AudioHardwareBase.h'):
            (headers / name).symlink_to(mac / 'System/Library/Frameworks/CoreAudio.framework/Headers' / name)
        subprocess.run(['xcrun', 'clang', '-target', IOS_TARGET, '-isysroot', ios,
            '-DMARBLE_CELLULAR=1',
            '-I', temporary, '-I', str(DEVICE / 'package'), '-O2', '-g0', '-Wall', '-Wextra', '-Werror',
            '-bundle', '-fvisibility=hidden',
            '-framework', 'CoreFoundation',
            str(DEVICE / 'hal/MarbleHapticsPlugIn.c'), '-o', str(binary)], check=True)
    factory = 'EF40B271-9792-4B16-8844-D3E83423F28C'
    info = {'CFBundleDevelopmentRegion': 'en', 'CFBundleExecutable': 'MarbleHaptics',
        'CFBundleIdentifier': 'org.unixnu.marble.haptics', 'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': 'MarbleHaptics', 'CFBundlePackageType': 'BNDL',
        'CFBundleShortVersionString': '1.0', 'CFBundleVersion': '1',
        'CFBundleSupportedPlatforms': ['iPhoneOS'], 'MinimumOSVersion': DEPLOYMENT_TARGET,
        'CFPlugInFactories': {factory: 'MarbleHaptics_Create'},
        'CFPlugInTypes': {'443ABAB8-E7B3-491A-B985-BEB9187030DB': [factory]}}
    (bundle / 'Info.plist').write_bytes(plistlib.dumps(info))
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier',
        'org.unixnu.marble.haptics', bundle], check=True)
    subprocess.run(['codesign', '--verify', '--strict', bundle], check=True)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', bundle], capture_output=True, text=True, check=True).stderr
    cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M).group(1)
    return cdhash
