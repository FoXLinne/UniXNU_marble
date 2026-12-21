#!/usr/bin/env python3
"""Compare the Marble AOP BCM table and a completed read-only receiver survey."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
from marble_camera_arc_result import run as check_receiver

SHA='9b0f0655e9a5d0e4f73e614e690f5a007a50d2f294ae7d8cfe7b5e7c1f907f65'
SPEC={'MM0':(0x50030,2350000,64,4),'MM1':(0x50034,2350000,64,4),
      'CN0':(0x50038,140000,4,5),'SH0':(0x50004,4200000,64,1),
      'MC0':(0x50000,3200000,16,0),'ACV':(0x50058,1,0,11)}
DONE=0x42434d01


def stock(data):
    if hashlib.sha256(data).hexdigest()!=SHA:
        raise ValueError('unrecognized AOP release')
    table={}
    for i in range(29):
        name,_,_,addr,n,offset=struct.unpack_from('<8sIIIHH',data,0x1cb14+24*i)
        unit,width,vcd,pad=struct.unpack_from('<IHBB',data,0x1ca2c+offset)
        key=name.rstrip(b'\0').decode('ascii')
        if n!=8 or offset!=i*8 or pad or key in table:
            raise ValueError('unexpected AOP auxiliary layout')
        table[key]=(addr,unit,width,vcd)
    if any(table.get(k)!=values for k,values in SPEC.items()):
        raise ValueError('unexpected camera path')
    return dict(sha256=SHA,resources={k:table[k] for k in SPEC})


def decode(d):
    if len(d)!=80 or any(type(x)!=int or not 0<=x<=0xffffffff for x in d):
        raise ValueError('missing or malformed BCM observation')
    stage,seen,matched,n,error,index=d[:6]
    if stage not in (0,1,2,3,DONE) or (seen|matched)>63 or matched&~seen or n>12:
        raise ValueError('BCM header')
    if stage in (2,3,DONE) and matched!=63:
        raise ValueError('partial descriptors')
    if stage==DONE and (n!=12 or error or index):
        raise ValueError('torn response')
    if stage in (0,1,2) and any((n,error,index)):
        raise ValueError('unexpected command')
    if stage==3 and (not 1<=error<=7 or n>=12 or index!=(n+1 if n<6 else 12-n)):
        raise ValueError('incomplete read sequence')
    resources={}
    for i,(key,expected) in enumerate(SPEC.items()):
        addr,unit,wv,x,sx,y,sy=d[6+7*i:13+7*i]
        actual=(addr,unit,wv&65535,wv>>16)
        if bool(matched&(1<<i))!=(actual==expected):
            raise ValueError('inconsistent descriptor '+key)
        values=[]
        for step,raw,status in ((i,x,sx),(11-i,y,sy)):
            if step<n:
                if status==0xffffffff or status&0x10100!=0x10100:
                    raise ValueError('missing completion '+key)
                values.append(hex(raw))
            elif step>n or not error:
                if raw or status:
                    raise ValueError('unexpected reply '+key)
        resources[key]=dict(address=hex(addr),unit=unit,width=actual[2],vcd=actual[3],
                            replies=values,status=[hex(sx),hex(sy)])
    cfg,mask=d[48:50]
    ncpt=cfg>>27
    if mask>127 or mask&(mask+1) or (mask and (not 1<=ncpt<=16 or (cfg>>12)&63<7)):
        raise ValueError('invalid TCS configuration')
    banks=[]
    for t in range(7):
        if not mask&(1<<t):
            break
        enabled,hits,duplicates,residue=d[52+4*t:56+4*t]
        if (enabled>>ncpt or hits>63 or duplicates&~hits or
                residue+bin(enabled).count('1')>ncpt or
                bin(hits).count('1')+bin(duplicates).count('1')>bin(enabled).count('1')):
            raise ValueError('TCS snapshot does not fit bank')
        names=lambda bits:[k for i,k in enumerate(SPEC) if bits&(1<<i)]
        banks.append(dict(tcs=t,kind='active' if t<3 else 'sleep' if t<5 else 'wake',
                          enabled=hex(enabled),matches=names(hits),duplicates=names(duplicates),
                          inactive_matches=residue))
    stable=stage==DONE and all(v['replies'][0]==v['replies'][1] and
                                v['replies'][0]!='0xffffffff' for v in resources.values())
    return dict(stage=hex(stage),seen=hex(seen),matched=hex(matched),completed_reads=n,
                error=error,failed_resource=list(SPEC)[index-1] if index else None,
                resources=resources,stable_replies=stable,drv_config=hex(cfg),
                full_bank_scan=mask==127,banks=banks,bcm_writes=False,
                resource_ownership_established=False)


def run(path):
    receiver=check_receiver(path)
    if not receiver.get('gcc_axi',{}).get('requests_verified'):
        raise ValueError('receiver not restored')
    samples=[]
    with (path/'system-sample.jsonl').open('rb') as f:
        for line in f:
            if not line.endswith(b'\n'):
                continue
            r=json.loads(line)
            if r['marble_camera_power'][39] and r['marble_receiver_probe'][168]:
                samples.append(r['marble_camera_bcm'])
    if len(samples)<2 or any(row!=samples[0] for row in samples):
        raise ValueError('missing repeated snapshot or snapshot changed')
    return dict(image_sha256=receiver['image_sha256'],host_samples=len(samples),**decode(samples[0]))


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    group=ap.add_mutually_exclusive_group(required=True)
    group.add_argument('--aop',type=Path)
    group.add_argument('--run',type=Path)
    args=ap.parse_args()
    print(json.dumps(stock(args.aop.read_bytes()) if args.aop else run(args.run),indent=2))
