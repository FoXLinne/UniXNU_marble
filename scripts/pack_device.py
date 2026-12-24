#!/usr/bin/env python3
"""Assemble the marble RootStage boot partition image."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tomllib
from copy import deepcopy
import zlib

from adt import read_adt, write_adt
from build_pac_uefi import pack_boot_image
from target import (BUILD, DEVICE, IMAGE, INPUTS, KERNEL, STORAGE, SYSTEM,
                    WORKSPACE, digest, save, storage)
from marble_display_geometry import display_geometry, display_layout


def original_apple_adt(root, profile):
    sys.path.insert(0, str(DEVICE / 'shared/source/scripts'))
    from unixnu.ipsw import im4p_payload
    name = next(name for name in profile['ipsw']['sha256'] if name.startswith('DeviceTree.'))
    path = root / 'ipsw' / name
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


def ui_identity_adt(identity, output):
    sys.path.insert(0, str(DEVICE / 'shared/source/scripts'))
    from unixnu.ipsw import im4p_payload
    path = WORKSPACE / identity['device_tree']
    if digest(path) != identity['device_tree_sha256']:
        raise ValueError('UI identity device tree differs from the pinned device reference')
    data = im4p_payload(path.read_bytes())
    if data.startswith((b'bvx2', b'bvxn', b'bvx-')):
        packed, decoded = output/'ui-identity.lzfse', output/'ui-identity.adt'
        packed.write_bytes(data)
        subprocess.run(['/usr/bin/compression_tool', '-decode', '-a', 'lzfse', '-i', str(packed),
                        '-o', str(decoded)], check=True)
        data = decoded.read_bytes()
    tree, end = read_adt(data)
    expected_model = identity.get('device_tree_product', identity['product'])
    if end != len(data) or tree[0]['model'].rstrip(b'\0').decode() != expected_model:
        raise ValueError('UI identity model differs from the selected device tree')
    return tree


def kernel_window(kernel, dsp, metadata, arguments, destination, slpi):
    """Use the board's versioned KernelSeed DSP and diagnostic-mailbox contract."""
    data = bytearray(kernel.read_bytes())
    data += bytes(-len(data) % 4096)
    offset = len(data)
    firmware = zlib.compress(dsp.read_bytes(), 9)
    data += firmware
    data += bytes(-len(data) % 4096)
    slpi_bytes = slpi.read_bytes()
    if len(slpi_bytes) > 0x1900000:
        raise ValueError('SLPI image exceeds carveout capacity')
    slpi_offset = len(data)
    slpi_packed = zlib.compress(slpi_bytes, 9)
    data += slpi_packed
    data += bytes(-len(data) % 4096)
    slpi_entry = (slpi_offset, len(slpi_packed), len(slpi_bytes))
    mailbox = bytearray(1 << 20)
    struct.pack_into('<8sII', mailbox, 0, b'ROOTLOG1', 1, 0)
    struct.pack_into('<Q', mailbox, 56, metadata['logical_bytes'])
    mailbox[64:101] = metadata['volume_uuid'].upper().encode() + b'\0'
    struct.pack_into('<QQQ', mailbox, 104, offset, len(firmware), dsp.stat().st_size)
    struct.pack_into('<8sQQQ', mailbox, 1152, b'SLPI2MBN', *slpi_entry)
    encoded = arguments.encode()
    if len(encoded) >= 1000:
        raise ValueError('Boot arguments exceed the loader command-line capacity')
    mailbox[128:128 + len(encoded)] = encoded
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


