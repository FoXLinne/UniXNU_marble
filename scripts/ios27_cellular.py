# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Opt-in 24B119 cellular runtime and board firmware handoff."""
import hashlib
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile

LABEL = 'org.unixnu.marble.cellular'
PROGRAM = 'marble-cellular'
# Shared directory key for the marble Mav23 Preboot layout, not a device ID.
PREBOOT_KEY = b'MARBLEIOS18BASEBAND'.ljust(47, b'\0') + b'\1'


def add_service(files, output, cache):
    from ios27_target import DEVICE as REPO, DEFAULT_OUTPUT
    from marble_native_metal import sign_4k
    import runpy

    source = REPO / 'package/MarbleCellularAgent.mm'
    boot = runpy.run_path(str(DEFAULT_OUTPUT/'tree/scripts/build-boot-runtime.py'))
    program = 'bin/' + PROGRAM
    if program in files:
        raise ValueError('Duplicate cellular service in runtime')
    with tempfile.TemporaryDirectory(dir=output) as directory:
        work = Path(directory)
        exe = work / PROGRAM
        subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang++', '-std=c++17', '-fobjc-arc',
            '-Wall', '-Wextra', '-Werror', '-target', 'arm64e-apple-ios27.2', '-Os',
            '-framework', 'Foundation', '-framework', 'SystemConfiguration',
            '-framework', 'CoreTelephony', source, '-o', exe], check=True)
        identity = sign_4k(exe, LABEL)
        job = dict(Label=LABEL, ProgramArguments=['/usr/libexec/' + PROGRAM, '--network-only'],
                   UserName='root', GroupName='wheel', RunAtLoad=True, KeepAlive=True,
                   ProcessType='Background', ThrottleInterval=15, Umask=0o77)
        jobs = work / 'daemons'
        jobs.mkdir()
        (jobs / (LABEL + '.plist')).write_bytes(plistlib.dumps(job))
        merged = work / 'launchd.plist'
        change = boot['merge_launchd_cache'](cache, jobs, merged)
        if not change['original_entries_preserved'] or len(change['added_jobs']) != 1:
            raise ValueError('Expected exactly one additional launchd service')
        signature = boot['sign_launchd_cache'](merged)
        files[program] = (0o755, exe.read_bytes())
        for path in (merged, merged.with_suffix('.plist.sig')):
            files['xpc/' + path.name] = (0o644, path.read_bytes())
        return dict(cdhash=identity, launchd=change, signature=signature,
                    source_sha256=hashlib.sha256(source.read_bytes()).hexdigest())


def boot_arguments(arguments, runtime, native, ram_limit):
    tokens = arguments.split()
    modem = [token for token in tokens if token.partition('=')[0] == 'marble-modem']
    if modem not in ([], ['marble-modem=0'], ['marble-modem=1']):
        raise ValueError('Select exactly one supported modem mode')
    enabled = modem == ['marble-modem=1']
    if enabled != bool(runtime.get('cellular')):
        raise ValueError('Select the matching cellular kernel, runtime and marble-modem=1')
    if not enabled:
        return arguments
    if not ram_limit or ram_limit < 0 or not {'marble-ipa-stage=98', 'marble-online=1',
                             'marble-audio=2', 'marble-haptics=2'} <= set(tokens):
        raise ValueError('Cellular requires the stage 98 RAM boot profile in docs/CELLULAR.md')
    names = subprocess.check_output(['xcrun', 'nm', '-Uj', str(native)], text=True).splitlines()
    required = {'_marble_modem_start'}
    if runtime.get('cellular_voice', True):
        required |= {'_marble_voice_demand', '_native_xigua_ioa2'}
    if not required <= set(names):
        raise ValueError('Missing cellular drivers in the native kernel')
    result = []
    for token in tokens:
        key, _, value = token.partition('=')
        if key == 'sheng-disable-jobs':
            jobs = [name for name in value.split(',') if name != 'com.apple.CommCenter']
            if not jobs:
                continue
            token = key + '=' + ','.join(jobs)
        result.append(token)
    return ' '.join(result)


def add_baseband(tree, product, chosen, manifest):
    if (len(manifest) != 4096 or manifest[:16] != b'SHNGROOT' + struct.pack('<II', 1, 3)
            or hashlib.sha256(manifest[:4064]).digest() != manifest[4064:]):
        raise ValueError('Invalid marble storage manifest')
    if any(node[0]['name'] == b'baseband\0' for node in tree[1]):
        raise ValueError('Unexpected existing baseband node')
    chipset = b'mav23\0'
    product['baseband-chipset'] = chipset
    chosen['marble-trial-shngroot'] = manifest
    chosen['coachz-baseband'] = struct.pack('<I', 1)
    chosen['boot-manifest-hash'] = PREBOOT_KEY
    tree[1].append(({'name': b'baseband\0', 'device_type': b'baseband\0',
                     'compatible': b'baseband,' + chipset, 'baseband-chipset': chipset,
                     'class': struct.pack('<I', 3), 'transport': b'pcie\0',
                     'imeisv': struct.pack('<I', 0x3c), 'device-imei': bytes(32)}, []))
