#!/usr/bin/env python3
"""Pack only the offline marble vendor sensor configuration for a RAM file provider."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct

MAGIC = b'MSNSREG1'
RECORD = struct.Struct('<88sII')
REQUIRED = {'sm7475_bmi26x_0.json','sm7475_tcs3701.json','sm7475_irq.json','sm7475_power_0.json'}


def pack(source):
    listing = (source/'_etc_sensors_config.lst').read_text()
    names = re.findall(r'^\s*\d+\s+1\s+([A-Za-z0-9_.-]+\.json)\s*$',listing,re.M)
    if len(names)!=31 or len(set(names))!=31 or not REQUIRED.issubset(names):
        raise ValueError('Expected the complete marble vendor config listing')
    files = [('sns_reg_config','sns_reg_config')]+[('config/'+n,n) for n in sorted(names)]
    offset=16+len(files)*RECORD.size
    output=bytearray(struct.pack('<8sII',MAGIC,len(files),offset))
    payload=bytearray()
    manifest=[]
    for name,local in files:
        path=source/local
        if not path.is_file() or path.is_symlink():
            raise ValueError('Expected a regular vendor file: '+local)
        data=path.read_bytes()
        if not 0<len(data)<=65536 or b'\x00' in data or len(name)>=88:
            raise ValueError('Invalid vendor input: '+local)
        if local in REQUIRED and '591' not in json.loads(data)['config']['soc_id']:
            raise ValueError('Missing SM7475 platform: '+local)
        if local=='sns_reg_config' and not data.startswith(b'version=12'):
            raise ValueError('Unexpected config version')
        output+=RECORD.pack(name.encode(),offset+len(payload),len(data))
        manifest.append(dict(name=name,bytes=len(data),sha256=hashlib.sha256(data).hexdigest()))
        payload+=data
    return bytes(output+payload),manifest


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source',type=Path)
    parser.add_argument('output',type=Path)
    args=parser.parse_args()
    data,files=pack(args.source)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_bytes(data)
    result=dict(scope='Offline /vendor/etc/sensors only. No persist or calibration data.',
                sha256=hashlib.sha256(data).hexdigest(),bytes=len(data),files=files)
    args.output.with_suffix('.json').write_text(json.dumps(result,indent=2)+'\n')
    print(len(files),'files',len(data),'bytes',result['sha256'])
