#!/usr/bin/env python3
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_camera_arc_result import decode

if not __debug__:
    raise RuntimeError('checks require assertions')
d = [0]*48
d[0], d[2] = 10, 1
d[6:10] = [5, 2]*2
d[10:14] = [0x10100]*4
d[15:22] = [192, 64, 0x80000005, 1, 0x4444003e, 0x8000, 0x8407]
d[24:33] = [0, 16, 48, 64, 128, 192, 256, 320, 384]
d[34:40] = [0, 48, 64, 128, 192, 256]
assert decode(d)['pll_verified']
for bad in (2, 4, 6, 8, 10, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 29, 36):
    row = d.copy()
    row[bad] ^= 0x10000 if bad == 10 else 1
    try:
        decode(row)
    except ValueError:
        continue
    raise AssertionError(bad)
for stage in range(1,10):
    d[0] = stage
    assert not decode(d)['pll_verified']
print('PASS ARC reports require repeat reads, voltage table, proper lock and restoration')

trial = [0]*64
trial[0:3] = [10,0x20700,1]
trial[6:10] = [0,1]*2
trial[10:14] = [0x10101]*4
trial[16:22] = [64,0x80000005,1,0x4444003e,0x8000,0x8407]
trial[24:33] = [0,16,192,224,256,320,384,416,448]
trial[34:40] = [0,64,128,192,256,384]
trial[40:50] = [3,0,0x10101,2,1,2,0,0,0x10101,1]
trial[54] = 5
assert decode(trial)['temporary_mxc_verified'] and decode(trial)['pll_verified']
for i in (1,26,35,40,41,42,43,44,45,46,47,48,49,54):
    bad = trial.copy()
    bad[i] ^= 0x10000 if i in (42,48) else 1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
print('PASS MXC acquisition and release require verified independent readbacks')
