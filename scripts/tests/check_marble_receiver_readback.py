#!/usr/bin/env python3
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_receiver_readback import decode_clock, pairs

power = [0]*64
power[32:34] = [12, 0]
power[38:45] = [736, 1, 6, 201, 0, 78644800, 736]
power[45:51] = [0x43524301, 0x80000005, 1, 0x4444003e, 0x8000, 0x8407]
power[62:] = [0x80000000, power[46]]
assert decode_clock(power)['odd_400_ready']
for index in [33, 40, 44, 45, 46, 62, 63]:
    p = power.copy()
    p[index] ^= 1
    try:
        decode_clock(p)
    except ValueError:
        continue
    raise AssertionError(index)
for index, mask in [(47, 1), (48, 1), (49, 1), (50, 4), (50, 0x4000)]:
    p = power.copy()
    p[index] ^= mask
    assert not decode_clock(p)['odd_400_ready']
group = [2, 6, 1, 2, 3, 4, 2, 1536000]
assert pairs(group*6)['off']['prime']['above_floor'] == 2
for index in (1, 2, 3, 4, 5, 6, 7):
    data = group*6
    data[index] = 0 if index != 6 else 4
    try:
        pairs(data)
    except ValueError:
        continue
    raise AssertionError(index)
print('PASS receiver clock and paired EPSS readback, invalid data and inconsistent snapshots')
