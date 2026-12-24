#!/usr/bin/env python3
"""Translate system 0x830-byte SwapEnd payloads to kernel ABI's 0x6e0 layout."""
import struct
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]

DISPATCH_ENTRY_VA = 0xfffffff00802a698
SIZE_OFFSET = 12
SIZE_KERNEL = 0x6e0
SIZE_SYSTEM = 0x830
ENTITLEMENT_LDRB_VA = 0xfffffff009a67260
ENTITLEMENT_KERNEL = 0x3f2
ENTITLEMENT_SYSTEM = 0x452
TAIL_BRANCH_VA = 0xfffffff009a672a4
SWAP_END_VA = 0xfffffff009a655c4
STUB_VA = 0xfffffff00abc4900

# (dst_24b_offset, src_24c_offset, length)
SLICES = (
    (0x000, 0x000, 0x078),  # header / flags / event signal
    (0x098, 0x0d8, 0x224),  # ICC, layer surfaces/rects/masks/dims/options (+0x40)
    (0x2cd, 0x32d, 0x27b),  # subtitle, color matrix, brightness, params (+0x60)
    (0x608, 0x708, 0x024),  # secureLayer, postBlendLayer (+0x100)
    (0x6b8, 0x808, 0x028),  # LFC timestamps, LPR metadata (+0x150)
)


