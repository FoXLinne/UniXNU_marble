"""Apple USB and Wi-Fi diagnostics for the local marble identity."""
from contextlib import contextmanager
import json
import os
import plistlib
import select
import subprocess
import sys
import tarfile
import tempfile
import time
from uuid import UUID
from xml.parsers.expat import ExpatError

from build_ios18_arm64e import read_adt

ROUTES = {'usb': 'USB', 'wifi': 'Network'}
ARCHIVE_REQUEST = 32 * 1024 * 1024
ARCHIVE_LIMIT = 64 * 1024 * 1024
PROPERTIES = ('NativeKernelUUID', 'NativeBootSessionUUID', 'NativeCPUCount', 'NativeUSBStage',
              'NativeUSBInterrupts', 'NativeUSBPowerOn', 'NativeUSBPowerOff',
              'NativeUSBCableCalls', 'NativeUSBCableResult')


def board_udid(inputs):
    tree, _ = read_adt((inputs / 'stage/EFI/UniXNU/Payloads/kernel.macho.adt').read_bytes())
    chosen = next((n[0] for n in tree[1] if n[0].get('name') == b'chosen\0'), {})
    chip, unique = (chosen.get(key, b'') for key in ('chip-id', 'unique-chip-id'))
    if len(chip) != 4 or len(unique) != 8 or not any(chip) or not any(unique):
        raise ValueError('请检查启动模板中的芯片标识')
    return f'{int.from_bytes(chip, "little"):08X}-{int.from_bytes(unique, "little"):016X}'


def routes(udid, transport='auto', timeout=3):
    # Match the complete address on each transport. A Mac can see unrelated
    # paired devices over Wi-Fi even when marble is in the bootloader.
    listing = subprocess.check_output(['idevice_id', '-l', '-n'], text=True, timeout=timeout)
    found = set(listing.splitlines())
    return [route for route, label in ROUTES.items()
            if transport in ('auto', route) and f'{udid} ({label})' in found]


def target(tool, udid, route):
    return [tool, '-u', udid] + (['-n'] if route == 'wifi' else [])


def query(tool, udid, route, *args):
    try:
        return subprocess.check_output([*target(tool, udid, route), *args],
                                       stderr=subprocess.PIPE, timeout=5)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        raise RuntimeError(f'{route} {tool} 请求失败，请检查配对和解锁状态') from error


def usb_properties(udid, route):
    data = query('idevicediagnostics', udid, route, 'ioregentry', 'usb-drd0')
    try:
        pending = [plistlib.loads(data)]
    except (ValueError, plistlib.InvalidFileException, ExpatError) as error:
        raise RuntimeError('Apple 诊断服务返回的属性格式有误') from error
    while pending:
        item = pending.pop()
        if isinstance(item, dict):
            if 'NativeUSBStage' in item:
                return {k: item[k] for k in PROPERTIES if k in item}
            pending.extend(item.values())
        elif isinstance(item, list):
            pending.extend(item)
    raise RuntimeError('等待 usb-drd0 发布 Apple USB 属性')


def display_properties(udid, route):
    data = query('idevicediagnostics', udid, route, 'ioregentry', 'NativeLegacyDisplay')
    try:
        item = plistlib.loads(data)['IORegistry']
    except (ValueError, KeyError, TypeError, plistlib.InvalidFileException, ExpatError) as error:
        raise RuntimeError('显示服务属性读取失败') from error
    return {key: value for key, value in item.items()
            if key.startswith('Native') and type(value) is int} if isinstance(item, dict) else {}


def process_names(udid, route):
    rows = query('idevicesyslog', udid, route, 'pidlist').decode(errors='replace').splitlines()
    names = set()
    for row in rows:
        fields = row.split(maxsplit=1)
        if len(fields) == 2 and fields[0].isdigit():
            names.add(fields[1])
    if not names:
        raise RuntimeError(f'{route} 等待 os_trace_relay 进程列表')
    return names


