"""Rebuild the 24C101 v127 cellular image with the board's idle policy."""
from pathlib import Path
import plistlib, runpy, json, shutil, struct, subprocess, sys, tomllib, hashlib
from ios27_target import DEFAULT_OUTPUT, DEVICE, PROFILE, system_profile, digest, save
from marble_ios27 import OUT, validate
import build_ios27_board as board
import build_ios27_gpu_kernel as k

base = OUT / 'board-metal-24C101-v127-cellular'
work = OUT / 'board-build-24C101-power4'
output = OUT / 'board-metal-24C101-radius33-ui'
runtime = OUT / 'runtime-board-24C101-radius33-ui'
system = Path('/Volumes/RaveC24C101.N104OS')

def kernel_build():
    work.mkdir(exist_ok=True)
    for src in (OUT/'board-build').glob('lib*.a'):
        shutil.copy2(src,work/src.name)
    board.OUT = k.OUT = work
    names = {'MarbleMetal', 'MarbleRtc', 'MarbleUiPolicy27', 'MarbleCpuSleep', 'MarbleUsb', 'MarbleTouch', 'NativeLegacyDisplay'}
    units = {s.stem:(r,s) for r,s in board.board_sources() if s.stem in names}
    assert set(units)==names, units.keys()
    objects = [board.compile_unit(u) for u in units.values()]
    subprocess.run(['ar','rcs',work/'libMarbleBoot.a',*objects],check=True)
    k.link(('marble-gpu','marble-boot','marble-storage','armcpu','armdt-platform'),OUT/'core-build/core.a')
    native = work/'kernel.native.macho'
    old = tomllib.loads((PROFILE/'profile.toml').read_text())['root']['systemos_volume_uuid'].encode()
    new = system_profile('24C101')['images']['Cryptex1,SystemOS']['volume_uuid'].encode()
    raw = native.read_bytes()
    assert raw.count(old)==1
    native.write_bytes(raw.replace(old,new))
    fileset = work/'kernel.fileset.macho'
    subprocess.run([sys.executable,DEVICE/'scripts/ios27_prelink.py','--native',native,'--work',work/'prelink','--out',fileset],check=True)
    finish_kernel(fileset)

def finish_kernel(fileset):
    import patch_ios27_swap_end as swap
    import patch_ios27_dyld_pins as pins
    collection = pins.Image(fileset.read_bytes())
    kernel = pins.Image(collection.data, collection.entries['com.apple.kernel'][1])
    text = next(seg for seg in kernel.segments if seg['name']=='__TEXT_EXEC')
    swap.STUB_VA = text['va'] + text['filesize'] - 512
    meta = json.loads(fileset.with_suffix('.json').read_text())
    meta['swap_end_24c101'] = swap.patch_swap_end_24c101(fileset)
    meta['dyld_pins_24c101'] = pins.patch_dyld_pins_24c101(fileset,OUT/'board-build-24C101-v126/dyld-pins-24C101.json')
    old = b'/private/var/db/.marble-ls-bindfs-v4\0'
    fileset.write_bytes(fileset.read_bytes().replace(old,old.replace(b'v4',b'v5')))
    meta.update(ls_marker='v5',candidate_sha256=digest(fileset))
    save(fileset.with_suffix('.json'),meta)
    subprocess.run([sys.executable,DEVICE/'scripts/prepare_ios27_debug.py','--kernel',fileset,'--output',work/'kernel.release.macho'],check=True)

ANALYSIS_JOBS = {'com.apple.mediaanalysisd', 'com.apple.mediaanalysisd.service',
                 'com.apple.photoanalysisd'}
UI_FLAGS = 'SpringBoard/CornerPocket:IntelligenceFlow/Campo'


def configure_jobs(data):
    cache = plistlib.loads(data)
    jobs = cache['LaunchDaemons']
    for label in sorted(ANALYSIS_JOBS):
        key = '/System/Library/LaunchDaemons/' + label + '.plist'
        if jobs.pop(key)['Label'] != label:
            raise ValueError(key)
    spring = jobs['/System/Library/LaunchDaemons/com.apple.SpringBoard.plist']
    env = spring.setdefault('EnvironmentVariables', {})
    env['FEATUREFLAGS_ENABLED'] = ':'.join(filter(None, [env.get('FEATUREFLAGS_ENABLED'), UI_FLAGS]))
    return cache