def _branch(opcode, source, target):
    delta = target - source
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError(f'Branch out of range: {source:#x} -> {target:#x}')
    return opcode | ((delta // 4) & 0x3ffffff)


def _emit_stub():
    lines = [
        '.text',
        '.p2align 2',
        'stub:',
        '  hint #34',             # bti c
        '  pacibsp',
        '  cbz x1, call_orig',
        f'  cmp w2, #{SIZE_SYSTEM}',
        '  b.ne call_orig',
        '  stp x29, x30, [sp, #-16]!',
        '  mov x29, sp',
        '  sub sp, sp, #0x6e0',
        '  mov x9, sp',
        f'  mov w10, #{SIZE_KERNEL // 8}',
        'zero_loop:',
        '  str xzr, [x9], #8',
        '  subs w10, w10, #1',
        '  b.ne zero_loop',
    ]
    for idx, (dst, src, length) in enumerate(SLICES):
        lines += [
            f'  add x3, sp, #{dst}',
            f'  add x4, x1, #{src}',
            f'  mov w5, #{length}',
            f'copy_{idx}:',
            '  ldrb w6, [x4], #1',
            '  strb w6, [x3], #1',
            '  subs w5, w5, #1',
            f'  b.ne copy_{idx}',
        ]
    # Placeholders patched with exact PC-relative offsets below.
    lines += [
        '  mov x1, sp',
        f'  mov w2, #{SIZE_KERNEL}',
        'bl_target:',
        '  nop',
        '  add sp, sp, #0x6e0',
        '  ldp x29, x30, [sp], #16',
        '  retab',
        'call_orig:',
        '  autibsp',
        'b_target:',
        '  nop',
    ]
    import tempfile
    with tempfile.TemporaryDirectory() as td:
        obj = Path(td) / 'stub.o'
        subprocess.run(
            ['/opt/homebrew/opt/llvm/bin/llvm-mc', '-triple=arm64e-apple-darwin', '-filetype=obj', '-o', str(obj)],
            input='\n'.join(lines) + '\n',
            text=True,
            capture_output=True,
            check=True,
        )
        raw_obj = obj.read_bytes()
        syms = subprocess.check_output(['/opt/homebrew/opt/llvm/bin/llvm-nm', '-n', str(obj)], text=True)
    # Extract __TEXT,__text directly from the Mach-O 64 relocatable object.
    ncmds, _ = struct.unpack_from('<II', raw_obj, 16)
    pos = 32
    text = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', raw_obj, pos)
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects, = struct.unpack_from('<I', raw_obj, pos + 64)
            spos = pos + 72
            for _ in range(nsects):
                sname = raw_obj[spos:spos + 16].split(b'\0', 1)[0]
                segname = raw_obj[spos + 16:spos + 32].split(b'\0', 1)[0]
                if segname == b'__TEXT' and sname == b'__text':
                    _, ssize, soff = struct.unpack_from('<QQI', raw_obj, spos + 32)
                    text = bytearray(raw_obj[soff:soff + ssize])
                    break
                spos += 80
        pos += cmdsize
    if text is None:
        raise ValueError('Missing __TEXT,__text in assembled SwapEnd stub')
    code = text
    offsets = {}
    for line in syms.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] in ('bl_target', 'b_target'):
            offsets[parts[2]] = int(parts[0], 16)
    bl_off = offsets.get('bl_target')
    b_off = offsets.get('b_target')
    if bl_off is None or b_off is None:
        raise ValueError(f'Failed to locate branch placeholders in SwapEnd stub: {offsets}')
    struct.pack_into('<I', code, bl_off, _branch(0x94000000, STUB_VA + bl_off, SWAP_END_VA))
    struct.pack_into('<I', code, b_off, _branch(0x14000000, STUB_VA + b_off, SWAP_END_VA))
    return bytes(code)


def patch_swap_end(path):
    sys.path.insert(0, str(REPO / 'shared/sources/XnuPrelink'))
    from kc_image import Image
    path = Path(path)
    raw = bytearray(path.read_bytes())
    collection = Image(raw)
    kernel = Image(raw, collection.entries['com.apple.kernel'][1])
    iomfb = Image(raw, collection.entries['com.apple.iokit.IOMobileGraphicsFamily'][1])

    size_off = iomfb.offset(DISPATCH_ENTRY_VA + SIZE_OFFSET, 4)
    ldrb_off = iomfb.offset(ENTITLEMENT_LDRB_VA, 4)
    tail_off = iomfb.offset(TAIL_BRANCH_VA, 4)

    expected_ldrb = 0x39400000 | (ENTITLEMENT_KERNEL << 10) | (19 << 5) | 8
    patched_ldrb = 0x39400000 | (ENTITLEMENT_SYSTEM << 10) | (19 << 5) | 8
    expected_tail = _branch(0x14000000, TAIL_BRANCH_VA, SWAP_END_VA)
    patched_tail = _branch(0x14000000, TAIL_BRANCH_VA, STUB_VA)

    stub = _emit_stub()
    stub_off = kernel.offset(STUB_VA, len(stub))

    cur_size, = struct.unpack_from('<I', raw, size_off)
    cur_ldrb, = struct.unpack_from('<I', raw, ldrb_off)
    cur_tail, = struct.unpack_from('<I', raw, tail_off)

    if cur_size == SIZE_SYSTEM and cur_ldrb == patched_ldrb and cur_tail == patched_tail and raw[stub_off:stub_off + len(stub)] == stub:
        return dict(already_patched=True, stub_va=hex(STUB_VA), stub_bytes=len(stub))

    if cur_size != SIZE_KERNEL:
        raise ValueError(f'Unexpected SwapEnd dispatch input size: {cur_size:#x}')
    if cur_ldrb != expected_ldrb:
        raise ValueError(f'Unexpected SwapEnd entitlement load: {cur_ldrb:#x}')
    if cur_tail != expected_tail:
        raise ValueError(f'Unexpected SwapEnd tail branch: {cur_tail:#x}')
    if any(raw[stub_off:stub_off + len(stub)]):
        raise ValueError('Kernel __TEXT_EXEC cave is not zero-filled')

    raw[stub_off:stub_off + len(stub)] = stub
    struct.pack_into('<I', raw, size_off, SIZE_SYSTEM)
    struct.pack_into('<I', raw, ldrb_off, patched_ldrb)
    struct.pack_into('<I', raw, tail_off, patched_tail)
    path.write_bytes(raw)
    return dict(
        dispatch_entry_va=hex(DISPATCH_ENTRY_VA),
        input_size=f'{SIZE_KERNEL:#x}->{SIZE_SYSTEM:#x}',
        entitlement_offset=f'{ENTITLEMENT_KERNEL:#x}->{ENTITLEMENT_SYSTEM:#x}',
        stub_va=hex(STUB_VA),
        stub_bytes=len(stub),
        slices=len(SLICES),
    )


if __name__ == '__main__':
    print(patch_swap_end(sys.argv[1]))
