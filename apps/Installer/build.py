#!/usr/bin/env python3
import plistlib
import subprocess
import tempfile
import shutil
import signer
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from target import DEPLOYMENT_TARGET

here = Path(__file__).resolve().parent
out = here.parents[3]/'outputs/UniXNU_marble/Installer'
out.mkdir(parents=True, exist_ok=True)
bundle = 'org.unixnu.marble.Installer'
run = lambda *args: subprocess.run(args, cwd=here, check=True)
uti = 'com.apple.itunes.ipa'
info = dict(CFBundleIdentifier=bundle, CFBundleDisplayName='安装器', CFBundleName='Installer',
    CFBundleExecutable='Installer', CFBundlePackageType='APPL', CFBundleVersion='4',
    CFBundleShortVersionString='1.2.1', CFBundleDevelopmentRegion='zh_CN', CFBundleInfoDictionaryVersion='6.0',
    MinimumOSVersion='18.0', UIDeviceFamily=[1], LSRequiresIPhoneOS=True, UILaunchScreen={},
    CFBundleSupportedPlatforms=['iPhoneOS'], CFBundleIcons=dict(CFBundlePrimaryIcon=dict(CFBundleIconFiles=['Icon'])),
    UIApplicationSceneManifest=dict(UIApplicationSupportsMultipleScenes=False, UISceneConfigurations={
        'UIWindowSceneSessionRoleApplication':[dict(UISceneConfigurationName='Default',UISceneDelegateClassName='App')]}),
    LSSupportsOpeningDocumentsInPlace=True,
    CFBundleDocumentTypes=[dict(CFBundleTypeName='IPA',CFBundleTypeRole='Viewer',
        LSHandlerRank='Alternate',LSItemContentTypes=[uti],CFBundleTypeExtensions=['ipa'])],
    UTImportedTypeDeclarations=[dict(UTTypeIdentifier=uti,UTTypeDescription='iOS App Archive',
        UTTypeConformsTo=['public.zip-archive'],UTTypeTagSpecification={'public.filename-extension':['ipa']})])
rights = {'application-identifier':bundle,
    'com.apple.private.InstallCoordination.allowed':True,
    'com.apple.private.mobileinstall.allowedSPI':['InstallForLaunchServices'],
    'com.apple.security.exception.mach-lookup.global-name':['com.apple.installcoordinationd','com.apple.mobile.installd']}
with tempfile.TemporaryDirectory(dir=out) as folder:
    root = Path(folder)
    app = root/'Payload/Installer.app'
    app.mkdir(parents=True)
    (app/'Info.plist').write_bytes(plistlib.dumps(info,fmt=plistlib.FMT_BINARY))
    ent = root/'Installer.entitlements'
    ent.write_bytes(plistlib.dumps(rights))
    sdk = subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],text=True).strip()
    lib = signer.build(out)
    shutil.copytree(lib/'licenses',app/'Licenses')
    run('xcrun','clang','-isysroot',sdk,'-target','arm64-apple-ios' + DEPLOYMENT_TARGET,'-fobjc-arc','-Os',
        '-Wall','-Werror','-framework','UIKit','-framework','UniformTypeIdentifiers','-framework','Foundation',
        'main.m','Package.m','Repack.m',lib/'ldid-library.o',lib/'libcrypto.a',lib/'libplist.a',
        '-lc++','-larchive','-Wl,-dead_strip','-o',app/'Installer')
    run('xcrun','swift',here/'icon.swift',app)
    run('codesign','-f','-s','-','--entitlements',ent,'--generate-entitlement-der',app)
    run('codesign','--verify','--deep','--strict',app)
    run('ditto','-c','-k','--norsrc','--noextattr','--keepParent',root/'Payload',root/'Installer.ipa')
    run('xcrun','clang','-fobjc-arc','-DPACKAGE_TEST','Package.m','-framework','Foundation','-larchive','-o',root/'test')
    assert subprocess.check_output([root/'test',root/'Installer.ipa'],text=True).strip()==bundle
    assert subprocess.run([root/'test',ent]).returncode==1
    (root/'Installer.ipa').replace(out/'Installer.ipa')
    print(out/'Installer.ipa')
