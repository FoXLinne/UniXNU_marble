"""Recreate the iOS static compiler libraries for NativeMetal in a dedicated tree."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

from marble_native_metal import DEVICE, IOS_TARGET, MESA_BLD, MESA_LIBS, MESA_SRC

REV = '85fda3b36405bcaea8bffc64aa4f2651dc90770d'
URL = 'https://chromium.googlesource.com/external/gitlab.freedesktop.org/mesa/mesa'
PATCH = DEVICE / 'patches/mesa/native-metal-ios18.patch'
OPTIONS = """buildtype=release gallium-drivers= vulkan-drivers=freedreno freedreno-kmds=kgsl
platforms=macos glx=disabled egl=disabled gbm=disabled opengl=false gles1=disabled
gles2=disabled llvm=disabled shared-glapi=disabled xmlconfig=disabled shader-cache=disabled
tools= build-tests=false video-codecs= vulkan-layers= libunwind=disabled lmsensors=disabled
valgrind=disabled expat=disabled zstd=disabled b_ndebug=true""".split()


def xcrun(*args):
    return subprocess.check_output(['xcrun', '--sdk', 'iphoneos', *args], text=True).strip()


def main():
    os.environ['PATH'] = os.pathsep.join([str(Path(sys.executable).parent),
                                         '/opt/homebrew/opt/bison/bin', os.environ['PATH']])
    # Mesa emits expressions from Python sets. Keep generated operand order stable.
    os.environ['PYTHONHASHSEED'] = '0'
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mirror', default=URL, help='Mesa Git URL or local Git checkout')
    args = parser.parse_args()
    MESA_SRC.mkdir(exist_ok=True, parents=True)

    def git(*params):
        subprocess.run(['git', '-C', MESA_SRC, *params], check=True)

    if not (MESA_SRC / '.git').exists():
        if any(MESA_SRC.iterdir()):
            raise SystemExit(f'Expected an empty directory: {MESA_SRC}')
        git('init', '-q')
    if subprocess.run(['git', '-C', MESA_SRC, 'rev-parse', '--verify', '-q', 'HEAD'],
                      stdout=subprocess.DEVNULL).returncode:
        git('fetch', '--depth=1', args.mirror, REV)
        git('checkout', '--detach', REV)
    head = subprocess.check_output(['git', '-C', MESA_SRC, 'rev-parse', 'HEAD'], text=True).strip()
    if head != REV:
        raise SystemExit(f'Unexpected Mesa revision {head}')
    if not subprocess.check_output(['git', '-C', MESA_SRC, 'diff', 'HEAD']):
        git('apply', PATCH)
    actual = subprocess.check_output(['git', '-C', MESA_SRC, 'diff', '--full-index', 'HEAD'])
    if actual != PATCH.read_bytes():
        raise SystemExit(f'Check local changes in {MESA_SRC}')
    MESA_BLD.parent.mkdir(parents=True, exist_ok=True)
    cross = MESA_BLD.with_suffix('.cross')
    flags = ['-target', IOS_TARGET, '-isysroot', xcrun('--show-sdk-path'),
             '-fstack-protector-strong']
    lines = ['[binaries]']
    for key, tool in [('c', 'clang'), ('cpp', 'clang++'), ('objc', 'clang'), ('ar', 'ar'), ('strip', 'strip')]:
        lines.append(f"{key} = {xcrun('--find', tool)!r}")
    lines += ["pkg-config = '/usr/bin/false'", '[host_machine]', "system = 'darwin'",
              "cpu_family = 'aarch64'", "cpu = 'arm64'", "endian = 'little'",
              '[properties]', 'needs_exe_wrapper = true', '[built-in options]']
    lines += [f'{lang}_{kind} = {flags!r}' for lang in ('c', 'cpp', 'objc') for kind in ('args', 'link_args')]
    cross.write_text('\n'.join(lines) + '\n')
    setup = [sys.executable, '-m', 'mesonbuild.mesonmain', 'setup', MESA_BLD, MESA_SRC,
             '--cross-file', cross, *['-D' + opt for opt in OPTIONS]]
    if (MESA_BLD / 'build.ninja').exists():
        setup.append('--reconfigure')
    subprocess.run(setup, check=True)
    subprocess.run(['ninja', '-C', MESA_BLD, '-j4', *MESA_LIBS], check=True)


if __name__ == '__main__':
    main()