def check_native(udid, expected_uuid, cores, transport='auto'):
    """Gate promotion on live kernel identity, boot continuity and UI processes."""
    message = '等待本机的 Apple USB 或 Wi-Fi 配对连接'
    for route in routes(udid, transport):
        try:
            before = usb_properties(udid, route)
            if not before.get('NativeKernelUUID') or not before.get('NativeBootSessionUUID'):
                return '等待系统报告内核和启动会话 UUID'
            try:
                identity = UUID(str(before['NativeKernelUUID']))
                session = UUID(str(before['NativeBootSessionUUID']))
            except ValueError as error:
                raise RuntimeError('诊断服务返回的 UUID 格式有误') from error
            if not session.int:
                return '等待启动会话 UUID'
            if identity != expected_uuid:
                raise SystemExit('运行中的内核与所选候选不匹配，请核对启动版本')
            if before.get('NativeCPUCount') != cores:
                return f'等待 XNU 启用 {cores} 个核心'
            if not {'SpringBoard', 'backboardd'} <= process_names(udid, route):
                return '等待 SpringBoard 和 backboardd'
            after = usb_properties(udid, route)
            if any(before.get(k) != after.get(k) for k in
                   ('NativeKernelUUID', 'NativeBootSessionUUID', 'NativeCPUCount')):
                return '启动会话发生变化，等待重新检查'
            return None
        except RuntimeError as error:
            message = str(error)
    return message


def request_sleep(udid, expected_uuid, cores, transport):
    # An affirmative response and a lost response can both precede a drop.
    # Never replay a power operation over the other transport.
    active = routes(udid, transport)
    if not active:
        raise SystemExit('请连接已配对的 marble')
    route = active[0]
    message = check_native(udid, expected_uuid, cores, route)
    if message:
        raise SystemExit(message)
    try:
        response = query('idevicediagnostics', udid, route, 'sleep')
    except RuntimeError as error:
        raise SystemExit('休眠请求缺少应答，请查看手机状态') from error
    if b'Putting device into deep sleep mode.' not in response:
        raise SystemExit('休眠请求缺少成功应答，请查看手机状态')
    print(f'{route} 诊断服务已接受休眠请求')


def note(message):
    print(time.strftime('%Y-%m-%d %H:%M:%S'), message, file=sys.stderr, flush=True)


@contextmanager
def capture(command):
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    child.kill()


def validate_archive(file):
    # idevicesyslog 1.4.0 ignores the return value from ostrace_create_archive.
    # Read headers without unpacking device-provided files or following links.
    size = file.tell()
    if size < 1536 or size % 512:
        raise ValueError('日志归档为空或长度异常')
    file.seek(0)
    found = False
    try:
        with tarfile.open(fileobj=file, mode='r:') as archive:
            for entry in archive:
                if entry.isfile() and entry.size:
                    found = True
            end = archive.offset
    except tarfile.TarError as error:
        raise ValueError('日志归档格式异常') from error
    # A short transfer may end on a block boundary or inside the final member.
    file.seek(end)
    if not found or file.read(1024) != bytes(1024):
        raise ValueError('日志归档缺少数据或结束标记')


def archive_logs(udid, transport, seconds, destination):
    if destination.exists() or destination.is_symlink():
        raise SystemExit('日志文件已存在，请指定新路径')
    message = '请连接已配对的 marble'
    for route in routes(udid, transport):
        command = [*target('idevicesyslog', udid, route), '--age-limit', str(seconds),
                   '--size-limit', str(ARCHIVE_REQUEST), 'archive', '-']
        with tempfile.NamedTemporaryFile(dir=destination.parent) as file:
            try:
                deadline = time.monotonic() + 60
                with capture(command) as child:
                    while True:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0 or not select.select([child.stdout], [], [], remaining)[0]:
                            raise ValueError('日志归档接收超时')
                        block = os.read(child.stdout.fileno(), 65536)
                        if not block:
                            break
                        if file.tell() + len(block) > ARCHIVE_LIMIT:
                            raise ValueError('日志归档超过本机接收上限')
                        file.write(block)
                    if child.wait(timeout=max(0, deadline - time.monotonic())):
                        raise ValueError('日志归档请求失败，请检查配对和解锁状态')
                validate_archive(file)
            except (ValueError, subprocess.TimeoutExpired) as error:
                message = f'{route} {error}' if isinstance(error, ValueError) else f'{route} 日志归档接收超时'
                note(message)
                continue
            os.link(file.name, destination)
            print(destination)
            return
    raise SystemExit(message)