def runtime_build():
    from prepare_phone_resources import unpack_addon
    from marble_native_metal import pack_addon, sign_4k
    runtime.mkdir(exist_ok=True)
    files = unpack_addon(base/'runtime.gpuaddon')
    info = json.loads((base/'report.json').read_text())
    for key in list(files):
        if key.startswith('haptics-hal/'):
            entry = files.pop(key)
            if key.startswith('haptics-hal/MarbleHaptics.driver/'):
                files[key.replace('haptics-hal/', 'wired-hal/')] = entry
    hal = system/'System/Library/Audio/Plug-Ins/HAL'
    for path in hal.rglob('*'):
        if path.is_file() and path.relative_to(hal).parts[0] != 'BTAudioHALPlugin.driver':
            files['wired-hal/'+str(path.relative_to(hal))] = (path.stat().st_mode & 0o777,path.read_bytes())
    bundle = 'addons/NativeAdrenoMetal.bundle/'
    from build_ios27_native_metal import build_phone_ui_dylib
    sdk = subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],text=True).strip()
    ui = build_phone_ui_dylib(runtime, runtime, sdk)
    ui_hash = sign_4k(ui, 'org.unixnu.marble.phone-ui')
    files[bundle+ui.name] = (0o755, ui.read_bytes())
    exe = runtime/'MarblePowerThreads.dylib'
    subprocess.run(['xcrun','--sdk','iphoneos','clang','-target','arm64e-apple-ios27.2',
                    '-dynamiclib','-Os','-Wall','-Werror','-install_name','@rpath/'+exe.name,
                    DEVICE/'package/ios27-runtime/MarblePowerThreads.c','-o',exe],check=True)
    identity = sign_4k(exe,'org.unixnu.marble.power-threads')
    files[bundle+exe.name] = (0o755,exe.read_bytes())
    cache = configure_jobs(files['xpc/launchd.plist'][1])
    path = runtime/'launchd.plist'
    path.write_bytes(plistlib.dumps(cache,sort_keys=False))
    subprocess.run(['plutil','-convert','binary1',path],check=True)
    assert plistlib.loads(path.read_bytes()) == cache
    boot = runpy.run_path(str(DEFAULT_OUTPUT/'tree/scripts/build-boot-runtime.py'))
    sig = boot['sign_launchd_cache'](path)
    for item in (path,path.with_suffix('.plist.sig')):
        files['xpc/'+item.name] = (0o644,item.read_bytes())
    retired = {bytes.fromhex(info['launchd_signature']['cdhash']), bytes.fromhex(info['phone_ui_cdhash'])}
    for section in (info,info['cellular']):
        section['launchd'].update(output_sha256=digest(path),removed_jobs=sorted(ANALYSIS_JOBS),
                                  original_entries_preserved=False)
    info['cellular']['signature'] = info['launchd_signature'] = sig
    owner = runtime/'owner.trustcache'
    tc = OUT/'runtime-board-24C101-v127-cellular/owner.trustcache'
    assert digest(tc)==json.loads((base/'candidate.json').read_text())['owner_trust_cache_sha256']
    records = {r[0] for r in struct.iter_unpack('24s',tc.read_bytes()[24:])}
    assert retired <= {row[:20] for row in records}
    records = {row for row in records if row[:20] not in retired}
    for h in (identity, ui_hash, sig['cdhash']):
        records.add(bytes.fromhex(h)+bytes([2,0,0,0]))
    body = b''.join(sorted(records))
    owner.write_bytes(struct.pack('<I16sI',2,hashlib.sha256(body).digest()[:16],len(records))+body)
    addon = runtime/'runtime.gpuaddon'
    pack_addon([(key,*v) for key,v in sorted(files.items())],addon)
    info.update(files=len(files),power_threads_cdhash=identity,phone_ui_cdhash=ui_hash,ui_flags=UI_FLAGS,addon_sha256=digest(addon),trust_cache_sha256=digest(owner))
    save(runtime/'report.json',info)

def pack():
    from build_ios18_arm64e import ADSP_FIRMWARE
    report = validate(base)
    args = report['boot_argument_overrides']+['marble-power=1','marble-wlan-batch=1']
    subprocess.run([sys.executable,DEVICE/'scripts/pack_ios27.py','--root',DEFAULT_OUTPUT.parent/'ios27_24C101',
        '--system-build','24C101','--output',output,'--retained-sleep',
        *(a for v in args for a in ('--boot-arg',v)),'--kernel',work/'kernel.release.macho','--runtime',runtime,
        '--addon',runtime/'runtime.gpuaddon','--owner-trust-cache',runtime/'owner.trustcache','--dsp',ADSP_FIRMWARE,
        '--binaries',OUT/'board-metal-v128/firmware/Build/MarbleBoot/RELEASE_CLANGPDB/AARCH64',
        '--identity-from-adt',base/'stage/EFI/UniXNU/Payloads/kernel.macho.adt',
        '--ram-boot-limit',str(report['image_capacity_bytes'])],check=True)
    assert validate(output)['data_uuid']==report['data_uuid']

if __name__=='__main__':
    kernel_build()
    runtime_build()
    pack()
