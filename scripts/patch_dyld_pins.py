#!/usr/bin/env python3
"""Patch kernel ABI marble_dyld_tables in kernel.fileset.macho with system pins."""
import hashlib
import json
import mmap
from pathlib import Path
import struct
import subprocess
import sys

SCRIPTS = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPTS.parent / 'shared/sources/XnuPrelink'))
from kc_image import Image

# Verified from kernel ABI kernel.macho symbols and disassembly of _marble_dyld_pin.
PIN_FUNC_VA = 0xfffffff00a6cb1e4
OLD_TABLE_VA = 0xfffffff007186bbc
NEW_TABLE_VA = 0xfffffff0072d7000  # 4096-byte zero slack at tail of com.apple.kernel __TEXT
OLD_COUNT = 42
ENTRY_SIZE = 52  # 20-byte cdhash + 32-byte table digest
MAX_ENTRIES = 4096 // ENTRY_SIZE  # 78

from target import DYLD_CACHE as SYSTEM


def _va_to_off(kern, va):
    for seg in kern.segments:
        if seg['va'] <= va < seg['va'] + seg['size']:
            return seg['fileoff'] + (va - seg['va'])
    raise ValueError(f'VA {va:#x} not found in kernel segments')


def _assemble(asm_text, pc):
    r = subprocess.run(
        ['/opt/homebrew/opt/llvm/bin/llvm-mc', '-filetype=obj', '-triple=arm64e-apple-darwin'],
        input=asm_text, text=True, capture_output=True, check=True,
    )
    obj = r.stdout.encode('latin1') if isinstance(r.stdout, str) else r.stdout
    return obj


def _encode_adrp(rd, pc, target):
    imm = ((target >> 12) - (pc >> 12))
    if not -(1 << 20) <= imm < (1 << 20):
        raise ValueError(f'adrp out of range: {pc:#x} -> {target:#x}')
    imm &= (1 << 21) - 1
    immlo = imm & 3
    immhi = imm >> 2
    return 0x90000000 | (immlo << 29) | (immhi << 5) | rd


def _encode_add_imm(rd, rn, imm12):
    if not 0 <= imm12 < 4096:
        raise ValueError(f'add imm out of range: {imm12}')
    return 0x91000000 | (imm12 << 10) | (rn << 5) | rd


def _encode_movz_w(rd, imm16):
    return 0x52800000 | (imm16 << 5) | rd


def compute_pins(cache_json=None):
    if cache_json and Path(cache_json).is_file():
        rows = json.loads(Path(cache_json).read_text())
        if len(rows) >= 40:
            return [(name, bytes.fromhex(c), bytes.fromhex(t)) for name, c, t in rows]
    from dyld_pages import digests
    files = sorted(
        p for p in SYSTEM.glob('dyld_shared_cache_arm64e*')
        if p.suffix not in ('.atlas', '.map') and p.stat().st_size >= 1 << 20
    )
    if not files:
        raise ValueError('Mount system SystemOS read-only before generating dyld pins')
    rows = []
    for path in files:
        cdh, tbl = digests(path)
        rows.append((path.name, cdh, tbl))
    if cache_json:
        Path(cache_json).write_text(
            json.dumps([(n, c.hex(), t.hex()) for n, c, t in rows], indent=2) + '\n'
        )
    return rows


def patch_dyld_pins(fileset_path, cache_json=None):
    fileset_path = Path(fileset_path)
    data = bytearray(fileset_path.read_bytes())
    col = Image(data)
    kern = Image(col.data, col.entries['com.apple.kernel'][1])

    fn_off = _va_to_off(kern, PIN_FUNC_VA)
    tbl_off = _va_to_off(kern, NEW_TABLE_VA)

    # Instruction offsets inside _marble_dyld_pin:
    # +0x3c: mov w22, #42
    # +0x44: adrp x24, OLD_TABLE_VA@PAGE
    # +0x48: add  x24, x24, OLD_TABLE_VA@PAGEOFF
    mov_off = fn_off + 0x3c
    adrp_off = fn_off + 0x44
    add_off = fn_off + 0x48

    expected_adrp = _encode_adrp(24, PIN_FUNC_VA + 0x44, OLD_TABLE_VA)
    expected_add = _encode_add_imm(24, 24, OLD_TABLE_VA & 0xfff)
    expected_mov = _encode_movz_w(22, OLD_COUNT)

    cur_mov, _, cur_adrp, cur_add = struct.unpack_from('<4I', data, mov_off)
    if cur_adrp == _encode_adrp(24, PIN_FUNC_VA + 0x44, NEW_TABLE_VA) and cur_add == _encode_add_imm(24, 24, NEW_TABLE_VA & 0xfff):
        return {'already_patched': True, 'count': cur_mov >> 5 & 0xffff, 'table_va': hex(NEW_TABLE_VA)}

    if (cur_mov, cur_adrp, cur_add) != (expected_mov, expected_adrp, expected_add):
        raise ValueError(
            f'Unexpected _marble_dyld_pin instructions: '
            f'mov={cur_mov:#x} (exp {expected_mov:#x}), '
            f'adrp={cur_adrp:#x} (exp {expected_adrp:#x}), '
            f'add={cur_add:#x} (exp {expected_add:#x})'
        )

    rows = compute_pins(cache_json)
    if not 1 <= len(rows) <= MAX_ENTRIES:
        raise ValueError(f'system dyld pin count {len(rows)} exceeds slack capacity {MAX_ENTRIES}')

    blob = b''.join(cdh + tbl for _, cdh, tbl in rows)
    table_va = NEW_TABLE_VA
    if any(data[tbl_off:tbl_off + len(blob)]):
        text_seg = next(s for s in kern.segments if s['name'] == '__TEXT')
        found = None
        for off in range(text_seg['fileoff'] + text_seg['filesize'] - 4096, text_seg['fileoff'], -4096):
            if not any(data[off:off + len(blob)]):
                found = off
                break
        if found is None:
            raise ValueError(f'No zero-filled slack page in __TEXT for {len(blob)} bytes')
        tbl_off = found
        table_va = text_seg['va'] + (found - text_seg['fileoff'])

    data[tbl_off:tbl_off + len(blob)] = blob
    struct.pack_into('<I', data, mov_off, _encode_movz_w(22, len(rows)))
    struct.pack_into('<I', data, adrp_off, _encode_adrp(24, PIN_FUNC_VA + 0x44, table_va))
    struct.pack_into('<I', data, add_off, _encode_add_imm(24, 24, table_va & 0xfff))

    fileset_path.write_bytes(data)
    return {
        'already_patched': False,
        'count': len(rows),
        'table_va': hex(table_va),
        'bytes': len(blob),
        'sha256': hashlib.sha256(data).hexdigest(),
    }


if __name__ == '__main__':
    print(json.dumps(patch_dyld_pins(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None), indent=2))
