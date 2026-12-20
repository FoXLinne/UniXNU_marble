#!/usr/bin/env python3
"""Audit the actual Android boot image, UFS inputs and panic kernel together."""
import argparse
import hashlib
import hmac
import json
from pathlib import Path
import struct
import tomllib
import zlib

from ios27_migration import DEVICE, DEFAULT_OUTPUT, digest, save
from build_ios18_arm64e import read_adt


def require(value, message):
    if not value:
        raise ValueError(message)


def check_sensor_seed(seed, kernel, report):
    from pack_ios27 import SENSOR_ARGS
    require(report['boot_args'] == SENSOR_ARGS and report['delivery'] == 'fastboot-boot'
            and report['kernel_seed_source'] == 'ram' and report['usb_owner'] == 'firmware-resident'
            and not report['hold_rootstage'] and report['data_source'] == report['system_source'] == 'none'
            and report['storage_bytes'] == report['data_logical_bytes'] == 0
            and all(report[k] is None for k in ('data_uuid', 'data_seed_sha256', 'addon_sha256',
                                                 'kernel_overlay_sha256', 'owner_trust_cache_sha256')),
            'Expected sensor-only RAM configuration')
    mailbox = seed[-1048576:]
    expected = bytearray(1048576)
    struct.pack_into('<8sI', expected, 0, b'ROOTLOG1', 1)
    expected[128:128+len(SENSOR_ARGS)] = SENSOR_ARGS.encode()
    expected[8192:8200] = b'SENSOR01'
    expected[16384:16392] = b'SLPIFW1\0'
    cursor = kernel.stat().st_size
    for key, pos, raw_size, sha in (
        ('dsp', 104, 22787000, '8a4fad3f6f746dc3d3fee0864365cc208a20c7406b7f8cda1a02b146bd7c094e'),
        ('slpi', 16392, 7385896, 'cfe71754ea64d386bf6272d0560d4a64bcfd01294c2e2d69ba59b2b9b5c2b1aa')):
        offset, size, unpacked = struct.unpack_from('<QQQ', mailbox, pos)
        require(offset == (cursor+4095) & ~4095 and not any(seed[cursor:offset])
                and unpacked == raw_size and size and offset+size <= len(seed)-len(mailbox),
                key+' descriptor or padding differs')
        expected[pos:pos+24] = mailbox[pos:pos+24]
        dec = zlib.decompressobj()
        data = dec.decompress(seed[offset:offset+size], raw_size+1)
        require(dec.eof and not dec.unused_data and len(data) == raw_size and
                hashlib.sha256(data).hexdigest() == sha == report[key+'_sha256'], key+' firmware differs')
        cursor = offset + size
    require(len(seed)-len(mailbox) == (cursor+4095) & ~4095 and not any(seed[cursor:-len(mailbox)])
            and mailbox == expected, 'Invalid sensor-only mailbox or trailing data')


