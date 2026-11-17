#!/usr/bin/env python3
"""Keep board HAL bundles in the upper layer of the system audio union mount."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil

from assemble_ios27_runtime import pack_addon, unpack_addon


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', required=True, type=Path)
    parser.add_argument('--os-root', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    base, out = args.runtime.resolve(), args.output.resolve()
    if out == base or out.exists():
        raise ValueError('Select a new audio runtime output directory')
    files = unpack_addon(base / 'runtime.gpuaddon')
    redundant = {}
    prefix = 'haptics-hal/'
    for name, (_, data) in files.items():
        if not name.startswith(prefix):
            continue
        relative = Path(name[len(prefix):])
        if relative.parts[0] == 'MarbleHaptics.driver':
            continue
        source = args.os_root / 'System/Library/Audio/Plug-Ins/HAL' / relative
        if not source.is_file() or source.read_bytes() != data:
            raise ValueError('HAL overlay entry differs from its sealed system original: ' + name)
        redundant[name] = hashlib.sha256(data).hexdigest()
    if 'haptics-hal/MarbleHaptics.driver/Info.plist' not in files:
        raise ValueError('Expected the retained board HAL bundle')
    # Addon installation preserves files from previous payloads. Use a board
    # directory distinct from the old complete HAL cache, whose contents stay
    # intact on Data, so omitted stock copies cannot survive in the mount.
    files = {('marble-hal/' + name[len(prefix):] if name.startswith(prefix) else name): entry
             for name, entry in files.items() if name not in redundant}
    out.mkdir(parents=True)
    pack_addon(files, out / 'runtime.gpuaddon')
    shutil.copy2(base / 'owner.trustcache', out / 'owner.trustcache')
    # Keep the bounded registration tracing in this candidate's host artifacts.
    trace = base / 'MarbleAudioRetry.dylib'
    if trace.is_file():
        shutil.copy2(trace, out / trace.name)
    report = json.loads((base / 'report.json').read_text())
    report.update(addon=str(out / 'runtime.gpuaddon'), addon_sha256=digest(out / 'runtime.gpuaddon'),
                  owner_trust_cache=str(out / 'owner.trustcache'),
                  trust_cache_sha256=digest(out / 'owner.trustcache'),
                  files={name: {'mode': mode, 'sha256': hashlib.sha256(data).hexdigest()}
                         for name, (mode, data) in files.items()},
                  audio_plugin_overlay={'base': str(base), 'system_root': str(args.os_root.resolve()),
                                        'sealed_duplicates': redundant,
                                        'board_bundle': 'MarbleHaptics.driver', 'device_result': 'pending'})
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({'system_bundles': sorted({Path(name).parts[1] for name in redundant}),
                      'upper_bundles': ['MarbleHaptics.driver'], 'output': str(out)}, indent=2))


if __name__ == '__main__':
    main()
