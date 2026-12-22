"""Exercise 24B119's real launchd-cache merger with a minimal fixture."""
import importlib.util
from pathlib import Path
import plistlib
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / 'scripts'))
from marble_display_geometry import display_job_environment, display_layout

def check():
    spec = importlib.util.spec_from_file_location('boot_runtime', root / 'ios27/source/scripts/build-boot-runtime.py')
    runtime = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runtime)
    assert display_job_environment('ios18') == {}
    assert display_layout()['compositor_size'] == [1125, 2436]
    env = display_job_environment('ios27')
    assert env == {'com.apple.backboardd': {'CA_CANVAS_WIDTH': '1080', 'CA_CANVAS_HEIGHT': '2400'}}
    assert display_layout('ios27')['compositor_size'] == [1080, 2400]
    with tempfile.TemporaryDirectory() as name:
        work = Path(name)
        jobs = work / 'jobs'
        jobs.mkdir()
        source, destination = work / 'in.plist', work / 'out.plist'
        original = {'LaunchDaemons': {
            'display': {'Label': 'com.apple.backboardd', 'EnvironmentVariables': {'KEEP': '1'}},
            'other': {'Label': 'com.apple.SpringBoard'}}}
        source.write_bytes(plistlib.dumps(original))
        runtime.merge_launchd_cache(source, jobs, destination, job_environment=env)
        merged = plistlib.loads(destination.read_bytes())
        original['LaunchDaemons']['display']['EnvironmentVariables'].update(env['com.apple.backboardd'])
        assert original == merged
    print('PASS 24B119 backboardd native canvas, retained existing variables and unaffected jobs')

if __name__ == '__main__':
    check()