def check_sensor_esp(root, blobs, report):
    import subprocess
    efi = Path(report['efi_binaries'])
    loader = blobs['loader.efi']
    require(loader == (efi/'MarbleBootstrap.efi').read_bytes() and
            all(s in loader for s in (b'oem sensors', b'sensor diagnostics only', b'root.sensors')),
            'Sensor loader mismatch')
    volume = root/'volume.img'
    files = {'UniXNU.efi', 'unixnu.toml', 'Payloads/DarwinBoot.efi',
             'Payloads/kernel.macho.adt', 'Payloads/kernel.macho.trustcache'}
    entries = subprocess.check_output(['mdir','-i',volume,'-b','-s','::/'], text=True).splitlines()
    require({p for p in entries if not p.endswith('/')} == {'::/EFI/UniXNU/'+n for n in files},
            'Unexpected sensor ESP files')
    for name in files:
        data = subprocess.check_output(['mtype','-i',volume,'::/EFI/UniXNU/'+name])
        require(data == (root/'stage/EFI/UniXNU'/name).read_bytes(), 'ESP mismatch '+name)
        if name.endswith('.efi'):
            require(data == (efi/Path(name).name).read_bytes(), 'EFI differs')
        elif name == 'unixnu.toml':
            config = tomllib.loads(data.decode())
            require(len(config['entry']) == 1 and config['entry'][0]['args'] == report['boot_args']
                    and config['entry'][0]['path'] == 'Payloads/kernel.macho' and not config['kits']['autoload']
                    and config['driver'] == [{'path':'Payloads/DarwinBoot.efi'}], 'ESP config differs')
        elif name.endswith('.trustcache'):
            require(hashlib.sha256(data).hexdigest() == report['trustcache_sha256'] ==
                    'dc5c7f492b2eb6bcbdb418282d22472579067dff68be938f56aec819303a44a9',
                    'Expected two original 24B119 trust caches')
        else:
            require(hashlib.sha256(data).hexdigest() == report['adt_sha256'], 'ADT mismatch')
            tree, _ = read_adt(data)
            nodes = {a['name'].rstrip(b'\0'): children for a, children in tree[1]}
            require(b'xiaomi,marble' in tree[0]['compatible'].split(b'\0')
                    and [int.from_bytes(a['reg'],'little') for a,_ in nodes[b'cpus']] == report['enabled_cpu_affinities']
                    and not any(k in data.lower() for k in (b'baseband', b'wlan', b'bluetooth'))
                    and [set(a) for a,_ in nodes[b'chosen'] if a['name']==b'memory-map\0']
                    == [{'TrustCache','RootDisks','name'}], 'Sensor ADT identity, CPU or RAM map differs')


