"""Read-only Apple USB and Wi-Fi diagnostics for the local marble identity."""
import json
import os
import plistlib
import select
import subprocess
import sys
import time
from uuid import UUID
from xml.parsers.expat import ExpatError

from build_ios18_arm64e import read_adt

ROUTES = {'usb': 'USB', 'wifi': 'Network'}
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


def check_native(udid, expected_uuid, cores):
    """Gate promotion on live kernel identity, boot continuity and UI processes."""
    message = '等待本机的 Apple USB 或 Wi-Fi 配对连接'
    for route in routes(udid):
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


def note(message):
    print(time.strftime('%Y-%m-%d %H:%M:%S'), message, file=sys.stderr, flush=True)


def stream(udid, route, kernel, deadline, output):
    """One subscription. Bound startup even when syslog waits after a failed handshake."""
    command = [*target('idevicesyslog', udid, route), '-x', '--no-colors']
    if kernel:
        command.append('-k')
    connected = False
    marker = f'[connected:{udid}]\n'.encode()
    expires = time.monotonic() + 7
    pending = b''
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as child:
        try:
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
                if not connected:
                    pending += data
                    if marker not in pending:
                        if len(pending) > 262144:
                            break
                        continue
                    connected = True
                    note(f'{route} 日志已连接')
                    data = pending.replace(marker, b'', 1)
                    pending = b''
                expires = time.monotonic() + 15
                output.write(data)
                output.flush()
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    child.kill()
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


def debug(args, inputs, fastboot_devices):
    udid = board_udid(inputs)
    if args.task == 'follow':
        if args.seconds < 0:
            raise SystemExit('--seconds 请使用正整数，持续接收请用 0')
        try:
            note('等待 marble 日志连接')
            return follow(udid, args.via, args.kernel, args.seconds)
        except KeyboardInterrupt:
            return
    if args.seconds or args.kernel:
        raise SystemExit('--seconds 和 --kernel 适用于 debug follow')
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
            command = ['fastboot', '-s', devices[0], 'getvar', key]
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=4)
            if result.returncode == 0:
                for line in result.stdout.splitlines():
                    if line.startswith(key + ':'):
                        return line.partition(':')[2].strip()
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
