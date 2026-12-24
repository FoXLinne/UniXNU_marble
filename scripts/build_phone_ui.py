"""Build the board UI library for the NativeMetal bundle."""
from pathlib import Path
import subprocess

from marble_display_geometry import display_layout
from marble_native_metal import IOS_TARGET
from target import DEVICE


def build_phone_ui_dylib(out_dir: Path, bundle: Path, sdk: str) -> Path:
    library = bundle / 'MarblePhoneUI.dylib'
    subprocess.run([
        'xcrun', 'clang', '-target', IOS_TARGET,
        '-isysroot', sdk,
        '-O2', '-Wall', '-Wextra', '-Werror', '-fno-objc-arc', '-dynamiclib',
        '-I', DEVICE / 'package',
        f"-DMARBLE_DISPLAY_RADIUS={display_layout()['corner_radius_points']}",
        DEVICE / 'package/MarblePhoneUI.m',
        DEVICE / 'package/MarbleIdlePolicy.m',
        '-lobjc', '-framework', 'CoreFoundation', '-framework', 'IOKit',
        '-Wl,-reexport_framework,Foundation',
        '-install_name', '@loader_path/MarblePhoneUI.dylib',
        '-compatibility_version', '300.0.0', '-current_version', '300.0.0',
        '-o', library,
    ], check=True)
    return library
