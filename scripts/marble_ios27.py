"""Build, verify, boot and inspect marble iOS 27 from the local release artifacts."""
import json
import os
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
from contextlib import closing

from ios27_target import DEFAULT_OUTPUT, DEVICE, INPUTS, digest, save, storage, SYSTEM_TARGETS
from marble_package import require, verify

OUT = DEFAULT_OUTPUT / 'os27'
SLOT = (OUT / 'current').resolve() if (OUT / 'current').is_symlink() else OUT / 'apple-frame'
APPLE_DISPLAY_SLOTS = ('apple-perf', 'apple-queue', 'apple-restart', 'apple-unified', 'apple-cable', 'apple-input', 'apple-rebuild')
APPLE_SLOTS = ('apple-usb', 'apple-console', 'apple-frame', 'apple-native', 'apple-handoff', *APPLE_DISPLAY_SLOTS)
DISPLAY_SIZES = ((1125, 2436), (960, 2079), (1179, 2556))


def source_state(repo):
    def git(*args):
        return subprocess.check_output(['git', '-C', repo, *args])
    return dict(commit=git('rev-parse', 'HEAD').decode().strip(),
                diff_sha256=hashlib.sha256(git('diff', '--binary', 'HEAD')).hexdigest(),
                untracked={name: digest(repo/name) for name in
                           git('ls-files', '--others', '--exclude-standard').decode().splitlines()
                           if (repo/name).is_file()})


def candidate(folder=None):
    folder = folder or SLOT
    return json.loads((folder / 'candidate.json').read_text())


def accept(report):
    save(SLOT/'acceptance.json', report)
    link = OUT/'.current'
    link.unlink(missing_ok=True)
    link.symlink_to(SLOT.relative_to(OUT))
    link.replace(OUT/'current')


def policy(report, blobs, cpus, args):
    spec = storage()
    native = report["usb_owner"] == "kernel"
    expected = list(range(0, 2048, 256)) if native else [0, 512, 768, 1024, 1280, 1536, 1792]
    require(report['target'] in SYSTEM_TARGETS.values() and report['usb_owner'] in ('kernel', 'firmware-resident')
            and report['resident_usb_affinity'] == (None if native else 256) and report['hold_rootstage'] == ('root.stage' in blobs)
            and cpus == report['enabled_cpu_affinities'] == expected, 'iOS 27 CPU 分配冲突')
    require(not report['hold_rootstage'] or blobs.get('root.stage') == b'1', 'RootStage 等待标记冲突')
    require(all(blobs.get(k) == b'1' for k in ('root.gicawake','root.usb','root.storage'))
            and (blobs.get('root.nativeusb') == b'1' if native else 'root.nativeusb' not in blobs)
            and f'rootstage-runtime-usb={1 if native else 3}' in args.split(),
            'RootStage USB 配置冲突')
    if 'panel_hz' in report:
        hz = report['panel_hz']
        prefix = 'sheng-' if report.get('gpu_abi') == 'submit-manifest' else ''
        if prefix:
            preempt = {arg for arg in report['boot_args'].split() if arg.startswith('sheng-gpu-preempt=')}
            actual = {arg for arg in args.split() if arg.startswith('sheng-gpu-preempt=')}
            require({'sheng-dpu-scanout=3', 'sheng-fb-gpu=1', 'sheng-early-retire=0',
                     'gpu-ttbr=2'} <= set(args.split()) and actual == preempt
                    and preempt in ({'sheng-gpu-preempt=1'}, {'sheng-gpu-preempt=2'}),
                    'Adreno 或 DPU 启动配置冲突')
        require(hz in (60, 90, 120) and blobs.get('root.panelhz') == struct.pack('<I', hz)
                and f'{prefix}vsync={hz}' in args.split() and f'{prefix}vsync-fixed=1' in args.split(),
                '面板与显示服务刷新率冲突')
    require(report['data_logical_bytes'] == spec['data_logical_bytes']
            and report['data_uuid'] == spec['data_volume_uuid'], 'Data 配置冲突')


