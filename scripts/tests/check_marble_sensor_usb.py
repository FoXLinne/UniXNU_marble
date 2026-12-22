"""MSN1 fixtures only. No hardware access."""
import struct
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_sensor_usb import snapshot
w=[0]*128
w[:4]=[0x314e534d,1,2,512]
w[20],w[23],w[31],w[36],w[42],w[47],w[48],w[50]=13,2,0x4001,1,0,15,15,4
w[96],w[116],w[118],w[119]=400,100,15,1
for i in range(4):
    w[52+4*i]=i+1
    w[68+i*7:75+i*7]=[2,10,2,((769 if i==3 else 1025)<<8)|(1 if i==2 else 3),1,42,3]
def frame():
    return struct.pack('<128I',*w)
last={}
w[72]=0xffffffff
samples=snapshot(frame(),last)['samples']
assert len(samples)==4 and samples[0]['values_milli'][0]==-1 and samples[3]['near']
assert samples[0]['ticks']==(2<<32)+10 and 'values_milli' not in samples[3]
assert not snapshot(frame(),last)['samples']
w[2]+=2
w[116]+=1
assert not snapshot(frame(),last)['samples']
for i in [112,114,125]:
    w[i]=1
    assert snapshot(frame(),{}).get('error')
    w[i]=0
for i,v in [(20,12),(23,3),(31,0xc001),(36,0),(48,0),(96,401),(118,0)]:
    old,w[i]=w[i],v
    assert not snapshot(frame(),{})['samples']
    w[i]=old
for raw in [b'',bytes(512),frame()[:8]+b'\x01'+frame()[9:]]:
    try: snapshot(raw,{})
    except ValueError: continue
    raise AssertionError('Bad header accepted')
print('PASS MSN1 snapshots, samples, UFS guard, stale and invalid frames')

assert 'rpc' not in snapshot(frame(),{})
w[126:128]=[0x81021703,0x8000043e]
rpc=snapshot(frame(),{})['rpc']
assert rpc['failed'] and rpc['legacy'] and rpc['phase']=='init' and rpc['bank']==2
assert rpc['session']==1 and rpc['dma_stage']==7 and rpc['hex_result']=='0x8000043e'
w[126:128]=[0x00022708,0x03020200]
rpc=snapshot(frame(),{})['rpc']
assert rpc['phase']=='request' and not rpc['failed'] and rpc['result']==0x03020200
print('PASS MSN1 FastRPC phase, failure and request diagnostics')

for trial,(pd,shift) in enumerate([(2,6),(2,8),(0,8),(0,6)]):
    w[126:128]=[0x00021702|(trial<<25),0]
    rpc=snapshot(frame(),{})['rpc']
    assert (rpc['pd'],rpc['slot_shift'])==(pd,shift) and rpc['prior_attach_retries']==trial
print('PASS decoded four SLPI attach variants')

for trial in range(4):
    for mask in range(8):
        w[126:128]=[0x40021702|(trial<<25)|(mask<<27),0]
        if mask>>trial:
            try: snapshot(frame(),{})
            except ValueError: continue
            raise AssertionError('accepted invalid retry history')
        assert snapshot(frame(),{})['rpc']['prior_attach_codes']==[
            '0x8000040e' if mask&(1<<i) else '0x80000600' for i in range(trial)]
print('PASS v12 attach history and invalid masks')

w[35]=0x531fff04
for trial in range(3):
    w[126:128]=[0x40021782|(trial<<25),0]
    row=snapshot(frame(),{})
    rpc=row['rpc']
    assert row['sensor_pd']==dict(state='up',detail=0x1fff)
    assert (rpc['phase'],rpc['pd'],rpc['slot_shift'],rpc['control_slot'],rpc['tgid'])==(
        'attach',2,6,int(trial==0),101 if trial==2 else 1)
print('PASS PD state and stock FastRPC fields')
w[126:128]=[0x00061749,0]
r=snapshot(frame(),{})['rpc']
assert r['pd']==0 and r['phase']=='capabilities' and r['capabilities']=={'status':'pending'}
w[35]=0x5407ff04
w[126:128]=[0x9a061742,0x8000040e]
r=snapshot(frame(),{})['rpc']
assert r['capabilities']==dict(status='ok',changed_words=255,nonzero_words=7)
assert r['failed'] and r['prior_attach_codes']==['0x8000040e'] and r['attach_offset']==2048
w[35]=0x54070104
try: snapshot(frame(),{})
except ValueError: pass
else: raise AssertionError('impossible count')
print('PASS capability diagnostics and count bounds')
w[35]=0x54048104
w[126:128]=[0x11061767,(3<<28)|(4<<14)|(1<<12)|7]
w[27]=0xabcd022a
r=snapshot(frame(),{})
assert r['rpc']['phase']=='listening' and not r['rpc']['failed'] and not r['rpc']['result']
assert r['reverse']==dict(calls=7,module='apps_std',method=4,status=0,apps_std_open=True,read_data=True,
                         served_bytes_saturated=554,last_name_tag='abcd')
print('PASS read-only listener telemetry')
w[104:112]=[0x3152534d,2,300,81000,31,31,0x12341f02,(3<<16)|800]
w[119]=8
v=snapshot(frame(),{})['registry_ram']
assert v['read']==81000 and v['calls']==800 and v['last_error']==dict(tag='1234',method=31,status=2)
w[119]=9
assert 'registry_ram' not in snapshot(frame(),{})
w[119]=8
w[104:112]=[0x3143534d,0x74736574,0,0,0,0,0,0]
w[20]=0xfffffff5
assert snapshot(frame(),{})['slpi_crash_prefix']=='test'
print('PASS RAM registry counters, service slot isolation and crash diagnostics')
