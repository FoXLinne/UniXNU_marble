from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_camera_bcm import decode,SPEC,DONE,stock
if not __debug__:
    raise RuntimeError('assertions required')
d=[DONE,63,63,12,0,0]
for addr,unit,w,vcd in SPEC.values():
    d.extend([addr,unit,w|(vcd<<16),0,0x10101,0,0x10101])
d.extend([(16<<27)|(7<<12),127,0,0]+[3,1,1,0]*7)
result=decode(d)
assert result['full_bank_scan'] and result['stable_replies']
assert result['banks'][6]['duplicates']==['MM0'] and not result['resource_ownership_established']
for i in (0,1,2,3,4,5,6,7,8,10,12,48,49,52,53,54,55):
    t=d.copy();t[i]=0xffffffff
    try:
        decode(t)
    except ValueError:
        continue
    raise AssertionError(i)
t=d.copy();t[9]=42
assert not decode(t)['stable_replies']
for n in range(12):
    t=d.copy();t[:6]=[3,63,63,n,5,n+1 if n<6 else 12-n]
    for j in range(n,12):
        start=9+7*(j if j<6 else 11-j)+(2 if j>=6 else 0)
        t[start:start+2]=[0,0x100 if j==n else 0]
    r=decode(t)
    assert not r['stable_replies'] and r['failed_resource']==list(SPEC)[t[5]-1]
try:
    stock(b'wrong release')
except ValueError:
    pass
else:
    raise AssertionError('unrecognized AOP')
print('PASS BCM metadata, failures at all read positions, status bits, slot masks and changing replies')