def stream(udid, route, kernel, deadline, output):
    """One subscription. Bound startup even when syslog waits after a failed handshake."""
    command = [*target('idevicesyslog', udid, route), '-x', '--no-colors']
    if kernel:
        command.append('-k')
    connected = False
    marker = f'[connected:{udid}]\n'.encode()
    removed = f'[disconnected:{udid}]\n'.encode()
    expires = time.monotonic() + 7
    pending = b''
    with capture(command) as child:
        while True:
            now = time.monotonic()
            if now >= deadline:
                break
            if now >= expires:
                if not connected or route not in routes(udid, route, min(3, deadline - now)):
                    break
                expires = time.monotonic() + 15
                continue
            if not select.select([child.stdout], [], [], min(expires, deadline) - now)[0]:
                continue
            data = os.read(child.stdout.fileno(), 65536)
            if not data:
                break
            data = pending + data
            if not connected:
                if marker not in data:
                    if len(data) > 262144:
                        break
                    pending = data
                    continue
                connected = True
                note(f'{route} 日志已连接')
                data = data.replace(marker, b'', 1)
            expires = time.monotonic() + 15
            # Control messages can straddle pipe reads. Keep the UDID out
            # of saved application logs and switch promptly on removal.
            pending = b''
            data, detached, _ = data.partition(removed)
            start = data.rfind(b'[')
            if not detached and start >= 0 and removed.startswith(data[start:]):
                data, pending = data[:start], data[start:]
            output.write(data)
            output.flush()
            if detached:
                break
    return connected


def follow(udid, transport, kernel, seconds):
    deadline = time.monotonic() + seconds if seconds else float('inf')
    sessions = 0
    delay = 0.5
    while time.monotonic() < deadline:
        try:
            for route in routes(udid, transport, min(3, max(0.01, deadline - time.monotonic()))):
                if time.monotonic() >= deadline:
                    break
                if stream(udid, route, kernel, deadline, sys.stdout.buffer):
                    sessions += 1
                    if time.monotonic() >= deadline:
                        return
                    note(f'{route} 日志中断，等待重连，间隔内的消息可能缺失')
                    delay = 0.5
                else:
                    note(f'{route} 日志订阅失败，请检查配对和解锁状态')
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            note('设备列表查询失败，等待重试')
        time.sleep(max(0, min(delay, deadline - time.monotonic())))
        delay = min(5, delay * 2)
    if not sessions:
        raise SystemExit('等待 marble 日志连接超时')


def debug(args, inputs, fastboot_devices, fastboot_var):
    udid = board_udid(inputs)
    if args.seconds < 0:
        raise SystemExit('--seconds 请使用非负整数')
    if args.task == 'archive':
        if args.output is None or args.kernel:
            raise SystemExit('debug archive 请用 --output 指定完整日志归档路径，并省略 --kernel')
        return archive_logs(udid, args.via, args.seconds or 120, args.output)
    if args.output is not None:
        raise SystemExit('--output 适用于 debug archive')
    if args.task == 'follow':
        note('等待 marble 日志连接')
        return follow(udid, args.via, args.kernel, args.seconds)
    if args.seconds or args.kernel:
        raise SystemExit('debug follow 支持 --seconds 与 --kernel，debug archive 支持 --seconds')
    active = routes(udid, args.via)
    if args.task == 'probe':
        failure = '请连接已配对的 marble'
        for route in active:
            try:
                names = process_names(udid, route)
            except RuntimeError as error:
                failure = str(error)
                continue
            info = dict(transport=route, SpringBoard='SpringBoard' in names, backboardd='backboardd' in names)
            try:
                info.update(usb_properties(udid, route))
                info.update(display_properties(udid, route))
            except RuntimeError as error:
                info['diagnostics'] = str(error)
            print(json.dumps(info, ensure_ascii=False, indent=2))
            return
        raise SystemExit(failure)
    print('目标设备的 Apple 连接', ', '.join(active) or '离线')
    devices = fastboot_devices()
    if devices == ['marble']:
        print('USB 枚举为 RootStage')
    elif len(devices) == 1:
        def getvar(key):
            try:
                return fastboot_var(devices[0], key)
            except (RuntimeError, subprocess.CalledProcessError, subprocess.TimeoutExpired):
                return '未知'
        if getvar('product') == 'marble':
            label = {'no': '引导加载器 Fastboot', 'yes': '用户空间 fastbootd'}
            print(label.get(getvar('is-userspace'), 'Fastboot 类型未知'), 'marble 槽位', getvar('current-slot'))
        else:
            print('Fastboot 型号与 marble 不符或查询失败')
    elif devices:
        print('存在多台 Fastboot 设备，跳过查询')
    else:
        print('Fastboot 离线')
