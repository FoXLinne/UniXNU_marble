"""Rotate only complete packages produced by marble. Keep hand-made files intact."""
from pathlib import Path

LIMIT = 8
IMAGE = 'marble_temporary_boot.img'
FILES = {IMAGE, 'kernel.macho', 'kernel.layout.json', 'temporary-boot.json',
         'runtime.gpuaddon', 'xnu-patches.list', 'kernel.log'}


def reserve_slot(root: Path):
    final = root / 'final'
    slots = [p for p in final.iterdir() if p.is_dir() and not p.is_symlink()]
    protected = {(root / key).resolve() for key in ('current', 'latest', 'last-boot')}
    count = len(slots) - LIMIT + 1
    if count <= 0:
        return
    available = [p for p in slots if p not in protected and
                 (p / IMAGE).is_file() and (p / 'temporary-boot.json').is_file() and
                 all(f.name in FILES and f.is_file() and not f.is_symlink() for f in p.iterdir())]
    if len(available) < count:
        raise SystemExit('候选已满，请检查 final 中的额外文件')
    for p in sorted(available, key=lambda d: (d / IMAGE).stat().st_mtime_ns)[:count]:
        print('移除旧候选', p.name)
        for name in FILES:
            (p / name).unlink(missing_ok=True)
        p.rmdir()