def validate(folder=None):
    folder = folder or SLOT
    report = candidate(folder)
    image = Path(report['image'])
    require(image.parent == folder and digest(image) == report['image_sha256'], '启动包摘要冲突')
    result = verify(folder, image.name, dict(report, boot_sha256=report['image_sha256'],
                    gpu_addon_sha256=report['addon_sha256']), policy=policy,
                    kernel=Path(report['kernel']), runtime=Path(report['runtime_report']).parent/'runtime.gpuaddon')
    print(json.dumps(result, ensure_ascii=False), flush=True)
    return report


def boot(bootloader):
    report = validate()
    installed = json.loads((OUT/'boot/installation.json').read_text())
    images = json.loads((SLOT/'storage_images.json').read_text())
    require(SYSTEM_TARGETS.get(installed['target']) == report['target'] and installed['data_logical_bytes'] == report['data_logical_bytes']
            and installed['system_sha256'][:2] == [x['sha256'] for x in images[:2]], '系统卷与候选冲突')
    serial = bootloader()
    command = ['fastboot', '-s', serial]
    info = subprocess.run([*command, 'getvar', 'max-download-size'], capture_output=True, text=True, check=True)
    limit = re.search(r'max-download-size:\s*(0x[\da-fA-F]+|\d+)', info.stdout+info.stderr)
    require(limit and Path(report['image']).stat().st_size <= int(limit[1], 0), 'Fastboot 容量不足')
    subprocess.run([*command, 'boot', report['image']], check=True, timeout=90)
    started = time.monotonic()
    if not report['hold_rootstage']:
        return started
    from root_control import RootUsb
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        try:
            usb = RootUsb(timeout_ms=4000)
        except (RuntimeError, OSError):
            time.sleep(1)
            continue
        with closing(usb):
            require(usb.command('getvar:phase') == 'firmware', '固件未进入等待状态')
            usb.command('continue')
            print('RootStage 已交给 XNU 启动', flush=True)
            return started
    raise RuntimeError('等待 RootStage 超时')


def display_ready(status, runtime):
    if status['addon_files'] != runtime['files']:
        raise SystemExit('运行组件数与候选冲突')
    if status['gpu_failures'] or status['ui_exits']:
        raise SystemExit('显示或界面进程异常 ' + str(status))
    if runtime.get('abi') == 'submit-manifest':
        if status['manifest_errors']:
            raise SystemExit('GPU 提交清单错误 ' + str(status))
        if not all(status.get(key) for key in ('direct', 'scaled_latches', 'scaler_active',
                                               'manifest_submissions', 'io_coherent', 'owned_coherent')):
            return False
    return (status['presented'] + status.get('direct', 0) > 0
            and status['retirements'] > 0 and status['submissions'] > 0)


def panel_rate(first, last):
    # Both counters wrap at 32 bits. The DPU counts vertical periods even on a static screen.
    ticks = (last[0] - first[0]) & 0xffffffff
    frames = (last[4] - first[4]) & 0xffffffff
    if not ticks or not first[1] or first[1:4] != last[1:4]:
        raise ValueError('面板时钟采样异常')
    return round(frames * first[1] / ticks, 2)


def measure_panel(usb):
    def sample():
        values = [int(word, 16) for word in usb.command('getvar:display-clock').split(':')]
        if len(values) != 8:
            raise ValueError('等待面板时钟')
        return values
    first = sample()
    time.sleep(0.6)
    return panel_rate(first, sample())


