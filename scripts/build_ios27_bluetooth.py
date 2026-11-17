#!/usr/bin/env python3
"""Package the 24B119 Bluetooth services with marble's retained runtime."""
import argparse
import hashlib
import importlib.util
import json
import plistlib
import shutil
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from assemble_ios27_runtime import unpack_addon, pack_addon
from ios27_migration import DEVICE, WORKSPACE, digest, save


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path, required=True)
    parser.add_argument('--userland', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--debug-agent', type=Path)
    parser.add_argument('--deviceaccessd', type=Path)
    parser.add_argument('--bluetoothuserd', type=Path)
    parser.add_argument('--firmware', type=Path,
                        default=WORKSPACE / 'work/UniXNU/.cache/firmware/marble/qca')
    args = parser.parse_args()
    base, userland, out = (p.resolve() for p in
                           (args.runtime, args.userland, args.output))
    if base == out:
        raise ValueError('Bluetooth output requires its own runtime directory')
    service = json.loads((userland / 'report.json').read_text())
    service['launchd_job_overrides']['com.apple.deviceaccessd'] = {
        'StandardOutPath': '/private/var/log/deviceaccessd.log',
        'StandardErrorPath': '/private/var/log/deviceaccessd.log'}
    expected = '2cac90606d92566a4109e6563a39b783e41de36cf2d6b6638f907e40998095a9'
    if service['native_input_sha256'] != expected:
        raise ValueError('Bluetooth services require the pinned 24B119 input')
    files = unpack_addon(base / 'runtime.gpuaddon')
    if any('haptics-probe' in name for name in files):
        raise ValueError('Select the retained runtime without the playback probe')
    out.mkdir(parents=True, exist_ok=True)
    trusted = set()
    debug = None
    if args.debug_agent:
        debug = json.loads((args.debug_agent / 'report.json').read_text())
        binary = args.debug_agent / 'bin/marble-debug'
        if debug['build'] != '24B119' or digest(binary) != debug['binary_sha256']:
            raise ValueError('Diagnostic service requires its recorded 24B119 binary')
        subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
        files['bin/marble-debug'] = (0o755, binary.read_bytes())
        trusted.add(bytes.fromhex(debug['cdhash']))
    device_access_bundle = None
    bluetooth_user_bundle = None
    for source_arg, daemon, bundle_name, expected_hash, expected_uuid in (
        (args.deviceaccessd, 'deviceaccessd', 'DeviceAccess.bundle',
         'ffd00b2feb421e533e9418ef3dad98d651003753946afe7f4762c1f25bed8861',
         '83F95B23-3865-33CA-B759-907AD825D80E'),
        (args.bluetoothuserd, 'bluetoothuserd', 'BluetoothUser.bundle',
         'd17048d4c855734fc94c4856cebb135c0f71b2a74edbf8749681f688b4a003cc',
         '47D926FD-2B82-3C3F-A253-B302394970E9')):
        if not source_arg:
            continue
        source = source_arg.resolve()
        if digest(source) != expected_hash:
            raise ValueError(daemon + ' input differs from the pinned 24B119 executable')
        import sys
        sys.path.insert(0, str(DEVICE / 'ios27/sources/QcaBluetooth/tools'))
        from native_ios27_24b119 import _inspect
        image = _inspect.Image(source)
        if image.uuid != expected_uuid:
            raise ValueError(daemon + ' UUID differs')
        section = next(item for item in image.sections if item['name'] == '__info_plist')
        info = plistlib.loads(image.data[section['offset']:section['offset'] + section['size']])
        if info.get('CFBundleIdentifier') != 'com.apple.' + daemon or info.get('CFBundleExecutable') != daemon:
            raise ValueError(daemon + ' embedded bundle identity differs')
        info['CFBundlePackageType'] = 'BNDL'
        bundle = out / 'services' / bundle_name
        bundle.mkdir(parents=True, exist_ok=True)
        binary = bundle / daemon
        shutil.copy2(source, binary)
        (bundle / 'Info.plist').write_bytes(plistlib.dumps(info))
        original_rights = plistlib.loads(subprocess.run(
            ['codesign', '-d', '--entitlements', ':-', str(source)],
            check=True, capture_output=True).stdout)
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
                        '--preserve-metadata=identifier,entitlements,flags', str(bundle)], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(bundle)], check=True)
        actual_rights = plistlib.loads(subprocess.run(
            ['codesign', '-d', '--entitlements', ':-', str(binary)],
            check=True, capture_output=True).stdout)
        if actual_rights != original_rights:
            raise ValueError(daemon + ' entitlements differ after bundle signing')
        detail = subprocess.run(['codesign', '-d', '--verbose=4', str(binary)],
                                check=True, capture_output=True, text=True).stderr
        cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)[1]
        trusted.add(bytes.fromhex(cdhash))
        for path in sorted(bundle.rglob('*')):
            if path.is_file():
                name = 'bin/' + bundle_name + '/' + str(path.relative_to(bundle))
                files[name] = (0o755 if path == binary else 0o644, path.read_bytes())
        executable = '/usr/libexec/' + bundle_name + '/' + daemon
        service['launchd_job_overrides'].setdefault('com.apple.' + daemon, {}).update(
            Program=executable, StandardOutPath='/private/var/log/' + daemon + '.log',
            StandardErrorPath='/private/var/log/' + daemon + '.log')
        identity = dict(input_sha256=digest(source), uuid=image.uuid,
            executable=executable, identifier=info['CFBundleIdentifier'], cdhash=cdhash,
            entitlements_preserved=True, executable_sha256=digest(binary))
        if daemon == 'deviceaccessd':
            device_access_bundle = identity
        else:
            bluetooth_user_bundle = identity
    for name, identity in service['files'].items():
        path = userland / name
        if digest(path) != identity['sha256']:
            raise ValueError('Bluetooth service hash differs: ' + name)
        subprocess.run(['codesign', '--verify', '--strict', str(path)], check=True)
        detail = subprocess.run(['codesign', '--display', '--verbose=4', str(path)],
                                check=True, capture_output=True, text=True).stderr
        actual = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
        if actual is None or actual[1] != identity['cdhash']:
            raise ValueError('Bluetooth service signature differs: ' + name)
        prefix, rest = name.split('/', 1)
        target = {'bin': 'bluetooth-bin', 'lib': 'bluetooth-lib'}[prefix]
        files[target + '/' + rest] = (0o755, path.read_bytes())
        trusted.add(bytes.fromhex(identity['cdhash']))
    marker = dict(native_input_sha256=expected,
                  files={name: item['sha256'] for name, item in service['files'].items()})
    files['bluetooth-bin/QcaBluetooth.runtime'] = (
        0o644, (json.dumps(marker, sort_keys=True) + '\n').encode())
    firmware = json.loads((DEVICE / 'firmware/bluetooth/manifest.json').read_text())
    for name, identity in firmware['files'].items():
        if Path(name).name != name:
            raise ValueError('Bluetooth firmware filename requires one component')
        path = args.firmware / name
        if digest(path) != identity['sha256'] or path.stat().st_size != identity['bytes']:
            raise ValueError('Stock Bluetooth firmware hash differs: ' + name)
        files['firmware/qca/' + name] = (0o644, path.read_bytes())
    spec = importlib.util.spec_from_file_location(
        'marble_bluetooth_runtime', DEVICE / 'ios27/source/scripts/build-boot-runtime.py')
    builder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(builder)
    with tempfile.TemporaryDirectory(prefix='marble-bluetooth-') as directory:
        scratch = Path(directory)
        source = scratch / 'launchd-base.plist'
        source.write_bytes(files['xpc/launchd.plist'][1])
        empty = scratch / 'daemons'
        empty.mkdir()
        cache = scratch / 'launchd.plist'
        merged = builder.merge_launchd_cache(
            source, empty, cache, job_overrides=service['launchd_job_overrides'])
        signature = builder.sign_launchd_cache(cache)
        for path in (cache, cache.with_suffix('.plist.sig')):
            files['xpc/' + path.name] = (0o644, path.read_bytes())
        trusted.add(bytes.fromhex(signature['cdhash']))
    old = (base / 'owner.trustcache').read_bytes()
    version, = struct.unpack_from('<I', old)
    count, = struct.unpack_from('<I', old, 20)
    if version != 2 or len(old) != 24 + 24 * count:
        raise ValueError('Retained owner trust cache requires a complete v2 module')
    entries = {old[24+i*24:44+i*24]: old[44+i*24:48+i*24] for i in range(count)}
    for value in trusted:
        entries[value] = bytes([2, 0, 0, 0])
    body = b''.join(value + entries[value] for value in sorted(entries))
    (out / 'owner.trustcache').write_bytes(
        struct.pack('<I16sI', 2, hashlib.sha256(body).digest()[:16], len(entries)) + body)
    pack_addon(files, out / 'runtime.gpuaddon')
    report = json.loads((base / 'report.json').read_text())
    if debug:
        report['usb_debug_agent'] = debug
    report.update(
        addon=str(out / 'runtime.gpuaddon'), addon_sha256=digest(out / 'runtime.gpuaddon'),
        owner_trust_cache=str(out / 'owner.trustcache'),
        trust_cache_sha256=digest(out / 'owner.trustcache'), cdhash_count=len(entries),
        files={name: dict(sha256=hashlib.sha256(data).hexdigest(), mode=mode)
               for name, (mode, data) in files.items()},
        bluetooth=dict(services=service, firmware=firmware, launchd_cache=merged,
                       launchd_signature=signature, base_runtime=str(base),
                       required_boot_args=['bluetooth=1']),
        device_result='pending')
    if device_access_bundle:
        report['device_access_bundle'] = device_access_bundle
    if bluetooth_user_bundle:
        report['bluetooth_user_bundle'] = bluetooth_user_bundle
    save(out / 'report.json', report)
    current = json.loads((DEVICE / 'CURRENT.json').read_text())
    current['audio_haptics_repair']['bluetooth'].update(
        runtime=str(out), runtime_addon_sha256=report['addon_sha256'],
        runtime_trust_sha256=report['trust_cache_sha256'],
        status='signed Bluetooth runtime built; device boot pending')
    save(DEVICE / 'CURRENT.json', current)
    print('Built marble 24B119 Bluetooth runtime: ' + str(out))


if __name__ == '__main__':
    main()
