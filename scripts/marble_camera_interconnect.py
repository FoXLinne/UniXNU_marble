#!/usr/bin/env python3
"""Resolve the Marble IFE Lite write path from the stock camera DTS and NoC ELF."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
from tempfile import TemporaryDirectory

NOC='29be07aa7902c7eb107b16689875972895cfb0d6b9188257c94b7343e5dc6a39'
GCC='2610b7de8467265b088088b4ae983334c23def8eba35728097267938d6a78507'


def module(path,digest):
    if hashlib.sha256(path.read_bytes()).hexdigest()!=digest:
        raise ValueError('module does not match the stock Marble build')
    nm=subprocess.check_output(['llvm-nm','-S',path],text=True)
    symbols={name:(int(off,16),int(size,16)) for off,size,name in
             re.findall(r'^([0-9a-f]+) ([0-9a-f]+) d (\w+)$',nm,re.M)}
    rel=subprocess.check_output(['llvm-readelf','-r',path],text=True)
    with TemporaryDirectory() as tmp:
        data=Path(tmp)/'data'
        subprocess.run(['llvm-objcopy','--dump-section','.data='+str(data),path,
                        Path(tmp)/'copy'],check=True)
        return data.read_bytes(),symbols,rel


def check_tree(text):
    # The full decompiled Marble board tree has unique node names. Check
    # parent links within their own blocks, including the embedded MNOC port.
    def block(name):
        token='node-name = "'+name+'";'
        if text.count(token)!=1:
            raise ValueError('missing or ambiguous '+name)
        i=text.index(token)
        first=text.rindex('{',0,i)
        j=text.index('};',i)
        return text[first:j]
    def one(name,*properties):
        body=block(name)
        if any(prop not in body for prop in properties):
            raise ValueError('stock path changed at '+name)
    for i in range(3,8):
        one(f'ife{i}-rdi-stats-pixel-raw-wr','parent-node = <0x46e>;',f'client-name = "ife{i}";')
    one('level1-ifelite','phandle = <0x46e>;','parent-node = <0x465>;')
    one('level2-rt0-wr','phandle = <0x465>;','parent-node = <0x462>;')
    one('level3-rt0-rd-wr-sum','phandle = <0x462>;','interconnect-names = "cam_hf_0";',
        'interconnects = <0x343 0x10 0x48 0x200>;')


def inspect(noc,gcc,dts):
    check_tree(dts.read_text())
    data,names,rel=module(noc,NOC)
    refs={int(k,16):int(v,16) for k,v in re.findall(
        r'^([a-f0-9]+) +\w+ R_AARCH64_ABS64 +0+ \.data \+ ([0-9a-f]+)$',rel,re.M)}
    path=[]
    for name in ['qnm_camnoc_hf','qns_mem_noc_hf','qnm_mnoc_hf','qns_llcc','llcc_mc','ebi']:
        at,size=names[name]
        nid,n,ch,width=struct.unpack_from('<4H',data,at+0x108)
        if size!=0x180 or n!=int(name!='ebi') or not ch or not width:
            raise ValueError('unexpected node '+name)
        if path and path[-1]['next']!=nid:
            raise ValueError('broken link into '+name)
        bcms=[]
        for bcm,(start,length) in names.items():
            if not bcm.startswith('bcm_') or length<0x90:
                continue
            count,=struct.unpack_from('<I',data,start+0x88)
            if length!=0x90+8*count:
                raise ValueError('unexpected BCM layout')
            if any(refs.get(i)==at for i in range(start+0x90,start+length,8)):
                bcms.append(bcm[4:].upper())
        path.append(dict(name=name,id=nid,channels=ch,width=width,bcms=sorted(bcms),
                         next=struct.unpack_from('<H',data,at+8)[0] if n else None))
    if [r['id'] for r in path]!=[16,566,26,565,3,512] or [r['bcms'] for r in path]!=[
            ['MM1'],['MM0'],[],['SH0'],[],['ACV','MC0']]:
        raise ValueError('unexpected IFE memory path')
    data,names,rel=module(gcc,GCC)
    branches={}
    for bus,reg in [('hf',0x36010),('sf',0x36018)]:
        at,size=names['gcc_camera_'+bus+'_axi_clk']
        fields=struct.unpack_from('<2I4xB11xB',data,at)
        if (size!=0xa8 or fields!=(reg,reg,1,3) or
                struct.unpack_from('<2I',data,at+0x48)!=(reg,1)):
            raise ValueError('unexpected camera clock branch')
        branches[bus]=dict(offset=hex(reg),enable_mask=1,hwcg_bit=1,halt_check=3)
    return dict(gcc_sha256=GCC,qnoc_sha256=NOC,gcc=branches,port='cam_hf_0',path=path,
                bcm_votes_issued=False)


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    for name in ('noc','gcc','dts'):
        ap.add_argument(name,type=Path)
    args=ap.parse_args()
    print(json.dumps(inspect(args.noc,args.gcc,args.dts),indent=2))
