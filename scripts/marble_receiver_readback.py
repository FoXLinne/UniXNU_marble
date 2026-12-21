#!/usr/bin/env python3
"""Decode the opt-in camera standby and paired EPSS measurement."""
import argparse
import json
from pathlib import Path

BRANCHES = ('timer', 'phy1', 'ife_ahb', 'ife_core', 'ife_cphy', 'csid', 'cpas')
SOURCES = ('cphy_rx', 'timer', 'ife_core', 'csid')
FIELDS = ('discarded', 'valid', 'below', 'equal', 'above',
          'floor', 'above_floor', 'min_at_floor_khz')


def decode_clock(power):
    if (len(power) != 64 or power[32:34] != [12, 0] or
            power[38:45] != [0x02e0, 1, 6, 201, 0, 1200 << 16 | 1600, 0x02e0]):
        raise ValueError('incomplete standby or power rollback')
    r = power[45:]
    if (r[0] != 0x43524301 or r[1] != r[18] or
            r[17] & 0x80000003 != 0x80000000 or 0xffffffff in r):
        raise ValueError('unavailable or unstable CAMCC')
    mode, op, l, alpha, user = r[1:6]
    locked = bool(mode & (1 << 31))
    output = bool(mode & 1)
    run = op & 3 == 1
    nominal = (l & 0xffff, alpha & 0xffff) == (62, 0x8000)
    odd = (user >> 14) & 15
    return dict(pll_mode=hex(mode), opmode=hex(op), locked=locked, output=output,
                l=hex(l), alpha=hex(alpha), user=hex(user), nominal_1200=nominal,
                odd_400_ready=locked and output and run and nominal and odd == 2 and bool(user & 4),
                branches={n:dict(raw=hex(x), enabled=bool(x & 1), off=bool(x >> 31))
                          for n, x in zip(BRANCHES, r[6:13])},
                sources={n:dict(raw=hex(x), mux=(x >> 8) & 7, hid=x & 31)
                         for n, x in zip(SOURCES, r[13:17])})


def pairs(data):
    if len(data) != 48:
        raise ValueError('missing EPSS groups')
    result = {}
    for i, panel in enumerate(('on', 'off')):
        result[panel] = {}
        for d, cpu in enumerate(('efficiency', 'performance', 'prime')):
            pos = 24*i + d*8
            a = data[pos:pos+8]
            if (sum(a[2:5]) != a[1] or not 0 <= a[6] <= min(a[5], a[4]) or
                    a[5] > a[1] or bool(a[5]) != bool(a[7])):
                raise ValueError('inconsistent EPSS counts')
            result[panel][cpu] = dict(zip(FIELDS, a))
    return result


def survey(directory):
    rows = [json.loads(l) for l in (directory/'system-sample.jsonl').read_bytes()
            .splitlines(keepends=True) if l.endswith(b'\n')]
    boot = json.loads((directory/'boot.json').read_text())
    if boot['boot_command'] != 'completed':
        raise ValueError('boot did not complete')
    active = [r for r in rows if r['marble_camera_power'][39]]
    if len(active) < 2 or active[-1]['marble_thermal_info'][1] <= active[0]['marble_thermal_info'][1]:
        raise ValueError('awaiting advancing TSENS samples')
    clocks = [decode_clock(r['marble_camera_power']) for r in active]
    if any(c != clocks[0] for c in clocks):
        raise ValueError('standby snapshot changed')
    # TSENS updates the counters independently of USB. Ignore a torn last read.
    for r in reversed(active):
        try:
            result = pairs(r['marble_thermal_pairs'])
        except ValueError:
            continue
        if all(g['valid'] for g in result['on'].values()):
            return dict(image_sha256=boot['image_sha256'], index=r['index'],
                        camera_clock=clocks[0], paired_epss=result)
    raise ValueError('no complete EPSS sample')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    print(json.dumps(survey(parser.parse_args().directory), indent=2))
