"""Offline consistency checks for temporary marble images and their sidecars."""
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile
import tomllib
import zlib

from build_ios18_arm64e import read_adt
from build_ios18_native_metal import unpack_addon
from pack_ios18_ufs import USB_AFFINITY, XNU_AFFINITIES


def require(ok, description):
    if not ok:
        raise ValueError(f'临时镜像检查失败，{description}')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def payload(image):
    require(len(image) >= 4096 and image[:8] == b'ANDROID!' and
            struct.unpack_from('<I', image, 40)[0] == 4, '需要 Android v4 启动头')
    kernel, ramdisk, _, header = struct.unpack_from('<4I', image, 8)
    signature, = struct.unpack_from('<I', image, 1580)
    expected = sum((size + 4095) & ~4095 for size in (header, kernel, ramdisk, signature))
    require(header == 1584 and len(image) == expected, '启动镜像长度异常')
    decoder = zlib.decompressobj(31)
    try:
        raw = decoder.decompress(memoryview(image)[4096:4096+kernel], 256 * 1024 * 1024)
    except zlib.error as error:
        raise ValueError('临时镜像的固件压缩数据损坏') from error
    require(decoder.eof and decoder.unused_data.startswith(b'\xd0\x0d\xfe\xed'), '固件或设备树损坏')
    at = raw.find(b'loader.efi' + bytes(6)) - 8
    require(at >= 0 and raw[at:at+4] == b'XNUP', '缺少 XNUP 头')
    size, = struct.unpack_from('<I', raw, at+4)
    require(at + 8 + size == len(raw) and size + 8 <= 0xb7000000 - 0xa8000000,
            'XNUP 长度异常或覆盖 panic 记录区')
    blobs = {}
    view = memoryview(raw)
    at += 8
    while at + 24 < len(raw):
        name, length, flags = struct.unpack_from('<16sII', raw, at)
        name = name.rstrip(b'\0').decode('ascii')
        at += 24
        require(name and name not in blobs and flags == 0 and 0 < length <= len(raw)-at, 'XNUP 条目异常')
        blobs[name] = view[at:at+length]
        at += (length + 15) & ~15
    require(view[at:] == bytes(24), 'XNUP 结束标记异常')
    return blobs


def check_trust_cache(data, expected):
    require(len(data) >= 4, '信任缓存缺少文件头')
    count, = struct.unpack_from('<I', data)
    require(0 < count <= (len(data)-4)//4, '信任缓存条目数量异常')
    offsets = (*struct.unpack_from(f'<{count}I', data, 4), len(data))
    require(offsets[0] >= 4 + 4*count and all(a < b for a, b in zip(offsets, offsets[1:])),
            '信任缓存条目越界')
    require(any(digest(data[a:b]) == expected for a, b in zip(offsets, offsets[1:])),
            '缺少对应的插件信任缓存')


def check_policy(report, blobs, affinities, args):
    owner = report['usb_owner']
    require(owner in ('kernel', 'firmware'), 'USB 配置未知')
    native = owner == 'kernel'
    require(blobs.get('root.usb') == blobs.get('root.storage') == b'1'
            and 'root.stage' not in blobs and not report['rootstage_hold']
            and (blobs.get('root.nativeusb') == b'1' if native else 'root.nativeusb' not in blobs),
            '固件 USB 标记与清单冲突')
    expected = sorted([*XNU_AFFINITIES, USB_AFFINITY]) if native else XNU_AFFINITIES
    require(affinities == report['enabled_cpu_affinities'] == expected and
            report['firmware_usb_affinity'] == (None if native else USB_AFFINITY) and
            report['resident_usb'] == (not native), 'USB 所有者和 CPU 分配冲突')
    mode = 1 if native else 3
    require(report['runtime_usb_mode'] == mode, 'USB 运行模式与清单冲突')
    for key, value in {'rootstage-runtime-usb': mode, 'marble-native-services': int(native),
                       'cpus': len(expected)}.items():
        require([t for t in args.split() if t.startswith(key + '=')] == [f'{key}={value}'],
                f'启动参数 {key} 冲突或缺失')


def verify(slot, image_name, report, *, policy=check_policy, kernel=None, runtime=None):
    image = (slot / image_name).read_bytes()
    image_hash = digest(image)
    if 'boot_sha256' in report:
        require(image_hash == report['boot_sha256'], '镜像摘要与清单冲突')
    blobs = payload(image)
    seed = blobs.get('kernel.seed')
    kernel = kernel or slot / 'kernel.macho'
    runtime = runtime or slot / 'runtime.gpuaddon'
    size = kernel.stat().st_size
    require(seed and size + 1048576 <= len(seed) and
            digest(seed[:size]) == file_digest(kernel) == report['kernel_sha256'], '内核与符号文件或清单冲突')
    mailbox = seed[-1048576:]
    args = bytes(mailbox[128:1152]).split(b'\0', 1)[0].decode()
    require(mailbox[:8] == b'ROOTLOG1' and mailbox[1151] == 0 and args == report['boot_args'],
            '内核信箱中的启动参数异常')
    # Compare the Data window against the manifest without printing private volume identifiers.
    require(struct.unpack_from('<Q', mailbox, 56)[0] == report['data_logical_bytes'] and
            mailbox[64:101] == report['data_uuid'].upper().encode() + b'\0', 'Data 卷标识或长度冲突')
    require('volume.img' in blobs, '缺少 EFI 文件系统')
    with tempfile.TemporaryDirectory() as directory:
        volume = Path(directory) / 'esp.img'
        volume.write_bytes(blobs['volume.img'])

        def read(path):
            return subprocess.check_output(['mtype', '-i', volume, '::/EFI/UniXNU/' + path], timeout=30)

        config = tomllib.loads(read('unixnu.toml').decode())
        entries = [e for e in config['entry'] if e['id'] == config['boot']['default']]
        require(len(entries) == 1 and entries[0].get('type') == 'xnu' and entries[0].get('args') == args,
                'EFI 默认启动项与内核信箱冲突')
        adt, _ = read_adt(read('Payloads/kernel.macho.adt'))
        cpus = [int.from_bytes(cpu[0]['reg'], 'little')
                for group in adt[1] if group[0]['name'] == b'cpus\0' for cpu in group[1]]
        policy(report, blobs, cpus, args)
        addon = digest(read('Payloads/kernel.macho.gpuaddon'))
        require(addon == file_digest(runtime) == report['gpu_addon_sha256'],
                '运行插件包与清单冲突')
        check_trust_cache(read('Payloads/kernel.macho.trustcache'), report['owner_trust_cache_sha256'])
    return {'name': slot.name, 'usb_owner': report['usb_owner'], 'cpus': len(cpus),
            'data_logical_bytes': report['data_logical_bytes'], 'boot_bytes': len(image), 'boot_sha256': image_hash}


def inventory(path):
    entries = {}
    for name, mode, contents in unpack_addon(path):
        require(name not in entries, '运行插件包路径重复')
        entries[name] = (mode, digest(contents), len(contents))
    return entries


def compare(previous, candidate):
    reuse = {k for k, v in candidate.items() if previous.get(k) == v}
    changed = sorted(candidate.keys() - reuse)
    return {'reusable_files': len(reuse), 'changed_or_new': changed,
            'removed': sorted(previous.keys() - candidate.keys()),
            'changed_uncompressed_bytes': sum(candidate[k][2] for k in changed)}
