#!/usr/bin/env python3
"""Compare Gold and Prime within the same sampled, panel-off worker iteration."""
import argparse
from collections import Counter
import json
from pathlib import Path


def pair(r):
    info=r.get('marble_thermal_info',[])
    motion=r.get('marble_motion_stats',[])
    p=r.get('marble_prime_activity',[])
    d=r.get('marble_epss_observer',[])
    t=r.get('marble_thermal_cpu',[])
    if (len(info)<2 or info[0]!=2 or not info[1] or len(motion)<11 or motion[10]!=0
            or len(p) not in (12,18) or p[8]!=1 or p[0]!=p[10] or p[0]!=info[1]
            or len(d)!=24 or len(t)!=9):
        return None
    out=[]
    for i in (1,2):
        ctrl,pre,post,pd,_,_,_,state=d[8*i:8*i+8]
        observed=(state&255)*19200
        if (not 0<=ctrl<0xffffffff or ctrl&1 or not 0<=pre<40 or pre!=post
                or pre!=pd or not 0<state<0xffffffff or not observed
                or observed!=t[i+6] or t[i+3]<=0):
            return None
        out.extend([pre,t[i+3],observed])
    if [p[6],p[9],p[7]]!=out[3:]:
        return None
    return tuple(out)


def group(rows):
    counts=Counter()
    last=0
    for r in rows:
        item=pair(r)
        if item is None:
            continue
        seq=r['marble_thermal_info'][1]
        if seq<=last:
            continue
        last=seq
        counts[item]+=1
    fields=('gold_row','gold_request_khz','gold_state_khz','prime_row',
            'prime_request_khz','prime_state_khz')
    return [dict(zip(fields,k),samples=n) for k,n in sorted(counts.items())]


def run(path):
    boot,verified=[json.loads((path/name).read_text()) for name in ('boot.json','verified.json')]
    sha=boot.get('image_sha256')
    if boot.get('boot_command')!='completed' or not sha or sha!=verified.get('image_sha256'):
        raise ValueError('unverified image')
    with (path/'system-sample.jsonl').open('rb') as f:
        pairs=group(json.loads(line) for line in f if line.endswith(b'\n'))
    if not pairs:
        raise ValueError('no paired screen-off samples')
    return dict(image_sha256=sha,screen_off=pairs)


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('run',type=Path)
    print(json.dumps(run(ap.parse_args().run),indent=2))