def pack(kernel, runtime_dir, destination):
    out = BUILD / 'package'
    root = INPUTS / 'system'
    dsp = INPUTS / 'firmware/adsp2.mbn'
    slpi = INPUTS / 'firmware/slpi2.mbn'
    binaries = INPUTS / 'firmware/uefi'
    out.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(DEVICE / 'shared/source/scripts'))
    from unixnu.profiles import merge
    board = tomllib.loads((DEVICE / 'board.toml').read_text())
    profile = deepcopy(KERNEL)
    prelink = json.loads((kernel.parent / 'kernel.fileset.json').read_text())
    if (not prelink.get('mapping_complete') or not prelink.get('candidate_written')
            or prelink.get('missing') or prelink.get('stubbed') or prelink.get('allow_missing')):
        raise ValueError('Candidate requires the complete kernel SDK prelink closure')
    if prelink.get('inputs', {}).get('kernelcache_sha256') != profile['kernel']['prelink']['kernelcache_sha256']:
        raise ValueError('Candidate original kernel collection differs from the kernel SDK')
    native = kernel.parent / 'kernel.native.macho'
    if prelink.get('inputs', {}).get('native_sha256') != digest(native):
        raise ValueError('Candidate native kernel differs from this board build')
    source_kernel = kernel.parent / 'kernel.fileset.macho'
    if prelink.get('candidate_sha256') != digest(source_kernel):
        raise ValueError('Fileset kernel differs from its prelink report')
    if kernel != source_kernel.resolve():
        debug = json.loads(kernel.with_suffix('.debug.json').read_text())
        if debug['source_sha256'] != digest(source_kernel) or debug['debug_sha256'] != digest(kernel):
            raise ValueError('Debug image provenance differs from this fileset kernel')
    runtime = json.loads((runtime_dir / 'report.json').read_text())
    if runtime['build'] != SYSTEM['build'] or runtime['abi'] != 'submit-manifest':
        raise ValueError('The runtime must match the system and NativeMetal submission ABI')
    addon = runtime_dir / 'runtime.gpuaddon'
    owner = runtime_dir / 'owner.trustcache'
    if runtime.get('addon_sha256') != digest(addon) or runtime.get('trust_cache_sha256') != digest(owner):
        raise ValueError('Runtime addon or owner trust module differs from its build report')
    if not 24 <= addon.stat().st_size <= 128 << 20:
        raise ValueError('Runtime addon exceeds the selected loader capacity')
    data_profile = storage()
    metadata = dict(logical_bytes=data_profile['data_logical_bytes'], volume_uuid=data_profile['data_volume_uuid'])
    sys.path.insert(0, str(DEVICE / 'shared/sources/XnuPrelink'))
    from kc_image import Image
    collection = Image(kernel.read_bytes())
    member = Image(collection.data, collection.entries['com.apple.kernel'][1])
    symbols = {name: address for address, names in member.symbols().items() for name in names}
    manifest = any(name.startswith('__ZN22NativeAdrenoUserClient18submitManifestFlexE') for name in symbols)
    if not manifest or '_native_legacy_scaled_latches' not in symbols:
        raise ValueError('The kernel requires NativeMetal and board display support')
    from cellular import require_cellular
    require_cellular(runtime, native)
    arguments = ' '.join(board['payload']['kernel_args'])
    window = kernel_window(kernel, dsp, metadata, arguments, out / 'KernelSeed.bin', slpi)
    source_images = SYSTEM
    target = SYSTEM['version']
    profile['ipsw'].update(build=SYSTEM['build'], version=target, sha256=SYSTEM['sha256'])
    for name, component in [('os', 'OS'), ('systemos', 'Cryptex1,SystemOS')]:
        image = source_images['images'][component]
        profile['root'][name + '_volume_uuid'] = image['volume_uuid']
        profile['root'][name + '_image_sha256'] = image['sha256']
    board['payload']['adt']['root_match_volume_uuid'] = profile['root']['os_volume_uuid']
    images = []
    for name, component in [('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS')]:
        item = source_images['images'][component]
        path = root / item['path']
        if digest(path) != item['sha256']:
            raise ValueError('System disk differs from its source record: ' + name)
        images.append(dict(name=name, source=str(path), format='raw', raw_bytes=path.stat().st_size,
                           sha256=item['sha256']))
    images.append(dict(name='KernelSeed', source=str(window), format='raw', raw_bytes=window.stat().st_size,
                       sha256=digest(window)))
    total = storage_manifest(images, out)
    platform = DEVICE / 'firmware'
    stage = out / 'stage/EFI/UniXNU'
    payloads = stage / 'Payloads'
    payloads.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binaries / 'UniXNU.efi', stage / 'UniXNU.efi')
    shutil.copyfile(binaries / 'DarwinBoot.efi', payloads / 'DarwinBoot.efi')
    (payloads / 'kernel.macho').unlink(missing_ok=True)
    shutil.copyfile(addon, payloads / 'kernel.macho.gpuaddon')
    caches = [root / 'ipsw' / name for name in profile['ipsw']['sha256'] if name.endswith('.trustcache')]
    for cache in caches:
        if digest(cache) != profile['ipsw']['sha256'][cache.name]:
            raise ValueError('Original target trust cache differs: ' + cache.name)
    subprocess.run([sys.executable, str(DEVICE / 'shared/source/scripts/bundle-ipsw-trust.py'),
                    str(payloads / 'kernel.macho.trustcache'), *map(str, caches), str(owner)], check=True)
    tree, _ = read_adt((INPUTS / 'identity.adt').read_bytes())
    chosen = next(node[0] for node in tree[1] if node[0]['name'] == b'chosen\0')
    identity = f'{int.from_bytes(chosen["unique-chip-id"], "little"):x}'
    if not identity:
        raise ValueError('Missing device identity')
    sys.path.insert(0, str(DEVICE / 'shared/source/scripts'))
    from unixnu.devicetree import generate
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
                   data=False, trust=True, addon=True)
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
    identity_profile = profile['ui_identity']
    identity_tree = ui_identity_adt(identity_profile, out)
    identity_product = next(node[0] for node in identity_tree[1] if node[0]['name'] == b'product\0')
    identity_keys = ('product-name', 'product-description', 'artwork-device-idiom',
                     'artwork-device-subtype', 'artwork-scale-factor', 'artwork-display-gamut',
                     'compatible-device-fallback', 'thin-bezel', 'large-format-phone',
                     'island-notch-location', 'chrome-identifier',
                     'oled-display', 'udid-version')
    for key in identity_keys:
        product.pop(key, None)
        if key in identity_product:
            product[key] = identity_product[key]
    product['product-name'] = identity_profile['name'].encode() + b'\0'
    product['product-description'] = identity_profile['name'].encode() + b'\0'
    tree[0]['model'] = identity_profile['product'].encode() + b'\0'
    tree[0]['target-type'] = identity_profile['target_type'].encode() + b'\0'
    tree[0]['ui-hardware-model'] = identity_profile['hardware_model'].encode() + b'\0'
    product['model'] = identity_profile['product'].encode() + b'\0'
    chosen = next(node for node in tree[1] if node[0]['name'] == b'chosen\0')
    from cellular import add_baseband
    compat = tree[0].get('compatible', b'').split(b'\0')
    if compat and compat[0] != identity_profile['hardware_model'].encode():
        compat[0] = identity_profile['hardware_model'].encode()
        tree[0]['compatible'] = b'\0'.join(compat)
    add_baseband(tree, product, chosen[0], (out/'root_manifest.bin').read_bytes())
    affinities = list(range(0, 0x800, 0x100))
    cpus = next(node for node in tree[1] if node[0]['name'] == b'cpus\0')
    cpus[1][:] = [node for node in cpus[1]
                  if int.from_bytes(node[0].get('reg', b''), 'little') != 0x100]
    affinities.remove(0x100)
    apple_chosen = next(node[0] for node in apple[1] if node[0]['name'] == b'chosen\0')
    for key in ('crypto-hash-method', 'amfi-only-platform-code'):
        if key not in apple_chosen:
            raise ValueError('Target Apple device tree requires ' + key)
        chosen[0][key] = apple_chosen[key]
    geometry, layout = display_geometry(), display_layout()
    chosen[0]['display-scale'] = struct.pack('<I', geometry['scale'])
    chosen[0]['dot-pitch'] = struct.pack('<I', layout['reference_pixels_per_inch'])
    chosen[0]['marble-display-size'] = struct.pack('<II', *layout['compositor_size'])
    chosen[0].pop('display-physical-size-mm', None)
    product['artwork-scale-factor'] = struct.pack('<I', geometry['scale'])
    product['display-corner-radius'] = struct.pack('<II', round(layout['corner_radius_points'] * 10000), 10000)
    haptics = ({'name': b'haptics\0', 'supports-3rd-party-haptics': struct.pack('<I', 1),
                'closed-loop': struct.pack('<I', 1)}, [])
    product_node = next(node for node in tree[1] if node[0]['name'] == b'product\0')
    product_node[1].append(haptics)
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
    # Persistent Data is published by MarbleRootDisk using the mailbox UUID
    # and geometry. This candidate uses the existing UFS volume.
    memory.pop('RAMDisk', None)
    memory.pop('PackedRAMDisk', None)
    (payloads / 'kernel.macho.adt').write_bytes(write_adt(tree))
    text = ('version = 1\n[boot]\ntimeout = 0\ndefault = "marble"\n[kits]\nautoload = false\n'
            '[[driver]]\npath = "Payloads/DarwinBoot.efi"\n[[entry]]\nid = "marble"\n'
            f'title = "marble iOS {target}"\ntype = "xnu"\npath = "Payloads/kernel.macho"\n'
            'args = ' + json.dumps(arguments) + '\n')
    (stage / 'unixnu.toml').write_text(text)
    volume = out / 'volume.img'
    volume_bytes = (sum(p.stat().st_size for p in stage.rglob('*') if p.is_file()) + (4 << 20) + (1 << 20) - 1) & -(1 << 20)
    with volume.open('wb') as stream:
        stream.truncate(volume_bytes)
    subprocess.run(['mformat', '-i', str(volume), '-v', 'MARBLEESP', '::'], check=True)
    subprocess.run(['mcopy', '-i', str(volume), '-s', '-Q', str(stage.parent), '::/'], check=True)
    trace = symbols.get('_native_marble_boot_events')
    trust_bytes = (payloads / 'kernel.macho.trustcache').stat().st_size
    prefix = (trust_bytes + 0x1fffff) & ~0x1fffff
    trace_offset = ((collection.base & 0x1fffff) + prefix + trace - collection.base) if trace else None
    blobs = [('loader.efi', (binaries / 'MarbleBootstrap.efi').read_bytes()),
             ('kernel.seed', window.read_bytes()),
             ('root.gicawake', b'1'),
             ('root.usb', b'1'),
             ('root.storage', b'1'), ('volume.img', volume.read_bytes())]
    hz = int(next(token.split('=')[1] for token in arguments.split() if token.startswith('sheng-vsync=')))
    if hz not in (60, 90, 120):
        raise ValueError('Unsupported marble panel rate')
    blobs.insert(1, ('root.panelhz', struct.pack('<I', hz)))
    if trace_offset is not None:
        blobs.insert(1, ('root.trace', struct.pack('<Q', trace_offset)))
    body = b''.join(struct.pack('<16sII', name.encode(), len(data), 0) + data + bytes(-len(data) % 16)
                    for name, data in blobs) + bytes(24)
    boot = pack_boot_image(out, platform, struct.pack('<II', 0x50554e58, len(body)) + body, IMAGE)
    capacity = board['package']['boot_partition_bytes']
    if not 0 < capacity <= 0xffffffff:
        raise ValueError('Boot image capacity requires a positive 32-bit byte count')
    if boot.stat().st_size > capacity:
        raise ValueError('Candidate boot image exceeds the board boot-image capacity')
    destination.mkdir(parents=True, exist_ok=True)
    # Publish a finished boot image only after the firmware packer succeeds.
    for src, name in ((kernel, 'kernel.macho'), (boot, IMAGE)):
        tmp = destination / ('.' + name)
        shutil.copyfile(src, tmp)
        tmp.replace(destination / name)
    boot, kernel = destination / IMAGE, destination / 'kernel.macho'
    report = {'target': target, 'kernel_base': KERNEL['ipsw']['build'], 'image': str(boot), 'image_sha256': digest(boot),
              'delivery': 'boot-partition',
              'image_capacity_bytes': capacity,
              'kernel': str(kernel), 'kernel_sha256': digest(kernel), 'boot_args': arguments,
              'usb_owner': 'firmware-resident',
              'enabled_cpu_affinities': affinities,
              'resident_usb_affinity': 0x100,
              'panel_hz': hz, 'gpu_abi': runtime.get('abi'),
              'system_source': 'ufs', 'kernel_source': 'boot-image', 'storage_bytes': total,
              'kernel_seed_source': 'boot-image',
              'boot_log_offset': trace_offset,
              'ram_seed_sha256': digest(window),
              'data_logical_bytes': metadata['logical_bytes'], 'data_uuid': metadata['volume_uuid'],
              'storage_profile_sha256': digest(STORAGE), 'addon_sha256': digest(addon),
              'data_source': 'existing-ufs', 'data_reference_build': data_profile['build'],
              'data_reference_purpose': 'preserved installation UUID and geometry; target OS performs on-device migration',
              'owner_trust_cache_sha256': digest(owner), 'dsp_sha256': digest(dsp),
              'adt_sha256': digest(payloads / 'kernel.macho.adt'),
              'hardware_dtb': str(hardware), 'hardware_dtb_sha256': digest(hardware),
              'hardware_sources': {str(path): digest(path) for path in
                                   [hardware_source(spec['source']), DEVICE/'dts/marble.dts', roots['soc'] / 'dts/sm7475.dtsi']}, 'runtime_report': str(runtime_dir / 'report.json'),
              'system_product': profile['ipsw']['product'], 'ui_identity': identity_profile,
              'system_build': SYSTEM['build'], 'slpi_bytes': slpi.stat().st_size}
    save(destination / 'image.json', report)
    print(boot)
