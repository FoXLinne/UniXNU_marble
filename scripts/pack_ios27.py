#!/usr/bin/env python3
"""Pack a 24B119 marble candidate with exact kernel/runtime/system provenance."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tomllib
import zlib

from build_ios18_arm64e import read_adt, write_adt
from build_pac_uefi import build_applications, pack_boot_image
from ios27_migration import DEVICE, WORKSPACE, DEFAULT_OUTPUT, digest, record_stage, save
from marble_display_geometry import display_geometry, display_layout


# A separate allowlist keeps desktop defaults and per-run overrides out of
# the RAM-only diagnostic boot. CPU 1 belongs to resident USB via the ADT.
SENSOR_ARGS = ('keepsyms=1 debug=0x14e msgbuf=4194304 -no_slto_panic cpus=8 memory-outside=1 '
               'smp=1 armcpu-self-ipi=1 armcpu-ipi-intid=1 armcpu-redist-ipi=1 diag=1 '
               'rootstage-runtime-usb=3 marble-sensor-only=1 marble-ufs=0 marble-modem=0 '
               'marble-wifi=0 marble-adreno=0 marble-audio=0 bluetooth=0 appsync=0 serial=0')


def original_apple_adt(root, profile):
    sys.path.insert(0, str(DEVICE / 'ios27/source/scripts'))
    from unixnu.ipsw import im4p_payload
    name = next(name for name in profile['ipsw']['sha256'] if name.startswith('DeviceTree.'))
    path = root / 'ipsw/24B119' / name
    if digest(path) != profile['ipsw']['sha256'][name]:
        raise ValueError('Target Apple device tree differs from its pinned digest')
    data = im4p_payload(path.read_bytes())
    if data.startswith((b'bvx2', b'bvxn', b'bvx-')):
        packed, decoded = root / 'apple.adt.lzfse', root / 'apple.adt'
        packed.write_bytes(data)
        subprocess.run(['/usr/bin/compression_tool', '-decode', '-a', 'lzfse', '-i', str(packed),
                        '-o', str(decoded)], check=True)
        data = decoded.read_bytes()
    tree, end = read_adt(data)
    if end != len(data) or tree[0]['model'].rstrip(b'\0').decode() != profile['ipsw']['product']:
        raise ValueError('Apple device tree identity differs from iPhone12,1')
    return tree


def kernel_window(kernel, dsp, slpi, metadata, arguments, destination):
    """Use the board's versioned KernelSeed DSP and diagnostic-mailbox contract."""
    data = bytearray(kernel.read_bytes())
    data += bytes(-len(data) % 4096)
    offset = len(data)
    firmware = zlib.compress(dsp.read_bytes(), 9)
    data += firmware
    data += bytes(-len(data) % 4096)
    slpi_offset = slpi_bytes = slpi_raw = 0
    if slpi is not None:
        slpi_offset = len(data)
        slpi_payload = zlib.compress(slpi.read_bytes(), 9)
        slpi_bytes, slpi_raw = len(slpi_payload), slpi.stat().st_size
        data += slpi_payload
        data += bytes(-len(data) % 4096)
    mailbox = bytearray(1 << 20)
    struct.pack_into('<8sII', mailbox, 0, b'ROOTLOG1', 1, 0)
    struct.pack_into('<Q', mailbox, 56, metadata['logical_bytes'])
    if metadata['volume_uuid']:
        mailbox[64:101] = metadata['volume_uuid'].upper().encode() + b'\0'
    else:
        mailbox[8192:8200] = b'SENSOR01'
    struct.pack_into('<QQQ', mailbox, 104, offset, len(firmware), dsp.stat().st_size)
    encoded = arguments.encode()
    if len(encoded) >= 1000:
        raise ValueError('Boot arguments exceed the loader command-line capacity')
    mailbox[128:128 + len(encoded)] = encoded
    if slpi is not None:
        # Reserve +4096 for the firmware display handoff. The SLPI descriptor
        # starts at +16 KiB and does not overlap boot arguments or RTC.
        struct.pack_into('<8sQQQ', mailbox, 16384, b'SLPIFW1\0', slpi_offset, slpi_bytes, slpi_raw)
    data += mailbox
    destination.write_bytes(data)
    return destination


