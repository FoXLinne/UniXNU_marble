"""Verify 24B119 marble camera data against stock modules, without touching I/O."""
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_camera_modes import decode

if not __debug__:
    raise RuntimeError('checks require assertions')
profiles = json.loads(Path(sys.argv[1]).read_text())
modules = Path(sys.argv[2])
assert [p['slot'] for p in profiles] == list(range(4))
expected = [
    (0x5664, 8, 1810, 9248, 6944, 3, 'C-PHY'),
    (0x3109, 4, 129, 4608, 3456, 4, 'D-PHY'),
    (0x355, 3, 38, 3280, 2464, 4, 'D-PHY'),
    (0x2e0, 1, 200, 1600, 1200, 1, 'D-PHY'),
]
for p, (chip, count, init, width, height, lanes, phy) in zip(profiles, expected):
    data = (modules / ('com.qti.sensormodule.' + p['name'] + '.bin')).read_bytes()
    row = decode(data, p)
    assert row['sensor']['expected_chip'] == chip
    assert len(row['init']) == init and len(row['modes']) == count
    primary = row['modes'][0]['streams'][0]
    assert (primary['width'], primary['height']) == (width, height)
    for m in row['modes']:
        assert m['settings'] and (m['lanes'], m['phy']) == (lanes, phy)
        assert m['streams'][0]['data_type'] == 43 and m['streams'][0]['bits'] == 10
        assert all(op['op'] == 0 for op in m['settings'])
    for key, value in [('start', 0x90 if chip == 0x2e0 else 1), ('stop', 0)]:
        gate = 0x3e if chip == 0x2e0 else 0x100
        assert [(o['op'], o['values']) for o in row[key] if o['address'] == gate] == [(0, (value,))]
    if chip == 0x2e0:
        m = row['modes'][0]
        assert (m['lane_assign'], m['output_pixel_clock_hz'], m['settle_time_ns']) == (0, 67200000, 24)
        assert m['output_pixel_clock_hz'] * primary['bits'] // m['lanes'] == 672000000
    if chip == 0x3109:
        assert [len(o['values']) for o in row['init'] if o['op'] == 1] == [1398]
        assert row['stop'][-1]['op'] == 4 and row['stop'][-1]['delay_us'] == 50000
    for invalid, profile in [(data[:-1], p), (data, dict(p, slot=9)),
                             (data[:-1], dict(p, sha256=hashlib.sha256(data[:-1]).hexdigest()))]:
        try:
            decode(invalid, profile)
        except ValueError:
            continue
        raise AssertionError('invalid module accepted')
    print('PASS', p['name'], count, 'modes, stream controls and negative tests')