def check(candidate):
    root = candidate.parent
    report = json.loads(candidate.read_text())
    board = tomllib.loads((DEVICE / 'board.toml').read_text())
    image = Path(report['image'])
    raw = image.read_bytes()
    require(digest(image) == report['image_sha256'], 'Boot image digest differs')
    capacity = board['package']['boot_partition_bytes']
    if report.get('delivery') == 'fastboot-boot':
        capacity = report['image_capacity_bytes']
        require(type(capacity) is int and 0 < capacity <= 0xffffffff,
                'Fastboot download capacity requires a positive 32-bit byte count')
    require(len(raw) <= capacity, 'Boot image capacity exceeded')
    require(raw[:8] == b'ANDROID!' and struct.unpack_from('<I', raw, 40)[0] == 4,
            'Expected Android boot header version 4')
    kernel_bytes = struct.unpack_from('<I', raw, 8)[0]
    inflater = zlib.decompressobj(16 + zlib.MAX_WBITS)
    firmware = inflater.decompress(raw[4096:4096 + kernel_bytes]) + inflater.flush()
    require(inflater.eof and inflater.unused_data[:4] == bytes.fromhex('d00dfeed'),
            'Firmware gzip member or appended device tree is invalid')
    marker = struct.pack('<I', 0x50554e58)
    payload = firmware.find(marker + struct.pack('<I', len(firmware)))
    # The payload length follows its magic; its end is the raw firmware end.
    at, matches = 0, []
    while True:
        at = firmware.find(marker, at)
        if at < 0:
            break
        if at + 8 <= len(firmware):
            length = struct.unpack_from('<I', firmware, at + 4)[0]
            if at + 8 + length == len(firmware):
                matches.append(at)
        at += 4
    require(len(matches) == 1, 'Expected one bounded UniXNU payload')
    at, blobs = matches[0] + 8, {}
    while at + 24 <= len(firmware):
        name, length, reserved = struct.unpack_from('<16sII', firmware, at)
        if name == bytes(16):
            break
        name = name.split(b'\0')[0].decode()
        require(name not in blobs and reserved == 0 and at + 24 + length <= len(firmware),
                'Invalid payload entry: ' + name)
        blobs[name] = firmware[at + 24:at + 24 + length]
        at += 24 + ((length + 15) & ~15)
    sensors = report.get('sensor_only') is True
    if sensors:
        require(firmware[at:] == bytes(24) and set(blobs) == {'root.sensors','root.usb','root.gicawake',
                'kernel.seed','volume.img','root.trace','loader.efi'}
                and all(blobs[k] == b'1' for k in ('root.sensors','root.usb','root.gicawake')),
                'Invalid sensor payload selection')
    overlay = report['kernel_seed_source'] == 'installed-ufs-window-with-ram-overlay'
    expected = {'loader.efi', 'root.usb', 'root.sensors' if sensors else 'root.storage', 'root.gicawake', 'volume.img'}
    resident = report.get('usb_owner') == 'firmware-resident'
    if not resident:
        expected.add('root.nativeusb')
    if report.get('hold_rootstage'):
        expected.add('root.stage')
    ram_seed = report['kernel_seed_source'] == 'ram'
    if ram_seed:
        expected.add('kernel.seed')
    if overlay:
        expected.add('kernel.patch')
    if report.get('boot_log_offset') is not None:
        expected.add('root.trace')
        require(blobs.get('root.trace') == struct.pack('<Q',report['boot_log_offset']), 'Boot event offset differs')
    require(set(blobs) == expected, 'Boot payload selection differs from candidate')
    require(blobs['volume.img'] == (root / 'volume.img').read_bytes(), 'Embedded ESP differs')
    require(report['kernel_seed_source'] in ('ram', 'installed-ufs-window', 'installed-ufs-window-with-ram-overlay'),
            'UFS seed selection differs')
    affinities = [i for i in range(0, 0x800, 0x100) if not resident or i != 0x100]
    require(report['enabled_cpu_affinities'] == affinities, 'CPU ownership differs')
    if resident:
        require(report.get('resident_usb_affinity') == 0x100, 'Resident firmware CPU ownership differs')
    arguments = report['boot_args'].split()
    if report.get('verbose_boot') is False:
        require('-v' not in arguments and not any(a.startswith('early_console=') for a in arguments)
                and [a for a in arguments if a.startswith('serial=')] == ['serial=0'],
                'Quiet boot unexpectedly enables console output')
    require('cpus=8' in arguments, 'Eight-core boot argument required')
    require(not any(a.startswith('maxmem=') for a in arguments), 'Boot arguments cap physical memory')
    kernel = Path(report['kernel'])
    require(digest(kernel) == report['kernel_sha256'], 'Debug kernel digest differs')
    stage = root / 'stage/EFI/UniXNU/Payloads'
    if overlay:
        patch = blobs['kernel.patch']
        magic, kernel_bytes, argument_bytes, seed_hash = struct.unpack_from('<8sQQ32s', patch)
        require(magic == b'KPATCH01' and kernel_bytes == kernel.stat().st_size
                and 1 <= argument_bytes <= 1000 and len(patch) == 64 + argument_bytes + kernel_bytes,
                'RAM overlay header differs')
        require(patch[64:64 + argument_bytes] == report['boot_args'].encode() + b'\0'
                and patch[64 + argument_bytes:] == kernel.read_bytes(), 'RAM overlay kernel or arguments differ')
        require(hashlib.sha256(patch).hexdigest() == report['kernel_overlay_sha256']
                and seed_hash.hex() == report['ram_seed_sha256'], 'RAM overlay provenance differs')
        require(not (stage / 'kernel.macho').exists(), 'ESP duplicates the selected RAM overlay kernel')
    elif ram_seed:
        seed_bytes = blobs['kernel.seed']
        require(hashlib.sha256(seed_bytes).hexdigest() == report['ram_seed_sha256']
                and seed_bytes == (root / 'KernelSeed.bin').read_bytes()
                and seed_bytes.startswith(kernel.read_bytes()), 'Complete RAM kernel seed differs')
        require(seed_bytes[-1048576+128:][:1000].split(b'\0')[0] == report['boot_args'].encode(),
                'Complete RAM seed arguments differ')
        require(not (stage / 'kernel.macho').exists(), 'Duplicate ESP kernel')
    else:
        require(digest(stage / 'kernel.macho') == digest(kernel), 'ESP kernel differs')
    if sensors:
        check_sensor_seed(seed_bytes, kernel, report)
        check_sensor_esp(root, blobs, report)
    else:
        require(digest(stage / 'kernel.macho.gpuaddon') == report['addon_sha256'], 'ESP runtime differs')
        images = json.loads((root / 'storage_images.json').read_text())
        header = (root / 'root_manifest.bin').read_bytes()
        require(len(header) == 4096 and header[:8] == b'SHNGROOT'
                and hashlib.sha256(header[:4064]).digest() == header[4064:], 'UFS manifest digest differs')
        for index, entry in enumerate(images):
            source = Path(entry['source'])
            require(source.stat().st_size == entry['raw_bytes'] and digest(source) == entry['sha256'],
                    'UFS window identity differs: ' + entry['name'])
            offset = 24 + index * 128
            require(struct.unpack_from('<QQ', header, offset + 32) == (entry['offset'], entry['raw_bytes']),
                    'UFS manifest extent differs')
            require(header[offset + 56:offset + 88] == bytes.fromhex(entry['sha256']), 'UFS extent hash differs')
        seed = next(Path(e['source']) for e in images if e['name'] == 'KernelSeed')
        with seed.open('rb') as stream:
            require(stream.read(kernel.stat().st_size) == kernel.read_bytes(), 'KernelSeed kernel differs')
            stream.seek(-1048576, 2)
            mailbox = stream.read(4096)
        require(mailbox[:8] == b'ROOTLOG1'
                and mailbox[64:101].split(b'\0')[0].decode() == report['data_uuid']
                and struct.unpack_from('<Q', mailbox, 56)[0] == report['data_logical_bytes'],
                'Persistent Data identity differs')
    import sys
    sys.path.insert(0, str(DEVICE / 'ios27/sources/XnuPrelink'))
    from kc_image import Image
    collection = Image(kernel.read_bytes())
    member = Image(collection.data, collection.entries['com.apple.kernel'][1])
    from fileset_emit import prelink_info
    _, metadata = prelink_info(collection)
    platform = [entry for entry in metadata['_PrelinkInfoDictionary']
                if entry['CFBundleIdentifier'] == 'com.apple.driver.AppleARMPlatform']
    require(len(platform) == 1 and not platform[0].get('IOKitPersonalities'),
            'Board CPU matching requires native ArmCpu with AppleARMPlatform dependency classes')
    require(b"'IOClass'         = ArmCpu;" in collection.data
            and b"'IOClass'         = ArmDTPlatform;" in collection.data,
            'Native CPU/platform catalogue entries are absent')
    properties, _ = read_adt((root / 'stage/EFI/UniXNU/Payloads/kernel.macho.adt').read_bytes())
    from pack_ios27 import original_apple_adt
    os_profile = tomllib.loads((DEVICE / 'profiles/os/ios-27.2-24B119/profile.toml').read_text())
    original = original_apple_adt(DEFAULT_OUTPUT, os_profile)
    native_product = next(node[0] for node in original[1] if node[0]['name'] == b'product\0')
    product = next(node[0] for node in properties[1] if node[0]['name'] == b'product\0')
    require(len(product.get('product-id', b'')) == 20
            and product['product-id'] == native_product.get('product-id'),
            'Native MobileGestalt product identity differs from the target OS device tree')
    defaults = next(node[0] for node in properties[1] if node[0]['name'] == b'defaults\0')
    vnode_budget = board['adt']['defaults']['u32']['kern.maxvnodes']
    require(defaults.get('kern.maxvnodes') == struct.pack('<I', vnode_budget)
            and vnode_budget >= 66560, 'Board vnode budget is absent or too small for migration')
    retained_sleep = 'marble-sleep=1' in report['boot_args'].split()
    require(defaults.get('sleep-disabled') == struct.pack('<I', 0 if retained_sleep else 1),
            'Root-domain sleep policy differs from the selected CPU resume path')
    if retained_sleep:
        require(b'native_marble_retained_sleep' in collection.data,
                'Retained sleep requires the board CPU resume implementation')
    buttons = next((node[0] for node in properties[1] if node[0]['name'] == b'buttons\0'), None)
    require(buttons is not None and buttons.get('home-button-type') == struct.pack('<I', 2)
            and buttons.get('button-names') == b'hold\0voldown\0volup\0',
            'Marble requires the phone navigation capability and its physical button set')
    chosen = next(node[0] for node in properties[1] if node[0]['name'] == b'chosen\0')
    armio = next(node for node in properties[1] if node[0]['name'] == b'arm-io\0')
    gic = next((node[0] for node in armio[1] if node[0]['name'] == b'intc\0'), None)
    require(gic is not None and gic.get('compatible') == b'arm,gic-v3\0', 'Board GIC node is absent')
    child_base, bus_base, bus_size = struct.unpack('<3Q', armio[0]['ranges'])
    dist, dist_size, redist, redist_size = struct.unpack('<4Q', gic['reg'])
    require(bus_base+dist-child_base == 0x17100000 and dist_size == 0x10000
            and bus_base+redist-child_base == 0x17180000 and redist_size == 0x200000
            and int.from_bytes(gic['redistributor-stride'],'little') == 0x40000,
            'Board GIC windows or redistributor stride differs from firmware')

    require(chosen.get('crypto-hash-method') == b'sha2-384\0'
            and chosen.get('amfi-only-platform-code') == bytes(4),
            '24B119 crypto and AMFI device-tree inputs differ')
    names = {n: a for a, ns in member.symbols().items() for n in ns}
    require(struct.unpack('<I', member.read(names['_native_ios27_ce_page_shift'], 4))[0] == 14,
            'AMFI query stack ABI differs')
    if sensors:
        for key, size in [('adsp',22787000),('slpi',7385896)]:
            require(struct.unpack('<Q',member.read(names['_marble_'+key+'_firmware_size'],8))[0] == size,
                    'Incorrect kernel DSP size '+key)
        require(b'MarbleSensors: pre-mount capture started' in collection.data, 'Missing capture entry')
    seal = json.loads(kernel.with_suffix(kernel.suffix + '.crypto-hmac.json').read_text())
    code = int(seal['code_file_offset'], 0)
    field = int(seal['hmac_file_offset'], 0)
    body = kernel.read_bytes()
    require(body[field:field + 32] == hmac.digest(b'\0', body[code:code + seal['code_bytes']], 'sha256'),
            'Instrumented source POST HMAC differs')
    proof = root / 'kernel-proof' if (root / 'kernel-proof').is_dir() else DEFAULT_OUTPUT
    prelink = json.loads((proof / 'kernel.fileset.json').read_text())
    if proof != DEFAULT_OUTPUT:
        debug = json.loads(kernel.with_suffix('.debug.json').read_text())
        require(debug['debug_sha256'] == digest(kernel) and debug['source_sha256'] ==
                prelink['candidate_sha256'] == digest(proof / 'kernel.fileset.macho') and
                prelink['inputs']['native_sha256'] == digest(proof / 'kernel.native.macho'),
                'Archived kernel proof does not match this candidate')
    require(prelink['mapping_complete'] and prelink['candidate_written'] and not prelink['missing']
            and not prelink['stubbed'] and not prelink['allow_missing'] and not prelink['deferred_sites'],
            'Strict prelink closure incomplete')
    return {'target': report['target'], 'sensor_only': sensors, 'status': 'host-audited', 'candidate': str(candidate),
            'image_sha256': digest(image), 'image_bytes': len(raw),
            'boot_capacity_bytes': capacity,
            'payload_blobs': {n: len(v) for n, v in blobs.items()},
            'kernel_sha256': digest(kernel), 'closure_components': len(prelink['closure']),
            'missing_references': 0, 'stubbed_references': 0, 'post_hmac': 'verified',
            'cpu_affinities': report['enabled_cpu_affinities'], 'data_uuid': report['data_uuid'],
            'cpu_ownership': '7 XNU + 1 resident firmware' if resident else '8 XNU',
            'kernel_selection': 'RAM overlay' if overlay else ('RAM seed' if ram_seed else 'installed UFS seed'),
            'device_result': 'pending'}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', required=True, type=Path)
    args = parser.parse_args()
    result = check(args.candidate.resolve())
    save(args.candidate.resolve().parent / 'host-audit.json', result)
    print(json.dumps(result, indent=2))
