#!/usr/bin/env python3
"""Summarize CPU votes, excluding changed requests and stale worker samples."""
import argparse
import json
from pathlib import Path


def decode(rows):
    summary = {}
    for i,name in enumerate(('efficiency','performance','prime')):
        count = 0
        last = None
        ctrl = set()
        stable = mismatch = changed = 0
        peers = []
        observed = []
        for row in rows:
            info = row['marble_thermal_info']
            if info[0]!=2 or not info[1] or info[1]==last:
                continue
            last = info[1]
            data = row['marble_epss_observer']
            if len(data)!=24:
                raise ValueError('missing domain registers')
            control, before, after, pd, a,b,c, status = data[8*i:8*i+8]
            count += 1
            if control==0xffffffff or before!=after or before>=40 or not status&255:
                changed += 1
                continue
            stable += 1
            ctrl.add(control)
            mismatch += int(pd!=before)
            extra = [a,b,c][:(3,2,0)[i]] if control&1 else []
            if any(v>=40 for v in extra):
                raise ValueError('invalid peer row')
            if extra and extra not in peers:
                peers.append(extra)
            observed.append([before,pd,(status&255)*19200])
        if not stable:
            raise ValueError('no valid domain reading')
        summary[name] = dict(samples=count,invalid_or_changed=changed,stable=stable,
                             dcvs_control=[hex(v) for v in sorted(ctrl)],
                             pdmem_different=mismatch,peer_rows=peers,request_pdmem_state_khz=observed)
    return summary


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    path = parser.parse_args().run
    verified = json.loads((path/'verified.json').read_text())
    boot = json.loads((path/'boot.json').read_text())
    if boot['boot_command']!='completed' or boot['image_sha256']!=verified['image_sha256']:
        raise ValueError('image mismatch')
    rows = [json.loads(s) for s in (path/'system-sample.jsonl').read_bytes()
            .splitlines(keepends=True) if s.endswith(b'\n')]
    print(json.dumps(dict(image_sha256=boot['image_sha256'],domains=decode(rows)), indent=2))
