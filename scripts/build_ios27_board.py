"""Build the marble board sources with the 24B119 kernel headers and ABI bindings."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
import sys
from pathlib import Path
import subprocess

import build_ios27_gpu_kernel as k
from ios27_target import DEFAULT_OUTPUT as ROOT, DEVICE
from marble_gpu_sources import gpu_sources
from marble_panel_commands import generate

OUT = ROOT/'os27/board-build'
PKG = DEVICE/'package'
SRC = DEVICE/'ios18/sources'
IRIS = SRC/'QcomIris'
LINUX = IRIS/'deps/linux/drivers/media/platform/qcom/iris'
BOOT = ROOT/'marble-boot/obj'
STORAGE = ROOT/'marble-storage/obj'
LATE = {'MarbleBattery', 'MarbleBootWatchdog', 'MarbleUsb', 'NativeHomeInput',
        'MarbleWifiNet', 'NativeAES', 'NativeKeyStoreEvents', 'MarbleRootDisk',
        'IOBlockStorageDevice', 'VtParavirt', 'coachz_baseband', 'MarbleCodecDevice'}
INCLUDES = [PKG/'MarblePkg/Include', SRC/'ArmSmmu4K', SRC/'Ath12kWifi/include',
            SRC/'QcomGeniSpi', IRIS/'include', IRIS/'shim', IRIS/'kernel', LINUX]


def board_sources():
    for record in sorted(BOOT.glob('*.command.json')):
        old = Path(json.loads(record.read_text())['source'])
        group = old.parent.name
        source = PKG/old.name
        if group == 'generated':
            source = OUT/old.name
        elif group == 'audio':
            source = PKG/group/old.name
        elif group != 'marble':
            source = SRC/group/old.name
        if old.stem == 'MarbleCpuPowerProfile':
            source = PKG/'MarbleCpuSleep.c'
        if old.stem.startswith(('MarbleBluetooth', 'qbt_', 'btqca')):
            continue
        if old.stem == 'MarbleUiPolicy27':
            source = PKG/'ios27-runtime/MarbleUiPolicy27.c'
        elif group.startswith('ios27-') or old.stem in ('MarbleSurfaceClock', 'MarbleSystemOS', 'MarbleUiPolicy'):
            continue
        yield record, source
    for name in ('MarbleSsc.c', 'MarbleVideoCc.c', 'MarbleAppsSmmu.c', 'MarbleVideoFirmware.c',
                 'MarbleVideo.cpp', 'MarbleVideoToolbox.cpp'):
        yield None, PKG/name
    yield None, LINUX/'iris_vpu_buffer.c'
    for name in ('IrisBuffers', 'IrisCore', 'IrisHfi', 'IrisIova', 'IrisMmu', 'IrisSession', 'IrisSystem', 'IrisVpu'):
        yield None, IRIS/'src'/(name + '.c')
    for name in ('IrisMedia', 'VtHost', 'VtParavirt'):
        yield None, IRIS/'kernel'/(name + '.cpp')


def compile_unit(pair, cellular=None, incremental=False):
    record, source = pair
    if not record:
        record = BOOT/('MarbleMetal.command.json' if source.suffix == '.c' else 'MarbleDisplay.command.json')
    flags = ['-I'+str(folder) for folder in INCLUDES] + ['-I'+str(OUT)]
    if source.stem in ('MarbleBacklight', 'MarbleQrtr', 'MarbleAdsp', 'MarbleSsc', 'NativeHomeInput', 'MarbleHid18'):
        flags += ['-DMARBLE_ALS_BRIDGE=1']
    if cellular:
        qcom, slots, voice_enabled = cellular
        flags += ['-I'+str(folder) for folder in (PKG, PKG/'audio', qcom/'baseband', qcom/'ipa', source.parent)]
        if source.stem == 'MarbleRuntime18':
            flags.append('-DMARBLE_CELLULAR=1')
        if source.stem == 'MarbleAudio' and voice_enabled:
            flags += ['-DMARBLE_VOICE_INPUTS=1', '-Oz']
        if source.stem == 'coachz_baseband':
            flags += ['-DCBS_CHIP_ID=0x001FE0E1u', '-Oz']
        if source.stem == 'MarbleCodecDevice':
            return k.compile_source(record, source, flags, late_init=True, audio_slots=slots, incremental=incremental)
    if source.stem == 'MarbleBootWatchdog':
        flags += ['-Dmarble_original_watchdog_start=marble_original_watchdog_initialize']
    if source.is_relative_to(IRIS) or source.stem.startswith('MarbleVideo'):
        flags += ['-Wno-error']
    return k.compile_source(record, source, flags, source.stem in LATE, incremental=incremental)


def archive(name, objects):
    target = OUT/('lib' + name + '.a')
    target.unlink(missing_ok=True)
    subprocess.run(['ar', 'rcs', target, *objects], check=True)


def archive_replace(target, objects):
    if not objects:
        return
    if target.is_file():
        members = set(subprocess.check_output(['ar', 't', target], text=True).splitlines())
        stale = []
        for obj in objects:
            name = Path(obj).name
            alt = name[:-7] + '.o' if name.endswith('.late.o') else name[:-2] + '.late.o'
            if alt in members:
                stale.append(alt)
        if stale:
            subprocess.run(['ar', 'd', target, *stale], check=True)
    subprocess.run(['ar', 'rcs', target, *objects], check=True)


def prepare_cellular(out, voice_dir=None, data_only=False):
    import build_ios27_ioaudio as audio
    import ios27_audio_abi as abi
    from marble_xigua import prepare_bridge, qcom_source
    qcom = qcom_source()
    voice_enabled = not data_only
    extra_units = []
    bridge = prepare_bridge(qcom, out)
    if voice_enabled:
        from prepare_marble_voice import header
        voice = Path(voice_dir or os.environ['MARBLE_VOICE_DIR']).resolve()
        inc = out/'MarbleVoiceInputs.inc'
        if not inc.is_file():
            header(voice/'single.pack', inc, voice)
        audio.prepare(out)
        slots = audio.stock(abi.Collection(abi.DEFAULT_KERNELCACHE), abi.derive_class)
        extra_units.extend((None, PKG/name) for name in ('MarbleModem.cpp', 'MarbleCodecDevice.cpp', 'MarbleIpaFirmware.c'))
    else:
        slots = None
        stubs = out/'marble_voice_stubs.c'
        text = ('#include <stdbool.h>\n#include <stdint.h>\n'
                'void marble_voice_demand(uint64_t value) { (void)value; }\n'
                'void marble_voice_occupied(bool occupied) { (void)occupied; }\n')
        if not stubs.is_file() or stubs.read_text() != text:
            stubs.write_text(text)
        extra_units.extend([(None, PKG/'MarbleModem.cpp'), (None, PKG/'MarbleIpaFirmware.c'), (None, stubs)])
    extra_units.append((None, bridge))
    return extra_units, (qcom, slots, voice_enabled), audio, abi


def bindings(family):
    folder = ROOT/family
    return [folder/'obj/firmware.o', folder/'original-bindings-data.o', folder/'original-bindings-code.o']


def wifi_objects():
    from marble_sources import stage_ios18
    module = stage_ios18('Ath12kWifi', OUT/'wifi-source/Ath12kWifi')
    folder = OUT/'wifi'
    with (OUT/'wifi.log').open('w') as log:
        subprocess.run([sys.executable, DEVICE/'scripts/build_marble_wifi.py', module, folder],
                       env=dict(os.environ, UNIXNU_IOS_VERSION='27.2'), check=True,
                       stdout=log, stderr=subprocess.STDOUT)
    return [row['path'] for row in json.loads((folder/'build-report.json').read_text())['objects']]


# These objects implement the 24B119 mount, display and XNU interfaces.
ABI = ('MarbleSystemOS', 'MarbleUiPolicy', 'MarbleSurfaceClock', 'NativeLegacyDisplayHelpers',
       'NativeLegacyIOAVAdapter', 'MarbleCrashInfo27', 'MarbleExecutableDirectory27',
       'MarbleImage4Monitor27', 'MarblePanic27', 'MarbleStorageCapacity27', 'MarbleTrustQuery27',
       'MarbleVfsPolicy27', 'MarbleQemuData27')
BLUETOOTH = ('MarbleBluetooth', 'MarbleBluetoothFirmware', 'qbt_core', 'qbt_linux',
             'qbt_geni', 'qbt_transport', 'btqca')


def build(root=ROOT/'os27'):
    global OUT
    OUT = root/'board-build'
    OUT.mkdir(exist_ok=True, parents=True)
    k.OUT = OUT
    generate(OUT)
    subprocess.run(['patch', '-s', '-o', OUT/'ArmDTPlatform.cpp', SRC/'ArmDTPlatform/ArmDTPlatform.cpp',
                    DEVICE/'patches/ios27/ArmDTPlatform.patch'], check=True)
    from marble_board_sources import prepare_board_sources
    prepare_board_sources(OUT)
    storage = [(STORAGE/(s+'.command.json'), PKG/(s+'.cpp')) for s in ('MarbleRootDisk', 'MarbleUfs')]
    storage.append((STORAGE/'IOBlockStorageDevice.command.json', ROOT/'marble-storage/generated/IOBlockStorageDevice.cpp'))
    units = list(board_sources())
    cellular = None
    if os.environ.get('MARBLE_CELLULAR') == '1':
        import build_ios27_ioaudio as audio
        import ios27_audio_abi as abi
        from marble_xigua import prepare_bridge, qcom_source
        qcom = qcom_source()
        voice_enabled = os.environ.get('MARBLE_CELLULAR_DATA_ONLY') != '1'
        if voice_enabled:
            from prepare_marble_voice import header
            voice = Path(os.environ['MARBLE_VOICE_DIR']).resolve()
            header(voice/'single.pack', OUT/'MarbleVoiceInputs.inc', voice)
            audio.prepare(OUT)
            slots = audio.stock(abi.Collection(abi.DEFAULT_KERNELCACHE), abi.derive_class)
            units.extend((None, PKG/name) for name in ('MarbleModem.cpp','MarbleCodecDevice.cpp','MarbleIpaFirmware.c'))
        else:
            slots = None
            stubs = OUT/'marble_voice_stubs.c'
            stubs.write_text('#include <stdbool.h>\n#include <stdint.h>\n'
                             'void marble_voice_demand(uint64_t value) { (void)value; }\n'
                             'void marble_voice_occupied(bool occupied) { (void)occupied; }\n')
            units.extend([(None, PKG/'MarbleModem.cpp'), (None, PKG/'MarbleIpaFirmware.c'), (None, stubs)])
        units.append((None, prepare_bridge(qcom, OUT)))
        cellular = qcom, slots, voice_enabled
    units += storage
    with ThreadPoolExecutor(max_workers=8) as pool:
        tasks = [pool.submit(compile_unit, unit, cellular) for unit in units]
    objects = [task.result() for task in tasks]
    preserved = [BOOT/(name + '.o') for name in ABI + BLUETOOTH]
    if cellular and cellular[2]:
        functions, data = audio.bindings(OUT, OUT/'MarbleCodecDevice.o', slots)
        for source in abi.emit_bindings({**functions, **data}, OUT, 'ioa2'):
            obj = source.with_suffix('.o')
            abi.assemble(source, obj)
            preserved.append(obj)
    archive('MarbleBoot', objects[:-3] + preserved + wifi_objects() + bindings('marble-boot'))
    archive('MarbleStorage', objects[-3:])
    sources = gpu_sources(PKG, SRC, SRC, OUT/'NativeAdrenoAccelerator.cpp')
    records = [ROOT/'marble-gpu/obj'/(s.stem+'.command.json') for s in sources]
    with ThreadPoolExecutor(max_workers=8) as pool:
        archive('MarbleGpu', list(pool.map(k.compile_source, records)) + bindings('marble-gpu'))
    for name, source in [('ArmCpu', PKG/'ios27-runtime/ArmCpu27.cpp'), ('ArmDTPlatform', OUT/'ArmDTPlatform.cpp')]:
        archive(name, [k.compile_source(BOOT/'MarbleCpu.command.json', source)])
    from build_ios27_core import build as build_core
    k.link(('marble-gpu','marble-boot','marble-storage','armcpu','armdt-platform'), build_core(root))


if __name__ == '__main__':
    build()