def check(kernel_identity, timeout=300, started=None):
    from root_control import RootUsb
    from capture_ios18_resident import RetainedKernel, capture_processes, kernel_symbols, read_message_buffer
    report = candidate()
    kernel = Path(report['kernel'])
    require(digest(kernel) == report['kernel_sha256'], '内核文件与候选冲突')
    runtime = json.loads(Path(report['runtime_report']).read_text())
    require(runtime['addon_sha256'] == report['addon_sha256'], '运行包与候选冲突')
    address, identity = kernel_identity(kernel)
    if report['usb_owner'] == 'kernel':
        from marble_debug import board_udid, check_native, display_properties
        udid = board_udid(SLOT)
        deadline = time.monotonic() + timeout
        previous = None
        while True:
            try:
                message = check_native(udid, identity, 8, transport='usb')
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
                message = '等待 Apple USB'
            display = {}
            if message is None and SLOT.name in (*APPLE_DISPLAY_SLOTS, 'apple-native', 'board-metal-24C101-gpu135'):
                try:
                    display = display_properties(udid, 'usb')
                except RuntimeError as error:
                    message = str(error)
                if message is None:
                    # Transfers include solid black frames sent when the panel sleeps.
                    faults = ('NativeGPUFailures',
                              'NativeManifestErrors', 'NativeMapFailures', 'NativeSwapTimeouts',
                              'NativeSpringBoardExits', 'NativeBackboardExits')
                    progress = ('NativeDirectFlips', 'NativeScaledLatches', 'NativeManifestSubmissions',
                                'NativeRetirements', 'NativeScalerWidth', 'NativeScalerHeight')
                    faults += ('NativeCopyPath', 'NativeGPUCopies')
                    if SLOT.name == 'board-metal-24C101-gpu135':
                        save(SLOT/'display-latest.json', display)
                        faults += ('NativeUbwcDataErr', 'NativeUbwcMetaErr', 'NativeScanoutTimeouts')
                        progress += ('NativeUbwcFlips',)
                        if display.get('NativeUbwcMode') != 2:
                            message = 'DPU UBWC 模式与启动配置有差异 ' + str(display.get('NativeUbwcMode'))
                    if any(display.get(key) for key in faults) or (
                            'NativeBlankFrames' in display and
                            display.get('NativeTransfers') != display['NativeBlankFrames']):
                        raise SystemExit('显示运行异常 ' + str(display))
                    if not all(key in display for key in faults) or not all(display.get(key) for key in progress):
                        message = '等待 DPU 直出、缩放锁存和 GPU 提交'
                    if (display.get('NativeCanvasWidth'), display.get('NativeCanvasHeight')) != (1179, 2556):
                        message = '等待 1179×2556 画布'
            if message is None:
                accept(dict(image_sha256=report['image_sha256'],
                     kernel_uuid=str(identity), cpus=8, usb='Apple', processes=['SpringBoard','backboardd'],
                     display=display))
                print('Apple USB、八核和界面进程在线', display or '')
                return
            if time.monotonic() >= deadline:
                raise SystemExit(message)
            if previous != message:
                print(message, flush=True)
                previous = message
            time.sleep(3)
    symbols = kernel_symbols(kernel)
    proc = json.loads((DEFAULT_OUTPUT/'kernel.layout.json').read_text())['proc']
    deadline = time.monotonic() + timeout
    previous = None
    first_frame = None
    while True:
        try:
            with closing(RootUsb(timeout_ms=5000)) as usb:
                phase = usb.command('getvar:phase')
                usb.command('oem firmware-log')
                log = usb.read_back().decode('utf-16-le', errors='replace').split('\0')[0]
                (SLOT/'firmware.log').write_text(log)
                matches = re.findall(r'args=0x([0-9A-Fa-f]+)', log)
                if not matches:
                    raise RuntimeError('等待固件传递内核参数 ' + phase)
                class LiveMemory(RetainedKernel):
                    def __init__(self):
                        self.channel = usb
                        self.base, self.size = (int(v,16) for v in usb.command('getvar:kernel-memory').split(':'))
                        virtual, physical = struct.unpack('<QQ', self.physical(int(matches[-1],16)+8,16))
                        self.ttbr1 = int.from_bytes(self.physical(symbols['_cpu_ttep']-virtual+physical,8),'little')
                        self.bits, self.tcr, self.tables = 38, (26 << 16) | 17, {}
                memory = LiveMemory()
                if not memory.ttbr1:
                    raise RuntimeError('等待 XNU 页表')
                if memory.read(address,16) != identity.bytes:
                    raise SystemExit('内核 UUID 与候选冲突')
                panic = next((raw for key in ('_native_root_block_panic_text', '_native_resident_panic_message')
                              if (raw := memory.read(symbols[key],512).split(b'\0')[0])), b'')
                if panic:
                    raise SystemExit(panic.decode(errors='replace'))
                if report.get('panel_hz'):
                    if f"Marble panel {report['panel_hz']} Hz applied=1" not in log:
                        raise SystemExit('固件面板切换失败或镜像与当前设备不匹配')
                    # Avoid traversing hundreds of processes while launchd is still populating the list.
                    if not any(int.from_bytes(memory.read(symbols[key],4),'little')
                               for key in ('_native_gop_gpu_completions','_native_legacy_direct')):
                        raise RuntimeError('等待首帧')
                    if started is not None and first_frame is None:
                        first_frame = round(time.monotonic() - started, 2)
                        print(f'Fastboot 启动后 {first_frame} 秒检测到首帧', flush=True)
                procs = capture_processes(memory, symbols, proc)
                names = {p['name']:p['pid'] for p in procs if p['state'] != 5}
                save(SLOT/'processes.json', procs)
                status = {k:names.get(k) for k in ('launchd','backboardd','SpringBoard')}
                status['cpus'] = int.from_bytes(memory.read(symbols['_real_ncpus'],4),'little')
                status['kernel_uuid'] = str(identity)
                status['data_bytes'] = int.from_bytes(memory.read(symbols['_marble_data_bytes'],8),'little')
                if all(status.values()) and status['data_bytes'] == report['data_logical_bytes'] and phase == 'kernel':
                    status['image_sha256'] = report['image_sha256']
                    for field, symbol in [('presented','_native_gop_gpu_completions'),
                                          ('direct','_native_legacy_direct'),
                                          ('gpu_failures','_native_gop_gpu_failures'),
                                          ('ui_exits','_marble_primary_ui_exit_count'),
                                          ('addon_files','_native_gpu_addon_files'),
                                          ('submissions','_native_adreno_submit_ibs'),
                                          ('retirements','_marble_display_retirements')]:
                        status[field] = int.from_bytes(memory.read(symbols[symbol],4),'little')
                    if runtime.get('abi') == 'submit-manifest':
                        for key, symbol, size in (
                                ('scaled_latches', '_native_legacy_scaled_latches', 8),
                                ('io_coherent', '_native_adreno_io_coherent', 4),
                                ('owned_coherent', '_native_adreno_owned_coherent', 4),
                                ('context_switches', '_native_adreno_switch_count', 4),
                                ('addon_written', '_native_gpu_addon_written', 4),
                                ('addon_same', '_native_gpu_addon_same', 4)):
                            status[key] = int.from_bytes(memory.read(symbols[symbol], size), 'little')
                        # Methods 19 and 21 submit fixed and variable length manifests.
                        methods = struct.unpack('<12I', memory.read(symbols['_native_adreno_method_stats'] + 19*16, 48))
                        status['manifest_submissions'] = methods[0] + methods[8]
                        status['manifest_errors'] = methods[1] + methods[9]
                        version, src, dst, sets, resets = struct.unpack('<5I', memory.read(symbols['_marble_scanout_scaler'],20))
                        status['source'] = [src & 65535, src >> 16]
                        status['destination'] = [dst & 65535, dst >> 16]
                        status['scaler_active'] = (version in (0x3001, 0x30010000) and sets > resets
                                                   and tuple(status['source']) in DISPLAY_SIZES
                                                   and status['destination'] == [1080,2400])
                    if display_ready(status, runtime):
                        if report.get('panel_hz'):
                            status['panel_hz'] = measure_panel(usb)
                            if abs(status['panel_hz'] - report['panel_hz']) > 3:
                                raise SystemExit('面板实测刷新率异常 ' + str(status['panel_hz']))
                        if first_frame is not None:
                            save(SLOT/'boot-time.json', dict(image_sha256=report['image_sha256'],
                                                            first_frame_detected_seconds=first_frame))
                        status['driver'] = runtime.get('driver', 'AdrenoMetal')
                        accept(status)
                        print(json.dumps(status),flush=True)
                        return
                message = str(status)
                if previous != message or not (SLOT/'kernel.log').exists() or time.time() - (SLOT/'kernel.log').stat().st_mtime > 15:
                    (SLOT/'kernel.log').write_bytes(read_message_buffer(memory, symbols, 65536)[0])
        except (ValueError, RuntimeError, OSError) as error:
            message = str(error)
        if message != previous:
            print(message, flush=True)
            previous = message
        if time.monotonic() >= deadline:
            raise SystemExit('启动检查超时')
        time.sleep(3)


