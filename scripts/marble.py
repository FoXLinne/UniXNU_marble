#!/usr/bin/env python3
"""Build, boot and inspect a temporary marble package in the local workspace."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from uuid import UUID

SCRIPTS = Path(__file__).resolve().parent
DEVICE = SCRIPTS.parent
WORKSPACE = DEVICE.parents[1]
PYTHON = WORKSPACE / 'tools/marble-build/venv/bin/python'
CONFIG = json.loads((DEVICE / 'CURRENT.json').read_text())
ROOT = (WORKSPACE / CONFIG['current']).parent
FINAL = ROOT / 'final'
KERNEL = ROOT / 'kernel'
GPU = ROOT / 'userspace'
INPUTS = ROOT / 'inputs'
METAL = DEVICE.parent / 'upstream/NativeMetal'
OS_ROOT = Path(os.environ.get('MARBLE_OS', '/Volumes/CrystalUpdate22H384.N841OS'))
IMAGE = CONFIG['image']
REPORT = 'temporary-boot.json'
LINKS = ('current', 'latest', 'last-boot')


def select(name):
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]*', name):
        raise SystemExit('候选名请用字母、数字、点、下划线或连字符')
    path = (ROOT if name in LINKS else FINAL) / name
    target = path.resolve()
    if target.parent != FINAL or not all((target / f).is_file() for f in (IMAGE, REPORT, CONFIG['kernel'], 'kernel.layout.json')):
        raise SystemExit(f'请检查候选目录 {path}')
    return target


def point(key, target):
    tmp = ROOT / ('.' + key)
    tmp.unlink(missing_ok=True)
    tmp.symlink_to(target.relative_to(ROOT))
    tmp.replace(ROOT / key)


def status():
    print(CONFIG['device'], CONFIG['system'])
    slots = {}
    for key in LINKS:
        if key == 'current' or (ROOT / key).is_symlink():
            slots.setdefault(select(key), []).append(key)
    for slot, keys in slots.items():
        report = json.loads((slot / REPORT).read_text())
        print('/'.join(keys), slot.name, report.get('build', ''), report.get('result', '待验证'))
        if 'data_logical_bytes' in report:
            print('Data', report['data_logical_bytes'] // (1 << 30), 'GiB')
    others = sorted(p.name for p in FINAL.iterdir() if p not in slots and (p / IMAGE).is_file())
    if others:
        print('其他候选', *others)
    print('镜像', (ROOT / 'current' / IMAGE).relative_to(WORKSPACE))
    print('内核', (ROOT / 'current' / CONFIG['kernel']).relative_to(WORKSPACE))
    print('进度', (DEVICE / CONFIG['notes']).relative_to(WORKSPACE))


def run(script, *args):
    log = ROOT / (script + '.log')
    print(script, flush=True)
    with log.open('w') as stream:
        rc = subprocess.call([PYTHON, SCRIPTS / (script + '.py'), *args],
                             stdout=stream, stderr=subprocess.STDOUT)
    if rc:
        print(*log.read_text(errors='replace').splitlines()[-12:], sep='\n')
        raise SystemExit(str(log))


def revision(repo):
    return subprocess.check_output(['git', '-C', repo, 'describe', '--always', '--dirty',
                                    '--exclude=*'], text=True).strip()


def compile_part(part, path, script, version, only):
    stamp = path / 'revision'
    newer_inputs = (INPUTS / 'resources.gpuaddon', ROOT / 'air-cache.nmpack') if path == GPU else ()
    if (only not in ('all', part) and stamp.exists() and 'dirty' not in version
            and stamp.read_text().strip() == version
            and all(p.is_file() and p.stat().st_mtime_ns <= stamp.stat().st_mtime_ns for p in newer_inputs)):
        print('复用', part, version, flush=True)
        return
    stamp.unlink(missing_ok=True)
    run(script)
    stamp.write_text(version + '\n')


def storage_profile(board):
    from marble_package import file_digest
    for path in (DEVICE / 'profiles').glob('marble-storage-22H384*.json'):
        if file_digest(path) != board.get('storage_profile_sha256'):
            continue
        profile = json.loads(path.read_text())
        if (profile['data_logical_bytes'] == board.get('data_logical_bytes')
                and profile['data_volume_uuid'].upper() == board.get('data_uuid', '').upper()):
            return path
    raise SystemExit('请核对 inputs/board.json 中的 Data 容量、卷 UUID 和存储配置摘要')


def build(name, only, usb_owner='kernel'):
    from clean_workspace import reserve_slot
    from marble_package import file_digest
    if name in LINKS or not re.fullmatch(r'[a-zA-Z0-9][a-zA-Z0-9._-]*', name):
        raise SystemExit('请使用独立的候选名')
    slot = FINAL / name
    if slot.exists() or slot.is_symlink():
        raise SystemExit(f'候选已存在 {slot}')
    profile = storage_profile(json.loads((INPUTS / 'board.json').read_text()))
    if not (OS_ROOT / 'usr/sbin/BlueTool').is_file():
        raise SystemExit(f'请挂载 22H384 N841OS 至 {OS_ROOT} 或设置 MARBLE_OS')
    os.environ['PATH'] = os.pathsep.join([str(PYTHON.parent), str(PYTHON.parents[2] / 'bin'),
                                         '/opt/homebrew/opt/llvm/bin', '/opt/homebrew/opt/lld/bin',
                                         os.environ['PATH']])
    device, metal = revision(DEVICE), revision(METAL)
    compile_part('kernel', KERNEL, 'build_ios18_native_metal_kernel', device, only)
    compile_part('metal', GPU, 'build_ios18_native_metal', f'{device} {metal}', only)
    run('build_marble_haptics', '--os-root', OS_ROOT, '--output', ROOT / 'hal',
        '--virtual-actuator', '--route-snapshots', '--speaker-transport', 'builtin')
    run('build_marble_bluetooth_userspace', '--os-root', OS_ROOT, '--output', ROOT / 'bluetooth',
        '--baseline-addon', GPU / 'metal.gpuaddon', '--coherent-advertising', '--advertising-instances', '5')
    if not (KERNEL / 'gpu').is_symlink():
        (KERNEL / 'gpu').symlink_to('../userspace')
    if (KERNEL / 'gpu').resolve() != GPU:
        raise SystemExit('请检查 kernel/gpu 的目标')
    reserve_slot(ROOT)
    with tempfile.TemporaryDirectory(dir=ROOT, prefix='.pack-') as tmp:
        out = Path(tmp)
        run('pack_ios18_ufs', '--temporary', '--root', KERNEL, '--assets', out,
            '--images', INPUTS / 'storage_images.json', '--baseline', INPUTS,
            '--storage-profile', profile,
            '--build-firmware', ROOT / 'uefi', '--kernel', KERNEL / 'kernel.fileset.macho',
            '--gpu-addon', GPU / 'metal.gpuaddon', '--haptics-runtime', ROOT / 'hal',
            '--bluetooth-runtime', ROOT / 'bluetooth',
            '--video-firmware', ROOT / 'video-firmware', '--usb-owner', usb_owner, '--skip-setup')
        report = json.loads((out / REPORT).read_text())
        if (device, metal) != (revision(DEVICE), revision(METAL)):
            raise SystemExit('构建期间源码版本变化，请重新构建')
        report.update(image=str(slot / IMAGE), boot_sha256=file_digest(out / IMAGE),
                      build=f'marble {device}  NativeMetal {metal}')
        ready = out / 'ready'
        ready.mkdir()
        for file in (IMAGE, 'kernel.macho'):
            (out / file).rename(ready / file)
        (out / 'stage/EFI/UniXNU/Payloads/kernel.macho.gpuaddon').rename(ready / 'runtime.gpuaddon')
        for file in ('kernel.layout.json', 'xnu-patches.list'):
            shutil.copyfile(KERNEL / file, ready / file)
        (ready / REPORT).write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
        ready.rename(slot)
    point('latest', slot)
    print(slot / IMAGE)


def fastboot_devices(timeout=8):
    lines = subprocess.check_output(['fastboot', 'devices'], text=True, timeout=timeout).splitlines()
    return [line.split()[0] for line in lines if line.strip()]


def fastboot_var(serial, key, timeout=4):
    info = subprocess.check_output(['fastboot', '-s', serial, 'getvar', key], stderr=subprocess.STDOUT,
                                   text=True, timeout=timeout)
    for line in info.splitlines():
        if line.startswith(key + ':'):
            return line.partition(':')[2].strip()
    raise RuntimeError(f'Fastboot 缺少 {key} 响应')


def bootloader(wait_for=None):
    """Wait passively for an exact serial or request the existing RootStage reset once."""
    if wait_for is not None and (wait_for == 'marble' or not re.fullmatch(r'[a-zA-Z0-9._-]+', wait_for)):
        raise SystemExit('请填写引导加载器的硬件序列号')
    deadline = time.monotonic() + 60 if wait_for else None

    def remaining(limit):
        if deadline is None:
            return limit
        left = deadline - time.monotonic()
        if left <= 0:
            raise SystemExit('等待引导加载器 Fastboot 超时')
        return min(limit, left)

    while True:
        try:
            devices = fastboot_devices(remaining(8))
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            if deadline is None:
                raise
            devices = []
        if deadline is None and devices == ['marble']:
            from root_control import RootUsb
            usb = RootUsb(timeout_ms=5000)
            try:
                usb.command('reboot-bootloader')
            finally:
                usb.close()
            deadline = time.monotonic() + 30
        # Never send a reboot while waiting for a specific bootloader. A
        # transient RootStage can be the new image's preboot USB interface.
        if wait_for and devices.count(wait_for) > 1:
            raise SystemExit('检测到重复的 Fastboot 序列号')
        serial = wait_for if wait_for in devices else None
        if not wait_for and len(devices) == 1 and devices[0] != 'marble':
            serial = devices[0]
        if serial:
            try:
                if fastboot_var(serial, 'product', remaining(4)) != 'marble':
                    raise SystemExit('目标设备型号与 marble 不符')
                if fastboot_var(serial, 'is-userspace', remaining(4)) != 'no':
                    raise SystemExit('临时启动需要引导加载器 Fastboot，当前为 fastbootd 或未知状态')
                return serial
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired, RuntimeError):
                if deadline is None:
                    raise
        if deadline is None:
            raise SystemExit('请检查目标手机的引导加载器 Fastboot 连接')
        time.sleep(remaining(0.5))


def apple_bootloader(inputs):
    """Restart a paired marble once, then hand off from RootStage to Fastboot."""
    from marble_debug import board_udid, routes, usb_properties
    udid = board_udid(inputs)
    serial = format(int(udid.split('-')[1], 16), 'x')
    if routes(udid, 'usb') != ['usb'] or fastboot_devices():
        raise SystemExit('请检查目标 marble 的 Apple USB 连接和引导加载器状态')
    state = usb_properties(udid, 'usb')
    if state.get('NativeCPUCount') != 8 or state.get('NativeUSBStage') != 12 or not state.get('NativeBootSessionUUID'):
        raise SystemExit('等待八核 Apple USB 完成初始化')
    print('Apple USB 正常重启', state['NativeBootSessionUUID'], flush=True)
    try:
        subprocess.run(['idevicediagnostics', '-u', udid, 'restart'], timeout=10, check=True)
    except (subprocess.TimeoutExpired, subprocess.CalledProcessError):
        # USB may disconnect before the reply. Do not replay a power request.
        pass
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        devices = fastboot_devices()
        if devices == [serial]:
            return bootloader(serial)
        if devices == ['marble'] and not routes(udid, 'usb'):
            from contextlib import closing
            from root_control import RootUsb
            with closing(RootUsb(timeout_ms=5000)) as usb:
                phase = usb.command('getvar:phase')
                print('RootStage', phase, flush=True)
                if phase not in ('firmware', 'kernel'):
                    raise SystemExit('RootStage 状态异常')
                usb.command('reboot-bootloader')
            return bootloader(serial)
        time.sleep(0.5)
    raise SystemExit('诊断重启后等待 RootStage 或目标 Fastboot 超时')


def boot(slot, wait_for=None):
    report = json.loads((slot / REPORT).read_text())
    if 'boot_sha256' in report:
        from marble_package import file_digest
        if file_digest(slot / IMAGE) != report['boot_sha256']:
            raise SystemExit('镜像摘要与清单冲突，已取消启动')
    settings = INPUTS / 'board.json'
    if settings.is_file():
        board = json.loads(settings.read_text())
        if (report.get('data_logical_bytes') != board['data_logical_bytes']
                or report.get('data_uuid', '').upper() != board['data_uuid'].upper()):
            raise SystemExit('候选与本机 Data 配置冲突，请核对容量和卷 UUID')
    serial = bootloader(wait_for)
    cmd = ['fastboot', '-s', serial]
    subprocess.run([*cmd, 'boot', slot / IMAGE], check=True, timeout=60)
    point('last-boot', slot)


def kernel_identity(kernel):
    if 'kc_image' not in sys.modules:
        sys.path.insert(0, str(DEVICE / 'ios18/sources/XnuPrelink'))
    from kc_image import Image
    collection = Image(kernel.read_bytes())
    native = Image(collection.data, collection.entries['com.apple.kernel'][1])
    offset = native.command(0x1b)[0] + 8  # LC_UUID
    return native.base + offset - native.at, UUID(bytes=bytes(native.data[offset:offset + 16]))


def verify_package(slot, baseline=None):
    from marble_package import verify, inventory, compare
    report = json.loads((slot / REPORT).read_text())
    result = verify(slot, IMAGE, report)
    result['kernel_uuid'] = str(kernel_identity(slot / CONFIG['kernel'])[1])
    if baseline:
        previous = json.loads((baseline / REPORT).read_text())
        verify(baseline, IMAGE, previous)
        result.update(against=baseline.name,
                      kernel_changed=report['kernel_sha256'] != previous['kernel_sha256'],
                      owner_trust_cache_changed=report['owner_trust_cache_sha256'] != previous['owner_trust_cache_sha256'],
                      addon=compare(inventory(baseline / 'runtime.gpuaddon'), inventory(slot / 'runtime.gpuaddon')))
    print(json.dumps(result, ensure_ascii=False, indent=2))


def verify_kernel(kernel, memory):
    address, identity = kernel_identity(kernel)
    if memory.read(address, 16) != identity.bytes:
        raise SystemExit('运行中的内核与所选候选不匹配，请核对启动版本')


def inspect(slot, log=False):
    from capture_ios18_resident import RetainedKernel, capture_log, capture_processes, kernel_symbols
    from root_control import RootUsb
    kernel = slot / CONFIG['kernel']
    usb = RootUsb(timeout_ms=5000)
    try:
        if not log and usb.command('getvar:kernel-ready') == 'pending':
            return '等待内核就绪'
        symbols = kernel_symbols(kernel)
        memory = RetainedKernel(usb, symbols)
        verify_kernel(kernel, memory)
        if log:
            capture_log(usb, kernel, slot, memory=memory, symbols=symbols)
            print(slot / 'kernel.log')
            return
        panic = memory.read(symbols['_native_resident_panic_message'], 512).split(b'\0')[0]
        if panic:
            raise SystemExit(panic.decode(errors='replace'))
        layout = json.loads((slot / 'kernel.layout.json').read_text())
        procs = capture_processes(memory, symbols, layout['proc'])
        names = {p['name'] for p in procs if p['state'] != 5}
        if not {'SpringBoard', 'backboardd'} <= names:
            return '等待 SpringBoard 和 backboardd'
    finally:
        usb.close()


def check_boot(slot):
    report = json.loads((slot / REPORT).read_text())
    native = report.get('usb_owner') == 'kernel'
    if native:
        from marble_debug import board_udid, check_native
        udid = board_udid(INPUTS)
        _, identity = kernel_identity(slot / CONFIG['kernel'])
    link = ROOT / 'last-boot'
    age = time.time() - link.lstat().st_mtime if link.is_symlink() else 75
    deadline = time.monotonic() + max(0, 75 - max(0, age))
    previous = None
    while True:
        message = '等待 RootStage 连接'
        if native:
            try:
                message = check_native(udid, identity, len(report['enabled_cpu_affinities']))
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
                message = '等待 Apple 设备列表'
        elif fastboot_devices() == ['marble']:
            message = inspect(slot)
        if message is None:
            report['result'] = 'SpringBoard 和 backboardd 已运行'
            tmp = slot / '.result'
            tmp.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
            tmp.replace(slot / REPORT)
            point('current', slot)
            print(slot.name, report['result'])
            return
        if time.monotonic() >= deadline:
            if native:
                raise SystemExit(message + '，可用 ./marble debug probe 排查连接和启动状态')
            raise SystemExit(message + '，可用 ./marble log 排查启动情况')
        if message != previous:
            print(message, flush=True)
            previous = message
        time.sleep(2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action')
    sub.add_parser('status')
    os27 = sub.add_parser('os27', help='iOS 27 构建、临时启动及真机验收')
    from marble_ios27 import APPLE_SLOTS
    os27.add_argument('--slot', choices=('resident', 'native-metal', 'daily-metal', 'aligned-metal', 'board-metal', 'board-metal-v128', 'board-metal-24C101', *APPLE_SLOTS))
    os27.add_argument('task', nargs='?', default='status',
                       choices=('status', 'build', 'verify', 'boot', 'reboot', 'check'))
    b = sub.add_parser('build')
    b.add_argument('name', nargs='?', default=time.strftime('%Y%m%d-%H%M%S'))
    b.add_argument('--only', choices=('kernel', 'metal', 'pack'), default='all')
    b.add_argument('--usb-owner', choices=('firmware', 'kernel'), default='kernel',
                   help='firmware 运行七核 RootStage，kernel 运行八核 Apple USB')
    verify = sub.add_parser('verify', help='离线核对临时镜像、启动参数、内核和运行插件')
    verify.add_argument('name', nargs='?', default='latest')
    verify.add_argument('--against', metavar='NAME', help='与另一份候选比较可复用文件')
    boot_parser = sub.add_parser('boot')
    boot_parser.add_argument('name', nargs='?', default='current')
    boot_parser.add_argument('--wait-for', metavar='SERIAL', help='等待指定序列号进入引导加载器，最长 60 秒')
    sub.add_parser('fastboot', help='从 RootStage 返回引导加载器并检查 Fastboot')
    suspend = sub.add_parser('sleep', help='核对八核启动会话并请求手机休眠，连接可能中断')
    suspend.add_argument('--via', choices=('auto', 'usb', 'wifi'), default='auto')
    sub.add_parser('check')
    sub.add_parser('log')
    d = sub.add_parser('debug', help='查看连接、检查进程、接收和归档 Apple 系统日志')
    d.add_argument('task', nargs='?', choices=('status', 'probe', 'follow', 'archive'), default='status')
    d.add_argument('--via', choices=('auto', 'usb', 'wifi'), default='auto')
    d.add_argument('--kernel', action='store_true', help='筛选内核消息')
    d.add_argument('--seconds', type=int, default=0, help='跟踪时长或归档回溯秒数，默认持续跟踪或回溯 120 秒')
    d.add_argument('--output', type=Path, help='接收日志归档的新文件路径')
    args = parser.parse_args()
    installed = WORKSPACE / 'outputs/UniXNU_marble/ios27_24B119/os27/boot/installation.json'
    if installed.is_file() and args.action in (None, 'status', 'boot', 'check'):
        if args.action == 'boot' and (args.name != 'current' or args.wait_for):
            raise SystemExit('本机系统卷为 iOS 27，请使用 ./marble os27 boot')
        args.task = args.action or 'status'
        args.action = 'os27'
    if args.action in (None, 'status'):
        return status()
    if args.action == 'debug':
        from marble_debug import debug
        if args.task in ('follow', 'archive'):
            import signal

            # Unwind the capture context even when the terminal closes or
            # a supervisor stops just the parent of idevicesyslog.
            def stop_capture(signum, frame):
                raise SystemExit(128 + signum)

            for signum in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
                signal.signal(signum, stop_capture)
        inputs = INPUTS
        if installed.is_file():
            import marble_ios27 as target
            inputs = target.SLOT
        return debug(args, inputs, fastboot_devices, fastboot_var)
    lock = Path(tempfile.gettempdir()) / 'marble-rootstage-observer.lock'
    with lock.open('a') as stream:
        fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if args.action == 'os27':
            import marble_ios27 as target
            if getattr(args, "slot", None):
                target.SLOT = target.OUT / args.slot
            if args.task in ('boot', 'reboot'):
                route = bootloader
                if args.task == 'reboot':
                    route = lambda: apple_bootloader(target.SLOT)
                started = target.boot(route)
                return target.check(kernel_identity, started=started)
            if args.task == 'check':
                return target.check(kernel_identity)
            if args.task == 'verify':
                return target.validate()
            return target.build() if args.task == 'build' else target.status()
        if args.action == 'build':
            return build(args.name, args.only, args.usb_owner)
        if args.action == 'verify':
            import struct
            import zlib
            try:
                return verify_package(select(args.name), select(args.against) if args.against else None)
            except (KeyError, struct.error, zlib.error, IndexError) as error:
                raise SystemExit(f'临时镜像或清单字段异常，{error}') from error
        if args.action == 'boot':
            return boot(select(args.name), args.wait_for)
        if args.action == 'fastboot':
            bootloader()
            print('marble 引导加载器 Fastboot 就绪')
            return
        if args.action == 'sleep' and installed.is_file():
            import marble_ios27 as target
            from marble_debug import board_udid, request_sleep
            report = target.candidate()
            _, identity = kernel_identity(Path(report['kernel']))
            return request_sleep(board_udid(target.SLOT), identity, 8, args.via)
        key = 'last-boot' if (ROOT / 'last-boot').is_symlink() else 'current'
        slot = select(key)
        if args.action == 'sleep':
            from marble_debug import board_udid, request_sleep
            report = json.loads((slot / REPORT).read_text())
            if report.get('usb_owner') != 'kernel':
                raise SystemExit('休眠请求适用于启用 Apple USB 的八核候选')
            _, identity = kernel_identity(slot / CONFIG['kernel'])
            return request_sleep(board_udid(INPUTS), identity, len(report['enabled_cpu_affinities']), args.via)
        if args.action == 'log':
            if (json.loads((slot / REPORT).read_text()).get('usb_owner') == 'kernel'
                    and fastboot_devices() != ['marble']):
                raise SystemExit('Apple 实时内核日志请用 ./marble debug follow --kernel，固件恢复后可用 ./marble log')
            return inspect(slot, log=True)
        check_boot(slot)


if __name__ == '__main__':
    if sys.prefix != str(PYTHON.parents[1]) and PYTHON.is_file():
        os.execv(PYTHON, [str(PYTHON), str(Path(__file__).resolve()), *sys.argv[1:]])
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error))
