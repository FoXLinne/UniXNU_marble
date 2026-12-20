#!/usr/bin/env python3
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_epss_observer import decode
if not __debug__:
    raise RuntimeError('assertions required')
def row(n,ctrl,before,after,pd):
    return dict(marble_thermal_info=[2,n],marble_epss_observer=[ctrl,before,after,pd,1,2,3,41]*3)
samples=[row(1,1,4,4,4),row(1,1,5,5,5),row(2,0,5,6,5),row(3,0,0,0,1)]
s=decode(samples)
assert s['prime']['stable']==2 and s['prime']['pdmem_different']==1
assert s['prime']['peer_rows']==[] and s['performance']['peer_rows']==[[1,2]]
assert s['efficiency']['request_pdmem_state_khz']==[[4,4,787200],[0,1,787200]]
for bad in [row(4,0,3,5,4),row(5,0xffffffff,0,0,0),row(6,1,50,50,50)]:
    try:
        decode([bad])
    except ValueError:
        continue
    raise AssertionError(bad)
print('PASS EPSS domain count, duplicate, changing votes, invalid and per-core samples')