def pack_upgrade():
    import runpy
    import tempfile
    import tomllib
    from ios27_target import PROFILE, system_profile
    from build_ios18_arm64e import ADSP_FIRMWARE
    from marble_native_metal import pack_addon
    from prepare_phone_resources import unpack_addon
    base = OUT/'board-metal-v128'
    report = validate(base)
    kernel = OUT/'board-build-v124/kernel.release.macho'
    runtime = OUT/'runtime-board-v128'
    require(digest(kernel) == report['kernel_sha256'] and
            digest(runtime/'owner.trustcache') == report['owner_trust_cache_sha256'],
            'v128 内核或运行包签名记录冲突')
    # v128 embeds the SystemOS mount UUID in the native XNU constant pool.
    old = tomllib.loads((PROFILE/'profile.toml').read_text())['root']['systemos_volume_uuid']
    new = system_profile('24C101')['images']['Cryptex1,SystemOS']['volume_uuid']
    source = kernel.parent/'kernel.native.macho'
    native = source.read_bytes()
    inputs = json.loads((kernel.parent/'kernel.fileset.json').read_text())['inputs']
    require(digest(source) == inputs['native_sha256'] and native.count(old.encode()) == 1
            and len(old) == len(new), 'v128 SystemOS 卷标识冲突')
    work = OUT/'board-build-24C101'
    work.mkdir(exist_ok=True)
    patched_native = native.replace(old.encode(), new.encode())
    native_out = work/'kernel.native.macho'
    fileset = work/'kernel.fileset.macho'
    kernel = work/'kernel.release.macho'
    from patch_ios27_swap_end import patch_swap_end_24c101
    from patch_ios27_dyld_pins import patch_dyld_pins_24c101
    if not (native_out.is_file() and fileset.is_file() and native_out.read_bytes() == patched_native):
        native_out.write_bytes(patched_native)
        subprocess.run([sys.executable, DEVICE/'scripts/ios27_prelink.py',
                        '--native', native_out, '--work', work/'prelink',
                        '--out', fileset], check=True)
    swap_patch = patch_swap_end_24c101(fileset)
    dyld_patch = patch_dyld_pins_24c101(fileset, work/'dyld-pins-24C101.json')
    # Bump the LaunchServices rebuild marker once for the 24B119 -> 24C101 upgrade.
    fs_bytes = fileset.read_bytes()
    ls_old, ls_new = b'/private/var/db/.marble-ls-bindfs-v4\0', b'/private/var/db/.marble-ls-bindfs-v5\0'
    ls_bumped = False
    if ls_old in fs_bytes:
        require(fs_bytes.count(ls_old) == 1, 'LaunchServices 标记冲突')
        fileset.write_bytes(fs_bytes.replace(ls_old, ls_new))
        ls_bumped = True
    if not swap_patch.get('already_patched') or not dyld_patch.get('already_patched') or ls_bumped:
        report_path = fileset.with_suffix('.json')
        meta = json.loads(report_path.read_text())
        meta['candidate_sha256'] = digest(fileset)
        meta['swap_end_24c101'] = swap_patch
        meta['dyld_pins_24c101'] = dyld_patch
        meta['ls_marker'] = 'v5'
        save(report_path, meta)
    if not kernel.is_file() or not swap_patch.get('already_patched') or not dyld_patch.get('already_patched') or ls_bumped:
        subprocess.run([sys.executable, DEVICE/'scripts/prepare_ios27_debug.py',
                        '--kernel', fileset, '--output', kernel], check=True)
    # 24C101 adds launchd jobs such as com.apple.wirelessperceptiond required by backboardd.
    os_24c = Path('/Volumes/RaveC24C101.N104OS')
    source_launchd = os_24c/'System/Library/xpc/launchd.plist'
    source_sb_info = os_24c/'System/Library/CoreServices/SpringBoard.app/Info.plist'
    require(source_launchd.is_file() and source_sb_info.is_file(),
            '请先挂载 24C101 OS 卷至 /Volumes/RaveC24C101.N104OS')
    runtime_24c = OUT/'runtime-board-24C101'
    runtime_24c.mkdir(exist_ok=True)
    boot_rt = runpy.run_path(str(DEFAULT_OUTPUT/'tree/scripts/build-boot-runtime.py'))
    entries = unpack_addon(runtime/'runtime.gpuaddon')
    # 24C101 SpringBoard registers additional BSServiceDomains entries (sbdisplay, orientation-lock-service).
    entries['appsync/coreservices/SpringBoard.app/Info.plist'] = (0o644, source_sb_info.read_bytes())
    replaced_cdhashes = set()
    added_cdhashes = set()
    def _cdhash(path):
        info = subprocess.run(['codesign', '-d', '--verbose=4', str(path)],
                              capture_output=True, text=True, check=True).stderr
        return re.search(r'^CDHash=([0-9a-f]+)$', info, re.M)[1]
    with tempfile.TemporaryDirectory(dir=runtime_24c) as td:
        tmp = Path(td)
        # Update MarbleSystemContent.dylib (injected into lsd) for 24C101 build and SystemOS UUID.
        bundle_prefix = 'addons/NativeAdrenoMetal.bundle/'
        bundle_dir = tmp/'NativeAdrenoMetal.bundle'
        for name, (mode, raw) in entries.items():
            if name.startswith(bundle_prefix):
                dest = bundle_dir/name[len(bundle_prefix):]
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(raw)
                dest.chmod(mode)
        msc_path = bundle_dir/'MarbleSystemContent.dylib'
        nm_path = bundle_dir/'NativeAdrenoMetal'
        replaced_cdhashes.update((_cdhash(msc_path), _cdhash(nm_path)))
        msc_raw = msc_path.read_bytes()
        msc_old_uuid = b'9F1E9F09-B2A0-4844-98CB-E1025B99C4CE'
        require(msc_raw.count(b'24B119') == 2 and msc_raw.count(msc_old_uuid) == 1,
                'MarbleSystemContent.dylib 24B119 标识冲突')
        msc_path.write_bytes(msc_raw.replace(b'24B119', b'24C101').replace(msc_old_uuid, new.encode()))
        # Replace the 24B119 shader pack with the 24C101 precompiled A725 cache.
        air_24c = OUT/'air-cache-system-24C101.nmpack'
        require(air_24c.is_file(), '缺少 24C101 预编译着色器缓存 air-cache-system-24C101.nmpack')
        (bundle_dir/'air-cache.nmpack').write_bytes(air_24c.read_bytes())
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
                        '--digest-algorithm', 'sha256',
                        '--preserve-metadata=identifier,entitlements,flags', str(msc_path)], check=True)
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
                        '--digest-algorithm', 'sha256',
                        '--preserve-metadata=identifier,entitlements,flags', str(bundle_dir)], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(bundle_dir)], check=True)
        added_cdhashes.update((_cdhash(msc_path), _cdhash(nm_path)))
        for path in sorted(bundle_dir.rglob('*')):
            if path.is_file():
                rel = bundle_prefix + path.relative_to(bundle_dir).as_posix()
                if rel in entries:
                    entries[rel] = (entries[rel][0], path.read_bytes())
        old_lp, old_sig = tmp/'old.plist', tmp/'old.plist.sig'
        old_lp.write_bytes(entries['xpc/launchd.plist'][1])
        old_sig.write_bytes(entries['xpc/launchd.plist.sig'][1])
        old_cdhash = boot_rt['verified_cdhash'](old_lp, old_sig)
        replaced_cdhashes.add(old_cdhash)
        daemons = tmp/'daemons'
        daemons.mkdir()
        for name, (_, raw) in sorted(entries.items()):
            if name.startswith('daemons/') and name.endswith('.plist'):
                (daemons/Path(name).name).write_bytes(raw)
        merged = tmp/'launchd.plist'
        change = boot_rt['merge_launchd_cache'](source_launchd, daemons, merged)
        from ios27_cellular import add_service
        cellular = add_service(entries, runtime_24c, merged)
        sig = cellular['signature']
        change['added_jobs'].extend(cellular['launchd']['added_jobs'])
        change['output_sha256'] = cellular['launchd']['output_sha256']
        added_cdhashes.update((sig['cdhash'], cellular['cdhash']))
        addon_24c = runtime_24c/'runtime.gpuaddon'
        pack_addon([(k, *v) for k, v in sorted(entries.items())], addon_24c)
    cache = (runtime/'owner.trustcache').read_bytes()
    records = {r[0] for r in struct.iter_unpack('24s', cache[24:])}
    for h in replaced_cdhashes:
        records.discard(bytes.fromhex(h) + bytes([2, 0, 0, 0]))
    for h in added_cdhashes:
        records.add(bytes.fromhex(h) + bytes([2, 0, 0, 0]))
    body = b''.join(sorted(records))
    owner_24c = runtime_24c/'owner.trustcache'
    owner_24c.write_bytes(struct.pack('<I16sI', 2, hashlib.sha256(body).digest()[:16], len(records)) + body)
    rt_info = json.loads((runtime/'report.json').read_text())
    rt_info.update(build='24C101', addon_sha256=digest(addon_24c), trust_cache_sha256=digest(owner_24c),
                   files=len(entries), cellular=cellular, launchd=change, launchd_signature=sig)
    save(runtime_24c/'report.json', rt_info)
    subprocess.run([
        sys.executable, DEVICE/'scripts/pack_ios27.py',
        '--root', DEFAULT_OUTPUT.parent/'ios27_24C101', '--system-build', '24C101',
        '--output', SLOT, '--resident-usb', '--retained-sleep',
        *(arg for value in report['boot_argument_overrides'] for arg in ('--boot-arg', value)),
        '--kernel', kernel, '--runtime', runtime_24c, '--addon', addon_24c,
        '--owner-trust-cache', owner_24c, '--dsp', ADSP_FIRMWARE,
        '--binaries', base/'firmware/Build/MarbleBoot/RELEASE_CLANGPDB/AARCH64',
        '--identity-from-adt', base/'stage/EFI/UniXNU/Payloads/kernel.macho.adt',
        '--ram-boot-limit', str(report['image_capacity_bytes'])], check=True)
    return validate()


