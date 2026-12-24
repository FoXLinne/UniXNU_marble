#!/usr/bin/env python3
"""Bind the pinned kernel ABI IOSurface cleanup budget to its continuous clock."""
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SITE = 0xfffffff009bf59e4
ORIGINAL_CALLEE = 0xfffffff009c0d534
SYMBOL = '_native_marble_iosurface_cleanup_deadline'


def patch_surface_clock(path):
    sys.path.insert(0, str(REPO / 'shared/sources/XnuPrelink'))
    from kc_image import Image
    path = Path(path)
    raw = bytearray(path.read_bytes())
    collection = Image(raw)
    kernel = Image(raw, collection.entries['com.apple.kernel'][1])
    surface = Image(raw, collection.entries['com.apple.iokit.IOSurface'][1])
    names = {name: address for address, names in kernel.symbols().items() for name in names}
    target = names[SYMBOL]
    at = surface.offset(SITE, 4)
    original, = struct.unpack_from('<I', raw, at)
    expected = 0x94000000 | (((ORIGINAL_CALLEE - SITE) // 4) & 0x3ffffff)
    if original != expected:
        raise ValueError('kernel ABI IOSurface cleanup deadline instruction differs')
    if surface.read(SITE - 16, 16) != bytes.fromhex('e2030091a00f805201488852e101a072'):
        raise ValueError('kernel ABI IOSurface 125ms cleanup budget differs')
    delta = target - SITE
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError('IOSurface cleanup clock adapter exceeds branch range')
    patched = 0x94000000 | ((delta // 4) & 0x3ffffff)
    struct.pack_into('<I', raw, at, patched)
    path.write_bytes(raw)
    return dict(site=hex(SITE), original_callee=hex(ORIGINAL_CALLEE),
                native_symbol=SYMBOL, target=hex(target),
                original_instruction=hex(original), patched_instruction=hex(patched),
                budget_ms=125, clock='mach_continuous_time')
