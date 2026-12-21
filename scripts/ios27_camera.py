# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Add a CMIO camera provider to the owner RAM runtime without replacing OS jobs."""
import hashlib, plistlib, tempfile
from pathlib import Path

LABEL = 'org.unixnu.marble.camera'
EVENT = 'com.apple.cmio.registerassistantservice.system-extensions.matching'
EXE = 'marble-camera'
ENTITLEMENT = LABEL + '.capture'


def bundle_info():
    return dict(CFBundleIdentifier=LABEL, CFBundleExecutable=EXE, CFBundleName='Marble Camera',
                CFBundleVersion='2', NSCameraUseExternalDeviceType=True, CMIOExtension=dict(CMIOExtensionMachServiceName=LABEL))


def add_camera(files, work, executable, cache, *, inventory=False):
    from build_ios27_runtime import REPO, codesign, cdhash, module
    boot = module(REPO/'ios27/source/scripts/build-boot-runtime.py', 'camera_runtime')
    if 'bin/'+EXE in files or files['xpc/launchd.plist'][1]!=cache.read_bytes():
        raise ValueError('duplicate camera job or inconsistent launchd cache')
    original = plistlib.loads(cache.read_bytes())['LaunchDaemons']
    jobs = {v['Label']:v for v in original.values() if 'Label' in v}
    if EVENT not in jobs['com.apple.cameracaptured']['PublishesEvents']['#Then']:
        raise ValueError('CMIO event publisher unavailable')
    if EVENT not in jobs['com.apple.cmio.ContinuityCaptureAgent']['LaunchEvents']:
        raise ValueError('unexpected CMIO discovery convention')
    job = dict(Label=LABEL, ProgramArguments=['/usr/libexec/'+EXE], UserName='mobile',
               ProcessType='Interactive', ThrottleInterval=10,
               LaunchEvents={EVENT:{LABEL+'.extension.discovery':{'CMIOExtensionBundleIdentifier':LABEL}}})
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        tmp=Path(tmp)
        ent=tmp/'camera.plist'
        ent.write_bytes(plistlib.dumps({ENTITLEMENT:True,
            'com.apple.security.iokit-user-client-class':['MarbleCameraClient']}))
        codesign(executable,LABEL,ent)
        daemons=tmp/'jobs'
        daemons.mkdir()
        (daemons/(LABEL+'.plist')).write_bytes(plistlib.dumps(job))
        if inventory:
            label=LABEL+'.inventory'
            query=dict(Label=label,ProgramArguments=['/usr/libexec/'+EXE,'--inventory'],
                       UserName='mobile',RunAtLoad=True,ProcessType='Background')
            (daemons/(label+'.plist')).write_bytes(plistlib.dumps(query))
        merged=tmp/'launchd.plist'
        change=boot.merge_launchd_cache(cache,daemons,merged)
        if not change['original_entries_preserved'] or len(change['added_jobs'])!=1+int(inventory):
            raise ValueError('unexpected launchd changes')
        signature=boot.sign_launchd_cache(merged)
        files['bin/'+EXE]=(0o755,executable.read_bytes())
        for p in (merged,merged.with_suffix('.plist.sig')):
            files['xpc/'+p.name]=(0o644,p.read_bytes())
        return dict(cdhash=cdhash(executable),launchd=change,signature=signature,
                    sha256=hashlib.sha256(executable.read_bytes()).hexdigest())


def build_camera(files, work, kit, *, inventory=False):
    """Build only on explicit request, using the cache after other services."""
    from build_ios27_runtime import REPO, IOS27_TARGET, run
    kit = Path(kit).resolve()
    package = REPO / 'package'
    with tempfile.TemporaryDirectory(dir=work) as directory:
        tmp = Path(directory)
        cache = tmp / 'launchd.plist'
        cache.write_bytes(files['xpc/launchd.plist'][1])
        info = tmp / 'CameraInfo.plist'
        info.write_bytes(plistlib.dumps(bundle_info()))
        flags = ['xcrun', '--sdk', 'iphoneos', 'clang', '-target', IOS27_TARGET,
                 '-O2', '-Wall', '-Wextra', '-Werror', '-I', kit / 'include']
        objects = []
        for source in (kit / 'src/QcomCamIsp.c', package / 'MarbleCameraSample.m'):
            obj = tmp / (source.stem + '.o')
            run(*flags, '-c', source, '-o', obj)
            objects.append(obj)
        exe = tmp / EXE
        run(*flags, '-fobjc-arc', package / 'MarbleCameraAgent.m',
            package / 'MarbleCameraSource.m', *objects,
            '-framework', 'IOKit', '-framework', 'AVFoundation', '-framework', 'CoreMediaIO',
            '-framework', 'Foundation', '-framework', 'CoreMedia', '-framework', 'CoreVideo',
            '-framework', 'CoreFoundation', '-Wl,-sectcreate,__TEXT,__info_plist,' + str(info),
            '-o', exe)
        return add_camera(files, tmp, exe, cache, inventory=inventory)
