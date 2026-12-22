"""Local paths and input validation for the marble 24B119 target."""
import hashlib
import json
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
WORKSPACE = DEVICE.parents[1]
DEFAULT_OUTPUT = WORKSPACE / 'outputs/UniXNU_marble/ios27_24B119'
PROFILE = DEVICE / 'profiles/os/ios-27.2-24B119'
STORAGE = DEVICE / 'profiles/marble-storage-22H384-240g.json'
INPUTS = DEFAULT_OUTPUT.parent / 'ios18-port/native-metal/inputs'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + '\n')


def storage():
    board = json.loads((INPUTS / 'board.json').read_text())
    spec = json.loads(STORAGE.read_text())
    if (board['storage_profile_sha256'] != digest(STORAGE)
            or board['data_logical_bytes'] != spec['data_logical_bytes']
            or board['data_uuid'].upper() != spec['data_volume_uuid'].upper()):
        raise ValueError('Data identity differs from the installed storage profile')
    return spec


SYSTEM_TARGETS = {'24B119': 'ios-27.2-24B119', '24C101': 'ios-27.3.1-24C101'}


def system_profile(build):
    return json.loads((PROFILE.parent / SYSTEM_TARGETS[build] / 'system-images.json').read_text())
