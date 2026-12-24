"""One board, one installed system and one development image."""
import hashlib
import json
import os
from pathlib import Path
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
WORKSPACE = DEVICE.parents[1]
ROOT = Path(os.environ.get('MARBLE_OUTPUT', WORKSPACE / 'outputs/UniXNU_marble'))
INPUTS = ROOT / 'inputs'
BUILD = ROOT / 'build'
OUTPUT = ROOT / 'development'
SDK = INPUTS / 'sdk'
PROFILE = DEVICE / 'profiles/os/kernel'
STORAGE = DEVICE / 'profiles/storage.json'
SYSTEM = json.loads((DEVICE / 'profiles/system.json').read_text())
KERNEL = tomllib.loads((PROFILE / 'profile.toml').read_text())
DEPLOYMENT_TARGET = KERNEL['ipsw']['version']
IOS_TARGET = 'arm64e-apple-ios' + DEPLOYMENT_TARGET
OS_VOLUME = INPUTS / 'system/os'
DYLD_CACHE = INPUTS / 'system/cryptex/System/Library/Caches/com.apple.dyld'
IMAGE = 'marble.img'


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
