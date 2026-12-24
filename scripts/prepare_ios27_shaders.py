"""Precompile the installed system Metal libraries for marble's A725."""
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from ios27_target import DEFAULT_OUTPUT, digest, save
from marble_native_metal import NM_REPO, OUT_ROOT

TOOLS = NM_REPO/'cpp/air-to-nir/tools'


def prepare(root=DEFAULT_OUTPUT/'os27', system=Path('/Volumes/RaveB24B119.N104OS'), full=False,
            *, compiler=OUT_ROOT/'nm_air_precompile_v125', build='24B119', library_index=None, single_sample=False):
    name = 'air-cache-system' if full else 'air-cache'
    output = root/(name + '.nmpack')
    report = root/(name + '.json')
    # Runtime and bundled shader variants must use the same sample lowering.
    compiler_env = dict(os.environ, NATIVE_METAL_SINGLE_SAMPLE='1' if single_sample else '0')
    if output.exists() and report.exists():
        prior = json.loads(report.read_text())
        if (prior.get('native_msaa') == (not single_sample) and prior['build'] == build and
                prior['sha256'] == digest(output) and prior['compiler'] == digest(compiler)):
            return output
    # Historical GOP packages keep their smaller UI cache.
    folders = ('Frameworks/QuartzCore.framework', 'Frameworks/CoreImage.framework',
               'PrivateFrameworks/CoreUI.framework', 'PrivateFrameworks/RenderBox.framework',
               'PrivateFrameworks/WeatherUI.framework', 'PrivateFrameworks/SiriUICore.framework',
               'CoreImage')
    roots = [system] if full else [system/'System/Library'/folder for folder in folders]
    if library_index and library_index.is_file():
        index = json.loads(library_index.read_text())
        if index['build'] != build:
            raise ValueError('Metal library index targets a different system')
        libraries = [system/name for name in index['libraries']]
    else:
        libraries = sorted(path for folder in roots for path in folder.rglob('*.metallib') if path.is_file())
    if system/'System/Library/Frameworks/QuartzCore.framework/default.metallib' not in libraries:
        raise ValueError(f'Mount the {build} OS image before generating the shader cache')
    with tempfile.TemporaryDirectory(dir=root) as staging:
        def compile_one(path):
            try:
                result = subprocess.run([compiler, path, '--cache-dir', staging, '--chip', 'a725', '--fs-desc-set-1', '--with-binning'],
                                        env=compiler_env, capture_output=True, text=True, errors='replace',
                                        timeout=240 if full else 120)
            except subprocess.TimeoutExpired:
                # The compiler publishes complete entries atomically. Keep those for large libraries.
                return str(path.relative_to(system)), dict(timeout=True)
            lines = [line for line in result.stdout.splitlines() if line.startswith('{')]
            return str(path.relative_to(system)), json.loads(lines[-1]) if lines else dict(exit=result.returncode)
        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            results = dict(pool.map(compile_one, libraries))
        quartz = results['System/Library/Frameworks/QuartzCore.framework/default.metallib']
        if not quartz.get('cache_stores'):
            raise ValueError('QuartzCore produced no cached shaders')
        subprocess.run([sys.executable, TOOLS/'pack_air_cache.py', '--stage-dir', staging, '--out', output], check=True)
    save(report, dict(build=build, native_msaa=not single_sample, compiler=digest(compiler),
                      sha256=digest(output), libraries=results))
    return output


if __name__ == '__main__':
    prepare()
