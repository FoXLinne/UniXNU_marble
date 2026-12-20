#!/usr/bin/env python3
"""Compare CPU7 idle residency to EPSS samples. A clock sample is not energy."""
import argparse
import json
from pathlib import Path


def decode(rows):
    bins = {name: dict(intervals=0, ticks=0, idle_ticks=0, floor_ticks=0, idle_exits=0,
                       above_request_endpoints=0, above_request_idle_endpoints=0,
                       above_both_ticks=0, above_both_idle_ticks=0)
            for name in ('screen_on','screen_off')}
    previous = None
    skipped = duplicates = misses = 0
    for row in rows:
        a = row.get('marble_prime_activity', [])
        if (len(a)!=12 or not all(isinstance(x,int) and 0<=x<2**64 for x in a)
                or not a[0] or a[0]!=a[10] or not a[1] or a[4] not in (0,128)
                or a[6]>=40 or a[8]>1 or not a[7] or not a[9] or max(a[2],a[5])>a[1]):
            skipped += 1
            previous = None
            continue
        misses = max(misses,a[11])
        if previous is not None and a[:11]==previous[:11]:
            duplicates += 1
            continue
        b = previous
        previous = a
        if b is None or a[8]!=b[8]:
            continue
        dt,idle,exits,floor = [a[i]-b[i] for i in (1,2,3,5)]
        if (a[0]<=b[0] or dt<=0 or not 0<=idle<=dt or not 0<=floor<=dt
                or not 0<=exits<=dt):
            skipped += 1
            previous = None
            continue
        group = bins['screen_off' if a[8] else 'screen_on']
        group['intervals'] += 1
        group['ticks'] += dt
        group['idle_ticks'] += idle
        group['floor_ticks'] += floor
        group['idle_exits'] += exits
        if a[7]>a[9]:
            group['above_request_endpoints'] += 1
            group['above_request_idle_endpoints'] += int(a[4]==0)
            if b[7]>b[9]:
                group['above_both_ticks'] += dt
                group['above_both_idle_ticks'] += idle
    if not any(g['intervals'] for g in bins.values()):
        raise ValueError('no usable CPU7 interval')
    for g in bins.values():
        t,over = g['ticks'],g['above_both_ticks']
        g['active_pct'] = round(100*(t-g['idle_ticks'])/t,3) if t else None
        g['floor_pct'] = round(100*g['floor_ticks']/t,3) if t else None
        g['idle_pct_above_both'] = round(100*g['above_both_idle_ticks']/over,3) if over else None
    return dict(groups=bins,invalid=skipped,duplicates=duplicates,lock_misses=misses)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    path = parser.parse_args().run
    boot,verified = [json.loads((path/f).read_text()) for f in ('boot.json','verified.json')]
    if boot['boot_command']!='completed' or boot['image_sha256']!=verified['image_sha256']:
        raise ValueError('image mismatch')
    rows = [json.loads(s) for s in (path/'system-sample.jsonl').read_bytes()
            .splitlines(keepends=True) if s.endswith(b'\n')]
    print(json.dumps(dict(image_sha256=boot['image_sha256'],**decode(rows)),indent=2))