def storage_manifest(images, destination):
    if not 1 <= len(images) <= 4:
        raise ValueError('Root manifest requires one to four system/kernel windows')
    header = bytearray(4096)
    struct.pack_into('<8sII', header, 0, b'SHNGROOT', 1, len(images))
    cursor = 1 << 20
    for index, image in enumerate(images):
        name = image['name'].encode()
        if not name or len(name) > 31 or image['raw_bytes'] % 4096:
            raise ValueError('Root window requires a short name and 4K-aligned disk length')
        image['offset'] = cursor
        at = 24 + index * 128
        header[at:at + len(name)] = name
        struct.pack_into('<QQII', header, at + 32, cursor, image['raw_bytes'], 512, 1)
        header[at + 56:at + 88] = bytes.fromhex(image['sha256'])
        cursor = (cursor + image['raw_bytes'] + (1 << 20) - 1) & -(1 << 20)
    struct.pack_into('<Q', header, 16, cursor)
    header[4064:] = hashlib.sha256(header[:4064]).digest()
    (destination / 'root_manifest.bin').write_bytes(header)
    save(destination / 'storage_images.json', images)
    return cursor


def seed_metadata(seed):
    metadata = json.loads(seed.with_name('seed.json').read_text())
    profile = json.loads((DEVICE / 'profiles/marble-storage-24B119.json').read_text())
    if metadata.get('source_build') not in ('22H384', '24B119'):
        raise ValueError('Select the recorded 22H384 installation or its 24B119 Data identity')
    if (metadata['volume_uuid'].upper() != profile['data_volume_uuid'].upper()
            or metadata['logical_bytes'] != profile['data_logical_bytes']):
        raise ValueError('Data seed identity or geometry differs from this installation')
    if digest(seed) != metadata['sha256']:
        raise ValueError('Data seed differs from its recorded SHA-256')
    with seed.open('rb') as stream:
        if stream.read(8) != b'DBRDISK1':
            raise ValueError('Data seed requires the packed DBRDISK1 contract')
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--kernel', type=Path, help='Fileset kernel or its debug-screen copy')
    parser.add_argument('--sensor-only', action='store_true', help='RAM-only pre-mount SLPI capture over resident USB')
    parser.add_argument('--runtime', type=Path, help='24B119 addon and owner trust-cache build directory')
    parser.add_argument('--addon', type=Path)
    parser.add_argument('--owner-trust-cache', type=Path)
    parser.add_argument('--data-seed', type=Path)
    parser.add_argument('--dsp', type=Path, required=True)
    parser.add_argument('--slpi', type=Path, help='Compressed SLPI firmware handed off through the second mailbox page')
    parser.add_argument('--binaries', type=Path, help='Built MarbleBoot AARCH64 directory')
    parser.add_argument('--unique-chip-id', default=os.environ.get('UNIXNU_UNIQUE_CHIP_ID'))
    parser.add_argument('--marble-syscfg', action='store_true', help='Publish the marble test profile at the ADT root')
    parser.add_argument('--identity-from-adt', type=Path, help='Preserved installation ADT supplying the platform seed')
    parser.add_argument('--ram-seed', action='store_true', help='Carry the complete KernelSeed in the temporary image')
    parser.add_argument('--hold-rootstage', action='store_true', help='Hold once for firmware-side debugging before XNU')
    usb = parser.add_mutually_exclusive_group()
    usb.add_argument('--apple-usb-eight', action='store_true',
                     help='Hand the USB controller and all CPUs to XNU for a RAM-only trial')
    usb.add_argument('--resident-usb', action='store_true', help='Reserve affinity 0x100 for the firmware USB diagnostic worker')
    parser.add_argument('--retained-sleep', action='store_true', help='Enable the native retained CPU suspend/resume path')
    parser.add_argument('--ram-boot-limit', type=int, help='Fastboot max-download-size for a temporary RAM boot')
    parser.add_argument('--verbose-boot', action='store_true', help='Enable on-panel kernel text and serial output for diagnostics')
    parser.add_argument('--boot-arg', action='append', default=[], help='Override one board key=value boot argument')
    args = parser.parse_args()
    root, out = args.root.resolve(), args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    board = tomllib.loads((DEVICE / 'board.toml').read_text())
    profile = tomllib.loads((DEVICE / 'profiles/os/ios-27.2-24B119/profile.toml').read_text())
    kernel = (args.kernel or root / 'kernel.fileset.macho').resolve()
    prelink = json.loads((root / 'kernel.fileset.json').read_text())
    if (not prelink.get('mapping_complete') or not prelink.get('candidate_written')
            or prelink.get('missing') or prelink.get('stubbed') or prelink.get('allow_missing')):
        raise ValueError('Candidate requires the complete 24B119 prelink closure')
    if prelink.get('inputs', {}).get('kernelcache_sha256') != profile['kernel']['prelink']['kernelcache_sha256']:
        raise ValueError('Candidate original kernel collection differs from 24B119')
    native = root / 'kernel.native.macho'
    if prelink.get('inputs', {}).get('native_sha256') != digest(native):
        raise ValueError('Candidate native kernel differs from this board build')
    source_kernel = root / 'kernel.fileset.macho'
    if prelink.get('candidate_sha256') != digest(source_kernel):
        raise ValueError('Fileset kernel differs from its prelink report')
    if kernel != source_kernel.resolve():
        debug = json.loads(kernel.with_suffix('.debug.json').read_text())
        if debug['source_sha256'] != digest(source_kernel) or debug['debug_sha256'] != digest(kernel):
            raise ValueError('Debug image provenance differs from this fileset kernel')
    desktop = (args.runtime, args.addon, args.owner_trust_cache, args.data_seed)
    if args.sensor_only:
        if (any(desktop) or args.boot_arg or args.hold_rootstage or args.retained_sleep or args.verbose_boot
                or not all((args.ram_seed, args.slpi, args.resident_usb, args.ram_boot_limit, args.binaries))
                or kernel == source_kernel.resolve()):
            parser.error('Sensor capture requires debug kernel, resident USB, reviewed EFI, RAM seed, '
                         'SLPI and download capacity, without any desktop inputs or overrides')
        if any((out / f).exists() for f in ('root_manifest.bin', 'storage_images.json', 'kernel.patch')):
            parser.error('Select a dedicated output directory for sensor capture')
        runtime, addon, owner = {}, None, None
        metadata = dict(logical_bytes=0, volume_uuid=None, sha256=None, source_build=None)
        arguments = SENSOR_ARGS
    else:
        if not all(desktop):
            parser.error('Desktop builds require runtime, addon, owner trust cache and Data seed')
        runtime = json.loads((args.runtime / 'report.json').read_text())
        if runtime.get('build') != '24B119':
            raise ValueError('Runtime requires the 24B119 target')
        # Runtime builders record signed addon and owner module identities explicitly.
        addon, owner = args.addon.resolve(), args.owner_trust_cache.resolve()
        if runtime.get('addon_sha256') != digest(addon) or runtime.get('trust_cache_sha256') != digest(owner):
            raise ValueError('Runtime addon or owner trust module differs from its build report')
        if not 24 <= addon.stat().st_size <= 128 << 20:
            raise ValueError('Runtime addon exceeds the selected loader capacity')
        metadata = seed_metadata(args.data_seed.resolve())
        arguments = ' '.join(board['payload']['kernel_args'])
    for value in args.boot_arg:
        if not re.fullmatch(r'[A-Za-z0-9_.-]+=[A-Za-z0-9_,.:-]+', value):
            raise ValueError('Boot argument override requires a key=value token')
        if value.startswith('marble-sensor-only='):
            parser.error('Use --sensor-only to select the RAM-only boot path')
        key = value.split('=', 1)[0] + '='
        arguments = ' '.join(token for token in arguments.split() if not token.startswith(key))
        arguments += ' ' + value
    if not args.verbose_boot:
        arguments = ' '.join(t for t in arguments.split()
                             if t != '-v' and not t.startswith(('early_console=', 'serial=')))
        arguments += ' serial=0'
    if runtime.get('appsync') is False and 'appsync=0' not in arguments.split():
        raise ValueError('Runtime built without AppSync requires appsync=0')
    if args.retained_sleep:
        arguments += ' marble-sleep=1'
        board['adt']['defaults']['u32']['sleep-disabled'] = 0
    if args.resident_usb:
        arguments = arguments.replace('rootstage-runtime-usb=0', 'rootstage-runtime-usb=3')
    if args.apple_usb_eight:
        if not (args.ram_seed and args.ram_boot_limit and args.hold_rootstage):
            raise ValueError('Apple USB trial requires a held temporary RAM boot')
        arguments = arguments.replace('rootstage-runtime-usb=0', 'rootstage-runtime-usb=1')
        if [v for v in arguments.split() if v.startswith('rootstage-runtime-usb=')] != ['rootstage-runtime-usb=1']:
            raise ValueError('Conflicting XNU USB selection')
    if 'cpus=8' not in arguments.split():
        raise ValueError('The target boot policy requires all eight cores')
    slpi = args.slpi.resolve() if args.slpi else None
    if slpi and (not slpi.is_file() or slpi.stat().st_size < 4096):
        raise ValueError('SLPI firmware path is invalid')
    window = kernel_window(kernel, args.dsp.resolve(), slpi, metadata, arguments, out / 'KernelSeed.bin')
    if args.sensor_only:
        total = 0
    else:
        source_images = json.loads((DEVICE / 'records/ios27-24B119/system-images.json').read_text())
        images = []
        for name, component in [('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS')]:
            item = source_images['images'][component]
            path = Path(item['path'])
            if digest(path) != item['sha256']:
                raise ValueError('System disk differs from its 24B119 source record: ' + name)
            images.append(dict(name=name, source=str(path), format='raw', raw_bytes=path.stat().st_size,
                               sha256=item['sha256']))
        images.append(dict(name='KernelSeed', source=str(window), format='raw', raw_bytes=window.stat().st_size,
                           sha256=digest(window)))
        total = storage_manifest(images, out)
        storage = json.loads((DEVICE / 'profiles/marble-storage-24B119.json').read_text())
        partition = (storage['unixnu_last_lba'] + 1 - storage['unixnu_first_lba']) * 4096
        data_start = partition - metadata['logical_bytes'] - storage['userdata_tail_reserve_bytes']
        if total + (4 << 20) > data_start:
            raise ValueError('System image windows would overlap the reserved Data boundary')
    platform = Path(os.environ.get('MARBLE_FIRMWARE', DEVICE / 'firmware')).resolve()
    binaries = args.binaries.resolve() if args.binaries else build_applications(out / 'firmware', platform, root / 'tree')
    stage = out / 'stage/EFI/UniXNU'
    payloads = stage / 'Payloads'
    payloads.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binaries / 'UniXNU.efi', stage / 'UniXNU.efi')
    shutil.copyfile(binaries / 'DarwinBoot.efi', payloads / 'DarwinBoot.efi')
    (payloads / 'kernel.macho').unlink(missing_ok=True)
    if addon:
        shutil.copyfile(addon, payloads / 'kernel.macho.gpuaddon')
    elif (payloads / 'kernel.macho.gpuaddon').exists():
        raise ValueError('Unexpected desktop addon in sensor staging area')
    caches = [root / 'ipsw/24B119' / name for name in profile['ipsw']['sha256'] if name.endswith('.trustcache')]
    for cache in caches:
        if digest(cache) != profile['ipsw']['sha256'][cache.name]:
            raise ValueError('Original target trust cache differs: ' + cache.name)
    subprocess.run([sys.executable, str(DEVICE / 'ios27/source/scripts/bundle-ipsw-trust.py'),
                    str(payloads / 'kernel.macho.trustcache'), *map(str, caches), *([str(owner)] if owner else [])], check=True)
    if args.sensor_only:
        (payloads / 'kernel.macho.trustcache.json').replace(out / 'trustcache-inputs.json')
    identity = args.unique_chip_id
    if args.identity_from_adt:
        tree, _ = read_adt(args.identity_from_adt.read_bytes())
        chosen = next(node[0] for node in tree[1] if node[0]['name'] == b'chosen\0')
        identity = f'{int.from_bytes(chosen["unique-chip-id"], "little"):x}'
    if not identity:
        raise ValueError('Select the preserved platform identity with --identity-from-adt or --unique-chip-id')
    sys.path.insert(0, str(DEVICE / 'ios27/source/scripts'))
    from unixnu.devicetree import generate
    from unixnu.profiles import merge
    hardware = out / 'marble-hardware.dtb'
    spec = board['device_tree']
    roots = {'device': DEVICE, 'soc': DEVICE / 'socs' / board['board']['soc_source']}
    def hardware_source(value):
        prefix, separator, relative = value.partition(':')
        return roots[prefix] / relative if separator else DEVICE / value
    command = ['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(hardware)]
    for include in spec.get('include_dirs', []):
        command += ['-i', str(hardware_source(include))]
    command.append(str(hardware_source(spec['source'])))
    with (out / 'device-tree.log').open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    adt = generate(hardware, merge(profile, board), unique_chip_id=identity,
                   data=False, trust=True, addon=not args.sensor_only)
    tree, _ = read_adt(adt)
    apple = original_apple_adt(root, profile)
    apple_product = next(node[0] for node in apple[1] if node[0]['name'] == b'product\0')
    product = next(node[0] for node in tree[1] if node[0]['name'] == b'product\0')
    # MobileGestalt maps this opaque identifier to its native product enum.
    # VirtualAudio uses that enum to construct the target OS routing database
    # and actuator settings independently of the advertised UI geometry.
    if len(apple_product.get('product-id', b'')) != 20:
        raise ValueError('Target Apple device tree requires its native product-id')
    product['product-id'] = apple_product['product-id']
    for key in ('product-name', 'product-description', 'artwork-device-idiom', 'artwork-device-subtype',
                'artwork-scale-factor', 'artwork-display-gamut', 'compatible-device-fallback', 'thin-bezel'):
        if key in apple_product:
            product[key] = apple_product[key]
    if args.marble_syscfg:
        if not args.ram_seed or not args.identity_from_adt:
            raise ValueError('Test SysCfg requires RAM boot and the preserved chip seed')
        cfg = tomllib.loads((DEVICE / 'profiles/os/ios-27.2-24B119/marble-syscfg.toml').read_text())
        formats = {'model-number': r'M[A-Z0-9]{4,5}', 'region-info': r'[A-Z]{2}/A',
                   'regulatory-model-number': r'A[0-9]{4}', 'serial-number': r'[A-Z0-9]{10}'}
        if cfg.keys() != formats.keys() or any(k in tree[0] or not re.fullmatch(fmt, cfg[k])
                                                for k, fmt in formats.items()):
            raise ValueError('Unexpected or conflicting marble SysCfg')
        tree[0].update({k: value.encode('ascii') + bytes(1) for k, value in cfg.items()})
    identity_profile = profile['ui_identity']
    tree[0]['model'] = identity_profile['product'].encode() + b'\0'
    tree[0]['target-type'] = identity_profile['target_type'].encode() + b'\0'
    tree[0]['ui-hardware-model'] = identity_profile['hardware_model'].encode() + b'\0'
    product.update({'product-name': identity_profile['name'].encode() + b'\0',
                    'product-description': identity_profile['name'].encode() + b'\0',
                    'model': identity_profile['product'].encode() + b'\0',
                    'artwork-device-subtype': struct.pack('<I', identity_profile['artwork_device_subtype']),
                    'compatible-device-fallback': identity_profile['compatible_device_fallback'].encode() + b'\0',
                    'large-format-phone': struct.pack('<I', int(identity_profile['large_format_phone'])),
                    'island-notch-location': struct.pack('<I', identity_profile['island_notch_location']),
                    'chrome-identifier': identity_profile['chrome_identifier'].encode() + b'\0',
                    'oled-display': struct.pack('<I', int(identity_profile['oled_display'])),
                    'udid-version': struct.pack('<I', identity_profile['udid_version'])})
    chosen = next(node for node in tree[1] if node[0]['name'] == b'chosen\0')
    if 'marble-modem=1' in arguments.split():
        # Board-local Mav23 firmware index already present on the retained iOS volume.
        # Preserve the 27.2 product identity and the system's authentication policy.
        audited_15f = (
                runtime['addon_sha256'] == '797881f0996957e21037aac635420592ae0fbaeda774552145bd7fa19fab4e36'
                and runtime['trust_cache_sha256'] == '8278950b7cae459de784d436c41924c2540011b1a16625a0a061233d91901277')
        # The sensor desktop adds one standalone CoreMotion reader to 15f.
        # Keep the radio allowance bound to this exact reviewed runtime.
        sensor_desktop = (
                runtime.get('mode') == 'sensors21-motion-check' and args.slpi and args.ram_seed
                and runtime['addon_sha256'] == '92c1c0ddf493ba0f8a6ecd2ea9990a0fe7b2a955a8f5418660a0aa057b349709'
                and runtime['trust_cache_sha256'] == '630bddf5392f5110991a2461b22b327140f0955b1e80db041398b31c2b4d464b')
        rootdiag_15f = (
                runtime.get('mode') == 'rootdiag-ram-only'
                and runtime.get('base_addon_sha256') == '797881f0996957e21037aac635420592ae0fbaeda774552145bd7fa19fab4e36'
                and runtime.get('base_trust_cache_sha256') == '8278950b7cae459de784d436c41924c2540011b1a16625a0a061233d91901277'
                and runtime.get('radio'))
        rootdiag_sensor21 = (
                runtime.get('mode') == 'rootdiag-ram-only'
                and runtime.get('base_addon_sha256') == '92c1c0ddf493ba0f8a6ecd2ea9990a0fe7b2a955a8f5418660a0aa057b349709'
                and runtime.get('base_trust_cache_sha256') == '630bddf5392f5110991a2461b22b327140f0955b1e80db041398b31c2b4d464b'
                and runtime.get('radio'))
        display22 = (
                runtime.get('mode') == 'display22-ram-only' and args.slpi and args.ram_seed
                and runtime.get('parent_addon_sha256') == '86eec259c27661de82caed82f32f9eecbbfe94de0d5aff6051c6919700473a6e'
                and runtime.get('parent_trust_cache_sha256') == '1d3e898e4872212b8979f45b045d763c9fd8ff9d2d12ee36616fe09f6a7a8adb'
                and runtime['addon_sha256'] == '5507cb2d4d196065676ea27e3bfc105e95707f701b4cacc4307c9d1fe052f88e'
                and runtime['trust_cache_sha256'] == '76f96d486f58296fbc2408d7889e3d4a33118a8a4f1b5799fb26e53bf21039fa')
        if runtime.get('mode') == 'display23-ram-only':
            if not (args.resident_usb and args.ram_seed and args.slpi
                    and runtime['addon_sha256'] == '81a131cfe3ac34d07cfd6382607c9155c46d74b8652f7d160c9f22de20998d47'
                    and runtime['trust_cache_sha256'] == '28c25ebde3e1136b42bca59409cf476fe0d74c80044abafae8e850f18b33d585'
                    and runtime['parent_addon_sha256'] == '5507cb2d4d196065676ea27e3bfc105e95707f701b4cacc4307c9d1fe052f88e'):
                raise ValueError('Unreviewed display23 runtime or USB ownership')
        if args.apple_usb_eight and not (
                (audited_15f or rootdiag_15f or rootdiag_sensor21 or sensor_desktop or display22)
                and all(token in arguments.split() for token in ('marble-online=1', 'marble-ipa-stage=98', 'marble-ufs=1'))):
            raise ValueError('Eight-core radio trial requires the audited 15f runtime')
        if not runtime.get('radio') or not args.ram_seed or not (args.resident_usb or args.apple_usb_eight):
            raise ValueError('Radio build needs the matched RAM-only runtime and observer')
        manifest = (out / 'root_manifest.bin').read_bytes()
        if (len(manifest) != 4096 or manifest[:8] != b'SHNGROOT'
                or hashlib.sha256(manifest[:4064]).digest() != manifest[4064:]):
            raise ValueError('Incorrect marble storage manifest')
        chosen[0]['marble-trial-shngroot'] = manifest
        chipset = b'mav23\0'
        product['baseband-chipset'] = chipset
        chosen[0]['coachz-baseband'] = struct.pack('<I', 1)
        chosen[0]['boot-manifest-hash'] = bytes.fromhex(
            '4D4152424C45494F5331384241534542414E440000000000'
            '000000000000000000000000000000000000000000000001')
        if any(n[0]['name'] == b'baseband\0' for n in tree[1]):
            raise ValueError('Unexpected existing baseband node')
        tree[1].append(({'name': b'baseband\0', 'device_type': b'baseband\0',
                         'compatible': b'baseband,' + chipset, 'baseband-chipset': chipset,
                         'class': struct.pack('<I', 3), 'transport': b'pcie\0',
                         'imeisv': struct.pack('<I', 0x3c), 'device-imei': bytes(32)}, []))
    affinities = list(range(0, 0x800, 0x100))
    if args.resident_usb:
        cpus = next(node for node in tree[1] if node[0]['name'] == b'cpus\0')
        cpus[1][:] = [node for node in cpus[1]
                      if int.from_bytes(node[0].get('reg', b''), 'little') != 0x100]
        affinities.remove(0x100)
    apple_chosen = next(node[0] for node in apple[1] if node[0]['name'] == b'chosen\0')
    for key in ('crypto-hash-method', 'amfi-only-platform-code'):
        if key not in apple_chosen:
            raise ValueError('Target Apple device tree requires ' + key)
        chosen[0][key] = apple_chosen[key]
    geometry, layout = display_geometry(), display_layout('ios27')
    chosen[0]['canvas-width'] = struct.pack('<I', layout['standard_width_pixels'])
    chosen[0]['canvas-height'] = struct.pack('<I', layout['standard_height_pixels'])
    chosen[0]['display-scale'] = struct.pack('<I', geometry['scale'])
    chosen[0]['dot-pitch'] = struct.pack('<I', geometry['pixels_per_inch'])
    chosen[0]['display-physical-size-mm'] = struct.pack('<II', geometry['width_mm'], geometry['height_mm'])
    product['artwork-scale-factor'] = struct.pack('<I', geometry['scale'])
    product['display-corner-radius'] = struct.pack('<II', round(layout['corner_radius_pixels'] /
                                                layout['native_points_scale'] * 10000), 10000)
    # Capability publishing follows the board hardware; both interfaces are
    # instantiated by the selected WCN6855 and actuator drivers.
    haptics = ({'name': b'haptics\0', 'supports-3rd-party-haptics': struct.pack('<I', 1),
                'closed-loop': struct.pack('<I', 1)}, [])
    product_node = next(node for node in tree[1] if node[0]['name'] == b'product\0')
    product_node[1].append(haptics)
    arm_io = next(node for node in tree[1] if node[0]['name'] == b'arm-io\0')
    arm_io[1].append(({'name': b'bluetooth\0', 'device_type': b'bluetooth\0',
                      'compatible': b'qcom,wcn6855-bt\0',
                      'transport-encoding': struct.pack('<I', 1),
                      'transport-speed': struct.pack('<I', 3000000)}, []))
    hashed = 0xcbf29ce484222325
    seed = int(identity, 16)
    for shift in range(0, 64, 8):
        hashed = ((hashed ^ ((seed >> shift) & 255)) * 0x100000001b3) & 0xffffffffffffffff
    mac = bytearray(hashed.to_bytes(8, 'little')[:6])
    mac[0] = (mac[0] & 0xfe) | 2
    chosen[0]['mac-address-wifi0'] = bytes(mac)
    armio = next(node for node in tree[1] if node[0]['name'] == b'arm-io\0')
    intc=next(node for node in armio[1] if node[0]['name']==b'intc\0')
    intc[0]['firmware-awake']=bytes(4)
    armio[1].append(({'name': b'wlan\0', 'compatible': b'qcom,wcn6855\0', 'status': b'okay\0',
                      'local-mac-address': bytes(mac)}, []))
    memory = next(node[0] for node in chosen[1] if node[0]['name'] == b'memory-map\0')
    memory['RootDisks'] = bytes(16)
    if args.sensor_only:
        for node in (armio, product_node):
            node[1][:] = [n for n in node[1] if n[0].get('name') not in
                          (b'bluetooth\0', b'wlan\0', b'haptics\0')]
        chosen[0].pop('mac-address-wifi0', None)
        chosen[0]['marble-sensor-only'] = struct.pack('<I', 1)
    memory.pop('RAMDisk', None)
    memory.pop('PackedRAMDisk', None)
    (payloads / 'kernel.macho.adt').write_bytes(write_adt(tree))
    text = ('version = 1\n[boot]\ntimeout = 0\ndefault = "marble"\n[kits]\nautoload = false\n'
            '[[driver]]\npath = "Payloads/DarwinBoot.efi"\n[[entry]]\nid = "marble"\n'
            'title = "marble iOS 27.2"\ntype = "xnu"\npath = "Payloads/kernel.macho"\n'
            'args = ' + json.dumps(arguments) + '\n')
    (stage / 'unixnu.toml').write_text(text)
    volume = out / 'volume.img'
    volume_bytes = (sum(p.stat().st_size for p in stage.rglob('*') if p.is_file()) + (4 << 20) + (1 << 20) - 1) & -(1 << 20)
    with volume.open('wb') as stream:
        stream.truncate(volume_bytes)
    subprocess.run(['mformat', '-i', str(volume), '-v', 'MARBLEESP', '::'], check=True)
    subprocess.run(['mcopy', '-i', str(volume), '-s', '-Q', str(stage.parent), '::/'], check=True)
    if not args.sensor_only:
        encoded_arguments = arguments.encode() + b'\0'
        overlay = (struct.pack('<8sQQ32s8x', b'KPATCH01', kernel.stat().st_size,
                               len(encoded_arguments), bytes.fromhex(digest(window)))
                   + encoded_arguments + kernel.read_bytes())
        (out / 'kernel.patch').write_bytes(overlay)
    sys.path.insert(0, str(DEVICE / 'ios27/sources/XnuPrelink'))
    from kc_image import Image
    collection = Image(kernel.read_bytes())
    member = Image(collection.data, collection.entries['com.apple.kernel'][1])
    symbols = {name: address for address, names in member.symbols().items() for name in names}
    trace = symbols.get('_native_marble_boot_events')
    trust_bytes = (payloads / 'kernel.macho.trustcache').stat().st_size
    prefix = (trust_bytes + 0x1ffffff) & ~0x1ffffff
    trace_offset = ((collection.base & 0x1ffffff) + prefix + trace - collection.base) if trace else None
    blobs = [('loader.efi', (binaries / 'MarbleBootstrap.efi').read_bytes()),
             (('kernel.seed', window.read_bytes()) if args.ram_seed else ('kernel.patch', overlay)),
             ('root.gicawake', b'1'),
             ('root.usb', b'1'),
             ('root.sensors' if args.sensor_only else 'root.storage', b'1'), ('volume.img', volume.read_bytes())]
    if trace_offset is not None:
        blobs.insert(1, ('root.trace', struct.pack('<Q', trace_offset)))
    if not args.resident_usb:
        blobs.insert(2, ('root.nativeusb', b'1'))
    if args.hold_rootstage:
        blobs.insert(1, ('root.stage', b'1'))
    body = b''.join(struct.pack('<16sII', name.encode(), len(data), 0) + data + bytes(-len(data) % 16)
                    for name, data in blobs) + bytes(24)
    boot = pack_boot_image(out, platform, struct.pack('<II', 0x50554e58, len(body)) + body, 'marble_ios27_temporary_boot.img')
    capacity = args.ram_boot_limit or board['package']['boot_partition_bytes']
    if not 0 < capacity <= 0xffffffff:
        raise ValueError('Boot image capacity requires a positive 32-bit byte count')
    if boot.stat().st_size > capacity:
        raise ValueError('Candidate boot image exceeds the board boot-image capacity')
    report = {'target': 'ios-27.2-24B119', 'image': str(boot), 'image_sha256': digest(boot),
              'delivery': 'fastboot-boot' if args.ram_boot_limit else 'boot-partition',
              'image_capacity_bytes': capacity,
              'boot_argument_overrides': args.boot_arg, 'verbose_boot': args.verbose_boot,
              'quiet_firmware': 'uefi-quiet' in binaries.parts,
              'kernel': str(kernel), 'kernel_sha256': digest(kernel), 'boot_args': arguments,
              'usb_owner': 'firmware-resident' if args.resident_usb else 'kernel',
              'enabled_cpu_affinities': affinities,
              'resident_usb_affinity': 0x100 if args.resident_usb else None,
              'hold_rootstage': args.hold_rootstage,
              'sensor_only': args.sensor_only, 'system_source': 'none' if args.sensor_only else 'ufs', 'kernel_source': 'boot-image', 'storage_bytes': total,
              'kernel_seed_source': 'ram' if args.ram_seed else 'installed-ufs-window-with-ram-overlay',
              'kernel_overlay_sha256': None if args.ram_seed else digest(out / 'kernel.patch'),
              'boot_log_offset': trace_offset,
              'ram_seed_sha256': digest(window),
              'data_logical_bytes': metadata['logical_bytes'], 'data_uuid': metadata['volume_uuid'],
              'data_seed_sha256': metadata['sha256'], 'addon_sha256': digest(addon) if addon else None,
              'data_source': 'none' if args.sensor_only else 'existing-ufs', 'data_reference_build': metadata['source_build'],
              'data_reference_purpose': None if args.sensor_only else 'preserved installation UUID and geometry; target OS performs on-device migration',
              'owner_trust_cache_sha256': digest(owner) if owner else None, 'dsp_sha256': digest(args.dsp),
              'slpi_sha256': digest(slpi) if slpi else None,
              'adt_sha256': digest(payloads / 'kernel.macho.adt'),
              'hardware_dtb': str(hardware), 'hardware_dtb_sha256': digest(hardware),
              'hardware_sources': {str(path): digest(path) for path in
                                   [hardware_source(spec['source']), roots['soc'] / 'dts/sm7475.dtsi']}, 'runtime_report': str(args.runtime / 'report.json') if args.runtime else None,
              'system_product': profile['ipsw']['product'], 'ui_identity': identity_profile,
              'source_baseline': '780d3b2d', 'device_result': 'pending'}
    if args.sensor_only:
        report['efi_binaries'] = str(binaries)
        report['efi_sha256'] = {f: digest(binaries / f) for f in
                                ('MarbleBootstrap.efi', 'DarwinBoot.efi', 'UniXNU.efi')}
        report['trustcache_sha256'] = digest(payloads / 'kernel.macho.trustcache')
        report['snapshot'] = {'version': 1, 'bytes': 512, 'command': 'oem sensors'}
    save(out / 'candidate.json', report)
    record_stage('image', 'built', candidate=str(out / 'candidate.json'), image=str(boot), image_sha256=digest(boot))
    print(boot)


if __name__ == '__main__':
    main()
