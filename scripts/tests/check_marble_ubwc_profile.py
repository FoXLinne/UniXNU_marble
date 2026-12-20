#!/usr/bin/env python3
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_ubwc_profile import profile

if not __debug__:
    raise RuntimeError('assertions required')
dt = (Path(__file__).resolve().parents[2]/'firmware/inputs/marble_live.dts').read_text()
r = profile(dt)
assert r['highest_bank_bit']==16 and r['static_if_v4']=='0x103e'
assert not any(r[k] for k in ('decoder_measured','producer_verified','scanout_enabled'))
old = 'ddr_device_type = <0x08>'
assert profile(dt.replace(old, 'ddr_device_type = <7>'))['highest_bank_bit']==15
for original, value in [(old, 'ddr_device_type = <9>'), (old, ''), (old, old+';\n'+old),
                        ('0x08 0x03 0x07 0x02', '8 3 7'), ('0x08 0x03 0x07 0x02','8 3 0 2'),
                        ('0x08 0x03 0x07 0x02', '8 3 8 2'),
                        ('sde-ubwc-version = <0x400>', 'sde-ubwc-version = <0x300>')]:
    try:
        profile(dt.replace(original,value))
    except ValueError:
        continue
    raise AssertionError(value)
print('PASS Marble DDR selection, ambiguous and missing data, unsupported versions, offline only')

from marble_ubwc_readback import decode
for ver,ctrl in [(0x40000001,2), (0x40030001,3), (0x30000001,None)]:
    raw = [0]*55+[0x55425701]+[ver,0x103e,ctrl or 2,1]*2
    result = decode(raw)
    assert result['matches_marble_stock']==(ctrl is not None)
    assert not result['compressed_scanout_verified']
    raw[58] = raw[62] = 0
    assert not decode(raw)['matches_marble_stock']
    for i in range(55,64):
        bad = raw.copy()
        bad[i] ^= 1
        try:
            decode(bad)
        except ValueError:
            continue
        raise AssertionError(i)
print('PASS decoder-specific SDE register comparisons and inconsistent reads')
