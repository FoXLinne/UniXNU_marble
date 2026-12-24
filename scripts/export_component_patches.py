#!/usr/bin/env python3
"""Export or verify source overlays against the Git revisions in source_origins.json."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / 'patches/components'
SUFFIXES = set('.c .cc .cpp .h .hpp .mm .m .py .rs .inc .sh .inl .s .inf .dec .dsc .fdf .json .toml .mk .def .asm .cmake .license .txt .list .y .l .xml'.split())


def git(repo, *args, data=None, env=None):
    return subprocess.run(['git', '-C', repo, *args], check=True, input=data,
                          stdout=subprocess.PIPE, env=env).stdout


def staged_files(local):
    # Use the staged tree so untracked device files and downloaded dependencies stay local.
    entries = []
    for row in git(ROOT, 'ls-files', '-s', '-z', '--', local).split(b'\0'):
        if not row:
            continue
        meta, path = row.split(b'\t', 1)
        mode, oid, stage = meta.split()
        path = Path(os.fsdecode(path)).relative_to(local)
        if path.suffix.lower() not in SUFFIXES and path.name not in ('Makefile', 'CMakeLists.txt'):
            continue
        if stage != b'0' or mode not in (b'100644', b'100755'):
            raise ValueError(path)
        entries.append(mode + b' ' + oid + b'\t' + os.fsencode(path) + b'\0')
    if not entries:
        raise ValueError(local)
    return b''.join(entries)


def export(source):
    name = source['name']
    rev = source['upstream_commit']
    url = source['upstream_url']
    local = source['local']
    entries = staged_files(local)
    with tempfile.TemporaryDirectory() as temp:
        git(temp, 'init', '-q')
        git(temp, 'fetch', '--quiet', '--depth=1', url, rev)
        env = dict(os.environ, GIT_ALTERNATE_OBJECT_DIRECTORIES=os.fsdecode(
            git(ROOT, 'rev-parse', '--path-format=absolute', '--git-path', 'objects').strip()))
        git(temp, 'read-tree', rev)
        git(temp, 'update-index', '-z', '--index-info', data=entries, env=env)
        target = git(temp, 'write-tree', env=env)
        patch = git(temp, 'diff', '--no-renames', '--full-index', '--binary',
                    '--no-ext-diff', '--no-textconv', rev, target.strip(), env=env)
        git(temp, 'read-tree', rev)
        if patch:
            git(temp, 'apply', '--cached', '--whitespace=nowarn', '-', data=patch)
        if git(temp, 'write-tree') != target:
            raise ValueError(f'{name}: patch verification failed')
    print(name, rev[:10], patch.count(b'diff --git '), flush=True)
    return name, patch, dict(url=url, base=rev, source=local, files=entries.count(b'\0'),
                             index_sha256=hashlib.sha256(entries).hexdigest(),
                             sha256=hashlib.sha256(patch).hexdigest() if patch else None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--write', action='store_true', help='update the patches after verification')
    args = parser.parse_args()
    sources = json.loads(git(ROOT, 'show', ':source_origins.json'))['sources']
    selected = [s for s in sources if s['local'].startswith('shared/sources/')]
    with ThreadPoolExecutor(max_workers=3) as pool:
        results = list(pool.map(export, sorted(selected, key=lambda s: s['name'])))
    manifest = {name: record for name, _, record in results}
    files = {name + '.patch': patch for name, patch, _ in results if patch}
    files['manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    if args.write:
        OUTPUT.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        path = OUTPUT / name
        if args.write:
            path.write_bytes(data)
        elif path.read_bytes() != data:
            raise SystemExit(f'Regenerate {name}')
    for path in OUTPUT.glob('*.patch'):
        if path.name not in files:
            raise SystemExit(f'Review obsolete patch: {path}')


if __name__ == '__main__':
    main()
