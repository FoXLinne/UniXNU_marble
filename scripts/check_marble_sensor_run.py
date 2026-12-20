#!/usr/bin/env python3
"""Validate a local 24B119 observer run without emitting private process or UI data."""
import argparse
import json
from pathlib import Path


def check(directory, standby=False, panel=False, return_60=False):
    def load(name):
        return json.loads((directory/name).read_text())

    boot = load('boot.json')
    verified = load('verified.json')
    if boot['boot_command'] != 'completed' or boot['image_sha256'] != verified['image_sha256']:
        raise ValueError('image identity or boot mode')
    if (verified['page_size'] != 16384 or verified['cpus'] != 7 or
            int(verified['usb_affinity'], 16) != 256 or
            verified['source'] != [1080, 2400] or verified['destination'] != [1080, 2400] or
            verified['active_samples'] < 2 or verified['gpu_failures'] or verified['gpu_abandoned']):
        raise ValueError('native compositor or GPU verification')
    rows = [json.loads(line) for line in (directory/'system-sample.jsonl').read_text().splitlines()]
    if not rows or any(a['index'] >= b['index'] for a, b in zip(rows, rows[1:])):
        raise ValueError('sample ordering')
    completed = [r for r in rows if r['marble_camera_power'][39]]
    if not completed:
        raise ValueError('no completed camera transaction')
    for row in completed:
        power = row['marble_camera_power']
        if (power[:3] != [4, 16, 0] or power[32:34] != [12, 0] or
                power[35:40] != [7, 0, 0, 0x02e0, 1] or
                row['marble_camera_stats'][30:] != [0x02e0, 1]):
            raise ValueError('power survey, chip identity or rollback')
        if standby and power[40:45] != [6, 201, 0, (1200 << 16) | 1600, 0x02e0]:
            raise ValueError('standby verification')
    active = [r for r in rows if r['marble_thermal_info'][0] in (1, 2)
              and all(v >> 28 == 2 for v in r['marble_thermal_info'][4:6])
              and all(v != -(1 << 31) for v in r['marble_thermal_group_mc'])]
    if len(active) < 2 or active[-1]['marble_thermal_info'][1] <= active[0]['marble_thermal_info'][1]:
        raise ValueError('no advancing TSENS v2 samples')
    result = dict(image_sha256=boot['image_sha256'], thermal_samples=len(active),
                  peak_mc=[max(r['marble_thermal_group_mc'][i] for r in active) for i in range(7)],
                  chip='0x02e0', cleanup_mask=0, standby_checked=standby,
                  source=verified['source'], transfers=verified['frames'])
    if panel or return_60:
        switched = [r for r in active if r['marble_refresh_stats'][1] and
                    r['marble_refresh_stats'][2:5] == [120, 4832, 2432] and
                    r['marble_panel_registers'][52:55] == [4832, 2432, 120] and
                    r['marble_panel_state'] == [2] and r['marble_panel_error'] == [0]]
        if not switched or any(r['marble_refresh_stats'][7] or
                               any(r['marble_scanout_wait_stats'][1:3]) for r in active):
            raise ValueError('no confirmed 120 Hz switch or panel fault')
        result['panel_readback'] = switched[-1]['marble_panel_registers'][52:55]
        if return_60:
            restored = [r for r in active if r['index'] > switched[0]['index'] and
                        r['marble_refresh_stats'][1] > switched[0]['marble_refresh_stats'][1] and
                        r['marble_refresh_stats'][2:5] == [60, 2432, 4832] and
                        r['marble_panel_registers'][52:55] == [2432, 4832, 60] and
                        r['marble_panel_state'] == [2] and r['marble_panel_error'] == [0]]
            if not restored:
                raise ValueError('no confirmed return to 60 Hz')
            result['panel_return'] = restored[-1]['marble_panel_registers'][52:55]
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--standby', action='store_true')
    parser.add_argument('--panel', action='store_true')
    parser.add_argument('--return-60', action='store_true')
    args = parser.parse_args()
    print(json.dumps(check(args.directory, args.standby, args.panel, args.return_60),indent=2))