def build():
    """Build the selected board, runtime and firmware."""
    if SLOT.name == 'board-metal-24C101-gpu135-poster-titles':
        from build_ios27_power import build as build_gpu135
        return build_gpu135()
    if SLOT.name in ('board-metal-24C101-gpu135', 'board-metal-24C101-gpu135-cache', 'board-metal-24C101-gpu135-images', 'board-metal-24C101-gpu135-sheng', 'board-metal-24C101-gpu135-sheng-pictures', 'board-metal-24C101-gpu135-sheng-pictures-color', 'board-metal-24C101-gpu135-transition', 'board-metal-24C101-gpu135-composite', 'board-metal-24C101-gpu135-composite-corners', 'board-metal-24C101-gpu135-landscape', 'board-metal-24C101-gpu135-wallpaper', 'board-metal-24C101-gpu135-posters', 'board-metal-24C101-gpu135-poster-services', 'board-metal-24C101-gpu135-poster-bundles', 'board-metal-24C101-gpu135-poster-locales'):
        raise SystemExit('历史镜像保留原有构建，当前构建使用 board-metal-24C101-gpu135-poster-titles')
    if SLOT.name == 'board-metal-24C101':
        return pack_upgrade()
    if SLOT.name == 'board-metal-v128':
        raise SystemExit('v128 是本地归档，请使用 board-metal-24C101 build 打包升级镜像')
    from build_ios18_arm64e import ADSP_FIRMWARE
    from build_ios27_firmware import build as firmware
    from build_ios27_runtime import ADDON, OWNER, assemble
    from ios27_prelink import DEFAULT_NATIVE
    from marble_native_metal import NM_REPO

    inputs = dict(device=source_state(DEVICE), native_metal=source_state(NM_REPO))

    def run(name, *args):
        subprocess.run([sys.executable, DEVICE/'scripts'/name, *args], check=True)

    work = OUT/'rebuild' if SLOT.name == 'apple-rebuild' else OUT
    work.mkdir(parents=True, exist_ok=True)
    apple = SLOT.name in APPLE_SLOTS
    board = apple or SLOT.name == 'board-metal'
    aligned = board or SLOT.name == 'aligned-metal'
    kernel_dir = work/'board-build' if board else work/'aligned-build' if aligned else work
    native = kernel_dir/'kernel.native.macho'
    if board:
        from build_ios27_board import build as build_board
        build_board(work)
    elif aligned:
        from build_ios27_gpu_kernel import build as build_kernel
        build_kernel()
    else:
        subprocess.run(['xcrun','strip','-S','-o',native,DEFAULT_NATIVE],check=True)
        if digest(native) != '11f65365057376d9aab6ea06f71824b809e795fef2494a4d7064498175889867':
            raise ValueError('Expected the recorded November 17 release object')
    fileset = kernel_dir/'kernel.fileset.macho'
    run('ios27_prelink.py','--native',native,'--work',kernel_dir/'prelink','--out',fileset)
    use_metal = SLOT.name != 'resident'
    kernel = kernel_dir/('kernel.release.macho' if use_metal else 'kernel.panic.macho')
    trace = ['--shared-region-trace', '--shared-region-trace-level', '1'] if use_metal and not board else []
    run('prepare_ios27_debug.py','--kernel',fileset,'--output',kernel,*trace)
    runtime = work/'runtime'
    addon, owner = runtime/'runtime.gpuaddon', runtime/'owner.trustcache'
    if not (addon.is_file() and owner.is_file() and (runtime/'report.json').is_file()
            and digest(addon) == ADDON and digest(owner) == OWNER):
        assemble(Path('/Volumes/RaveB24B119.N104OS'),runtime)
    from build_ios27_runtime import adapt_wallpaper
    adapt_wallpaper(runtime, work/'runtime-compat')
    runtime = work/'runtime-compat'
    if use_metal:
        from build_ios27_native_metal import build as build_metal
        optimized = aligned or SLOT.name == 'daily-metal'
        build_metal(work, optimized, aligned, board)
        runtime = work/('runtime-aligned' if aligned else 'runtime-fast' if optimized else 'runtime-native')
    if board:
        from build_ios27_runtime import board_runtime
        board_runtime(work/'runtime-board-ui', work/'runtime-board')
        runtime = work/'runtime-board'
    addon, owner = runtime/'runtime.gpuaddon', runtime/'owner.trustcache'
    binaries = firmware(work/'efi-board' if board else work/'efi-fast' if aligned else work/'efi')
    if inputs != dict(device=source_state(DEVICE), native_metal=source_state(NM_REPO)):
        raise RuntimeError('构建期间源码发生变化，请重新构建')
    run('pack_ios27.py','--output',SLOT,*([] if apple else ['--resident-usb']),'--retained-sleep',
        *(['--verbose-boot'] if SLOT.name == 'apple-console' else []),
        *([] if aligned or SLOT.name == 'daily-metal' else ['--hold-rootstage']),
        '--boot-arg','bluetooth=0',
        *(['--boot-arg','marble-modem=1','--boot-arg','marble-online=1','--boot-arg','marble-ipa-stage=98']
          if os.environ.get('MARBLE_CELLULAR') == '1' else []),
        '--kernel',kernel,'--runtime',runtime,'--addon',addon,'--owner-trust-cache',owner,
        '--dsp',ADSP_FIRMWARE,'--binaries',binaries,'--identity-from-adt',
        INPUTS/'stage/EFI/UniXNU/Payloads/kernel.macho.adt','--ram-boot-limit','536870912')
    report = candidate()
    report['build_sources'] = inputs
    save(SLOT/'candidate.json', report)
    validate()


def status():
    report = candidate()
    print('marble iOS', report['target'][4:].replace('-', ' / '), report['data_logical_bytes'] >> 30, 'GiB Data')
    print('临时启动镜像', report['image'])
    receipt = SLOT/'acceptance.json'
    if receipt.exists() and json.loads(receipt.read_text())['image_sha256'] == report['image_sha256']:
        print(receipt.read_text().strip())
    else:
        print('等待真机验收')
